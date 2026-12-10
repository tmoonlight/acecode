#pragma once

// 网页要求全屏(放映幻灯片)时,窗口去掉边框、盖住所在的整块屏幕,退出时恢复原样。
// WebView2 自己只会铺满控件所在的窗口,盖不住标题栏和任务栏。只在主线程用。

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace acecode::desktop::detail {

// 进入全屏之前的样子。
struct WindowBeforeFullscreen {
    LONG_PTR style = 0;
    RECT rect{};               // 没有最大化时的外框(贴边分屏时也准)
    WINDOWPLACEMENT placement{};
    bool maximized = false;
};

// 已经是要的状态时什么都不做。
void set_window_fullscreen(HWND hwnd, bool fullscreen);
// 不在全屏返回空指针。关窗口时据此记住平时的位置,而不是整块屏幕。
const WindowBeforeFullscreen* window_before_fullscreen(HWND hwnd);
// 窗口要销毁了。
void forget_window_fullscreen(HWND hwnd);

} // namespace acecode::desktop::detail

#endif
