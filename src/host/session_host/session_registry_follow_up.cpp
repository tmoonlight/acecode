// SessionRegistry 的输入框预测消息:回合正常结束时生成一次并存盘,之后打开会话只读
// 存盘结果、不再调用模型。单独成文件让 session_registry.cpp 保持在行数基线内。
#include "session_registry.hpp"

#include "session/session_storage.hpp"
#include "session_model_resolution.hpp"

namespace acecode {

// 只给网页里由人驱动的主会话生成:子代理、定时任务与 headless 没有人看输入框;
// 消息通道发来的回合在生成时按最后一条用户消息再排除一次。
void SessionRegistry::start_follow_up_prompt(const std::string& id, const std::string& status) {
    if (status != "completed" || shutting_down_.load() || deps_.session_surface != "daemon") return;
    const auto config = session_model_detail::snapshot_model_config(deps_).config;
    if (!config || !config->web_ui.follow_up_prompts) return;
    const auto entry = acquire(id);
    if (!entry || !entry->sm || !entry->parent_session_id.empty() || entry->loop_execution) return;
    FollowUpGenerationRequest request;
    request.session_id = id;
    request.transcript_path = SessionStorage::session_path(entry->sm->current_project_dir(), id);
    request.model_name = entry->model_binding ? entry->model_binding->state_snapshot().name : std::string{};
    request.config = config;
    follow_up_prompts_.start(std::move(request));
}

} // namespace acecode
