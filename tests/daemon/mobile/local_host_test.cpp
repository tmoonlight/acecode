#ifdef ACECODE_ENABLE_MOBILE_REMOTE
// 局域网手机连接:手机看到的内容与电脑侧栏一致,以及配对、换地址、确认请求这几条链路。
// 会话注册表、网页服务、授权库都是真的,数据目录在临时 HOME 下;模型是脚本化的假模型,
// 不发任何网络请求。
#include "daemon/mobile/lan.hpp"
#include "daemon/mobile/lan_identity.hpp"
#include "daemon/mobile/sessions.hpp"
#include "session/session_storage.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "test_support/agent/stub_provider.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "tool/file_write_tool.hpp"
#include "utils/cwd_hash.hpp"
#include "utils/joining_thread.hpp"
#include "web/server.hpp"
#include "workspace/workspace_registry.hpp"
#include <ace_host/local_pairing.hpp>
#include <ace_mobile/client.hpp>
#include <ace_mobile/transport.hpp>
#include <asio.hpp>
#include <gtest/gtest.h>
#include <chrono>
#include <thread>

namespace acecode::daemon {
namespace {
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
        server = std::make_unique<web::WebServer>(std::move(web_deps));
        database = std::make_unique<Database>(data, Database::Scope::LocalNetwork);
    }
    void TearDown() override {
        server->stop();
        server.reset();
        registry->shutdown_all();
        client.reset();
        registry.reset();
    }
    BridgeServices services() { return {*registry, *client, *server, *database}; }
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

// 触发场景:授权「全部项目」的手机拉会话列表。
// 期望行为:两个项目与「任务」都在,完全访问权限(YOLO)的会话和定时任务也看得到,顺序就是电脑侧栏的
// 顺序;已归档的和子代理的会话电脑上不列,手机也不列。以前 YOLO 会话在手机上整个消失。
TEST_F(MobileLocalHost, CatalogShowsWhatTheDesktopSidebarShows) {
    store(project, "s1");
    store(project, "s2", [](SessionMeta& meta) { meta.permission_mode = "yolo"; });
    store(project, "s3", [](SessionMeta& meta) { meta.archived = true; });
    store(project, "s4", [](SessionMeta& meta) { meta.parent_session_id = "s1"; });
    store(other, "s5", [](SessionMeta& meta) { meta.loop_id = "nightly"; });
    store_task("task1");
    SessionBridge bridge(services(), everything());
    const auto catalog = ask(bridge, {{"type", "list"}});
    EXPECT_TRUE(flag(catalog, "ordered"));
    ASSERT_EQ(catalog.at("workspaces").size(), 3u);
    EXPECT_EQ(text(catalog.at("workspaces").back(), "id"), "tasks");
    const auto& rows = catalog.at("sessions");
    EXPECT_EQ(rows.size(), 4u);
    EXPECT_EQ(text(find(rows, "s2"), "mode"), "yolo");
    EXPECT_FALSE(find(rows, "s1").empty());
    EXPECT_TRUE(flag(find(rows, "s5"), "scheduled"));
    EXPECT_EQ(text(find(rows, "task1"), "workspace"), "tasks");

    // 授权之后才加进电脑的项目,不用重新扫码。
    const auto added = home.workspace_cwd("added");
    workspaces.register_new(projects, added);
    EXPECT_EQ(ask(bridge, {{"type", "list"}}).at("workspaces").size(), 4u);
}

// 触发场景:手机只被授权了一个项目(包括升级前就配对好的旧授权)。
// 期望行为:只看得到、只打得开这个项目的会话;别的项目和「任务」既不列出,指名去打开也被拒绝。
TEST_F(MobileLocalHost, SingleProjectGrantCannotReachAnythingElse) {
    store(project, "s1");
    store(other, "secret");
    store_task("task1");
    SessionBridge bridge(services(), only(project));
    const auto catalog = ask(bridge, {{"type", "list"}});
    ASSERT_EQ(catalog.at("workspaces").size(), 1u);
    ASSERT_EQ(catalog.at("sessions").size(), 1u);
    const auto workspace = text(catalog.at("workspaces").at(0), "id");
    for (const auto& id : {"secret", "task1"}) {
        const auto reply = ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", id}});
        EXPECT_EQ(text(reply, "error"), "denied") << id;
    }
    EXPECT_EQ(text(ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", "tasks"}, {"session", "task1"}}),
                   "error"), "denied");
    EXPECT_EQ(text(ask(bridge, {{"type", "create"}, {"operation", randomId()}, {"workspace", "tasks"}, {"text", "x"}}),
                   "error"), "denied");
}

// 触发场景:公网中继那一套授权(另一个授权库)。
// 期望行为:保持原来较窄的范围,YOLO 与定时任务会话不出现也打不开;这次放开的只有局域网。
TEST_F(MobileLocalHost, RelayGrantStillHidesFullAccessSessions) {
    store(project, "s1");
    store(project, "s2", [](SessionMeta& meta) { meta.permission_mode = "yolo"; });
    store(project, "s3", [](SessionMeta& meta) { meta.loop_id = "nightly"; });
    Database relay(data, Database::Scope::Relay);
    SessionBridge bridge({*registry, *client, *server, relay}, only(project));
    const auto catalog = ask(bridge, {{"type", "list"}});
    ASSERT_EQ(catalog.at("sessions").size(), 1u);
    const auto workspace = text(catalog.at("workspaces").at(0), "id");
    for (const auto& id : {"s2", "s3"}) {
        EXPECT_EQ(text(ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", id}}),
                       "error"), "denied") << id;
    }
}

// 触发场景:手机打开一个 YOLO 的「任务」会话,再把它改成自动模式。
// 期望行为:能打开并收到当前权限;改完电脑上的会话真的变了,新权限再推回手机;不认识的权限名被拒绝。
TEST_F(MobileLocalHost, OpensFullAccessTaskAndChangesItsMode) {
    store_task("task1");
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const Json target = {{"watch", "w"}, {"workspace", "tasks"}, {"session", "task1"}};
    auto request = target;
    request["type"] = "watch";
    ASSERT_EQ(text(ask(bridge, request), "type"), "snapshot");
    const auto mode = [](const Json& frame) { return text(frame, "type") == "mode"; };
    EXPECT_EQ(text(wait(bridge, mode), "mode"), "yolo");
    request["type"] = "permission";
    request["mode"] = "auto";
    EXPECT_TRUE(bridge.handle(request).empty());
    EXPECT_EQ(text(wait(bridge, mode), "mode"), "auto");
    EXPECT_EQ(registry->permission_mode("task1"), PermissionMode::Auto);
    for (const auto& bad : {"plan", "root", ""}) {
        request["mode"] = bad;
        EXPECT_EQ(text(bridge.handle(request).at(0), "type"), "error") << bad;
    }
    EXPECT_EQ(registry->permission_mode("task1"), PermissionMode::Auto);
}

// 触发场景:手机新建会话:不带权限、选了默认权限、在「任务」里建。
// 期望行为:不带权限就是自动模式;选了什么就是什么;「任务」会话有自己的目录,不落进任何项目。
TEST_F(MobileLocalHost, NewSessionsUseThePhoneModeAndDefaultToAuto) {
    SessionBridge bridge(services(), everything());
    const auto catalog = ask(bridge, {{"type", "list"}});
    const auto workspace = digest(project).substr(0, 32);
    const auto create = [&](Json extra) {
        extra.update({{"type", "create"}, {"operation", randomId()}, {"text", "hello"}});
        model->push_text("done");
        const auto reply = ask(bridge, extra);
        EXPECT_EQ(text(reply, "state"), "committed") << reply.dump();
        return registry->acquire(text(reply, "created"));
    };
    const auto plain = create({{"workspace", workspace}});
    ASSERT_TRUE(plain);
    EXPECT_EQ(plain->perm->mode(), PermissionMode::Auto);
    EXPECT_EQ(plain->workspace_hash, compute_cwd_hash(project));
    const auto asking = create({{"workspace", workspace}, {"mode", "default"}});
    ASSERT_TRUE(asking);
    EXPECT_EQ(asking->perm->mode(), PermissionMode::Default);
    const auto task = create({{"workspace", "tasks"}, {"mode", "yolo"}});
    ASSERT_TRUE(task);
    EXPECT_TRUE(task->no_workspace);
    EXPECT_NE(task->cwd, project);
    EXPECT_EQ(task->perm->mode(), PermissionMode::Yolo);
    EXPECT_FALSE(task->perm->is_dangerous());
}

// 触发场景:默认权限的会话里模型要写文件,用户在手机上点「本次允许」。
// 期望行为:手机收到完整的文件名和内容,批准后文件真的写出来。以前这里只显示「请在电脑上处理」,
// 从手机开的任务一改文件就卡住。
TEST_F(MobileLocalHost, FileChangeIsApprovedFromThePhone) {
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const auto file = (std::filesystem::path(project) / "note.txt").string();
    model->push_tool_call("file_write", Json{{"file_path", file}, {"content", "from the phone\n"}}.dump());
    model->push_text("done");
    const auto workspace = digest(project).substr(0, 32);
    const auto created = ask(bridge, {{"type", "create"}, {"operation", randomId()}, {"workspace", workspace},
                                      {"mode", "default"}, {"text", "write a note"}});
    const auto session = text(created, "created");
    auto snapshot = ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", session}});
    Json card;
    for (const auto& row : snapshot.at("pending")) card = row;
    if (card.is_null()) card = wait(bridge, [](const Json& frame) { return text(frame, "kind") == "request"; }).at("item");
    EXPECT_TRUE(flag(card, "safe"));
    EXPECT_EQ(text(card, "style"), "file");
    EXPECT_EQ(text(card, "directory"), file);
    EXPECT_EQ(text(card, "text"), "from the phone\n");
    EXPECT_FALSE(std::filesystem::exists(file));
    const auto reply = ask(bridge, {{"type", "decision"}, {"operation", randomId()}, {"workspace", workspace},
                                    {"session", session}, {"request", text(card, "request")}, {"choice", "allow"}});
    EXPECT_EQ(text(reply, "state"), "accepted");
    wait(bridge, [](const Json& frame) { return text(frame, "kind") == "status" && !flag(frame, "busy"); });
    EXPECT_TRUE(std::filesystem::exists(file));
}

// 手机那一端:真实的 TCP 连接 + 加密通道 + 共用核心,和 iPhone 走同一份 C++ 代码。
class Phone {
public:
    explicit Phone(std::string seed) : link_(seed), stream_(context_) {}
    bool connect(const std::string& ip, int port, const Json& invitation, bool pairing) {
        asio::error_code ec;
        stream_.connect({asio::ip::make_address(ip), static_cast<uint16_t>(port)}, ec);
        if (ec) return false;
        send(link_.connect(text(invitation, "host"), text(invitation, "key")));
        link_.confirm(text(receive(), "packet"));
        auto greeting = hello();
        if (pairing) greeting["invite"] = invitation.at("invite");
        send(link_.send(greeting));
        return true;
    }
    // 收到指定类型的帧为止,期间把核心要求回的请求都发出去。
    Json until(const std::string& type) {
        for (int i = 0; i < 50; ++i) {
            const auto frame = link_.receive(text(receive(), "packet"));
            for (const auto& effect : core.receive(frame)) send(link_.send(effect));
            if (text(frame, "type") == type) return frame;
        }
        throw std::runtime_error("missing " + type);
    }
    void perform(const Json& action) {
        for (const auto& effect : core.action(action)) send(link_.send(effect));
    }
    Client core;
private:
    void send(const Json& frame) {
        const auto body = frame.dump();
        const auto length = htonl(static_cast<uint32_t>(body.size()));
        asio::write(stream_, asio::buffer(&length, sizeof(length)));
        asio::write(stream_, asio::buffer(body));
    }
    Json receive() {
        uint32_t length = 0;
        asio::read(stream_, asio::buffer(&length, sizeof(length)));
        std::string body(ntohl(length), '\0');
        asio::read(stream_, asio::buffer(body));
        return Json::parse(body);
    }
    PhoneTransport link_;
    asio::io_context context_;
    asio::ip::tcp::socket stream_;
};

// 触发场景:电脑上点开配对(全部项目)→ 手机扫码连上 → 断开后用同一身份重连 → 电脑撤销授权。
// 期望行为:一次扫码就能看到会话;欢迎帧带电脑名称和两种地址(当前 IP、名字.local),电脑换 IP 后
// 手机才找得回来;重连不用再扫码;撤销后当场断开。
TEST_F(MobileLocalHost, PairsReconnectsAndRevokesOverTheRealNetwork) {
    const auto network = lan_network();
    if (!network) GTEST_SKIP() << "This machine has no private network";
    store_task("task1");
    LocalPairing local(*database);
    const auto id = randomId();
    ASSERT_EQ(text(local.begin(id, true, now()), "state"), "opening");
    JoiningThread host([this](StopToken stop) { serve_local_phones(stop, *registry, *client, *server, data); });
    Json status;
    for (int i = 0; i < 100 && text(status, "state") != "qr"; ++i) {
        std::this_thread::sleep_for(50ms);
        status = local.status(id, {}, now());
    }
    ASSERT_EQ(text(status, "state"), "qr") << status.dump();
    const auto invitation = status.at("invitation");
    EXPECT_EQ(text(invitation, "name"), computer_name());
    const auto port = database->get("config").at("port").get<int>();
    const auto seed = Identity::generate();
    {
        Phone phone(seed);
        ASSERT_TRUE(phone.connect(network->ip.to_string(), port, invitation, true));
        phone.until("catalog");
        EXPECT_EQ(phone.core.view().at("sessions").size(), 1u);
        const auto& address = phone.core.view().at("computer");
        EXPECT_EQ(text(address, "name"), computer_name());
        EXPECT_EQ(address.at("endpoints").size(), lan_host_name().empty() ? 1u : 2u);
        EXPECT_EQ(address.at("endpoints").at(0), invitation.at("relay"));
        phone.perform({{"type", "watch"}, {"watch", "w"}, {"workspace", "tasks"}, {"session", "task1"}});
        phone.until("mode");
        EXPECT_EQ(text(phone.core.view(), "mode"), "yolo");
        EXPECT_TRUE(flag(phone.core.view(), "ready"));
    }
    ASSERT_EQ(text(local.status(id, {}, now()), "state"), "paired");
    ASSERT_TRUE(flag(local.devices().at(0), "everything"));
    // 用过的二维码再被别的手机扫到:连得上端口,但拿不到欢迎帧。
    Phone stranger(Identity::generate());
    ASSERT_TRUE(stranger.connect(network->ip.to_string(), port, invitation, true));
    EXPECT_ANY_THROW(stranger.until("welcome"));
    EXPECT_FALSE(flag(stranger.core.view(), "online"));
    ASSERT_EQ(local.devices().size(), 1u);
    Phone again(seed);
    ASSERT_TRUE(again.connect(network->ip.to_string(), port, invitation, false));
    again.until("catalog");
    EXPECT_TRUE(local.revoke(text(local.devices().at(0), "ref")));
    EXPECT_EQ(text(again.until("error"), "error"), "revoked");
    EXPECT_FALSE(flag(again.core.view(), "online"));
    // 没有已授权的手机了,电脑不再开着这个端口。
    asio::io_context context;
    bool closed = false;
    for (int i = 0; i < 40 && !closed; ++i) {
        std::this_thread::sleep_for(50ms);
        asio::error_code ec;
        asio::ip::tcp::socket(context).connect({network->ip, static_cast<uint16_t>(port)}, ec);
        closed = bool(ec);
    }
    EXPECT_TRUE(closed);
}
} // namespace
} // namespace acecode::daemon
#endif
