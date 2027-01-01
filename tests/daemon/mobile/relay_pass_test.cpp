#ifdef ACECODE_ENABLE_MOBILE_REMOTE
// 登记到中继时带上账号凭证:假中继是真的 WebSocket 服务,登记、续期、退出登录、被拒都走真实连接。
#include "daemon/mobile/relay.hpp"
#include "daemon/mobile/relay_pass.hpp"
#include "test_support/daemon/mobile_local_host.hpp"
#include "test_support/network/crow_test_server.hpp"
#include <ace_host/local_pairing.hpp>
#include <ace_mobile/transport.hpp>
#include <atomic>

namespace acecode::daemon {
namespace {
// 记下电脑发来的每一帧(心跳除外)。
struct FakeRelay {
    crow::SimpleApp app;
    std::mutex lock;
    std::vector<Json> frames;
    crow::websocket::connection* computer = nullptr;
    Json ready = {{"type", "ready"}, {"offers", true}, {"account", false}};
    std::string refuse_pass, why = "account"; // 收到这张凭证就按这个原因关掉连接。
    FakeRelay() {
        CROW_WEBSOCKET_ROUTE(app, "/mobile/v1")
            .onmessage([this](crow::websocket::connection& connection, const std::string& data, bool) {
                auto frame = Json::parse(data);
                std::lock_guard<std::mutex> guard(lock);
                const auto type = text(frame, "type");
                frames.push_back(frame);
                if ((type == "host" || type == "pass") && text(frame, "pass") == refuse_pass) {
                    connection.close(why, 1008);
                } else if (type == "host") {
                    computer = &connection;
                    connection.send_text(ready.dump());
                }
            });
    }
    std::vector<Json> seen() { std::lock_guard<std::mutex> guard(lock); return frames; }
    void send(const Json& frame) { std::lock_guard<std::mutex> guard(lock); computer->send_text(frame.dump()); }
    bool wait(size_t count) {
        for (int i = 0; i < 300 && seen().size() < count; ++i) std::this_thread::sleep_for(10ms);
        return seen().size() >= count;
    }
};

class MobileRelayPass : public MobileLocalHost {
protected:
    FakeRelay relay;
    std::mutex lock;
    std::string pass;
    std::vector<std::string> refused;
    std::atomic<bool> wanted{true}, done{false}, accepted{false};
    void hand(const std::string& value) { std::lock_guard<std::mutex> guard(lock); pass = value; }
    RelayEvents events() {
        RelayEvents events;
        events.wanted = [this] { return wanted.load(); };
        events.pass = [this] { std::lock_guard<std::mutex> guard(lock); return pass; };
        events.refused = [this](const std::string& why) { refused.push_back(why); };
        return events;
    }
    // 登记一次,返回那条连接所在的线程。
    JoiningThread serve(const std::string& address) {
        LocalPairing(*database).begin(randomId(), true, now());
        return JoiningThread([this, address](StopToken stop) {
            accepted = serve_relay(stop, services(), database->get("config"), {address, randomId(32), "", true}, events());
            done = true;
        });
    }
};

// 场景:登录着去登记,之后凭证续期,再之后退出登录。
// 期望:第一帧就带凭证;换了新凭证只补发一帧、不断线;退出登录发一张空的。凭证没变时一帧都不多发。
TEST_F(MobileRelayPass, TravelsWithTheRegistrationAndFollowsTheAccount) {
    relay.refuse_pass = "never";
    acecode::test::CrowTestServer address(relay.app);
    hand("first");
    auto connection = serve(address.ws_base() + "/mobile/v1");
    ASSERT_TRUE(relay.wait(1));
    EXPECT_EQ(text(relay.seen()[0], "type"), "host");
    EXPECT_EQ(text(relay.seen()[0], "pass"), "first");
    std::this_thread::sleep_for(700ms);
    EXPECT_EQ(relay.seen().size(), 1u);
    hand("second");
    ASSERT_TRUE(relay.wait(2));
    EXPECT_EQ(relay.seen()[1], (Json{{"type", "pass"}, {"pass", "second"}}));
    hand("");
    ASSERT_TRUE(relay.wait(3));
    EXPECT_EQ(relay.seen()[2], (Json{{"type", "pass"}, {"pass", ""}}));
    EXPECT_FALSE(done);
    wanted = false;
    connection.join();
    EXPECT_TRUE(accepted);
    EXPECT_TRUE(refused.empty());
}

// 场景:自己搭的中继没有账号(ready 里没有 account)。
// 期望:登记帧里没有 pass 字段,之后也不会收到它用不上的 pass 帧。
TEST_F(MobileRelayPass, TellsARelayWithoutAccountsNothing) {
    relay.refuse_pass = "never";
    relay.ready = {{"type", "ready"}, {"offers", true}};
    acecode::test::CrowTestServer address(relay.app);
    auto connection = serve(address.ws_base() + "/mobile/v1");
    ASSERT_TRUE(relay.wait(1));
    EXPECT_FALSE(relay.seen()[0].contains("pass"));
    hand("later");
    std::this_thread::sleep_for(700ms);
    EXPECT_EQ(relay.seen().size(), 1u);
    EXPECT_FALSE(done);
    wanted = false;
    connection.join();
}

// 场景:中继不收没登录的电脑;账号的台数满了;账号被管理员踢出;中继因为别的原因断开。
// 期望:前三种当场知道原因,最后一种不当成账号问题;都不算登记成功(重试间隔会拉长)。
TEST_F(MobileRelayPass, LearnsWhyTheRelayRefuses) {
    acecode::test::CrowTestServer address(relay.app);
    for (const std::string why : {"account", "full", "blocked:1893456000", "disconnected"}) {
        relay.why = why;
        done = false;
        auto connection = serve(address.ws_base() + "/mobile/v1");
        for (int i = 0; i < 300 && !done; ++i) std::this_thread::sleep_for(10ms);
        connection.join();
        EXPECT_FALSE(accepted);
    }
    EXPECT_EQ(refused, (std::vector<std::string>{"account", "full", "blocked:1893456000"}));
}

// 场景:没登录的电脑打开配对(标准中继、没有界面的后台)。
// 期望:当场说明要先登录,不出二维码,根本不去连中继;授权库里也没有留下邀请。
TEST_F(MobileRelayPass, ShowsNoCodeBeforeTheComputerIsSignedIn) {
    LocalPairing local(*database);
    const auto id = randomId();
    local.begin(id, true, now());
    JoiningThread connection([this](StopToken stop) {
        serve_remote_phones(stop, *registry, *client, *server, data, false);
    });
    Json status;
    for (int i = 0; i < 500 && text(status, "state") != "account"; ++i) {
        std::this_thread::sleep_for(10ms);
        status = local.status(id, {}, now());
        ASSERT_NE(text(status, "state"), "qr");
    }
    EXPECT_EQ(text(status, "state"), "account");
    EXPECT_TRUE(database->get("invite").empty());
}

// 场景:凭证里写着电脑属于哪个账号;以及各种读不出来的凭证。
// 期望:只取出账号假名,读不出来就是空的,不抛异常。
TEST(MobileRelayPassKeeper, ReadsTheAccountOfAPass) {
    EXPECT_EQ(pass_account("7b226163636f756e74223a226162227d.00"), "ab"); // {"account":"ab"}
    for (const auto* wrong : {"", ".", "7b.00", "7b2.00", "zz.00", "5b5d.00", "7b7d.00", "7b7d"}) EXPECT_TRUE(pass_account(wrong).empty()) << wrong;
}

// 场景:撤销最后一台手机。电脑从此没有手机要接,随即断开中继。
// 期望:断开前先告诉手机「已撤销」,它才会忘掉这台电脑。以前先断开的话手机只显示离线,一直留着一台连不上的电脑。
TEST_F(MobileRelayPass, TellsTheLastPhoneThatItWasRevoked) {
    relay.refuse_pass = "never";
    acecode::test::CrowTestServer address(relay.app);
    LocalPairing(*database).begin(randomId(), true, now());
    const auto config = database->get("config");
    const auto seed = Identity::generate();
    database->put("devices", {{Identity(seed).publicKey(), {{"projects", Json::object()}, {"everything", true},
                                                            {"since", now()}, {"grant", randomId()}}}});
    std::atomic<bool> revoke{false};
    auto handlers = events();
    // 撤销正好落在「还要不要接」这次检查上:最坏的时机。
    handlers.wanted = [this, &revoke] {
        if (revoke) database->erase("devices");
        return !revoke;
    };
    JoiningThread connection([this, &handlers, &config, url = address.ws_base() + "/mobile/v1"](StopToken stop) {
        serve_relay(stop, services(), config, {url, randomId(32), "", true}, handlers);
    });
    PhoneTransport phone(seed);
    const auto route = randomId();
    size_t read = 1;
    // 手机收到的下一帧,拆开加密。
    const auto next = [&] {
        EXPECT_TRUE(relay.wait(read + 1));
        const auto frame = relay.seen().at(read++);
        EXPECT_EQ(text(frame, "route"), route) << frame.dump();
        return frame;
    };
    ASSERT_TRUE(relay.wait(1));
    auto first = phone.connect(text(config, "host"), Identity(text(config, "seed")).publicKey());
    first["route"] = route;
    relay.send(first);
    phone.confirm(text(next(), "packet"));
    auto greeting = phone.send(hello());
    greeting["route"] = route;
    relay.send(greeting);
    EXPECT_EQ(text(phone.receive(text(next(), "packet")), "type"), "welcome");
    revoke = true;
    for (Json frame; text(frame, "error") != "revoked";) {
        ASSERT_TRUE(relay.wait(read + 1)) << "没有告诉手机就断开了";
        frame = phone.receive(text(next(), "packet"));
    }
}

// 场景:账号服务很慢;不需要凭证;换了电脑编号。
// 期望:取凭证的一方从不被拖住;首次登记前最多等到第一次答复;不需要凭证时不去问也不等;旧编号的答复不会用在新编号上。
TEST(MobileRelayPassKeeper, NeverHoldsUpTheConnection) {
    std::mutex lock;
    std::vector<std::string> asked;
    std::atomic<bool> slow{true};
    RelayPassKeeper keeper([&](const std::string& host) {
        { std::lock_guard<std::mutex> guard(lock); asked.push_back(host); }
        while (slow) std::this_thread::sleep_for(5ms);
        return web::RelayPass{true, "pass of " + host};
    });
    const auto took = [](const std::function<void()>& run) {
        const auto start = std::chrono::steady_clock::now();
        run();
        return std::chrono::steady_clock::now() - start;
    };
    EXPECT_LT(took([&] { keeper.settle({}, 2s); }), 500ms);
    keeper.want("one");
    EXPECT_GE(took([&] { keeper.settle({}, 400ms); }), 400ms);
    EXPECT_TRUE(keeper.current().value.empty());
    keeper.want("two");
    slow = false;
    keeper.settle({}, 5s);
    EXPECT_EQ(keeper.current().value, "pass of two");
    EXPECT_TRUE(keeper.current().signed_in);
    keeper.want("");
    EXPECT_TRUE(keeper.current().value.empty());
    std::this_thread::sleep_for(1200ms);
    std::lock_guard<std::mutex> guard(lock);
    const auto count = asked.size();
    EXPECT_TRUE(count == 2 || count == 3) << count;
}
} // namespace
} // namespace acecode::daemon
#endif
