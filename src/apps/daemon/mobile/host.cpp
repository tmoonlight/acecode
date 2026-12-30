#include "host.hpp"
#include "lan.hpp"
#include "notifications.hpp"
#include "sessions.hpp"
#include "network/websocket_client.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "utils/logger.hpp"
#include <ace_host/router.hpp>
#include <chrono>
#include <cstdlib>

namespace acecode::daemon {
namespace {
using namespace std::chrono_literals;
using namespace ace::mobile;

void connect_host(StopToken stop, const BridgeServices& services, const Json& config) {
    auto& registry = services.registry;
    auto& client = services.client;
    auto& db = services.database;
    network::WebSocketClient socket;
    network::WebSocketConnectOptions opts;
    // A cloud computer may reach the relay by another name than its phones do.
    const bool cloud = flag(config,"cloud");
    opts.url = text(config,"dial",text(config,"relay"));
    opts.use_proxy = false;
    opts.max_message_bytes = maxMessageBytes * 2 + 2048;
    opts.connect_timeout = 1500ms;
    // Plain ws:// exists only for a relay on a private network. Records are
    // sealed between phone and daemon, the relay never sees their content.
    if (cloud && opts.url.rfind("ws://",0) == 0 ? !socket.connect(opts,nullptr)
                                                : !socket.connect_verified(opts,text(config,"ca"),nullptr)) return;
    HostRouter router(db,config,[services](const Json& grant) {
        return std::make_unique<SessionBridge>(services,grant);
    });
    auto send = [&](const Json& packet) {
        return socket.send_text(packet.dump(),1000ms,nullptr);
    };
    if (!send({{"type","host"},{"host",text(config,"host")},{"access",text(config,"access")}})) return;
    auto heartbeat = std::chrono::steady_clock::now();
    auto last_input = heartbeat;
    auto next = heartbeat;
    auto check = heartbeat;
    Notifications notifications;
    auto notify = heartbeat;
    while (!stop.stop_requested()) {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_input > 50s) return;
        if (now >= check) {
            if (db.get("config") != config ||
                (!cloud && registry.default_permission_mode() == PermissionMode::Yolo)) return;
            check = now + 250ms;
        }
        if (now >= notify) {
            notifications.check(registry,client,db);
            notify = now + 1s;
        }
        if (now - heartbeat > 20s) {
            if (!send({{"type","ping"}})) return;
            heartbeat = now;
        }
        if (now >= next) {
            for (auto& item : router.poll()) if (stop.stop_requested() || !send(item)) return;
            next = now + 50ms;
        }
        network::WebSocketMessage input;
        auto status = socket.receive(input,50ms,nullptr);
        if (status == network::WebSocketRecv::Timeout) continue;
        if (status != network::WebSocketRecv::Message) return;
        last_input = now;
        auto envelope = Json::parse(input.data);
        for (auto& item : router.receive(envelope)) if (stop.stop_requested() || !send(item)) return;
    }
}
} // namespace

MobileHost::MobileHost(SessionRegistry& registry, LocalSessionClient& client, web::WebServer& server,
                       std::string home, bool dangerous, bool desktop_managed) {
    if (dangerous) return;
    // The injected services are owned by run_worker. Shutdown joins these
    // threads before the registry stops sessions or the web server goes away.
    // Only the desktop has a pairing screen. The integration rig
    // (acecode-mobile/tests/integration/lan.sh) pairs with a plain daemon,
    // which never touches the signed-in desktop account.
    if (desktop_managed || std::getenv("ACECODE_MOBILE_LAN_RIG")) {
        local_ = JoiningThread([&registry, &client, &server, home](StopToken stop) {
            serve_local_phones(stop, registry, client, server, home);
        });
    }
    worker_ = JoiningThread([&registry, &client, &server, home = std::move(home)](StopToken stop) {
        MobileJobs jobs; // Outlives every connection below.
        while (!stop.stop_requested()) {
            try {
                if (std::filesystem::is_regular_file(Database::file(home))) {
                    Database db(home);
                    const auto config = db.get("config");
                    if (flag(config,"enabled") &&
                        (flag(config,"cloud") || registry.default_permission_mode() != PermissionMode::Yolo))
                        connect_host(stop,{registry,client,server,db,jobs},config);
                }
            } catch (...) {
                LOG_WARN("[mobile] connection ended");
            }
            if (stop.wait_for(2s)) break;
        }
    });
}
void MobileHost::stop() {
    worker_.request_stop();
    local_.request_stop();
    local_.join();
    worker_.join();
}
} // namespace acecode::daemon
