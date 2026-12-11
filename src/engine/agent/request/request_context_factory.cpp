#include "request_context_factory.hpp"
#include "request_context_source.hpp"
#include "request_context.hpp"
#include "agent/approval/session_exec_security.hpp"
#include "agent/boundary/workspace_boundary.hpp"
#include "agent/hook_bridge/agent_hook_bridge.hpp"
#include "agent/model_step/active_model_view.hpp"
#include "agent/transcript/conversation_history.hpp"
#include "permissions/auto_review_prompt.hpp"
#include "permissions/permissions.hpp"
#include "prompt/prompt_environment.hpp"
#include "prompt/system_datetime.hpp"
#include "memory/memory_service.hpp"
#include "session/session_manager.hpp"
#include "session/session_storage.hpp"
#include <stdexcept>

namespace acecode::agent {
RequestContextOptions RequestContextFactory::options(
    const std::shared_ptr<LlmProvider>& provider) const {
    agent::RequestContextOptions options;
    options.system_prompt_override = source_.prompt_config.system_prompt_override;
    options.cwd = boundary_.cwd();
    options.skills = source_.skills;
    options.memory = source_.memory.get();
    // 记忆开关以记忆服务的运行时配置为准(设置页改了立即对新请求生效)。
    options.memory_config = source_.memory ? std::optional<MemoryConfig>(source_.memory->config())
                                           : source_.prompt_config.memory;
    if (session_manager_) {
        options.memory_session_key = session_manager_->current_session_id();
        if (!session_manager_->is_no_workspace()) {
            options.memory_project_dir = session_manager_->current_project_dir();
        }
        if (!session_manager_->memory_enabled() && options.memory_config) {
            options.memory_config->enabled = false;
        }
    } else if (!options.cwd.empty()) {
        options.memory_project_dir = SessionStorage::get_project_dir(options.cwd);
    }
    if (options.memory_session_key.empty()) options.memory_session_key = builder_.fallback_session_key();
    options.project_config = source_.prompt_config.project_instructions;
    options.custom_config = source_.prompt_config.custom_instructions;
    options.git_config = source_.prompt_config.git_context;
    if (source_.expert) options.expert = *source_.expert;
    options.expert_member = source_.expert_member;
    options.tool_policy = source_.tool_policy;
    options.context_window = context_window_.load(std::memory_order_relaxed);
    const agent::ActiveModelView model(provider, options.context_window, source_.runtime);
    options.model = model.prompt_state();
    options.can_read_images = model.can_read_images();
    options.loop_active = source_.loop.active;
    options.loop_context = source_.loop.system_context;
    options.delegate_context = source_.delegate_context;
    // 画图说明:子会话(spawn_subagent 子代理与网状子 agent 都带父会话 id)的回复由父
    // 会话转述,群聊代答的回复发往 IM 群,都不需要;降为 None。
    options.diagram_surface = source_.prompt_config.diagram_surface;
    options.inline_visuals_enabled =
        source_.prompt_config.inline_visuals && source_.prompt_config.inline_visuals->enabled;
    if (!source_.delegate_context.empty() ||
        (session_manager_ && !session_manager_->current_parent_session_id().empty())) {
        options.diagram_surface = DiagramSurface::None;
    }
    options.swarm = source_.swarm;
    options.environment = source_.runtime.prompt_environment();
    options.sandbox.description = security_.sandbox_prompt_description(session_manager_);
    options.folders = boundary_.system_prompt_workspace_folders(session_manager_);
    if (session_manager_) {
        const auto info = session_manager_->active_worktree();
        options.worktree = {info.active(), info.worktree_path, info.worktree_branch,
                            info.original_cwd, info.inherited};
    }
    options.skill_usage = source_.skill_usage;
    options.skill_idle_days = source_.skill_idle_days;
    if (permissions_.mode() == PermissionMode::Plan) {
        options.plan_context = detail::build_plan_mode_context_prompt(
            session_manager_, tools_.is_allowed("AskUserQuestion", &source_.tool_policy),
            tools_.is_allowed("ExitPlanMode", &source_.tool_policy), source_.runtime.mtime_tracker());
    }
    // 自动模式（试验）的说明只在该模式打开时给;切走后这个分节变空,请求构造器
    // 追加一条「不再生效」把它收回。静态 system prompt 不受影响。
    if (permissions_.mode() == PermissionMode::AutoReview) {
        options.auto_review_context = auto_review::main_model_guidance();
    }
    if (!source_.prompt_config.next_step_box &&
        tools_.is_allowed("task_complete", &source_.tool_policy)) {
        options.next_step_context = detail::build_next_step_box_off_context_prompt();
    }
    // 消息通道把图转成静态图片时告诉模型(按最近一条用户发言判断;从网页发言后这个分节自动收回)。
    if (options.diagram_surface == DiagramSurface::Web &&
        detail::latest_user_message_gets_still_figures(history_.view())) {
        options.channel_figures_context = detail::build_channel_figures_context_prompt();
    }
    // 日期放在请求上下文里而不是静态 system prompt:一天只变一次,跨天时追加一条
    // 更新,缓存前缀不动(做法同 opencode 的 Today's date / Today's date is now)。
    options.date_context = "Today's date: " + current_prompt_date();
    if (session_manager_) options.todos = session_manager_->current_todos();
    return options;
}

ApiRequestBundle RequestContextFactory::build(
    const std::shared_ptr<LlmProvider>& provider, bool emergency_profile) {
    auto inputs = builder_.capture(options(provider),
                                            history_.view(), emergency_profile);
    if (!emergency_profile) {
        inputs.hook_context = hooks_.drain_context();
    }
    auto bundle = builder_.build(std::move(inputs));
    for (const auto& record : bundle.context_records) {
        if (session_manager_ && !session_manager_->try_on_message(record)) {
            throw std::runtime_error("Could not persist request context; request was not sent.");
        }
        history_.append(record);
    }
    return bundle;
}
} // namespace acecode::agent
