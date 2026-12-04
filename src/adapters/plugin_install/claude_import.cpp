#include "plugin_install/claude_import.hpp"

#include "plugins/plugin_manifest.hpp"
#include "utils/encoding.hpp"
#include "utils/paths.hpp"
#include "utils/state_file.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace acecode::plugins {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string resolve_claude_home(const std::string& claude_home) {
    return claude_home.empty() ? default_claude_home() : claude_home;
}

// installed_plugins.json v2:{"version":2,"plugins":{"id":[记录...]}};
// v1:{"plugins":{"id":{记录}}}。同一插件多条记录时优先用户级,其次最近更新的。
std::optional<json> pick_record(const json& value) {
    if (value.is_object()) return std::make_optional(value);
    if (!value.is_array() || value.empty()) return std::nullopt;
    std::optional<json> best;
    for (const auto& entry : value) {
        if (!entry.is_object()) continue;
        if (!best) {
            best = entry;
            continue;
        }
        const bool entry_user = entry.value("scope", std::string{}) == "user";
        const bool best_user = best->value("scope", std::string{}) == "user";
        if (entry_user != best_user) {
            if (entry_user) best = entry;
            continue;
        }
        if (entry.value("lastUpdated", std::string{}) > best->value("lastUpdated", std::string{})) {
            best = entry;
        }
    }
    return best;
}

} // namespace

std::string default_claude_home() {
    const std::string env = getenv_utf8("CLAUDE_CONFIG_DIR");
    if (!env.empty()) return env;
    return expand_path("~/.claude");
}

json claude_candidate_to_json(const ClaudePluginCandidate& candidate) {
    json out = {
        {"id", candidate.id},
        {"name", candidate.name},
        {"marketplace", candidate.marketplace},
        {"version", candidate.version},
        {"scope", candidate.scope},
        {"path", candidate.install_path},
        {"exists", candidate.exists},
        {"acecodeName", candidate.acecode_name},
        {"imported", candidate.imported},
    };
    out["enabledInClaude"] = candidate.enabled_in_claude ? json(*candidate.enabled_in_claude) : json();
    return out;
}

std::vector<ClaudePluginCandidate> list_claude_plugins(const std::string& data_dir,
                                                       const std::string& claude_home) {
    std::vector<ClaudePluginCandidate> out;
    const fs::path home = path_from_utf8(resolve_claude_home(claude_home));
    const json installed = read_state_json_at(path_to_utf8(home / "plugins" / "installed_plugins.json"));
    if (!installed.is_object() || !installed.contains("plugins") || !installed["plugins"].is_object()) {
        return out;
    }
    const json settings = read_state_json_at(path_to_utf8(home / "settings.json"));
    const json enabled = settings.is_object() && settings.contains("enabledPlugins") &&
                                 settings["enabledPlugins"].is_object()
                             ? settings["enabledPlugins"]
                             : json::object();
    const auto store = read_plugin_store(data_dir);
    const json& plugins = installed["plugins"];
    for (auto it = plugins.begin(); it != plugins.end(); ++it) {
        auto record = pick_record(it.value());
        if (!record) continue;
        ClaudePluginCandidate candidate;
        candidate.id = it.key();
        const auto at = candidate.id.find('@');
        candidate.name = candidate.id.substr(0, at);
        candidate.marketplace = at == std::string::npos ? std::string{} : candidate.id.substr(at + 1);
        candidate.version = record->value("version", std::string{});
        candidate.scope = record->value("scope", std::string{});
        candidate.install_path = record->value("installPath", std::string{});
        std::error_code ec;
        candidate.exists = !candidate.install_path.empty() &&
                           fs::is_directory(path_from_utf8(candidate.install_path), ec);
        if (enabled.contains(candidate.id) && enabled[candidate.id].is_boolean()) {
            candidate.enabled_in_claude = enabled[candidate.id].get<bool>();
        }
        candidate.acecode_name = candidate.exists
            ? [&candidate]() {
                  auto manifest = load_plugin_manifest(path_from_utf8(candidate.install_path));
                  return manifest.manifest ? manifest.manifest->name
                                           : normalize_plugin_name(candidate.name);
              }()
            : normalize_plugin_name(candidate.name);
        candidate.imported = std::any_of(
            store.plugins.begin(), store.plugins.end(),
            [&candidate](const InstalledPlugin& p) { return p.name == candidate.acecode_name; });
        out.push_back(std::move(candidate));
    }
    std::sort(out.begin(), out.end(), [](const ClaudePluginCandidate& a, const ClaudePluginCandidate& b) {
        return a.id < b.id;
    });
    return out;
}

InstallOutcome import_claude_plugin(const std::string& data_dir,
                                    const std::string& id,
                                    const std::string& claude_home) {
    for (const auto& candidate : list_claude_plugins(data_dir, claude_home)) {
        if (candidate.id != id && candidate.name != id) continue;
        if (!candidate.exists) {
            InstallOutcome outcome;
            outcome.error = "the Claude Code install folder no longer exists: " + candidate.install_path;
            return outcome;
        }
        InstallRequest request;
        request.source_type = "claude";
        request.source_ref = candidate.id;
        // 在 Claude Code 里被明确停用的插件,导入后也是停用(带 stdio MCP 的插件一启用就会运行程序)。
        if (candidate.enabled_in_claude && !*candidate.enabled_in_claude && !candidate.imported) {
            request.enabled = false;
        }
        return install_plugin_from_directory(data_dir, path_from_utf8(candidate.install_path), request);
    }
    InstallOutcome outcome;
    outcome.error = "Claude Code has no installed plugin named " + id;
    return outcome;
}

} // namespace acecode::plugins
