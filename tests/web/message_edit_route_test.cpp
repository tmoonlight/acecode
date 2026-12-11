// 覆盖 POST /api/sessions/:id/messages/edit:编辑最后一条用户消息并重发。
// 一旦回归:
//   - 模型仍看得到被编辑掉的旧提问和它的回复,等于没有重新开始
//   - 重启 daemon 后旧内容又回来(只改了内存没改落盘记录)
//   - 别处刚发了新消息时,这边的编辑把没看到的内容一起删掉
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <asio.hpp>
#include <gtest/gtest.h>
#include <cpr/cpr.h>

#include "desktop/daemon_supervisor.hpp"
#include "session/session_file_reader.hpp"
#include "session/session_storage.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "test_support/agent/stub_provider.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "tool/file_write_tool.hpp"
#include "tool/todo_write_tool.hpp"
#include "utils/joining_thread.hpp"
#include "utils/utf8_path.hpp"
#include "web/server.hpp"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>

using namespace acecode;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

class MessageEditHttp : public testing::Test {
protected:
    acecode_test::MemoryTestHome home{"message-edit-http"};
    std::string cwd = home.workspace_cwd("main");
    AppConfig config;
    ToolExecutor tools;
    std::shared_ptr<acecode_test::StubLlmProvider> provider =
        std::make_shared<acecode_test::StubLlmProvider>();
    std::unique_ptr<SessionRegistry> registry;
    std::unique_ptr<LocalSessionClient> client;
    std::unique_ptr<web::WebServer> server;
    JoiningThread worker;

    void SetUp() override {
        tools.register_tool(create_file_write_tool());
        tools.register_tool(create_todo_write_tool());
        config.session_title.enabled = false;
        config.web_ui.follow_up_prompts = false;
        config.web.bind = "127.0.0.1";
        config.web.port = desktop::pick_free_loopback_port();
        registry = make_registry();
        client = std::make_unique<LocalSessionClient>(*registry);
        web::WebServerDeps deps;
        deps.web_cfg = &config.web;
        deps.app_config = &config;
        deps.cwd = cwd;
        deps.config_path = (home.root() / "config.json").string();
        deps.sync_model_reasoning = false;
        deps.token = "message-edit-fixture";
        deps.session_client = client.get();
        deps.session_registry = registry.get();
        server = std::make_unique<web::WebServer>(std::move(deps));
        worker = JoiningThread([server = server.get()] { server->run(); });
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (cpr::Get(cpr::Url{url("/api/health")}, cpr::Timeout{200}).status_code == 200) return;
            std::this_thread::sleep_for(10ms);
        }
        FAIL() << "message edit fixture did not start";
    }

    void TearDown() override {
        if (server) server->stop();
        worker.join();
        server.reset();
        client.reset();
        registry.reset();
    }

    std::unique_ptr<SessionRegistry> make_registry() {
        SessionRegistryDeps deps;
        deps.cwd = cwd;
        deps.tools = &tools;
        deps.config = &config;
        return std::make_unique<SessionRegistry>(std::move(deps));
    }

    std::string url(const std::string& path) const {
        return "http://127.0.0.1:" + std::to_string(config.web.port) + path;
    }

    std::shared_ptr<SessionEntry> create_session() {
        SessionOptions options;
        options.cwd = cwd;
        options.permission_mode = "yolo";
        auto entry = registry->acquire(registry->create(options));
        const auto state = entry->model_binding->state_snapshot();
        entry->model_binding->install_runtime_snapshot(
            provider, state, entry->model_binding->applied_revision());
        return entry;
    }

    static void wait_idle(const std::shared_ptr<SessionEntry>& entry) {
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (entry->loop->has_pending_work()) {
            ASSERT_LT(std::chrono::steady_clock::now(), deadline) << "turn did not finish";
            std::this_thread::sleep_for(5ms);
        }
    }

    // 发一条消息、等回合结束,返回这条用户消息的 id。
    std::string send(const std::shared_ptr<SessionEntry>& entry, const std::string& text) {
        EXPECT_TRUE(client->send_input(entry->id, text));
        wait_idle(entry);
        return last_user_id(entry);
    }

    static std::string last_user_id(const std::shared_ptr<SessionEntry>& entry) {
        const auto messages = entry->sm->load_active_messages();
        for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
            if (it->role == "user" && !it->is_meta) return it->uuid;
        }
        return {};
    }

    cpr::Response edit(const std::string& id, json body) {
        return cpr::Post(cpr::Url{url("/api/sessions/" + id + "/messages/edit")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()}, cpr::Timeout{20000});
    }

    static std::string joined(const std::vector<ChatMessage>& messages) {
        std::string out;
        for (const auto& message : messages) {
            if (message.role == "system" || message.is_meta) continue;
            out += message.role + ":" + message.content + "\n";
        }
        return out;
    }
};

} // namespace

// 场景:聊了两轮,编辑第二条提问并重发。
// 期望:模型只看到第一轮和新的提问;落盘记录里旧提问与旧回复都不在;界面先收到
// transcript_rewound(带旧消息 id)再收到新的用户消息;重新加载会话结果一致。
TEST_F(MessageEditHttp, EditedMessageReplacesOriginalAndEverythingAfterIt) {
    const auto entry = create_session();
    provider->push_text("reply one");
    provider->push_text("reply to the typo");
    provider->push_text("reply to the edit");
    send(entry, "first question");
    const auto typo = send(entry, "second question with a typo");

    std::mutex mu;
    std::vector<std::string> events;
    const auto subscription = client->subscribe(entry->id, [&mu, &events](const SessionEvent& event) {
        std::lock_guard<std::mutex> lock(mu);
        if (event.kind == SessionEventKind::TranscriptRewound) {
            events.push_back("rewound " + event.payload.value("user_message_id", std::string{}));
        } else if (event.kind == SessionEventKind::Message && event.payload.value("role", std::string{}) == "user") {
            events.push_back("user " + event.payload.value("content", std::string{}));
        }
    }, entry->loop->events().current_seq());

    const auto response = edit(entry->id, {{"text", "second question"}, {"expected_user_message_id", typo}});
    ASSERT_EQ(response.status_code, 202) << response.text;
    wait_idle(entry);
    client->unsubscribe_and_wait(entry->id, subscription);

    ASSERT_EQ(provider->turn_count(), 3);
    const auto request = joined(provider->messages_for_turn(2));
    EXPECT_NE(request.find("first question"), std::string::npos) << request;
    EXPECT_NE(request.find("reply one"), std::string::npos) << request;
    EXPECT_NE(request.find("second question"), std::string::npos) << request;
    EXPECT_EQ(request.find("typo"), std::string::npos) << request;

    const auto persisted = joined(entry->sm->load_active_messages());
    EXPECT_EQ(persisted.find("typo"), std::string::npos) << persisted;
    EXPECT_NE(persisted.find("reply to the edit"), std::string::npos) << persisted;
    EXPECT_EQ(entry->sm->current_turn_count(), 2);
    {
        std::lock_guard<std::mutex> lock(mu);
        ASSERT_EQ(events.size(), 2u);
        EXPECT_EQ(events[0], "rewound " + typo);
        EXPECT_EQ(events[1], "user second question");
    }

    const auto path = SessionStorage::session_path(entry->sm->current_project_dir(), entry->id);
    EXPECT_EQ(joined(SessionStorage::load_messages(path)), persisted);
}

// 场景:对话只有一条消息,编辑它。
// 期望:整段对话从空开始,新回合的请求里没有旧内容;自动起的标题被清掉等着重起。
TEST_F(MessageEditHttp, EditingTheFirstMessageStartsTheConversationOver) {
    const auto entry = create_session();
    provider->push_text("old reply");
    provider->push_text("new reply");
    const auto original = send(entry, "build a login page");
    ASSERT_TRUE(entry->sm->try_set_generated_session_title("Login page"));

    const auto response = edit(entry->id, {{"text", "build a payment page"},
                                           {"expected_user_message_id", original}});
    ASSERT_EQ(response.status_code, 202) << response.text;
    wait_idle(entry);

    const auto request = joined(provider->messages_for_turn(1));
    EXPECT_NE(request.find("payment"), std::string::npos) << request;
    EXPECT_EQ(request.find("login"), std::string::npos) << request;
    EXPECT_EQ(request.find("old reply"), std::string::npos) << request;
    // 会话上下文、技能索引这类隐藏记录跟着旧消息一起被移除,新回合要重新带上,
    // 与全新会话的第一次请求逐条一致。
    const auto context = [this](int turn) {
        std::vector<std::string> out;
        for (const auto& message : provider->messages_for_turn(turn)) {
            if (message.content.find(" page") == std::string::npos || message.role == "system") {
                out.push_back(message.role + ":" + message.content);
            }
        }
        return out;
    };
    EXPECT_GT(context(0).size(), 1u);
    EXPECT_EQ(context(1), context(0));
    EXPECT_EQ(entry->sm->current_title(), "");
    EXPECT_EQ(entry->sm->current_turn_count(), 1);
}

// 场景:用户自己改过标题,再编辑第一条消息。
// 期望:手动标题保留。
TEST_F(MessageEditHttp, EditingTheFirstMessageKeepsAUserTitle) {
    const auto entry = create_session();
    provider->push_text("old reply");
    provider->push_text("new reply");
    const auto original = send(entry, "hello");
    entry->sm->set_session_title("My own title");
    ASSERT_EQ(edit(entry->id, {{"text", "hi"}, {"expected_user_message_id", original}}).status_code, 202);
    wait_idle(entry);
    EXPECT_EQ(entry->sm->current_title(), "My own title");
}

// 场景:另一个窗口已经又发了一条消息,这边还拿着旧的「最后一条」来编辑。
// 期望:409,不删任何内容、不开回合。
TEST_F(MessageEditHttp, StaleMessageIdIsRefusedAndNothingChanges) {
    const auto entry = create_session();
    provider->push_text("reply one");
    provider->push_text("reply two");
    const auto first = send(entry, "first question");
    send(entry, "second question");
    const auto before = joined(entry->sm->load_active_messages());

    const auto response = edit(entry->id, {{"text", "edited"}, {"expected_user_message_id", first}});
    EXPECT_EQ(response.status_code, 409);
    EXPECT_EQ(json::parse(response.text)["error"], "MESSAGE_NOT_LATEST");
    wait_idle(entry);
    EXPECT_EQ(joined(entry->sm->load_active_messages()), before);
    EXPECT_EQ(provider->turn_count(), 2);

    // 拒绝之后会话照常可用。
    provider->push_text("reply three");
    send(entry, "third question");
    EXPECT_EQ(provider->turn_count(), 3);
}

// 场景:回合还在跑时来编辑;以及缺少消息 id、内容为空的请求。
// 期望:分别是 409 SESSION_BUSY 与 400,记录不变。
TEST_F(MessageEditHttp, BusySessionAndBadRequestsAreRefused) {
    const auto entry = create_session();
    provider->push_text("reply one");
    const auto first = send(entry, "first question");
    EXPECT_EQ(edit(entry->id, {{"text", "x"}}).status_code, 400);
    EXPECT_EQ(edit(entry->id, {{"text", ""}, {"expected_user_message_id", first}}).status_code, 400);
    EXPECT_EQ(edit("missing", {{"text", "x"}, {"expected_user_message_id", first}}).status_code, 404);

    provider->set_latency_ms(1500);
    provider->push_text("slow reply");
    ASSERT_TRUE(client->send_input(entry->id, "slow question"));
    const auto response = edit(entry->id, {{"text", "edited"}, {"expected_user_message_id", first}});
    EXPECT_EQ(response.status_code, 409) << response.text;
    EXPECT_EQ(json::parse(response.text)["error"], "SESSION_BUSY");
    wait_idle(entry);
    EXPECT_NE(joined(entry->sm->load_active_messages()).find("slow reply"), std::string::npos);
}

// 场景:网状蜂群的子 agent 还在跑(主会话自己空闲),用户来编辑最后一条消息。
// 期望:按忙拒绝,记录不变;子 agent 都停下后可以编辑。
TEST_F(MessageEditHttp, RunningMeshAgentsBlockTheEdit) {
    const auto entry = create_session();
    provider->push_text("reply one");
    const auto target = send(entry, "first question");
    ASSERT_TRUE(registry->set_swarm_mode(entry->id, SwarmMode::Mesh));
    auto running = std::make_shared<std::atomic<bool>>(true);
    registry->set_swarm_mode_guard([running](const std::string&, SwarmMode, SwarmMode) {
        return running->load() ? std::string("agents are still running") : std::string{};
    });
    const json body{{"text", "edited"}, {"expected_user_message_id", target}};
    const auto refused = edit(entry->id, body);
    EXPECT_EQ(refused.status_code, 409) << refused.text;
    EXPECT_EQ(json::parse(refused.text)["error"], "SESSION_BUSY");
    EXPECT_NE(joined(entry->sm->load_active_messages()).find("first question"), std::string::npos);

    *running = false;
    provider->push_text("reply to the edit");
    EXPECT_EQ(edit(entry->id, body).status_code, 202);
    wait_idle(entry);
}

// 场景:要编辑的那一轮新建了一个中文名文件、写了待办。
// 期望:restore_files 把新建的文件删掉,待办回到上一轮的列表;
// 不带 restore_files 时文件原样保留。
// 回归:还原文件时把 UTF-8 路径按本地编码解析,中文名文件既不删也不还原。
TEST_F(MessageEditHttp, RestoreFilesUndoesTheRemovedTurnAndTodosFollow) {
    const auto entry = create_session();
    const auto created = path_from_utf8(cwd) / path_from_utf8(std::string(u8"报告.txt"));
    const auto todo_args = [](const char* content) {
        return json{{"todos", json::array({{{"id", "1"}, {"content", content}, {"status", "pending"}}})}}.dump();
    };
    const auto write_args = json{{"file_path", path_to_utf8(created)}, {"content", "draft"}}.dump();

    provider->push_tool_call("TodoWrite", todo_args("plan one"), "todo-1");
    provider->push_text("planned");
    send(entry, "make a plan");
    ASSERT_EQ(entry->sm->current_todos().size(), 1u);

    for (const bool restore : {false, true}) {
        provider->push_tool_call("TodoWrite", todo_args("plan two"), restore ? "todo-3" : "todo-2");
        provider->push_tool_call("file_write", write_args, restore ? "write-2" : "write-1");
        provider->push_text("written");
        const auto target = send(entry, "write the report");
        ASSERT_TRUE(std::filesystem::exists(created));
        ASSERT_EQ(entry->sm->current_todos().at(0).content, "plan two");

        provider->push_text("ok");
        const auto response = edit(entry->id, {{"text", "never mind"},
            {"expected_user_message_id", target}, {"restore_files", restore}});
        ASSERT_EQ(response.status_code, 202) << response.text;
        wait_idle(entry);
        EXPECT_EQ(std::filesystem::exists(created), !restore);
        EXPECT_EQ(json::parse(response.text)["files_changed"].size(), restore ? 1u : 0u);
        ASSERT_EQ(entry->sm->current_todos().size(), 1u);
        EXPECT_EQ(entry->sm->current_todos().at(0).content, "plan one");
        if (!restore) std::filesystem::remove(created);
    }
}

// 场景:那一轮没有文件检查点却要求还原文件。
// 期望:报 FILES_NOT_RESTORED,对话原样保留(不能先删了对话再说文件没还原)。
TEST_F(MessageEditHttp, FailedFileRestoreLeavesTheConversationAlone) {
    const auto entry = create_session();
    ChatMessage user;
    user.role = "user";
    user.uuid = "u-no-checkpoint";
    user.content = "imported question";
    entry->sm->on_message(user);
    const auto before = joined(entry->sm->load_active_messages());
    const auto response = edit(entry->id, {{"text", "edited"},
        {"expected_user_message_id", "u-no-checkpoint"}, {"restore_files", true}});
    EXPECT_EQ(response.status_code, 500);
    EXPECT_EQ(json::parse(response.text)["error"], "FILES_NOT_RESTORED");
    EXPECT_EQ(joined(entry->sm->load_active_messages()), before);
    EXPECT_EQ(provider->turn_count(), 0);
}

// 场景:要编辑的消息之后发生过上下文压缩,内存里的模型历史只剩摘要。
// 期望:按落盘记录重建到这条消息之前,模型看到的是原文而不是含有旧内容的摘要。
TEST_F(MessageEditHttp, CompactionAfterTheMessageIsDroppedWithIt) {
    const auto entry = create_session();
    provider->push_text("reply one");
    provider->push_text("reply two");
    send(entry, "first question");
    const auto target = send(entry, "second question");
    CompactCheckpoint checkpoint;
    checkpoint.trigger = "manual";
    ChatMessage summary;
    summary.role = "user";
    summary.is_compact_summary = true;
    summary.content = "SUMMARY mentions the second question";
    checkpoint.replacement_history = {summary};
    ASSERT_TRUE(entry->sm->append_compact_checkpoint(checkpoint));

    provider->push_text("reply to the edit");
    ASSERT_EQ(edit(entry->id, {{"text", "other question"}, {"expected_user_message_id", target}}).status_code, 202);
    wait_idle(entry);
    const auto request = joined(provider->messages_for_turn(2));
    EXPECT_EQ(request.find("SUMMARY"), std::string::npos) << request;
    EXPECT_EQ(request.find("second question"), std::string::npos) << request;
    EXPECT_NE(request.find("first question"), std::string::npos) << request;
    EXPECT_NE(request.find("reply one"), std::string::npos) << request;
}

// 场景:页面已经加载了一页历史、拿着「更早一页」的游标,随后编辑了最后一条消息。
// 期望:记录文件换成新的一份,旧游标返回 409 让页面重新加载;按文件身份增量读取的
// 索引(会话产物等)据此从头重扫,不会在截断后的文件里接着旧位置读。
TEST_F(MessageEditHttp, RewrittenTranscriptInvalidatesOldCursors) {
    const auto entry = create_session();
    for (const char* text : {"one", "two", "three"}) {
        provider->push_text(std::string("reply ") + text);
        send(entry, text);
    }
    const auto page = cpr::Get(cpr::Url{url("/api/sessions/" + entry->id + "/messages?limit=2")});
    ASSERT_EQ(page.status_code, 200) << page.text;
    const auto before = json::parse(page.text).value("before", std::string{});
    ASSERT_FALSE(before.empty());
    const auto path = SessionStorage::session_path(entry->sm->current_project_dir(), entry->id);
    const auto identity = SessionFileReader(path).identity();

    provider->push_text("edited reply that is much longer than the one that was removed from the transcript");
    ASSERT_EQ(edit(entry->id, {{"text", "3"}, {"expected_user_message_id", last_user_id(entry)}}).status_code, 202);
    wait_idle(entry);
    EXPECT_NE(SessionFileReader(path).identity(), identity);
    const auto stale = cpr::Get(cpr::Url{url("/api/sessions/" + entry->id + "/messages")},
                                cpr::Parameters{{"limit", "2"}, {"before", before}});
    EXPECT_EQ(stale.status_code, 409) << stale.text;
}
