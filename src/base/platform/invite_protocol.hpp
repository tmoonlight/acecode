#pragma once
#include <string>

namespace acecode::platform {
bool should_register_invite_protocol(const std::string& registered_executable,
                                    bool registered_exists,
                                    const std::string& current_executable);
// Linux per-user desktop entry for the invite URL handler. `icon` is an
// absolute artwork path or an icon-theme name; the entry keeps the same
// application id as the Desktop window so the taskbar can resolve its icon.
// Returns an empty string when the executable cannot be represented safely.
std::string linux_invite_desktop_entry(const std::string& executable,
                                       const std::string& icon);
// Per-user only. A different live installation is never overwritten.
bool register_invite_protocol(const std::string& executable, const std::string& registry_root = {});
bool unregister_invite_protocol(const std::string& executable, const std::string& registry_root = {});
} // namespace acecode::platform
