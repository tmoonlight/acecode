#include <gtest/gtest.h>

#include "loop/loop_store.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <filesystem>
#include <random>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace acecode::loop;

namespace {

fs::path temp_database(const std::string& hint) {
    auto dir = fs::temp_directory_path() /
        ("acecode_loop_store_" + hint + "_" + std::to_string(std::random_device{}()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir / "scheduled-loops.sqlite3";
}

bool create_legacy_database(const fs::path& path, bool with_run_history = false) {
    sqlite3* db = nullptr;
    const std::string path_text = path.string();
    if (sqlite3_open(path_text.c_str(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return false;
    }
    const char* sql =
        "CREATE TABLE loops("
        "id TEXT PRIMARY KEY,name TEXT NOT NULL,prompt TEXT NOT NULL,"
        "workspace_hash TEXT NOT NULL DEFAULT '',workspace_cwd TEXT NOT NULL DEFAULT '',"
        "model_name TEXT NOT NULL,permission_mode TEXT NOT NULL,"
        "schedule_json TEXT NOT NULL,schedule_expr TEXT NOT NULL,"
        "next_run_at_ms INTEGER NULL,enabled INTEGER NOT NULL DEFAULT 1,"
        "created_at_ms INTEGER NOT NULL,updated_at_ms INTEGER NOT NULL);"
        "INSERT INTO loops(id,name,prompt,workspace_hash,workspace_cwd,model_name,"
        "permission_mode,schedule_json,schedule_expr,next_run_at_ms,enabled,"
        "created_at_ms,updated_at_ms) VALUES("
        "'legacy','Legacy','Inspect','hash','C:/workspace/hash','model-a','yolo',"
        "'{\"kind\":\"once\",\"once_at_ms\":10000}',"
        "'once:10000',10000,1,1,1);";
    int rc = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
    if (rc == SQLITE_OK && with_run_history) {
        const char* run_history =
            "CREATE TABLE loop_runs("
            "id TEXT PRIMARY KEY,loop_id TEXT NOT NULL,scheduled_at_ms INTEGER NOT NULL,"
            "started_at_ms INTEGER NULL,finished_at_ms INTEGER NULL,status TEXT NOT NULL,"
            "reason TEXT NOT NULL DEFAULT '',missed_count INTEGER NOT NULL DEFAULT 1,"
            "session_id TEXT NOT NULL DEFAULT '',worktree_path TEXT NOT NULL DEFAULT '',"
            "worktree_branch TEXT NOT NULL DEFAULT '',owner_id TEXT NOT NULL DEFAULT '',"
            "workspace_touched TEXT NOT NULL DEFAULT '',workspace_cwd TEXT,"
            "UNIQUE(loop_id,scheduled_at_ms),"
            "FOREIGN KEY(loop_id) REFERENCES loops(id) ON DELETE CASCADE);"
            "INSERT INTO loop_runs VALUES('old-run','legacy',2000,2000,3000,'completed',"
            "'',1,'old-session','C:/old-tree','old-branch','old-owner',"
            "'docs/notes.md','C:/old-workspace');";
        rc = sqlite3_exec(db, run_history, nullptr, nullptr, nullptr);
    }
    sqlite3_close(db);
    return rc == SQLITE_OK;
}

LoopDefinition once_loop(const std::string& name,
                         std::int64_t when,
                         const std::string& workspace = {}) {
    LoopDefinition value;
    value.name = name;
    value.prompt = "Inspect and finish the requested code work.";
    value.model_name = "model-a";
    value.permission_mode = "yolo";
    if (!workspace.empty()) {
        value.workspace_hash = workspace;
        value.workspace_cwd = "C:/workspace/" + workspace;
    }
    value.schedule.kind = ScheduleKind::Once;
    value.schedule.once_at_ms = when;
    return value;
}

LoopDefinition daily_loop(const std::string& name,
                          int hour,
                          const std::string& workspace) {
    auto value = once_loop(name, 1);
    value.workspace_hash = workspace;
    value.workspace_cwd = "C:/workspace/" + workspace;
    value.schedule.kind = ScheduleKind::Period;
    value.schedule.period = PeriodKind::Daily;
    value.schedule.hour = hour;
    value.schedule.minute = 0;
    value.schedule.timezone_offset_minutes = 0;
    return value;
}

} // namespace

TEST(LoopStore, InitializesCrudAndEnableState) {
    const auto path = temp_database("crud");
    LoopStore store(path);
    StoreError error;
    ASSERT_TRUE(store.initialize(&error)) << error.message;
    EXPECT_TRUE(fs::exists(path));

    auto created = store.create_loop(once_loop("one", 10'000), 1'000, &error);
    ASSERT_TRUE(created.has_value()) << error.message;
    EXPECT_FALSE(created->id.empty());
    EXPECT_EQ(created->next_run_at_ms, 10'000);
    EXPECT_FALSE(created->use_worktree);

    auto listed = store.list_loops(&error);
    ASSERT_EQ(listed.size(), 1u) << error.message;
    EXPECT_EQ(listed[0].name, "one");

    auto edit = *created;
    edit.name = "renamed";
    edit.prompt = "updated prompt";
    edit.use_worktree = true;
    auto updated = store.update_loop(created->id, edit, 2'000, &error);
    ASSERT_TRUE(updated.has_value()) << error.message;
    EXPECT_EQ(updated->name, "renamed");
    EXPECT_TRUE(updated->use_worktree);
    EXPECT_EQ(updated->created_at_ms, created->created_at_ms);

    auto disabled = store.set_loop_enabled(created->id, false, 3'000, &error);
    ASSERT_TRUE(disabled.has_value()) << error.message;
    EXPECT_FALSE(disabled->enabled);
    EXPECT_FALSE(disabled->next_run_at_ms.has_value());

    ASSERT_TRUE(store.delete_loop(created->id, &error)) << error.message;
    EXPECT_TRUE(store.list_loops(&error).empty());
}

TEST(LoopStore, ManualRunPreservesDisabledAndExpiredSchedule) {
    LoopStore store(temp_database("manual"));
    StoreError error;
    ASSERT_TRUE(store.initialize(&error));
    auto loop = store.create_loop(once_loop("manual", 10'000), 1'000, &error);
    ASSERT_TRUE(loop);
    auto claimed = store.claim_now(loop->id, 2'000, "owner", &error);
    ASSERT_EQ(claimed.disposition, ClaimDisposition::Claimed) << error.message;
    EXPECT_EQ(store.get_loop(loop->id)->next_run_at_ms, loop->next_run_at_ms);
    ASSERT_TRUE(store.update_run_state(claimed.run->id, RunStatus::Completed, 3'000));
    auto disabled = store.set_loop_enabled(loop->id, false, 4'000);
    ASSERT_TRUE(disabled);
    auto manual = store.claim_now(loop->id, 20'000, "owner", &error);
    ASSERT_TRUE(manual.run) << error.message;
    EXPECT_EQ(manual.run->scheduled_at_ms, 20'000);
    EXPECT_FALSE(store.get_loop(loop->id)->enabled);
    EXPECT_EQ(store.get_loop(loop->id)->next_run_at_ms, disabled->next_run_at_ms);
    EXPECT_EQ(store.get_loop(loop->id)->updated_at_ms, disabled->updated_at_ms);
    const auto again = store.claim_now(loop->id, 20'001, "owner", &error);
    ASSERT_TRUE(again.run) << error.message;
    EXPECT_NE(again.run->id, manual.run->id);
    EXPECT_FALSE(store.claim_now("missing", 20'002, "owner", &error).run);
    EXPECT_EQ(error.code, "NOT_FOUND");
}

TEST(LoopStore, ConcurrentManualClaimsAtSameTimeCreateDistinctRuns) {
    const auto path = temp_database("manual_race");
    LoopStore store(path), other(path);
    ASSERT_TRUE(store.initialize());
    ASSERT_TRUE(other.initialize());
    auto loop = store.create_loop(once_loop("manual", 10'000), 1'000);
    ASSERT_TRUE(loop);
    ClaimResult first, second;
    std::thread a([&] { first = store.claim_now(loop->id, 10'000, "first"); });
    std::thread b([&] { second = other.claim_now(loop->id, 10'000, "second"); });
    a.join(); b.join();
    ASSERT_TRUE(first.run);
    ASSERT_TRUE(second.run);
    EXPECT_NE(first.run->id, second.run->id);
    EXPECT_EQ(first.run->scheduled_at_ms, 10'000);
    EXPECT_EQ(second.run->scheduled_at_ms, 10'000);
    EXPECT_EQ(store.list_runs(loop->id).size(), 2u);
    // 两次手动运行都还没结束时到点:自动运行照常开始,不再记为 workspace_busy 错过。
    const auto automatic = store.claim_due(10'000, "automatic");
    EXPECT_EQ(automatic.disposition, ClaimDisposition::Claimed);
    ASSERT_TRUE(automatic.run);
    EXPECT_EQ(automatic.run->status, RunStatus::Running);
    EXPECT_TRUE(automatic.run->reason.empty());
    EXPECT_EQ(store.list_runs(loop->id).size(), 3u);
}

TEST(LoopStore, ManualRunIgnoresBusyWorkspaceAndAllowsConcurrentExecution) {
    LoopStore store(temp_database("manual_workspace"));
    ASSERT_TRUE(store.initialize());
    auto a = store.create_loop(once_loop("one", 60'000, "workspace"), 1'000);
    auto b = store.create_loop(once_loop("two", 180'000, "workspace"), 1'000);
    ASSERT_TRUE(a); ASSERT_TRUE(b);
    auto claimed = store.claim_now(a->id, 2'000, "owner");
    ASSERT_TRUE(claimed.run);
    ASSERT_TRUE(store.update_run_state(claimed.run->id, RunStatus::WaitingUser, 2'001));
    StoreError error;
    auto second_claim = store.claim_now(b->id, 3'000, "owner", &error);
    ASSERT_TRUE(second_claim.run) << error.message;
    EXPECT_NE(second_claim.run->id, claimed.run->id);
    EXPECT_EQ(store.list_runs(b->id).size(), 1u);
    ASSERT_TRUE(store.interrupt_owner_runs("owner", 4'000));
    EXPECT_EQ(store.list_runs(a->id).front().status, RunStatus::Failed);
    EXPECT_TRUE(store.claim_now(b->id, 5'000, "new-owner").run);
    EXPECT_EQ(store.list_runs(b->id).size(), 2u);
}

TEST(LoopStore, MigratesExistingRunHistoryAndPreservesSameTimestampOrder) {
    const auto path = temp_database("manual_history");
    ASSERT_TRUE(create_legacy_database(path, true));
    LoopStore store(path);
    StoreError error;
    ASSERT_TRUE(store.initialize(&error)) << error.message;

    auto first = store.claim_now("legacy", 2'000, "owner", &error);
    auto second = store.claim_now("legacy", 2'000, "owner", &error);
    ASSERT_TRUE(first.run) << error.message;
    ASSERT_TRUE(second.run) << error.message;
    ASSERT_TRUE(store.update_run_state(first.run->id, RunStatus::Completed, 4'000, {}, "new-first"));
    ASSERT_TRUE(store.update_run_state(second.run->id, RunStatus::Completed, 4'000, {}, "new-second"));

    const auto runs = store.list_runs("legacy");
    ASSERT_EQ(runs.size(), 3u);
    EXPECT_EQ(runs[0].id, second.run->id);
    EXPECT_EQ(runs[1].id, first.run->id);
    EXPECT_EQ(runs[2].id, "old-run");
    EXPECT_EQ(runs[2].worktree_path, "C:/old-tree");
    EXPECT_EQ(runs[2].worktree_branch, "old-branch");
    EXPECT_EQ(runs[2].workspace_touched, (std::vector<std::string>{"docs/notes.md"}));
    EXPECT_EQ(runs[2].owner_id, "old-owner");

    const auto sessions = store.list_run_sessions("legacy");
    ASSERT_EQ(sessions.size(), 3u);
    EXPECT_EQ(sessions[0].id, "new-second");
    EXPECT_EQ(sessions[1].id, "new-first");
    EXPECT_EQ(sessions[2].id, "old-session");
    EXPECT_EQ(sessions[2].workspace_cwd, "C:/old-workspace");
}

TEST(LoopStore, MigratesLegacyLoopsToWorktreeWithoutChangingNewDefault) {
    const auto path = temp_database("legacy_worktree");
    ASSERT_TRUE(create_legacy_database(path));

    LoopStore store(path);
    StoreError error;
    ASSERT_TRUE(store.initialize(&error)) << error.message;

    auto legacy = store.get_loop("legacy", &error);
    ASSERT_TRUE(legacy.has_value()) << error.message;
    EXPECT_TRUE(legacy->use_worktree);

    auto created = store.create_loop(once_loop("new", 20'000), 1'000, &error);
    ASSERT_TRUE(created.has_value()) << error.message;
    EXPECT_FALSE(created->use_worktree);
    auto reloaded = store.get_loop(created->id, &error);
    ASSERT_TRUE(reloaded.has_value()) << error.message;
    EXPECT_FALSE(reloaded->use_worktree);
}

// 场景:同一工作区里两个每天运行的任务,把第二个改成与第一个同一分钟,再新建第三个
// 同一分钟的任务。
// 期望:修改和新建都成功,时间按新值保存。
// 回归:以前这里返回 SCHEDULE_CONFLICT(网页提示「执行时间与已有定时任务冲突」),
// 因为同一工作区同时运行会被记为错过;现在允许同时运行,冲突检查随之取消。
TEST(LoopStore, SameMinuteScheduleInSameWorkspaceIsAccepted) {
    LoopStore store(temp_database("same_minute"));
    ASSERT_TRUE(store.initialize());
    StoreError error;
    auto first = store.create_loop(daily_loop("first", 9, "same"), 0, &error);
    auto second = store.create_loop(daily_loop("second", 10, "same"), 0, &error);
    ASSERT_TRUE(first.has_value()) << error.message;
    ASSERT_TRUE(second.has_value()) << error.message;

    auto same_minute = *second;
    same_minute.schedule.hour = 9;
    auto updated = store.update_loop(second->id, same_minute, 0, &error);
    ASSERT_TRUE(updated.has_value()) << error.message;
    EXPECT_EQ(updated->schedule.hour, 9);
    EXPECT_EQ(updated->next_run_at_ms, first->next_run_at_ms);

    auto third = store.create_loop(daily_loop("third", 9, "same"), 0, &error);
    ASSERT_TRUE(third.has_value()) << error.message;
    EXPECT_EQ(third->next_run_at_ms, first->next_run_at_ms);
}

TEST(LoopStore, TwoConnectionsClaimOccurrenceOnlyOnce) {
    const auto path = temp_database("claim");
    LoopStore first(path);
    LoopStore second(path);
    ASSERT_TRUE(first.initialize());
    ASSERT_TRUE(second.initialize());
    auto loop = first.create_loop(once_loop("once", 10'000), 1'000);
    ASSERT_TRUE(loop.has_value());

    StoreError error;
    auto claim_a = first.claim_due(10'000, "owner-a", &error);
    ASSERT_EQ(claim_a.disposition, ClaimDisposition::Claimed) << error.message;
    auto claim_b = second.claim_due(10'000, "owner-b", &error);
    EXPECT_EQ(claim_b.disposition, ClaimDisposition::None);

    auto runs = first.list_runs(loop->id, 10, &error);
    ASSERT_EQ(runs.size(), 1u) << error.message;
    EXPECT_EQ(runs[0].owner_id, "owner-a");
    EXPECT_EQ(runs[0].status, RunStatus::Running);
}

// 场景:同一工作区的第一个任务在等用户确认(waiting_user),第二个任务到点;
// 再加一个与第二个同一时刻到点的第三个任务。
// 期望:第二、第三个都开始运行,三条运行记录同时处于活动状态。
// 回归:以前第二、第三个被记为 missed/workspace_busy,定时任务页显示
// 「工作空间在该时间已有定时任务运行，已错过且不会补跑」。
TEST(LoopStore, OtherLoopsInSameWorkspaceRunConcurrently) {
    LoopStore store(temp_database("busy"));
    ASSERT_TRUE(store.initialize());
    auto first = store.create_loop(once_loop("first", 10'000, "workspace"), 0);
    auto second = store.create_loop(once_loop("second", 70'000, "workspace"), 0);
    auto third = store.create_loop(once_loop("third", 70'000, "workspace"), 0);
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    ASSERT_TRUE(third.has_value());

    auto running = store.claim_due(10'000, "owner");
    ASSERT_EQ(running.disposition, ClaimDisposition::Claimed);
    ASSERT_TRUE(store.update_run_state(running.run->id, RunStatus::WaitingUser, 10'001));

    std::vector<std::string> claimed_loops;
    for (int i = 0; i < 2; ++i) {
        auto claim = store.claim_due(70'000, "owner");
        ASSERT_EQ(claim.disposition, ClaimDisposition::Claimed);
        ASSERT_TRUE(claim.run.has_value());
        EXPECT_EQ(claim.run->status, RunStatus::Running);
        EXPECT_TRUE(claim.run->reason.empty());
        claimed_loops.push_back(claim.loop->id);
    }
    std::sort(claimed_loops.begin(), claimed_loops.end());
    std::vector<std::string> expected{second->id, third->id};
    std::sort(expected.begin(), expected.end());
    EXPECT_EQ(claimed_loops, expected);
    EXPECT_EQ(store.claim_due(70'000, "owner").disposition, ClaimDisposition::None);
    EXPECT_EQ(store.list_runs(first->id).front().status, RunStatus::WaitingUser);
}

// 场景:每 1 分钟运行一次的任务,上一次运行还没结束(running)时下一次到点。
// 期望:下一次照常开始,与上一次重叠运行,两条运行记录都在。
// 回归:以前同一任务有活动运行时到点会被记为 missed/workspace_busy。
TEST(LoopStore, SameLoopOverlapsItsPreviousRun) {
    LoopStore store(temp_database("overlap"));
    ASSERT_TRUE(store.initialize());
    LoopDefinition value = once_loop("every-minute", 1, "workspace");
    value.schedule.kind = ScheduleKind::Interval;
    value.schedule.interval_value = 1;
    value.schedule.interval_unit = IntervalUnit::Minutes;
    value.schedule.anchor_ms = 1'000;
    StoreError error;
    auto created = store.create_loop(value, 0, &error);
    ASSERT_TRUE(created.has_value()) << error.message;
    ASSERT_TRUE(created->next_run_at_ms.has_value());
    const auto first_due = *created->next_run_at_ms;

    auto first = store.claim_due(first_due, "owner");
    ASSERT_EQ(first.disposition, ClaimDisposition::Claimed);
    auto second = store.claim_due(first_due + kLoopMinuteMs, "owner");
    ASSERT_EQ(second.disposition, ClaimDisposition::Claimed);
    EXPECT_NE(second.run->id, first.run->id);
    EXPECT_EQ(second.run->scheduled_at_ms, first_due + kLoopMinuteMs);

    const auto runs = store.list_runs(created->id);
    ASSERT_EQ(runs.size(), 2u);
    EXPECT_EQ(runs[0].status, RunStatus::Running);
    EXPECT_EQ(runs[1].status, RunStatus::Running);
}

// 关掉「错过后补跑」的任务:离线期间的 4 次到点记成一条错过,下次时间跳到将来。
TEST(LoopStore, AggregatesOfflineMissedAndAdvances) {
    LoopStore store(temp_database("offline"));
    ASSERT_TRUE(store.initialize());
    LoopDefinition value = once_loop("interval", 1);
    value.catch_up_missed = false;
    value.schedule.kind = ScheduleKind::Interval;
    value.schedule.interval_value = 30;
    value.schedule.interval_unit = IntervalUnit::Minutes;
    value.schedule.anchor_ms = 1'000;
    auto created = store.create_loop(value, 0);
    ASSERT_TRUE(created.has_value());

    const auto now = 1'000 + 95 * kLoopMinuteMs;
    StoreError error;
    ASSERT_TRUE(store.record_offline_missed(now, "owner", &error)) << error.message;
    auto runs = store.list_runs(created->id, 10, &error);
    ASSERT_EQ(runs.size(), 1u) << error.message;
    EXPECT_EQ(runs[0].status, RunStatus::Missed);
    EXPECT_EQ(runs[0].reason, "daemon_offline");
    EXPECT_EQ(runs[0].missed_count, 4);
    auto updated = store.get_loop(created->id, &error);
    ASSERT_TRUE(updated.has_value());
    EXPECT_EQ(updated->next_run_at_ms, 1'000 + 120 * kLoopMinuteMs);
}

TEST(LoopStore, UpdatesRunLifecycleAndInterruptsOwner) {
    LoopStore store(temp_database("lifecycle"));
    ASSERT_TRUE(store.initialize());
    auto loop = store.create_loop(once_loop("once", 10'000), 0);
    ASSERT_TRUE(loop.has_value());
    auto claim = store.claim_due(10'000, "owner-a");
    ASSERT_TRUE(claim.run.has_value());

    StoreError error;
    ASSERT_TRUE(store.update_run_state(
        claim.run->id, RunStatus::WaitingUser, 11'000, {}, "session-1", "wt", "branch", &error))
        << error.message;
    auto runs = store.list_runs(loop->id, 10, &error);
    ASSERT_EQ(runs.size(), 1u);
    EXPECT_EQ(runs[0].status, RunStatus::WaitingUser);
    EXPECT_EQ(runs[0].session_id, "session-1");
    EXPECT_FALSE(runs[0].finished_at_ms.has_value());

    ASSERT_TRUE(store.interrupt_owner_runs("owner-a", 12'000, &error)) << error.message;
    runs = store.list_runs(loop->id, 10, &error);
    ASSERT_EQ(runs.size(), 1u);
    EXPECT_EQ(runs[0].status, RunStatus::Failed);
    EXPECT_EQ(runs[0].reason, "daemon_interrupted");
    EXPECT_EQ(runs[0].finished_at_ms, 12'000);
}

// 场景:定时任务运行中,调度器把会话事件写成最后活动时间,页面据此判断是否卡住。
// 期望:领取时活动时间等于开始时间;刷新只对未结束的运行生效;状态变化顺带写入当时
// 时刻;运行结束后零星到达的事件不能把活动时间改掉。
TEST(LoopStore, RunActivityIsRecordedOnlyWhileUnfinished) {
    LoopStore store(temp_database("activity"));
    ASSERT_TRUE(store.initialize());
    auto loop = store.create_loop(once_loop("once", 10'000), 0);
    ASSERT_TRUE(loop.has_value());
    auto claim = store.claim_due(10'000, "owner-a");
    ASSERT_TRUE(claim.run.has_value());
    StoreError error;
    auto runs = store.list_runs(loop->id, 10, &error);
    ASSERT_EQ(runs.size(), 1u) << error.message;
    EXPECT_EQ(runs[0].last_activity_at_ms, 10'000);

    ASSERT_TRUE(store.touch_run_activity(claim.run->id, 70'000, &error)) << error.message;
    runs = store.list_runs(loop->id, 10, &error);
    EXPECT_EQ(runs[0].last_activity_at_ms, 70'000);

    ASSERT_TRUE(store.update_run_state(claim.run->id, RunStatus::WaitingUser, 80'000, {},
                                       "session-1", {}, {}, &error)) << error.message;
    runs = store.list_runs(loop->id, 10, &error);
    EXPECT_EQ(runs[0].last_activity_at_ms, 80'000);

    ASSERT_TRUE(store.update_run_state(claim.run->id, RunStatus::Completed, 90'000, {},
                                       {}, {}, {}, &error)) << error.message;
    ASSERT_TRUE(store.touch_run_activity(claim.run->id, 99'000, &error)) << error.message;
    runs = store.list_runs(loop->id, 10, &error);
    EXPECT_EQ(runs[0].last_activity_at_ms, 90'000);
}

// 场景:v6 的库(loop_runs 已有 is_manual,但没有最后活动时间列)里留着一条执行中的
// 记录 —— 上一个 daemon 被强杀,没来得及收尾。
// 期望:initialize 补上可空列(v7),旧记录读出来没有活动时间,判断卡住时退回开始
// 时间:不到 30 分钟正常,满 30 分钟算卡住。
TEST(LoopStore, MigratesV6RunsWithoutActivityColumn) {
    const auto path = temp_database("activity_v6");
    ASSERT_TRUE(create_legacy_database(path));
    {
        sqlite3* db = nullptr;
        ASSERT_EQ(sqlite3_open(path.string().c_str(), &db), SQLITE_OK);
        const char* sql =
            "CREATE TABLE loop_runs("
            "id TEXT PRIMARY KEY,loop_id TEXT NOT NULL,scheduled_at_ms INTEGER NOT NULL,"
            "started_at_ms INTEGER NULL,finished_at_ms INTEGER NULL,status TEXT NOT NULL,"
            "reason TEXT NOT NULL DEFAULT '',missed_count INTEGER NOT NULL DEFAULT 1,"
            "session_id TEXT NOT NULL DEFAULT '',worktree_path TEXT NOT NULL DEFAULT '',"
            "worktree_branch TEXT NOT NULL DEFAULT '',owner_id TEXT NOT NULL DEFAULT '',"
            "workspace_touched TEXT NOT NULL DEFAULT '',workspace_cwd TEXT,"
            "is_manual INTEGER NOT NULL DEFAULT 0,"
            "FOREIGN KEY(loop_id) REFERENCES loops(id) ON DELETE CASCADE);"
            "INSERT INTO loop_runs(id,loop_id,scheduled_at_ms,started_at_ms,status,owner_id) "
            "VALUES('orphan','legacy',2000,2000,'running','dead-owner');";
        const int rc = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
        sqlite3_close(db);
        ASSERT_EQ(rc, SQLITE_OK);
    }
    LoopStore store(path);
    StoreError error;
    ASSERT_TRUE(store.initialize(&error)) << error.message;
    auto runs = store.list_runs("legacy", 10, &error);
    ASSERT_EQ(runs.size(), 1u) << error.message;
    EXPECT_FALSE(runs[0].last_activity_at_ms.has_value());
    EXPECT_EQ(run_attention(runs[0], 2'000 + kLoopRunStallMs - 1), RunAttention::None);
    EXPECT_EQ(run_attention(runs[0], 2'000 + kLoopRunStallMs), RunAttention::Stalled);
}

TEST(LoopStore, NoWorkspaceLoopsMayShareTheSameSchedule) {
    LoopStore store(temp_database("no_workspace"));
    ASSERT_TRUE(store.initialize());
    StoreError error;
    ASSERT_TRUE(store.create_loop(daily_loop("with", 9, "workspace"), 0, &error).has_value())
        << error.message;
    auto first = daily_loop("first", 9, "");
    first.workspace_hash.clear();
    first.workspace_cwd.clear();
    auto second = first;
    second.name = "second";
    ASSERT_TRUE(store.create_loop(first, 0, &error).has_value()) << error.message;
    ASSERT_TRUE(store.create_loop(second, 0, &error).has_value()) << error.message;
}

// 场景:run 结束后记录写边界事后检测的结果(主 checkout 里新出现的路径),再从
// 运行历史读回;库是老 schema(v2,loop_runs 没有 workspace_touched 列)升上来的。
// 期望:initialize 补列(v3 迁移),路径列表原样往返(换行分隔存储,读回按行
// 拆开);未知 run 报 NOT_FOUND。
TEST(LoopStore, WorkspaceTouchedRoundtripAfterMigration) {
    const auto path = temp_database("touched");
    ASSERT_TRUE(create_legacy_database(path));
    LoopStore store(path);
    StoreError error;
    ASSERT_TRUE(store.initialize(&error)) << error.message;
    auto loop = store.create_loop(once_loop("once", 10'000), 1'000, &error);
    ASSERT_TRUE(loop.has_value()) << error.message;
    auto claim = store.claim_due(10'000, "owner", &error);
    ASSERT_EQ(claim.disposition, ClaimDisposition::Claimed) << error.message;
    ASSERT_TRUE(claim.run.has_value());

    ASSERT_TRUE(store.set_run_workspace_touched(
        claim.run->id, {"electron/src/im/chat.js", "docs/notes.md"}, &error))
        << error.message;
    auto runs = store.list_runs(loop->id, 10, &error);
    ASSERT_EQ(runs.size(), 1u) << error.message;
    EXPECT_EQ(runs[0].workspace_touched,
              (std::vector<std::string>{"electron/src/im/chat.js", "docs/notes.md"}));

    error = {};
    EXPECT_FALSE(store.set_run_workspace_touched("missing-run", {"a"}, &error));
    EXPECT_EQ(error.code, "NOT_FOUND");
}

// 场景:老库(没有旧通知清理三列)升上来后读老任务、再新建 / 更新带清理开关的任务。
// 期望:initialize 补列(v4),老任务读出默认值(都关、保留 3 个);新任务的开关
// 和个数写进去能原样读回,update / set_loop_enabled 也不会把它们冲掉;存储层同样
// 拒绝两个开关同时打开,手改 REST 请求绕不过去。
TEST(LoopStore, SessionCleanupColumnsMigrateAndRoundTrip) {
    const auto path = temp_database("session_cleanup");
    ASSERT_TRUE(create_legacy_database(path));
    LoopStore store(path);
    StoreError error;
    ASSERT_TRUE(store.initialize(&error)) << error.message;

    auto legacy = store.get_loop("legacy", &error);
    ASSERT_TRUE(legacy.has_value()) << error.message;
    // v8 之前建的任务没有 catch_up_missed 列,升级后读作打开。
    EXPECT_TRUE(legacy->catch_up_missed);
    EXPECT_FALSE(legacy->auto_archive_old_sessions);
    EXPECT_FALSE(legacy->auto_delete_old_sessions);
    EXPECT_EQ(legacy->keep_recent_sessions, 3);

    auto value = once_loop("cleanup", 20'000);
    value.auto_archive_old_sessions = true;
    value.keep_recent_sessions = 5;
    auto created = store.create_loop(value, 1'000, &error);
    ASSERT_TRUE(created.has_value()) << error.message;
    auto reloaded = store.get_loop(created->id, &error);
    ASSERT_TRUE(reloaded.has_value()) << error.message;
    EXPECT_TRUE(reloaded->auto_archive_old_sessions);
    EXPECT_FALSE(reloaded->auto_delete_old_sessions);
    EXPECT_EQ(reloaded->keep_recent_sessions, 5);

    reloaded->auto_archive_old_sessions = false;
    reloaded->auto_delete_old_sessions = true;
    reloaded->keep_recent_sessions = 1;
    reloaded->catch_up_missed = false;
    ASSERT_TRUE(store.update_loop(created->id, *reloaded, 2'000, &error)) << error.message;
    ASSERT_TRUE(store.set_loop_enabled(created->id, false, 3'000, &error)) << error.message;
    const auto updated = store.get_loop(created->id, &error);
    ASSERT_TRUE(updated.has_value()) << error.message;
    EXPECT_FALSE(updated->auto_archive_old_sessions);
    EXPECT_TRUE(updated->auto_delete_old_sessions);
    EXPECT_EQ(updated->keep_recent_sessions, 1);
    // 更新语句多了一列,WHERE id 的参数位置跟着后移;位置错了这里读回的仍是旧值。
    EXPECT_FALSE(updated->catch_up_missed);
    EXPECT_FALSE(updated->enabled);

    auto conflicting = *updated;
    conflicting.auto_archive_old_sessions = true;
    EXPECT_FALSE(store.update_loop(created->id, conflicting, 4'000, &error));
    EXPECT_EQ(error.code, "CONFLICTING_SESSION_CLEANUP");
}

// 场景:同一任务有四次运行:一次没建会话(空 session_id),一个会话 id 被前后两条
// 运行记录引用(异常数据);另一个任务也有会话。
// 期望:list_run_sessions 只返回本任务的非空会话 id,按计划时间从新到旧、去重,
// 重复的 id 留在它最新出现的位置。
TEST(LoopStore, ListRunSessionIdsIsNewestFirstAndDeduplicated) {
    LoopStore store(temp_database("run_sessions"));
    ASSERT_TRUE(store.initialize());
    StoreError error;
    auto loop = store.create_loop(once_loop("first", 50'000), 0, &error);
    ASSERT_TRUE(loop.has_value()) << error.message;
    auto other = store.create_loop(once_loop("other", 60'000), 0, &error);
    ASSERT_TRUE(other.has_value()) << error.message;

    const struct { std::string loop_id; std::int64_t at; std::string session; } runs[] = {
        {loop->id, 1'000, "session-a"},
        {loop->id, 2'000, ""},
        {loop->id, 3'000, "session-b"},
        {loop->id, 4'000, "session-a"},
        {other->id, 5'000, "session-other"},
    };
    for (const auto& run : runs) {
        auto claim = store.claim_now(run.loop_id, run.at, "owner", &error);
        ASSERT_EQ(claim.disposition, ClaimDisposition::Claimed) << error.message;
        ASSERT_TRUE(store.update_run_state(claim.run->id, RunStatus::Completed, run.at + 1,
                                           {}, run.session, {}, {}, &error)) << error.message;
    }

    auto moved = *loop;
    moved.workspace_cwd = "C:/next-workspace";
    moved.workspace_hash = "next-workspace";
    ASSERT_TRUE(store.update_loop(loop->id, moved, 6'000, &error));
    const auto sessions = store.list_run_sessions(loop->id, &error);
    ASSERT_EQ(sessions.size(), 2u);
    EXPECT_EQ(sessions[0].id, "session-a");
    EXPECT_EQ(sessions[1].id, "session-b");
    EXPECT_EQ(sessions[0].workspace_cwd, loop->workspace_cwd);
    EXPECT_TRUE(error.code.empty()) << error.message;
    const auto others = store.list_run_sessions(other->id, &error);
    ASSERT_EQ(others.size(), 1u);
    EXPECT_EQ(others[0].id, "session-other");
}

// 触发场景:任务跑过三次,前两次的会话已经归档掉并打了标记;库是没有这一列的老库升上来的。
// 期望:只要没处理完的时只返回第三次(仍在跑,finished=false);要全部时三次都在,
// 标记不影响运行记录本身。回归:标记没存住,每次运行都要重读任务跑过的所有会话。
TEST(LoopStore, SettledSessionsAreSkippedOnlyWhenAsked) {
    const auto path = temp_database("settled");
    ASSERT_TRUE(create_legacy_database(path, true));
    StoreError error;
    {
        LoopStore store(path);
        ASSERT_TRUE(store.initialize(&error)) << error.message;
        for (const std::int64_t at : {4'000, 5'000}) {
            auto claim = store.claim_now("legacy", at, "owner", &error);
            ASSERT_EQ(claim.disposition, ClaimDisposition::Claimed) << error.message;
            ASSERT_TRUE(store.update_run_state(claim.run->id, at == 4'000 ? RunStatus::Completed : RunStatus::Running,
                                               at + 1, {}, "session-" + std::to_string(at), {}, {}, &error));
        }
        const auto all = store.list_run_sessions("legacy", &error, true);
        ASSERT_EQ(all.size(), 3u) << error.message;
        EXPECT_FALSE(all[0].finished);
        EXPECT_TRUE(all[1].finished);
        EXPECT_EQ(all[2].run_id, "old-run");
        ASSERT_TRUE(store.settle_run_sessions({all[1].run_id, all[2].run_id}, &error)) << error.message;
        EXPECT_TRUE(store.settle_run_sessions({}, &error));
    }
    LoopStore reopened(path);
    ASSERT_TRUE(reopened.initialize(&error)) << error.message;
    const auto pending = reopened.list_run_sessions("legacy", &error, true);
    ASSERT_EQ(pending.size(), 1u) << error.message;
    EXPECT_EQ(pending[0].id, "session-5000");
    EXPECT_EQ(reopened.list_run_sessions("legacy", &error).size(), 3u);
    EXPECT_EQ(reopened.list_runs("legacy", 10, &error).size(), 3u);
}

// 触发场景:定时任务页打开时只要最新的两个任务,每个带最近一次运行;另一次不限个数。
// 期望:按新建时间从新到旧;总数是全部任务数,不受个数限制影响;从没运行过的任务没有最近
// 运行;同时跑过两次的取较晚那次。loop_names 给出全部任务的名称。
// 回归:总数跟着个数走的话,页面以为后面没有了,滚到底也不会再加载。
TEST(LoopStore, OverviewsReturnNewestTasksWithLatestRunAndTotal) {
    LoopStore store(temp_database("overviews"));
    ASSERT_TRUE(store.initialize());
    StoreError error;
    std::vector<std::string> ids;
    for (int i = 0; i < 3; ++i) {
        auto loop = store.create_loop(once_loop("task-" + std::to_string(i), 50'000 + i), 100 + i, &error);
        ASSERT_TRUE(loop.has_value()) << error.message;
        ids.push_back(loop->id);
    }
    ASSERT_EQ(store.claim_now(ids[2], 1'000, "owner", &error).disposition, ClaimDisposition::Claimed);
    const auto later = store.claim_now(ids[2], 2'000, "owner", &error);
    ASSERT_EQ(later.disposition, ClaimDisposition::Claimed);

    const auto page = store.list_overviews(2, &error);
    ASSERT_EQ(page.items.size(), 2u) << error.message;
    EXPECT_EQ(page.total, 3u);
    EXPECT_EQ(page.items[0].loop.id, ids[2]);
    EXPECT_EQ(page.items[1].loop.id, ids[1]);
    ASSERT_TRUE(page.items[0].latest_run.has_value());
    EXPECT_EQ(page.items[0].latest_run->id, later.run->id);
    EXPECT_FALSE(page.items[1].latest_run.has_value());

    const auto all = store.list_overviews(0, &error);
    EXPECT_EQ(all.items.size(), 3u);
    EXPECT_EQ(all.total, 3u);
    EXPECT_EQ(store.loop_names(&error).at(ids[0]), "task-0");
    EXPECT_EQ(store.loop_names(&error).size(), 3u);
}

// 触发场景:每 30 分钟一次的任务(默认打开「错过后补跑」),电脑休眠 95 分钟,期间 4 次到点。
// 期望:不记错过;领取时 4 次合并成一次运行,按最近错过的那次(第 90 分钟)运行,
// missed_count 记 4,下次时间直接是第 120 分钟;紧接着再领取什么也领不到。
// 回归:只推进一次的话会被逐次领取,4 次各跑一遍(每分钟的任务睡一夜会跑几百次)。
TEST(LoopStore, CatchUpMergesMissedOccurrencesIntoOneRun) {
    LoopStore store(temp_database("catch_up"));
    ASSERT_TRUE(store.initialize());
    LoopDefinition value = once_loop("interval", 1);
    value.schedule.kind = ScheduleKind::Interval;
    value.schedule.interval_value = 30;
    value.schedule.interval_unit = IntervalUnit::Minutes;
    value.schedule.anchor_ms = 1'000;
    auto created = store.create_loop(value, 0);
    ASSERT_TRUE(created.has_value());
    EXPECT_TRUE(created->catch_up_missed);

    const auto now = 1'000 + 95 * kLoopMinuteMs;
    StoreError error;
    ASSERT_TRUE(store.record_offline_missed(now, "owner", &error)) << error.message;
    EXPECT_TRUE(store.list_runs(created->id).empty());

    auto claim = store.claim_due(now, "owner", &error);
    ASSERT_EQ(claim.disposition, ClaimDisposition::Claimed) << error.message;
    EXPECT_EQ(claim.run->scheduled_at_ms, 1'000 + 90 * kLoopMinuteMs);
    EXPECT_EQ(claim.run->missed_count, 4);
    EXPECT_EQ(claim.loop->next_run_at_ms, 1'000 + 120 * kLoopMinuteMs);
    EXPECT_EQ(store.claim_due(now, "owner").disposition, ClaimDisposition::None);

    const auto runs = store.list_runs(created->id);
    ASSERT_EQ(runs.size(), 1u);
    EXPECT_EQ(runs[0].status, RunStatus::Running);
    EXPECT_EQ(runs[0].missed_count, 4);
    EXPECT_EQ(store.get_loop(created->id)->next_run_at_ms, 1'000 + 120 * kLoopMinuteMs);
}

// 触发场景:单次提醒到点时电脑关着,一天后才打开。
// 期望:补跑这一次,之后没有下次;准点领取的普通运行 missed_count 仍是 1。
TEST(LoopStore, CatchUpRunsAMissedOnceTaskOnce) {
    LoopStore store(temp_database("catch_up_once"));
    ASSERT_TRUE(store.initialize());
    auto late = store.create_loop(once_loop("late", 10'000), 0);
    auto on_time = store.create_loop(once_loop("on-time", 10'000 + kLoopDayMs), 0);
    ASSERT_TRUE(late.has_value());
    ASSERT_TRUE(on_time.has_value());

    const auto now = 10'000 + kLoopDayMs;
    auto first = store.claim_due(now, "owner");
    auto second = store.claim_due(now, "owner");
    ASSERT_EQ(first.disposition, ClaimDisposition::Claimed);
    ASSERT_EQ(second.disposition, ClaimDisposition::Claimed);
    EXPECT_EQ(store.claim_due(now, "owner").disposition, ClaimDisposition::None);
    for (const auto& claim : {first, second}) {
        EXPECT_EQ(claim.run->missed_count, 1);
        EXPECT_FALSE(claim.loop->next_run_at_ms.has_value());
    }
    EXPECT_EQ(store.list_runs(late->id).front().scheduled_at_ms, 10'000);
}

// 触发场景:每 30 分钟一次、有效期到第 50 分钟的任务,电脑从第 0 分钟一直关到第 300 分钟。
// 期望:补跑按有效期内最后一次(第 30 分钟)的时间,合并 2 次,之后没有下次。
// 回归:间隔任务的错过计算不看有效期,会按第 300 分钟这个本不该有的时间运行。
TEST(LoopStore, CatchUpStaysInsideTheValidityWindow) {
    LoopStore store(temp_database("catch_up_valid"));
    ASSERT_TRUE(store.initialize());
    LoopDefinition value = once_loop("interval", 1);
    value.schedule.kind = ScheduleKind::Interval;
    value.schedule.interval_value = 30;
    value.schedule.interval_unit = IntervalUnit::Minutes;
    value.schedule.anchor_ms = 1'000;
    value.schedule.valid_until_ms = 1'000 + 50 * kLoopMinuteMs;
    auto created = store.create_loop(value, 0);
    ASSERT_TRUE(created.has_value());

    auto claim = store.claim_due(1'000 + 300 * kLoopMinuteMs, "owner");
    ASSERT_EQ(claim.disposition, ClaimDisposition::Claimed);
    EXPECT_EQ(claim.run->scheduled_at_ms, 1'000 + 30 * kLoopMinuteMs);
    EXPECT_EQ(claim.run->missed_count, 2);
    EXPECT_FALSE(claim.loop->next_run_at_ms.has_value());
}
