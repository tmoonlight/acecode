#pragma once
#include "sessions.hpp"
#include "utils/joining_thread.hpp"
#include <chrono>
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
    std::function<void(const std::string& reason)> unreachable;
    // The pass of the account this computer belongs to, empty without one.
    std::function<std::string()> pass;
    // The relay takes no computer without an account ("account"), the account of
    // the pass has no place left ("full") or was put out ("blocked:<until>").
    std::function<void(const std::string& why)> refused;
    // The invitation the relay should hold for the phone that scans the code,
    // {find, packet} or empty, and that it does.
    std::function<Json()> offer;
    std::function<void(const std::string& find)> offered;
    bool notify = false;
};
// How long a record of this size may take to leave. A piece of a file is a
// megabyte on the wire, which a home uplink does not send within a second.
std::chrono::milliseconds relay_patience(size_t bytes);
// Returns when the connection ended, with whether the relay had accepted it.
bool serve_relay(StopToken, const BridgeServices&, const Json& identity, const RelayRoute&, const RelayEvents&);

// The user's own computer. Phones reach it through the standard relay unless its
// owner chose another one or none. Nobody has to configure anything.
void serve_remote_phones(StopToken, SessionRegistry&, LocalSessionClient&, web::WebServer&, const std::string& home, bool desktop);
} // namespace acecode::daemon
