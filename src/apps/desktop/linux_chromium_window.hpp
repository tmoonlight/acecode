#pragma once

// 桌面壳自己的另一个顶层窗口,里面是同一份浏览器数据的另一个页面(详情面板拉出成的面板
// 窗口),只有 Linux + Chromium 才有。页面在自己的渲染进程里,主页面卡住不受牵连。
//
// 窗口本身(GtkWindow)由调用方建好、摆放、销毁;页面铺满它。全部函数只能在 GTK 主线程调用。

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace acecode::desktop {

struct LinuxChromiumWindowOptions {
    // GtkWindow*:已经 realize,而且不接受焦点(焦点直接给页面)。页面关掉之前不能销毁。
    void* window = nullptr;
    // 没有系统标题栏:窗口边缘的缩放、标题条的拖动由外壳自己接。
    bool frameless = false;
    std::string url;
    // 每个文档开头依次执行,只在顶层文档里。能用 window.__webview__.postMessage(文字)。
    std::vector<std::string> scripts;
};

struct LinuxChromiumWindowEvents {
    // 页面经 window.__webview__.postMessage 发来的文字。
    std::function<void(const std::string& message)> message;
    // 页面要开新窗口;窗口本身已被拦下。
    std::function<void(const std::string& url)> new_window;
    // DevTools 协议事件:Page 域,以及 Target.targetCrashed。
    std::function<void(const std::string& method, const std::string& params_json)> page_event;
    // 页面没了,不管是谁关的;此后可以销毁窗口。浏览器整个退出时不会收到。
    std::function<void()> closed;
};

class LinuxChromiumWindow {
public:
    virtual ~LinuxChromiumWindow() = default;

    virtual void navigate(const std::string& url) = 0;
    virtual void reload() = 0;
    virtual void eval(const std::string& js) = 0;
    // 还原最小化的窗口,放到最前,键盘焦点给页面。
    virtual void activate() = 0;
    virtual void set_background_color(std::uint32_t rgb) = 0;
    // 关掉页面;关完触发 closed。
    virtual void close() = 0;
};

} // namespace acecode::desktop
