#include "lan.hpp"
#include "lan_identity.hpp"
#include "machine.hpp"
#include "sessions.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "utils/logger.hpp"
#include <ace_host/local_pairing.hpp>
#include <ace_mobile/record.hpp>
#include <asio.hpp>
#include <array>
#include <chrono>
#include <cstring>
#include <map>
#ifdef _WIN32
#include <random>
#endif

namespace acecode::daemon {
namespace {
using namespace ace::mobile;
using namespace std::chrono_literals;
using asio::ip::tcp;
using Clock = std::chrono::steady_clock;
constexpr size_t frame_limit = maxMessageBytes * 2 + 2048;

bool blocked(const asio::error_code& ec) {
    return ec == asio::error::would_block || ec == asio::error::try_again;
}

// One nonblocking event loop owns every stream and the router. A phone can
// submit only its own handshake and encrypted boxes, never routing commands.
struct Peer {
    explicit Peer(tcp::socket socket) : stream(std::move(socket)) {}
    tcp::socket stream;
    std::string input, output;
    bool started = false, closing = false;
    Clock::time_point deadline = Clock::now() + 15s;

    void queue(const Json& frame) {
        if (text(frame,"type") == "drop") {
            closing = true;
            return;
        }
        const auto body = writeEnvelope({{"type",frame.at("type")},{"packet",frame.at("packet")}});
        if (body.size() > frame_limit || output.size() + body.size() > 2 * frame_limit) {
            closing = true;
            output.clear();
            return;
        }
        auto length = htonl(static_cast<uint32_t>(body.size()));
        output.append(reinterpret_cast<const char*>(&length),sizeof(length));
        output += body;
    }

    bool step(const std::string& route, const std::string& host, HostRouter& router) {
        if (Clock::now() >= deadline) return false;
        asio::error_code ec;
        if (!output.empty()) {
            auto count = stream.write_some(asio::buffer(output),ec);
            if (ec && !blocked(ec)) return false;
            output.erase(0,count);
        }
        if (closing) return !output.empty();
        std::array<char,16384> chunk;
        auto count = stream.read_some(asio::buffer(chunk),ec);
        if (ec && !blocked(ec)) return false;
        input.append(chunk.data(),count);
        for (int i = 0; i < 8 && input.size() >= 4 && !closing; ++i) {
            uint32_t header;
            std::memcpy(&header,input.data(),4);
            size_t length = ntohl(header);
            if (length > (started ? frame_limit : 4096)) return false;
            if (input.size() < length + 4) break;
            if (!length) {
                if (!started) return false;
                deadline = Clock::now() + 65s;
                input.erase(0,4);
                continue;
            }
            auto frame = readEnvelope({input.data()+4,length});
            input.erase(0,4+length);
            if (text(frame,"type") != (started ? "box" : "phone") ||
                (!started && text(frame,"host") != host)) return false;
            Json envelope = {{"type",frame.at("type")},{"packet",frame.at("packet")},{"route",route}};
            if (!started) envelope["key"] = text(frame,"key");
            started = true;
            deadline = Clock::now() + 65s;
            for (const auto& reply : router.receive(envelope)) queue(reply);
        }
        return true;
    }
};

// port is the one phones already know, 0 when there is none yet.
void bind_listener(tcp::acceptor& listener, asio::ip::address_v4 ip, uint16_t port) {
#ifdef _WIN32
    // Reusing an address means something else here: a second ACECode would get
    // the same port and take phones away from the first.
    const BOOL alone = TRUE;
    ::setsockopt(listener.native_handle(),SOL_SOCKET,SO_EXCLUSIVEADDRUSE,reinterpret_cast<const char*>(&alone),sizeof(alone));
    // Ports the system would choose lie where Hyper-V and WSL reserve blocks,
    // others after each restart. One kept from there may be refused for good.
    std::random_device random;
    for (int i = 0; !port && i < 20; ++i) {
        asio::error_code ec;
        listener.bind({ip,static_cast<uint16_t>(20000 + random() % 20000)},ec);
        if (!ec) return;
    }
#else
    listener.set_option(tcp::acceptor::reuse_address(true));
#endif
    listener.bind({ip,port});
}

void listen_local(StopToken stop, const BridgeServices& services, const LanNetwork& network) {
    auto& db = services.database;
    LocalPairing local(db);
    const auto config = db.get("config");
    const auto host = text(config,"host");
    asio::io_context context;
    tcp::acceptor listener(context);
    listener.open(tcp::v4());
    bind_listener(listener,network.ip,config.value("port",uint16_t(0)));
    listener.listen(8);
    listener.non_blocking(true);
    const auto port = listener.local_endpoint().port();
    const auto url = [port](const std::string& address) {
        return address.empty() ? address : "ace-lan://" + address + ":" + std::to_string(port) + "/mobile/v1";
    };
    local.announce({{"relay",url(network.ip.to_string())},{"alias",url(lan_host_name())},
                    {"port",port},{"name",computer_name()},{"machine",machine_id()},{"system",system_name()}});
    LOG_INFO("[mobile] listening on the local network port=" + std::to_string(port));
    HostRouter router(db,config,[services](const Json& grant) {
        return std::make_unique<SessionBridge>(services,grant);
    });
    router.carriesBinary(true);
    std::map<std::string,Peer> peers;
    const auto deliver = [&router, &peers] {
        for (const auto& frame : router.poll()) {
            auto it = peers.find(text(frame,"route"));
            if (it != peers.end()) it->second.queue(frame);
        }
    };
    auto check = Clock::now(), scan = check, poll = check;
    while (!stop.stop_requested()) {
        const auto tick = Clock::now();
        if (tick >= check) {
            if (!local.direct() || !local.needed(now()) || text(db.get("config"),"host") != host) {
                // As in serve_relay: a phone that was just revoked has to hear it.
                deliver();
                for (auto& [route, peer] : peers) try { peer.step(route,host,router); } catch (...) {}
                return;
            }
            local.publish(now());
            check = tick + 200ms;
        }
        if (tick >= scan) {
            const auto current = lan_network();
            if (!current || !(*current == network)) return;
            scan = tick + 2s;
        }
        if (peers.size() < 8) {
            asio::error_code ec;
            tcp::socket socket(context);
            listener.accept(socket,ec);
            if (!ec && network.contains(socket.remote_endpoint(ec).address().to_v4()) && !ec) {
                socket.non_blocking(true);
                socket.set_option(tcp::no_delay(true));
                peers.try_emplace(randomId(),std::move(socket));
            }
        }
        if (tick >= poll) {
            deliver();
            poll = tick + 32ms;
        }
        for (auto it = peers.begin(); it != peers.end();) {
            bool alive = false;
            try { alive = it->second.step(it->first,host,router); }
            catch (...) { /* Discard the malformed connection only. */ }
            if (alive) ++it;
            else {
                router.receive({{"type","drop"},{"route",it->first}});
                it = peers.erase(it);
            }
        }
        if (stop.wait_for(peers.empty() ? 80ms : 15ms)) break;
    }
}
} // namespace

void serve_local_phones(StopToken stop, SessionRegistry& registry, LocalSessionClient& client,
                        web::WebServer& server, const std::string& home) {
    constexpr auto scope = Database::Scope::LocalNetwork;
    std::string failure;
    MobileJobs jobs; // Outlives every connection below.
    while (!stop.stop_requested()) {
        try {
            if (std::filesystem::is_regular_file(Database::file(home,scope))) {
                Database db(home,scope);
                while (!stop.stop_requested()) {
                    // MobileHost already rejected --dangerous. Phones choose the
                    // mode of the sessions they create, see SessionBridge::create.
                    // Off unless the owner asked for it: everything goes through
                    // the relay, and Windows never asks about its firewall.
                    if (const LocalPairing local(db); local.direct() && local.needed(now())) {
                        if (const auto network = lan_network())
                            listen_local(stop,{registry,client,server,db,jobs},*network);
                    }
                    if (stop.wait_for(300ms)) return;
                }
            }
        } catch (const std::exception& error) {
            // Retried every two seconds. Another ACECode may own the port for
            // hours, so record each distinct cause once.
            if (failure != error.what()) LOG_WARN(std::string("[mobile] local connection unavailable: ") + error.what());
            failure = error.what();
            if (stop.wait_for(2s)) return;
        }
        if (stop.wait_for(400ms)) break;
    }
}
} // namespace acecode::daemon
