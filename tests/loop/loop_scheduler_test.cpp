#include "loop/loop_scheduler.hpp"

#include "config/config.hpp"
#include "permissions/permissions.hpp"
#include "session_host/session_registry.hpp"
#include "tool/tool_executor.hpp"
#include "utils/utf8_path.hpp"
#include "utils/uuid.hpp"
#include "worktree/worktree_manager.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace acecode::loop {
namespace {

LoopDefinition sample_loop(std::string permission = "yolo") {
    LoopDefinition loop;
    loop.id = "loop-1";
    loop.name = "Review changes";
    loop.prompt = "Review the repository";
    loop.permission_mode = std::move(permission);
    return loop;
}

LoopRun sample_run() {
    LoopRun run;
    run.id = "run-1";
    run.loop_id = "loop-1";
    return run;
}

class FakeLoopSessionClient : public SessionClient {
public:
    std::string create_session(const SessionOptions& opts) override {
        ++create_count;
        if (before_create) before_create();
        created_options = opts;
        created = true;
        return "visible-session-" + std::to_string(create_count);
    }
    bool resume_session(const std::string&, const SessionOptions&) override { return false; }
    std::vector<SessionInfo> list_sessions() override { return {}; }
    void destroy_session(const std::string&) override {}
    SubscriptionId subscribe(const std::string& session_id,
                             EventListener listener,
                             std::uint64_t) override {
        subscribed_session = session_id;
        listener_ = std::move(listener);
        return 7;
    }
    void unsubscribe(const std::string&, SubscriptionId) override { unsubscribed = true; }
    bool send_input(const std::string& session_id, const std::string& text) override {
        sent_after_subscribe = listener_ && subscribed_session == session_id;
        sent_text = text;
        if (listener_ && finish_on_send) listener_(SessionEvent{SessionEventKind::Done});
        return true;
    }
    BuiltinCommandResult execute_builtin_command(
        const std::string&, const BuiltinCommandRequest&) override { return {}; }
    void respond_permission(const std::string&, const PermissionDecision&) override {}
    QuestionResponseStatus respond_question(
        const std::string&, const std::string&,
        const AskUserQuestionResponse&) override {
        return QuestionResponseStatus::Closed;
    }
    void abort(const std::string&) override { aborted = true; }

    SessionOptions created_options;
    std::function<void()> before_create;
    int create_count = 0;
    bool finish_on_send = true;
    EventListener listener_;
    std::string subscribed_session;
    std::string sent_text;
    bool created = false;
    bool sent_after_subscribe = false;
    bool unsubscribed = false;
    bool aborted = false;
};

TEST(LoopScheduler, SystemContextContainsYoloBoundaryAndWorktreeHandoff) {
    const auto text = build_loop_system_context(
        sample_loop(), sample_run(), "C:/repo/.acecode/worktrees/ses-1", "worktree-ses-1");
    EXPECT_NE(text.find("LOOP 'Review changes'"), std::string::npos);
    EXPECT_NE(text.find("Read access outside"), std::string::npos);
    EXPECT_NE(text.find("every write must remain inside"), std::string::npos);
    EXPECT_NE(text.find("Do not merge, rebase, push, or remove"), std::string::npos);
    EXPECT_NE(text.find("normal final assistant message"), std::string::npos);
    EXPECT_NE(text.find("Do not use AskUserQuestion"), std::string::npos);
}

// 触发场景:旧任务的 prompt 里已经带着「建立定时任务，每天帮我生成代码」。
// bug 表现:执行会话把这句当成新请求,再建一个子定时任务。
// 期望:执行上下文明确「这是一次执行、计时由调度器负责,任务文本里的建任务 /
// 时间描述是创建时的原话,只做底层工作、不再建任务」。
TEST(LoopScheduler, SystemContextTreatsCreationWordingAsOneExecution) {
    const auto text = build_loop_system_context(sample_loop(), sample_run(), "C:/repo", {});
    EXPECT_NE(text.find("one execution of the scheduled task"), std::string::npos);
    EXPECT_NE(text.find("original creation wording"), std::string::npos);
    EXPECT_NE(text.find("do not create or schedule tasks"), std::string::npos);
}

TEST(LoopScheduler, DefaultContextPreservesInteractiveQuestions) {
    const auto text = build_loop_system_context(
        sample_loop("default"), sample_run(), "C:/repo", {});
    EXPECT_NE(text.find("must wait for the user exactly as in an ordinary Default session"),
              std::string::npos);
    EXPECT_EQ(text.find("answered automatically"), std::string::npos);
}

TEST(LoopScheduler, WorktreeDecisionRequiresExplicitOptInAndGitWorkspace) {
    auto loop = sample_loop();
    loop.workspace_hash = "workspace";
    loop.workspace_cwd = "C:/repo";

    EXPECT_FALSE(should_create_loop_worktree(loop, true));
    loop.use_worktree = true;
    EXPECT_TRUE(should_create_loop_worktree(loop, true));
    EXPECT_FALSE(should_create_loop_worktree(loop, false));

    loop.workspace_hash.clear();
    loop.workspace_cwd.clear();
    EXPECT_FALSE(should_create_loop_worktree(loop, true));
}

TEST(LoopScheduler, EventProjectionTracksWaitingResumeAndCompletion) {
    LoopEventState state;
    std::string reason;
    SessionEvent question{SessionEventKind::QuestionRequest};
    ASSERT_EQ(apply_loop_session_event(question, state, reason), RunStatus::WaitingUser);
    EXPECT_TRUE(state.waiting_user);

    SessionEvent busy{SessionEventKind::BusyChanged};
    busy.payload = {{"busy", true}};
    ASSERT_EQ(apply_loop_session_event(busy, state, reason), RunStatus::Running);
    EXPECT_FALSE(state.waiting_user);

    SessionEvent done{SessionEventKind::Done};
    EXPECT_EQ(apply_loop_session_event(done, state, reason), RunStatus::Completed);
    EXPECT_TRUE(reason.empty());
}

// 场景:默认权限的定时任务弹出确认,用户在会话里点了允许(或提问超时自动作答),回合
// 接着跑。这期间会话一直忙,不会再有 busy=true 的翻转。
// 期望:确认 / 提问关闭后运行回到「执行中」;同时开着两个请求时,关掉一个仍算等待,
// 两个都关才回到执行中;没等待时收到关闭事件不改状态。
// 回归:以前只认 busy 翻转,答完确认后记录一直停在「等待用户」,页面会把正常在跑的
// 任务标成红点。
TEST(LoopScheduler, ClosedRequestsReturnWaitingRunToRunning) {
    LoopEventState state;
    std::string reason;
    SessionEvent progress{SessionEventKind::AgentProgress};
    progress.payload = {{"phase", "permission_waiting"}};
    ASSERT_EQ(apply_loop_session_event(progress, state, reason), RunStatus::WaitingUser);
    SessionEvent permission{SessionEventKind::PermissionRequest};
    permission.payload = {{"request_id", "p1"}};
    ASSERT_EQ(apply_loop_session_event(permission, state, reason), RunStatus::WaitingUser);
    SessionEvent question{SessionEventKind::QuestionRequest};
    question.payload = {{"request_id", "q1"}};
    ASSERT_EQ(apply_loop_session_event(question, state, reason), RunStatus::WaitingUser);

    SessionEvent permission_closed{SessionEventKind::PermissionClosed};
    permission_closed.payload = {{"request_id", "p1"}, {"choice", "allow"}};
    EXPECT_FALSE(apply_loop_session_event(permission_closed, state, reason).has_value());
    EXPECT_TRUE(state.waiting_user);

    SessionEvent question_closed{SessionEventKind::QuestionClosed};
    question_closed.payload = {{"request_id", "q1"}, {"reason", "timeout"}};
    EXPECT_EQ(apply_loop_session_event(question_closed, state, reason), RunStatus::Running);
    EXPECT_FALSE(state.waiting_user);

    // 已经在执行中:重复的关闭事件不再写库。
    EXPECT_FALSE(apply_loop_session_event(question_closed, state, reason).has_value());

    // 不带 request_id 的提问(旧事件形状)也能被关闭事件解开。
    SessionEvent bare{SessionEventKind::QuestionRequest};
    ASSERT_EQ(apply_loop_session_event(bare, state, reason), RunStatus::WaitingUser);
    SessionEvent bare_closed{SessionEventKind::QuestionClosed};
    EXPECT_EQ(apply_loop_session_event(bare_closed, state, reason), RunStatus::Running);
}

// 场景:执行中的会话不停地发 token / 工具进度事件。
// 期望:第一条事件就写一次最后活动时间,之后 1 分钟内的事件都不写(免得每个 token
// 写一次库),满 1 分钟再写;回放的旧事件不算活动。
TEST(LoopScheduler, ActivityWritesAreThrottledAndIgnoreReplays) {
    LoopEventState state;
    SessionEvent token{SessionEventKind::Token};
    EXPECT_TRUE(loop_run_activity_due(token, state, 100'000));
    EXPECT_FALSE(loop_run_activity_due(token, state, 100'000 + kLoopRunActivityWriteMs - 1));
    EXPECT_TRUE(loop_run_activity_due(token, state, 100'000 + kLoopRunActivityWriteMs));

    SessionEvent replayed{SessionEventKind::Token};
    replayed.replayed = true;
    EXPECT_FALSE(loop_run_activity_due(replayed, state, 100'000 + 10 * kLoopRunActivityWriteMs));
}

// 场景:定时任务的会话里模型接口返回 HTTP 400,回合发一条 error 角色消息后以
// outcome=error 结束,全程没有 Error 事件。
// 期望:记为失败,原因是错误消息的第一行(去掉「[Error] 」前缀,响应体不要);没有错误
// 消息时(例如到达轮数上限)原因用 turn_error;正常结束和用户中止仍算完成。
// 回归:以前只认 Error 事件,模型请求失败的运行全被记成「已完成」,页面上看不出问题。
TEST(LoopScheduler, TurnEndingWithErrorOutcomeIsFailure) {
    {
        LoopEventState state;
        std::string reason;
        SessionEvent message{SessionEventKind::Message};
        message.payload = {{"role", "error"},
                           {"content", "[Error] HTTP 400 from openai model bad-model\n{\"error\":{}}"}};
        EXPECT_FALSE(apply_loop_session_event(message, state, reason).has_value());
        SessionEvent done{SessionEventKind::Done};
        done.payload = {{"outcome", "error"}, {"turn_id", "t1"}};
        EXPECT_EQ(apply_loop_session_event(done, state, reason), RunStatus::Failed);
        EXPECT_EQ(reason, "HTTP 400 from openai model bad-model");
    }
    {
        LoopEventState state;
        std::string reason;
        SessionEvent done{SessionEventKind::Done};
        done.payload = {{"outcome", "error"}};
        EXPECT_EQ(apply_loop_session_event(done, state, reason), RunStatus::Failed);
        EXPECT_EQ(reason, "turn_error");
    }
    for (const char* outcome : {"completed", "aborted"}) {
        LoopEventState state;
        std::string reason;
        SessionEvent done{SessionEventKind::Done};
        done.payload = {{"outcome", outcome}};
        EXPECT_EQ(apply_loop_session_event(done, state, reason), RunStatus::Completed) << outcome;
    }
}

TEST(LoopScheduler, ErrorBecomesFailureWhenTurnEnds) {
    LoopEventState state;
    std::string reason;
    SessionEvent error{SessionEventKind::Error};
    error.payload = {{"reason", "provider unavailable"}};
    EXPECT_FALSE(apply_loop_session_event(error, state, reason).has_value());

    SessionEvent done{SessionEventKind::Done};
    EXPECT_EQ(apply_loop_session_event(done, state, reason), RunStatus::Failed);
    EXPECT_EQ(reason, "provider unavailable");
}

// 场景:真实调度器启动一次手动运行,会话随后陆续发 token 事件,最后模型请求失败。
// 期望:token 经订阅回调写进库里的最后活动时间(1 分钟内的第二条不写);错误消息加
// outcome=error 的 Done 把运行记为失败、原因是错误消息首行。只测纯函数时看不出回调
// 有没有接上:没接上的话,跑满 30 分钟的正常任务都会被标成卡住。
TEST(LoopScheduler, SessionEventsRefreshActivityThroughSubscription) {
    const auto root = std::filesystem::temp_directory_path() /
        ("acecode-loop-activity-" + generate_uuid());
    std::filesystem::create_directories(root);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{root};
    AppConfig config;
    ModelProfile model;
    model.name = "model-a";
    model.provider = "openai";
    model.model = "stub";
    config.saved_models.push_back(model);
    ToolExecutor tools;
    PermissionManager permissions;
    SessionRegistryDeps deps;
    deps.tools = &tools;
    deps.cwd = root.string();
    deps.no_workspace_cache_root = (root / "no-workspace").string();
    deps.template_permissions = &permissions;
    SessionRegistry registry(std::move(deps));
    FakeLoopSessionClient client;
    client.finish_on_send = false;
    LoopStore store(root / "loops.sqlite3");
    StoreError error;
    ASSERT_TRUE(store.initialize(&error)) << error.message;
    auto loop = sample_loop();
    loop.model_name = "model-a";
    loop.workspace_hash = "workspace";
    loop.workspace_cwd = root.string();
    loop.use_worktree = false;
    loop.schedule.kind = ScheduleKind::Once;
    loop.schedule.once_at_ms = 10'000'000;
    auto created = store.create_loop(loop, 1, &error);
    ASSERT_TRUE(created.has_value()) << error.message;

    auto clock = std::make_shared<std::atomic<std::int64_t>>(2'000'000);
    LoopScheduler scheduler(store, registry, client, config, [clock] { return clock->load(); });
    ASSERT_TRUE(scheduler.start(&error)) << error.message;
    ASSERT_TRUE(scheduler.run_now(created->id, &error)) << error.message;
    LoopRun run;
    for (int i = 0; i < 200; ++i) {
        const auto runs = store.list_runs(created->id);
        if (!runs.empty() && !runs[0].session_id.empty() && client.sent_after_subscribe) { run = runs[0]; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_FALSE(run.session_id.empty());
    EXPECT_EQ(run.last_activity_at_ms, 2'000'000);

    clock->store(2'000'000 + 2 * kLoopRunActivityWriteMs);
    client.listener_(SessionEvent{SessionEventKind::Token});
    EXPECT_EQ(store.list_runs(created->id)[0].last_activity_at_ms, clock->load());
    const auto written = clock->load();
    clock->store(written + 1'000);
    client.listener_(SessionEvent{SessionEventKind::ToolUpdate});
    EXPECT_EQ(store.list_runs(created->id)[0].last_activity_at_ms, written);

    SessionEvent message{SessionEventKind::Message};
    message.payload = {{"role", "error"}, {"content", "[Error] HTTP 400 from openai model stub\nbody"}};
    client.listener_(message);
    SessionEvent done{SessionEventKind::Done};
    done.payload = {{"outcome", "error"}};
    client.listener_(done);
    const auto finished = store.list_runs(created->id)[0];
    EXPECT_EQ(finished.status, RunStatus::Failed);
    EXPECT_EQ(finished.reason, "HTTP 400 from openai model stub");
    scheduler.stop();
}

// 场景:两次运行开出两个真实的会话,第一次跑完,第二次在等用户答复;之后没人碰它们,时间往前走。
// 期望:跑完的那个过两次查看(两分钟)后移出内存,运行记录和会话文件原样还在;等用户的一直留着,
// 用户答复完、跑完以后才轮到它。
// 回归表现:跑完的会话永远留在内存里,每分钟跑一次的任务一天攒下上千个线程,整个程序越来越卡。
TEST(LoopScheduler, FinishedSessionsLeaveMemoryAfterStayingIdle) {
    const auto root = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()) /
        ("acecode-loop-release-" + generate_uuid());
    std::filesystem::create_directories(root);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{root};
    AppConfig config;
    ModelProfile model;
    model.name = "model-a";
    model.provider = "openai";
    model.model = "stub";
    config.saved_models.push_back(model);
    ToolExecutor tools;
    PermissionManager permissions;
    SessionRegistryDeps deps;
    deps.tools = &tools;
    deps.cwd = path_to_utf8(root);
    deps.no_workspace_cache_root = path_to_utf8(root / "no-workspace");
    deps.template_permissions = &permissions;
    SessionRegistry registry(std::move(deps));

    // 会话由真正的登记表建;模型那一步由测试直接投事件代替。
    class RegistryClient final : public FakeLoopSessionClient {
    public:
        explicit RegistryClient(SessionRegistry& registry) : registry_(registry) { finish_on_send = false; }
        std::string create_session(const SessionOptions& opts) override {
            auto real = opts;
            real.model_name.clear();
            const auto id = registry_.create(real);
            ++create_count;
            return id;
        }
        SubscriptionId subscribe(const std::string& session_id, EventListener listener, std::uint64_t) override {
            std::lock_guard<std::mutex> lock(mu_);
            listeners_[session_id] = std::move(listener);
            return 7;
        }
        bool send_input(const std::string& session_id, const std::string&) override {
            std::lock_guard<std::mutex> lock(mu_);
            sent_.push_back(session_id);
            return true;
        }
        std::vector<std::string> sent() { std::lock_guard<std::mutex> lock(mu_); return sent_; }
        void deliver(const std::string& session_id, const SessionEvent& event) {
            EventListener listener;
            { std::lock_guard<std::mutex> lock(mu_); listener = listeners_.at(session_id); }
            listener(event);
        }
    private:
        SessionRegistry& registry_;
        std::mutex mu_;
        std::unordered_map<std::string, EventListener> listeners_;
        std::vector<std::string> sent_;
    } client(registry);

    LoopStore store(root / "loops.sqlite3");
    StoreError error;
    ASSERT_TRUE(store.initialize(&error)) << error.message;
    auto loop = sample_loop();
    loop.model_name = "model-a";
    loop.workspace_hash = "workspace";
    loop.workspace_cwd = path_to_utf8(root);
    loop.use_worktree = false;
    loop.enabled = false;
    loop.schedule.kind = ScheduleKind::Once;
    loop.schedule.once_at_ms = 1'000'000'000;
    const auto created = store.create_loop(loop, 1, &error);
    ASSERT_TRUE(created) << error.message;

    auto clock = std::make_shared<std::atomic<std::int64_t>>(2'000'000);
    LoopScheduler scheduler(store, registry, client, config, [clock] { return clock->load(); }, 5);
    ASSERT_TRUE(scheduler.start(&error)) << error.message;
    ASSERT_TRUE(scheduler.run_now(created->id, &error)) << error.message;
    ASSERT_TRUE(scheduler.run_now(created->id, &error)) << error.message;
    const auto eventually = [](const std::function<bool()>& ready) {
        for (int i = 0; i < 1000 && !ready(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return ready();
    };
    ASSERT_TRUE(eventually([&] { return client.sent().size() == 2; }));
    const auto finished = client.sent()[0];
    const auto waiting = client.sent()[1];

    client.deliver(finished, SessionEvent{SessionEventKind::Done});
    SessionEvent question{SessionEventKind::QuestionRequest};
    question.payload = {{"request_id", "q1"}};
    client.deliver(waiting, question);
    // 一分钟一分钟地走;每走一步给调度线程(5 毫秒一轮)留出查看的时间。
    const auto pass_minutes = [&](int minutes) {
        for (int i = 0; i < minutes; ++i) {
            clock->fetch_add(kFinishedSessionCheckMs);
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
        }
    };
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    EXPECT_NE(registry.acquire(finished), nullptr) << "刚跑完时还留着,用户多半会马上点开";
    pass_minutes(4);
    EXPECT_TRUE(eventually([&] { return registry.acquire(finished) == nullptr; }));
    EXPECT_NE(registry.acquire(waiting), nullptr) << "还在等用户答复的会话不能放";
    const auto runs = store.list_runs(created->id);
    ASSERT_EQ(runs.size(), 2u);
    for (const auto& run : runs) {
        EXPECT_EQ(run.status, run.session_id == finished ? RunStatus::Completed : RunStatus::WaitingUser);
    }

    client.deliver(waiting, SessionEvent{SessionEventKind::Done});
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    pass_minutes(4);
    EXPECT_TRUE(eventually([&] { return registry.size() == 0; }));
    scheduler.stop();
}

void check_scheduler_execution(bool manual, bool stop_with_pending = false) {
    const auto root = std::filesystem::temp_directory_path() /
        ("acecode-loop-scheduler-" + generate_uuid());
    std::filesystem::create_directories(root);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{root};

    AppConfig config;
    ModelProfile model;
    model.name = "model-a";
    model.provider = "openai";
    model.model = "stub";
    config.saved_models.push_back(model);
    ToolExecutor tools;
    PermissionManager permissions;
    SessionRegistryDeps deps;
    deps.tools = &tools;
    deps.cwd = root.string();
    deps.no_workspace_cache_root = (root / "no-workspace").string();
    deps.template_permissions = &permissions;
    SessionRegistry registry(std::move(deps));
    FakeLoopSessionClient client;
    client.finish_on_send = !manual || stop_with_pending;
    std::promise<void> entered, release;
    auto entered_future = entered.get_future();
    auto release_future = release.get_future();
    if (stop_with_pending) {
        client.before_create = [&] { entered.set_value(); release_future.wait(); };
    }
    LoopStore store(root / "loops.sqlite3");
    StoreError error;
    ASSERT_TRUE(store.initialize(&error)) << error.message;

    constexpr std::int64_t now = 2'000'000;
    auto loop = sample_loop();
    loop.model_name = "model-a";
    loop.prompt = "finish quickly";
    loop.workspace_hash = "workspace";
    loop.workspace_cwd = root.string();
    loop.use_worktree = false;
    loop.schedule.kind = ScheduleKind::Once;
    loop.schedule.once_at_ms = manual ? now + 60'000 : now;
    loop.enabled = !manual;
    auto created = store.create_loop(loop, now - 1, &error);
    ASSERT_TRUE(created.has_value()) << error.message;

    LoopScheduler scheduler(store, registry, client, config, [=] { return now; });
    EXPECT_FALSE(scheduler.run_now(created->id, &error));
    EXPECT_EQ(error.code, "LOOP_UNAVAILABLE");
    error = {};
    ASSERT_TRUE(scheduler.start(&error)) << error.message;
    if (manual) {
        ASSERT_TRUE(scheduler.run_now(created->id, &error)) << error.message;
    }
    if (stop_with_pending) {
        const auto ready = entered_future.wait_for(std::chrono::seconds(2));
        EXPECT_EQ(ready, std::future_status::ready);
        if (ready != std::future_status::ready) { release.set_value(); scheduler.stop(); return; }
        auto second_definition = loop;
        second_definition.id.clear();
        second_definition.workspace_hash.clear();
        second_definition.workspace_cwd.clear();
        auto second = store.create_loop(second_definition, now - 1);
        EXPECT_TRUE(second);
        auto pending = second ? scheduler.run_now(second->id, &error) : std::nullopt;
        EXPECT_TRUE(pending) << error.message;
        std::thread stopping([&] { scheduler.stop(); });
        for (int i = 0; i < 200 && scheduler.running(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        EXPECT_FALSE(scheduler.running());
        EXPECT_FALSE(scheduler.run_now(created->id));
        release.set_value();
        stopping.join();
        EXPECT_EQ(client.create_count, 1);
        if (second) {
            const auto runs = store.list_runs(second->id);
            ASSERT_EQ(runs.size(), 1u);
            EXPECT_EQ(runs.front().status, RunStatus::Failed);
            EXPECT_TRUE(runs.front().session_id.empty());
        }
        return;
    }
    if (manual) {
        ASSERT_TRUE(scheduler.run_now(created->id, &error)) << error.message;
        std::vector<LoopRun> runs;
        for (int i = 0; i < 100; ++i) {
            runs = store.list_runs(created->id);
            if (runs.size() == 2 && !runs[0].session_id.empty() && !runs[1].session_id.empty()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        scheduler.stop();

        ASSERT_EQ(runs.size(), 2u);
        EXPECT_EQ(runs[0].status, RunStatus::Running);
        EXPECT_EQ(runs[1].status, RunStatus::Running);
        EXPECT_FALSE(runs[0].session_id.empty());
        EXPECT_FALSE(runs[1].session_id.empty());
        EXPECT_NE(runs[0].session_id, runs[1].session_id);
        EXPECT_NE(runs[0].id, runs[1].id);
        EXPECT_EQ(client.create_count, 2);
        EXPECT_TRUE(client.sent_after_subscribe);
        EXPECT_EQ(client.created_options.loop_run_id, runs[0].id);
        EXPECT_TRUE(client.created_options.loop_execution);
        const auto after = store.get_loop(created->id);
        ASSERT_TRUE(after);
        EXPECT_FALSE(after->enabled);
        EXPECT_EQ(after->next_run_at_ms, created->next_run_at_ms);
        return;
    }
    bool terminal = false;
    LoopRun observed;
    for (int i = 0; i < 100 && !terminal; ++i) {
        auto runs = store.list_runs(created->id, 10, &error);
        if (!runs.empty()) {
            observed = runs.front();
            terminal = observed.status == RunStatus::Completed ||
                       observed.status == RunStatus::Failed;
        }
        if (!terminal) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    scheduler.stop();
    EXPECT_FALSE(scheduler.run_now(created->id, &error));
    EXPECT_EQ(error.code, "LOOP_UNAVAILABLE");

    EXPECT_TRUE(terminal);
    EXPECT_EQ(observed.status, RunStatus::Completed);
    EXPECT_FALSE(observed.session_id.empty());
    EXPECT_TRUE(client.created);
    EXPECT_TRUE(client.sent_after_subscribe);
    EXPECT_TRUE(client.unsubscribed);
    EXPECT_EQ(client.sent_text, "finish quickly");
    EXPECT_TRUE(client.created_options.loop_execution);
    EXPECT_EQ(client.created_options.loop_run_id, observed.id);
    EXPECT_EQ(client.created_options.cwd, root.string());
    EXPECT_TRUE(observed.worktree_path.empty());
    EXPECT_TRUE(observed.worktree_branch.empty());
    EXPECT_TRUE(observed.workspace_touched.empty());
    EXPECT_EQ(registry.size(), 0u);
}

TEST(LoopScheduler, DueRunCreatesVisibleSessionAndCapturesTerminalEvent) {
    check_scheduler_execution(false);
}

// 场景:同一工作区两个任务同一时刻到点;调度线程逐个同步启动,第一个启动时建会话
// 耗时超过宽限(50 秒;建 worktree、清理旧会话在真实环境里都可能这么慢,这里推进假时钟模拟)。
// 期望:两个任务都开出自己的会话,没有一条运行记录是错过。
// 回归:调度循环每一圈先把「到点超过宽限还没领」的任务记成 missed/daemon_offline,
// 第二个任务排在第一个的启动后面,被当成离线错过、不再运行。跳幅必须大于宽限,
// 否则不靠积压规则也能通过,测试就空转了。
TEST(LoopScheduler, SlowLaunchDoesNotMissOtherTasksDueAtTheSameTime) {
    const auto root = std::filesystem::temp_directory_path() /
        ("acecode-loop-scheduler-" + generate_uuid());
    std::filesystem::create_directories(root);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{root};

    AppConfig config;
    ModelProfile model;
    model.name = "model-a";
    model.provider = "openai";
    model.model = "stub";
    config.saved_models.push_back(model);
    ToolExecutor tools;
    PermissionManager permissions;
    SessionRegistryDeps deps;
    deps.tools = &tools;
    deps.cwd = root.string();
    deps.no_workspace_cache_root = (root / "no-workspace").string();
    deps.template_permissions = &permissions;
    SessionRegistry registry(std::move(deps));

    constexpr std::int64_t now = 2'000'000;
    std::atomic<std::int64_t> clock{now};
    FakeLoopSessionClient client;
    client.before_create = [&clock] { clock += kLoopLiveWakeGraceMs + 5'000; };
    LoopStore store(root / "loops.sqlite3");
    StoreError error;
    ASSERT_TRUE(store.initialize(&error)) << error.message;

    std::vector<std::string> ids;
    for (const char* name : {"first", "second"}) {
        auto loop = sample_loop();
        loop.id.clear();
        loop.name = name;
        loop.model_name = "model-a";
        loop.workspace_hash = "workspace";
        loop.workspace_cwd = root.string();
        loop.schedule.kind = ScheduleKind::Once;
        loop.schedule.once_at_ms = now;
        // 关掉错过后补跑:打开时第二个任务不靠积压规则也会补跑,这条测试就守不住积压规则了。
        loop.catch_up_missed = false;
        auto created = store.create_loop(loop, now - 1, &error);
        ASSERT_TRUE(created.has_value()) << error.message;
        ids.push_back(created->id);
    }

    LoopScheduler scheduler(store, registry, client, config, [&clock] { return clock.load(); });
    ASSERT_TRUE(scheduler.start(&error)) << error.message;
    std::vector<LoopRun> first_runs, second_runs;
    for (int i = 0; i < 200; ++i) {
        first_runs = store.list_runs(ids[0]);
        second_runs = store.list_runs(ids[1]);
        if (!first_runs.empty() && !second_runs.empty() &&
            !first_runs.front().session_id.empty() &&
            (second_runs.front().status == RunStatus::Missed ||
             !second_runs.front().session_id.empty())) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    scheduler.stop();

    ASSERT_EQ(first_runs.size(), 1u);
    ASSERT_EQ(second_runs.size(), 1u);
    EXPECT_NE(first_runs.front().status, RunStatus::Missed);
    EXPECT_NE(second_runs.front().status, RunStatus::Missed) << second_runs.front().reason;
    EXPECT_FALSE(second_runs.front().session_id.empty());
    EXPECT_EQ(client.create_count, 2);
}

constexpr std::int64_t kTimingNow = 2'000'000;
constexpr std::int64_t kTestPollMs = 20;

ModelProfile stub_model(const std::string& name) {
    ModelProfile model;
    model.name = name;
    model.provider = "openai";
    model.model = "stub";
    return model;
}

// 下面几条调度时机测试共用:临时目录、带 model-a 的配置、空会话注册表、假会话客户端、
// 可以随手拨动的假时钟。dir 放第一个,最后析构,删目录时数据库已经关了。
struct SchedulerTimingHarness {
    struct TempDir {
        std::filesystem::path path;
        ~TempDir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } dir{std::filesystem::temp_directory_path() / ("acecode-loop-timing-" + generate_uuid())};
    AppConfig config;
    ToolExecutor tools;
    PermissionManager permissions;
    std::unique_ptr<SessionRegistry> registry;
    FakeLoopSessionClient client;
    LoopStore store{dir.path / "loops.sqlite3"};
    std::atomic<std::int64_t> clock{kTimingNow};
    bool ready = false;

    explicit SchedulerTimingHarness(const std::function<void(SessionRegistryDeps&)>& customize = {}) {
        std::filesystem::create_directories(dir.path);
        config.saved_models.push_back(stub_model("model-a"));
        SessionRegistryDeps deps;
        deps.tools = &tools;
        deps.cwd = dir.path.string();
        deps.no_workspace_cache_root = (dir.path / "no-workspace").string();
        deps.template_permissions = &permissions;
        if (customize) customize(deps);
        registry = std::make_unique<SessionRegistry>(std::move(deps));
        StoreError error;
        ready = store.initialize(&error);
    }

    // 直接写库建一个单次任务(不经过调度器的 notify),返回任务 id。
    std::string add_once_task(std::int64_t once_at, const std::string& model = "model-a",
                              bool catch_up_missed = true) {
        auto loop = sample_loop();
        loop.id.clear();
        loop.model_name = model;
        loop.catch_up_missed = catch_up_missed;
        loop.workspace_hash = "workspace";
        loop.workspace_cwd = dir.path.string();
        loop.schedule.kind = ScheduleKind::Once;
        loop.schedule.once_at_ms = once_at;
        StoreError error;
        auto created = store.create_loop(loop, once_at - 1, &error);
        return created ? created->id : std::string{};
    }

    std::unique_ptr<LoopScheduler> make_scheduler() {
        return std::make_unique<LoopScheduler>(
            store, *registry, client, config, [this] { return clock.load(); }, kTestPollMs);
    }

    // 等这个任务的第一条运行记录走到终态(完成 / 失败 / 错过),最多 2 秒。
    std::optional<LoopRun> wait_terminal_run(const std::string& id) {
        for (int i = 0; i < 200; ++i) {
            const auto runs = store.list_runs(id);
            if (!runs.empty() && (runs.front().status == RunStatus::Completed ||
                                  runs.front().status == RunStatus::Failed ||
                                  runs.front().status == RunStatus::Missed)) {
                return runs.front();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return std::nullopt;
    }
};

// 触发场景:每天到点的任务,调度线程在电脑休眠前算好了等待;休眠的时间不计入等待,
// 醒来时已经过点 30 秒(这里不发 notify,直接把假时钟拨到到点后 30 秒来模拟)。
// 期望:调度线程在一个轮询周期内自己发现,照常运行,不记成错过。
// 回归:以前一次等到下次到点(这里要真等 60 秒才醒),醒来又只给 5 秒宽限;会休眠的
// 笔记本上每天到点的任务几乎都被记成 missed/daemon_offline。
TEST(LoopScheduler, LateWakeWithinGraceStillRunsWithoutNotify) {
    SchedulerTimingHarness h;
    ASSERT_TRUE(h.ready);
    const auto due = kTimingNow + 60'000;
    const auto id = h.add_once_task(due);
    ASSERT_FALSE(id.empty());
    auto scheduler = h.make_scheduler();
    ASSERT_TRUE(scheduler->start());
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_TRUE(h.store.list_runs(id).empty());

    h.clock = due + 30'000;
    const auto run = h.wait_terminal_run(id);
    scheduler->stop();
    ASSERT_TRUE(run.has_value());
    EXPECT_EQ(run->status, RunStatus::Completed) << run->reason;
    EXPECT_EQ(h.client.create_count, 1);
}

// 触发场景:关掉「错过后补跑」的任务,电脑在到点时正睡着,醒来时已经过点超过宽限。
// 期望:记为错过(daemon_offline),不补跑,也不建会话。
TEST(LoopScheduler, LateWakeBeyondGraceIsRecordedAsMissed) {
    SchedulerTimingHarness h;
    ASSERT_TRUE(h.ready);
    const auto due = kTimingNow + 60'000;
    const auto id = h.add_once_task(due, "model-a", false);
    ASSERT_FALSE(id.empty());
    auto scheduler = h.make_scheduler();
    ASSERT_TRUE(scheduler->start());

    h.clock = due + kLoopLiveWakeGraceMs + 60'000;
    const auto run = h.wait_terminal_run(id);
    scheduler->stop();
    ASSERT_TRUE(run.has_value());
    EXPECT_EQ(run->status, RunStatus::Missed);
    EXPECT_EQ(run->reason, "daemon_offline");
    EXPECT_EQ(h.client.create_count, 0);
}

// 触发场景:默认打开「错过后补跑」的任务,电脑在到点时正睡着,醒来时已经过点超过宽限。
// 期望:醒来后补跑一次,不记错过。
TEST(LoopScheduler, LateWakeBeyondGraceCatchesUpOnce) {
    SchedulerTimingHarness h;
    ASSERT_TRUE(h.ready);
    const auto due = kTimingNow + 60'000;
    const auto id = h.add_once_task(due);
    ASSERT_FALSE(id.empty());
    auto scheduler = h.make_scheduler();
    ASSERT_TRUE(scheduler->start());

    h.clock = due + kLoopLiveWakeGraceMs + 60'000;
    const auto run = h.wait_terminal_run(id);
    scheduler->stop();
    ASSERT_TRUE(run.has_value());
    EXPECT_EQ(run->status, RunStatus::Completed) << run->reason;
    EXPECT_EQ(run->scheduled_at_ms, due);
    EXPECT_EQ(h.client.create_count, 1);
}

// 触发场景:每分钟一次的任务,电脑关了 8 小时,开机后 daemon 才起来(走 start() 那条路)。
// 期望:480 次错过只补跑一次,之后下次时间在将来,不再连续领取。
// 回归:合并若不在领取时做,会被逐次领取、连跑几百次。
TEST(LoopScheduler, StartupHoursLaterRunsAnEveryMinuteTaskOnlyOnce) {
    SchedulerTimingHarness h;
    ASSERT_TRUE(h.ready);
    auto every_minute = sample_loop();
    every_minute.id.clear();
    every_minute.model_name = "model-a";
    every_minute.schedule.kind = ScheduleKind::Interval;
    every_minute.schedule.interval_value = 1;
    every_minute.schedule.interval_unit = IntervalUnit::Minutes;
    every_minute.schedule.anchor_ms = kTimingNow;
    const auto created = h.store.create_loop(every_minute, kTimingNow - 1);
    ASSERT_TRUE(created.has_value());

    h.clock = kTimingNow + 8 * kLoopHourMs + 30'000;
    auto scheduler = h.make_scheduler();
    ASSERT_TRUE(scheduler->start());
    const auto run = h.wait_terminal_run(created->id);
    // 多给几个轮询周期,确认没有接着领第二次。
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    scheduler->stop();
    ASSERT_TRUE(run.has_value());
    EXPECT_EQ(run->status, RunStatus::Completed) << run->reason;
    EXPECT_EQ(run->missed_count, 8 * 60 + 1);
    EXPECT_EQ(h.store.list_runs(created->id).size(), 1u);
    EXPECT_EQ(h.client.create_count, 1);
    const auto loop = h.store.get_loop(created->id);
    ASSERT_TRUE(loop.has_value());
    EXPECT_GT(loop->next_run_at_ms.value_or(0), h.clock.load());
}

// 触发场景:到点后 20 秒 daemon 才起来(升级重启、开另一个工作区新起 daemon、刚开机)。
// 期望:启动时与调度循环用同一个宽限,这次照常运行。
// 回归:启动时零宽限,刚过点的任务直接记成错过;别的 daemon 正要领的任务也会被新起的
// daemon 抢先记成错过。
TEST(LoopScheduler, StartupShortlyAfterDueTimeStillRuns) {
    SchedulerTimingHarness h;
    ASSERT_TRUE(h.ready);
    const auto id = h.add_once_task(kTimingNow);
    ASSERT_FALSE(id.empty());
    h.clock = kTimingNow + 20'000;
    auto scheduler = h.make_scheduler();
    ASSERT_TRUE(scheduler->start());
    const auto run = h.wait_terminal_run(id);
    scheduler->stop();
    ASSERT_TRUE(run.has_value());
    EXPECT_EQ(run->status, RunStatus::Completed) << run->reason;
}

// 触发场景:调度器启动时库里没有任务,之后别的进程(另一个工作区的 daemon)直接往
// 共用的任务库里写了一个任务,本进程收不到 notify_changed。
// 期望:下一个轮询周期就看到它,到点照常运行。
// 回归:以前没有任务时无限期等待,只有本进程改任务才会醒。
TEST(LoopScheduler, TaskWrittenByAnotherProcessIsPickedUpWithoutNotify) {
    SchedulerTimingHarness h;
    ASSERT_TRUE(h.ready);
    auto scheduler = h.make_scheduler();
    ASSERT_TRUE(scheduler->start());
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const auto due = kTimingNow + 1'000;
    const auto id = h.add_once_task(due);
    ASSERT_FALSE(id.empty());
    h.clock = due;
    const auto run = h.wait_terminal_run(id);
    scheduler->stop();
    ASSERT_TRUE(run.has_value());
    EXPECT_EQ(run->status, RunStatus::Completed) << run->reason;
}

// 触发场景:桌面版两个工作区各一个 daemon。用户在 A 里新加模型 model-b 并建任务;到点时
// 由 B 领到,而 B 内存里的配置还没有 model-b(只在发消息前才读入 config.json 的改动)。
// 这里调度器自己的配置和注册表的配置都没有 model-b,注册表的刷新回调会把它读进来。
// 期望:启动前先刷新配置,model-b 的任务照常运行、不被停用;配置里真没有的 model-c
// 仍按原规则记 model_unavailable 并停用任务。
// 回归:以前只看本进程内存里的旧模型表,model-b 的任务被判不可用并停用,之后再也不触发。
TEST(LoopScheduler, ModelAddedByAnotherProcessIsReadBeforeLaunch) {
    AppConfig live_config;
    live_config.saved_models.push_back(stub_model("model-a"));
    std::atomic<int> syncs{0};
    SchedulerTimingHarness h([&live_config, &syncs](SessionRegistryDeps& deps) {
        deps.config = &live_config;
        deps.sync_model_config = [&live_config, &syncs] {
            ++syncs;
            if (live_config.saved_models.size() == 1) {
                live_config.saved_models.push_back(stub_model("model-b"));
            }
        };
    });
    ASSERT_TRUE(h.ready);
    const auto synced_id = h.add_once_task(kTimingNow, "model-b");
    ASSERT_FALSE(synced_id.empty());
    // 停用会按当前时间重算日程,已过点的单次任务重算不出来、停不掉,所以这条用每小时一次。
    auto hourly = sample_loop();
    hourly.id.clear();
    hourly.model_name = "model-c";
    hourly.schedule.kind = ScheduleKind::Interval;
    hourly.schedule.interval_value = 1;
    hourly.schedule.interval_unit = IntervalUnit::Hours;
    hourly.schedule.anchor_ms = kTimingNow;
    const auto missing_created = h.store.create_loop(hourly, kTimingNow - 1);
    ASSERT_TRUE(missing_created.has_value());
    const auto missing_id = missing_created->id;
    auto scheduler = h.make_scheduler();
    ASSERT_TRUE(scheduler->start());
    const auto synced = h.wait_terminal_run(synced_id);
    const auto missing = h.wait_terminal_run(missing_id);
    // 运行记录先写失败、随后才停用任务,等停用落库再停调度器。
    for (int i = 0; i < 200; ++i) {
        const auto loop = h.store.get_loop(missing_id);
        if (loop && !loop->enabled) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    scheduler->stop();

    ASSERT_TRUE(synced.has_value());
    EXPECT_EQ(synced->status, RunStatus::Completed) << synced->reason;
    EXPECT_GE(syncs.load(), 1);
    const auto synced_loop = h.store.get_loop(synced_id);
    ASSERT_TRUE(synced_loop.has_value());
    EXPECT_TRUE(synced_loop->enabled);

    ASSERT_TRUE(missing.has_value());
    EXPECT_EQ(missing->status, RunStatus::Failed);
    EXPECT_EQ(missing->reason, "model_unavailable");
    const auto missing_loop = h.store.get_loop(missing_id);
    ASSERT_TRUE(missing_loop.has_value());
    EXPECT_FALSE(missing_loop->enabled);
}

// 账号模型测试共用:注册表接一份「活」配置,刷新回调被调到第 publish_on_call 次时才把
// 账号模型目录发布进去(0 = 永远不发布),模拟桌面页面第一次同步之前的那段时间。
struct AccountCatalogFeed {
    AppConfig live_config;
    std::atomic<int> syncs{0};
    int publish_on_call = 0;

    std::function<void(SessionRegistryDeps&)> wire() {
        return [this](SessionRegistryDeps& deps) {
            deps.config = &live_config;
            deps.sync_model_config = [this] {
                const int call = ++syncs;
                if (publish_on_call == 0 || call < publish_on_call || live_config.desktop_catalog) return;
                auto catalog = std::make_shared<DesktopCatalog>();
                ModelProfile aurora = stub_model("(acecode:42) aurora");
                catalog->profiles.push_back(aurora);
                live_config.desktop_catalog = catalog;
            };
        };
    }
};

// 触发场景:开机后桌面版刚把 daemon 拉起来,一个用账号模型的任务就到点了;账号模型要等
// 页面第一次同步才发布进配置,调度器领到任务时还没有。
// 期望:启动后的等待期内反复核对,目录一到就照常运行,任务保持启用。
// 回归:没有等待时,这类任务开机后第一次到点必然失败。
TEST(LoopScheduler, AccountModelPublishedShortlyAfterStartupStillRuns) {
    AccountCatalogFeed feed;
    feed.publish_on_call = 3;
    SchedulerTimingHarness h(feed.wire());
    ASSERT_TRUE(h.ready);
    const auto id = h.add_once_task(kTimingNow, "(acecode:42) aurora");
    ASSERT_FALSE(id.empty());
    auto scheduler = h.make_scheduler();
    ASSERT_TRUE(scheduler->start());
    const auto run = h.wait_terminal_run(id);
    scheduler->stop();
    ASSERT_TRUE(run.has_value());
    EXPECT_EQ(run->status, RunStatus::Completed) << run->reason;
    EXPECT_GE(feed.syncs.load(), 3);
    EXPECT_EQ(h.client.create_count, 1);
}

// 触发场景:用账号模型的每小时任务到点,但账号模型一直没有(退出了登录、换了账号、
// 页面始终没打开),等待期也过了。
// 期望:本次记失败,原因 account_model_unavailable,任务保持启用,下次到点再试。
// 回归:以前与本地模型一样记 model_unavailable 并停用任务,重新登录后任务也不会再触发。
TEST(LoopScheduler, MissingAccountModelFailsTheRunButKeepsTheTaskEnabled) {
    AccountCatalogFeed feed;
    SchedulerTimingHarness h(feed.wire());
    ASSERT_TRUE(h.ready);
    auto hourly = sample_loop();
    hourly.id.clear();
    hourly.model_name = "(acecode:42) aurora";
    hourly.schedule.kind = ScheduleKind::Interval;
    hourly.schedule.interval_value = 1;
    hourly.schedule.interval_unit = IntervalUnit::Hours;
    hourly.schedule.anchor_ms = kTimingNow;
    const auto created = h.store.create_loop(hourly, kTimingNow - 1);
    ASSERT_TRUE(created.has_value());
    auto scheduler = h.make_scheduler();
    ASSERT_TRUE(scheduler->start());
    // 先等任务被领走(运行记录出现、停在等账号模型),再把时钟拨过等待期;
    // 先拨时钟的话,这次到点会因超出宽限被记成错过,测的就不是这条路了。
    for (int i = 0; i < 200 && h.store.list_runs(created->id).empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_FALSE(h.store.list_runs(created->id).empty());
    h.clock = kTimingNow + kAccountModelStartupWaitMs + 1;
    const auto run = h.wait_terminal_run(created->id);
    scheduler->stop();
    ASSERT_TRUE(run.has_value());
    EXPECT_EQ(run->status, RunStatus::Failed);
    EXPECT_EQ(run->reason, "account_model_unavailable");
    EXPECT_EQ(h.client.create_count, 0);
    const auto loop = h.store.get_loop(created->id);
    ASSERT_TRUE(loop.has_value());
    EXPECT_TRUE(loop->enabled);
}

TEST(LoopScheduler, OverlappingManualRunsCreateSeparateSessionsAndPreserveDisabledTask) {
    check_scheduler_execution(true);
}

TEST(LoopScheduler, ShutdownInterruptsQueuedManualRunsWithoutLaunchingThem) {
    check_scheduler_execution(true, true);
}

// 场景:LOOP 建了 worktree,launch 时对主 checkout 拍下 git status 基线;运行
// 期间有写入绕过边界落到了主 checkout(这里直接在仓库里新建文件模拟)。
// 期望:detect_workspace_touched 报出该文件;快照没变时为空;git 打不开的目录
// (.git 指针文件损坏)当作"不可知"返回空,而不是把目录里的一切都算成改动。
TEST(LoopScheduler, DetectWorkspaceTouchedReportsFilesAddedAfterBaseline) {
    if (!worktree::run_git({"--version"}, "").ok()) {
        GTEST_SKIP() << "git not available on this machine";
    }
    const auto root = std::filesystem::temp_directory_path() /
        ("acecode-loop-touched-" + generate_uuid());
    std::filesystem::create_directories(root);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{root};
    const std::string repo = path_to_utf8(root);
    ASSERT_TRUE(worktree::run_git({"init", "-b", "main"}, repo).ok());

    auto baseline = worktree::list_status_lines(repo);
    ASSERT_TRUE(baseline.has_value());
    EXPECT_TRUE(detect_workspace_touched(repo, *baseline).empty());

    {
        std::ofstream out(root / "escaped.txt", std::ios::binary);
        out << "bypassed the worktree\n";
    }
    EXPECT_EQ(detect_workspace_touched(repo, *baseline),
              std::vector<std::string>{"escaped.txt"});

    const auto broken = std::filesystem::temp_directory_path() /
        ("acecode-loop-broken-" + generate_uuid());
    std::filesystem::create_directories(broken);
    Cleanup broken_cleanup{broken};
    {
        std::ofstream marker(broken / ".git", std::ios::binary);
        marker << "not a gitfile\n";
        std::ofstream out(broken / "file.txt", std::ios::binary);
        out << "x\n";
    }
    EXPECT_FALSE(worktree::list_status_lines(path_to_utf8(broken)).has_value());
    EXPECT_TRUE(detect_workspace_touched(path_to_utf8(broken), {}).empty());
}

} // namespace
} // namespace acecode::loop
