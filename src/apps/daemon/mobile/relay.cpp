#include "relay.hpp"
#include "lan_identity.hpp"
#include "notifications.hpp"
#include "network/websocket_client.hpp"
#include "platform/process/unique_resources.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "utils/logger.hpp"
#include <ace_host/local_pairing.hpp>
#include <ace_host/router.hpp>
#include <fcntl.h>
#include <sys/file.h>
#include <algorithm>
#include <chrono>

namespace acecode::daemon {
using namespace std::chrono_literals;
using namespace ace::mobile;
namespace {
// Several daemons may share a data directory. The relay knows a computer once,
// so one of them speaks for it until it goes away.
platform::UniqueFd remote_lease(const std::string& home) {
    const auto path = Database::file(home,Database::Scope::LocalNetwork).replace_filename("remote.lock");
    platform::UniqueFd fd(::open(path.c_str(),O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW,0600));
    if (fd && ::flock(fd.get(),LOCK_EX | LOCK_NB) != 0) fd.reset();
    return fd;
}
} // namespace

bool serve_relay(StopToken stop, const BridgeServices& services, const Json& identity,
                 const RelayRoute& route, const RelayEvents& events) {
    auto& db = services.database;
    network::WebSocketClient socket;
    network::WebSocketConnectOptions opts;
    opts.url = route.dial;
    opts.use_proxy = false;
    opts.max_message_bytes = maxMessageBytes * 2 + 2048;
    opts.connect_timeout = 3s;
    // Plain ws:// exists only for a relay on a private network. Records are
    // sealed between phone and daemon, the relay never sees their content.
    if (route.plain ? !socket.connect(opts,nullptr) : !socket.connect_verified(opts,route.ca,nullptr)) return false;
    HostRouter router(db,identity,[services](const Json& grant) {
        return std::make_unique<SessionBridge>(services,grant);
    });
    auto send = [&](const Json& packet) {
        return socket.send_text(packet.dump(),1000ms,nullptr);
    };
    if (!send({{"type","host"},{"host",text(identity,"host")},{"access",route.access}})) return false;
    auto heartbeat = std::chrono::steady_clock::now();
    auto last_input = heartbeat;
    auto next = heartbeat;
    auto check = heartbeat;
    Notifications notifications;
    auto notify = heartbeat;
    bool ready = false;
    while (!stop.stop_requested()) {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_input > 50s) return ready;
        if (now >= check) {
            if (!events.wanted()) return ready;
            if (ready && events.registered) events.registered();
            check = now + 250ms;
        }
        if (events.notify && now >= notify) {
            notifications.check(services.registry,services.client,db);
            notify = now + 1s;
        }
        if (now - heartbeat > 20s) {
            if (!send({{"type","ping"}})) return ready;
            heartbeat = now;
        }
        if (now >= next) {
            for (auto& item : router.poll()) if (stop.stop_requested() || !send(item)) return ready;
            next = now + 50ms;
        }
        network::WebSocketMessage input;
        auto status = socket.receive(input,50ms,nullptr);
        if (status == network::WebSocketRecv::Timeout) continue;
        if (status != network::WebSocketRecv::Message) return ready;
        last_input = now;
        auto envelope = Json::parse(input.data);
        if (text(envelope,"type") == "ready") ready = true;
        for (auto& item : router.receive(envelope)) if (stop.stop_requested() || !send(item)) return ready;
    }
    return ready;
}

void serve_remote_phones(StopToken stop, SessionRegistry& registry, LocalSessionClient& client,
                         web::WebServer& server, const std::string& home) {
    constexpr auto scope = Database::Scope::LocalNetwork;
    MobileJobs jobs; // Outlives every connection below.
    std::string state;
    // Each distinct state once: a computer may stay offline for days.
    const auto note = [&state](const std::string& now) {
        if (state != now) LOG_INFO("[mobile] relay " + now);
        state = now;
    };
    auto pause = 2s;
    while (!stop.stop_requested()) {
        try {
            if (std::filesystem::is_regular_file(Database::file(home,scope))) {
                Database db(home,scope);
                LocalPairing local(db);
                platform::UniqueFd lease;
                while (!stop.stop_requested()) {
                    const auto remote = local.remote();
                    // Nobody to answer: leave no connection open.
                    if (remote.empty() || !local.needed(now())) {
                        lease.reset();
                        if (stop.wait_for(300ms)) return;
                        continue;
                    }
                    if (!lease && !(lease = remote_lease(home))) {
                        if (stop.wait_for(2s)) return;
                        continue;
                    }
                    local.announce({{"name",computer_name()}});
                    const auto identity = db.get("config");
                    RelayEvents events;
                    events.wanted = [&db, &local, &remote, &identity] {
                        const auto config = db.get("config");
                        return local.needed(now()) && local.remote() == remote &&
                            text(config,"host") == text(identity,"host") && text(config,"seed") == text(identity,"seed");
                    };
                    events.registered = [&note, &local] {
                        note("registered");
                        local.publishRemote(now());
                    };
                    const bool accepted = serve_relay(stop,{registry,client,server,db,jobs},identity,
                                                      {text(remote,"url"),text(remote,"access"),"",false},events);
                    if (stop.stop_requested()) return;
                    if (accepted) pause = 2s;
                    if (!events.wanted()) continue;
                    note(accepted ? "disconnected" : "unavailable");
                    // An open pairing panel does not wait for the next attempt.
                    const auto next = std::chrono::steady_clock::now() + pause;
                    do {
                        if (stop.wait_for(1s)) return;
                    } while (std::chrono::steady_clock::now() < next && !local.waiting(now()));
                    pause = std::min(pause * 2,32s);
                }
            }
        } catch (const std::exception& error) {
            note(std::string("failed: ") + error.what());
        }
        if (stop.wait_for(2s)) return;
    }
}
} // namespace acecode::daemon
