#pragma once

namespace acecode::platform {

// File stem of the Linux desktop entry. Window managers associate a window with
// ~/.local/share/applications/<stem>.desktop through WM_CLASS/app_id, and the
// entry's Icon supplies the taskbar/dock artwork, so the GTK application id,
// StartupWMClass and the installed desktop entry must all use this value.
inline constexpr const char* kLinuxDesktopEntryId = "acecode";

} // namespace acecode::platform
