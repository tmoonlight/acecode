#include <gtest/gtest.h>

#include "channels/core/conversations.hpp"
#include "test_support/channels/core_fakes.hpp"
#include "utils/cwd_hash.hpp"
#include "utils/utf8_path.hpp"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <memory>

// channels/core/conversations:IM 会话与 ACECode 会话的绑定路由。用内存版 SessionClient
// 与假传输层驱动;回复经出站投影的后台线程发送,断言前等待。
// 默认身份:Telegram 机器人 100,机主 user:1,已授权联系人 user:2,已批准群 -100。

namespace acecode::channels::core {
namespace {

using test::FakeSessions;
using test::FakeTransport;
using test::group_address;
using test::message;
using test::private_address;
using test::wait_until;

class ChannelRouter : public ::testing::Test {
protected:
    void SetUp() override {
        home_dir = channels::test::temporary("router");
        std::filesystem::create_directories(home_dir);
        home = std::make_unique<channels::test::Home>(home_dir);
        transport = std::make_shared<FakeTransport>("telegram");
        slot->set(transport);
        open_store();
        store->update_config([](PlatformConfig& config) {
            config.enabled = true;
            config.owner = "user:1";
            config.access = {{"user:1", "", 0}, {"user:2", "", 0}, {"group:-100", "", 0}};
        });
        make_conversations();
    }

    void TearDown() override {
        conversations.reset();
        home.reset();
        std::error_code ec;
        std::filesystem::remove_all(home_dir, ec);
    }

    void open_store() {
        store = std::make_unique<ChannelStore>(home_dir / "telegram");
        store->load();
    }

    void make_conversations() {
        ConversationDeps deps;
        deps.sessions = &sessions;
        deps.list_workspaces = [this] {
            ++workspace_queries;
            return workspaces;
        };
        deps.pending_permissions = [](const std::string&) { return std::vector<nlohmann::json>{}; };
        deps.session_cwd = [this](const std::string& id) {
            std::lock_guard<std::mutex> lock(sessions.mu);
            return sessions.sessions[id].cwd;
        };
        deps.catalog = [this](const std::optional<std::string>& query) {
            auto all = sessions.catalog();
            if (!query) return all;
            std::vector<rc::RcSessionTarget> hits;
            for (const auto& target : all)
                if (target.title.find(*query) != std::string::npos) hits.push_back(target);
            return hits;
        };
        deps.resume_target = [this](const rc::RcSessionTarget& target) {
            return sessions.resume_session(target.session_id, {});
        };
        deps.model_names = [] { return std::vector<std::string>{"fast", "smart"}; };
        deps.switch_model = [this](const std::string& id, const std::string& name, std::string*) {
            switched.emplace_back(id, name);
            return true;
        };
        deps.set_permission_mode = [this](const std::string& id, const std::string& mode) {
            mode_changes.emplace_back(id, mode);
            if (fail_controls) return false;
            std::lock_guard<std::mutex> lock(sessions.mu);
            sessions.sessions.at(id).permission_mode = mode;
            return true;
        };
        deps.model_state = [this](const std::string& id) -> std::optional<SessionModelState> {
            return model_states[id];
        };
        deps.set_reasoning_effort = [this](const std::string& id, const std::optional<std::string>& effort,
                                          std::string* error) -> std::optional<SessionModelState> {
            effort_changes.emplace_back(id, effort);
            if (fail_controls || (effort && *effort != "low" && *effort != "high")) {
                *error = "测试更新失败";
                return std::nullopt;
            }
            model_states[id].reasoning_effort = effort;
            return model_states[id];
        };
        deps.expand_skill = [](const std::string&, const std::string& text) { return "[展开]" + text; };
        deps.list_skills = [this](const std::string&) { return skills; };
        deps.side_question = [this](const std::string& id, const std::string& question,
                                    SideChatCancellation& cancellation) {
            return side ? side(id, question, cancellation) : SideQuestionResult{};
        };
        deps.reference_sessions = [this](const std::string&, const std::vector<rc::RcSessionTarget>& targets,
                                          const std::string& text,
                                          std::string*) -> std::optional<SessionReferenceExpansion> {
            referenced.push_back(targets);
            SessionReferenceExpansion expansion;
            expansion.text = "[引用 " + std::to_string(targets.size()) + " 个会话]\n" + text;
            for (const auto& target : targets) expansion.meta.push_back({{"session_id", target.session_id}});
            return expansion;
        };
        deps.utc_offset_minutes = [] { return 480; };
        deps.release_session = [this](const std::string& id, const std::string& key, const std::string& label) {
            if (conversations) conversations->release_session(id, key, label);
        };
        deps.on_bindings_changed = [this] { ++binding_changes; };
        deps.recent_messages = [this](const std::string& id, std::size_t turns,
                                      std::string* error) -> std::optional<std::vector<ChatMessage>> {
            history_requests.emplace_back(id, turns);
            if (history_fail) {
                *error = "测试读取失败";
                return std::nullopt;
            }
            return history;
        };
        deps.verbose.get = [this] { return verbose; };
        deps.verbose.reload = [this] { return verbose; };
        deps.verbose.set = [this](bool on, std::string* error) {
            if (fail_controls) {
                *error = "disk full";
                return false;
            }
            verbose = on;
            return true;
        };
        deps.media_dir = home_dir / "media";
        conversations = std::make_unique<Conversations>("telegram", *store, access, slot, deps);
    }

    // 模拟 daemon 重启:丢弃内存状态,重新读盘。
    void restart() {
        conversations.reset();
        open_store();
        make_conversations();
    }

    HandleOutcome send(const im::Inbound& inbound) { return conversations->handle(inbound); }
    HandleOutcome send(const std::string& user, const std::string& text, const std::string& id) {
        return send(message(private_address(user), text, id));
    }
    std::string bound(const std::string& user) {
        const auto record = store->binding(private_address(user).key());
        return record ? record->session_id : std::string{};
    }
    void add_workspace(const std::string& name) {
        const auto dir = home_dir / ("project-" + std::to_string(workspaces.size()));
        std::filesystem::create_directories(dir);
        const auto cwd = path_to_utf8(dir);
        workspaces.push_back({compute_cwd_hash(cwd), cwd, name});
    }
    void ask_question(const std::string& id) {
        sessions.emit(id, SessionEventKind::QuestionRequest,
                      {{"request_id", "q1"},
                       {"questions", {{{"id", "pick"}, {"header", "选择"}, {"text", "选哪个?"},
                                       {"options", {{{"label", "A"}}, {{"label", "B"}}}}}}}});
    }

    std::filesystem::path home_dir;
    std::unique_ptr<channels::test::Home> home;
    FakeSessions sessions;
    std::shared_ptr<FakeTransport> transport;
    std::shared_ptr<TransportSlot> slot = std::make_shared<TransportSlot>();
    std::unique_ptr<ChannelStore> store;
    AccessControl access;
    std::unique_ptr<Conversations> conversations;
    std::vector<std::pair<std::string, std::string>> switched;
    std::vector<std::pair<std::string, std::string>> mode_changes;
    std::vector<std::pair<std::string, std::optional<std::string>>> effort_changes;
    std::map<std::string, SessionModelState> model_states;
    bool fail_controls = false;
    bool verbose = true;
    std::vector<SkillListing> skills;
    std::vector<WorkspaceListing> workspaces;
    int workspace_queries = 0;
    std::function<SideQuestionResult(const std::string&, const std::string&, SideChatCancellation&)> side;
    std::vector<std::vector<rc::RcSessionTarget>> referenced;
    int binding_changes = 0;
    std::vector<ChatMessage> history;
    std::vector<std::pair<std::string, std::size_t>> history_requests;
    bool history_fail = false;
};

ChatMessage chat(const std::string& role, const std::string& content) {
    ChatMessage message;
    message.role = role;
    message.content = content;
    return message;
}

std::size_t count_said(const FakeTransport& transport, const std::string& needle) {
    std::size_t count = 0;
    for (const auto& text : transport.texts())
        if (text.find(needle) != std::string::npos) ++count;
    return count;
}

// 场景:已授权联系人第一次发普通消息。
// 期望:新建无项目会话(不指定权限模式 = 跟随设置里的默认权限模式、不继承 daemon 危险标志)
// 并持久化绑定;消息作为用户输入提交,metadata.channel 带平台、地址与回复上下文。
// 回归:以前写死 default,设置里默认是「完全访问权限」时 IM 里新建的会话仍是默认权限。
TEST_F(ChannelRouter, FirstMessageCreatesNoWorkspaceSession) {
    send("1", "你好", "m1");
    const auto created = sessions.created_log();
    ASSERT_EQ(created.size(), 1u);
    EXPECT_TRUE(created[0].second.no_workspace);
    EXPECT_TRUE(created[0].second.permission_mode.empty());
    EXPECT_FALSE(created[0].second.inherit_dangerous_mode);
    EXPECT_EQ(bound("1"), created[0].first);
    const auto inputs = sessions.input_log();
    ASSERT_EQ(inputs.size(), 1u);
    EXPECT_EQ(inputs[0].first, created[0].first);
    EXPECT_EQ(inputs[0].second.text, "你好");
    const auto channel = inputs[0].second.metadata["channel"];
    EXPECT_EQ(channel.value("platform", ""), "telegram");
    EXPECT_EQ(channel["reply_context"].value("msg_id", ""), "m1");
    EXPECT_GE(binding_changes, 1);
}

// 场景:daemon 重启后同一联系人再次发消息。
// 期望:不新建会话,消息进入原绑定会话(先恢复该会话)。
TEST_F(ChannelRouter, BindingSurvivesRestart) {
    send("1", "第一条", "m1");
    const auto id = bound("1");
    restart();
    send("1", "第二条", "m2");
    EXPECT_EQ(sessions.created_log().size(), 1u);
    const auto inputs = sessions.input_log();
    ASSERT_EQ(inputs.size(), 2u);
    EXPECT_EQ(inputs[1].first, id);
    EXPECT_NE(std::find(sessions.resumed.begin(), sessions.resumed.end(), id), sessions.resumed.end());
}

// 场景:平台重复投递同一条消息(同一 message_id)。
// 期望:只提交一次。
TEST_F(ChannelRouter, DuplicateDeliveryIsIgnored) {
    send("1", "你好", "m1");
    send("1", "你好", "m1");
    EXPECT_EQ(sessions.input_log().size(), 1u);
}

// 场景:同一个群里两个已授权成员分别 @机器人。
// 期望:各自绑定独立的会话,上下文不混合。
TEST_F(ChannelRouter, GroupMembersGetSeparateSessions) {
    send(message(group_address("-100", "1"), "成员一", "g1"));
    send(message(group_address("-100", "2"), "成员二", "g2"));
    const auto inputs = sessions.input_log();
    ASSERT_EQ(inputs.size(), 2u);
    EXPECT_NE(inputs[0].first, inputs[1].first);
}

// 场景:绑定在工作区 W 的会话上时发送 /new。
// 期望:在 W 新建会话(同 cwd 与 workspace_hash)并改绑,回复里带工作区名。
TEST_F(ChannelRouter, NewSessionFollowsCurrentWorkspace) {
    sessions.add_session("w-1", "C:/work/proj", "hash-w", false, "工作区会话");
    send("1", "/resume w-1", "m1");
    ASSERT_EQ(bound("1"), "w-1");
    send("1", "/new", "m2");
    const auto created = sessions.created_log();
    ASSERT_EQ(created.size(), 1u);
    EXPECT_FALSE(created[0].second.no_workspace);
    EXPECT_EQ(created[0].second.cwd, "C:/work/proj");
    EXPECT_EQ(created[0].second.workspace_hash, "hash-w");
    EXPECT_EQ(bound("1"), created[0].first);
    EXPECT_TRUE(transport->wait_said("已新建会话(proj)"));
    EXPECT_FALSE(transport->said("后台"));       // 原会话空闲:直接换掉,没有后台提示
    EXPECT_TRUE(sessions.input_log().empty());  // 命令本身不进会话
}

TEST_F(ChannelRouter, WorkspaceRecencySortsBeforePagingAndKeepsTheDisplayedNumbers) {
    add_workspace("Empty");
    add_workspace("Project A");
    add_workspace("Project B");
    add_workspace("Project C");
    const auto add = [&](const std::string& id, std::size_t index, const std::string& updated) {
        sessions.add_session(id, workspaces[index].cwd, workspaces[index].hash, false, id);
        std::lock_guard<std::mutex> lock(sessions.mu);
        sessions.sessions.at(id).updated_at = updated;
    };
    add("a", 1, "2026-12-10T12:00:00Z");
    add("b", 2, "2026-12-10T12:00:00Z");
    add("c", 3, "2026-12-12T12:00:00Z");
    add("c-old", 3, "2026-12-01T12:00:00Z");
    send("1", "/w", "m1");
    ASSERT_TRUE(transport->wait_said("1. Project C"));
    EXPECT_TRUE(transport->said("2. Project A"));
    EXPECT_TRUE(transport->said("3. Project B"));
    EXPECT_TRUE(transport->said("4. Empty"));

    add("b-new", 2, "2026-12-13T12:00:00Z");
    send("1", "/w 1", "m2");
    send("1", "/n 1", "m3");
    const auto created = sessions.created_log();
    ASSERT_EQ(created.size(), 1u);
    EXPECT_EQ(created[0].second.workspace_hash, workspaces[3].hash);
    send("1", "/workspaces Project", "m4");
    EXPECT_TRUE(transport->wait_said("1. Project B"));
    EXPECT_TRUE(transport->wait_said("2. Project C"));
}

TEST_F(ChannelRouter, WorkspaceSearchAndNewUseTheLastListIndependentlyOfSessions) {
    add_workspace("其他");
    add_workspace("项目 Alpha");
    add_workspace("项目 Beta");
    const auto target = workspaces[2];
    send("1", "/workspaces 项目", "m1");
    ASSERT_TRUE(transport->wait_said("2. 项目 Beta"));
    EXPECT_FALSE(transport->said("其他"));
    EXPECT_TRUE(bound("1").empty());
    EXPECT_TRUE(sessions.created_log().empty());

    sessions.add_session("old", "C:/other", "old-hash", false, "旧会话");
    send("1", "/s", "m2");
    std::swap(workspaces[0], workspaces[2]);
    send("1", "/n 2", "m3");
    const auto created = sessions.created_log();
    ASSERT_EQ(created.size(), 1u);
    EXPECT_EQ(created.front().second.cwd, target.cwd);
    EXPECT_EQ(created.front().second.workspace_hash, target.hash);
    EXPECT_FALSE(created.front().second.no_workspace);
    EXPECT_FALSE(created.front().second.inherit_dangerous_mode);
    EXPECT_TRUE(created.front().second.permission_mode.empty());  // /new 跟随设置里的默认权限模式
    EXPECT_EQ(bound("1"), created.front().first);
    EXPECT_TRUE(transport->wait_said("已新建会话(项目 Beta)"));
    send("1", "/w", "m4");
    EXPECT_TRUE(transport->wait_said("(当前)"));
    send("1", "/r 1", "m5");
    EXPECT_EQ(bound("1"), "old");
    EXPECT_TRUE(sessions.input_log().empty());
}

TEST_F(ChannelRouter, NewByNameOrRegisteredPathWorksWithoutListingAndWhileBusy) {
    add_workspace("My Project");
    add_workspace("第二个");
    send("1", "/new --workspace My Project", "m1");
    ASSERT_FALSE(bound("1").empty());
    sessions.set_busy(bound("1"), true);
    send("1", "/n -w " + workspaces[1].cwd, "m2");
    EXPECT_TRUE(transport->wait_said("后台"));
    send("1", "/n", "m3");
    const auto created = sessions.created_log();
    ASSERT_EQ(created.size(), 3u);
    EXPECT_EQ(created[0].second.workspace_hash, workspaces[0].hash);
    EXPECT_EQ(created[1].second.workspace_hash, workspaces[1].hash);
    EXPECT_EQ(created[2].second.workspace_hash, workspaces[1].hash);
    EXPECT_TRUE(sessions.abort_log().empty());
}

TEST_F(ChannelRouter, InvalidOrStaleWorkspaceNeverCreatesOrChangesBinding) {
    add_workspace("同名");
    add_workspace("同名");
    send("1", "/n", "m0");
    const auto original = bound("1");
    send("1", "/n 1", "m1");
    EXPECT_TRUE(transport->wait_said("编号无效"));
    send("1", "/new 同名", "m2");
    EXPECT_TRUE(transport->wait_said("多个同名工作区"));
    send("1", "/w", "m3");
    send("1", "/n 0", "m4");
    send("1", "/n 3", "m5");
    send("1", "/new " + path_to_utf8(home_dir), "m6");
    send("1", "/n -w", "m7");
    workspaces.erase(workspaces.begin());
    send("1", "/n 1", "m8");
    EXPECT_TRUE(transport->wait_said("工作区不存在或不可用"));
    send("1", "/w missing", "m9");
    EXPECT_TRUE(transport->wait_said("没有匹配"));
    send("1", "/n 2", "m10");
    ASSERT_TRUE(std::filesystem::remove(path_from_utf8(workspaces.front().cwd)));
    send("1", "/n 同名", "missing-dir");
    workspaces.front().cwd = path_to_utf8(home_dir);
    send("1", "/n 同名", "m11");
    EXPECT_EQ(bound("1"), original);
    EXPECT_EQ(sessions.created_log().size(), 1u);
    EXPECT_TRUE(sessions.input_log().empty());
}

TEST_F(ChannelRouter, WorkspacePagesAndNumbersAreScopedToChat) {
    for (int i = 1; i <= 12; ++i) add_workspace("Project " + std::to_string(i));
    workspaces.resize(100, workspaces.front());
    workspaces.push_back({"last", "", "Final"});
    const auto group = group_address("-100", "1");
    send(message(group, "/w", "g1"));
    ASSERT_TRUE(transport->wait_said("第 1/2 页"));
    EXPECT_FALSE(transport->said(workspaces[0].cwd));
    send(message(group, "/mr", "g2"));
    EXPECT_TRUE(transport->wait_said("101. Final"));
    send("1", "/n 11", "m1");
    EXPECT_TRUE(bound("1").empty());
    send("1", "/w Project 12", "m2");
    send(message(group, "/w 1", "g3"));
    send(message(group, "/n 11", "g4"));
    send("1", "/n 1", "m3");
    const auto created = sessions.created_log();
    ASSERT_EQ(created.size(), 2u);
    EXPECT_EQ(created[0].second.workspace_hash, workspaces[10].hash);
    EXPECT_EQ(created[1].second.workspace_hash, workspaces[11].hash);
}

TEST_F(ChannelRouter, NonOwnerCannotListOrTargetWorkspacesButCanStillUseNew) {
    add_workspace("PrivateProject");
    send("2", "/w", "m1");
    send("2", "/n 1", "m2");
    send("2", "/new " + workspaces[0].hash, "m3");
    EXPECT_EQ(count_said(*transport, "只有机主"), 3u);
    EXPECT_FALSE(transport->said("PrivateProject"));
    EXPECT_EQ(workspace_queries, 0);
    EXPECT_TRUE(bound("2").empty());
    send("2", "/n", "m4");
    const auto created = sessions.created_log();
    ASSERT_EQ(created.size(), 1u);
    EXPECT_TRUE(created.front().second.no_workspace);
}

TEST_F(ChannelRouter, WorkspacePagerChecksOwnerAgain) {
    workspaces.resize(100, {"first", "", "Project"});
    workspaces.push_back({"last", "", "Final"});
    send("1", "/w", "m1");
    ASSERT_TRUE(transport->wait_said("第 1/2 页"));
    store->update_config([](PlatformConfig& config) { config.owner = "user:2"; });
    send("1", "/mr", "m2");
    EXPECT_TRUE(transport->wait_said("没有可以翻页的内容"));
    EXPECT_FALSE(transport->said("101. Final"));
    send("1", "/n 1", "m3");
    EXPECT_TRUE(sessions.created_log().empty());
}

// 场景:绑定会话正在执行(模型在推理)时 /resume 到另一个会话,原会话随后输出正文并结束;
// 最后切回原会话。
// 期望:立即切换,回复说明原会话转到后台并给出切回命令;原会话的正文不再发到 IM,
// 回合结束只提示一次「已完成」;切回后后台订阅撤掉,原会话的输出照常转发。
// 回归:以前会话忙碌时 /new、/resume 一律回复「请先 /stop」,推理期间无法切换会话。
TEST_F(ChannelRouter, SwitchingAwayFromBusySessionKeepsItInBackground) {
    sessions.add_session("w-1", "C:/work/proj", "hash-w", false, "工作区会话");
    send("1", "开始", "m1");
    const auto id = bound("1");
    sessions.set_busy(id, true);
    send("1", "/status", "m2");
    EXPECT_TRUE(transport->wait_said("状态:执行中"));
    send("1", "/resume w-1", "m3");
    EXPECT_EQ(bound("1"), "w-1");
    EXPECT_TRUE(transport->wait_said("已切换到会话:工作区会话"));
    EXPECT_TRUE(transport->wait_said("仍在后台执行"));
    EXPECT_TRUE(transport->said("/r " + id));
    sessions.assistant(id, "后台的中间输出");
    sessions.set_busy(id, false);
    sessions.emit(id, SessionEventKind::BusyChanged, {{"busy", false}, {"outcome", "completed"}});
    sessions.emit(id, SessionEventKind::Done, {{"outcome", "completed"}});
    EXPECT_TRUE(transport->wait_said("已完成"));
    EXPECT_EQ(count_said(*transport, "已完成"), 1u);
    EXPECT_FALSE(transport->said("后台的中间输出"));
    send("1", "/resume " + id, "m4");
    EXPECT_EQ(bound("1"), id);
    EXPECT_EQ(sessions.listener_count(id), 1u);  // 只剩前台投影的订阅
    sessions.assistant(id, "切回后的输出");
    EXPECT_TRUE(transport->wait_said("切回后的输出"));
}

// 场景:会话执行中发 /new;原会话随后连发两个权限请求,最后被停止。
// 期望:立即新建并改绑;原会话的权限请求不再以确认提示发来,只提示一次「在等你确认」;
// 回合停止后提示「已停止」;原会话不再收到这个 IM 会话的输入。
TEST_F(ChannelRouter, BackgroundSessionReportsWaitingAndStop) {
    send("1", "开始", "m1");
    const auto id = bound("1");
    sessions.set_busy(id, true);
    send("1", "/new", "m2");
    EXPECT_NE(bound("1"), id);
    EXPECT_TRUE(transport->wait_said("已新建会话"));
    EXPECT_TRUE(transport->wait_said("仍在后台执行"));
    for (const auto* request : {"p1", "p2"})
        sessions.emit(id, SessionEventKind::PermissionRequest,
                      {{"request_id", request}, {"tool", "bash"}, {"args", {{"command", "ls"}}}});
    EXPECT_TRUE(transport->wait_said("在等你确认"));
    sessions.emit(id, SessionEventKind::BusyChanged, {{"busy", false}, {"outcome", "aborted"}});
    EXPECT_TRUE(transport->wait_said("已停止"));
    EXPECT_EQ(count_said(*transport, "在等你确认"), 1u);
    EXPECT_FALSE(transport->said("/approve p1"));
    send("1", "新会话里的消息", "m3");
    const auto inputs = sessions.input_log();
    ASSERT_EQ(inputs.size(), 2u);
    EXPECT_EQ(inputs[1].first, bound("1"));
}

// 场景:切回会话后发 /hi、/hi 2,轮数越界,以及读取会话记录失败。
// 期望:/hi 默认取最近 1 轮;/hi 2 取 2 轮且最新的一轮在前;越界回复用法;读取失败如实报错;
// 回看命令都不进会话。
TEST_F(ChannelRouter, HistoryShowsRecentTurnsNewestFirst) {
    send("1", "开始", "m1");
    const auto id = bound("1");
    history = {chat("user", "第一个问题"), chat("assistant", "第一个回答"), chat("user", "第二个问题"),
               chat("assistant", "第二个回答")};
    send("1", "/hi", "m2");
    EXPECT_TRUE(transport->wait_said("最近一轮对话"));
    EXPECT_TRUE(transport->said("ACECode:第二个回答"));
    EXPECT_FALSE(transport->said("第一个回答"));
    ASSERT_FALSE(history_requests.empty());
    EXPECT_EQ(history_requests.back(), std::make_pair(id, std::size_t{1}));
    send("1", "/history 2", "m3");
    EXPECT_TRUE(transport->wait_said("最近 2 轮对话"));
    for (const auto& text : transport->texts()) {
        if (text.find("最近 2 轮对话") == std::string::npos) continue;
        EXPECT_LT(text.find("第二个问题"), text.find("第一个问题"));
    }
    send("1", "/hi 21", "m4");
    EXPECT_TRUE(transport->wait_said("用法:/history"));
    history_fail = true;
    send("1", "/hi", "m5");
    EXPECT_TRUE(transport->wait_said("测试读取失败"));
    EXPECT_EQ(sessions.input_log().size(), 1u);
}

TEST_F(ChannelRouter, ModeCommandsStayInBoundSessionWhileBusy) {
    send("1", "/new", "m1");
    send("2", "/new", "m2");
    const auto id = bound("2");
    sessions.set_busy(id, true);
    send("2", "/mode", "m3");
    EXPECT_TRUE(transport->wait_said("权限模式:默认权限 (default)"));
    EXPECT_TRUE(transport->said("/pm auto  自动模式 (auto)"));
    EXPECT_TRUE(transport->said("/pm auto-review  自动模式（试验） (auto-review)"));
    send("2", "/mode auto", "m4");
    EXPECT_TRUE(transport->wait_said("已切换权限模式为 自动模式 (auto)"));
    send("2", "/yolo", "m5");
    send("2", "/yolo", "m5");
    EXPECT_TRUE(transport->wait_said("已切换权限模式为 完全访问权限 (yolo)"));
    send("2", "/status", "m6");
    EXPECT_TRUE(transport->wait_said("权限模式:完全访问权限 (yolo)"));
    send("2", "/mode default", "m7");
    ASSERT_EQ(mode_changes.size(), 3u);
    EXPECT_EQ(mode_changes[0], std::make_pair(id, std::string("auto")));
    EXPECT_EQ(mode_changes[1], std::make_pair(id, std::string("yolo")));
    EXPECT_EQ(mode_changes[2], std::make_pair(id, std::string("default")));
    EXPECT_TRUE(sessions.input_log().empty());
    std::lock_guard<std::mutex> lock(sessions.mu);
    EXPECT_EQ(sessions.sessions.at(bound("1")).permission_mode, "default");
    EXPECT_TRUE(sessions.sessions.at(id).busy);
}

TEST_F(ChannelRouter, EffortQueriesChangesResetsAndReportsFailures) {
    send("1", "/new", "m1");
    const auto id = bound("1");
    auto& model = model_states[id];
    model.provider = "openai";
    model.reasoning = ModelReasoningOptions{};
    model.reasoning->supported = true;
    model.reasoning->enabled = true;
    model.reasoning->supported_efforts = {"low", "high"};
    model.reasoning->effort = "low";
    sessions.set_busy(id, true);
    send("1", "/effort", "m2");
    EXPECT_TRUE(transport->wait_said("思考深度:low (模型预设)"));
    EXPECT_TRUE(transport->wait_said("可用档位: low high"));
    send("1", "/effort high", "m3");
    send("1", "/effort high", "m3");
    EXPECT_TRUE(transport->wait_said("从下一次模型请求起生效"));
    EXPECT_EQ(model.reasoning_effort, "high");
    send("1", "/effort invalid", "m4");
    EXPECT_TRUE(transport->wait_said("测试更新失败"));
    EXPECT_EQ(model.reasoning_effort, "high");
    send("1", "/status", "m5");
    EXPECT_TRUE(transport->wait_said("思考深度:high"));
    send("1", "/effort default", "m6");
    EXPECT_TRUE(transport->wait_said("已恢复模型预设思考深度"));
    EXPECT_FALSE(model.reasoning_effort);
    ASSERT_EQ(effort_changes.size(), 3u);
    EXPECT_EQ(effort_changes.back().first, id);
    EXPECT_FALSE(effort_changes.back().second);
    EXPECT_TRUE(sessions.input_log().empty());
    model.reasoning->enabled = false;
    send("1", "/effort", "m7");
    EXPECT_TRUE(transport->wait_said("当前模型未启用或不支持 effort 档位"));
}

TEST_F(ChannelRouter, ControlsRejectUnboundUnauthorizedMalformedAndDeletedSessions) {
    for (const auto* command : {"/mode auto", "/yolo", "/effort high"}) {
        send("1", command, std::string("unbound-") + command);
        send("9", command, std::string("unauthorized-") + command);
    }
    EXPECT_TRUE(transport->wait_said("当前还没有会话"));
    EXPECT_TRUE(sessions.created_log().empty());
    send("1", "/new", "new");
    send("1", "/mode bad", "bad-mode");
    send("1", "/yolo extra", "bad-yolo");
    send("1", "/effort high low", "bad-effort");
    const auto id = bound("1");
    restart();
    sessions.remove(id);
    send("1", "/yolo", "deleted");
    EXPECT_TRUE(transport->wait_said("无法打开当前绑定的会话"));
    EXPECT_TRUE(mode_changes.empty());
    EXPECT_TRUE(effort_changes.empty());
    EXPECT_TRUE(sessions.input_log().empty());
}

TEST_F(ChannelRouter, FailedModeUpdateDoesNotReportSuccess) {
    send("1", "/new", "m1");
    fail_controls = true;
    send("1", "/yolo", "m2");
    EXPECT_TRUE(transport->wait_said("切换权限模式失败"));
    EXPECT_FALSE(transport->said("已切换权限模式"));
    send("1", "/mode", "m3");
    EXPECT_TRUE(transport->wait_said("权限模式:默认权限 (default)"));
    EXPECT_TRUE(sessions.input_log().empty());
}

// 场景:机主 /sessions 列出全部会话,然后目录里新增一个排在最前面的会话,再 /resume 1。
// 期望:编号按最近一次列表的快照解析,选中的是列表里的第 1 项而不是新会话。
TEST_F(ChannelRouter, ResumeIndexUsesLatestListingSnapshot) {
    sessions.add_session("b-1", "C:/work/b", "hash-b", false, "会话 B");
    sessions.add_session("c-1", "C:/work/c", "hash-c", false, "会话 C");
    send("1", "/sessions", "m1");
    EXPECT_TRUE(transport->wait_said("会话 B"));
    sessions.add_session("a-1", "C:/work/a", "hash-a", false, "会话 A");
    send("1", "/resume 1", "m2");
    EXPECT_EQ(bound("1"), "b-1");
    EXPECT_TRUE(transport->wait_said("已切换到会话:会话 B"));
}

// 场景:非机主联系人 /sessions 后尝试切到别人的会话,再切回自己创建的会话。
// 期望:列表只含自己创建的会话;切别人的会话被拒绝且绑定不变。
TEST_F(ChannelRouter, NonOwnerOnlySeesOwnSessions) {
    sessions.add_session("w-1", "C:/work/proj", "hash-w", false, "别人的会话");
    send("2", "你好", "m1");
    const auto own = bound("2");
    send("2", "/sessions", "m2");
    EXPECT_TRUE(wait_until([&] { return transport->said("可切换的会话"); }));
    EXPECT_FALSE(transport->said("别人的会话"));
    send("2", "/resume w-1", "m3");
    EXPECT_TRUE(transport->wait_said("只能切换到你自己"));
    EXPECT_EQ(bound("2"), own);
}

// 场景:机主在群里用 /resume 选中一个当前绑定在自己私聊上的会话。
// 期望:绑定转到群;私聊收到“已转到其他通道”的提示并解除绑定;
// 此后该会话的输出只发到群里,私聊的旧投影已退订。
TEST_F(ChannelRouter, ResumeTransfersBindingBetweenConversations) {
    send("1", "私聊开始", "m1");
    const auto id = bound("1");
    send(message(group_address("-100", "1"), "/resume " + id, "g1"));
    EXPECT_TRUE(bound("1").empty());
    const auto group_binding = store->binding(group_address("-100", "1").key());
    ASSERT_TRUE(group_binding.has_value());
    EXPECT_EQ(group_binding->session_id, id);
    EXPECT_TRUE(transport->wait_said("当前会话已转到Telegram 群聊"));
    EXPECT_TRUE(wait_until([&] { return sessions.listener_count(id) == 1; }));
    sessions.assistant(id, "只给群的回复");
    ASSERT_TRUE(transport->wait_said("只给群的回复"));
    for (const auto& sent : transport->sent()) {
        if (sent.text == "只给群的回复") EXPECT_EQ(sent.to.kind, im::ChatKind::Group);
    }
}

// 场景:绑定的会话已被永久删除,联系人在重启后继续发消息。
// 期望:明确提示会话无法打开并引导 /new 或 /sessions;不静默新建会话顶替。
TEST_F(ChannelRouter, DeletedSessionIsReportedNotReplaced) {
    send("1", "你好", "m1");
    const auto id = bound("1");
    restart();
    sessions.remove(id);
    send("1", "还在吗", "m2");
    EXPECT_TRUE(transport->wait_said("无法打开当前绑定的会话"));
    EXPECT_EQ(sessions.created_log().size(), 1u);
    EXPECT_EQ(bound("1"), id);
}

// 场景:普通文本以 / 开头但不是通道命令(技能命令)。
// 期望:像 Web 输入一样展开后提交,显示文本保留原文。
TEST_F(ChannelRouter, SkillCommandsAreExpandedLikeWebInput) {
    send("1", "/review 这个文件", "m1");
    const auto inputs = sessions.input_log();
    ASSERT_EQ(inputs.size(), 1u);
    EXPECT_EQ(inputs[0].second.text, "[展开]/review 这个文件");
    EXPECT_EQ(inputs[0].second.display_text, "/review 这个文件");
}

// 场景:尚未绑定时 /status;绑定后 /stop。
// 期望:命令不进入对话;未绑定时提示直接发消息开始;/stop 中止当前回合并确认。
TEST_F(ChannelRouter, CommandsAreHandledOutsideTheConversation) {
    send("1", "/status", "m1");
    EXPECT_TRUE(transport->wait_said("当前还没有会话"));
    send("1", "开始", "m2");
    const auto id = bound("1");
    send("1", "/stop", "m3");
    EXPECT_EQ(sessions.abort_log(), std::vector<std::string>{id});
    EXPECT_TRUE(transport->wait_said("已请求停止"));
    EXPECT_EQ(sessions.input_log().size(), 1u);
}

// 场景:/model 不带参数、带已保存的模型名、带不存在的名字。
// 期望:列出模型;切换绑定会话的模型;未知名字报错并列出可用模型。
TEST_F(ChannelRouter, ModelCommandListsAndSwitches) {
    send("1", "开始", "m1");
    const auto id = bound("1");
    send("1", "/model", "m2");
    EXPECT_TRUE(transport->wait_said("可用模型"));
    send("1", "/model smart", "m3");
    ASSERT_EQ(switched.size(), 1u);
    EXPECT_EQ(switched[0], std::make_pair(id, std::string("smart")));
    EXPECT_TRUE(transport->wait_said("已切换模型为 smart"));
    send("1", "/model nope", "m4");
    EXPECT_TRUE(transport->wait_said("没有名为 nope 的模型"));
    EXPECT_EQ(switched.size(), 1u);
}

// 场景:绑定会话发出权限请求,IM 里 /approve;随后另一个请求先在 Desktop 被处理。
// 期望:IM 的批准提交给会话;同一编号再次 /approve 得到“已处理或不存在”;
// Desktop 先处理的请求在 IM 里收到已处理提示,之后 /approve 同样无效。
TEST_F(ChannelRouter, PermissionRequestsFirstAnswerWins) {
    send("1", "开始", "m1");
    const auto id = bound("1");
    sessions.emit(id, SessionEventKind::PermissionRequest,
                  {{"request_id", "p1"}, {"tool", "bash"}, {"args", {{"command", "ls"}}}});
    ASSERT_TRUE(transport->wait_said("/approve p1"));
    send("1", "/approve p1", "m2");
    ASSERT_EQ(sessions.decisions.size(), 1u);
    EXPECT_EQ(sessions.decisions[0].second.choice, PermissionDecisionChoice::Allow);
    EXPECT_TRUE(transport->wait_said("已允许权限请求 p1"));
    send("1", "/approve p1", "m3");
    EXPECT_TRUE(transport->wait_said("该权限请求已处理或不存在"));

    sessions.emit(id, SessionEventKind::PermissionRequest, {{"request_id", "p2"}, {"tool", "bash"}});
    ASSERT_TRUE(transport->wait_said("/approve p2"));
    sessions.emit(id, SessionEventKind::PermissionClosed, {{"request_id", "p2"}, {"choice", "allow"}});
    EXPECT_TRUE(transport->wait_said("权限请求 p2 已处理"));
    send("1", "/deny p2", "m4");
    EXPECT_EQ(sessions.decisions.size(), 1u);
}

// 场景:会话在提问(AskUserQuestion)时,联系人没有用 /aq 而是直接发了文字。
// 期望:作为插话交给当前提问,不作为新的普通输入排队。
TEST_F(ChannelRouter, PlainTextDuringQuestionInterjects) {
    send("1", "开始", "m1");
    ask_question(bound("1"));
    ASSERT_TRUE(transport->wait_said("/aq"));
    send("1", "我想要 C", "m2");
    ASSERT_EQ(sessions.interjections.size(), 1u);
    EXPECT_EQ(sessions.interjections[0].request_id, "q1");
    EXPECT_EQ(sessions.interjections[0].input.text, "我想要 C");
    EXPECT_EQ(sessions.input_log().size(), 1u);
}

TEST_F(ChannelRouter, ShortQuestionCommandSubmitsAnAnswer) {
    send("1", "/n", "m1");
    ask_question(bound("1"));
    ASSERT_TRUE(transport->wait_said("/aq"));
    send("1", "/q 1", "m2");
    EXPECT_EQ(sessions.answered.count("q1"), 1u);
    EXPECT_TRUE(sessions.input_log().empty());
}

// 场景:联系人发来带识别文字的语音,以及一段视频。
// 期望:语音按“[语音转写] …”提交;视频得到“暂不支持”的回复,会话不收到输入。
TEST_F(ChannelRouter, VoiceTranscriptsAndUnsupportedMedia) {
    auto voice = message(private_address("1"), "", "m1");
    im::Attachment clip;
    clip.kind = im::AttachmentKind::Voice;
    clip.transcript = "明天开会";
    voice.attachments.push_back(clip);
    send(voice);
    auto inputs = sessions.input_log();
    ASSERT_EQ(inputs.size(), 1u);
    EXPECT_EQ(inputs[0].second.text, "[语音转写] 明天开会");

    auto video = message(private_address("1"), "", "m2");
    im::Attachment movie;
    movie.kind = im::AttachmentKind::Video;
    video.attachments.push_back(movie);
    send(video);
    EXPECT_TRUE(transport->wait_said("暂不支持视频消息"));
    EXPECT_EQ(sessions.input_log().size(), 1u);
}

// 场景:联系人发来一张图片并附带文字。
// 期望:图片下载后导入会话附件,与文字一起提交(content_parts 依次为文字、图片、图片本地路径的说明,
// metadata 记录附件);界面显示的仍是用户原话。路径说明让能看图的模型可以用 show_image 截取局部发回。
TEST_F(ChannelRouter, ImagesAreImportedAsSessionAttachments) {
    auto photo = message(private_address("1"), "看看这张图", "m1");
    im::Attachment image;
    image.kind = im::AttachmentKind::Image;
    image.name = "screen.png";
    image.mime_type = "image/png";
    image.remote_ref = "file-1";
    photo.attachments.push_back(image);
    send(photo);
    const auto inputs = sessions.input_log();
    ASSERT_EQ(inputs.size(), 1u);
    const auto& parts = inputs[0].second.content_parts;
    ASSERT_EQ(parts.size(), 3u);
    EXPECT_EQ(parts[1].value("type", ""), "image");
    const auto saved_path = parts[1]["attachment"].value("path", std::string{});
    ASSERT_FALSE(saved_path.empty());
    EXPECT_NE(parts[2].value("text", "").find("Image saved at " + saved_path), std::string::npos);
    EXPECT_EQ(inputs[0].second.metadata.value("display_text", std::string{}), "看看这张图");
    ASSERT_TRUE(inputs[0].second.metadata.contains("attachments"));
    EXPECT_EQ(inputs[0].second.metadata["attachments"].size(), 1u);
}

// 场景:平台把一张 PNG 报成 photo.jpg / image/jpeg(插件只能从对象 key 猜类型,手机端发的图常没有扩展名)。
// 期望:下载后按文件头识别,附件存为 image/png、名字改成 photo.png,模型收到的图片类型与内容一致。
// 回归:以前直接用平台给的类型,类型与内容不符的图片发给模型时会被服务端拒收。
TEST_F(ChannelRouter, ImageTypeFollowsTheFileSignature) {
    transport->download_bytes = std::string("\x89PNG\r\n\x1a\n", 8) + std::string(32, '\0');
    auto photo = message(private_address("1"), "", "m1");
    im::Attachment image;
    image.kind = im::AttachmentKind::Image;
    image.name = "photo.jpg";
    image.mime_type = "image/jpeg";
    image.remote_ref = "file-1";
    photo.attachments.push_back(image);
    send(photo);
    const auto inputs = sessions.input_log();
    ASSERT_EQ(inputs.size(), 1u);
    ASSERT_TRUE(inputs[0].second.metadata.contains("attachments"));
    const auto& saved = inputs[0].second.metadata["attachments"][0];
    EXPECT_EQ(saved.value("mime_type", std::string{}), "image/png");
    EXPECT_EQ(saved.value("name", std::string{}), "photo.png");
}

// 场景:机主撤销某联系人的授权时,该联系人绑定的会话正在执行。
// 期望:该会话的当前回合被中止。
TEST_F(ChannelRouter, RevokingAccessAbortsTheirTurn) {
    send("2", "开始", "m1");
    const auto id = bound("2");
    conversations->abort_principal("user:2");
    EXPECT_EQ(sessions.abort_log(), std::vector<std::string>{id});
}

// 场景:陌生人私聊。
// 期望:返回新建的待批准请求供设置页通知,对方收到配对提示,不建会话。
TEST_F(ChannelRouter, StrangerGetsPairingNotice) {
    const auto outcome = send("9", "你好", "m1");
    ASSERT_TRUE(outcome.pending_created.has_value());
    EXPECT_EQ(outcome.pending_created->principal, "user:9");
    EXPECT_TRUE(transport->wait_said("还没有被授权"));
    EXPECT_TRUE(sessions.created_log().empty());
}

// ---- 与 Desktop 对齐的命令、分页与 @编号 引用 ----

std::string two_digits(int value) {
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "%02d", value);
    return buffer;
}

TEST_F(ChannelRouter, SessionListPaginatesWithContinuousNumbers) {
    for (int i = 1001; i <= 1101; ++i)
        sessions.add_session("s-" + std::to_string(i), "C:/work/p", "hash-p", false, "会话 " + std::to_string(i));
    send("1", "/s", "m1");
    ASSERT_TRUE(transport->wait_said("第 1/2 页"));
    EXPECT_TRUE(transport->said("100. 会话 1100"));
    EXPECT_FALSE(transport->said("101. 会话 1101"));
    send("1", "/mr", "m2");
    ASSERT_TRUE(transport->wait_said("101. 会话 1101"));
    send("1", "/s 会话", "m3");
    EXPECT_EQ(count_said(*transport, "第 1/2 页"), 2u);
    send("1", "/s 2", "m4");
    EXPECT_EQ(count_said(*transport, "101. 会话 1101"), 2u);
    send("1", "/mr", "m5");
    EXPECT_TRUE(transport->wait_said("已经是最后一页"));
    send("1", "/r 101", "m6");
    EXPECT_EQ(bound("1"), "s-1101");
}

// 场景:/s 后面直接跟关键词(不再需要 search),以及旧写法 /sessions search。
// 期望:两种写法都按关键词搜索,标题里标明搜索词,/r 编号对应搜索结果。
TEST_F(ChannelRouter, SessionSearchAcceptsBareKeyword) {
    sessions.add_session("a-1", "C:/work/a", "hash-a", false, "登录页面");
    sessions.add_session("b-1", "C:/work/b", "hash-b", false, "支付接口");
    send("1", "/s 支付", "m1");
    ASSERT_TRUE(transport->wait_said("匹配「支付」的会话"));
    EXPECT_TRUE(transport->said("1. 支付接口"));
    EXPECT_FALSE(transport->said("登录页面"));
    send("1", "/r 1", "m2");
    EXPECT_EQ(bound("1"), "b-1");
    send("1", "/sessions search 登录", "m3");
    EXPECT_TRUE(transport->wait_said("1. 登录页面"));
}

// 场景:没有任何可翻页的输出时发送 /mr。
// 期望:回复「没有可以翻页的内容」,不新建会话。
TEST_F(ChannelRouter, MoreWithoutPagedOutput) {
    send("1", "/mr", "m1");
    EXPECT_TRUE(transport->wait_said("没有可以翻页的内容"));
    EXPECT_TRUE(sessions.created_log().empty());
}

// 场景:会话里有 13 个技能,发送 /sk、/sk 关键词、/sk 9。
// 期望:按名称排序分页列出(每行 /技能名 — 描述);关键词同时匹配名称和描述;页码越界时提示总页数。
TEST_F(ChannelRouter, SkillsListPaginatesAndFilters) {
    for (int i = 1; i <= 12; ++i) skills.push_back({"skill-" + two_digits(i), "描述 " + two_digits(i)});
    skills.push_back({"review", "代码审查"});
    send("1", "/new", "m0");
    send("1", "/sk", "m1");
    ASSERT_TRUE(transport->wait_said("可用技能"));
    EXPECT_TRUE(transport->said("1. /review — 代码审查"));
    EXPECT_TRUE(transport->said("13. /skill-12"));
    EXPECT_FALSE(transport->said("第 1/2 页"));
    send("1", "/sk 审查", "m2");
    ASSERT_TRUE(transport->wait_said("匹配「审查」的技能"));
    send("1", "/sk 9", "m3");
    EXPECT_TRUE(transport->wait_said("只有 1 页"));
}

// 场景:先 @ref 列出可引用的会话,再发「对比@1和@2的结论」(中文常不加空格)。
// 期望:当前会话不出现在可引用列表里;两个会话按列表编号被引用,交给模型的文本带上引用上下文,
// 界面显示的文字把 @编号 换成会话标题,metadata.session_references 记录被引用的会话。
TEST_F(ChannelRouter, RefMentionsExpandReferencedSessions) {
    sessions.add_session("r-1", "C:/work/r", "hash-r", false, "需求讨论");
    sessions.add_session("r-2", "C:/work/r", "hash-r", false, "接口设计");
    send("1", "/new", "m0");
    const auto current = bound("1");
    send("1", "@ref", "m1");
    ASSERT_TRUE(transport->wait_said("可引用的会话"));
    EXPECT_TRUE(transport->said("1. 需求讨论"));
    EXPECT_TRUE(transport->said("2. 接口设计"));
    EXPECT_FALSE(transport->said("会话 " + current));
    send("1", "对比@1和@2的结论", "m2");
    ASSERT_EQ(referenced.size(), 1u);
    ASSERT_EQ(referenced[0].size(), 2u);
    EXPECT_EQ(referenced[0][0].session_id, "r-1");
    EXPECT_EQ(referenced[0][1].session_id, "r-2");
    const auto inputs = sessions.input_log();
    ASSERT_EQ(inputs.size(), 1u);
    const auto& input = inputs[0].second;
    EXPECT_EQ(input.text, "[引用 2 个会话]\n对比@「需求讨论」和@「接口设计」的结论");
    EXPECT_EQ(input.display_text, "对比@「需求讨论」和@「接口设计」的结论");
    ASSERT_TRUE(input.metadata.contains("session_references"));
    EXPECT_EQ(input.metadata["session_references"].size(), 2u);
}

// 场景:没发过 @ref 时消息里出现「@3 点开会」这类文字。
// 期望:当作普通文字原样提交,不报错也不引用任何会话。
TEST_F(ChannelRouter, RefMentionWithoutListingIsPlainText) {
    sessions.add_session("r-1", "C:/work/r", "hash-r", false, "需求讨论");
    send("1", "@3 点开会", "m1");
    EXPECT_TRUE(referenced.empty());
    const auto inputs = sessions.input_log();
    ASSERT_EQ(inputs.size(), 1u);
    EXPECT_EQ(inputs[0].second.text, "@3 点开会");
}

// 场景:@ref 列表只有 1 个会话,用户却写了 @9;以及一次引用超过 5 个会话。
// 期望:回复说明原因,这条消息不提交给会话(避免模型拿到错误的上下文)。
TEST_F(ChannelRouter, RefMentionOutOfRangeIsRejected) {
    for (int i = 1; i <= 6; ++i)
        sessions.add_session("r-" + std::to_string(i), "C:/work/r", "hash-r", false, "会话 " + two_digits(i));
    send("1", "/new", "m0");
    send("1", "@ref", "m1");
    ASSERT_TRUE(transport->wait_said("可引用的会话"));
    send("1", "看看 @9", "m2");
    EXPECT_TRUE(transport->wait_said("没有第 9 个会话"));
    send("1", "@1 @2 @3 @4 @5 @6 一起看", "m3");
    EXPECT_TRUE(transport->wait_said("一次最多引用 5 个会话"));
    EXPECT_TRUE(sessions.input_log().empty());
    EXPECT_TRUE(referenced.empty());
}

// 场景:/l(/lsp)在 daemon 里执行,结果以会话系统消息同步发出。
// 期望:系统消息作为命令回复发回 IM;请求带命令名与参数。
TEST_F(ChannelRouter, BuiltinOutputIsRepliedFromSystemMessages) {
    send("1", "/new", "m0");
    sessions.builtin = [this](const std::string& id, const BuiltinCommandRequest&) {
        sessions.system(id, "LSP: clangd connected", "lsp_status");
        return BuiltinCommandResult{BuiltinCommandStatus::Accepted, "ok"};
    };
    send("1", "/l", "m1");
    EXPECT_TRUE(transport->wait_said("LSP: clangd connected"));
    ASSERT_EQ(sessions.builtins.size(), 1u);
    EXPECT_EQ(sessions.builtins[0].second.name, "lsp");
    send("1", "/sb off", "m2");
    ASSERT_EQ(sessions.builtins.size(), 2u);
    EXPECT_EQ(sessions.builtins[1].second.name, "sandbox");
    EXPECT_EQ(sessions.builtins[1].second.args, "off");
}

// 场景:内置命令输出很长(例如 /me list 列出大量记忆)。
// 期望:分页回复,第一页带页脚,/mr 看到后面的内容。
TEST_F(ChannelRouter, LongBuiltinOutputIsPaged) {
    send("1", "/new", "m0");
    std::string long_text;
    for (int i = 0; i < 300; ++i) long_text += "记忆条目 " + std::to_string(i) + "\n";
    sessions.builtin = [this, long_text](const std::string& id, const BuiltinCommandRequest&) {
        sessions.system(id, long_text, "memory_status");
        return BuiltinCommandResult{BuiltinCommandStatus::Accepted, "ok"};
    };
    send("1", "/me list", "m1");
    ASSERT_TRUE(transport->wait_said("记忆条目 0"));
    EXPECT_TRUE(transport->said("发送 /mr 看下一页"));
    EXPECT_FALSE(transport->said("记忆条目 299"));
    for (int i = 0; i < 10 && !transport->said("记忆条目 299"); ++i) send("1", "/mr", "more-" + std::to_string(i));
    EXPECT_TRUE(transport->wait_said("记忆条目 299"));
}

// 场景:/c 开始压缩(结果异步),之后会话先发「压缩中」再发「已压缩」(含很长的摘要),然后又自动压缩一次。
// 期望:命令立刻回复已开始;只转发第一条完成通知,且用简短文字代替摘要原文。
TEST_F(ChannelRouter, CompactRelaysCompletionOnce) {
    send("1", "/new", "m0");
    const auto id = bound("1");
    sessions.builtin = [](const std::string&, const BuiltinCommandRequest&) {
        return BuiltinCommandResult{BuiltinCommandStatus::Accepted, "queued"};
    };
    send("1", "/c", "m1");
    ASSERT_TRUE(transport->wait_said("已开始压缩对话上下文"));
    sessions.system(id, "Compacting conversation...", "context_compacting");
    sessions.system(id, "很长的摘要正文", "context_compacted");
    ASSERT_TRUE(transport->wait_said("已压缩对话上下文。"));
    sessions.system(id, "第二次摘要", "context_compacted");
    sessions.assistant(id, "后续回复");
    ASSERT_TRUE(transport->wait_said("后续回复"));
    int relayed = 0;
    for (const auto& text : transport->texts()) relayed += text == "已压缩对话上下文。";
    EXPECT_EQ(relayed, 1);
    EXPECT_FALSE(transport->said("很长的摘要正文"));
    EXPECT_FALSE(transport->said("Compacting conversation"));
}

// 场景:/g 设置目标(没有同步输出),/sw 收到当前 daemon 不支持的回复。
// 期望:参数原样交给 daemon;无输出时给出简短确认;不支持时如实告知。
TEST_F(ChannelRouter, BuiltinAcksAndUnsupportedCommands) {
    send("1", "/new", "m0");
    sessions.builtin = [](const std::string&, const BuiltinCommandRequest& request) {
        if (request.name == "swarm") return BuiltinCommandResult{BuiltinCommandStatus::UnsupportedCommand, ""};
        return BuiltinCommandResult{BuiltinCommandStatus::Accepted, "completed"};
    };
    send("1", "/g 修好登录", "m1");
    EXPECT_TRUE(transport->wait_said("已更新线程目标"));
    ASSERT_FALSE(sessions.builtins.empty());
    EXPECT_EQ(sessions.builtins[0].second.args, "修好登录");
    send("1", "/sw mesh", "m2");
    EXPECT_TRUE(transport->wait_said("当前 ACECode 不支持 /swarm"));
}

// 场景:已授权的普通联系人发送 /me(全局记忆属于机主)。
// 期望:拒绝且不调用 daemon。
TEST_F(ChannelRouter, MemoryIsOwnerOnly) {
    send("2", "你好", "m1");
    send("2", "/me", "m2");
    EXPECT_TRUE(transport->wait_said("只有机主可以管理记忆"));
    EXPECT_TRUE(sessions.builtins.empty());
}

// 场景:机主还没有会话时就发 /v 查看、/v off 切换,之后再查看。
// 期望:不要求先有会话;回复当前方式与两条命令,切换后提示对所有通道生效,再查看已是新值。
TEST_F(ChannelRouter, VerboseWorksWithoutASession) {
    send("1", "/v", "m1");
    EXPECT_TRUE(transport->wait_said("回复发送方式:每一步都发\n/v on  每一步都发\n/v off  只发最后一条"));
    send("1", "/v off", "m2");
    EXPECT_TRUE(transport->wait_said("已改为只发最后一条回复,对所有消息通道生效。"));
    EXPECT_FALSE(verbose);
    send("1", "/verbose", "m3");
    EXPECT_TRUE(transport->wait_said("回复发送方式:只发最后一条"));
    send("1", "/verbose on", "m4");
    EXPECT_TRUE(transport->wait_said("已改为每一步的回复都发,对所有消息通道生效。"));
    EXPECT_TRUE(verbose);
    EXPECT_TRUE(sessions.created_log().empty());
    EXPECT_TRUE(sessions.input_log().empty());
}

// 场景:普通联系人发 /v off;机主发 /v off 但配置写盘失败。
// 期望:前者被拒绝;后者提示保存失败,不说已切换。两种情况设置都不变。
TEST_F(ChannelRouter, VerboseIsOwnerOnlyAndReportsFailure) {
    send("2", "/v off", "m1");
    EXPECT_TRUE(transport->wait_said("只有机主可以使用 /verbose"));
    fail_controls = true;
    send("1", "/v off", "m2");
    EXPECT_TRUE(transport->wait_said("保存设置失败"));
    EXPECT_FALSE(transport->said("已改为"));
    EXPECT_TRUE(verbose);
}

// 场景:会话执行到一半,机主发 /v off;随后这一轮继续写过程和答复。
// 期望:对正在进行的回合立即生效,过程不再发,只收到答复。
TEST_F(ChannelRouter, VerboseOffAppliesToTheRunningTurn) {
    send("1", "改一下", "m1");
    const auto id = bound("1");
    send("1", "/v off", "m2");
    sessions.emit(id, SessionEventKind::ModelStepStart, {{"step_index", 1}});
    sessions.assistant(id, "先看看代码");
    sessions.emit(id, SessionEventKind::ToolStart, {{"tool", "bash"}});
    sessions.emit(id, SessionEventKind::ModelStepFinish, {{"step_index", 1}, {"reason", "tool_calls"}});
    sessions.emit(id, SessionEventKind::ModelStepStart, {{"step_index", 2}});
    sessions.assistant(id, "改好了");
    sessions.emit(id, SessionEventKind::ModelStepFinish, {{"step_index", 2}, {"reason", "stop"}});
    EXPECT_TRUE(transport->wait_said("改好了"));
    EXPECT_FALSE(transport->said("先看看代码"));
}

// 场景:会话空闲时发 /t 补充说明,随后会话开始执行一个回合时再发。
// 期望:空闲时提示直接发消息;执行中按当前回合 id 加入补充说明,不新开回合。
TEST_F(ChannelRouter, TurnSteersOnlyTheRunningTurn) {
    send("1", "/new", "m0");
    const auto id = bound("1");
    send("1", "/t 先别改测试", "m1");
    EXPECT_TRUE(transport->wait_said("当前没有正在执行的回合"));
    EXPECT_TRUE(sessions.steers.empty());
    sessions.set_active_turn(id, "turn-9");
    send("1", "/t 先别改测试", "m2");
    ASSERT_EQ(sessions.steers.size(), 1u);
    EXPECT_EQ(sessions.steers[0].turn_id, "turn-9");
    EXPECT_EQ(sessions.steers[0].input.text, "先别改测试");
    EXPECT_TRUE(transport->wait_said("已把补充说明加入当前回合"));
    EXPECT_TRUE(sessions.input_log().empty());
}

// 场景:/b 旁问。
// 期望:在后台回答并发回 IM,不作为对话消息提交给会话。
TEST_F(ChannelRouter, SideQuestionIsAnsweredInBackground) {
    side = [](const std::string&, const std::string& question, SideChatCancellation&) {
        SideQuestionResult result;
        result.status = SideQuestionStatus::Ok;
        result.question = question;
        result.answer = "答案是 42";
        return result;
    };
    send("1", "/new", "m0");
    send("1", "/b 现在进度如何", "m1");
    EXPECT_TRUE(transport->wait_said("答案是 42"));
    EXPECT_TRUE(transport->said("旁问:现在进度如何"));
    EXPECT_TRUE(sessions.input_log().empty());
}

// 场景:旁问还在等模型时,通道断开(用户在设置页取消连接)。
// 期望:正在进行的旁问被取消,断开不会卡住等它答完,也不再往 IM 发回答。
// 回归:旁问若在平台工作线程上同步执行,断开连接要等到模型返回(可能几十秒)。
TEST_F(ChannelRouter, ShutdownCancelsRunningSideQuestion) {
    std::atomic<bool> started{false};
    side = [&started](const std::string&, const std::string&, SideChatCancellation& cancellation) {
        started = true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!cancellation.aborted.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        SideQuestionResult result;
        result.status = SideQuestionStatus::Ok;
        result.answer = "不该出现的回答";
        return result;
    };
    send("1", "/new", "m0");
    send("1", "/b 慢问题", "m1");
    ASSERT_TRUE(wait_until([&] { return started.load(); }));
    const auto begin = std::chrono::steady_clock::now();
    conversations->shutdown();
    EXPECT_LT(std::chrono::steady_clock::now() - begin, std::chrono::seconds(3));
    EXPECT_FALSE(transport->said("不该出现的回答"));
}

} // namespace
} // namespace acecode::channels::core
