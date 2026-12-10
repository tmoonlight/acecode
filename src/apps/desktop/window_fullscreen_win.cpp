#include "window_fullscreen_win.hpp"

#ifdef _WIN32

#include <map>

namespace acecode::desktop::detail {
namespace {

std::map<HWND, WindowBeforeFullscreen>& fullscreen_windows() {
    static std::map<HWND, WindowBeforeFullscreen> windows;
    return windows;
}

} // namespace

const WindowBeforeFullscreen* window_before_fullscreen(HWND hwnd) {
    const auto found = fullscreen_windows().find(hwnd);
    return found == fullscreen_windows().end() ? nullptr : &found->second;
}

void forget_window_fullscreen(HWND hwnd) {
    fullscreen_windows().erase(hwnd);
}

void set_window_fullscreen(HWND hwnd, bool fullscreen) {
    auto& windows = fullscreen_windows();
    if (!hwnd || !::IsWindow(hwnd) || (windows.count(hwnd) != 0) == fullscreen) return;
    if (fullscreen) {
        WindowBeforeFullscreen before;
        before.placement.length = sizeof(before.placement);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (!::GetWindowPlacement(hwnd, &before.placement) || !::GetWindowRect(hwnd, &before.rect) ||
            !::GetMonitorInfoW(::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
            return;
        }
        before.style = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
        before.maximized = ::IsZoomed(hwnd) != FALSE;
        windows[hwnd] = before;
        // 去掉最大化标记:留着的话各处会按最大化窗口把四周让出去一圈。
        ::SetWindowLongPtrW(hwnd, GWL_STYLE, before.style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW | WS_MAXIMIZE));
        const RECT& area = monitor.rcMonitor;
        ::SetWindowPos(hwnd, HWND_TOP, area.left, area.top, area.right - area.left, area.bottom - area.top,
                       SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        return;
    }
    const WindowBeforeFullscreen before = windows[hwnd];
    windows.erase(hwnd);
    ::SetWindowLongPtrW(hwnd, GWL_STYLE, before.style & ~static_cast<LONG_PTR>(WS_MAXIMIZE));
    if (before.maximized) {
        ::SetWindowPlacement(hwnd, &before.placement);
        ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        return;
    }
    ::SetWindowPos(hwnd, nullptr, before.rect.left, before.rect.top, before.rect.right - before.rect.left,
                   before.rect.bottom - before.rect.top, SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
}

} // namespace acecode::desktop::detail

#endif
