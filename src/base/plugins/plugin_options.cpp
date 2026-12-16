#include "plugins/plugin_options.hpp"

#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_secret_store.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <map>

namespace acecode::plugins {

using nlohmann::json;

namespace {

const UserConfigOption* find_option(const PluginManifest& manifest, const std::string& key) {
    const auto found = std::find_if(manifest.user_config.begin(), manifest.user_config.end(),
                                    [&key](const UserConfigOption& option) { return option.key == key; });
    return found == manifest.user_config.end() ? nullptr : &*found;
}

bool has_key(const std::vector<std::string>& keys, const std::string& key) {
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

PluginOptionsWrite failure(int status, const std::string& code, const std::string& error) {
    PluginOptionsWrite out;
    out.status = status;
    out.code = code;
    out.error = error;
    return out;
}

} // namespace

PluginOptionsWrite write_plugin_options(const std::string& data_dir,
                                        const std::string& name,
                                        const json& values) {
    const auto record = find_installed_plugin(data_dir, name);
    if (!record) return failure(404, "PLUGIN_NOT_FOUND", "plugin is not installed");
    const auto plugin = load_plugin_at(data_dir, path_from_utf8(record->install_path), &*record);
    if (!plugin) return failure(409, "PLUGIN_BROKEN", "plugin files cannot be read");
    std::string error;
    const auto validated = validate_plugin_option_values(plugin->manifest, values, &error);
    if (!validated) return failure(400, "BAD_OPTIONS", error);

    const json current = effective_plugin_options(plugin->manifest, record->options);
    json plain = json::object();
    std::map<std::string, std::string> secrets;
    for (auto it = validated->begin(); it != validated->end(); ++it) {
        const auto* option = find_option(plugin->manifest, it.key());
        if (option && option->sensitive) {
            secrets[it.key()] = it.value().get<std::string>();
        } else if (!current.contains(it.key()) || current[it.key()] != it.value()) {
            plain[it.key()] = it.value();
        }
    }

    std::vector<std::string> changed;
    for (auto it = plain.begin(); it != plain.end(); ++it) changed.push_back(it.key());
    std::vector<std::string> secret_set, secret_cleared;
    if (!secrets.empty()) {
        const auto store_id = plugin_secret_store_id(data_dir, true);
        if (store_id.empty()) return failure(500, "PLUGIN_SAVE_FAILED", "cannot write the plugin registry");
        const auto backend = plugin_secret_backend();
        for (const auto& [key, value] : secrets) {
            const auto entry = plugin_secret_key(store_id, name, key);
            std::optional<std::string> stored = std::string{};
            if (has_key(record->secret_keys, key)) stored = backend->read(data_dir, entry);
            if (!stored) return failure(500, "PLUGIN_SAVE_FAILED", "cannot read the credential store");
            if (*stored == value) continue;
            if (!backend->write(data_dir, entry, value)) {
                return failure(500, "PLUGIN_SAVE_FAILED", "cannot write the credential store");
            }
            changed.push_back(key);
            (value.empty() ? secret_cleared : secret_set).push_back(key);
        }
    }

    PluginOptionsWrite out;
    out.ok = true;
    out.revision = record->options_revision;
    if (changed.empty()) return out;
    std::sort(changed.begin(), changed.end());
    const auto apply = [&plain, &secret_set, &secret_cleared, &changed, &out](InstalledPlugin& next) {
        if (!next.options.is_object()) next.options = json::object();
        for (auto it = plain.begin(); it != plain.end(); ++it) next.options[it.key()] = it.value();
        for (const auto& key : secret_set) {
            if (!has_key(next.secret_keys, key)) next.secret_keys.push_back(key);
            next.options.erase(key);  // 万一还留着明文
        }
        for (const auto& key : secret_cleared) {
            next.secret_keys.erase(std::remove(next.secret_keys.begin(), next.secret_keys.end(), key),
                                   next.secret_keys.end());
        }
        out.revision = ++next.options_revision;
        next.options_changed = changed;
        return true;
    };
    const bool saved = update_installed_plugin(data_dir, name, apply, &error);
    if (!saved) return failure(500, "PLUGIN_SAVE_FAILED", error.empty() ? "cannot save options" : error);
    out.changed = std::move(changed);
    return out;
}

json read_plugin_secret_options(const std::string& data_dir,
                                const std::string& store_id,
                                const InstalledPlugin& record,
                                const PluginManifest& manifest) {
    json out = json::object();
    if (store_id.empty() || record.secret_keys.empty()) return out;
    const auto backend = plugin_secret_backend();
    for (const auto& key : record.secret_keys) {
        const auto* option = find_option(manifest, key);
        if (!option || !option->sensitive) continue;
        const auto value = backend->read(data_dir, plugin_secret_key(store_id, record.name, key));
        if (value && !value->empty()) out[key] = *value;
    }
    return out;
}

std::vector<std::string> migrate_plaintext_plugin_secrets(const std::string& data_dir,
                                                          const std::string& name,
                                                          const PluginManifest& manifest,
                                                          std::string* error) {
    const auto record = find_installed_plugin(data_dir, name);
    if (!record || !record->options.is_object()) return {};
    std::map<std::string, std::string> plaintext;
    for (const auto& option : manifest.user_config) {
        if (!option.sensitive || !record->options.contains(option.key)) continue;
        const json& value = record->options[option.key];
        plaintext[option.key] = value.is_string() ? value.get<std::string>() : std::string{};
    }
    if (plaintext.empty()) return {};
    std::vector<std::string> moved;
    std::vector<std::string> stored;
    const auto store_id = plugin_secret_store_id(data_dir, true);
    if (store_id.empty()) {
        if (error) *error = "cannot write the plugin registry";
        return {};
    }
    const auto backend = plugin_secret_backend();
    for (const auto& [key, value] : plaintext) {
        if (!value.empty() && value.size() <= kMaxSensitiveOptionBytes) {
            // 凭据库里已经有值(用户在设置页填过)时以凭据库为准,不拿旧明文覆盖。
            const auto entry = plugin_secret_key(store_id, name, key);
            const auto existing = has_key(record->secret_keys, key) ? backend->read(data_dir, entry)
                                                                     : std::optional<std::string>(std::string{});
            if (!existing) continue;  // 读不了凭据库:明文先留着,下次再搬
            if (existing->empty() && !backend->write(data_dir, entry, value)) continue;
            stored.push_back(key);
        }
        moved.push_back(key);
    }
    if (moved.empty()) return {};
    update_installed_plugin(data_dir, name, [&moved, &stored](InstalledPlugin& next) {
        for (const auto& key : moved) next.options.erase(key);
        for (const auto& key : stored) {
            if (!has_key(next.secret_keys, key)) next.secret_keys.push_back(key);
        }
        ++next.options_revision;
        next.options_changed = moved;
        return true;
    }, error);
    return moved;
}

void erase_plugin_secrets(const std::string& data_dir, const InstalledPlugin& record) {
    if (record.secret_keys.empty()) return;
    const auto store_id = plugin_secret_store_id(data_dir, false);
    if (store_id.empty()) return;
    const auto backend = plugin_secret_backend();
    for (const auto& key : record.secret_keys) {
        backend->erase(data_dir, plugin_secret_key(store_id, record.name, key));
    }
}

} // namespace acecode::plugins
