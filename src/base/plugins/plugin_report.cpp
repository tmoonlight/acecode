#include "plugins/plugin_report.hpp"

#include "plugins/plugin_icon.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <array>
#include <set>

namespace acecode::plugins {

using nlohmann::json;

namespace {

void add_item(json& list, const std::string& code, const std::string& detail = {}) {
    json item = {{"code", code}};
    if (!detail.empty()) item["detail"] = detail;
    for (const auto& existing : list) {
        if (existing == item) return;
    }
    list.push_back(std::move(item));
}

bool mentions_plugin_root(const std::string& text) {
    return text.find("${CLAUDE_PLUGIN_ROOT}") != std::string::npos ||
           text.find("${CLAUDE_PLUGIN_DATA}") != std::string::npos ||
           text.find("${PLUGIN_ROOT}") != std::string::npos;
}

json option_to_json(const UserConfigOption& option, const json& values,
                    const std::vector<std::string>& secret_keys) {
    json out = {
        {"key", option.key},
        {"type", option.type},
        {"title", option.title},
        {"description", option.description},
        {"required", option.required},
        {"sensitive", option.sensitive},
        {"multiple", option.multiple},
        {"default", option.default_value},
    };
    if (option.min) out["min"] = *option.min;
    if (option.max) out["max"] = *option.max;
    if (option.sensitive) {
        // 敏感值只写不读:报告(设置页、命令行、TUI、广播)只说填没填。
        out["value"] = json();
        out["hasValue"] = std::find(secret_keys.begin(), secret_keys.end(), option.key) != secret_keys.end();
        return out;
    }
    out["value"] = values.is_object() && values.contains(option.key) ? values[option.key] : json();
    return out;
}

json settings_action_to_json(const SettingsActionSpec& action, const json& trusted) {
    json out = {{"id", action.id}, {"title", action.title}, {"kind", action.kind}, {"hidden", action.hidden}};
    if (action.kind == "url") out["url"] = action.url;
    if (action.kind == "connector") out["action"] = action.action;
    if (action.kind == "page") {
        out["page"] = action.page;
        out["externalOrigins"] = action.external_origins;
    }
    if (action.kind == "command") {
        out["command"] = settings_action_command_line(action);
        out["resident"] = action.resident;
        out["timeoutMs"] = action.timeout_ms;
        out["trusted"] = trusted.is_object() && trusted.contains(action.id) &&
                         trusted[action.id] == settings_action_fingerprint(action);
    }
    return out;
}

} // namespace

bool is_dispatched_hook_event(const std::string& event) {
    static const std::array<const char*, 10> kEvents = {
        "SessionStart", "SessionTitleChanged", "UserPromptSubmit", "PreToolUse",
        "PermissionRequest", "PermissionResolved", "PostToolUse", "PreCompact",
        "PostCompact", "Stop"};
    return std::any_of(kEvents.begin(), kEvents.end(),
                       [&event](const char* known) { return event == known; });
}

bool hook_command_looks_posix_only(const std::string& command) {
    static const std::array<const char*, 16> kSignals = {
        "$(", "[ -", "[[ ", "printf ", "grep ", "/dev/null", "|| true", "; then",
        " fi", "$HOME", "$TOOL_", "${HOME", "#!/", ".sh\"", ".sh ", "export "};
    if (command.size() >= 3 && command.compare(command.size() - 3, 3, ".sh") == 0) return true;
    return std::any_of(kSignals.begin(), kSignals.end(), [&command](const char* signal) {
        return command.find(signal) != std::string::npos;
    });
}

json manifest_diagnostics_to_json(const std::vector<ManifestDiagnostic>& diagnostics) {
    json out = json::array();
    for (const auto& d : diagnostics) {
        out.push_back({{"severity", d.severity}, {"code", d.code}, {"message", d.message}});
    }
    return out;
}

json build_plugin_report(const LoadedPlugin& plugin) {
    const auto& manifest = plugin.manifest;
    const auto& components = plugin.components;
    json report = {
        {"name", plugin.name},
        {"displayName", manifest.display_name.empty() ? plugin.name : manifest.display_name},
        {"version", manifest.version},
        {"description", manifest.description},
        {"author", manifest.author},
        {"homepage", manifest.homepage},
        {"repository", manifest.repository},
        {"license", manifest.license},
        {"format", to_string(manifest.format)},
        {"manifest", manifest.manifest_path},
        {"root", path_to_utf8_generic(plugin.root)},
        {"dev", plugin.dev},
    };
    // 图标的版本,没有自带图标时是空串;图片本体走 /api/plugins/<名字>/icon。
    const auto icon = find_plugin_icon(plugin.root, manifest);
    report["icon"] = icon ? icon->version : std::string{};

    json skills = json::array();
    for (const auto& skill : components.skills) {
        skills.push_back({{"name", plugin_qualified_name(plugin.name, skill.name)}});
    }
    report["skills"] = std::move(skills);

    json commands = json::array();
    bool uses_root_variable = false;
    for (const auto& command : components.commands) {
        commands.push_back({
            {"name", plugin_qualified_name(plugin.name, command.name)},
            {"description", command.description},
            {"argumentHint", command.argument_hint},
        });
        uses_root_variable = uses_root_variable || mentions_plugin_root(command.body);
    }
    report["commands"] = std::move(commands);

    json agents = json::array();
    for (const auto& agent : components.agents) {
        agents.push_back({{"name", agent.name}, {"description", agent.description}});
    }
    report["agents"] = std::move(agents);

    json compat = {
        {"ok", json::array()},
        {"converted", json::array()},
        {"ignored", json::array()},
        {"needs_fix", json::array()},
    };

    std::set<std::string> hook_events;
    json hook_commands = json::array();
    int hook_handlers = 0;
    if (components.hooks.is_object() && components.hooks.contains("hooks") &&
        components.hooks["hooks"].is_object()) {
        const json& events = components.hooks["hooks"];
        for (auto it = events.begin(); it != events.end(); ++it) {
            const std::string event = it.key();
            if (!is_dispatched_hook_event(event)) {
                add_item(compat["ignored"], "hook_event", event);
                continue;
            }
            if (!it.value().is_array()) continue;
            for (const auto& group : it.value()) {
                if (!group.is_object() || !group.contains("hooks") || !group["hooks"].is_array()) continue;
                for (const auto& handler : group["hooks"]) {
                    if (!handler.is_object()) continue;
                    const std::string type = handler.value("type", std::string("command"));
                    if (type != "command") {
                        add_item(compat["ignored"], "hook_handler_type", event + ": " + type);
                        continue;
                    }
                    if (handler.value("async", false)) {
                        add_item(compat["ignored"], "hook_async", event);
                        continue;
                    }
                    const std::string command = handler.value("command", std::string{});
                    const std::string windows = handler.value("commandWindows", std::string{});
                    ++hook_handlers;
                    hook_events.insert(event);
                    hook_commands.push_back(windows.empty() ? command : windows);
                    uses_root_variable = uses_root_variable || mentions_plugin_root(command) ||
                                         mentions_plugin_root(windows);
                    if (command.find("$TOOL_INPUT") != std::string::npos ||
                        command.find("${TOOL_INPUT") != std::string::npos) {
                        add_item(compat["needs_fix"], "hook_tool_input_env", event);
                    }
#ifdef _WIN32
                    if (windows.empty() && hook_command_looks_posix_only(command)) {
                        add_item(compat["needs_fix"], "posix_hook", event);
                    }
#endif
                }
            }
        }
    }
    report["hooks"] = {
        {"events", json(std::vector<std::string>(hook_events.begin(), hook_events.end()))},
        {"handlers", hook_handlers},
        {"commands", std::move(hook_commands)},
    };

    json mcp = json::array();
    for (auto it = components.mcp_servers.begin(); it != components.mcp_servers.end(); ++it) {
        const json& server = it.value();
        json entry = {
            {"id", plugin_mcp_server_id(plugin.name, it.key())},
            {"transport", server.value("transport", std::string("stdio"))},
        };
        if (server.contains("command")) {
            std::string line = server.value("command", std::string{});
            if (server.contains("args") && server["args"].is_array()) {
                for (const auto& arg : server["args"]) {
                    if (arg.is_string()) line += " " + arg.get<std::string>();
                }
            }
            entry["command"] = substitute_plugin_variables(line, plugin);
        }
        if (server.contains("url")) {
            entry["url"] = server.value("url", std::string{}) + server.value("sse_endpoint", std::string{});
        }
        uses_root_variable = uses_root_variable || mentions_plugin_root(server.dump());
        mcp.push_back(std::move(entry));
    }
    report["mcp"] = std::move(mcp);

    json effects = json::array();
    for (const auto& effect : components.effects) {
        effects.push_back({
            {"name", effect.spec.name},
            {"events", effect.spec.events},
            {"durationMs", effect.spec.duration_ms},
            {"option", effect.spec.option},
        });
    }
    report["effects"] = std::move(effects);

    // 消息通道:command 是装好后会被拉起的命令行(用户点「连接」之后才运行)。
    json channels = json::array();
    for (const auto& channel : components.channels) {
        std::string line = channel.command;
        for (const auto& arg : channel.args) line += " " + arg;
        channels.push_back({{"name", channel.name}, {"label", channel.label}, {"command", line}});
    }
    report["channels"] = std::move(channels);

    json options = json::array();
    for (const auto& option : manifest.user_config) {
        options.push_back(option_to_json(option, plugin.options, plugin.record.secret_keys));
    }
    report["options"] = std::move(options);
    report["optionsRevision"] = plugin.record.options_revision;

    json actions = json::array();
    for (const auto& action : manifest.settings_actions) {
        actions.push_back(settings_action_to_json(action, plugin.record.trusted_actions));
    }
    report["actions"] = std::move(actions);
    for (const auto& problem : manifest.settings_action_problems) {
        add_item(compat["needs_fix"], "settings_action", problem);
    }

    if (!components.skills.empty()) add_item(compat["ok"], "skills", std::to_string(components.skills.size()));
    if (!components.commands.empty()) add_item(compat["ok"], "commands", std::to_string(components.commands.size()));
    if (hook_handlers > 0) add_item(compat["ok"], "hooks", std::to_string(hook_handlers));
    if (!components.mcp_servers.empty()) add_item(compat["ok"], "mcp", std::to_string(components.mcp_servers.size()));
    if (!components.effects.empty()) add_item(compat["ok"], "effects", std::to_string(components.effects.size()));
    if (!components.channels.empty()) add_item(compat["ok"], "channels", std::to_string(components.channels.size()));
    if (manifest.format == ManifestFormat::Claude || manifest.format == ManifestFormat::Codex ||
        manifest.format == ManifestFormat::AgentPlugins) {
        add_item(compat["converted"], "manifest_format", to_string(manifest.format));
    }
    if (uses_root_variable) add_item(compat["converted"], "plugin_root_variable");
    if (!components.agents.empty()) {
        add_item(compat["ignored"], "agents", std::to_string(components.agents.size()));
    }
    for (const auto& field : manifest.ignored_fields) add_item(compat["ignored"], "manifest_field", field);
    for (const auto& d : components.diagnostics) {
        if (d.code.rfind("MCP_", 0) == 0) add_item(compat["ignored"], "mcp_server", d.message);
        if (d.code == "CHANNEL_MANIFEST_INVALID") add_item(compat["needs_fix"], "channel_manifest", d.message);
    }
    report["compat"] = std::move(compat);

    std::vector<ManifestDiagnostic> diagnostics = components.diagnostics;
    report["diagnostics"] = manifest_diagnostics_to_json(diagnostics);
    return report;
}

namespace {

std::string compat_text(const std::string& code, const std::string& detail) {
    if (code == "skills") return detail + " skill(s)";
    if (code == "commands") return detail + " command(s)";
    if (code == "hooks") return detail + " hook command(s)";
    if (code == "mcp") return detail + " MCP server(s)";
    if (code == "effects") return detail + " effect(s)";
    if (code == "channels") return detail + " messaging channel(s)";
    if (code == "channel_manifest") return detail;
    if (code == "manifest_format") return "manifest written for " + detail;
    if (code == "plugin_root_variable") return "${CLAUDE_PLUGIN_ROOT} / ${CLAUDE_PLUGIN_DATA} are substituted";
    if (code == "agents") return detail + " subagent definition(s) in agents/ are not loaded yet";
    if (code == "manifest_field") return "\"" + detail + "\" is not supported";
    if (code == "hook_event") return detail + " hooks never run in ACECode";
    if (code == "hook_handler_type") return detail + " hooks are skipped (only command hooks run)";
    if (code == "hook_async") return detail + " async hooks are skipped";
    if (code == "settings_action") return "settingsActions: " + detail;
    if (code == "mcp_server") return detail;
    if (code == "posix_hook") return detail + " hook needs a POSIX shell; add \"commandWindows\" or use a script";
    if (code == "hook_tool_input_env") return detail + " hook reads $TOOL_INPUT; read the JSON on stdin instead";
    return detail.empty() ? code : code + ": " + detail;
}

void append_names(std::string& out, const char* label, const json& items) {
    if (!items.is_array() || items.empty()) return;
    out += std::string("  ") + label + ":";
    for (const auto& item : items) {
        out += " " + (item.is_object() ? item.value("name", item.value("id", std::string{})) : item.dump());
    }
    out += "\n";
}

} // namespace

std::string format_plugin_report_text(const json& report) {
    std::string out = report.value("name", std::string{}) + " " + report.value("version", std::string{});
    if (report.contains("enabled")) {
        out += report.value("enabled", true) ? "  [enabled" : "  [disabled";
        const std::string source = report.value("enabledSource", std::string("user"));
        out += source == "user" ? "]" : " by " + source + " settings]";
    }
    out += "\n";
    const std::string description = report.value("description", std::string{});
    if (!description.empty()) out += "  " + description + "\n";
    if (report.contains("source") && report["source"].is_object()) {
        out += "  source: " + report["source"].value("type", std::string{}) + " " +
               report["source"].value("ref", std::string{}) + "\n";
    }
    append_names(out, "skills", report.value("skills", json::array()));
    append_names(out, "commands", report.value("commands", json::array()));
    append_names(out, "mcp", report.value("mcp", json::array()));
    append_names(out, "effects", report.value("effects", json::array()));
    append_names(out, "channels", report.value("channels", json::array()));
    if (report.contains("hooks") && report["hooks"].is_object() && report["hooks"].value("handlers", 0) > 0) {
        out += "  hooks:";
        for (const auto& event : report["hooks"].value("events", json::array())) {
            out += " " + event.get<std::string>();
        }
        out += "\n";
        for (const auto& command : report["hooks"].value("commands", json::array())) {
            out += "    runs: " + command.get<std::string>() + "\n";
        }
    }
    for (const auto& channel : report.value("channels", json::array())) {
        out += "    runs: " + channel.value("command", std::string{}) + "\n";
    }
    for (const auto& server : report.value("mcp", json::array())) {
        if (server.contains("command")) out += "    runs: " + server.value("command", std::string{}) + "\n";
        if (server.contains("url")) out += "    connects: " + server.value("url", std::string{}) + "\n";
    }
    for (const auto& action : report.value("actions", json::array())) {
        out += "  action " + action.value("id", std::string{}) + " (" + action.value("kind", std::string{}) + ")";
        const std::string title = action.value("title", std::string{});
        if (!title.empty()) out += " " + title;
        out += "\n";
        if (action.contains("command")) out += "    runs: " + action.value("command", std::string{}) + "\n";
        if (action.contains("url")) out += "    opens: " + action.value("url", std::string{}) + "\n";
    }
    for (const auto& option : report.value("options", json::array())) {
        out += "  option " + option.value("key", std::string{}) + " (" + option.value("type", std::string{});
        if (option.value("sensitive", false)) {
            out += ", sensitive) " + std::string(option.value("hasValue", false) ? "is set" : "is not set") + "\n";
            continue;
        }
        out += ") = " + (option.contains("value") ? option["value"].dump() : std::string("null")) + "\n";
    }
    if (report.contains("compat") && report["compat"].is_object()) {
        const std::pair<const char*, const char*> groups[] = {
            {"converted", "converted"}, {"ignored", "ignored"}, {"needs_fix", "needs a fix"}};
        for (const auto& [key, label] : groups) {
            for (const auto& item : report["compat"].value(key, json::array())) {
                out += std::string("  ") + label + ": " +
                       compat_text(item.value("code", std::string{}), item.value("detail", std::string{})) + "\n";
            }
        }
    }
    for (const auto& d : report.value("diagnostics", json::array())) {
        if (d.value("severity", std::string{}) == "error") {
            out += "  error: " + d.value("message", std::string{}) + "\n";
        }
    }
    return out;
}

std::string format_plugin_list_text(const json& reports) {
    if (!reports.is_array() || reports.empty()) return "No plugins installed.\n";
    std::string out;
    for (const auto& report : reports) {
        out += report.value("enabled", true) ? "  on   " : "  off  ";
        out += report.value("name", std::string{});
        const std::string version = report.value("version", std::string{});
        if (!version.empty()) out += " " + version;
        if (report.value("broken", false)) out += "  (cannot be loaded)";
        const std::string source = report.value("enabledSource", std::string("user"));
        if (source != "user") out += "  [" + source + "]";
        const std::string description = report.value("description", std::string{});
        if (!description.empty()) out += "  - " + description;
        out += "\n";
    }
    return out;
}

} // namespace acecode::plugins
