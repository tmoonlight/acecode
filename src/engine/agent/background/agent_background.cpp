// AgentLoop 的后台任务接线:会话级后台任务登记表的创建、完成通知进邮箱、
// 「转后台」请求,以及给界面(WS 事件 + TUI 回调)的状态变化。
#include "agent/agent_loop.hpp"
#include "agent/background/notice_mail.hpp"
#include "agent/mailbox/agent_mailbox.hpp"
#include "agent/transcript/transcript_writer.hpp"
#include "agent/worker/agent_task_queue.hpp"
#include "llm/message_predicates.hpp"
#include "permissions/interaction_mode.hpp"
#include "session/session_client.hpp"
#include "session/session_manager.hpp"
#include "tool/background_notice.hpp"
#include "tool/background_tasks.hpp"
#include "utils/time.hpp"

#include <utility>

namespace acecode {

namespace {
bool is_quiet_checkin(const nlohmann::json& task) {
    return task.is_object() && task.value("event", std::string{}) == "quiet";
}
} // namespace

void agent::complete_notice_mail(UserInput& input, const AgentMailbox& mailbox, bool recorded) {
    if (!is_background_task_metadata(input.metadata)) return;
    const auto stop = mailbox.last_stop();
    BackgroundDelivery delivery;
    delivery.delivered_at_ms = utils::now_epoch_ms();
    delivery.stopped_at_ms = stop.at_ms;
    delivery.stopped_by_user = stop.by_user;
    delivery.recorded = recorded;
    complete_background_notice(input.text, input.metadata[kBackgroundTaskMetadataKey], delivery);
}

void AgentLoop::install_background_tasks() {
    background_tasks_ = std::make_unique<BackgroundTaskRegistry>();
    BackgroundTaskRegistry::Sink sink;
    // 回调在登记表的泵线程上执行;AgentLoop 关闭(lifetime_ 撤销)后静默丢弃。
    sink.notify = [ref = lifetime_.ref(*this)](BackgroundNotice notice) {
        ref.with([notice = std::move(notice)](AgentLoop& loop) mutable {
            loop.deliver_background_notice(std::move(notice));
        });
    };
    sink.changed = [ref = lifetime_.ref(*this)](const BackgroundTaskInfo& info) {
        ref.with([payload = background_task_to_json(info)](AgentLoop& loop) {
            loop.emit_background_task_changed(payload);
        });
    };
    background_tasks_->connect(std::move(sink));
}

bool AgentLoop::request_background(BackgroundOrigin reason) {
    background_reason_.store(static_cast<int>(reason));
    background_generation_.fetch_add(1);
    return busy_.load();
}

void AgentLoop::stop_work(StopScope scope) {
    // 先按住邮箱再中止:已经排队的唤醒轮到时就不会再开回合。
    mailbox_->hold({utils::now_epoch_ms(), scope == StopScope::MainSession});
    abort();
    background_tasks_->stop_running(scope == StopScope::Subagent);
}

void AgentLoop::deliver_background_notice(BackgroundNotice notice) {
    if (is_quiet_checkin(notice.metadata)) {
        // 被停止的会话没有人会去看,不留记录。
        if (mailbox_->held()) return;
        // 「很久没有输出」只提醒正在跑的回合:为它叫醒空闲会话,等于没人操作时带着整个
        // 上下文反复请求模型(挂一夜的命令会叫醒好几次)。子代理与 headless 例外:它们要等
        // 后台命令结束才算做完,不提醒的话一条卡住的命令会让等结果的一方永远等下去。
        const bool awaited = headless::active() ||
            (session_manager_ && !session_manager_->current_parent_session_id().empty());
        if (!awaited) {
            if (!busy_.load()) return;
            notice.trigger_turn = false;
        }
    }
    UserInput input;
    input.text = std::move(notice.text);
    input.metadata = nlohmann::json::object();
    input.metadata[kBackgroundTaskMetadataKey] = std::move(notice.metadata);
    // 与跨 agent 信封同一个邮箱:回合进行中在下一个模型边界插入。不叫醒的通知也排唤醒任务:
    // 回合没来得及取走、或会话本来就空闲时,由工作线程写进记录(record_silent_notices)。
    mailbox_->push({std::move(input), notice.trigger_turn, /*notice=*/true});
    task_queue_->enqueue_mailbox_wake();
}

void AgentLoop::record_silent_notices() {
    for (auto& mail : mailbox_->take_silent_notices()) {
        // 回合没来得及读到的静默提醒已经没有意义,不写进记录。
        if (is_quiet_checkin(mail.input.metadata[kBackgroundTaskMetadataKey])) continue;
        agent::complete_notice_mail(mail.input, *mailbox_, /*recorded=*/true);
        transcript_->commit_inter_agent_message(session_manager_, std::move(mail.input));
    }
}

bool AgentLoop::has_background_activity() {
    return background_tasks_->running_count() > 0 || has_pending_trigger_mail() || has_pending_work();
}

void AgentLoop::emit_background_task_changed(const nlohmann::json& task) {
    events_.emit(SessionEventKind::BackgroundTask, nlohmann::json{{"task", task}});
    const auto callbacks = callbacks_.snapshot();
    if (callbacks.on_background_task) callbacks.on_background_task(task);
}

} // namespace acecode
