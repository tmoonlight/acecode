// 覆盖「让 AI 改」用哪个模型:POST /api/slides/edit-suggestion 与 /api/documents/edit-suggestion。
// 一旦回归:
//   - 会话用的是登录账号的模型,「让 AI 改」却悄悄发给了 config.json 里的第一个模型
//     (扣错账户;那个账户没余额时直接 403,而同一个会话里聊天是好的)
//   - 找不到会话时换一个模型照发,用户看不出请求去了哪里
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <asio.hpp>
#include <gtest/gtest.h>
#include <httplib.h>
#include <cpr/cpr.h>

#include "config/saved_models_revision.hpp"
#include "desktop/daemon_supervisor.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_model_resolution.hpp"
#include "session_host/session_registry.hpp"
#include "session_host/edit_suggestion.hpp"
#include "test_support/agent/stub_provider.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "utils/joining_thread.hpp"
#include "web/server.hpp"

#include <mutex>

using namespace acecode;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

constexpr const char* kAccountModel = "(acecode:1) account-model";

class SlideEditHttp : public testing::Test {
protected:
    acecode_test::MemoryTestHome home{"slide-edit-http"};
    std::string cwd = home.workspace_cwd("main");
    AppConfig config;
    ToolExecutor tools;
    std::unique_ptr<SessionRegistry> registry;
    std::unique_ptr<LocalSessionClient> client;
    std::unique_ptr<web::WebServer> server;
    httplib::Server models;       // 两个自己配置的模型都指到这里,按请求里的 model 区分
    std::mutex called_mu;
    std::vector<std::string> called;
    JoiningThread models_worker;
    JoiningThread worker;

    void SetUp() override {
        models.Post("/v1/chat/completions", [this](const httplib::Request& req, httplib::Response& res) {
            const auto name = json::parse(req.body).value("model", "");
            {
                std::lock_guard<std::mutex> lock(called_mu);
                called.push_back(name);
            }
            const json message = {{"role", "assistant"}, {"content", "answer from " + name}};
            res.set_content(json{{"id", "slide"}, {"object", "chat.completion"},
                {"choices", json::array({{{"index", 0}, {"finish_reason", "stop"}, {"message", message}}})}}.dump(),
                "application/json");
        });
        const auto port = models.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        models_worker = JoiningThread([this] { models.listen_after_bind(); });
        for (const char* name : {"first-model", "second-model"}) {
            ModelProfile profile;
            profile.name = profile.model = name;
            profile.provider = "openai";
            profile.base_url = "http://127.0.0.1:" + std::to_string(port) + "/v1";
            profile.api_key = "fixture-only";
            config.saved_models.push_back(profile);
        }
        publish_desktop_catalog(config, account_catalog());
        config.session_title.enabled = false;
        config.web_ui.follow_up_prompts = false;
        config.web.bind = "127.0.0.1";
        config.web.port = desktop::pick_free_loopback_port();
        SessionRegistryDeps sessions;
        sessions.cwd = cwd;
        sessions.tools = &tools;
        sessions.config = &config;
        registry = std::make_unique<SessionRegistry>(std::move(sessions));
        client = std::make_unique<LocalSessionClient>(*registry);
        web::WebServerDeps deps;
        deps.web_cfg = &config.web;
        deps.app_config = &config;
        deps.cwd = cwd;
        deps.config_path = (home.root() / "config.json").string();
        deps.sync_model_reasoning = false;
        deps.token = "slide-edit-fixture";
        deps.session_client = client.get();
        deps.session_registry = registry.get();
        server = std::make_unique<web::WebServer>(std::move(deps));
        worker = JoiningThread([server = server.get()] { server->run(); });
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (cpr::Get(cpr::Url{url("/api/health")}, cpr::Timeout{200}).status_code == 200) return;
            std::this_thread::sleep_for(10ms);
        }
        FAIL() << "slide edit fixture did not start";
    }

    void TearDown() override {
        if (server) server->stop();
        worker.join();
        models.stop();
        models_worker.join();
        server.reset();
        client.reset();
        registry.reset();
    }

    static std::shared_ptr<const DesktopCatalog> account_catalog() {
        ModelProfile profile;
        profile.name = kAccountModel;
        profile.provider = "openai";
        profile.model = "account-model";
        profile.base_url = DesktopCatalog::endpoint;
        profile.api_protocol = "responses";
        auto catalog = std::make_shared<DesktopCatalog>();
        catalog->profiles = {profile};
        catalog->access_token = [](const std::string&) { return DesktopAccessToken{}; };
        return catalog;
    }

    std::string url(const std::string& path) const {
        return "http://127.0.0.1:" + std::to_string(config.web.port) + path;
    }

    std::shared_ptr<SessionEntry> create_session(const std::string& model) {
        SessionOptions options;
        options.cwd = cwd;
        options.model_name = model;
        return registry->acquire(registry->create(options));
    }

    cpr::Response ask(const std::string& session_id) {
        json body{{"slide", {{"shapes", json::array()}}}, {"selected", json::array()}, {"request", "make it red"}};
        if (!session_id.empty()) body["session_id"] = session_id;
        return cpr::Post(cpr::Url{url("/api/slides/edit-suggestion")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()}, cpr::Timeout{20000});
    }

    cpr::Response ask_document(const std::string& session_id, const json& kind) {
        json body{{"kind", kind}, {"content", {{"paragraphs", json::array()}}}, {"request", "shorten it"}};
        if (!session_id.empty()) body["session_id"] = session_id;
        return cpr::Post(cpr::Url{url("/api/documents/edit-suggestion")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()}, cpr::Timeout{20000});
    }

    std::vector<std::string> called_models() {
        std::lock_guard<std::mutex> lock(called_mu);
        return called;
    }
};

// 触发场景:用户登录了账号,会话选的是账号模型(不在 config.json 的模型列表里),
//           在幻灯片里点「让 AI 改」。
// 期望行为:请求由这个会话正在用的模型回答,自己配置的模型一个都不调。
// 回归:以前只在 config.json 的列表里按名字找,找不到就用列表里的第一个。用户的第一个
//       模型是另一家没余额的服务,于是「让 AI 改」报 403,同一会话里聊天却正常。
TEST_F(SlideEditHttp, AccountModelSessionAsksItsOwnModel) {
    const auto entry = create_session(kAccountModel);
    ASSERT_TRUE(entry);
    const auto state = entry->model_binding->state_snapshot();
    ASSERT_EQ(state.name, kAccountModel);
    // 账号地址是写死的正式服务,这里换成假模型,测试不会发出外网请求。
    auto provider = std::make_shared<acecode_test::StubLlmProvider>();
    provider->set_compaction_summary("answer from the account"); // 假模型的非流式应答
    entry->model_binding->install_runtime_snapshot(provider, state, entry->model_binding->applied_revision());

    const auto response = ask(entry->id);
    EXPECT_EQ(response.status_code, 200) << response.text;
    EXPECT_EQ(json::parse(response.text).value("text", ""), "answer from the account");
    EXPECT_EQ(provider->compaction_calls(), 1);
    EXPECT_EQ(called_models(), std::vector<std::string>{});
}

// 触发场景:会话选的是自己配置的第二个模型。
// 期望行为:只调第二个,不调排在前面的默认模型。
TEST_F(SlideEditHttp, ConfiguredModelSessionAsksThatModel) {
    const auto entry = create_session("second-model");
    ASSERT_TRUE(entry);
    const auto response = ask(entry->id);
    EXPECT_EQ(response.status_code, 200) << response.text;
    EXPECT_EQ(called_models(), std::vector<std::string>{"second-model"});
}

// 触发场景:请求带的会话在 daemon 里不存在(例如刚在别处删掉)。
// 期望行为:回 404,不拿别的模型顶替。
// 回归:以前当作没带会话处理,悄悄用默认模型。
TEST_F(SlideEditHttp, UnknownSessionIsAnErrorInsteadOfAnotherModel) {
    const auto response = ask("no-such-session");
    EXPECT_EQ(response.status_code, 404) << response.text;
    EXPECT_TRUE(called_models().empty());
}

// 触发场景:没有会话时用「让 AI 改」。
// 期望行为:用默认模型;没设默认时是列表里的第一个。
TEST_F(SlideEditHttp, WithoutSessionAsksTheDefaultModel) {
    const auto response = ask("");
    EXPECT_EQ(response.status_code, 200) << response.text;
    EXPECT_EQ(called_models(), std::vector<std::string>{"first-model"});
}

// 触发场景:只登录了账号、没有自己配置过模型,又没有会话。
// 期望行为:默认模型是账号里的第一个,而不是「没有配置模型」。只看选中了谁,不发请求。
TEST_F(SlideEditHttp, DefaultModelCanComeFromTheAccount) {
    AppConfig account_only;
    publish_desktop_catalog(account_only, account_catalog());
    const auto provider = default_edit_provider(
        *session_model_detail::config_with_account_models(account_only));
    ASSERT_TRUE(provider);
    EXPECT_EQ(provider->model(), "account-model");
}

// 触发场景:在 Word 和 Excel 里点「让 AI 改」,会话选的是第二个模型;再换成不存在的会话、
//           不认识的文件种类各问一次。
// 期望行为:与幻灯片同一条规则:只调会话自己的模型,会话找不到回 404,种类不对回 400,都不调别的模型。
// 回归:幻灯片改好了而 Word / Excel 仍按名字在 config.json 里找,会悄悄扣到另一个账户上。
TEST_F(SlideEditHttp, WordAndExcelFollowTheSameRule) {
    const auto entry = create_session("second-model");
    ASSERT_TRUE(entry);
    for (const char* kind : {"word", "spreadsheet"}) {
        const auto response = ask_document(entry->id, kind);
        EXPECT_EQ(response.status_code, 200) << response.text;
    }
    EXPECT_EQ(ask_document("no-such-session", "word").status_code, 404);
    EXPECT_EQ(ask_document(entry->id, "pdf").status_code, 400);
    EXPECT_EQ(ask_document(entry->id, 7).status_code, 400);
    EXPECT_EQ(called_models(), (std::vector<std::string>{"second-model", "second-model"}));
}

} // namespace
