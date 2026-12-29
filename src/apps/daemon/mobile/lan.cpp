#include "lan.hpp"
#include "sessions.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "utils/logger.hpp"
#include <ace_host/local_pairing.hpp>
#include <asio.hpp>
#include <ifaddrs.h>
#include <net/if.h>
#include <array>
#include <chrono>
#include <map>
#include <optional>

namespace acecode::daemon {
namespace {
using namespace ace::mobile;
using namespace std::chrono_literals;
using asio::ip::tcp;
using IPv4 = asio::ip::address_v4;
using Clock = std::chrono::steady_clock;
constexpr size_t frame_limit = maxMessageBytes * 2 + 2048;

bool private_ip(uint32_t ip) {
    return ip >> 24 == 10 || ip >> 20 == 0xac1 || ip >> 16 == 0xc0a8;
}

struct Network {
    IPv4 ip;
    uint32_t mask;

    bool contains(IPv4 address) const {
        return private_ip(address.to_uint()) && (address.to_uint() & mask) == (ip.to_uint() & mask);
    }
};

std::optional<Network> network_interface() {
    ifaddrs* raw = nullptr;
    if (getifaddrs(&raw) != 0) return {};
    std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> list(raw, freeifaddrs);
    for (auto* item = list.get(); item; item = item->ifa_next) {
        if (!item->ifa_addr || !item->ifa_netmask || item->ifa_addr->sa_family != AF_INET ||
            !(item->ifa_flags & IFF_UP) || !(item->ifa_flags & IFF_RUNNING) ||
            std::string_view(item->ifa_name).substr(0,2) != "en") continue;
        const auto ip = ntohl(reinterpret_cast<sockaddr_in*>(item->ifa_addr)->sin_addr.s_addr);
        const auto mask = ntohl(reinterpret_cast<sockaddr_in*>(item->ifa_netmask)->sin_addr.s_addr);
        if (mask && private_ip(ip)) return Network{IPv4(ip),mask};
    }
    return {};
}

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
        const auto body = Json{{"type",frame.at("type")},{"packet",frame.at("packet")}}.dump();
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
            auto frame = Json::parse(input.begin()+4,input.begin()+4+length);
            input.erase(0,4+length);
            if (text(frame,"type") != (started ? "box" : "phone") ||
                (!started && text(frame,"host") != host)) return false;
            Json envelope = {{"type",frame.at("type")},{"packet",text(frame,"packet")},{"route",route}};
            if (!started) envelope["key"] = text(frame,"key");
            started = true;
            deadline = Clock::now() + 65s;
            for (const auto& reply : router.receive(envelope)) queue(reply);
        }
        return true;
    }
};

void listen_local(StopToken stop, SessionRegistry& registry, LocalSessionClient& client,
                  Database& db, const Network& network) {
    LocalPairing local(db);
    const auto config = db.get("config");
    const auto host = text(config,"host");
    asio::io_context context;
    tcp::acceptor listener(context);
    listener.open(tcp::v4());
    listener.set_option(tcp::acceptor::reuse_address(true));
    listener.bind({network.ip,config.value("port",uint16_t(0))});
    listener.listen(8);
    listener.non_blocking(true);
    const auto port = listener.local_endpoint().port();
    const auto url = "ace-lan://" + network.ip.to_string() + ":" + std::to_string(port) + "/mobile/v1";
    HostRouter router(db,config,[registry_ref = std::ref(registry), client_ref = std::ref(client),
                                 db_ref = std::ref(db)](const Json& projects, const std::string& grant) {
        return std::make_unique<SessionBridge>(registry_ref.get(),client_ref.get(),db_ref.get(),projects,grant);
    });
    std::map<std::string,Peer> peers;
    auto check = Clock::now(), scan = check, poll = check;
    while (!stop.stop_requested()) {
        const auto tick = Clock::now();
        if (tick >= check) {
            if (!local.needed(now()) || text(db.get("config"),"host") != host) return;
            local.publish(url,port,now());
            check = tick + 200ms;
        }
        if (tick >= scan) {
            auto current = network_interface();
            if (!current || current->ip != network.ip || current->mask != network.mask) return;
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
            for (const auto& frame : router.poll()) {
                auto it = peers.find(text(frame,"route"));
                if (it != peers.end()) it->second.queue(frame);
            }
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
                        const std::string& home) {
    constexpr auto scope = Database::Scope::LocalNetwork;
    while (!stop.stop_requested()) {
        try {
            if (std::filesystem::is_regular_file(Database::file(home,scope))) {
                Database db(home,scope);
                while (!stop.stop_requested()) {
                    // MobileHost already rejected --dangerous. The desktop's
                    // default for new sessions does not apply to phones, which
                    // create in Default and check the actual session on access.
                    if (LocalPairing(db).needed(now())) {
                        if (auto network = network_interface()) listen_local(stop,registry,client,db,*network);
                    }
                    if (stop.wait_for(300ms)) return;
                }
            }
        } catch (...) {
            LOG_WARN("[mobile] local connection unavailable");
            if (stop.wait_for(2s)) return;
        }
        if (stop.wait_for(400ms)) break;
    }
}
} // namespace acecode::daemon
