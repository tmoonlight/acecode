#include "plugins/plugin_settings.hpp"

#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_manifest.hpp"
#include "utils/atomic_file.hpp"
#include "utils/project_root.hpp"
#include "utils/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace acecode::plugins {

namespace fs = std::filesystem;
using nlohmann::json;

std::string plugin_file_fingerprint(const std::string& utf8_path) {
    const auto path = path_from_utf8(utf8_path);
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    if (ec) return "-";
    const auto size = fs::file_size(path, ec);
    return plugin_file_fingerprint(time, ec ? 0 : size);
}

std::string plugin_file_fingerprint(fs::file_time_type modified, std::uintmax_t size) {
    // libc++ uses a 128-bit file clock. Split before converting to nanoseconds
    // so clocks with an earlier epoch also retain their full subsecond precision.
    const auto elapsed = modified.time_since_epoch();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(elapsed);
    const auto remainder = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed - seconds);
    return std::to_string(seconds.count()) + ":" + std::to_string(remainder.count()) +
           ":" + std::to_string(size);
}

namespace {

constexpr std::uintmax_t kMaxSettingsBytes = 1024 * 1024;

// 缺失返回空对象;读不了或不是 JSON 对象返回 nullopt。
std::optional<json> read_settings_object(const fs::path& path) {
    std::error_code ec;
    if (!fs::exists(path, ec)) return json::object();
    const auto size = fs::file_size(path, ec);
    if (ec || size > kMaxSettingsBytes) return std::nullopt;
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    std::string text = buffer.str();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) return json::object();
    json value = json::parse(text, nullptr, false);
    if (value.is_discarded() || !value.is_object()) return std::nullopt;
    return value;
}

std::map<std::string, bool> enabled_map(const fs::path& path) {
    std::map<std::string, bool> out;
    auto value = read_settings_object(path);
    if (!value || !value->contains("enabledPlugins") || !(*value)["enabledPlugins"].is_object()) return out;
    const json& plugins = (*value)["enabledPlugins"];
    for (auto it = plugins.begin(); it != plugins.end(); ++it) {
        if (!it.value().is_boolean()) continue;
        const std::string name = plugin_name_from_setting_key(it.key());
        if (!name.empty()) out[name] = it.value().get<bool>();
    }
    return out;
}

bool same_directory(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    const auto ca = fs::weakly_canonical(a, ec);
    if (ec) return false;
    const auto cb = fs::weakly_canonical(b, ec);
    if (ec) return false;
    return ca == cb;
}

} // namespace

const char* to_string(PluginScope scope) {
    switch (scope) {
        case PluginScope::User: return "user";
        case PluginScope::Project: return "project";
        case PluginScope::Local: return "local";
    }
    return "user";
}

std::optional<PluginScope> parse_plugin_scope(const std::string& text) {
    if (text == "user" || text.empty()) return PluginScope::User;
    if (text == "project") return PluginScope::Project;
    if (text == "local") return PluginScope::Local;
    return std::nullopt;
}

std::string plugin_name_from_setting_key(const std::string& key) {
    const auto at = key.find('@');
    const std::string name = key.substr(0, at);
    return is_valid_plugin_name(name) ? name : normalize_plugin_name(name);
}

WorkspacePluginSettings read_workspace_plugin_settings(const std::string& cwd,
                                                       const std::string& data_dir) {
    WorkspacePluginSettings settings;
    auto root = resolve_project_root(cwd);
    if (!root) return settings;
    const fs::path acecode_dir = path_from_utf8(*root) / ".acecode";
    if (!data_dir.empty() && same_directory(acecode_dir, path_from_utf8(data_dir))) return settings;
    settings.project_root = *root;
    settings.project_settings_path = path_to_utf8(acecode_dir / "settings.json");
    settings.local_settings_path = path_to_utf8(acecode_dir / "settings.local.json");
    settings.project = enabled_map(path_from_utf8(settings.project_settings_path));
    settings.local = enabled_map(path_from_utf8(settings.local_settings_path));
    settings.fingerprint = *root + "|" + plugin_file_fingerprint(settings.project_settings_path) + "|" +
                           plugin_file_fingerprint(settings.local_settings_path);
    return settings;
}

EffectiveEnabled effective_plugin_enabled(bool user_enabled,
                                          const WorkspacePluginSettings& settings,
                                          const std::string& name) {
    EffectiveEnabled result{user_enabled, PluginScope::User};
    if (auto it = settings.project.find(name); it != settings.project.end()) {
        result = {it->second, PluginScope::Project};
    }
    if (auto it = settings.local.find(name); it != settings.local.end()) {
        result = {it->second, PluginScope::Local};
    }
    return result;
}

bool write_workspace_plugin_setting(const std::string& cwd,
                                    const std::string& data_dir,
                                    PluginScope scope,
                                    const std::string& name,
                                    std::optional<bool> value,
                                    std::string* error) {
    if (scope == PluginScope::User) {
        if (error) *error = "user scope is stored in the install record";
        return false;
    }
    if (!is_valid_plugin_name(name)) {
        if (error) *error = "invalid plugin name";
        return false;
    }
    const auto settings = read_workspace_plugin_settings(cwd, data_dir);
    if (settings.project_root.empty()) {
        if (error) *error = "this folder is not a workspace";
        return false;
    }
    const fs::path path = path_from_utf8(scope == PluginScope::Project ? settings.project_settings_path
                                                                       : settings.local_settings_path);
    auto document = read_settings_object(path);
    if (!document) {
        if (error) *error = path_to_utf8(path.filename()) + " is not a valid JSON object";
        return false;
    }
    json& root = *document;
    if (!root.contains("enabledPlugins") || !root["enabledPlugins"].is_object()) {
        root["enabledPlugins"] = json::object();
    }
    json& plugins = root["enabledPlugins"];
    // 去掉指向同一个插件的旧键(包括 Claude 的 "名字@市场" 写法),只留规范的一个。
    for (auto it = plugins.begin(); it != plugins.end();) {
        if (plugin_name_from_setting_key(it.key()) == name) {
            it = plugins.erase(it);
        } else {
            ++it;
        }
    }
    if (value) plugins[name] = *value;
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (!atomic_write_file(path_to_utf8(path), root.dump(2) + "\n")) {
        if (error) *error = "cannot write " + path_to_utf8(path);
        return false;
    }
    invalidate_process_plugin_catalog();
    return true;
}

} // namespace acecode::plugins
