#pragma once

// 面板窗口的 Linux 实现,只有用 Chromium 显示界面时才有(WebKitGTK 下网页不显示「拉出」
// 按钮)。主页面 window.open 一个带 ace_panel=<id> 的同源地址时,不让浏览器开窗口,自己建一个
// GtkWindow,里面是同一份浏览器数据的另一个页面。约定与纯判断逻辑见 panel_window_policy.hpp。
//
// 全部函数只在 GTK 主线程上调用。

#include "window_background.hpp"

namespace acecode::desktop {

class LinuxChromiumWebview;

namespace detail {

// 首次导航之前调用一次:给主页面注入「本桌面壳会承接面板窗口」的标记,并接管这类
// window.open。main_window 是主窗口(GtkWindow*),新窗口相对它摆放。
void install_linux_panel_windows(LinuxChromiumWebview& chromium, void* main_window);

// 面板窗口还没出画面的地方用的底色,跟随页面主题。
void set_linux_panel_window_background(WindowBackgroundColor color);

// 关掉全部面板窗口,不再通知主页面。必须早于 LinuxChromiumWebview 析构。
void shutdown_linux_panel_windows();

} // namespace detail
} // namespace acecode::desktop
