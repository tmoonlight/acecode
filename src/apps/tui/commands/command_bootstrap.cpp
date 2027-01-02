#include "command_bootstrap.hpp"
#include "command_registry.hpp"
#include "builtin_commands.hpp"
#include "opencode_command_registry.hpp"
#include "skill_commands.hpp"
#include "swarm_mode_command.hpp"
#include "session_host/advisor_command.hpp"
#include "provider/session_model_binding.hpp"
#include "tui/tui_state.hpp"
#include "plugins_command.hpp"
#include "utils/logger.hpp"

namespace acecode::tui {

void register_slash_commands(CommandRegistry& cmd_registry,
                                    SkillRegistry& skill_registry,
                                    const AppConfig& config,
                                    const std::string& working_dir) {
    register_builtin_commands(cmd_registry);
    // builtin_commands.cpp 已到行数基线,新内置命令从这里注册。
    register_swarm_mode_command(cmd_registry);
    cmd_registry.register_command({"advisor", "Choose an advisor: /advisor [--full] <model> | off",
        [](CommandContext& ctx, const std::string& args) {
            const auto provider = ctx.model_binding ? ctx.model_binding->state_snapshot().provider : "";
            const auto text = ctx.session_manager
                ? run_advisor_command(*ctx.session_manager, ctx.config, provider, args).message
                : std::string("No active session.");
            {
                std::lock_guard<std::mutex> lock(ctx.state.mu);
                ctx.state.conversation.push_back({"system", text, false});
                ctx.state.chat_follow_tail = true;
            }
            if (ctx.post_event) ctx.post_event();
        }});
    const auto account = [](std::function<void()> CommandContext::*action) {
        return [action](CommandContext& ctx, const std::string&) { if (ctx.*action) (ctx.*action)(); };
    };
    cmd_registry.register_command({"login", "Sign in to ACECode and use the models of the account", account(&CommandContext::sign_in)});
    cmd_registry.register_command({"logout", "Sign out of ACECode on this computer", account(&CommandContext::sign_out)});
    register_plugins_command(cmd_registry);
    auto command_keys = register_opencode_commands_tracked(
        cmd_registry, config, working_dir);
    if (!command_keys.empty()) {
        LOG_INFO("[commands] Registered " + std::to_string(command_keys.size()) +
                 " opencode command slash command(s)");
    }
    auto keys = register_skill_commands_tracked(cmd_registry, skill_registry);
    if (!keys.empty()) {
        LOG_INFO("[skills] Registered " + std::to_string(keys.size()) +
                 " skill slash command(s)");
    }
}


} // namespace acecode::tui
