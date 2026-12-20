#include <gtest/gtest.h>
#include "session/session_recent_activity.hpp"
#include "session/session_manager.hpp"
#include "session/session_storage.hpp"
#include "session/global_session_search.hpp"
#include "session/turn_timing.hpp"
#include "utils/cwd_hash.hpp"
#include "utils/uuid.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace acecode;
namespace fs = std::filesystem;
namespace {
class RecentFixture : public testing::Test {
protected:
    acecode_test::MemoryTestHome home{"office-recency"};
    fs::path root = home.root() / "catalog";
    void SetUp() override { fs::create_directories(root); }
    void TearDown() override { std::error_code ec; fs::remove_all(root, ec); }
};
ChatMessage input(const char* time, const char* text = "hello") {
    ChatMessage result; result.role = "user"; result.content = text;
    result.timestamp = time; result.uuid = generate_uuid(); return result;
}
}

TEST_F(RecentFixture, ReverseReadIgnoresBackgroundMessagesAndDamagedTail) {
    const auto file = (root / "session.jsonl").string();
    auto user = input("2026-10-06T09:10:00Z");
    ASSERT_TRUE(SessionStorage::append_message(file, user));
    auto internal = input("2026-10-06T09:11:00Z");
    internal.metadata = {{"hidden_goal_context", true}};
    ASSERT_TRUE(SessionStorage::append_message(file, internal));
    auto mesh = input("2026-10-06T09:12:00Z");
    mesh.metadata = {{"inter_agent", {{"type", "MESSAGE"}, {"sender", "/root/a"}, {"recipient", "/root"}}}};
    ASSERT_TRUE(SessionStorage::append_message(file, mesh));
    ASSERT_TRUE(SessionStorage::append_message(file, make_turn_timing_message(
        {user.uuid, 1, 2, 1, "completed"}, "2026-10-06T09:13:00Z")));
    std::ofstream(file, std::ios::app) << "{broken\n";
    auto automatic = input("2026-10-06T09:14:00Z");
    automatic.metadata = {{"source_tool", "tool_search"}};
    ASSERT_TRUE(SessionStorage::append_message(file, automatic));
    const auto recent = read_session_recent_activity(file);
    EXPECT_EQ(recent.last_user_message_at, user.timestamp);
    EXPECT_EQ(recent.last_turn_outcome, "completed");
    auto next = input("2026-10-06T10:00:00Z");
    ASSERT_TRUE(SessionStorage::append_message(file, next));
    EXPECT_TRUE(read_session_recent_activity(file).last_turn_outcome.empty());
}

TEST_F(RecentFixture, ManagerPersistsOnlyHumanRecencyAndKeepsItOnResume) {
    SessionManager manager;
    manager.start_session(root.string(), "test", "test");
    const auto user = input("2026-10-06T09:10:00Z");
    manager.on_message(user);
    const auto id = manager.current_session_id();
    const auto directory = manager.current_project_dir();
    const auto metaPath = SessionStorage::meta_path(directory, id);
    auto reply = user; reply.role = "assistant"; reply.timestamp = "2026-10-06T10:00:00Z";
    manager.on_message(reply);
    manager.set_session_title("renamed");
    EXPECT_EQ(SessionStorage::read_meta(metaPath).last_user_message_at, user.timestamp);
    manager.on_message(make_turn_timing_message({user.uuid,1,2,1,"aborted"},reply.timestamp));
    EXPECT_EQ(SessionStorage::read_meta(metaPath).last_turn_outcome, "aborted");
    manager.resume_session(id);
    EXPECT_EQ(manager.display_snapshot().last_user_message_at, user.timestamp);
    EXPECT_EQ(manager.display_snapshot().last_turn_outcome, "aborted");
    manager.on_message(input("2026-10-06T11:00:00Z"));
    EXPECT_EQ(SessionStorage::read_meta(metaPath).last_user_message_at, "2026-10-06T11:00:00Z");
    EXPECT_TRUE(SessionStorage::read_meta(metaPath).last_turn_outcome.empty());
    manager.finalize();
    std::error_code ec; fs::remove_all(directory, ec);
}

// The generation gate follows new visible content, not timestamps, metadata,
// tool traffic, history rewrites or merely reopening an existing conversation.
TEST_F(RecentFixture, ConversationRevisionTracksOnlyNewMainSessionMessages) {
    SessionManager manager;
    auto revision = session_conversation_activity_revision();
    const auto user = input("2026-10-26T09:10:00Z");
    EXPECT_FALSE(manager.try_on_message(user));
    manager.start_session(root.string(), "test", "test");
    EXPECT_EQ(session_conversation_activity_revision(), revision);
    ASSERT_TRUE(manager.try_on_message(user));
    EXPECT_EQ(session_conversation_activity_revision(), ++revision);
    auto reply = user; reply.role = "assistant"; reply.content = "New answer";
    ASSERT_TRUE(manager.try_on_message(reply));
    EXPECT_EQ(session_conversation_activity_revision(), ++revision);
    // Two submissions with the same timestamp and text are still new activity.
    ASSERT_TRUE(manager.try_on_message(user));
    EXPECT_EQ(session_conversation_activity_revision(), ++revision);
    manager.set_session_title("renamed");
    const auto id = manager.current_session_id();
    manager.load_active_messages();
    manager.resume_session(id);
    ASSERT_TRUE(manager.replace_active_messages({user, reply}));
    EXPECT_EQ(session_conversation_activity_revision(), revision);
    for (const char* role : {"tool", "system", "error"}) {
        auto internal = reply; internal.role = role;
        ASSERT_TRUE(manager.try_on_message(internal));
    }
    auto reasoning = reply; reasoning.content.clear(); reasoning.reasoning_content = "Internal reasoning";
    ASSERT_TRUE(manager.try_on_message(reasoning));
    auto hidden = user; hidden.metadata = {{"hidden_goal_context", true}};
    ASSERT_TRUE(manager.try_on_message(hidden));
    hidden.metadata = {{"source_tool", "tool_search"}};
    ASSERT_TRUE(manager.try_on_message(hidden));
    hidden.metadata = {{"inter_agent", {{"type", "MESSAGE"}, {"sender", "/root/a"}, {"recipient", "/root"}}}};
    ASSERT_TRUE(manager.try_on_message(hidden));
    auto compact = reply; compact.is_compact_summary = true;
    ASSERT_TRUE(manager.try_on_message(compact));
    auto meta = reply; meta.is_meta = true;
    ASSERT_TRUE(manager.try_on_message(meta));
    EXPECT_EQ(session_conversation_activity_revision(), revision);
    SessionManager child;
    child.start_session(root.string(), "test", "test");
    child.set_parent_session_id(id);
    ASSERT_TRUE(child.try_on_message(user));
    ASSERT_TRUE(child.try_on_message(reply));
    EXPECT_EQ(session_conversation_activity_revision(), revision);
    ASSERT_TRUE(manager.try_on_message(reply));
    EXPECT_EQ(session_conversation_activity_revision(), revision + 1);
}

// 场景:首页任务建议只在「会话还在进行」(最后一条真实消息在 30 分钟内)时自动刷新,
// 判断依据是这里记下的最后活动时刻。
// 期望:用户消息与模型回复会把时刻推到现在;回合计时、压缩摘要、系统通知、改标题、
// 隐藏的目标续跑提示、子代理会话里的消息都不算(用户说的「摘要之类的活动」不算会话活动)。
// 回归:如果这些也推时刻,挂机时首页建议会被它们不停地重新生成,白白扣费。
TEST_F(RecentFixture, LastActivityTimeMovesOnlyWithRealConversation) {
    SessionManager manager;
    manager.start_session(root.string(), "test", "test");
    const auto user = input("2026-12-09T09:10:00Z");
    const auto before_user = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    ASSERT_TRUE(manager.try_on_message(user));
    const auto after_user = session_conversation_last_activity_ms();
    EXPECT_GE(after_user, before_user);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    auto reply = user; reply.role = "assistant"; reply.content = "Done";
    ASSERT_TRUE(manager.try_on_message(reply));
    const auto after_reply = session_conversation_last_activity_ms();
    EXPECT_GT(after_reply, after_user);

    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    ASSERT_TRUE(manager.try_on_message(make_turn_timing_message({user.uuid, 1, 2, 1, "completed"}, user.timestamp)));
    auto compact = reply; compact.is_compact_summary = true;
    ASSERT_TRUE(manager.try_on_message(compact));
    auto notice = reply; notice.role = "system"; notice.content = "[Interrupted]";
    ASSERT_TRUE(manager.try_on_message(notice));
    auto hidden = user; hidden.metadata = {{"hidden_goal_context", true}};
    ASSERT_TRUE(manager.try_on_message(hidden));
    manager.set_session_title("renamed");
    SessionManager child;
    child.start_session(root.string(), "test", "test");
    child.set_parent_session_id(manager.current_session_id());
    ASSERT_TRUE(child.try_on_message(user));
    ASSERT_TRUE(child.try_on_message(reply));
    EXPECT_EQ(session_conversation_last_activity_ms(), after_reply);
}

// 场景:没有人在场也会开的回合——目标续跑 / 后台叫醒(AgentLoop 开回合时声明不是用户发起)、
// 定时任务会话自己发的提示词、群聊代答会话的群消息汇总。
// 期望:这些回合的消息和回复都不算会话激活;用户随后在同一个会话里说话,从那条消息起又算。
// 回归:夜里每小时一次的定时任务会让首页任务建议跟着每半小时扣一次费。
TEST_F(RecentFixture, TurnsNobodyStartedAreNotActivity) {
    const auto user = input("2026-12-20T03:53:00Z");
    auto reply = user; reply.role = "assistant"; reply.content = "Done";
    SessionManager woken;
    woken.start_session(root.string(), "test", "test");
    ASSERT_TRUE(woken.try_on_message(user));
    auto revision = session_conversation_activity_revision();
    woken.set_turn_by_user(false);
    ASSERT_TRUE(woken.try_on_message(reply));
    EXPECT_EQ(session_conversation_activity_revision(), revision);
    ASSERT_TRUE(woken.try_on_message(user)); // 用户在被叫醒的回合里插话。
    ASSERT_TRUE(woken.try_on_message(reply));
    EXPECT_EQ(session_conversation_activity_revision(), revision += 2);

    SessionManager scheduled;
    scheduled.start_session(root.string(), "test", "test");
    scheduled.set_loop_origin("loop", "run");
    ASSERT_TRUE(scheduled.try_on_message(user));
    ASSERT_TRUE(scheduled.try_on_message(reply));
    EXPECT_EQ(session_conversation_activity_revision(), revision);
    ASSERT_TRUE(scheduled.try_on_message(user));
    ASSERT_TRUE(scheduled.try_on_message(reply));
    EXPECT_EQ(session_conversation_activity_revision(), revision += 2);

    SessionManager delegate;
    delegate.start_session(root.string(), "test", "test");
    ChannelDelegate watching; watching.platform = "chat"; watching.chat = "group";
    delegate.set_channel_delegate(watching);
    ASSERT_TRUE(delegate.try_on_message(user));
    ASSERT_TRUE(delegate.try_on_message(reply));
    EXPECT_EQ(session_conversation_activity_revision(), revision);
}

TEST_F(RecentFixture, GlobalFiveUseUserTimeAcrossProjectsAndExcludeChildrenAndArchive) {
    for (int i = 0; i < 8; ++i) {
        const auto directory = root / (i % 2 == 0 ? "project-a" : "project-b");
        fs::create_directories(directory);
        SessionMeta meta;
        meta.id = "20261006-10000" + std::to_string(i) + "-abcd";
        meta.cwd = directory.string(); meta.created_at = "2026-10-06T00:00:00Z";
        meta.updated_at = "2026-10-06T23:00:0" + std::to_string(9-i) + "Z";
        meta.last_user_message_at = "2026-10-06T10:00:0" + std::to_string(i) + "Z";
        if (i == 7) meta.archived = true;
        if (i == 6) meta.parent_session_id = "parent";
        // One legacy entry must derive its real input time from JSONL.
        const auto message = input(meta.last_user_message_at.c_str());
        ASSERT_TRUE(SessionStorage::append_message(SessionStorage::session_path(directory.string(),meta.id),message));
        if (i == 5) meta.last_user_message_at.clear();
        ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory.string(),meta.id),meta));
    }
    GlobalSessionSearchService service(root.string());
    service.start(); service.notify_startup_interaction();
    GlobalSessionSearchPage result;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        result = service.recent_user_sessions();
        if (result.progress.complete) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::steady_clock::now() < deadline);
    service.stop();
    ASSERT_TRUE(result.progress.complete);
    ASSERT_EQ(result.entries.size(),5u);
    EXPECT_EQ(result.entries.front().meta.id,"20261006-100005-abcd");
    EXPECT_EQ(result.entries.back().meta.id,"20261006-100001-abcd");
}

TEST_F(RecentFixture, LegacyBatchesReachLaterRowsAndRecheckChangedFiles) {
    const auto directory = root / "legacy";
    fs::create_directories(directory);
    for (int i = 0; i < 96; ++i) {
        SessionMeta meta;
        meta.id = "legacy-" + std::to_string(100 + i);
        meta.cwd = directory.string();
        meta.updated_at = "2099-01-01T00:00:00Z";
        // Empty/internal-only files must not monopolize the recovery budget.
        auto message = input("2026-10-18T10:00:00Z");
        if (i != 95) message.metadata = {{"source_tool", "tool_search"}};
        ASSERT_TRUE(SessionStorage::append_message(SessionStorage::session_path(directory.string(), meta.id), message));
        ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory.string(), meta.id), meta));
    }
    GlobalSessionSearchService service(root.string());
    service.start(); service.notify_startup_interaction();
    GlobalSessionSearchPage result;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        result = service.recent_user_sessions();
        if (result.progress.complete) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::steady_clock::now() < deadline);
    ASSERT_TRUE(result.progress.complete);
    ASSERT_EQ(result.entries.size(), 1u);
    EXPECT_EQ(result.entries.front().meta.id, "legacy-195");

    ASSERT_TRUE(SessionStorage::append_message(SessionStorage::session_path(directory.string(), "legacy-100"),
        input("2026-10-18T11:00:00Z")));
    for (int i = 0; i < 6; ++i) {
        result = service.recent_user_sessions();
        if (result.entries.front().meta.id == "legacy-100") break;
    }
    ASSERT_EQ(result.entries.size(), 2u);
    EXPECT_EQ(result.entries.front().meta.id, "legacy-100");
    service.stop();
}

TEST_F(RecentFixture, RecentRankingUsesLiveHumanTimeAndKeepsSearchOrdering) {
    const auto directory = root / "project";
    fs::create_directories(directory);
    for (int i = 0; i < 100; ++i) {
        SessionMeta meta;
        meta.id = "session-" + std::to_string(100 + i);
        meta.cwd = directory.string();
        meta.updated_at = i == 0 ? "2099-01-01T00:00:00Z" : "2026-10-18T00:00:00Z";
        meta.last_user_message_at = i == 99 ? "2026-10-18T11:00:00Z" : "2026-10-18T10:00:00Z";
        meta.input_draft = std::string(16384, 'x');
        ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory.string(), meta.id), meta));
    }
    SessionInfo active;
    active.id = "session-150"; active.cwd = directory.string(); active.workspace_hash = "project";
    active.last_user_message_at = "2026-10-18T12:00:00Z";
    GlobalSessionSearchService service(root.string(), [&active] { return std::vector<SessionInfo>{active}; });
    service.start(); service.notify_startup_interaction();
    GlobalSessionSearchPage result;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        result = service.recent_user_sessions();
        if (result.progress.complete) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::steady_clock::now() < deadline);
    ASSERT_TRUE(result.progress.complete);
    ASSERT_EQ(result.entries.size(), 5u);
    EXPECT_EQ(result.entries[0].meta.id, "session-150");
    EXPECT_EQ(result.entries[0].meta.last_user_message_at, active.last_user_message_at);
    EXPECT_EQ(result.entries[1].meta.id, "session-199");
    EXPECT_EQ(result.entries[2].meta.id, "session-100");
    const auto search = service.search_sessions("ordering", "", 5);
    ASSERT_EQ(search.entries.size(), 5u);
    EXPECT_EQ(search.entries.front().meta.id, "session-100");
    EXPECT_TRUE(service.recent_user_sessions(0).entries.empty());
    service.stop();
}

TEST_F(RecentFixture, ForkUsesRetainedInputTimeWithoutPretendingItWasSentNow) {
    SessionManager manager;
    manager.start_session(root.string(), "test", "test");
    const auto first = input("2026-10-06T09:10:00Z");
    const auto second = input("2026-10-06T10:00:00Z");
    manager.on_message(first); manager.on_message(second);
    const auto source = manager.current_session_id();
    const auto fork = manager.fork_session_to_new_id({first}, "branch", source, first.uuid);
    ASSERT_FALSE(fork.empty());
    const auto meta = SessionStorage::read_meta(SessionStorage::meta_path(manager.current_project_dir(), fork));
    EXPECT_EQ(meta.last_user_message_at, first.timestamp);
    EXPECT_EQ(manager.current_session_id(), source);
    EXPECT_EQ(manager.display_snapshot().last_user_message_at, second.timestamp);
    const auto active_fork = manager.fork_active_session({first});
    ASSERT_FALSE(active_fork.empty());
    EXPECT_EQ(manager.display_snapshot().last_user_message_at, first.timestamp);
}

TEST_F(RecentFixture, InternalTurnOutcomePersistsWithoutChangingHumanRecency) {
    SessionManager manager;
    manager.start_session(root.string(), "test", "test");
    auto internal = input("2026-10-06T10:00:00Z");
    internal.metadata = {{"inter_agent", {{"type", "MESSAGE"}, {"sender", "/root"}, {"recipient", "/root/a"}}}};
    manager.on_message(internal);
    manager.record_turn_outcome("completed");
    EXPECT_TRUE(manager.display_snapshot().last_user_message_at.empty());
    EXPECT_EQ(manager.display_snapshot().last_turn_outcome, "completed");
    const auto id = manager.current_session_id();
    manager.resume_session(id);
    EXPECT_EQ(manager.display_snapshot().last_turn_outcome, "completed");
}

// 场景:会话 JSONL 里依次是 上一轮回复、用户消息、工具调用的助手消息(带说明文字)、最终回复、
// 回合计时记录,末尾还有一行损坏数据;另一个文件的最后一轮只有用户消息。
// 期望:倒读拿到本轮最新一条助手正文开头(最多 240 字节,超长时末尾带省略号),跳过损坏行和计时记录;
// 本轮还没有助手正文时返回空,不会越过最新用户消息拿到上一轮的回复;文件不存在返回空。
TEST_F(RecentFixture, LastReplyComesFromTheLatestTurnOnly) {
    const auto file = (root / "reply.jsonl").string();
    ChatMessage old_reply; old_reply.role = "assistant"; old_reply.content = "上一轮的回复";
    ASSERT_TRUE(SessionStorage::append_message(file, old_reply));
    const auto user = input("2026-10-06T09:10:00Z", "等待30秒");
    ASSERT_TRUE(SessionStorage::append_message(file, user));
    ChatMessage calling; calling.role = "assistant"; calling.content = "收到，再等待 30 秒。";
    ASSERT_TRUE(SessionStorage::append_message(file, calling));
    ChatMessage final_reply; final_reply.role = "assistant"; final_reply.content = std::string(300, 'x');
    ASSERT_TRUE(SessionStorage::append_message(file, final_reply));
    ASSERT_TRUE(SessionStorage::append_message(file, make_turn_timing_message(
        {user.uuid, 1, 2, 1, "completed"}, "2026-10-06T09:13:00Z")));
    std::ofstream(file, std::ios::app) << "{broken\n";
    const auto reply = read_session_last_reply(file);
    EXPECT_LE(reply.size(), 240u);
    EXPECT_EQ(reply.rfind(std::string(200, 'x'), 0), 0u) << "starts with the latest reply";

    const auto pending = (root / "pending.jsonl").string();
    ASSERT_TRUE(SessionStorage::append_message(pending, old_reply));
    ASSERT_TRUE(SessionStorage::append_message(pending, input("2026-10-06T09:20:00Z")));
    EXPECT_EQ(read_session_last_reply(pending), "");
    EXPECT_EQ(read_session_last_reply((root / "missing.jsonl").string()), "");
}
