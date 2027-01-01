#ifdef ACECODE_ENABLE_MOBILE_REMOTE
#include "network/websocket_client.hpp"
#include <ace_host/grants.hpp>
#include <ace_mobile/transport.hpp>
#include <gtest/gtest.h>
#include <chrono>
#include <cstdlib>
#include <thread>

namespace acecode::daemon {
namespace {
using namespace ace::mobile;
using namespace std::chrono_literals;
using namespace acecode::network;

// Explicitly opt in only with a disposable integration workspace.
TEST(MobileTransport, IsolatedLoopback) {
    auto* path = std::getenv("ACE_MOBILE_TEST_DIRECTORY");
    if (!path) GTEST_SKIP() << "Requires the dedicated test relay and fixture daemon";
    const auto root = std::filesystem::canonical(path);
    ASSERT_TRUE(std::filesystem::exists(root / "isolated.fixture"));
    Database db((root / "home/.acecode").string());
    Grants grants(db);
    const auto config = db.get("config");
    const auto url = text(config,"relay");
    const auto ca = text(config,"ca");
    ASSERT_EQ(url,"wss://localhost:39244/mobile/v1");
    ASSERT_FALSE(ca.empty());
    WebSocketConnectOptions opts;
    opts.use_proxy = false;
    opts.connect_timeout = 2s;
    WebSocketClient socket;
    opts.url = "ws://127.0.0.1:39243/mobile/v1";
    EXPECT_FALSE(socket.connect_verified(opts,ca,nullptr));
    opts.url = "wss://127.0.0.1:39244/mobile/v1";
    EXPECT_FALSE(socket.connect_verified(opts,ca,nullptr));
    opts.url = url;
    EXPECT_FALSE(socket.connect_verified(opts,"",nullptr));
    std::string error;
    ASSERT_TRUE(socket.connect_verified(opts,ca,&error)) << error;
    auto send = [&](const Json& data) {
        if (!socket.send_text(data.dump(),1s,nullptr)) throw std::runtime_error("send");
    };
    PhoneTransport phone(Identity::generate());
    auto receive = [&](const std::string& type) {
        for (size_t i = 0; i < 16; ++i) {
            WebSocketMessage packet;
            if (socket.receive(packet,3s,nullptr) != WebSocketRecv::Message)
                throw std::runtime_error("receive " + type);
            auto data = Json::parse(packet.data);
            if (data.contains("receipt")) send({{"type","receipt"},{"id",data.at("receipt")}});
            if (text(data,"type") == "box") data = phone.receive(text(data,"packet"));
            if (text(data,"type") == type) return data;
        }
        throw std::runtime_error("missing " + type);
    };
    const auto qr = grants.invite({(root / "Allowed").string()},now());
    auto first = phone.connect(text(qr,"host"),text(qr,"key"));
    send(first);
    auto code = phone.confirm(text(receive("link"),"packet"));
    auto greeting = hello();
    greeting["invite"] = text(qr,"invite");
    send(phone.send(greeting));
    for (int i = 0; i < 60 && !db.get("invite").contains("code"); ++i)
        std::this_thread::sleep_for(25ms);
    ASSERT_TRUE(grants.approve(code,now()));
    EXPECT_FALSE(grants.approve(code,now()));
    ASSERT_TRUE(allowed(receive("welcome"),"chat"));
    send(phone.send({{"type","list"}}));
    auto catalog = receive("catalog");
    ASSERT_EQ(catalog.at("workspaces").size(),1u);
    auto project = text(catalog.at("workspaces").front(),"id");
    ASSERT_FALSE(project.empty());
    EXPECT_EQ(catalog.dump().find("hidden_fixture"),std::string::npos);
    send(phone.send({{"type","watch"},{"watch","test"},{"session","hidden_fixture"},{"workspace",project}}));
    EXPECT_EQ(text(receive("error"),"error"),"denied");
    send(phone.send({{"type","send"},{"operation",randomId()},{"workspace",project},
                     {"session","hidden_fixture"},{"text","unauthorized"}}));
    EXPECT_EQ(text(receive("ack"),"state"),"rejected");
    send(phone.send({{"type","create"},{"operation",randomId()},{"workspace",project},
                     {"cwd",root.string()},{"text","unauthorized"}}));
    EXPECT_EQ(text(receive("ack"),"state"),"rejected");
    send(phone.send({{"type","watch"},{"watch","test"},{"session","desktop_fixture"},{"workspace",project}}));
    auto snapshot = receive("snapshot");
    EXPECT_NE(snapshot.dump().find("APPROVE_FIXTURE"),std::string::npos);
    EXPECT_EQ(snapshot.dump().find("<request-context>"),std::string::npos);
    auto op = randomId();
    Json request = {{"type","create"},{"operation",op},{"workspace",project},{"text","CHECK_ONCE"}};
    send(phone.send(request));
    auto reply = receive("ack");
    ASSERT_EQ(text(reply,"state"),"committed");
    send(phone.send(request));
    EXPECT_EQ(receive("ack"),reply);
    request["text"] = "conflict";
    send(phone.send(request));
    EXPECT_EQ(text(receive("ack"),"error"),"operation_conflict");
    EXPECT_TRUE(grants.revoke(text(first,"key")));
    EXPECT_EQ(text(receive("error"),"error"),"revoked");
    socket.close();
}
} // namespace
} // namespace acecode::daemon
#endif
