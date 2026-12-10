// 网页要求全屏时窗口盖住整块屏幕、退出后恢复。用真窗口测,窗口全透明,不会闪到用户眼前。
#ifdef _WIN32

#include "desktop/window_fullscreen_win.hpp"

#include <gtest/gtest.h>

using namespace acecode::desktop::detail;

namespace {

class FullscreenWindow : public testing::Test {
protected:
    void SetUp() override {
        hwnd = ::CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, L"STATIC", L"", WS_OVERLAPPEDWINDOW,
                                 120, 140, 640, 480, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
        ASSERT_TRUE(hwnd);
        ::SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);
        ::ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }
    void TearDown() override {
        forget_window_fullscreen(hwnd);
        ::DestroyWindow(hwnd);
    }
    RECT rect() const {
        RECT out{};
        ::GetWindowRect(hwnd, &out);
        return out;
    }
    RECT screen() const {
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        ::GetMonitorInfoW(::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info);
        return info.rcMonitor;
    }
    LONG_PTR style() const { return ::GetWindowLongPtrW(hwnd, GWL_STYLE); }

    HWND hwnd = nullptr;
};

} // namespace

// 场景:普通窗口进全屏(连着来两次),再退出。期望:客户区正好是整块屏幕,没有边框;退出后位置、大小、样式都和原来一样。
TEST_F(FullscreenWindow, CoversTheScreenAndComesBack) {
    const RECT before = rect();
    const auto look = style();
    set_window_fullscreen(hwnd, true);
    set_window_fullscreen(hwnd, true);
    const RECT area = screen();
    const RECT full = rect();
    EXPECT_TRUE(::EqualRect(&full, &area));
    RECT client{};
    ::GetClientRect(hwnd, &client);
    EXPECT_EQ(client.right, area.right - area.left);
    EXPECT_EQ(client.bottom, area.bottom - area.top);
    ASSERT_TRUE(window_before_fullscreen(hwnd));
    EXPECT_TRUE(::EqualRect(&window_before_fullscreen(hwnd)->rect, &before));
    set_window_fullscreen(hwnd, false);
    const RECT after = rect();
    EXPECT_TRUE(::EqualRect(&after, &before));
    EXPECT_EQ(style(), look);
    EXPECT_FALSE(window_before_fullscreen(hwnd));
}

// 场景:最大化的窗口进全屏再退出,然后还原。期望:全屏时盖住任务栏;退出后仍是最大化,还原后回到最大化之前的位置。
TEST_F(FullscreenWindow, AMaximizedWindowStaysMaximized) {
    const RECT normal = rect();
    ::ShowWindow(hwnd, SW_MAXIMIZE);
    const RECT maximized = rect();
    set_window_fullscreen(hwnd, true);
    const RECT full = rect();
    const RECT area = screen();
    EXPECT_TRUE(::EqualRect(&full, &area));
    EXPECT_FALSE(::IsZoomed(hwnd));
    set_window_fullscreen(hwnd, false);
    EXPECT_TRUE(::IsZoomed(hwnd));
    const RECT again = rect();
    EXPECT_TRUE(::EqualRect(&again, &maximized));
    ::ShowWindow(hwnd, SW_RESTORE);
    const RECT restored = rect();
    EXPECT_TRUE(::EqualRect(&restored, &normal));
}

#endif
