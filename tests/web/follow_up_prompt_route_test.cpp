#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <asio.hpp>
#include <gtest/gtest.h>
#include <httplib.h>
#include <cpr/cpr.h>

#include "web/server.hpp"
#include "desktop/daemon_supervisor.hpp"
#include "session_host/follow_up_prompt.hpp"
#include "session_host/follow_up_prompt_service.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "session/session_storage.hpp"
#include "session/turn_timing.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "utils/joining_thread.hpp"

using namespace acecode;
using nlohmann::json;
using namespace std::chrono_literals;
namespace {
// 主回合用的假模型:直接回一句话结束回合(预测走 fixture 里的假 HTTP 模型)。
class ReplyProvider final : public LlmProvider {
public:
    ChatResponse chat(const std::vector<ChatMessage>&, const std::vector<ToolDef>&) override {
        ChatResponse response;
        response.content = "Implemented. Tests remain.";
        response.finish_reason = "stop";
        return response;
    }
    void chat_stream(const std::vector<ChatMessage>&, const std::vector<ToolDef>&,
                     const StreamCallback& callback, std::atomic<bool>* = nullptr) override {
        StreamEvent delta;
        delta.type = StreamEventType::Delta;
        delta.content = "Implemented. Tests remain.";
        callback(delta);
        StreamEvent done;
        done.type = StreamEventType::Done;
        done.finish_reason = "stop";
        callback(done);
    }
    std::string name() const override { return "reply-stub"; }
    bool is_authenticated() override { return true; }
    std::string model() const override { return "reply-stub"; }
    void set_model(const std::string&) override {}
};

class FollowUpPromptHttp : public testing::Test {
protected:
    acecode_test::MemoryTestHome home{"follow-up-http"};
    std::string cwd = home.workspace_cwd("main");
    AppConfig config;
    ToolExecutor tools;
    std::unique_ptr<SessionRegistry> registry;
    std::unique_ptr<LocalSessionClient> client;
    std::unique_ptr<web::WebServer> server;
    httplib::Server model;
    json model_request;
    std::atomic<int> model_calls{0};
    std::atomic<bool> model_held{false}; // 置位时模型一直不回,模拟预测还没写完
    JoiningThread model_worker;
    JoiningThread worker;

    void SetUp() override {
        model.Post("/v1/chat/completions", [this](const httplib::Request& req, httplib::Response& res) {
            model_request = json::parse(req.body);
            ++model_calls;
            while (model_held.load()) std::this_thread::sleep_for(5ms);
            const json message = {{"role", "assistant"}, {"content", R"({"prompt":"Run the parser tests."})"}};
            const json choices = json::array({{{"index", 0}, {"finish_reason", "stop"}, {"message", message}}});
            res.set_content(json{{"id", "follow-up"}, {"object", "chat.completion"},
                {"choices", choices}}.dump(), "application/json");
        });
        const auto port = model.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        model_worker = JoiningThread([this] { model.listen_after_bind(); });
        ModelProfile profile;
        profile.name = "suggestion"; profile.provider = "openai"; profile.model = "test-model";
        profile.base_url = "http://127.0.0.1:" + std::to_string(port) + "/v1";
        profile.api_key = "fixture-only";
        config.saved_models = {profile};
        config.summary_generation.model_name = profile.name;
        config.default_model_name = profile.name;
        config.session_title.enabled = false; // 标题生成也会打到假模型,这里只数预测
        config.ui.locale = "en-US";
        config.web.bind = "127.0.0.1";
        config.web.port = desktop::pick_free_loopback_port();
        SessionRegistryDeps sessions;
        sessions.cwd = cwd; sessions.tools = &tools; sessions.config = &config;
        registry = std::make_unique<SessionRegistry>(std::move(sessions));
        client = std::make_unique<LocalSessionClient>(*registry);
        web::WebServerDeps deps;
        deps.web_cfg = &config.web; deps.app_config = &config; deps.cwd = cwd;
        deps.config_path = (home.root() / "config.json").string();
        deps.sync_model_reasoning = false; deps.token = "follow-up-fixture";
        deps.session_client = client.get(); deps.session_registry = registry.get();
        server = std::make_unique<web::WebServer>(std::move(deps));
        worker = JoiningThread([this] { server->run(); });
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (cpr::Get(cpr::Url{url("/api/health")}, cpr::Timeout{200}).status_code == 200) return;
            std::this_thread::sleep_for(10ms);
        }
        FAIL() << "follow-up fixture did not start";
    }
    void TearDown() override {
        if (server) server->stop();
        worker.join();
        model_held = false;
        model.stop(); model_worker.join();
        server.reset(); client.reset(); registry.reset();
    }
    std::string url(const std::string& path) const {
        return "http://127.0.0.1:" + std::to_string(config.web.port) + path;
    }
    std::string transcript(const std::string& id) {
        const auto entry = registry->acquire(id);
        return SessionStorage::session_path(entry->sm->current_project_dir(), id);
    }
    // 只写记录、不跑回合:相当于以前完成、现在点开的历史会话。
    std::string historical() {
        SessionOptions options; options.cwd = cwd;
        const auto id = registry->create(options);
        const auto entry = registry->acquire(id);
        ChatMessage user; user.role = "user"; user.uuid = "u1"; user.content = "Implement the parser";
        entry->sm->on_message(user);
        ChatMessage assistant; assistant.role = "assistant"; assistant.content = "Implemented. Tests remain.";
        entry->sm->on_message(assistant);
        entry->sm->on_message(make_turn_timing_message({"u1", 100, 200, 100, "completed"}, ""));
        return id;
    }
    // 真正跑一个回合,返回它的回合标识。
    std::string run_turn(std::string& id, SessionOptions options = {}) {
        options.cwd = cwd;
        id = registry->create(options);
        const auto entry = registry->acquire(id);
        const auto state = entry->model_binding->state_snapshot();
        entry->model_binding->install_runtime_snapshot(
            std::make_shared<ReplyProvider>(), state, entry->model_binding->applied_revision());
        EXPECT_TRUE(client->send_input(id, "Implement the parser"));
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (!entry->loop->is_busy()) {
                if (const auto context = read_follow_up_context(transcript(id))) return context->completion_key;
            }
            std::this_thread::sleep_for(10ms);
        }
        ADD_FAILURE() << "turn did not complete";
        return {};
    }
    cpr::Response suggest(const std::string& id, json body) {
        return cpr::Post(cpr::Url{url("/api/sessions/" + id + "/follow-up-prompt")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()}, cpr::Timeout{30000});
    }
};
}

// 场景:网页里发消息,回合正常结束;前端随后来取预测,之后又多次打开这个会话。
// 期望:回合结束时调一次模型(不带工具)生成并存盘;取预测与再次打开都只读存盘结果,
// 模型总共只被调用一次;会话记录不因生成预测而多出消息。
// 回归:原来每次打开会话都会请求模型重新生成预测。
TEST_F(FollowUpPromptHttp, GeneratedOnceAtTurnEndAndReopeningReadsStoredPrompt) {
    std::string id;
    const auto key = run_turn(id);
    ASSERT_FALSE(key.empty());
    const auto before = registry->acquire(id)->sm->load_active_messages().size();
    const auto first = suggest(id, {{"completion_key", key}});
    ASSERT_EQ(first.status_code, 200) << first.text;
    EXPECT_EQ(json::parse(first.text)["prompt"], "Run the parser tests.");
    EXPECT_EQ(model_calls.load(), 1);
    EXPECT_TRUE(!model_request.contains("tools") || model_request["tools"].empty());
    for (int reopen = 0; reopen < 3; ++reopen) {
        const auto again = suggest(id, {{"completion_key", key}});
        ASSERT_EQ(again.status_code, 200) << again.text;
        EXPECT_EQ(json::parse(again.text)["prompt"], "Run the parser tests.");
    }
    EXPECT_EQ(model_calls.load(), 1);
    EXPECT_EQ(FollowUpPromptStore(follow_up_prompt_store_path()).find(id, key), "Run the parser tests.");
    EXPECT_EQ(registry->acquire(id)->sm->load_active_messages().size(), before);
}

// 场景:回合刚结束、预测还在写,手机连接模块带 wait=false 来看一眼;写完后网页照常来取。
// 期望:wait=false 立刻返回空预测、不占住调用方的线程;不带 wait 的请求仍等到写完拿到结果。
// 阈值:默认最多等 20 秒,立刻返回以 5 秒为界,给慢机器留余量。
TEST_F(FollowUpPromptHttp, NoWaitReturnsAtOnceWhileStillGenerating) {
    model_held = true;
    std::string id;
    const auto key = run_turn(id);
    ASSERT_FALSE(key.empty());
    const auto asked = std::chrono::steady_clock::now();
    const auto peek = suggest(id, {{"completion_key", key}, {"wait", false}});
    EXPECT_LT(std::chrono::steady_clock::now() - asked, 5s);
    ASSERT_EQ(peek.status_code, 200) << peek.text;
    EXPECT_EQ(json::parse(peek.text)["prompt"], "");
    model_held = false;
    const auto waited = suggest(id, {{"completion_key", key}});
    EXPECT_EQ(json::parse(waited.text)["prompt"], "Run the parser tests.");
    EXPECT_EQ(model_calls.load(), 1);
}

// 场景:点开一个以前完成、当时没生成过预测的历史会话。
// 期望:返回空预测,不调用任何模型。
TEST_F(FollowUpPromptHttp, OpeningHistoricalSessionNeverCallsModel) {
    const auto id = historical();
    const auto response = suggest(id, {{"completion_key", "u1:200"}});
    ASSERT_EQ(response.status_code, 200) << response.text;
    EXPECT_EQ(json::parse(response.text)["prompt"], "");
    EXPECT_EQ(model_calls.load(), 0);
}

TEST_F(FollowUpPromptHttp, RejectsInvalidAndMissingRequests) {
    EXPECT_EQ(suggest("missing", {{"completion_key", "u1:200"}}).status_code, 404);
    const auto id = historical();
    EXPECT_EQ(suggest(id, {{"completion_key", 42}}).status_code, 400);
    EXPECT_EQ(suggest(id, {{"completion_key", ""}}).status_code, 400);
    const auto denied = cpr::Post(cpr::Url{url("/api/sessions/" + id + "/follow-up-prompt")},
        cpr::Header{{"Origin", "https://untrusted.invalid"}}, cpr::Body{R"({"completion_key":"u1:200"})"});
    EXPECT_NE(denied.status_code, 200);
    EXPECT_EQ(model_calls.load(), 0);
}

// 场景:用户在 设置 > 常规 > 输入框 关掉「显示预测消息」后跑完一个回合,旧标签页仍来取预测。
// 期望:回合结束不生成,接口返回空预测,不调用任何模型(关掉就不花模型额度)。
TEST_F(FollowUpPromptHttp, DisabledPreferenceNeverCallsModel) {
    config.web_ui.follow_up_prompts = false;
    std::string id;
    const auto key = run_turn(id);
    ASSERT_FALSE(key.empty());
    const auto off = suggest(id, {{"completion_key", key}});
    ASSERT_EQ(off.status_code, 200) << off.text;
    EXPECT_EQ(json::parse(off.text)["prompt"], "");
    EXPECT_EQ(model_calls.load(), 0);
}

// 场景:子代理会话、定时任务(LOOP)会话的回合正常结束。
// 期望:不生成预测、不调用模型 —— 这两类会话没有人在网页输入框前等下一句。
// 回归:如果门漏了,每个子代理回合、每次定时任务运行都会多花一次模型调用。
TEST_F(FollowUpPromptHttp, SubagentAndScheduledTaskTurnsAreNotPredicted) {
    SessionOptions parent_options; parent_options.cwd = cwd;
    const auto parent = registry->create(parent_options);
    SessionOptions child;
    child.parent_session_id = parent;
    child.subagent_depth = 1;
    std::string child_id;
    ASSERT_FALSE(run_turn(child_id, child).empty());
    SessionOptions scheduled;
    scheduled.loop_execution = true;
    scheduled.loop_id = "loop-follow-up";
    scheduled.loop_run_id = "run-follow-up";
    std::string loop_id;
    const auto loop_key = run_turn(loop_id, scheduled);
    ASSERT_FALSE(loop_key.empty());
    const auto response = suggest(loop_id, {{"completion_key", loop_key}});
    ASSERT_EQ(response.status_code, 200) << response.text;
    EXPECT_EQ(json::parse(response.text)["prompt"], "");
    EXPECT_EQ(model_calls.load(), 0);
}
