#include "host_window_icons_win.hpp"

#ifdef _WIN32
#include "utils/logger.hpp"

#include <string>

namespace acecode::desktop::detail {

namespace {

constexpr int kApplicationIconResource = 1;     // acecode.rc.in: IDI_ICON1
constexpr int kSessionWindowIconResource = 2;   // acecode.rc.in: IDI_SESSION_WINDOW

HICON load_host_window_icon(int resource_id, int width, int height) {
    HINSTANCE instance = ::GetModuleHandleW(nullptr);
    if (HICON icon = static_cast<HICON>(::LoadImageW(
            instance, MAKEINTRESOURCEW(resource_id), IMAGE_ICON, width, height,
            LR_DEFAULTCOLOR))) {
        return icon;
    }
    // Older resources named the application icon IDI_ICON1.
    if (resource_id == kApplicationIconResource) {
        if (HICON icon = static_cast<HICON>(::LoadImageW(
                instance, L"IDI_ICON1", IMAGE_ICON, width, height, LR_DEFAULTCOLOR))) {
            return icon;
        }
    }
    LOG_WARN("[desktop] failed to load window icon " + std::to_string(resource_id) +
             ", last_error=" + std::to_string(::GetLastError()));
    return nullptr;
}

} // namespace

// Own distinct sizes: LR_SHARED can return a cached frame of the wrong size.
HostWindowIcons::HostWindowIcons(int resource_id)
    : large_icon(load_host_window_icon(
          resource_id, ::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON))),
      small_icon(load_host_window_icon(
          resource_id, ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON))) {}

HostWindowIcons::~HostWindowIcons() {
    if (large_icon) ::DestroyIcon(large_icon);
    if (small_icon) ::DestroyIcon(small_icon);
}

const HostWindowIcons& host_window_icons() {
    // Window classes and all host windows share these until process shutdown.
    static const HostWindowIcons icons(kApplicationIconResource);
    return icons;
}

const HostWindowIcons& session_window_icons() {
    static const HostWindowIcons icons(kSessionWindowIconResource);
    return icons.large_icon && icons.small_icon ? icons : host_window_icons();
}

void apply_host_window_icons(HWND hwnd) {
    if (!hwnd) return;
    const auto& icons = host_window_icons();
    if (icons.large_icon) {
        ::SendMessageW(hwnd, WM_SETICON, ICON_BIG,
                       reinterpret_cast<LPARAM>(icons.large_icon));
    }
    if (icons.small_icon) {
        ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL,
                       reinterpret_cast<LPARAM>(icons.small_icon));
    }
}

} // namespace acecode::desktop::detail
#endif
