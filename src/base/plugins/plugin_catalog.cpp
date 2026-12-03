#include "plugins/plugin_catalog.hpp"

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

std::string registry_fingerprint(const std::string& data_dir) {
    std::error_code ec;
    const fs::path path = path_from_utf8(plugin_registry_path(data_dir));
    const auto time = fs::last_write_time(path, ec);
    if (ec) return "missing";
    const auto size = fs::file_size(path, ec);
    return std::to_string(time.time_since_epoch().count()) + ":" +
           std::to_string(ec ? 0 : size);
}

struct ProcessState {
    std::mutex mu;
    bool enabled = false;
    ProcessPluginCatalogOptions options;
    std::shared_ptr<const PluginCatalog> snapshot;
    std::string fingerprint;
    bool dirty = true;
    Clock::time_point checked_at{};
    Clock::time_point built_at{};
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
                                  const std::vector<std::string>& dev_dirs) {
    PluginCatalog catalog;
    catalog.data_dir = data_dir;
    if (data_dir.empty()) return catalog;
    for (const auto& record : read_plugin_store(data_dir).plugins) {
        if (!record.enabled) continue;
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
                                                             const fs::path& skill_dir) {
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
    return subs;
}

std::string substitute_plugin_variables(const std::string& text,
                                        const LoadedPlugin& plugin,
                                        const fs::path& skill_dir) {
    if (text.find("${") == std::string::npos) return text;
    std::string out = text;
    for (const auto& [from, to] : plugin_text_substitutions(plugin, skill_dir)) {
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
    if (plugin.options.is_object()) {
        for (auto it = plugin.options.begin(); it != plugin.options.end(); ++it) {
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
    const json& servers = plugin.components.mcp_servers;
    for (auto it = servers.begin(); it != servers.end(); ++it) {
        out[plugin_mcp_server_id(plugin.name, it.key())] = substitute_json_strings(it.value(), subs);
    }
    return out;
}

void enable_process_plugin_catalog(ProcessPluginCatalogOptions options) {
    auto& state = process_state();
    std::lock_guard<std::mutex> lock(state.mu);
    state.enabled = true;
    state.options = std::move(options);
    state.snapshot.reset();
    state.fingerprint.clear();
    state.dirty = true;
}

void disable_process_plugin_catalog() {
    auto& state = process_state();
    std::lock_guard<std::mutex> lock(state.mu);
    state.enabled = false;
    state.options = {};
    state.snapshot.reset();
    state.fingerprint.clear();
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

std::shared_ptr<const PluginCatalog> process_plugin_catalog() {
    auto& state = process_state();
    std::lock_guard<std::mutex> lock(state.mu);
    if (!state.enabled) return nullptr;
    const auto now = Clock::now();
    if (state.snapshot && !state.dirty && now - state.checked_at < kRegistryCheckInterval) {
        return state.snapshot;
    }
    const std::string fingerprint = registry_fingerprint(state.options.data_dir);
    const bool dev_stale = !state.options.dev_dirs.empty() &&
                           now - state.built_at >= kDevRescanInterval;
    if (state.snapshot && !state.dirty && fingerprint == state.fingerprint && !dev_stale) {
        state.checked_at = now;
        return state.snapshot;
    }
    state.snapshot = std::make_shared<const PluginCatalog>(
        load_plugin_catalog(state.options.data_dir, state.options.dev_dirs));
    state.fingerprint = fingerprint;
    state.dirty = false;
    state.checked_at = now;
    state.built_at = now;
    return state.snapshot;
}

json process_plugin_mcp_servers() {
    json out = json::object();
    auto catalog = process_plugin_catalog();
    if (!catalog) return out;
    std::optional<std::set<std::string>> allow;
    {
        auto& state = process_state();
        std::lock_guard<std::mutex> lock(state.mu);
        allow = state.options.mcp_allow;
    }
    for (const auto& plugin : catalog->plugins) {
        const json servers = plugin_runtime_mcp_servers(plugin);
        for (auto it = servers.begin(); it != servers.end(); ++it) {
            if (allow && !allow->count(it.key())) continue;
            out[it.key()] = it.value();
        }
    }
    return out;
}

ScopedProcessPluginCatalog::ScopedProcessPluginCatalog(ProcessPluginCatalogOptions options) {
    enable_process_plugin_catalog(std::move(options));
}

ScopedProcessPluginCatalog::~ScopedProcessPluginCatalog() {
    disable_process_plugin_catalog();
}

} // namespace acecode::plugins
