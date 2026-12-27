#pragma once

// 主窗口的网页控件类型。Windows / macOS 就是 webview 库本身;Linux 可以换内核。

#if !defined(_WIN32) && !defined(__APPLE__)
#include "linux_webview.hpp"
#else
#include <webview/webview.h>
#endif

namespace acecode::desktop {

#if !defined(_WIN32) && !defined(__APPLE__)
using HostWebview = LinuxWebview;
#else
using HostWebview = webview::webview;
#endif

} // namespace acecode::desktop
