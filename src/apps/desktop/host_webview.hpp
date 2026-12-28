#pragma once

// 主窗口的网页控件类型。Windows / macOS 就是 webview 库本身;Linux 可以换内核。

#if !defined(_WIN32) && !defined(__APPLE__)
#include "linux_webview.hpp"
#else
#include <webview/webview.h>
#endif

namespace acecode::desktop {

// AgentBrowserHost 的 parent_window:Windows / macOS 是顶层窗口,Linux 是显示界面的
// LinuxChromiumWebview*(用 WebKitGTK 时为空,表示不支持内嵌浏览器)。
#if !defined(_WIN32) && !defined(__APPLE__)
using HostWebview = LinuxWebview;
inline void* browser_parent_of(HostWebview& view) { return view.chromium(); }
#else
using HostWebview = webview::webview;
inline void* browser_parent_of(HostWebview& view) {
    const auto window = view.window();
    return window.ok() ? window.value() : nullptr;
}
#endif

} // namespace acecode::desktop
