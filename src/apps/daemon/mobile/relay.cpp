#include "relay.hpp"
#include "lan_identity.hpp"
#include "notifications.hpp"
#include "relay_pass.hpp"
#include "network/websocket_client.hpp"
#include "platform/process/unique_resources.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "utils/logger.hpp"
#include "web/server.hpp"
#include <ace_host/local_pairing.hpp>
#include <ace_host/router.hpp>
#include <ace_mobile/ticket.hpp>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#endif
#include <algorithm>
#include <chrono>
#include <cstdlib>

namespace acecode::daemon {
using namespace std::chrono_literals;
using namespace ace::mobile;
namespace {
// Several daemons may share a data directory. The relay knows a computer once,
// so one of them speaks for it until it goes away.
#ifdef _WIN32
using Lease = platform::UniqueHandle;
Lease remote_lease(const std::string& home) {
    const auto path = Database::file(home,Database::Scope::LocalNetwork).replace_filename("remote.lock");
    Lease file(::CreateFileW(path.c_str(),GENERIC_READ | GENERIC_WRITE,FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    // Locked bytes cannot be read here. This one lies far behind the end, so
    // the data directory can still be copied to another place.
    OVERLAPPED position{};
    position.OffsetHigh = 1;
    if (file && !::LockFileEx(file.get(),LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&position)) file.reset();
    return file;
}
#else
using Lease = platform::UniqueFd;
Lease remote_lease(const std::string& home) {
    const auto path = Database::file(home,Database::Scope::LocalNetwork).replace_filename("remote.lock");
    Lease fd(::open(path.c_str(),O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW,0600));
    if (fd && ::flock(fd.get(),LOCK_EX | LOCK_NB) != 0) fd.reset();
    return fd;
}
#endif

// Test rigs name their own relay, or "off", and never meet the real one.
std::string standard_relay() {
    const auto* other = std::getenv("ACECODE_MOBILE_RELAY");
    return other ? other : standardRelay;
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
    std::string reason;
    if (route.plain ? !socket.connect(opts,&reason) : !socket.connect_verified(opts,route.ca,&reason)) {
        if (events.unreachable) events.unreachable(reason);
        return false;
    }
    HostRouter router(db,identity,[services](const Json& grant) {
        return std::make_unique<SessionBridge>(services,grant);
    });
    auto send = [&](const Json& packet) {
        return socket.send_text(packet.dump(),1000ms,nullptr);
    };
    std::string pass = events.pass ? events.pass() : "";
    Json hello = {{"type","host"},{"host",text(identity,"host")},{"access",route.access}};
    if (!pass.empty()) hello["pass"] = pass;
    if (!send(hello)) return false;
    auto heartbeat = std::chrono::steady_clock::now();
    auto last_input = heartbeat;
    auto next = heartbeat;
    auto check = heartbeat;
    Notifications notifications;
    auto notify = heartbeat;
    bool ready = false, passes = false;
    std::string held; // The invitation this connection left with the relay.
    while (!stop.stop_requested()) {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_input > 50s) return ready;
        if (now >= check) {
            if (!events.wanted()) {
                // Perhaps the last phone was just revoked. It forgets this
                // computer only when it is told.
                for (auto& item : router.poll()) if (!send(item)) break;
                return ready;
            }
            if (ready && events.registered) events.registered();
            // Signed in or out meanwhile, or the pass was renewed.
            if (passes && events.pass) {
                if (auto latest = events.pass(); latest != pass) {
                    pass = std::move(latest);
                    if (!send({{"type","pass"},{"pass",pass}})) return ready;
                }
            }
            if (ready && events.offer) {
                const auto offer = events.offer();
                if (const auto find = text(offer,"find"); find != held) {
                    Json frame = {{"type","offer"}};
                    if (!find.empty()) frame.update({{"id",find},{"packet",text(offer,"packet")}});
                    if (!send(frame)) return ready;
                    held = find;
                }
            }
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
        if (status != network::WebSocketRecv::Message) {
            const auto why = socket.close_reason();
            if (events.refused && (why == "account" || why == "full")) events.refused(why);
            return ready;
        }
        last_input = now;
        auto envelope = Json::parse(input.data);
        if (text(envelope,"type") == "ready") {
            ready = true;
            passes = envelope.contains("account"); // Older relays know none.
        }
        if (text(envelope,"type") == "offered" && events.offered) events.offered(text(envelope,"id"));
        for (auto& item : router.receive(envelope)) if (stop.stop_requested() || !send(item)) return ready;
    }
    return ready;
}

void serve_remote_phones(StopToken stop, SessionRegistry& registry, LocalSessionClient& client,
                         web::WebServer& server, const std::string& home) {
    constexpr auto scope = Database::Scope::LocalNetwork;
    MobileJobs jobs; // Outlives every connection below.
    RelayPassKeeper keeper([&server](const std::string& host) { return server.relay_pass(host); });
    std::string state;
    // Each distinct state once: a computer may stay offline for days.
    const auto note = [&state](const std::string& now, const std::string& reason = {}) {
        if (state != now) LOG_INFO("[mobile] relay " + now + (reason.empty() ? "" : ": " + reason));
        state = now;
    };
    auto pause = 2s;
    while (!stop.stop_requested()) {
        try {
            if (std::filesystem::is_regular_file(Database::file(home,scope))) {
                Database db(home,scope);
                LocalPairing local(db);
                Lease lease;
                if (const auto url = standard_relay(); url != "off") local.standard(url);
                while (!stop.stop_requested()) {
                    const auto remote = local.remote();
                    // Nobody to answer: leave no connection open.
                    if (remote.empty() || !local.needed(now())) {
                        lease.reset();
                        keeper.want("");
                        if (stop.wait_for(300ms)) return;
                        continue;
                    }
                    if (!lease && !(lease = remote_lease(home))) {
                        if (stop.wait_for(2s)) return;
                        continue;
                    }
                    local.announce({{"name",computer_name()}});
                    const auto identity = db.get("config");
                    // Accounts live at the standard relay, others are their owner's.
                    keeper.want(flag(remote,"standard") ? text(identity,"host") : "");
                    keeper.settle(stop,4s);
                    RelayEvents events;
                    events.pass = [&keeper] { return keeper.current().value; };
                    events.refused = [&keeper, &note, &local](const std::string& why) {
                        note("refused",why);
                        // Signed in, but the account service did not answer: that is
                        // a matter of the network, as which the panel reports it.
                        if (why == "full" || !keeper.current().signed_in) local.refuse(why,now());
                    };
                    events.wanted = [&db, &local, &remote, &identity] {
                        const auto config = db.get("config");
                        return local.needed(now()) && local.remote() == remote &&
                            text(config,"host") == text(identity,"host") && text(config,"seed") == text(identity,"seed");
                    };
                    events.registered = [&note, &local] {
                        note("registered");
                        local.publishRemote(now());
                    };
                    events.offer = [&local] { return local.offer(now()); };
                    events.offered = [&local](const std::string& find) { local.placed(find); };
                    events.unreachable = [&note](const std::string& reason) { note("unavailable",reason); };
                    const bool accepted = serve_relay(stop,{registry,client,server,db,jobs},identity,
                                                      {text(remote,"url"),text(remote,"access"),text(remote,"ca"),false},events);
                    if (stop.stop_requested()) return;
                    if (accepted) pause = 2s;
                    if (!events.wanted()) continue;
                    // Another daemon of this computer may be the one that is signed in.
                    if (state == "refused") lease.reset();
                    else note(accepted ? "disconnected" : "unavailable");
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
