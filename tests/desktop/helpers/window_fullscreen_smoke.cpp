// 用正式的桌面窗口宿主打开一个页面,并把各个顶层窗口的位置报给页面。
// 由 web/scripts/test-slide-show-desktop.mjs 驱动:在真 WebView2 里放映幻灯片,核对窗口真的盖住了整块屏幕。
#include "desktop/web_host.hpp"
#include "utils/scope_exit.hpp"

#include <windows.h>
#include <nlohmann/json.hpp>

namespace {

nlohmann::json rect_json(const RECT& rect) {
    return nlohmann::json::array({rect.left, rect.top, rect.right, rect.bottom});
}

BOOL CALLBACK collect_window(HWND hwnd, LPARAM out) {
    if (!::IsWindowVisible(hwnd) || ::GetWindow(hwnd, GW_OWNER)) return TRUE;
    RECT rect{};
    RECT client{};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    ::GetWindowRect(hwnd, &rect);
    ::GetClientRect(hwnd, &client);
    ::GetMonitorInfoW(::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
    if (client.right <= 0) return TRUE;
    reinterpret_cast<nlohmann::json*>(out)->push_back({
        {"window", rect_json(rect)}, {"client", {client.right, client.bottom}}, {"screen", rect_json(monitor.rcMonitor)},
        {"maximized", ::IsZoomed(hwnd) != FALSE}});
    return TRUE;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    using acecode::desktop::WebHost;
    WebHost host(false, WebHost::StartupWindowMode::DefaultVisible);
    host.bind("aceWindowRects", [](const std::string&) {
        auto windows = nlohmann::json::array();
        ::EnumThreadWindows(::GetCurrentThreadId(), collect_window, reinterpret_cast<LPARAM>(&windows));
        return windows.dump();
    });
    host.bind("aceTestDone", [](const std::string&) {
        ::PostQuitMessage(0);
        return std::string("null");
    });
    // 新窗口、全屏这些处理在登记拖放时一起装上,与 main.cpp 相同。
    host.set_file_drop_handler([](std::vector<std::string>, WebHost::FileDropContext) {});
    const auto timer = ::SetTimer(nullptr, 0, 120000, +[](HWND, UINT, UINT_PTR, DWORD) { ::PostQuitMessage(1); });
    if (!timer) return 3;
    acecode::ScopeExit stop_timer([timer] { ::KillTimer(nullptr, timer); });
    host.navigate(argv[1]);
    host.run();
    return 0;
}
