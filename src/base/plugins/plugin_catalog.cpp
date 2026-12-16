#include "plugins/plugin_catalog.hpp"

#include "plugins/plugin_options.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <mutex>
#include <system_error>

namespace acecode::plugins {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kRegistryCheckInterval = std::chrono::seconds(1);
constexpr auto kDevRescanInterval = std::chrono::seconds(2);

std::string generic_path(const fs::path& path) {
    return path_to_utf8_generic(path);
}

std::string option_text(const json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
    if (value.is_number_integer()) return std::to_string(value.get<long long>());
    if (value.is_number()) return value.dump();
    if (value.is_array()) {
        std::string out;
        for (const auto& item : value) {
            if (!out.empty()) out += ',';
            out += option_text(item);
        }
        return out;
    }
    return {};
}

std::string env_key(const std::string& key) {
    std::string out;
    out.reserve(key.size());
    for (char c : key) {
        const unsigned char u = static_cast<unsigned char>(c);
        out.push_back(std::isalnum(u) ? static_cast<char>(std::toupper(u)) : '_');
    }
    return out;
}

std::string replace_all(std::string text, const std::string& from, const std::string& to) {
    if (from.empty()) return text;
    std::size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
    return text;
}

std::string sanitize_server_name(const std::string& name) {
    std::string out;
    for (char c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        out.push_back(c == '/' || u <= 0x20 || u == 0x7f ? '-' : c);
    }
    return out.empty() ? std::string("server") : out;
}

json substitute_json_strings(const json& value, const std::map<std::string, std::string>& subs) {
    if (value.is_string()) {
        std::string text = value.get<std::string>();
        for (const auto& [from, to] : subs) text = replace_all(std::move(text), from, to);
        return text;
    }
    if (value.is_array()) {
        json out = json::array();
        for (const auto& item : value) out.push_back(substitute_json_strings(item, subs));
        return out;
    }
    if (value.is_object()) {
        json out = json::object();
        for (auto it = value.begin(); it != value.end(); ++it) {
            out[it.key()] = substitute_json_strings(it.value(), subs);
        }
        return out;
    }
    return value;
}

struct CachedCatalog {
    std::shared_ptr<const PluginCatalog> snapshot;
    std::string fingerprint;
    Clock::time_point checked_at{};
    Clock::time_point built_at{};
};

constexpr std::size_t kMaxCachedWorkspaces = 32;

struct ProcessState {
    std::mutex mu;
    bool enabled = false;
    ProcessPluginCatalogOptions options;
    // 键是请求的目录,"" = 只看全局层。检查间隔内命中直接返回,不碰磁盘;dirty 时整张表作废。
    std::map<std::string, CachedCatalog> cache;
    bool dirty = true;
};

ProcessState& process_state() {
    static ProcessState state;
    return state;
}

} // namespace

const LoadedPlugin* PluginCatalog::find(const std::string& name) const {
    for (const auto& plugin : plugins) {
        if (plugin.name == name) return &plugin;
    }
    return nullptr;
}

std::optional<LoadedPlugin> load_plugin_at(const std::string& data_dir,
                                           const fs::path& root,
                                           const InstalledPlugin* record,
                                           std::vector<ManifestDiagnostic>* diagnostics) {
    auto loaded = load_plugin_manifest(root);
    if (diagnostics) {
        diagnostics->insert(diagnostics->end(), loaded.diagnostics.begin(),
                            loaded.diagnostics.end());
    }
    if (loaded.has_error()) return std::nullopt;
    LoadedPlugin plugin;
    plugin.manifest = std::move(*loaded.manifest);
    plugin.name = record ? record->name : plugin.manifest.name;
    plugin.root = root;
    plugin.data_dir = path_from_utf8(plugin_data_dir(data_dir, plugin.name));
    plugin.components = discover_plugin_components(root, plugin.manifest);
    if (diagnostics) {
        diagnostics->insert(diagnostics->end(), plugin.components.diagnostics.begin(),
                            plugin.components.diagnostics.end());
    }
    plugin.options = effective_plugin_options(
        plugin.manifest, record ? record->options : json::object());
    plugin.dev = record == nullptr;
    if (record) plugin.record = *record;
    return plugin;
}

PluginCatalog load_plugin_catalog(const std::string& data_dir,
                                  const std::vector<std::string>& dev_dirs,
                                  const std::string& cwd) {
    PluginCatalog catalog;
    catalog.data_dir = data_dir;
    if (data_dir.empty()) return catalog;
    const auto workspace = cwd.empty() ? WorkspacePluginSettings{}
                                       : read_workspace_plugin_settings(cwd, data_dir);
    catalog.project_root = workspace.project_root;
    const auto store = read_plugin_store(data_dir);
    for (const auto& record : store.plugins) {
        const auto enabled = effective_plugin_enabled(record.enabled, workspace, record.name);
        if (!enabled.enabled) continue;
        const fs::path root = path_from_utf8(record.install_path);
        std::error_code ec;
        if (!fs::is_directory(root, ec)) {
            LOG_WARN("[plugins] installed plugin folder is missing: " + record.name);
            continue;
        }
        std::vector<ManifestDiagnostic> diags;
        auto plugin = load_plugin_at(data_dir, root, &record, &diags);
        if (!plugin) {
            LOG_WARN("[plugins] cannot load installed plugin: " + record.name);
            continue;
        }
        plugin->enabled_source = enabled.source;
        plugin->secret_options =
            read_plugin_secret_options(data_dir, store.secret_store_id, record, plugin->manifest);
        catalog.plugins.push_back(std::move(*plugin));
    }
    for (const auto& dir : dev_dirs) {
        std::error_code ec;
        const fs::path root = fs::absolute(path_from_utf8(dir), ec);
        if (ec || !fs::is_directory(root, ec)) {
            LOG_WARN("[plugins] --plugin-dir is not a folder: " + dir);
            continue;
        }
        auto plugin = load_plugin_at(data_dir, root, nullptr);
        if (!plugin) {
            LOG_WARN("[plugins] --plugin-dir is not a valid plugin: " + dir);
            continue;
        }
        catalog.plugins.erase(
            std::remove_if(catalog.plugins.begin(), catalog.plugins.end(),
                           [&plugin](const LoadedPlugin& p) { return p.name == plugin->name; }),
            catalog.plugins.end());
        catalog.plugins.push_back(std::move(*plugin));
    }
    std::sort(catalog.plugins.begin(), catalog.plugins.end(),
              [](const LoadedPlugin& a, const LoadedPlugin& b) { return a.name < b.name; });
    for (const auto& plugin : catalog.plugins) {
        std::error_code ec;
        fs::create_directories(plugin.data_dir, ec);
    }
    return catalog;
}

std::map<std::string, std::string> plugin_text_substitutions(const LoadedPlugin& plugin,
                                                             const fs::path& skill_dir,
                                                             bool include_secrets) {
    std::map<std::string, std::string> subs;
    const std::string root = generic_path(plugin.root);
    const std::string data = generic_path(plugin.data_dir);
    for (const char* key : {"${ACECODE_PLUGIN_ROOT}", "${CLAUDE_PLUGIN_ROOT}", "${PLUGIN_ROOT}"}) {
        subs[key] = root;
    }
    for (const char* key : {"${ACECODE_PLUGIN_DATA}", "${CLAUDE_PLUGIN_DATA}", "${PLUGIN_DATA}"}) {
        subs[key] = data;
    }
    if (!skill_dir.empty()) {
        subs["${CLAUDE_SKILL_DIR}"] = generic_path(skill_dir);
        subs["${ACECODE_SKILL_DIR}"] = generic_path(skill_dir);
    }
    if (plugin.options.is_object()) {
        for (auto it = plugin.options.begin(); it != plugin.options.end(); ++it) {
            subs["${user_config." + it.key() + "}"] = option_text(it.value());
        }
    }
    if (include_secrets && plugin.secret_options.is_object()) {
        for (auto it = plugin.secret_options.begin(); it != plugin.secret_options.end(); ++it) {
            subs["${user_config." + it.key() + "}"] = option_text(it.value());
        }
    }
    return subs;
}

std::string substitute_plugin_variables(const std::string& text,
                                        const LoadedPlugin& plugin,
                                        const fs::path& skill_dir,
                                        bool include_secrets) {
    if (text.find("${") == std::string::npos) return text;
    std::string out = text;
    for (const auto& [from, to] : plugin_text_substitutions(plugin, skill_dir, include_secrets)) {
        out = replace_all(std::move(out), from, to);
    }
    return out;
}

std::map<std::string, std::string> plugin_hook_environment(const LoadedPlugin& plugin) {
    std::map<std::string, std::string> env;
    const std::string root = generic_path(plugin.root);
    const std::string data = generic_path(plugin.data_dir);
    env["ACECODE_PLUGIN_NAME"] = plugin.name;
    env["ACECODE_PLUGIN_ROOT"] = root;
    env["ACECODE_PLUGIN_DATA"] = data;
    env["CLAUDE_PLUGIN_ROOT"] = root;
    env["CLAUDE_PLUGIN_DATA"] = data;
    env["PLUGIN_ROOT"] = root;
    env["PLUGIN_DATA"] = data;
    for (const json* values : {&plugin.options, &plugin.secret_options}) {
        if (!values->is_object()) continue;
        for (auto it = values->begin(); it != values->end(); ++it) {
            const std::string key = env_key(it.key());
            env["ACECODE_PLUGIN_OPTION_" + key] = option_text(it.value());
            env["CLAUDE_PLUGIN_OPTION_" + key] = option_text(it.value());
        }
    }
    return env;
}

std::string plugin_qualified_name(const std::string& plugin, const std::string& name) {
    return plugin + ":" + name;
}

std::string plugin_mcp_server_id(const std::string& plugin, const std::string& server) {
    return plugin + ":" + sanitize_server_name(server);
}

json plugin_runtime_mcp_servers(const LoadedPlugin& plugin) {
    json out = json::object();
    const auto subs = plugin_text_substitutions(plugin);
    // 敏感选项只替换进 env 与 headers:命令、参数、地址会出现在进程列表和 MCP 连接日志里。
    const auto secret_subs = plugin_text_substitutions(plugin, {}, true);
    const json& servers = plugin.components.mcp_servers;
    for (auto it = servers.begin(); it != servers.end(); ++it) {
        json server = substitute_json_strings(it.value(), subs);
        for (const char* key : {"env", "headers"}) {
            if (it.value().contains(key)) server[key] = substitute_json_strings(it.value()[key], secret_subs);
        }
        out[plugin_mcp_server_id(plugin.name, it.key())] = std::move(server);
    }
    return out;
}

void enable_process_plugin_catalog(ProcessPluginCatalogOptions options) {
    auto& state = process_state();
    std::lock_guard<std::mutex> lock(state.mu);
    state.enabled = true;
    state.options = std::move(options);
    state.cache.clear();
    state.dirty = true;
}

void disable_process_plugin_catalog() {
    auto& state = process_state();
    std::lock_guard<std::mutex> lock(state.mu);
    state.enabled = false;
    state.options = {};
    state.cache.clear();
    state.dirty = true;
}

bool process_plugin_catalog_enabled() {
    auto& state = process_state();
    std::lock_guard<std::mutex> lock(state.mu);
    return state.enabled;
}

void invalidate_process_plugin_catalog() {
    auto& state = process_state();
    std::lock_guard<std::mutex> lock(state.mu);
    state.dirty = true;
}

std::shared_ptr<const PluginCatalog> process_plugin_catalog(const std::string& requested_cwd) {
    auto& state = process_state();
    std::lock_guard<std::mutex> lock(state.mu);
    if (!state.enabled) return nullptr;
    const std::string& cwd = requested_cwd.empty() ? state.options.default_cwd : requested_cwd;
    if (state.dirty) {
        state.cache.clear();
        state.dirty = false;
    }
    const auto now = Clock::now();
    auto found = state.cache.find(cwd);
    if (found != state.cache.end() && found->second.snapshot &&
        now - found->second.checked_at < kRegistryCheckInterval) {
        return found->second.snapshot;
    }
    const auto workspace = cwd.empty() ? WorkspacePluginSettings{}
                                       : read_workspace_plugin_settings(cwd, state.options.data_dir);
    const auto registry_path = plugin_registry_path(state.options.data_dir);
    const std::string fingerprint = plugin_file_fingerprint(registry_path) + "|" + workspace.fingerprint;
    if (found != state.cache.end() && found->second.snapshot &&
        found->second.fingerprint == fingerprint &&
        !(!state.options.dev_dirs.empty() && now - found->second.built_at >= kDevRescanInterval)) {
        found->second.checked_at = now;
        return found->second.snapshot;
    }
    if (found == state.cache.end() && state.cache.size() >= kMaxCachedWorkspaces) state.cache.clear();
    auto& entry = state.cache[cwd];
    entry.snapshot = std::make_shared<const PluginCatalog>(load_plugin_catalog(
        state.options.data_dir, state.options.dev_dirs, workspace.project_root.empty() ? std::string{} : cwd));
    entry.fingerprint = fingerprint;
    entry.checked_at = now;
    entry.built_at = now;
    return entry.snapshot;
}

namespace {

json catalog_mcp_servers(const PluginCatalog& catalog,
                         const std::optional<std::set<std::string>>& allow) {
    json out = json::object();
    for (const auto& plugin : catalog.plugins) {
        const json servers = plugin_runtime_mcp_servers(plugin);
        for (auto it = servers.begin(); it != servers.end(); ++it) {
            if (allow && !allow->count(it.key())) continue;
            out[it.key()] = it.value();
        }
    }
    return out;
}

std::optional<std::set<std::string>> current_mcp_allow() {
    auto& state = process_state();
    std::lock_guard<std::mutex> lock(state.mu);
    return state.options.mcp_allow;
}

} // namespace

json process_plugin_mcp_servers() {
    auto catalog = process_plugin_catalog();
    if (!catalog) return json::object();
    return catalog_mcp_servers(*catalog, current_mcp_allow());
}

WorkspacePluginMcpDelta workspace_plugin_mcp_delta(const std::string& cwd) {
    WorkspacePluginMcpDelta delta;
    if (cwd.empty()) return delta;
    auto base = process_plugin_catalog();
    auto workspace = process_plugin_catalog(cwd);
    if (!base || !workspace || workspace->project_root.empty()) return delta;
    const auto allow = current_mcp_allow();
    const json global_servers = catalog_mcp_servers(*base, allow);
    const json workspace_servers = catalog_mcp_servers(*workspace, allow);
    for (auto it = workspace_servers.begin(); it != workspace_servers.end(); ++it) {
        if (!global_servers.contains(it.key())) delta.added[it.key()] = it.value();
    }
    for (auto it = global_servers.begin(); it != global_servers.end(); ++it) {
        if (!workspace_servers.contains(it.key())) delta.removed.insert(it.key());
    }
    return delta;
}

ScopedProcessPluginCatalog::ScopedProcessPluginCatalog(ProcessPluginCatalogOptions options) {
    enable_process_plugin_catalog(std::move(options));
}

ScopedProcessPluginCatalog::~ScopedProcessPluginCatalog() {
    disable_process_plugin_catalog();
}

} // namespace acecode::plugins
