#pragma once

// 面板窗口的 Windows 实现:主页面 window.open 一个带 ace_panel=<id> 的同源地址时,
// 宿主自己建一个独立的顶层窗口(普通系统标题栏、任务栏按钮),在里面用主 WebView 的
// 同一个 environment(同一个 profile,BroadcastChannel / localStorage 相通)建新的
// controller。约定与纯判断逻辑见 panel_window_policy.hpp。
//
// 全部状态只在宿主 GUI 线程上读写:窗口消息与 WebView2 事件回调都在这个线程。

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// WIN32_LEAN_AND_MEAN 下 windows.h 不带 COM 头,WebView2.h 开头的前置声明要用
// objbase.h 定义的 interface 关键字。
#include <objbase.h>

#include <WebView2.h>

#include <string>

namespace acecode::desktop::detail {

// 主 WebView 的 NewWindowRequested 里调用。request_url 是面板窗口请求时接管
// (put_Handled,页面里 window.open 得到 null;已有同 id 的窗口就提到前面,否则
// 新建)并返回 true;不是则什么都不做、返回 false,调用方照原有逻辑处理。
bool handle_panel_window_request(ICoreWebView2* opener,
                                 ICoreWebView2NewWindowRequestedEventArgs* args,
                                 const std::string& request_url);

// 主 WebView 装好 NewWindowRequested 之后、首次导航之前调用一次:给主页面注入
// 「本桌面壳会承接面板窗口」的标记,主页面导航到别的源时关掉面板窗口,页面缩放
// 跟随主窗口。
void install_panel_window_host(ICoreWebView2Controller* controller, ICoreWebView2* core);

// 立即销毁全部面板窗口,不再通知主页面。主窗口销毁与 WebHost 析构时调用,
// 必须早于 COM 套间退出。
void close_all_panel_windows();

} // namespace acecode::desktop::detail
#endif
