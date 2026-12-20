#include "test_support/agent/agent_loop_fixture.hpp"
#include <gtest/gtest.h>

#include "agent/agent_loop.hpp"
#include "llm/message_predicates.hpp"
#include "permissions/permissions.hpp"
#include "session/session_manager.hpp"
#include "session/session_recent_activity.hpp"
#include "session/session_storage.hpp"
#include "test_support/agent/stub_provider.hpp"
#include "tool/background_tasks.hpp"
#include "tool/tool_executor.hpp"
#include "utils/time.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

// 后台任务的通知什么时候叫醒会话、什么时候只写进记录(docs/background-tasks.md)。
// 起因是用户反馈:停掉主任务之后后台任务一结束,主代理又自己动起来;手动停掉后台任务,
// 主代理也立刻开一个新回合。

using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

class StopHarness {
public:
    explicit StopHarness(const std::string& hint)
        : cwd_(fs::temp_directory_path() /
               ("acecode_bg_stop_" + hint + "_" + std::to_string(std::random_device{}()))) {
        fs::create_directories(cwd_);
        sm_->start_session(cwd_.string(), "stub", "stub-1", "sid-bg-" + hint);
        acecode::ToolImpl probe;
        probe.definition.name = "probe";
        probe.definition.description = "Test probe";
        probe.definition.parameters = {{"type", "object"}, {"properties", nlohmann::json::object()}};
        probe.is_read_only = true;
        probe.execute = [this](const std::string&, const acecode::ToolContext&) {
            if (on_probe) on_probe();
            return acecode::ToolResult{"probe ok", true};
        };
        tools_.register_tool(std::move(probe));
        auto accessor = [this]() -> std::shared_ptr<acecode::LlmProvider> { return provider_; };
        loop_ = std::make_unique<acecode::AgentLoop>(
            acecode_test::AgentLoopFixture::dependencies(accessor, tools_, {}, permissions_, sm_.get()),
            acecode_test::AgentLoopFixture::configuration(cwd_.string()));
        loop_->start();
    }

    ~StopHarness() {
        loop_.reset();
        sm_.reset();
        std::error_code ec;
        fs::remove_all(cwd_, ec);
        fs::remove_all(acecode::SessionStorage::get_project_dir(cwd_.string()), ec);
    }

    acecode::AgentLoop& loop() { return *loop_; }
    acecode_test::StubLlmProvider& provider() { return *provider_; }
    acecode::SessionManager& session() { return *sm_; }
    // 在提交回合之前设置,之后只由工具线程读取。
    std::function<void()> on_probe;

    static bool wait(const std::function<bool()>& ready, std::chrono::milliseconds timeout = 10s) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!ready() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(2ms);
        return ready();
    }
    bool wait_turns_and_idle(int count) {
        return wait([this, count] { return provider_->turn_count() >= count && !loop_->has_pending_work(); });
    }
    // 落盘的后台任务通知,按顺序。
    std::vector<acecode::ChatMessage> persisted_notices() {
        std::vector<acecode::ChatMessage> out;
        for (auto& message : sm_->load_active_messages()) {
            if (acecode::is_background_task_message(message)) out.push_back(std::move(message));
        }
        return out;
    }
    std::vector<acecode::ChatMessage> persisted() { return sm_->load_active_messages(); }

private:
    fs::path cwd_;
    std::shared_ptr<acecode_test::StubLlmProvider> provider_ =
        std::make_shared<acecode_test::StubLlmProvider>();
    acecode::ToolExecutor tools_;
    acecode::PermissionManager permissions_;
    std::unique_ptr<acecode::SessionManager> sm_ = std::make_unique<acecode::SessionManager>();
    std::unique_ptr<acecode::AgentLoop> loop_;
};

// 一条后台命令的通知;trigger=false 对应「有人停掉的任务」。
acecode::BackgroundNotice notice(const std::string& id, bool trigger, const char* event = "finished") {
    acecode::BackgroundNotice out;
    out.task_id = id;
    out.text = "<background-task id=\"" + id + "\">\nnotice " + id + "\n</background-task>";
    const auto now = acecode::utils::now_epoch_ms();
    out.metadata = {{"id", id}, {"kind", "shell"}, {"state", trigger ? "completed" : "stopped"},
                    {"event", event}, {"started_at_ms", now - 60000}, {"notified_at_ms", now}};
    out.trigger_turn = trigger;
    return out;
}

bool recorded(const acecode::ChatMessage& message) {
    return acecode::is_recorded_background_notice(message.metadata);
}

std::ptrdiff_t index_of(const std::vector<acecode::ChatMessage>& messages, const std::string& needle) {
    const auto it = std::find_if(messages.begin(), messages.end(), [&needle](const auto& message) {
        return message.role == "user" && message.content.find(needle) != std::string::npos;
    });
    return it == messages.end() ? -1 : it - messages.begin();
}

} // namespace

// 场景:会话空闲、没有人停过它,后台命令自己跑完。
// 期望:照常叫醒,开一个新回合让模型处理结果;通知不带「只记录」标记。
TEST(AgentLoopBackgroundStop, FinishedTaskStillWakesAnIdleSession) {
    StopHarness h("wake");
    h.provider().push_text("got it");
    h.loop().deliver_background_notice(notice("bg_done", true));
    ASSERT_TRUE(h.wait_turns_and_idle(1));
    ASSERT_EQ(h.persisted_notices().size(), 1u);
    EXPECT_FALSE(recorded(h.persisted_notices().front()));
}

// 场景:用户已经离开,一条后台命令挂着一直没输出(2026-12-20 的现场:17:33 起没有输出,静默提醒在
// 18:33、19:53、22:33、次日 03:53 各叫醒一次,每次带着 13 万 token 的上下文请求模型)。
// 期望:会话空闲时不请求模型,也不往记录里写;之后用户发消息照常只有这一个回合。
TEST(AgentLoopBackgroundStop, QuietCheckinNeverWakesAnIdleSession) {
    StopHarness h("quiet_idle");
    h.loop().deliver_background_notice(notice("bg_quiet", true, "quiet"));
    std::this_thread::sleep_for(200ms);
    EXPECT_EQ(h.provider().turn_count(), 0);
    EXPECT_EQ(h.loop().pending_mailbox_count(), 0u);
    EXPECT_TRUE(h.persisted_notices().empty());

    h.provider().push_text("answer");
    h.loop().submit("next question");
    ASSERT_TRUE(h.wait_turns_and_idle(1));
    EXPECT_EQ(index_of(h.provider().messages_for_turn(0), "notice bg_quiet"), -1);
}

// 场景:模型正在干活,它起的后台命令很久没有输出。
// 期望:同一回合的下一次请求带上提醒,模型可以去看一眼或停掉它;不多开回合。
TEST(AgentLoopBackgroundStop, QuietCheckinReachesTheRunningTurn) {
    StopHarness h("quiet_busy");
    h.on_probe = [&h] { h.loop().deliver_background_notice(notice("bg_quiet", true, "quiet")); };
    h.provider().push_tool_call("probe", "{}", "call-probe");
    h.provider().push_text("finished");
    h.loop().submit("start");
    ASSERT_TRUE(h.wait_turns_and_idle(2));
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(h.provider().turn_count(), 2);
    EXPECT_GE(index_of(h.provider().messages_for_turn(1), "notice bg_quiet"), 0);
}

// 场景:静默提醒到达时模型正在输出最后一段回复,这个回合不会再有下一次请求。
// 期望:回合结束后丢掉,既不为它开回合,也不写进记录(与「手动停掉」的通知不同,它已经没有意义)。
TEST(AgentLoopBackgroundStop, QuietCheckinMissedByTheTurnIsDropped) {
    StopHarness h("quiet_tail");
    h.provider().set_latency_ms(300);
    h.provider().push_text("final answer");
    h.loop().submit("start");
    ASSERT_TRUE(h.wait([&h] { return h.provider().turn_count() == 1; }));
    h.loop().deliver_background_notice(notice("bg_quiet", true, "quiet"));
    ASSERT_TRUE(h.wait([&h] { return !h.loop().has_pending_work() && h.loop().pending_mailbox_count() == 0; }));
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(h.provider().turn_count(), 1);
    EXPECT_TRUE(h.persisted_notices().empty());
}

// 场景:子代理起的后台命令卡住了。子代理要等后台命令结束才算做完,父会话在等它。
// 期望:照常叫醒子代理,让它有机会停掉那条命令;否则父会话永远等不到结果。
TEST(AgentLoopBackgroundStop, QuietCheckinStillWakesASubagent) {
    StopHarness h("quiet_child");
    h.session().set_parent_session_id("parent-session");
    h.provider().push_text("stopping the stuck command");
    h.loop().deliver_background_notice(notice("bg_quiet", true, "quiet"));
    ASSERT_TRUE(h.wait_turns_and_idle(1));
    EXPECT_EQ(h.persisted_notices().size(), 1u);
}

// 场景:用户发过一条消息后离开,后台命令跑完,会话被叫醒并写了回复。
// 期望:用户消息和它的回复算「会话激活」,被叫醒的这一回合不算;用户再发消息又算。
// 回归:被叫醒的回复曾经算激活,首页任务建议因此在凌晨又调了一次模型。
TEST(AgentLoopBackgroundStop, WokenTurnIsNotConversationActivity) {
    StopHarness h("activity");
    const auto start = acecode::session_conversation_activity_revision();
    h.provider().push_text("working on it");
    h.loop().submit("start the build");
    ASSERT_TRUE(h.wait_turns_and_idle(1));
    const auto after_user = acecode::session_conversation_activity_revision();
    const auto active_at = acecode::session_conversation_last_activity_ms();
    EXPECT_EQ(after_user, start + 2);

    std::this_thread::sleep_for(5ms);
    h.provider().push_text("the build finished");
    h.loop().deliver_background_notice(notice("bg_done", true));
    ASSERT_TRUE(h.wait_turns_and_idle(2));
    EXPECT_EQ(acecode::session_conversation_activity_revision(), after_user);
    EXPECT_EQ(acecode::session_conversation_last_activity_ms(), active_at);

    h.provider().push_text("sure");
    h.loop().submit("thanks, next step");
    ASSERT_TRUE(h.wait_turns_and_idle(3));
    EXPECT_EQ(acecode::session_conversation_activity_revision(), after_user + 2);
}

// 场景:会话空闲时用户在界面上停掉一个后台任务(2026-12-10 的现场:停掉后主代理立刻开了新回合,
// 用户 4 秒后只好再停一次)。
// 期望:不请求模型;通知马上落盘,用户下一次发消息时模型先看到它、再看到新消息。
TEST(AgentLoopBackgroundStop, ManuallyStoppedTaskIsRecordedWithoutATurn) {
    StopHarness h("manual");
    h.loop().deliver_background_notice(notice("bg_manual", false));
    ASSERT_TRUE(h.wait([&h] { return h.persisted_notices().size() == 1; }));
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(h.provider().turn_count(), 0);
    EXPECT_TRUE(recorded(h.persisted_notices().front()));
    EXPECT_EQ(h.loop().pending_mailbox_count(), 0u);

    h.provider().push_text("answer");
    h.loop().submit("next question");
    ASSERT_TRUE(h.wait_turns_and_idle(1));
    const auto request = h.provider().messages_for_turn(0);
    const auto notice_at = index_of(request, "notice bg_manual");
    const auto question_at = index_of(request, "next question");
    ASSERT_GE(notice_at, 0);
    EXPECT_LT(notice_at, question_at);
}

// 场景:用户停掉主任务,之后后台命令自己跑完;然后用户又发了新消息,再有一个后台命令跑完。
// 期望:停止期间的通知只记录不叫醒,正文写明用户停过工作、不要接着做;「很久没有输出」的提醒
// 直接丢掉。新回合开始后恢复正常,后来的通知照常叫醒。
TEST(AgentLoopBackgroundStop, StoppedSessionIsNotWokenUntilTheNextTurn) {
    StopHarness h("held");
    h.provider().set_latency_ms(10000);
    h.provider().push_text("never finished");
    h.loop().submit("long work");
    ASSERT_TRUE(h.wait([&h] { return h.loop().is_busy(); }));
    h.loop().stop_work(acecode::AgentLoop::StopScope::MainSession);
    ASSERT_TRUE(h.wait([&h] { return !h.loop().has_pending_work(); }));
    h.provider().set_latency_ms(0);
    const int requests = h.provider().turn_count();

    h.loop().deliver_background_notice(notice("bg_quiet", true, "quiet"));
    h.loop().deliver_background_notice(notice("bg_after_stop", true));
    ASSERT_TRUE(h.wait([&h] { return h.persisted_notices().size() == 1; }));
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(h.provider().turn_count(), requests);
    const auto held = h.persisted_notices().front();
    EXPECT_TRUE(recorded(held));
    EXPECT_NE(held.content.find("notice bg_after_stop"), std::string::npos);
    EXPECT_NE(held.content.find("The user stopped your work at "), std::string::npos);

    h.provider().push_text("new answer");
    h.loop().submit("something else");
    ASSERT_TRUE(h.wait_turns_and_idle(requests + 1));
    h.provider().push_text("handled");
    h.loop().deliver_background_notice(notice("bg_later", true));
    ASSERT_TRUE(h.wait_turns_and_idle(requests + 2));
    EXPECT_FALSE(recorded(h.persisted_notices().back()));
}

// 场景:后台任务在回合进行中结束,唤醒任务已经排进队列,模型还没读到通知,用户按了停止。
// 期望:回合停下后不会紧接着又开一个回合(回归:排队的唤醒照跑,看起来像停不下来);通知落盘。
TEST(AgentLoopBackgroundStop, WakeQueuedBeforeTheStopDoesNotStartATurn) {
    StopHarness h("queued");
    h.on_probe = [&h] {
        h.loop().deliver_background_notice(notice("bg_queued", true));
        h.loop().stop_work(acecode::AgentLoop::StopScope::MainSession);
    };
    h.provider().push_tool_call("probe", "{}", "call-probe");
    h.provider().push_text("must not be requested");
    h.loop().submit("start");
    ASSERT_TRUE(h.wait([&h] { return h.persisted_notices().size() == 1; }));
    std::this_thread::sleep_for(150ms);
    EXPECT_FALSE(h.loop().is_busy());
    EXPECT_EQ(h.provider().turn_count(), 1);
    EXPECT_TRUE(recorded(h.persisted_notices().front()));
}

// 场景:主代理正在干活时用户停掉一个后台任务(主代理可能正等着它)。
// 期望:同一回合的下一次模型请求就带上通知,不多开回合。
TEST(AgentLoopBackgroundStop, RunningTurnLearnsAboutAManuallyStoppedTask) {
    StopHarness h("busy");
    h.on_probe = [&h] { h.loop().deliver_background_notice(notice("bg_busy", false)); };
    h.provider().push_tool_call("probe", "{}", "call-probe");
    h.provider().push_text("finished");
    h.loop().submit("start");
    ASSERT_TRUE(h.wait_turns_and_idle(2));
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(h.provider().turn_count(), 2);
    EXPECT_GE(index_of(h.provider().messages_for_turn(1), "notice bg_busy"), 0);
    ASSERT_EQ(h.persisted_notices().size(), 1u);
    EXPECT_FALSE(recorded(h.persisted_notices().front()));
}

// 场景:模型正在输出最后一段回复时用户停掉后台任务,这个回合不会再有下一次请求。
// 期望:回合结束后通知落盘,不滞留在内存里(会话卸载就丢),也不为它开回合。
TEST(AgentLoopBackgroundStop, NoticeMissedByTheLastRequestIsRecordedAfterTheTurn) {
    StopHarness h("tail");
    h.provider().set_latency_ms(300);
    h.provider().push_text("final answer");
    h.loop().submit("start");
    ASSERT_TRUE(h.wait([&h] { return h.provider().turn_count() == 1; }));
    h.loop().deliver_background_notice(notice("bg_tail", false));
    ASSERT_TRUE(h.wait([&h] { return h.persisted_notices().size() == 1; }));
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(h.provider().turn_count(), 1);
    EXPECT_TRUE(recorded(h.persisted_notices().front()));
    EXPECT_EQ(h.loop().pending_mailbox_count(), 0u);
}

// 场景:「立即发送」打断当前回合(interrupt_turn)。这是换个指示,不是停止。
// 期望:后台子代理不受影响,之后的后台通知照常叫醒,正文不说用户停过工作。
TEST(AgentLoopBackgroundStop, InterruptingToSendANewMessageIsNotAStop) {
    StopHarness h("interrupt");
    auto stopped = std::make_shared<std::atomic<bool>>(false);
    acecode::BackgroundTaskRegistry::AgentWatch watch;
    watch.child_session_id = "child";
    watch.stop = [stopped] { stopped->store(true); };
    watch.poll = [] { return std::optional<acecode::BackgroundAgentOutcome>{}; };
    h.loop().background_tasks().watch_agent(std::move(watch));

    h.provider().set_latency_ms(10000);
    h.provider().push_text("interrupted");
    h.loop().submit("first");
    ASSERT_TRUE(h.wait([&h] { return h.provider().turn_count() == 1 && !h.loop().active_turn_id().empty(); }));
    h.provider().push_text("second answer");
    acecode::UserInput second;
    second.text = "second";
    ASSERT_TRUE(h.loop().interrupt_turn(h.loop().active_turn_id(), second).accepted());
    h.provider().set_latency_ms(0);
    ASSERT_TRUE(h.wait_turns_and_idle(2));

    const int requests = h.provider().turn_count();
    h.provider().push_text("handled");
    h.loop().deliver_background_notice(notice("bg_interrupt", true));
    ASSERT_TRUE(h.wait_turns_and_idle(requests + 1));
    EXPECT_EQ(h.persisted_notices().back().content.find("stopped your work"), std::string::npos);
    EXPECT_FALSE(stopped->load());
    h.loop().background_tasks().consume_agent_result("child");
}

// 场景:用户停掉主任务后,后台命令跑完留下一条只记录的通知,用户再点「重试」。
// 期望:重试仍然可用。重试只认对话停在哪条消息;通知不是对话内容,不能把重试顶掉。
TEST(AgentLoopBackgroundStop, RecordedNoticeDoesNotBlockRetry) {
    StopHarness h("retry");
    h.provider().set_latency_ms(10000);
    h.provider().push_text("never finished");
    h.loop().submit("please retry me");
    ASSERT_TRUE(h.wait([&h] { return h.provider().turn_count() == 1; }));
    h.loop().stop_work(acecode::AgentLoop::StopScope::MainSession);
    ASSERT_TRUE(h.wait([&h] { return !h.loop().has_pending_work(); }));
    h.provider().set_latency_ms(0);
    h.loop().deliver_background_notice(notice("bg_retry", true));
    ASSERT_TRUE(h.wait([&h] { return h.persisted_notices().size() == 1 && !h.loop().has_pending_work(); }));

    std::string user_id;
    for (const auto& message : h.persisted()) {
        if (message.role == "user" && message.content == "please retry me") user_id = message.uuid;
    }
    ASSERT_FALSE(user_id.empty());
    const int requests = h.provider().turn_count();
    h.provider().push_text("retried");
    std::string error;
    EXPECT_TRUE(h.loop().retry_last_user_message(user_id, error)) << error;
    EXPECT_TRUE(h.wait_turns_and_idle(requests + 1));
}
