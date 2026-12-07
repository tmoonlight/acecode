#pragma once

// 面板窗口没有系统标题栏时(页面自己画标题条,见 panel_window_policy.hpp)的 Windows 窗口
// 外框处理。做法与主窗口相同(web_host.cpp 的 frameless_nc_calc / frameless_hit_test):
//   - 保留 WS_OVERLAPPEDWINDOW(阴影、贴边分屏、最小化 / 最大化动画都还在),在
//     WM_NCCALCSIZE 里把客户区扩到顶边;左 / 右 / 下三条看不见的缩放边留给系统。
//   - 非最大化时顶边的非客户区必须为 0,否则 Windows 会把原生标题栏画回来;最大化时窗口
//     四周超出屏幕一圈边框,顶上要把这一圈让出来。
//   - 网页控件盖住整个客户区,顶边和上面两个角的缩放、标题条的拖动由页面发消息过来,
//     这里转成系统自己的移动 / 缩放循环(贴边分屏、拖到屏幕顶端最大化照常可用)。

#ifdef _WIN32

#include "window_chrome.hpp"
#include "window_size.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace acecode::desktop::detail {

// 没有标题栏时外框比内容区多出的部分:左 / 右 / 下各一条缩放边,顶上为 0。
WindowFrameInsets panel_frameless_frame(UINT dpi);

// WM_NCCALCSIZE / WM_NCHITTEST 的处理;调用方只在窗口没有系统标题栏时转给它们。
LRESULT panel_frameless_nc_calc(HWND hwnd, WPARAM wparam, LPARAM lparam);
LRESULT panel_frameless_hit_test(HWND hwnd, LPARAM lparam);

// 建好窗口、挂上「没有标题栏」的标记之后调用一次,让系统按新的客户区重新算外框。
void refresh_panel_frame(HWND hwnd);

// 页面发来的窗口命令。拖动 / 缩放会进入系统的模态循环,必须在控件的回调返回之后调用。
void start_panel_window_drag(HWND hwnd);
void start_panel_window_resize(HWND hwnd, FramelessHitTestArea area);
void minimize_panel_window(HWND hwnd);
void toggle_panel_window_maximized(HWND hwnd);

} // namespace acecode::desktop::detail

#endif
