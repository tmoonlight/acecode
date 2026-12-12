#include <gtest/gtest.h>

#include "channels/core/host.hpp"
#include "test_support/channels/core_fakes.hpp"
#include "test_support/im/fake_qq_server.hpp"

#include <filesystem>
#include <fstream>
#include <memory>

// channels/core/host + platform_runtime:平台宿主的生命周期。传输层用假实现(由工厂注入),
// QQ 扫码流程对接本机假门户;两个宿主在同一临时目录里争用归属锁。

namespace acecode::channels::core {
namespace {

using test::FakeSessions;
using test::FakeTransport;
using test::message;
using test::private_address;
using test::wait_until;

constexpr const char* kSecretB64 = "ZGVmZ2hpamtsbW5vOWrzEhyaIrNNBzyavxFHGfpv4JwMQcJAlM16v321wbiQ0njyP4fhqnk=";

std::string fixed_key() {
    std::string key;
    for (int i = 0; i < 32; ++i) key.push_back(static_cast<char>(i));
    return key;
}

class ChannelHostTest : public ::testing::Test {
protected:
    void SetUp() override {
        home_dir = channels::test::temporary("host");
        std::filesystem::create_directories(home_dir);
        home = std::make_unique<channels::test::Home>(home_dir);
        root = home_dir / "channels";
    }
    void TearDown() override {
        home.reset();
        std::error_code ec;
        std::filesystem::remove_all(home_dir, ec);
    }

    HostServices services(std::int64_t pid = 1111) {
        HostServices s;
        s.conversation.sessions = &sessions;
        s.conversation.pending_permissions = [](const std::string&) { return std::vector<nlohmann::json>{}; };
        s.conversation.session_cwd = [this](const std::string& id) {
            std::lock_guard<std::mutex> lock(sessions.mu);
            return sessions.sessions[id].cwd;
        };
        s.conversation.catalog = [this](const std::optional<std::string>&) { return sessions.catalog(); };
        s.conversation.resume_target = [this](const rc::RcSessionTarget& target) {
            return sessions.resume_session(target.session_id, {});
        };
        s.broadcast = [this](const std::string& type, const nlohmann::json& payload) {
            std::lock_guard<std::mutex> lock(mu);
            events.emplace_back(type, payload);
        };
        s.current_pid = [pid] { return pid; };
        s.standby_retry = std::chrono::milliseconds(30);
        s.make_transport = [this](const std::string& platform, const PlatformConfig& config, ChannelStore&) {
            im::Capabilities caps;
            caps.batch_turn_output = platform == "qq";
            auto transport = std::make_shared<FakeTransport>(platform, caps);
            transport->account = platform == "qq" ? config.credentials.value("app_id", std::string{}) : "100";
            if (platform == "telegram") transport->extra = {{"username", "ace_bot"}};
            std::lock_guard<std::mutex> lock(mu);
            made.push_back(transport);
            return transport;
        };
        s.validate_credentials = [this](const std::string&, const nlohmann::json& credentials, std::string* error) {
            std::lock_guard<std::mutex> lock(mu);
            validated.push_back(credentials);
            if (reject_credentials) {
                *error = "凭据无效";
                return nlohmann::json(nullptr);
            }
            return credentials;
        };
        s.bind.portal_base = qq.base();
        s.bind.connect_base = "https://q.qq.com";
        s.bind.use_proxy = false;
        s.bind.poll_interval = std::chrono::milliseconds(20);
        s.bind.total_timeout = std::chrono::seconds(5);
        s.bind.key_provider = fixed_key;
        return s;
    }

    std::shared_ptr<FakeTransport> latest(const std::string& platform) {
        std::lock_guard<std::mutex> lock(mu);
        for (auto it = made.rbegin(); it != made.rend(); ++it)
            if ((*it)->platform() == platform) return *it;
        return nullptr;
    }
    std::size_t made_count() {
        std::lock_guard<std::mutex> lock(mu);
        return made.size();
    }
    std::vector<nlohmann::json> events_of(const std::string& type) {
        std::lock_guard<std::mutex> lock(mu);
        std::vector<nlohmann::json> out;
        for (const auto& [name, payload] : events)
            if (name == type) out.push_back(payload);
        return out;
    }
    static nlohmann::json platform_of(const ChannelHost& host, const std::string& name) {
        const auto snapshot = host.snapshot();  // 先存下来:range-for 不延长临时对象子对象的生命周期
        for (const auto& item : snapshot["platforms"])
            if (item.value("platform", "") == name) return item;
        return nlohmann::json::object();
    }
    // 快照里可为 null 的字段(如 owner)按空串读。
    static std::string text(const nlohmann::json& object, const char* key) {
        return object.contains(key) && object[key].is_string() ? object[key].get<std::string>() : std::string{};
    }
    // Telegram 配好凭据、设机主 user:1 并打开开关。
    void connect_telegram(ChannelHost& host) {
        host.platform("telegram").set_credentials({{"token", "100:abcdefgh1234"}});
        host.platform("telegram").set_owner("user:1", "机主");
        host.platform("telegram").set_enabled(true);
    }

    std::filesystem::path home_dir, root;
    std::unique_ptr<channels::test::Home> home;
    FakeSessions sessions;
    acecode::test::FakeQqServer qq;
    std::mutex mu;
    std::vector<std::pair<std::string, nlohmann::json>> events;
    std::vector<std::shared_ptr<FakeTransport>> made;
    std::vector<nlohmann::json> validated;
    bool reject_credentials = false;
};

// 场景:新平台没有凭据时打开开关;保存凭据后打开、再关闭。
// 期望:无凭据时拒绝打开;打开立即连接(无需保存),关闭立即断开并持久化开关状态;
// 快照里的凭据只显示尾号;每次变化都推送 channels_state。
TEST_F(ChannelHostTest, ToggleConnectsAndDisconnectsImmediately) {
    ChannelHost host(root, services());
    host.start();
    EXPECT_EQ(platform_of(host, "telegram").value("state", ""), "unconfigured");
    EXPECT_THROW(host.platform("telegram").set_enabled(true), std::runtime_error);

    host.platform("telegram").set_credentials({{"token", "100:abcdefgh1234"}});
    auto snapshot = platform_of(host, "telegram");
    EXPECT_EQ(snapshot.value("state", ""), "disabled");
    EXPECT_EQ(snapshot.value("credential_hint", ""), "****1234");
    EXPECT_EQ(host.snapshot().dump().find("abcdefgh1234"), std::string::npos);

    host.platform("telegram").set_enabled(true);
    const auto transport = latest("telegram");
    ASSERT_TRUE(transport);
    EXPECT_EQ(transport->starts, 1);
    EXPECT_EQ(platform_of(host, "telegram").value("state", ""), "connected");

    host.platform("telegram").set_enabled(false);
    EXPECT_EQ(transport->stops, 1);
    EXPECT_EQ(platform_of(host, "telegram").value("state", ""), "disabled");
    EXPECT_FALSE(events_of("channels_state").empty());
    host.stop();

    ChannelStore store(root / "telegram");
    store.load();
    EXPECT_FALSE(store.config().enabled);
    EXPECT_EQ(store.config().credentials.value("token", ""), "100:abcdefgh1234");
}

// 场景:手动保存的凭据校验失败;已保存凭据后只改一个字段。
// 期望:校验失败不保存并带原因;缺失的字段沿用已保存的值再校验。
TEST_F(ChannelHostTest, CredentialsAreValidatedAndMerged) {
    ChannelHost host(root, services());
    host.start();
    host.platform("qq").set_credentials({{"app_id", "A1"}, {"app_secret", "secret-1"}});
    reject_credentials = true;
    try {
        host.platform("qq").set_credentials({{"app_secret", "wrong"}});
        FAIL() << "校验失败应当抛异常";
    } catch (const std::runtime_error& e) {
        EXPECT_STREQ(e.what(), "凭据无效");
    }
    EXPECT_EQ(platform_of(host, "qq").value("credential_hint", ""), "****et-1");
    reject_credentials = false;
    host.platform("qq").set_credentials({{"app_secret", "secret-2"}});
    {
        std::lock_guard<std::mutex> lock(mu);
        EXPECT_EQ(validated.back().value("app_id", ""), "A1");
    }
    EXPECT_EQ(platform_of(host, "qq").value("app_id", ""), "A1");
    host.stop();
}

// 场景:传输层报告网络中断后进入重试,随后报告鉴权失败并停止重试。
// 期望:页面状态依次为 retrying(附原因)与 failed(retry_stopped),并推送给页面。
TEST_F(ChannelHostTest, TransportStatusIsPublished) {
    ChannelHost host(root, services());
    host.start();
    connect_telegram(host);
    const auto transport = latest("telegram");
    transport->report(im::LinkState::Retrying, "网络中断");
    auto snapshot = platform_of(host, "telegram");
    EXPECT_EQ(snapshot.value("state", ""), "retrying");
    EXPECT_EQ(snapshot.value("detail", ""), "网络中断");
    bool pushed = false;
    for (const auto& event : events_of("channels_state"))
        if (event.value("state", "") == "retrying") pushed = true;
    EXPECT_TRUE(pushed);
    host.stop();
}

// 场景:平台明确拒绝凭据,传输层停止重试;用户再次打开开关。
// 期望:页面显示 failed 与原因;再次打开开关会重建连接。
TEST_F(ChannelHostTest, ReenablingAfterFatalErrorReconnects) {
    ChannelHost host(root, services());
    host.start();
    connect_telegram(host);
    latest("telegram")->report(im::LinkState::Failed, "Token 无效");
    auto snapshot = platform_of(host, "telegram");
    EXPECT_EQ(snapshot.value("state", ""), "failed");
    EXPECT_EQ(snapshot.value("detail", ""), "Token 无效");
    EXPECT_EQ(made_count(), 1u);
    host.platform("telegram").set_enabled(true);
    EXPECT_EQ(made_count(), 2u);
    EXPECT_EQ(platform_of(host, "telegram").value("state", ""), "connected");
    host.stop();
}

// 场景:两个 daemon 进程(这里是两个宿主)都开启了同一个 Telegram 机器人。
// 期望:先取得归属锁的宿主连接;另一个进入待命并显示托管进程的 PID;
// 持有者退出后,待命宿主在有限时间内接管连接。
TEST_F(ChannelHostTest, SecondHostWaitsAndTakesOver) {
    auto first = std::make_unique<ChannelHost>(root, services(1111));
    first->start();
    connect_telegram(*first);
    ASSERT_EQ(platform_of(*first, "telegram").value("state", ""), "connected");

    ChannelHost second(root, services(2222));
    second.start();
    auto waiting = platform_of(second, "telegram");
    EXPECT_EQ(waiting.value("state", ""), "standby");
    EXPECT_EQ(waiting.value("hosted_by_pid", 0), 1111);
    EXPECT_EQ(made_count(), 1u);  // 待命期间不建立第二个连接

    first->stop();
    first.reset();
    EXPECT_TRUE(wait_until([&] { return platform_of(second, "telegram").value("state", "") == "connected"; }));
    EXPECT_EQ(made_count(), 2u);
    second.stop();
}

// 场景:开启状态下 daemon 重启;重启前已有一个会话绑定。
// 期望:新宿主启动后自动连接,绑定保留,并为绑定恢复出站投影(先恢复会话)。
TEST_F(ChannelHostTest, RestartReconnectsAndRestoresBindings) {
    std::string bound;
    {
        ChannelHost host(root, services());
        host.start();
        connect_telegram(host);
        latest("telegram")->inject(message(private_address("1"), "你好", "m1"));
        ASSERT_TRUE(wait_until([&] { return !sessions.input_log().empty(); }));
        bound = sessions.input_log()[0].first;
        host.stop();
    }
    sessions.resumed.clear();
    ChannelHost host(root, services());
    host.start();
    EXPECT_EQ(platform_of(host, "telegram").value("state", ""), "connected");
    EXPECT_EQ(host.bound_sessions().at(bound), "telegram");
    EXPECT_TRUE(wait_until([&] {
        std::lock_guard<std::mutex> lock(sessions.mu);
        return std::find(sessions.resumed.begin(), sessions.resumed.end(), bound) != sessions.resumed.end();
    }));
    // 恢复会话之后才订阅事件:等订阅建立再模拟 Desktop 里产生的回复。
    ASSERT_TRUE(wait_until([&] { return sessions.listener_count(bound) == 1; }));
    sessions.assistant(bound, "Desktop 里输入后的回复");
    EXPECT_TRUE(latest("telegram")->wait_said("Desktop 里输入后的回复"));
    host.stop();
}

// 场景:Telegram 的 config.json 被写坏。
// 期望:该平台显示 error 与原因,开关操作被拒绝;另一个平台不受影响。
TEST_F(ChannelHostTest, CorruptConfigBlocksOnlyThatPlatform) {
    std::filesystem::create_directories(root / "telegram");
    std::ofstream(root / "telegram" / "config.json", std::ios::binary) << "{oops";
    ChannelHost host(root, services());
    host.start();
    const auto broken = platform_of(host, "telegram");
    EXPECT_EQ(broken.value("state", ""), "error");
    EXPECT_NE(broken.value("detail", "").find("损坏"), std::string::npos);
    EXPECT_THROW(host.platform("telegram").set_enabled(true), std::runtime_error);
    EXPECT_EQ(platform_of(host, "qq").value("state", ""), "unconfigured");
    host.stop();
}

// 场景:平台还没有机主,陌生人私聊;机主在设置页批准。
// 期望:推送 channels_request 并在快照里列出请求;批准后对方进入授权名单并成为机主。
TEST_F(ChannelHostTest, PendingRequestsAreBroadcastAndApproved) {
    ChannelHost host(root, services());
    host.start();
    host.platform("telegram").set_credentials({{"token", "100:abcdefgh1234"}});
    host.platform("telegram").set_enabled(true);
    latest("telegram")->inject(message(private_address("9"), "你好", "m1"));
    ASSERT_TRUE(wait_until([&] { return !events_of("channels_request").empty(); }));
    const auto request = events_of("channels_request")[0];
    EXPECT_EQ(request.value("kind", ""), "user");
    const auto pending = platform_of(host, "telegram")["pending"];
    ASSERT_EQ(pending.size(), 1u);
    EXPECT_EQ(pending[0].value("label", ""), "Telegram 私聊");
    EXPECT_THROW(host.platform("telegram").approve("no-such-id", true), std::runtime_error);
    host.platform("telegram").approve(request.value("id", ""), true);
    const auto snapshot = platform_of(host, "telegram");
    EXPECT_EQ(text(snapshot, "owner"), "user:9");
    EXPECT_TRUE(snapshot["pending"].empty());
    ASSERT_EQ(snapshot["contacts"].size(), 1u);
    EXPECT_TRUE(snapshot["contacts"][0].value("owner", false));
    host.stop();
}

// 场景:机主撤销一位联系人的授权时,对方的会话正在执行,随后对方又发消息。
// 期望:当前回合被中止;之后的消息只得到配对提示,不再进入会话。
TEST_F(ChannelHostTest, RevokeAbortsAndStopsProcessing) {
    ChannelHost host(root, services());
    host.start();
    connect_telegram(host);
    const auto transport = latest("telegram");
    transport->inject(message(private_address("2"), "申请", "m1"));
    ASSERT_TRUE(wait_until([&] { return !events_of("channels_request").empty(); }));
    host.platform("telegram").approve(events_of("channels_request")[0].value("id", ""), true);
    EXPECT_EQ(text(platform_of(host, "telegram"), "owner"), "user:1");  // 已有机主,不会被替换
    transport->inject(message(private_address("2"), "开始干活", "m2"));
    ASSERT_TRUE(wait_until([&] { return sessions.input_log().size() == 1; }));
    const auto id = sessions.input_log()[0].first;
    host.platform("telegram").revoke("user:2");
    EXPECT_EQ(sessions.abort_log(), std::vector<std::string>{id});
    transport->inject(message(private_address("2"), "还能用吗", "m3"));
    EXPECT_TRUE(wait_until([&] {
        std::size_t notices = 0;
        for (const auto& text : transport->texts())
            if (text.find("还没有被授权") != std::string::npos) ++notices;
        return notices == 2;
    }));
    EXPECT_EQ(sessions.input_log().size(), 1u);
    host.stop();
}

// 场景:Telegram 未连接时生成机主链接;连接后生成链接,由某人点开发送 /start <码>。
// 期望:未连接时报错;链接指向机器人用户名并带 24 位一次性码;对方成为机主并收到确认;
// 已有机主后不能再生成链接。
TEST_F(ChannelHostTest, TelegramOwnerLinkClaimsOwner) {
    ChannelHost host(root, services());
    host.start();
    EXPECT_THROW(host.owner_link("telegram"), std::runtime_error);
    host.platform("telegram").set_credentials({{"token", "100:abcdefgh1234"}});
    host.platform("telegram").set_enabled(true);
    const auto link = host.owner_link("telegram");
    const std::string prefix = "https://t.me/ace_bot?start=";
    const auto url = link.value("link", "");
    ASSERT_EQ(url.rfind(prefix, 0), 0u) << url;
    const auto code = url.substr(prefix.size());
    EXPECT_EQ(code.size(), 24u);
    EXPECT_EQ(link.value("expires_in_s", 0), 600);

    auto start = message(private_address("5"), "/start " + code, "m1");
    start.start_code = code;
    latest("telegram")->inject(start);
    ASSERT_TRUE(wait_until([&] { return text(platform_of(host, "telegram"), "owner") == "user:5"; }));
    EXPECT_TRUE(latest("telegram")->wait_said("已绑定为机主"));
    EXPECT_TRUE(sessions.input_log().empty());  // /start 本身不进会话
    EXPECT_THROW(host.owner_link("telegram"), std::runtime_error);
    host.stop();
}

// 场景:页面确认移除 Telegram webhook。
// 期望:操作转交给当前传输层;未连接时报错。
TEST_F(ChannelHostTest, PlatformActionsReachTheTransport) {
    ChannelHost host(root, services());
    host.start();
    EXPECT_THROW(host.platform("telegram").action("remove_webhook", nlohmann::json::object()), std::runtime_error);
    connect_telegram(host);
    host.platform("telegram").action("remove_webhook", nlohmann::json::object());
    EXPECT_EQ(latest("telegram")->actions, std::vector<std::string>{"remove_webhook"});
    EXPECT_THROW(host.platform("wechat"), std::invalid_argument);
    host.stop();
}

// 场景:用户点击“扫码连接”,用手机 QQ 扫码确认,绑定服务返回扫码人身份。
// 期望:页面先收到二维码,完成后保存 AppID/AppSecret、扫码人成为机主、QQ 开关自动打开并连接;
// 快照与推送里都不含 AppSecret。
TEST_F(ChannelHostTest, QqScanBindSavesCredentialsAndConnects) {
    int polls = 0;
    qq.poll_bind_handler = [&](const nlohmann::json&) {
        if (++polls < 2) return nlohmann::json{{"retcode", 0}, {"data", {{"status", 1}}}};
        return nlohmann::json{{"retcode", 0},
                              {"data", {{"status", 2}, {"bot_appid", 102030405},
                                        {"bot_encrypt_secret", kSecretB64}, {"user_openid", "OWNER1"}}}};
    };
    ChannelHost host(root, services());
    host.start();
    EXPECT_EQ(host.start_bind("qq").value("phase", ""), "starting");
    ASSERT_TRUE(wait_until([&] { return host.bind_state("qq").value("phase", "") == "completed"; }));
    const auto snapshot = platform_of(host, "qq");
    EXPECT_TRUE(snapshot.value("enabled", false));
    EXPECT_EQ(snapshot.value("app_id", ""), "102030405");
    EXPECT_EQ(text(snapshot, "owner"), "user:OWNER1");
    EXPECT_EQ(snapshot.value("state", ""), "connected");
    bool saw_qr = false;
    for (const auto& event : events_of("channels_bind")) {
        EXPECT_EQ(event.dump().find("qq-test-secret"), std::string::npos);
        if (event.value("phase", "") == "waiting")
            saw_qr = event.value("qr_url", "").find("source=acecode") != std::string::npos;
    }
    EXPECT_TRUE(saw_qr);
    EXPECT_EQ(host.snapshot().dump().find("qq-test-secret"), std::string::npos);
    host.stop();
}

// 场景:扫码流程进行中用户点了取消;以及流程进行中重复发起。
// 期望:重复发起被拒绝;取消后状态为 cancelled,QQ 配置与开关保持原样。
TEST_F(ChannelHostTest, QqScanCancelKeepsExistingConfig) {
    qq.poll_bind_handler = [](const nlohmann::json&) { return nlohmann::json{{"retcode", 0}, {"data", {{"status", 1}}}}; };
    ChannelHost host(root, services());
    host.start();
    host.start_bind("qq");
    ASSERT_TRUE(wait_until([&] { return host.bind_state("qq").value("phase", "") == "waiting"; }));
    EXPECT_THROW(host.start_bind("qq"), std::runtime_error);
    host.cancel_bind("qq");
    ASSERT_TRUE(wait_until([&] { return host.bind_state("qq").value("phase", "") == "cancelled"; }));
    const auto snapshot = platform_of(host, "qq");
    EXPECT_FALSE(snapshot.value("configured", true));
    EXPECT_FALSE(snapshot.value("enabled", true));
    host.stop();
}

// 场景:QQ 换成另一个机器人(AppID 变化);以及同一机器人重新保存凭据。
// 期望:换机器人时清空机主与授权名单(QQ 的用户 openid 按机器人隔离);同一机器人保持不变。
TEST_F(ChannelHostTest, ChangingQqBotClearsPerBotIdentities) {
    ChannelHost host(root, services());
    host.start();
    auto& qq_runtime = host.platform("qq");
    qq_runtime.set_credentials({{"app_id", "A1"}, {"app_secret", "secret-1"}});
    qq_runtime.set_owner("user:OWNER1", "");
    qq_runtime.set_credentials({{"app_id", "A1"}, {"app_secret", "secret-2"}});
    EXPECT_EQ(text(platform_of(host, "qq"), "owner"), "user:OWNER1");
    qq_runtime.set_credentials({{"app_id", "A2"}, {"app_secret", "secret-3"}});
    const auto snapshot = platform_of(host, "qq");
    EXPECT_TRUE(snapshot["owner"].is_null());
    EXPECT_TRUE(snapshot["contacts"].empty());
    host.stop();
}

// 场景:机主在 QQ 里 /resume 一个当前绑定在 Telegram 私聊上的会话。
// 期望:绑定转到 QQ;Telegram 私聊收到转移提示;已绑定会话的归属变为 qq。
TEST_F(ChannelHostTest, ResumeTransfersBindingAcrossPlatforms) {
    ChannelHost host(root, services());
    host.start();
    connect_telegram(host);
    host.platform("qq").set_credentials({{"app_id", "A1"}, {"app_secret", "secret-1"}});
    host.platform("qq").set_owner("user:Q1", "机主");
    host.platform("qq").set_enabled(true);
    latest("telegram")->inject(message(private_address("1"), "你好", "m1"));
    ASSERT_TRUE(wait_until([&] { return sessions.input_log().size() == 1; }));
    const auto id = sessions.input_log()[0].first;
    EXPECT_EQ(host.bound_sessions().at(id), "telegram");
    latest("qq")->inject(message(private_address("Q1", "qq", "A1"), "/resume " + id, "q1"));
    EXPECT_TRUE(latest("telegram")->wait_said("当前会话已转到QQ 私聊"));
    EXPECT_TRUE(wait_until([&] {
        const auto bound = host.bound_sessions();
        return bound.count(id) && bound.at(id) == "qq";
    }));
    EXPECT_TRUE(latest("qq")->wait_said("已切换到会话"));
    host.stop();
}

rc::RcSessionTarget switch_target(const std::string& id, const std::string& title) {
    rc::RcSessionTarget target;
    target.session_id = id;
    target.cwd = "C:/work/" + id;
    target.workspace_hash = "ws1";
    target.title = title;
    return target;
}

// 场景:Telegram 已连接、机主还没说过话(没有任何绑定),用户在 ACECode 的会话右键菜单里选 Telegram;
// 之后机主在 Telegram 里发消息,客户端重试同一个绑定请求。
// 期望:机主私聊绑到这个会话并收到提示;消息进入这个会话而不是另开新会话;重试不再发提示。
// 快照的 owner_chat 跟着变,菜单据此打勾。
TEST_F(ChannelHostTest, DesktopSwitchBindsOwnerChat) {
    ChannelHost host(root, services());
    host.start();
    connect_telegram(host);
    sessions.add_session("s-desktop", "C:/work/s-desktop", "ws1", false, "修复登录");
    EXPECT_EQ(platform_of(host, "telegram")["owner_chat"].value("session_id", "?"), "");
    host.platform("telegram").switch_owner_chat(switch_target("s-desktop", "修复登录"));
    EXPECT_EQ(host.bound_sessions().at("s-desktop"), "telegram");
    EXPECT_EQ(platform_of(host, "telegram")["owner_chat"].value("session_id", "?"), "s-desktop");
    const auto telegram = latest("telegram");
    ASSERT_TRUE(telegram->wait_said("已切换到会话:修复登录"));
    EXPECT_EQ(telegram->sent()[0].to.key(), private_address("1").key());
    telegram->inject(message(private_address("1"), "继续", "m1"));
    ASSERT_TRUE(wait_until([&] { return sessions.input_log().size() == 1; }));
    EXPECT_EQ(sessions.input_log()[0].first, "s-desktop");
    EXPECT_TRUE(sessions.created_log().empty());
    const auto count = telegram->sent_count();
    host.platform("telegram").switch_owner_chat(switch_target("s-desktop", "修复登录"));
    EXPECT_EQ(telegram->sent_count(), count);
    host.stop();
}

// 再次点击已勾选的 QQ，解除绑定并停止投递，保留机主授权、连接和本地任务。
TEST_F(ChannelHostTest, DesktopUnbindStopsQqOutputAndKeepsOwnerConnected) {
    ChannelHost host(root, services());
    host.start();
    auto& runtime = host.platform("qq");
    runtime.set_credentials({{"app_id", "A1"}, {"app_secret", "secret-1"}});
    runtime.set_owner("user:Q1", "机主");
    runtime.set_enabled(true);
    const auto transport = latest("qq");
    sessions.add_session("s1", "C:/work/s1", "ws1", false, "长任务");
    runtime.switch_owner_chat(switch_target("s1", "长任务"));
    ASSERT_TRUE(transport->wait_said("已切换到会话:长任务"));
    sessions.set_busy("s1", true);
    sessions.assistant("s1", "尚未发送的回复");
    const auto before = transport->sent_count();
    runtime.unbind_owner_chat("s1");
    runtime.unbind_owner_chat("s1");
    EXPECT_TRUE(host.bound_sessions().empty());
    EXPECT_EQ(sessions.listener_count("s1"), 0u);
    EXPECT_TRUE(sessions.abort_log().empty());
    sessions.assistant("s1", "解除后的回复");
    sessions.emit("s1", SessionEventKind::Done, nlohmann::json::object());
    EXPECT_EQ(transport->sent_count(), before);
    const auto snapshot = platform_of(host, "qq");
    EXPECT_EQ(snapshot["owner_chat"].value("session_id", "?"), "");
    EXPECT_EQ(snapshot.value("state", ""), "connected");
    EXPECT_EQ(snapshot.value("owner", ""), "user:Q1");
    ChannelStore saved(root / "qq");
    saved.load();
    EXPECT_TRUE(saved.bindings().empty());

    // 下一条普通私聊按未绑定规则新建会话，不能继续控制 s1。
    transport->inject(message(private_address("Q1", "qq", "A1"), "你好", "q1"));
    ASSERT_TRUE(wait_until([&] { return !sessions.input_log().empty(); }));
    EXPECT_NE(sessions.input_log().front().first, "s1");
    host.stop();
}

// 菜单打开后机主已切到其他会话，旧的解除请求不能影响新绑定。
TEST_F(ChannelHostTest, DesktopUnbindIgnoresStaleSession) {
    ChannelHost host(root, services());
    host.start();
    connect_telegram(host);
    auto& runtime = host.platform("telegram");
    sessions.add_session("s1", "C:/work/s1", "ws1", false, "会话一");
    sessions.add_session("s2", "C:/work/s2", "ws1", false, "会话二");
    runtime.switch_owner_chat(switch_target("s1", "会话一"));
    runtime.switch_owner_chat(switch_target("s2", "会话二"));
    runtime.unbind_owner_chat("s1");
    EXPECT_EQ(platform_of(host, "telegram")["owner_chat"].value("session_id", ""), "s2");
    sessions.assistant("s2", "新会话的回复");
    EXPECT_TRUE(latest("telegram")->wait_said("新会话的回复"));
    host.stop();
}

// 场景:会话绑在 Telegram 上,用户在右键菜单里把它换到 QQ,再换回 Telegram。
// 期望:每次只有一个平台绑着它,被换下的一侧收到转移提示。换回来能成功:机主私聊的地址不依赖
// 已有绑定(会话被接走时 Telegram 那条绑定已经删了)。
TEST_F(ChannelHostTest, DesktopSwitchMovesSessionBetweenPlatforms) {
    ChannelHost host(root, services());
    host.start();
    connect_telegram(host);
    host.platform("qq").set_credentials({{"app_id", "A1"}, {"app_secret", "secret-1"}});
    host.platform("qq").set_owner("user:Q1", "机主");
    host.platform("qq").set_enabled(true);
    sessions.add_session("s1", "C:/work/s1", "ws1", false, "会话一");
    host.platform("telegram").switch_owner_chat(switch_target("s1", "会话一"));
    host.platform("qq").switch_owner_chat(switch_target("s1", "会话一"));
    EXPECT_EQ(host.bound_sessions().at("s1"), "qq");
    EXPECT_EQ(platform_of(host, "telegram")["owner_chat"].value("session_id", "?"), "");
    EXPECT_TRUE(latest("telegram")->wait_said("当前会话已转到QQ 私聊"));
    EXPECT_TRUE(latest("qq")->wait_said("已切换到会话:会话一"));
    host.platform("telegram").switch_owner_chat(switch_target("s1", "会话一"));
    EXPECT_EQ(host.bound_sessions().at("s1"), "telegram");
    EXPECT_TRUE(latest("qq")->wait_said("当前会话已转到Telegram 私聊"));
    host.stop();
}

// 场景:机主私聊绑着的会话正在执行,用户在右键菜单里把 Telegram 换到另一个会话。
// 期望:原会话不被中止、转到后台,提示里说明它仍在执行;之后的回复只来自新会话。
TEST_F(ChannelHostTest, DesktopSwitchLeavesBusySessionRunning) {
    ChannelHost host(root, services());
    host.start();
    connect_telegram(host);
    sessions.add_session("s1", "C:/work/s1", "ws1", false, "长任务");
    sessions.add_session("s2", "C:/work/s2", "ws1", false, "会话二");
    host.platform("telegram").switch_owner_chat(switch_target("s1", "长任务"));
    sessions.set_busy("s1", true);
    host.platform("telegram").switch_owner_chat(switch_target("s2", "会话二"));
    const auto telegram = latest("telegram");
    EXPECT_TRUE(telegram->wait_said("原会话「长任务」仍在后台执行"));
    EXPECT_TRUE(sessions.abort_log().empty());
    sessions.assistant("s1", "长任务的输出");
    sessions.assistant("s2", "会话二的输出");
    EXPECT_TRUE(telegram->wait_said("会话二的输出"));
    EXPECT_FALSE(telegram->said("长任务的输出"));
    host.stop();
}

// 场景:平台还没有机主、平台已关闭、平台鉴权失败停止重试、目标会话已被删除时换绑。
// 期望:一律拒绝并保持原绑定;前三种情况快照的 owner_chat 为 null,右键菜单不列出这个平台。
TEST_F(ChannelHostTest, DesktopSwitchNeedsRunningPlatformOwnerAndSession) {
    ChannelHost host(root, services());
    host.start();
    auto& telegram = host.platform("telegram");
    sessions.add_session("s1", "C:/work/s1", "ws1", false, "会话一");
    telegram.set_credentials({{"token", "100:abcdefgh1234"}});
    telegram.set_enabled(true);
    EXPECT_TRUE(platform_of(host, "telegram")["owner_chat"].is_null());
    EXPECT_THROW(telegram.switch_owner_chat(switch_target("s1", "会话一")), std::runtime_error);
    telegram.set_owner("user:1", "机主");
    telegram.switch_owner_chat(switch_target("s1", "会话一"));
    EXPECT_THROW(telegram.switch_owner_chat(switch_target("gone", "已删除")), std::runtime_error);
    EXPECT_EQ(platform_of(host, "telegram")["owner_chat"].value("session_id", "?"), "s1");
    latest("telegram")->report(im::LinkState::Failed, "令牌无效");
    EXPECT_TRUE(platform_of(host, "telegram")["owner_chat"].is_null());
    telegram.set_enabled(false);
    EXPECT_TRUE(platform_of(host, "telegram")["owner_chat"].is_null());
    sessions.add_session("s2", "C:/work/s2", "ws1", false, "会话二");
    EXPECT_THROW(telegram.switch_owner_chat(switch_target("s2", "会话二")), std::runtime_error);
    EXPECT_EQ(host.bound_sessions().count("s2"), 0u);
    host.stop();
}

// 插件平台的清单(测试里不真的启动程序:传输层由工厂注入)。env 模拟插件选项。
PlatformSpec plugin_spec(const std::string& name, const std::string& option = {}) {
    PlatformSpec spec;
    spec.name = name;
    spec.label = "Example IM";
    spec.owner_binding = OwnerBinding::Self;
    PluginLaunch launch;
    launch.manifest_dir = "/plugins/" + name;
    launch.command = "/plugins/" + name + "/connector";
    if (!option.empty()) launch.env.emplace_back("ACECODE_PLUGIN_OPTION_TOKEN", option);
    spec.plugin = std::move(launch);
    return spec;
}

// 场景:本人账号模型的插件平台(没有单独的机主记录),用户在右键菜单里把它换到一个会话。
// 期望:绑定的是「自己发给自己」的私聊,之后本人发来的消息进入这个会话。
TEST_F(ChannelHostTest, DesktopSwitchUsesOwnAccountOnPluginPlatforms) {
    ScopedPluginPlatforms plugins({plugin_spec("example")});
    ChannelHost host(root, services());
    host.start();
    host.platform("example").set_enabled(true);
    sessions.add_session("s1", "C:/work/s1", "ws1", false, "会话一");
    host.platform("example").switch_owner_chat(switch_target("s1", "会话一"));
    EXPECT_EQ(host.bound_sessions().at("s1"), "example");
    latest("example")->inject(message(private_address("100", "example", "100"), "继续", "m1"));
    ASSERT_TRUE(wait_until([&] { return sessions.input_log().size() == 1; }));
    EXPECT_EQ(sessions.input_log()[0].first, "s1");
    host.stop();
}

// 场景:宿主已经在运行,用户装了一个带消息通道的插件(平台表里多出 example),随后打开它的开关。
// 期望:对账之后不用重建宿主,平台就出现在快照里并能连接;再对账一次(平台表没变)不重启连接、
// 也不重复通知;有变化的那次广播 channels_platforms,设置页据此重新取整份快照。
// 回归保护:平台表曾只在宿主构造时读一次,装完带通道的插件必须重启 ACECode 才看得到卡片。
TEST_F(ChannelHostTest, SyncAddsAPlatformRegisteredAfterStart) {
    ScopedPluginPlatforms scoped({});
    ChannelHost host(root, services());
    host.start();
    EXPECT_FALSE(host.has_platform("example"));
    EXPECT_THROW(host.platform("example"), std::invalid_argument);

    register_plugin_platforms({plugin_spec("example")});
    host.sync_platforms();
    ASSERT_TRUE(host.has_platform("example"));
    EXPECT_TRUE(platform_of(host, "example").value("plugin", false));
    EXPECT_EQ(events_of("channels_platforms").size(), 1u);

    host.platform("example").set_enabled(true);
    const auto transport = latest("example");
    ASSERT_TRUE(transport);
    EXPECT_EQ(transport->starts, 1);

    host.sync_platforms();
    EXPECT_EQ(latest("example"), transport);
    EXPECT_EQ(transport->stops, 0);
    EXPECT_EQ(events_of("channels_platforms").size(), 1u);
    host.stop();
}

// 场景:插件平台开着并已连接;用户改了插件选项(清单内容变了),之后又卸载插件,最后重新装回。
// 期望:选项变了 → 旧连接停掉、按新清单重新连接(开关状态沿用,不用用户再点);
// 卸载 → 连接停掉,平台从快照消失,对它的操作按未知平台拒绝;重新装回 → 之前开着的自动连上。
// 回归保护:卸载后运行时对象不能销毁(路由线程可能还握着引用),这里验证移除后再装回用的是同一份配置。
TEST_F(ChannelHostTest, SyncRestartsChangedPlatformsAndHidesRemovedOnes) {
    ScopedPluginPlatforms scoped({plugin_spec("example", "v1")});
    ChannelHost host(root, services());
    host.start();
    host.platform("example").set_enabled(true);
    const auto first = latest("example");
    ASSERT_TRUE(first);
    auto& runtime = host.platform("example");

    register_plugin_platforms({plugin_spec("example", "v2")});
    host.sync_platforms();
    const auto second = latest("example");
    ASSERT_NE(second, first);
    EXPECT_EQ(first->stops, 1);
    EXPECT_EQ(second->starts, 1);
    EXPECT_EQ(platform_of(host, "example").value("state", ""), "connected");
    EXPECT_EQ(&host.platform("example"), &runtime);

    register_plugin_platforms({});
    host.sync_platforms();
    EXPECT_EQ(second->stops, 1);
    EXPECT_FALSE(host.has_platform("example"));
    EXPECT_TRUE(platform_of(host, "example").empty());
    EXPECT_THROW(host.platform("example"), std::invalid_argument);
    // 移除前拿到的引用还能用,只是平台已停:操作被拒绝而不是崩溃。
    EXPECT_THROW(runtime.set_enabled(false), std::runtime_error);
    EXPECT_TRUE(host.bound_sessions().empty());

    register_plugin_platforms({plugin_spec("example", "v2")});
    host.sync_platforms();
    ASSERT_TRUE(host.has_platform("example"));
    const auto third = latest("example");
    ASSERT_NE(third, second);
    EXPECT_EQ(third->starts, 1);
    EXPECT_EQ(platform_of(host, "example").value("state", ""), "connected");
    EXPECT_EQ(events_of("channels_platforms").size(), 3u);
    host.stop();
}

} // namespace
} // namespace acecode::channels::core
