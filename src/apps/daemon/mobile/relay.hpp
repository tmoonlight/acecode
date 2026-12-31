#pragma once
#include "sessions.hpp"
#include "utils/joining_thread.hpp"
#include <functional>
#include <string>

namespace acecode::daemon {
// One outbound registration with a relay. Phones that ask the relay for this
// computer are answered here, records stay sealed between phone and daemon.
struct RelayRoute {
    std::string dial, access, ca;
    bool plain = false; // ws:// on a private network, cloud computers only.
};
struct RelayEvents {
    std::function<bool()> wanted;     // Checked four times a second.
    std::function<void()> registered; // Repeated while the relay holds this computer.
    bool notify = false;
};
// Returns when the connection ended, with whether the relay had accepted it.
bool serve_relay(StopToken, const BridgeServices&, const Json& identity, const RelayRoute&, const RelayEvents&);

// The user's own computer away from home: the phones, grants and identity of
// the local network, through the relay in the same database.
void serve_remote_phones(StopToken, SessionRegistry&, LocalSessionClient&, web::WebServer&, const std::string& home);
} // namespace acecode::daemon
