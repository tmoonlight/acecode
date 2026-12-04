#include "plugin_install/plugin_install_tool.hpp"

#include "llm/tool_protocol_names.hpp"
#include "plugin_install/plugin_install.hpp"
#include "plugins/plugin_report.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>

namespace acecode::plugins {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr const char* kActivationSkill = "plugin-creator";
constexpr const char* kActivationHint =
    "the user wants to make, check, install or import a plugin, or turn a folder / zip / Claude Code "
    "plugin into an ACECode plugin (插件 / 做个插件 / 安装插件 / 导入插件 / 检查插件). Use the plugin tools "
    "instead of running the acecode command line, which may be a different ACECode build.";

json path_parameters(const char* description) {
    return {{"type", "object"},
            {"properties", {{"path", {{"type", "string"}, {"description", description}}}}},
            {"required", json::array({"path"})},
            {"additionalProperties", false}};
}

ToolResult failure(const std::string& message) {
    return ToolResult{"[Error] " + message, false};
}

std::string resolve_data_dir(const PluginToolOptions& options) {
    return options.data_dir.empty() ? get_acecode_dir() : options.data_dir;
}

// 相对路径按会话目录解析(一个 daemon 服务多个工作区,进程目录不代表会话)。
std::optional<fs::path> resolve_source(const std::string& arguments,
                                       const ToolContext& ctx,
                                       std::string* error) {
    const json args = json::parse(arguments, nullptr, false);
    if (!args.is_object() || !args.contains("path") || !args["path"].is_string() ||
        args["path"].get<std::string>().empty()) {
        if (error) *error = "path is required";
        return std::nullopt;
    }
    fs::path path = path_from_utf8(expand_path(args["path"].get<std::string>()));
    if (path.is_relative() && !ctx.cwd.empty()) path = path_from_utf8(ctx.cwd) / path;
    std::error_code ec;
    path = fs::absolute(path, ec).lexically_normal();
    if (ec || !fs::exists(path, ec)) {
        if (error) *error = "path does not exist: " + path_to_utf8(path);
        return std::nullopt;
    }
    return path;
}

bool is_zip_path(const fs::path& path) {
    std::string ext = path_to_utf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext == ".zip";
}

std::string report_text(const json& report, const json& diagnostics) {
    std::string text = format_plugin_report_text(report);
    for (const auto& d : diagnostics) {
        if (d.value("severity", std::string{}) == "warning") {
            text += "  warning: " + d.value("message", std::string{}) + "\n";
        }
    }
    return text;
}

bool has_hooks(const json& report) {
    return report.contains("hooks") && report["hooks"].is_object() &&
           report["hooks"].value("handlers", 0) > 0;
}

bool has_mcp(const json& report) {
    return report.contains("mcp") && report["mcp"].is_array() && !report["mcp"].empty();
}

std::string command_list(const json& report) {
    std::string out;
    for (const auto& command : report.value("commands", json::array())) {
        if (!out.empty()) out += ", ";
        out += "/" + command.value("name", std::string{});
    }
    return out;
}

} // namespace

ToolImpl create_inspect_plugin_tool(PluginToolOptions options) {
    ToolImpl tool;
    tool.definition.name = "inspect_plugin";
    tool.definition.description =
        "Check an ACECode / Claude Code plugin folder without installing it: its components, the "
        "programs it would run, and compatibility (converted / ignored / needs a fix / error). Load the "
        "plugin-creator skill first. Relative paths resolve against the session folder.";
    tool.definition.parameters = path_parameters("Plugin folder (absolute, ~, or relative to the session folder).");
    tool.is_read_only = true;
    tool.activation_skill = kActivationSkill;
    tool.activation_hint = kActivationHint;
    tool.execute = [options](const std::string& arguments, const ToolContext& ctx) {
        std::string error;
        const auto source = resolve_source(arguments, ctx, &error);
        if (!source) return failure(error);
        // 只读工具会被自动放行,不能为了检查往数据目录解压最多 512 MiB 的内容。
        if (is_zip_path(*source)) {
            return failure("this tool only checks folders; " + model_tool_name_for_native("install_plugin") +
                           " accepts a .zip directly.");
        }
        std::error_code ec;
        if (!fs::is_directory(*source, ec)) return failure("not a folder: " + path_to_utf8(*source));
        const auto outcome = inspect_plugin_source(resolve_data_dir(options), *source);
        if (!outcome.ok) {
            std::string text = "[Error] " + outcome.error + "\n";
            for (const auto& d : outcome.diagnostics) {
                text += "  " + d.value("severity", std::string{}) + ": " +
                        d.value("message", std::string{}) + "\n";
            }
            return ToolResult{text, false};
        }
        ToolResult result{report_text(outcome.report, outcome.diagnostics), true};
        result.metadata = {{"plugin", outcome.report.value("name", std::string{})}};
        return result;
    };
    return tool;
}

ToolImpl create_install_plugin_tool(PluginToolOptions options) {
    ToolImpl tool;
    tool.definition.name = "install_plugin";
    tool.definition.description =
        "Install or update a plugin (folder or .zip) into this running ACECode. It takes effect "
        "immediately: skills and /plugin:commands are available right away. Hook commands stay pending "
        "until the user trusts them in Settings > Hooks. Load the plugin-creator skill first and check the "
        "folder before installing. Relative paths resolve against the session folder.";
    tool.definition.parameters = path_parameters("Plugin folder or .zip (absolute, ~, or relative to the session folder).");
    tool.activation_skill = kActivationSkill;
    tool.activation_hint = kActivationHint;
    tool.loop_execution_refusal =
        "Installing plugins is not available while a scheduled task is running. Tell the user to install "
        "the plugin from the Plugins page instead (sidebar > Plugins > Add > Upload plugin).";
    tool.requires_serial_execution = true;
    tool.execute = [options](const std::string& arguments, const ToolContext& ctx) {
        std::string error;
        const auto source = resolve_source(arguments, ctx, &error);
        if (!source) return failure(error);
        if (ctx.abort_flag && ctx.abort_flag->load()) return failure("cancelled");
        InstallRequest request;
        // 无人值守的 goal 回合里没人看过确认:装上但停用,带 MCP 的插件不会就此启动程序。
        const bool unattended = ctx.goal_unattended_active && ctx.goal_unattended_active();
        if (unattended) request.enabled = false;
        const auto outcome = install_plugin_from_path(resolve_data_dir(options), *source, request);
        if (!outcome.ok) return failure(outcome.error);

        const json& report = outcome.report;
        if (outcome.record.enabled && (has_hooks(report) || has_mcp(report)) && options.after_change) {
            options.after_change();
        }
        LOG_INFO("[plugins] install_plugin tool installed " + outcome.record.name);

        std::string text = std::string(outcome.updated ? "Updated " : "Installed ") +
                           outcome.record.name + " " + outcome.record.version +
                           (outcome.record.enabled ? " (enabled)." : " (disabled).") + "\n";
        text += report_text(report, json::array());
        if (unattended) {
            text += "Installed disabled because nobody confirmed it in this unattended goal turn; "
                    "the user can enable it in Settings > Integrations > Plugins.\n";
        }
        const std::string commands = command_list(report);
        if (!commands.empty() && outcome.record.enabled) {
            text += "The user can run now: " + commands + "\n";
        }
        if (has_hooks(report)) {
            text += "Hook commands are pending review; ask the user to trust them in Settings > Hooks "
                    "(/hooks in the terminal UI) after reading what they run.\n";
        }
        ToolResult result{text, true};
        result.metadata = {{"plugin", outcome.record.name},
                           {"version", outcome.record.version},
                           {"enabled", outcome.record.enabled},
                           {"updated", outcome.updated}};
        return result;
    };
    return tool;
}

} // namespace acecode::plugins
