#pragma once
#ifdef ACECODE_ENABLE_MOBILE_REMOTE
// 手机连接模块的公共夹具:会话注册表、网页服务、授权库都是真的,数据目录在临时 HOME 下;
// 模型是脚本化的假模型,不发任何网络请求。
#include "daemon/mobile/sessions.hpp"
#include "experts/expert_registry.hpp"
#include "session/session_storage.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "test_support/agent/stub_provider.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "tool/file_write_tool.hpp"
#include "utils/joining_thread.hpp"
#include "web/server.hpp"
#include "workspace/workspace_registry.hpp"
#include <gtest/gtest.h>
#include <chrono>
#include <thread>

namespace acecode::daemon {
using namespace ace::mobile;
using namespace std::chrono_literals;

class MobileLocalHost : public testing::Test {
protected:
    acecode_test::MemoryTestHome home{"mobile-host"};
    std::string project = home.workspace_cwd("project");
    std::string other = home.workspace_cwd("other");
    std::string data = (home.root() / ".acecode").string();
    std::string projects = (home.root() / ".acecode" / "projects").string();
    std::string cache = (home.root() / "no-workspace").string();
    AppConfig config;
    ToolExecutor tools;
    std::shared_ptr<acecode_test::StubLlmProvider> model = std::make_shared<acecode_test::StubLlmProvider>();
    desktop::WorkspaceRegistry workspaces;
    std::unique_ptr<SessionRegistry> registry;
    std::unique_ptr<LocalSessionClient> client;
    std::unique_ptr<web::WebServer> server;
    std::unique_ptr<Database> database;
    ExpertRegistry experts{home.root() / "experts"};
    MobileJobs jobs;
    JoiningThread listening;
    // 需要模型配置或专家的用例在这里补。
    virtual void configure(SessionRegistryDeps&) {}

    void SetUp() override {
        workspaces.register_new(projects, project);
        workspaces.register_new(projects, other);
        tools.register_tool(create_file_write_tool());
        SessionRegistryDeps deps;
        deps.cwd = project;
        deps.tools = &tools;
        // 不给 config:会话直接用下面这个假模型,不去解析模型配置。
        deps.provider_accessor = [provider = model] { return provider; };
        deps.no_workspace_cache_root = cache;
        config.web.port = 0;
        configure(deps);
        registry = std::make_unique<SessionRegistry>(std::move(deps));
        client = std::make_unique<LocalSessionClient>(*registry);
        web::WebServerDeps web_deps;
        web_deps.web_cfg = &config.web;
        web_deps.app_config = &config;
        web_deps.cwd = project;
        web_deps.config_path = (home.root() / "config.json").string();
        web_deps.sync_model_reasoning = false;
        web_deps.projects_dir = projects;
        web_deps.no_workspace_cache_root = cache;
        web_deps.workspace_registry = &workspaces;
        web_deps.session_client = client.get();
        web_deps.session_registry = registry.get();
        web_deps.expert_registry = &experts;
        server = std::make_unique<web::WebServer>(std::move(web_deps));
        // 手机发消息走网页那批接口,它们要等服务跑起来才能调用。
        listening = JoiningThread([web = server.get()] { web->run(); });
        ASSERT_TRUE(server->local_request("GET", "/api/health").status);
        database = std::make_unique<Database>(data, Database::Scope::LocalNetwork);
    }
    void TearDown() override {
        server->stop();
        listening.join();
        server.reset();
        registry->shutdown_all();
        client.reset();
        registry.reset();
    }
    BridgeServices services() { return {*registry, *client, *server, *database, jobs}; }
    // 手机问一次「侧栏菜单 / 侧面板」类的问题,等到答复为止(有的当场答,有的过一会儿答)。
    static Json inquire(SessionBridge& bridge, Json request) {
        static int serial = 0;
        const auto id = digest("ask" + std::to_string(++serial)).substr(0, 32);
        request.update({{"type", "ask"}, {"id", id}});
        const auto mine = [&](const Json& frame) { return text(frame, "type") == "reply" && text(frame, "id") == id; };
        for (const auto& frame : bridge.handle(request)) if (mine(frame)) return frame;
        return wait(bridge, mine);
    }
    static Json everything() { return {{"projects", Json::object()}, {"everything", true}, {"grant", "device"}}; }
    Json only(const std::string& cwd) const {
        return {{"projects", {{digest(cwd).substr(0, 32), cwd}}}, {"grant", "device"}};
    }
    void store(const std::string& cwd, const std::string& id, const std::function<void(SessionMeta&)>& change = {}) {
        SessionMeta meta;
        meta.id = id; meta.cwd = cwd; meta.title = id; meta.created_at = id; meta.updated_at = id;
        if (change) change(meta);
        const auto directory = SessionStorage::get_project_dir(cwd);
        std::filesystem::create_directories(directory);
        ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory, id), meta));
    }
    std::string store_task(const std::string& id, const std::string& mode = "yolo") {
        const auto cwd = (std::filesystem::path(cache) / id).string();
        std::filesystem::create_directories(cwd);
        store(cwd, id, [&](SessionMeta& meta) { meta.no_workspace = true; meta.permission_mode = mode; });
        return cwd;
    }
    static Json find(const Json& rows, const std::string& id) {
        for (const auto& row : rows) if (text(row, "id") == id) return row;
        return {};
    }
    static Json ask(SessionBridge& bridge, const Json& request) { return bridge.handle(request).at(0); }
    // 一段文件内容。旧手机看到的 base64 由路由层转换,会话桥只收发原样的字节。
    static Json bytes(const std::string& data) { return Json::binary({data.begin(), data.end()}); }
    static std::string contents(const Json& piece) {
        if (!piece.contains("data") || !piece.at("data").is_binary()) return {};
        const auto& data = piece.at("data").get_binary();
        return {data.begin(), data.end()};
    }
    // 等一帧满足条件的推送;5 秒等不到算失败。
    static Json wait(SessionBridge& bridge, const std::function<bool(const Json&)>& wanted) {
        std::string seen;
        for (int i = 0; i < 500; ++i) {
            for (const auto& frame : bridge.poll()) {
                seen += frame.dump().substr(0, 3000) + "\n";
                const auto frames = text(frame, "type") == "batch" ? frame.at("frames") : Json::array({frame});
                for (const auto& item : frames) if (wanted(item)) return item;
            }
            std::this_thread::sleep_for(10ms);
        }
        ADD_FAILURE() << "expected frame never arrived, received:\n" << seen;
        return Json::object();
    }
};
} // namespace acecode::daemon
#endif
