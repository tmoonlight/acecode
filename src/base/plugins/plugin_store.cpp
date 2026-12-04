#include "plugins/plugin_store.hpp"

#include "utils/state_file.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace acecode::plugins {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

json registry_plugins(const json& state) {
    if (state.is_object() && state.contains("plugins") && state["plugins"].is_object()) {
        return state["plugins"];
    }
    return json::object();
}

// 带跨进程锁的「读-改-写」,保证 version / plugins 两个键存在。
bool mutate_registry(const std::string& data_dir,
                     const std::function<bool(json&)>& mutate,
                     std::string* error) {
    std::error_code ec;
    fs::create_directories(path_from_utf8(plugins_home_dir(data_dir)), ec);
    auto result = update_state_json_at(plugin_registry_path(data_dir), [&mutate](json& state) {
        if (!state.is_object()) state = json::object();
        if (!state.contains("plugins") || !state["plugins"].is_object()) {
            state["plugins"] = json::object();
        }
        state["version"] = 1;
        return mutate(state);
    });
    if (!result && error && error->empty()) *error = "cannot write the plugin registry";
    return static_cast<bool>(result);
}

} // namespace

std::string plugins_home_dir(const std::string& data_dir) {
    return path_to_utf8(path_from_utf8(data_dir) / "plugins");
}

std::string plugin_registry_path(const std::string& data_dir) {
    return path_to_utf8(path_from_utf8(data_dir) / "plugins" / "installed.json");
}

std::string plugin_cache_root(const std::string& data_dir) {
    return path_to_utf8(path_from_utf8(data_dir) / "plugins" / "cache");
}

std::string plugin_data_dir(const std::string& data_dir, const std::string& name) {
    return path_to_utf8(path_from_utf8(data_dir) / "plugins" / "data" / path_from_utf8(name));
}

json installed_plugin_to_json(const InstalledPlugin& plugin) {
    return json{
        {"version", plugin.version},
        {"path", plugin.install_path},
        {"enabled", plugin.enabled},
        {"options", plugin.options.is_object() ? plugin.options : json::object()},
        {"source", {{"type", plugin.source_type}, {"ref", plugin.source_ref}}},
        {"installed_at", plugin.installed_at},
        {"updated_at", plugin.updated_at},
    };
}

InstalledPlugin installed_plugin_from_json(const std::string& name, const json& value) {
    InstalledPlugin plugin;
    plugin.name = name;
    if (!value.is_object()) return plugin;
    plugin.version = value.value("version", std::string{});
    plugin.install_path = value.value("path", std::string{});
    plugin.enabled = value.value("enabled", true);
    if (value.contains("options") && value["options"].is_object()) plugin.options = value["options"];
    if (value.contains("source") && value["source"].is_object()) {
        plugin.source_type = value["source"].value("type", std::string{});
        plugin.source_ref = value["source"].value("ref", std::string{});
    }
    plugin.installed_at = value.value("installed_at", std::string{});
    plugin.updated_at = value.value("updated_at", std::string{});
    return plugin;
}

PluginStoreState read_plugin_store(const std::string& data_dir) {
    PluginStoreState state;
    const json raw = read_state_json_at(plugin_registry_path(data_dir));
    const json plugins = registry_plugins(raw);
    for (auto it = plugins.begin(); it != plugins.end(); ++it) {
        if (!is_valid_plugin_name(it.key())) continue;
        auto plugin = installed_plugin_from_json(it.key(), it.value());
        if (plugin.install_path.empty()) continue;
        state.plugins.push_back(std::move(plugin));
    }
    std::sort(state.plugins.begin(), state.plugins.end(),
              [](const InstalledPlugin& a, const InstalledPlugin& b) { return a.name < b.name; });
    if (raw.is_object() && raw.contains("dismissed_bundled") && raw["dismissed_bundled"].is_array()) {
        for (const auto& item : raw["dismissed_bundled"]) {
            if (item.is_string()) state.dismissed_bundled.push_back(item.get<std::string>());
        }
    }
    return state;
}

std::optional<InstalledPlugin> find_installed_plugin(const std::string& data_dir,
                                                     const std::string& name) {
    for (auto& plugin : read_plugin_store(data_dir).plugins) {
        if (plugin.name == name) return plugin;
    }
    return std::nullopt;
}

bool put_installed_plugin(const std::string& data_dir,
                          const InstalledPlugin& plugin,
                          std::string* error) {
    if (!is_valid_plugin_name(plugin.name)) {
        if (error) *error = "invalid plugin name";
        return false;
    }
    return mutate_registry(data_dir, [&plugin](json& state) {
        state["plugins"][plugin.name] = installed_plugin_to_json(plugin);
        if (state.contains("dismissed_bundled") && state["dismissed_bundled"].is_array()) {
            auto& dismissed = state["dismissed_bundled"];
            dismissed.erase(std::remove(dismissed.begin(), dismissed.end(), json(plugin.name)),
                            dismissed.end());
        }
        return true;
    }, error);
}

bool set_plugin_enabled(const std::string& data_dir,
                        const std::string& name,
                        bool enabled,
                        std::string* error) {
    bool found = false;
    const bool ok = mutate_registry(data_dir, [&name, enabled, &found](json& state) {
        auto& plugins = state["plugins"];
        if (!plugins.contains(name) || !plugins[name].is_object()) return false;
        found = true;
        plugins[name]["enabled"] = enabled;
        return true;
    }, error);
    if (ok && !found && error) *error = "plugin is not installed: " + name;
    return ok && found;
}

bool set_plugin_options(const std::string& data_dir,
                        const std::string& name,
                        const json& options,
                        std::string* error) {
    bool found = false;
    const bool ok = mutate_registry(data_dir, [&name, &options, &found](json& state) {
        auto& plugins = state["plugins"];
        if (!plugins.contains(name) || !plugins[name].is_object()) return false;
        found = true;
        plugins[name]["options"] = options.is_object() ? options : json::object();
        return true;
    }, error);
    if (ok && !found && error) *error = "plugin is not installed: " + name;
    return ok && found;
}

bool erase_installed_plugin(const std::string& data_dir,
                            const std::string& name,
                            bool dismiss_bundled,
                            std::string* error) {
    bool found = false;
    const bool ok = mutate_registry(data_dir, [&name, dismiss_bundled, &found](json& state) {
        auto& plugins = state["plugins"];
        if (plugins.contains(name)) {
            plugins.erase(name);
            found = true;
        }
        if (dismiss_bundled) {
            if (!state.contains("dismissed_bundled") || !state["dismissed_bundled"].is_array()) {
                state["dismissed_bundled"] = json::array();
            }
            auto& dismissed = state["dismissed_bundled"];
            if (std::find(dismissed.begin(), dismissed.end(), json(name)) == dismissed.end()) {
                dismissed.push_back(name);
            }
            found = true;
        }
        return found;
    }, error);
    if (ok && !found && error) *error = "plugin is not installed: " + name;
    return ok && found;
}

json effective_plugin_options(const PluginManifest& manifest, const json& stored) {
    json out = json::object();
    for (const auto& option : manifest.user_config) {
        if (option.sensitive) continue;
        if (stored.is_object() && stored.contains(option.key)) {
            out[option.key] = stored[option.key];
        } else if (!option.default_value.is_null()) {
            out[option.key] = option.default_value;
        } else if (option.type == "boolean") {
            out[option.key] = false;
        }
    }
    return out;
}

std::optional<json> validate_plugin_option_values(const PluginManifest& manifest,
                                                  const json& values,
                                                  std::string* error) {
    if (!values.is_object()) {
        if (error) *error = "options must be an object";
        return std::nullopt;
    }
    json out = json::object();
    for (auto it = values.begin(); it != values.end(); ++it) {
        const auto found = std::find_if(
            manifest.user_config.begin(), manifest.user_config.end(),
            [&it](const UserConfigOption& option) { return option.key == it.key(); });
        if (found == manifest.user_config.end()) {
            if (error) *error = "unknown option: " + it.key();
            return std::nullopt;
        }
        if (found->sensitive) {
            if (error) *error = "sensitive options are not supported yet: " + it.key();
            return std::nullopt;
        }
        const json& value = it.value();
        if (found->type == "boolean") {
            if (!value.is_boolean()) {
                if (error) *error = "option " + it.key() + " must be true or false";
                return std::nullopt;
            }
        } else if (found->type == "number") {
            if (!value.is_number()) {
                if (error) *error = "option " + it.key() + " must be a number";
                return std::nullopt;
            }
            const double number = value.get<double>();
            if (!std::isfinite(number) || (found->min && number < *found->min) ||
                (found->max && number > *found->max)) {
                if (error) *error = "option " + it.key() + " is out of range";
                return std::nullopt;
            }
        } else if (found->multiple) {
            if (!value.is_array() || !std::all_of(value.begin(), value.end(),
                                                  [](const json& v) { return v.is_string(); })) {
                if (error) *error = "option " + it.key() + " must be a list of strings";
                return std::nullopt;
            }
        } else if (!value.is_string()) {
            if (error) *error = "option " + it.key() + " must be a string";
            return std::nullopt;
        } else if (value.get<std::string>().size() > 4096) {
            if (error) *error = "option " + it.key() + " is too long";
            return std::nullopt;
        }
        out[it.key()] = value;
    }
    return out;
}

} // namespace acecode::plugins
