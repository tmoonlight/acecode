#pragma once

#include <memory>
#include <optional>
#include <string>

namespace acecode::web {
// Empty means no login. A failed read must never fall back to an old token.
std::optional<std::string> load_desktop_refresh();
bool save_desktop_refresh(const std::string& token);
// Serializes every exchange of the stored token across all ACECode processes
// of this user: the service replaces the token on each renewal and revokes the
// whole device when a spent one is sent again. Held until the returned handle
// is dropped, which must happen on the acquiring thread. Null when the lock
// could not be taken in time; callers must not exchange or overwrite tokens.
std::shared_ptr<void> lock_desktop_refresh();
} // namespace acecode::web
