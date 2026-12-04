#include "plugins_command.hpp"

#include "opencode_command_registry.hpp"
#include "plugin_install/plugin_install.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_report.hpp"
#include "plugins/plugin_settings.hpp"
#include "plugins/plugin_store.hpp"
#include "skill_commands.hpp"
#include "skills/skill_registry.hpp"
#include "tool/mcp_manager.hpp"
#include "utils/paths.hpp"

#include <mutex>
#include <sstream>

namespace acecode {

namespace {

void emit(CommandContext& ctx, const std::string& text) {
    {
        std::lock_guard<std::mutex> lk(ctx.state.mu);
        ctx.state.conversation.push_back({"system", text, false});
        ctx.state.chat_follow_tail = true;
    }
    if (ctx.post_event) ctx.post_event();
}

std::string usage() {
    return "/plugins usage:\n"
           "  /plugins                 - List installed plugins\n"
           "  /plugins show <name>     - Show components and compatibility\n"
           "  /plugins enable <name> [project|local]   - Turn a plugin on\n"
           "  /plugins disable <name> [project|local]  - Turn a plugin off\n"
           "  /plugins reset <name> project|local      - Drop this workspace's override\n"
           "  (project = .acecode/settings.json, local = .acecode/settings.local.json)\n"
           "Install, remove and import with `acecode plugin help`.";
}

// 启停之后让本进程的技能命令、插件命令与 MCP 跟上;钩子在下次启动时生效。
void refresh_runtime(CommandContext& ctx) {
    plugins::invalidate_process_plugin_catalog();
    if (ctx.command_registry && ctx.skills) reload_skill_commands(*ctx.command_registry, *ctx.skills);
    if (ctx.command_registry) reload_opencode_commands(*ctx.command_registry, ctx.config, ctx.cwd);
    if (ctx.mcp_manager && ctx.tools) ctx.mcp_manager->reconcile_scope("", ctx.config.mcp_servers, *ctx.tools);
}

void cmd_plugins(CommandContext& ctx, const std::string& args) {
    std::istringstream in(args);
    std::string sub;
    std::string name;
    in >> sub >> name;
    const std::string data_dir = get_acecode_dir();
    if (sub.empty() || sub == "list") {
        emit(ctx, "Plugins:\n" + plugins::format_plugin_list_text(plugins::list_installed_plugin_reports(data_dir, ctx.cwd)));
        return;
    }
    if (sub == "help") {
        emit(ctx, usage());
        return;
    }
    if (name.empty()) {
        emit(ctx, usage());
        return;
    }
    if (sub == "show") {
        auto report = plugins::installed_plugin_report(data_dir, name, ctx.cwd);
        emit(ctx, report ? plugins::format_plugin_report_text(*report) : "Plugin is not installed: " + name);
        return;
    }
    if (sub == "enable" || sub == "disable" || sub == "reset") {
        std::string scope_text;
        in >> scope_text;
        const auto scope = plugins::parse_plugin_scope(scope_text);
        if (!scope || (sub == "reset" && *scope == plugins::PluginScope::User)) {
            emit(ctx, usage());
            return;
        }
        std::string error;
        bool ok = false;
        if (*scope == plugins::PluginScope::User) {
            ok = plugins::set_plugin_enabled(data_dir, name, sub == "enable", &error);
        } else {
            const std::optional<bool> value =
                sub == "reset" ? std::nullopt : std::optional<bool>(sub == "enable");
            ok = plugins::write_workspace_plugin_setting(ctx.cwd, data_dir, *scope, name, value, &error);
        }
        if (!ok) {
            emit(ctx, error);
            return;
        }
        refresh_runtime(ctx);
        const char* verb = sub == "enable" ? "Enabled " : sub == "disable" ? "Disabled " : "Reset ";
        emit(ctx, std::string(verb) + name + " (" + plugins::to_string(*scope) +
                      "). Hook changes apply after restart.");
        return;
    }
    emit(ctx, usage());
}

} // namespace

void register_plugins_command(CommandRegistry& registry) {
    registry.register_command({
        "plugins",
        "List, show, enable or disable plugins: /plugins [show|enable|disable] <name>",
        cmd_plugins,
    });
}

} // namespace acecode
