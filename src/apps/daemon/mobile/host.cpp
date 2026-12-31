#include "host.hpp"
#include "lan.hpp"
#include "relay.hpp"
#include "sessions.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "utils/logger.hpp"
#include <chrono>
#include <cstdlib>

namespace acecode::daemon {
namespace {
using namespace std::chrono_literals;
using namespace ace::mobile;

void connect_host(StopToken stop, const BridgeServices& services, const Json& config) {
    // A cloud computer may reach the relay by another name than its phones do.
    const bool cloud = flag(config,"cloud");
    RelayRoute route{text(config,"dial",text(config,"relay")),text(config,"access"),text(config,"ca"),false};
    route.plain = cloud && route.dial.rfind("ws://",0) == 0;
    RelayEvents events;
    events.notify = true;
    events.wanted = [&services, &config, cloud] {
        return services.database.get("config") == config &&
            (cloud || services.registry.default_permission_mode() != PermissionMode::Yolo);
    };
    serve_relay(stop,services,config,route,events);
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
        remote_ = JoiningThread([&registry, &client, &server, home](StopToken stop) {
            serve_remote_phones(stop, registry, client, server, home);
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
    remote_.request_stop();
    local_.join();
    remote_.join();
    worker_.join();
}
} // namespace acecode::daemon
