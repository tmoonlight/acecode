#pragma once

#include <memory>
#include <optional>
#include <string>

namespace acecode {
// The ACECode login of this computer. Every process of the user shares it: the
// desktop, the terminal, and the daemon. The credential store of the system
// keeps it. Where there is none (a server, a container, over SSH) or the data
// directory is not the user's own (a test, a trial), a private file in the data
// directory does. Once that file exists it is the only place.

// Empty means no login. A failed read must never fall back to an old token.
std::optional<std::string> load_desktop_refresh();
// An empty token removes the login, its access token included.
bool save_desktop_refresh(const std::string& token);
// What belongs to the stored login but may be lost at any time.
std::string load_desktop_access();
void save_desktop_access(const std::string& value);
// Serializes every exchange of the stored token across all ACECode processes
// of this user: the service replaces the token on each renewal and revokes the
// whole device when a spent one is sent again. Held until the returned handle
// is dropped, which must happen on the acquiring thread. Null when the lock
// could not be taken in time; callers must not exchange or overwrite tokens.
std::shared_ptr<void> lock_desktop_refresh();
} // namespace acecode
