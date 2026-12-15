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
#include <future>
#include <thread>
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

class FakeLoopSessionClient final : public SessionClient {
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
// 耗时 6 秒(建 worktree、清理旧会话在真实环境里都可能这么慢,这里推进假时钟模拟)。
// 期望:两个任务都开出自己的会话,没有一条运行记录是错过。
// 回归:调度循环每一圈先把「到点超过 5 秒还没领」的任务记成 missed/daemon_offline,
// 第二个任务排在第一个的启动后面,被当成离线错过、不再运行。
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
    client.before_create = [&clock] { clock += 6'000; };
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
