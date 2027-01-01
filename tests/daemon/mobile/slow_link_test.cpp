#ifdef ACECODE_ENABLE_MOBILE_REMOTE
// 家里上行慢的时候经中继往手机送文件。中继是假的(只转发),手机端的加密、电脑端的 serve_relay 都是真的。
#include "daemon/mobile/relay.hpp"
#include "test_support/daemon/mobile_local_host.hpp"
#include "test_support/network/crow_test_server.hpp"
#include <ace_host/local_pairing.hpp>
#include <ace_mobile/ticket.hpp>
#include <ace_mobile/transport.hpp>
#include <asio.hpp>
#include <condition_variable>
#include <deque>
#include <fstream>

namespace acecode::daemon {
namespace {
// 只认一台电脑和一部手机的中继。手机就是用例自己,不经过网络。
struct FakeRelay {
    crow::SimpleApp app;
    std::mutex mutex;
    std::condition_variable arrived;
    std::deque<std::string> inbox;
    crow::websocket::connection* computer = nullptr;
    bool dropped = false;
    size_t carried = 0; // 电脑发来的总字节数。
    explicit FakeRelay(bool binary) {
        app.websocket_max_payload(9 * 1024 * 1024);
        CROW_WEBSOCKET_ROUTE(app, "/mobile/v1")
            .onmessage([this, binary](crow::websocket::connection& conn, const std::string& data, bool) {
                const auto frame = isRecord(data) ? Json{{"type", "box"}} : Json::parse(data);
                std::lock_guard<std::mutex> lock(mutex);
                carried += data.size();
                if (text(frame, "type") == "host") {
                    computer = &conn;
                    conn.send_text(Json{{"type", "ready"}, {"binary", binary}}.dump());
                } else if (text(frame, "type") == "ping") {
                    conn.send_text(R"({"type":"pong"})");
                    return;
                } else if (text(frame, "type") != "receipt") {
                    inbox.push_back(data);
                }
                arrived.notify_all();
            })
            .onclose([this](crow::websocket::connection&, const std::string&, uint16_t) {
                std::lock_guard<std::mutex> lock(mutex);
                computer = nullptr;
                dropped = true;
                arrived.notify_all();
            });
    }
    bool registered() {
        std::unique_lock<std::mutex> lock(mutex);
        return arrived.wait_for(lock, 5s, [this] { return computer != nullptr; });
    }
    // 手机发来的一条,补上连接编号转给电脑。
    void send(const std::string& record) {
        auto envelope = readEnvelope(record);
        envelope["route"] = std::string(32, 'a');
        std::lock_guard<std::mutex> lock(mutex);
        if (!computer) return;
        if (isRecord(record)) computer->send_binary(writeEnvelope(envelope));
        else computer->send_text(writeEnvelope(envelope));
    }
    // 电脑断线或 20 秒没动静时抛异常。
    std::string receive() {
        std::unique_lock<std::mutex> lock(mutex);
        if (!arrived.wait_for(lock, 20s, [this] { return !inbox.empty() || dropped; })) throw std::runtime_error("silence");
        if (inbox.empty()) throw std::runtime_error("the computer was cut off");
        auto frame = std::move(inbox.front());
        inbox.pop_front();
        return frame;
    }
};

// 电脑到中继之间的一段慢路:往上大约 300 KB/s,往下不限。
class SlowUplink {
public:
    explicit SlowUplink(uint16_t target) : acceptor_(context_), near_(context_), far_(context_) {
        acceptor_.open(asio::ip::tcp::v4());
        acceptor_.set_option(asio::socket_base::receive_buffer_size(16 * 1024));
        acceptor_.bind({asio::ip::address_v4::loopback(), 0});
        acceptor_.listen();
        port = acceptor_.local_endpoint().port();
        up_ = JoiningThread([this, target] {
            asio::error_code ec;
            acceptor_.accept(near_, ec);
            if (!ec) far_.connect({asio::ip::address_v4::loopback(), target}, ec);
            if (ec) return;
            down_ = JoiningThread([this] { pump(far_, near_, 0ms); });
            pump(near_, far_, 50ms);
        });
    }
    ~SlowUplink() {
        asio::error_code ec;
        acceptor_.close(ec);
        for (auto* socket : {&near_, &far_}) {
            socket->shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            socket->close(ec);
        }
        up_.join();
        down_.join();
    }
    uint16_t port = 0;
private:
    static void pump(asio::ip::tcp::socket& from, asio::ip::tcp::socket& to, std::chrono::milliseconds rest) {
        std::vector<char> data(16 * 1024);
        asio::error_code ec;
        while (!ec) {
            const auto count = from.read_some(asio::buffer(data), ec);
            if (ec) break;
            asio::write(to, asio::buffer(data.data(), count), ec);
            if (rest.count()) std::this_thread::sleep_for(rest);
        }
        asio::error_code ignored;
        to.shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
    }
    asio::io_context context_;
    asio::ip::tcp::acceptor acceptor_;
    asio::ip::tcp::socket near_, far_;
    JoiningThread up_, down_;
};

// 让模型在一个新会话里写出文件,等它出现在产物里,再在磁盘上换成要的大小。大内容不经过模型:
// 它会占满上下文,先压缩一次才轮到产物列表,机器忙的时候 5 秒等不到。
struct Produced { std::string workspace, session, body; };

class MobileSlowLink : public MobileLocalHost {
protected:
    Produced produce(SessionBridge& bridge, size_t size) {
        Produced made;
        while (made.body.size() < size) made.body += std::to_string(made.body.size()) + "\n";
        const auto path = (std::filesystem::path(project) / "cover.md").string();
        model->push_tool_call("file_write", Json{{"file_path", path}, {"content", "draft"}}.dump());
        model->push_text("done");
        ask(bridge, {{"type", "list"}});
        made.workspace = digest(project).substr(0, 32);
        made.session = text(ask(bridge, {{"type", "create"}, {"operation", randomId()}, {"workspace", made.workspace},
                                         {"mode", "yolo"}, {"text", "draw"}}), "created");
        ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", made.workspace}, {"session", made.session}});
        listed = wait(bridge, [](const Json& frame) { return text(frame, "type") == "outputs" && !frame.at("files").empty(); });
        std::ofstream(path, std::ios::binary) << made.body;
        return made;
    }
    Json listed;
};

// 触发场景:家里上行只有约 300 KB/s,手机经中继点开一张 400 KB 的图。分别是旧中继(只认文本)和新中继。
// 期望行为:连接一直在,取到的内容与磁盘逐字节相同;新中继上走的字节和文件差不多大。以前一块编码后约 1 MB,
// 1 秒发不完电脑就自己断开,手机上永远是「重新下载」;而且一路两次转成文本,流量是文件的 2.7 倍。
class MobileSlowRelay : public MobileSlowLink, public testing::WithParamInterface<bool> {};
TEST_P(MobileSlowRelay, FileArrivesOverASlowUplink) {
    Produced made;
    {
        SessionBridge bridge(services(), everything());
        made = produce(bridge, 400 * 1024);
    }
    LocalPairing local(*database);
    local.standard(standardRelay);
    const auto screen = randomId();
    local.begin(screen, true, now());
    local.announce({{"name", "Studio"}});
    ASSERT_TRUE(local.publishRemote(now()));
    ASSERT_EQ(text(local.status(screen, {}, now()), "state"), "opening");
    const auto offer = local.offer(now());
    local.placed(text(offer, "find"));
    const auto code = text(local.status(screen, {}, now()).at("invitation"), "code");
    const auto scanned = Ticket(code).open(text(offer, "packet"), now());

    FakeRelay relay(GetParam());
    test::CrowTestServer server_(relay.app);
    SlowUplink uplink(server_.port());
    const auto identity = database->get("config");
    JoiningThread host([&](StopToken stop) {
        RelayEvents events;
        events.wanted = [] { return true; };
        serve_relay(stop, services(), identity, {"ws://127.0.0.1:" + std::to_string(uplink.port) + "/mobile/v1", "", "", true}, events);
    });
    ASSERT_TRUE(relay.registered());

    // 和手机 App 走同一份核心代码:自己认出对方会不会收发原样的字节。
    PhoneTransport phone(Identity::generate());
    const auto send = [&](const Json& frame) { relay.send(phone.sealed(frame.dump())); };
    const auto until = [&](const std::string& type) {
        while (true) {
            const auto record = relay.receive();
            auto frame = unpack(phone.opened(isRecord(record) ? record : text(Json::parse(record), "packet")));
            if (text(frame, "type") == type) return frame;
        }
    };
    relay.send(phone.connect(text(scanned, "host"), text(scanned, "key")).dump());
    phone.confirm(text(Json::parse(relay.receive()), "packet"));
    auto greeting = hello();
    greeting["invite"] = scanned.at("invite");
    send(greeting);
    EXPECT_EQ(allowed(until("welcome"), "binary"), GetParam());
    send({{"type", "list"}});
    until("catalog");
    send({{"type", "watch"}, {"watch", "w"}, {"workspace", made.workspace}, {"session", made.session}});
    const auto file = text(until("outputs").at("files").at(0), "id");
    const auto before = relay.carried;
    std::string received;
    while (received.size() < made.body.size()) {
        send({{"type", "fetch"}, {"watch", "w"}, {"file", file}, {"offset", received.size()}});
        const auto piece = until("file");
        ASSERT_TRUE(text(piece, "error").empty()) << text(piece, "error");
        received += contents(piece);
    }
    EXPECT_TRUE(received == made.body);
    const auto cost = static_cast<double>(relay.carried - before) / static_cast<double>(made.body.size());
    if (GetParam()) EXPECT_LT(cost, 1.1);
    else EXPECT_GT(cost, 2.5);
}
INSTANTIATE_TEST_SUITE_P(Relay, MobileSlowRelay, testing::Bool(),
                         [](const auto& info) { return info.param ? "Binary" : "TextOnly"; });

// 触发场景:手机隔了 2 秒多才要下一块(路很慢),之后又都是马上就要。
// 期望行为:先把一块减半,快起来再翻倍,最大不超过协议写的 384 KB。
TEST_F(MobileSlowLink, PiecesFollowTheSpeedOfTheLink) {
    SessionBridge bridge(services(), everything());
    const auto made = produce(bridge, 1200 * 1024);
    const auto file = text(listed.at("files").at(0), "id");
    size_t offset = 0;
    const auto next = [&] {
        const auto size = contents(ask(bridge, {{"type", "fetch"}, {"watch", "w"}, {"file", file}, {"offset", offset}})).size();
        offset += size;
        return size / 1024;
    };
    EXPECT_EQ(next(), 64u);
    std::this_thread::sleep_for(2100ms);
    EXPECT_EQ(next(), 32u);
    for (const size_t size : {64u, 128u, 256u, 384u}) EXPECT_EQ(next(), size);
    // 播放器只差一小段时,手机说要多少就给多少。
    EXPECT_EQ(contents(ask(bridge, {{"type", "fetch"}, {"watch", "w"}, {"file", file}, {"offset", 5}, {"length", 10}})), made.body.substr(5, 10));
}

// 触发场景:手机刚重连,会话一打开就接着取文件,这时产物列表还没重新发出去。
// 期望行为:照样取得到。以前回「denied」,手机当成下载失败。
TEST_F(MobileSlowLink, FileIsServedRightAfterReconnecting) {
    Produced made;
    {
        SessionBridge bridge(services(), everything());
        made = produce(bridge, 1000);
    }
    SessionBridge again(services(), everything());
    ask(again, {{"type", "list"}});
    ask(again, {{"type", "watch"}, {"watch", "w"}, {"workspace", made.workspace}, {"session", made.session}});
    const auto piece = ask(again, {{"type", "fetch"}, {"watch", "w"}, {"file", text(listed.at("files").at(0), "id")}, {"offset", 0}});
    EXPECT_EQ(contents(piece), made.body) << text(piece, "error");
}
} // namespace
} // namespace acecode::daemon
#endif
