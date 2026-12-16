#include "plugin_install/plugin_install.hpp"

#include "hooks/hook_registry.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_options.hpp"
#include "plugins/plugin_report.hpp"
#include "plugins/plugin_settings.hpp"
#include "upgrade/package.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"
#include "utils/uuid.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <random>
#include <set>
#include <system_error>

namespace acecode::plugins {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr std::uintmax_t kMaxPluginBytes = 1024ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaxPluginFiles = 50000;
constexpr std::uintmax_t kMaxZipBytes = 512ULL * 1024ULL * 1024ULL;

std::string random_suffix() {
    std::random_device device;
    std::mt19937_64 engine(device());
    const auto value = engine();
    static const char* kHex = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 8; ++i) out.push_back(kHex[(value >> (i * 4)) & 0xF]);
    return out;
}

std::string version_folder(const std::string& version) {
    std::string out;
    for (char c : version) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == '.' || c == '-' || c == '_' || c == '+') out.push_back(c);
        if (out.size() >= 48) break;
    }
    if (out.empty()) out = "unversioned";
    return out + "-" + random_suffix();
}

fs::path xl(const fs::path& path) {
    return to_extended_length_path(path);
}

// 复制插件目录:不跟随符号链接,跳过 .git,限制总量。
bool copy_plugin_tree(const fs::path& from, const fs::path& to, std::string* error) {
    std::error_code ec;
    fs::create_directories(xl(to), ec);
    if (ec) {
        if (error) *error = "cannot create the install folder";
        return false;
    }
    const fs::path source = xl(from);
    std::size_t files = 0;
    std::uintmax_t bytes = 0;
    fs::recursive_directory_iterator it(source, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
        if (error) *error = "cannot read the plugin folder";
        return false;
    }
    for (fs::recursive_directory_iterator end; it != end; it.increment(ec)) {
        if (ec) {
            if (error) *error = "cannot read the plugin folder";
            return false;
        }
        const fs::path rel = it->path().lexically_relative(source);
        if (rel.empty()) continue;
        const bool is_link = it->is_symlink(ec);
        const bool is_dir = !is_link && it->is_directory(ec);
        if (is_link) {
            if (it->is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        if (*rel.begin() == ".git") {
            if (is_dir) it.disable_recursion_pending();
            continue;
        }
        const fs::path target = xl(to) / rel;
        if (is_dir) {
            fs::create_directories(target, ec);
            if (ec) {
                if (error) *error = "cannot create " + path_to_utf8_generic(rel);
                return false;
            }
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        if (++files > kMaxPluginFiles) {
            if (error) *error = "the plugin has more than 50000 files";
            return false;
        }
        const auto file_bytes = it->file_size(ec);
        bytes += ec ? 0 : file_bytes;
        if (bytes > kMaxPluginBytes) {
            if (error) *error = "the plugin is larger than 1 GiB";
            return false;
        }
        fs::create_directories(target.parent_path(), ec);
        fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            if (error) *error = "cannot copy " + path_to_utf8_generic(rel);
            return false;
        }
    }
    return true;
}

void remove_tree_quietly(const fs::path& path) {
    std::error_code ec;
    fs::remove_all(xl(path), ec);
    if (ec) LOG_WARN("[plugins] cannot remove " + path_to_utf8(path) + ": " + ec.message());
}

std::string first_error(const std::vector<ManifestDiagnostic>& diagnostics,
                        const std::string& fallback) {
    for (const auto& d : diagnostics) {
        if (d.severity == "error") return d.message;
    }
    return fallback;
}

// zip 解出来的目录:插件可能在根上,也可能包在唯一的一层文件夹里。
std::optional<fs::path> plugin_root_in(const fs::path& extracted) {
    if (!load_plugin_manifest(extracted).has_error()) return extracted;
    std::error_code ec;
    std::optional<fs::path> only_child;
    int dirs = 0;
    for (fs::directory_iterator it(extracted, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec)) {
            ++dirs;
            only_child = it->path();
        }
    }
    if (dirs == 1 && only_child && !load_plugin_manifest(*only_child).has_error()) return only_child;
    return std::nullopt;
}

bool is_zip(const fs::path& path) {
    std::string ext = path_to_utf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext == ".zip";
}

struct ExtractedZip {
    fs::path temp_dir;
    fs::path plugin_root;
};

std::optional<ExtractedZip> extract_plugin_zip(const std::string& data_dir,
                                               const fs::path& zip,
                                               const std::string& expected_sha256,
                                               std::string* error) {
    std::error_code ec;
    const auto size = fs::file_size(zip, ec);
    if (ec) {
        if (error) *error = "cannot read the zip file";
        return std::nullopt;
    }
    if (size > kMaxZipBytes) {
        if (error) *error = "the zip file is larger than 512 MiB";
        return std::nullopt;
    }
    if (!expected_sha256.empty()) {
        std::string hash_error;
        std::string actual = sha256_file_hex(zip, &hash_error);
        std::string expected = expected_sha256;
        std::transform(expected.begin(), expected.end(), expected.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (actual != expected) {
            if (error) *error = "the zip file SHA-256 does not match";
            return std::nullopt;
        }
    }
    ExtractedZip out;
    out.temp_dir = path_from_utf8(plugin_cache_root(data_dir)) / (".zip-" + random_suffix());
    std::string extract_error;
    if (!upgrade::extract_zip_to_staging(zip, out.temp_dir, &extract_error)) {
        remove_tree_quietly(out.temp_dir);
        if (error) *error = "cannot extract the zip file: " + extract_error;
        return std::nullopt;
    }
    auto root = plugin_root_in(out.temp_dir);
    if (!root) {
        remove_tree_quietly(out.temp_dir);
        if (error) *error = "the zip file does not contain a plugin";
        return std::nullopt;
    }
    out.plugin_root = *root;
    return out;
}

json report_with_record(const LoadedPlugin& plugin, const InstalledPlugin& record) {
    json report = build_plugin_report(plugin);
    report["enabled"] = record.enabled;
    report["source"] = {{"type", record.source_type}, {"ref", record.source_ref}};
    report["installedAt"] = record.installed_at;
    report["updatedAt"] = record.updated_at;
    return report;
}

} // namespace

InstallOutcome install_plugin_from_directory(const std::string& data_dir,
                                             const fs::path& source_dir,
                                             const InstallRequest& request) {
    InstallOutcome outcome;
    std::error_code ec;
    const fs::path source = fs::absolute(source_dir, ec);
    if (ec || !fs::is_directory(source, ec)) {
        outcome.error = "the plugin folder does not exist";
        return outcome;
    }
    std::vector<ManifestDiagnostic> diagnostics;
    auto preview = load_plugin_at(data_dir, source, nullptr, &diagnostics);
    if (!preview) {
        outcome.error = first_error(diagnostics, "the folder is not a valid plugin");
        return outcome;
    }
    const std::string name = preview->name;
    const auto existing = find_installed_plugin(data_dir, name);

    const fs::path cache_root = path_from_utf8(plugin_cache_root(data_dir));
    const fs::path staging = cache_root / (".staging-" + random_suffix());
    const fs::path target = cache_root / path_from_utf8(name) /
                            path_from_utf8(version_folder(preview->manifest.version));
    std::string copy_error;
    if (!copy_plugin_tree(source, staging, &copy_error)) {
        remove_tree_quietly(staging);
        outcome.error = copy_error;
        return outcome;
    }
    fs::create_directories(xl(target.parent_path()), ec);
    fs::rename(xl(staging), xl(target), ec);
    if (ec) {
        remove_tree_quietly(staging);
        outcome.error = "cannot move the plugin into place: " + ec.message();
        return outcome;
    }

    InstalledPlugin record;
    record.name = name;
    record.version = preview->manifest.version;
    record.install_path = path_to_utf8(target);
    record.enabled = request.enabled.value_or(existing ? existing->enabled : true);
    record.options = existing ? existing->options : json::object();
    if (existing) {
        // 覆盖安装保留敏感值登记、选项 revision 与用户确认过的动作(定义变了的动作按指纹自然失效)。
        record.secret_keys = existing->secret_keys;
        record.options_revision = existing->options_revision;
        record.trusted_actions = existing->trusted_actions;
    }
    record.source_type = request.source_type;
    record.source_ref = request.source_ref.empty() ? path_to_utf8(source) : request.source_ref;
    const std::string now = iso_timestamp();
    record.installed_at = existing && !existing->installed_at.empty() ? existing->installed_at : now;
    record.updated_at = now;
    std::string store_error;
    if (!put_installed_plugin(data_dir, record, &store_error)) {
        remove_tree_quietly(target);
        outcome.error = store_error;
        return outcome;
    }
    if (existing && existing->install_path != record.install_path) {
        std::error_code remove_ec;
        fs::remove_all(xl(path_from_utf8(existing->install_path)), remove_ec);
        if (remove_ec) {
            LOG_INFO("[plugins] old version folder is still in use and will be removed later: " +
                     existing->install_path);
        }
    }
    fs::create_directories(path_from_utf8(plugin_data_dir(data_dir, name)), ec);
    // 新版本把某个选项改成 sensitive:旧记录里的明文搬进凭据库(只记键名,不写日志)。
    std::string migrate_error;
    const auto moved = migrate_plaintext_plugin_secrets(data_dir, name, preview->manifest, &migrate_error);
    if (!moved.empty()) {
        if (auto refreshed = find_installed_plugin(data_dir, name)) record = *refreshed;
        LOG_INFO("[plugins] moved " + std::to_string(moved.size()) + " sensitive option(s) of " + name +
                 " into the credential store");
    }
    invalidate_process_plugin_catalog();
    LOG_INFO("[plugins] installed " + name + " " + record.version + " from " + record.source_type);

    outcome.ok = true;
    outcome.updated = existing.has_value();
    outcome.record = record;
    if (auto installed = load_plugin_at(data_dir, target, &record)) {
        outcome.report = report_with_record(*installed, record);
    }
    return outcome;
}

InstallOutcome install_plugin_from_path(const std::string& data_dir,
                                        const fs::path& source,
                                        const InstallRequest& request,
                                        const std::string& expected_sha256) {
    std::error_code ec;
    if (fs::is_regular_file(source, ec) && is_zip(source)) {
        std::string error;
        auto extracted = extract_plugin_zip(data_dir, source, expected_sha256, &error);
        if (!extracted) {
            InstallOutcome outcome;
            outcome.error = error;
            return outcome;
        }
        InstallRequest zip_request = request;
        if (zip_request.source_type == "local") zip_request.source_type = "zip";
        if (zip_request.source_ref.empty()) zip_request.source_ref = path_to_utf8(source);
        auto outcome = install_plugin_from_directory(data_dir, extracted->plugin_root, zip_request);
        remove_tree_quietly(extracted->temp_dir);
        return outcome;
    }
    return install_plugin_from_directory(data_dir, source, request);
}

InspectOutcome inspect_plugin_source(const std::string& data_dir, const fs::path& source) {
    InspectOutcome outcome;
    std::error_code ec;
    std::optional<ExtractedZip> extracted;
    fs::path root = source;
    if (fs::is_regular_file(source, ec) && is_zip(source)) {
        std::string error;
        extracted = extract_plugin_zip(data_dir, source, {}, &error);
        if (!extracted) {
            outcome.error = error;
            return outcome;
        }
        root = extracted->plugin_root;
    } else if (!fs::is_directory(source, ec)) {
        outcome.error = "the path is neither a plugin folder nor a .zip file";
        return outcome;
    }
    std::vector<ManifestDiagnostic> diagnostics;
    auto plugin = load_plugin_at(data_dir, root, nullptr, &diagnostics);
    outcome.diagnostics = manifest_diagnostics_to_json(diagnostics);
    if (plugin) {
        outcome.ok = true;
        outcome.report = build_plugin_report(*plugin);
        outcome.report["dev"] = false;
        if (auto existing = find_installed_plugin(data_dir, plugin->name)) {
            outcome.report["installedVersion"] = existing->version;
        }
    } else {
        outcome.error = first_error(diagnostics, "the folder is not a valid plugin");
    }
    if (extracted) remove_tree_quietly(extracted->temp_dir);
    return outcome;
}

bool uninstall_plugin(const std::string& data_dir,
                      const std::string& name,
                      bool purge_data,
                      std::string* error) {
    const auto existing = find_installed_plugin(data_dir, name);
    if (!existing) {
        if (error) *error = "plugin is not installed: " + name;
        return false;
    }
    // 预装插件从官方目录更新后来源变成 official;卸载时同样记下,否则下次启动的预装同步会把它装回来。
    const bool dismiss = existing->source_type == "bundled" || existing->source_type == "official";
    if (!erase_installed_plugin(data_dir, name, dismiss, error)) {
        return false;
    }
    // 选项随安装记录一起删掉,凭据库里的敏感值也不留。
    erase_plugin_secrets(data_dir, *existing);
    remove_tree_quietly(path_from_utf8(plugin_cache_root(data_dir)) / path_from_utf8(name));
    if (purge_data) remove_tree_quietly(path_from_utf8(plugin_data_dir(data_dir, name)));
    invalidate_process_plugin_catalog();
    LOG_INFO("[plugins] uninstalled " + name);
    return true;
}

namespace {

json optional_bool(const std::map<std::string, bool>& values, const std::string& name) {
    auto it = values.find(name);
    return it == values.end() ? json() : json(it->second);
}

void add_layer_fields(json& report, const InstalledPlugin& record,
                      const WorkspacePluginSettings& workspace) {
    const auto effective = effective_plugin_enabled(record.enabled, workspace, record.name);
    report["enabled"] = effective.enabled;
    report["userEnabled"] = record.enabled;
    report["projectEnabled"] = optional_bool(workspace.project, record.name);
    report["localEnabled"] = optional_bool(workspace.local, record.name);
    report["enabledSource"] = to_string(effective.source);
}

} // namespace

json list_installed_plugin_reports(const std::string& data_dir, const std::string& cwd) {
    json out = json::array();
    const auto workspace = cwd.empty() ? WorkspacePluginSettings{}
                                       : read_workspace_plugin_settings(cwd, data_dir);
    const auto pending_hooks = pending_plugin_hook_counts();
    for (const auto& record : read_plugin_store(data_dir).plugins) {
        const fs::path root = path_from_utf8(record.install_path);
        std::vector<ManifestDiagnostic> diagnostics;
        auto plugin = load_plugin_at(data_dir, root, &record, &diagnostics);
        json report;
        if (plugin) {
            report = report_with_record(*plugin, record);
        } else {
            report = {
                {"name", record.name},
                {"displayName", record.name},
                {"version", record.version},
                {"source", {{"type", record.source_type}, {"ref", record.source_ref}}},
                {"broken", true},
                {"diagnostics", manifest_diagnostics_to_json(diagnostics)},
            };
        }
        add_layer_fields(report, record, workspace);
        if (report.contains("hooks") && report["hooks"].is_object()) {
            const auto pending = pending_hooks.find(record.name);
            report["hooks"]["pending"] = pending == pending_hooks.end() ? 0 : pending->second;
        }
        out.push_back(std::move(report));
    }
    return out;
}

std::optional<json> installed_plugin_report(const std::string& data_dir,
                                            const std::string& name,
                                            const std::string& cwd) {
    for (auto& report : list_installed_plugin_reports(data_dir, cwd)) {
        if (report.value("name", std::string{}) == name) return report;
    }
    return std::nullopt;
}

json workspace_plugin_settings_report(const std::string& data_dir, const std::string& cwd) {
    if (cwd.empty()) return nullptr;
    const auto workspace = read_workspace_plugin_settings(cwd, data_dir);
    if (workspace.project_root.empty()) return nullptr;
    const auto state = read_plugin_store(data_dir);
    std::set<std::string> missing;
    for (const auto* layer : {&workspace.project, &workspace.local}) {
        for (const auto& [name, enabled] : *layer) {
            if (!enabled) continue;
            const bool installed = std::any_of(state.plugins.begin(), state.plugins.end(),
                [&name](const InstalledPlugin& p) { return p.name == name; });
            if (!installed) missing.insert(name);
        }
    }
    return json{
        {"projectRoot", path_to_utf8_generic(path_from_utf8(workspace.project_root))},
        {"projectSettings", path_to_utf8_generic(path_from_utf8(workspace.project_settings_path))},
        {"localSettings", path_to_utf8_generic(path_from_utf8(workspace.local_settings_path))},
        {"missing", std::vector<std::string>(missing.begin(), missing.end())},
    };
}

int trust_installed_plugin_hooks(const std::string& plugin_name, std::string* error) {
    const std::string path = default_hook_trust_state_path();
    std::string load_error;
    HookTrustStore store = load_hook_trust_store_from_path(path, &load_error);
    HookLoadOptions options;
    options.include_project_sources = false;
    const auto snapshot = load_hook_registry(options, &store);
    int trusted = 0;
    for (const auto& hook : snapshot.hooks) {
        if (hook.plugin_name != plugin_name || hook.skipped) continue;
        if (hook.trust_status != HookTrustStatus::PendingReview) continue;
        trust_hook_definition(store, hook);
        ++trusted;
    }
    if (trusted > 0 && !save_hook_trust_store_to_path(store, path, error)) return -1;
    return trusted;
}

std::map<std::string, int> pending_plugin_hook_counts() {
    std::map<std::string, int> counts;
    if (!process_plugin_catalog_enabled()) return counts;
    std::string load_error;
    const HookTrustStore store = load_hook_trust_store_from_path(default_hook_trust_state_path(), &load_error);
    HookLoadOptions options;
    options.include_project_sources = false;
    for (const auto& hook : load_hook_registry(options, &store).hooks) {
        if (hook.plugin_name.empty() || hook.skipped) continue;
        if (hook.trust_status == HookTrustStatus::PendingReview) ++counts[hook.plugin_name];
    }
    return counts;
}

void remove_orphaned_plugin_versions(const std::string& data_dir) {
    const auto state = read_plugin_store(data_dir);
    const fs::path cache_root = path_from_utf8(plugin_cache_root(data_dir));
    std::error_code ec;
    if (!fs::is_directory(cache_root, ec)) return;
    const auto now = fs::file_time_type::clock::now();
    for (fs::directory_iterator plugin_it(cache_root, ec), end; !ec && plugin_it != end;
         plugin_it.increment(ec)) {
        if (!plugin_it->is_directory(ec)) continue;
        const std::string folder = path_to_utf8(plugin_it->path().filename());
        if (!folder.empty() && folder.front() == '.') {
            const auto age = now - fs::last_write_time(plugin_it->path(), ec);
            if (!ec && age > std::chrono::minutes(10)) remove_tree_quietly(plugin_it->path());
            continue;
        }
        const auto record = std::find_if(state.plugins.begin(), state.plugins.end(),
                                         [&folder](const InstalledPlugin& p) { return p.name == folder; });
        for (fs::directory_iterator version_it(plugin_it->path(), ec), vend; !ec && version_it != vend;
             version_it.increment(ec)) {
            if (record != state.plugins.end() &&
                path_from_utf8(record->install_path) == version_it->path()) {
                continue;
            }
            const auto age = now - fs::last_write_time(version_it->path(), ec);
            if (!ec && age > std::chrono::minutes(10)) remove_tree_quietly(version_it->path());
        }
    }
}

} // namespace acecode::plugins
