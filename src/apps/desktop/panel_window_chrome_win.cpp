#include "panel_window_chrome_win.hpp"

#ifdef _WIN32

namespace acecode::desktop::detail {

namespace {

// 没有页面参与时(控件还没出画面)顶上这么高的一条算标题条;页面就绪后整个客户区都被
// 网页控件盖住,命中测试落不到这里。
constexpr int kPanelDragHeightDip = 32;

struct FrameMetrics {
    int frame_x = 0;
    int frame_y = 0;
    int padding = 0;
};

FrameMetrics frame_metrics(UINT dpi) {
    const UINT effective = dpi == 0 ? 96 : dpi;
    return {::GetSystemMetricsForDpi(SM_CXFRAME, effective),
            ::GetSystemMetricsForDpi(SM_CYFRAME, effective),
            ::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, effective)};
}

int resize_hit_test(FramelessHitTestArea area) {
    switch (area) {
    case FramelessHitTestArea::Left: return HTLEFT;
    case FramelessHitTestArea::Right: return HTRIGHT;
    case FramelessHitTestArea::Top: return HTTOP;
    case FramelessHitTestArea::TopLeft: return HTTOPLEFT;
    case FramelessHitTestArea::TopRight: return HTTOPRIGHT;
    case FramelessHitTestArea::Bottom: return HTBOTTOM;
    case FramelessHitTestArea::BottomLeft: return HTBOTTOMLEFT;
    case FramelessHitTestArea::BottomRight: return HTBOTTOMRIGHT;
    case FramelessHitTestArea::Caption:
    case FramelessHitTestArea::Client:
    default: return HTCLIENT;
    }
}

} // namespace

WindowFrameInsets panel_frameless_frame(UINT dpi) {
    const FrameMetrics metrics = frame_metrics(dpi);
    return {metrics.frame_x + metrics.padding, 0, metrics.frame_x + metrics.padding,
            metrics.frame_y + metrics.padding};
}

LRESULT panel_frameless_nc_calc(HWND hwnd, WPARAM wparam, LPARAM lparam) {
    if (!wparam || !lparam) return ::DefWindowProcW(hwnd, WM_NCCALCSIZE, wparam, lparam);
    if ((::GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME) == 0) return 0; // 网页全屏,没有边框
    const FrameMetrics metrics = frame_metrics(::GetDpiForWindow(hwnd));
    auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
    RECT& client = params->rgrc[0];
    client.left += metrics.frame_x + metrics.padding;
    client.right -= metrics.frame_x + metrics.padding;
    client.bottom -= metrics.frame_y + metrics.padding;
    // 最大化的窗口四周各超出屏幕一圈边框:顶上不让出来的话,标题条最上面几个像素在屏幕外。
    if (::IsZoomed(hwnd)) client.top += metrics.frame_y + metrics.padding;
    return 0;
}

LRESULT panel_frameless_hit_test(HWND hwnd, LPARAM lparam) {
    RECT window{};
    if (!::GetWindowRect(hwnd, &window)) return HTCLIENT;
    UINT dpi = ::GetDpiForWindow(hwnd);
    if (dpi == 0) dpi = 96;
    const FrameMetrics metrics = frame_metrics(dpi);
    FramelessHitTestInput input;
    input.x = static_cast<int>(static_cast<short>(LOWORD(lparam))) - window.left;
    input.y = static_cast<int>(static_cast<short>(HIWORD(lparam))) - window.top;
    input.width = window.right - window.left;
    input.height = window.bottom - window.top;
    input.frame_x = metrics.frame_x;
    input.frame_y = metrics.frame_y;
    input.padding = metrics.padding;
    input.drag_height = ::MulDiv(kPanelDragHeightDip, static_cast<int>(dpi), 96);
    input.maximized = ::IsZoomed(hwnd) != FALSE;
    const FramelessHitTestArea area = classify_frameless_hit_test(input);
    // 页面还没出画面时顶上那一条可以直接拖;其余与缩放边一致。
    return area == FramelessHitTestArea::Caption ? HTCAPTION : resize_hit_test(area);
}

void refresh_panel_frame(HWND hwnd) {
    ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                   SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void start_panel_window_drag(HWND hwnd) {
    if (!hwnd || !::IsWindow(hwnd)) return;
    // 放开网页控件的鼠标捕获,交给系统的移动循环(与主窗口的 WebHost::start_window_drag 相同)。
    ::ReleaseCapture();
    ::SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
}

void start_panel_window_resize(HWND hwnd, FramelessHitTestArea area) {
    if (!hwnd || !::IsWindow(hwnd)) return;
    // 最大化的窗口没有可拖的边;系统会把它当成「拖出还原」,不是用户要的。
    if (::IsZoomed(hwnd)) return;
    const int hit = resize_hit_test(area);
    if (hit == HTCLIENT) return;
    ::ReleaseCapture();
    ::SendMessageW(hwnd, WM_NCLBUTTONDOWN, static_cast<WPARAM>(hit), 0);
}

void minimize_panel_window(HWND hwnd) {
    if (hwnd && ::IsWindow(hwnd)) ::ShowWindow(hwnd, SW_MINIMIZE);
}

void toggle_panel_window_maximized(HWND hwnd) {
    if (!hwnd || !::IsWindow(hwnd)) return;
    ::ShowWindow(hwnd, ::IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
}

} // namespace acecode::desktop::detail

#endif
