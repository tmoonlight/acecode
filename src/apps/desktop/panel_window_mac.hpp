#pragma once

// 面板窗口的 macOS 实现(panel_window_mac.mm,按 ARC 编译)。约定与纯判断逻辑见
// panel_window_policy.hpp。全部函数只在主线程调用。

#ifdef __APPLE__
#ifdef __OBJC__
@class WKWebView;

namespace acecode::desktop::detail {

// 给主 WKWebView 的 UIDelegate 补上「新窗口」方法:同源且带 ace_panel= 的请求由宿主
// 自建独立的 NSWindow + WKWebView(新的 configuration、同一个 websiteDataStore),
// 其余请求保持原有行为。钩子装上后才给主页面注入「本桌面壳会承接面板窗口」的标记。
// 必须在主页面首次导航之前调用。
void install_mac_panel_windows(WKWebView* main_view);

// 关掉全部面板窗口并撤掉对主 WKWebView 的观察;主 WKWebView 释放之前调用。
void shutdown_mac_panel_windows();

} // namespace acecode::desktop::detail
#endif
#endif
