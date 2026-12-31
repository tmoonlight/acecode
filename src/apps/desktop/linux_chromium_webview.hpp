#pragma once

// 用已安装的 Chromium 系浏览器显示界面(只有 Linux 编译)。
//
// 窗口仍是我们自己的 GtkWindow,位置记忆、托盘、启动隐藏、Deepin 圆角等都沿用原来的
// 代码;浏览器的窗口作为子窗口铺满它。底层来自 webview 库的 fork
// (cmake/acecode_desktop.cmake 的 webview_chromium),与主程序用的 webview 库不是同一份,
// 所以这里不暴露它的任何类型。
//
// 全文 docs/desktop-shell/linux-chromium.md。

#include "linux_chromium_view.hpp"
#include "linux_chromium_window.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace acecode::desktop {

// 决定这次启动要不要试 Chromium。要试时让 GTK 走 X11(Wayland 会话里是 XWayland),
// 因为别的进程的窗口只有 X11 能放进来。必须在第一次用到 GTK 之前调用。
void prepare_linux_web_engine(const std::string& configured_engine);

class LinuxChromiumWebview {
    struct Impl;

public:
    // 返回空表示没有合适的浏览器(原因已写日志),调用方改用 WebKitGTK。
    static std::unique_ptr<LinuxChromiumWebview> create(bool debug);
    ~LinuxChromiumWebview();

    LinuxChromiumWebview(const LinuxChromiumWebview&) = delete;
    LinuxChromiumWebview& operator=(const LinuxChromiumWebview&) = delete;

    void* window() const;  // GtkWindow*
    void set_title(const std::string& title);
    void set_size(int width, int height);
    void navigate(const std::string& url);
    void init(const std::string& js);
    void eval(const std::string& js);
    void dispatch(std::function<void()> task);
    void run();
    void terminate();

    using BindingHandler = std::function<void(const std::string& id, const std::string& args_json)>;
    void bind(const std::string& name, BindingHandler handler);
    void resolve(const std::string& id, int status, const std::string& result_json);

    bool focus_page();
    // 还原最小化的窗口并放到最前。gtk_window_present 对不接受焦点的窗口不会请求激活。
    void activate();
    void set_background_color(std::uint32_t rgb);

    // 浏览器进程没了(崩溃或被杀),这个对象此后不能再显示页面。
    void set_browser_gone_handler(std::function<void()> handler);

    // 在窗口里加一个网页视图,一开始不显示。profile 是用户数据目录下的目录名,不同名字的
    // Cookie 等数据互不相通。没建成时 handler 收到空指针。
    void create_view(const std::string& profile,
                     std::function<void(std::shared_ptr<LinuxChromiumView>)> handler);
    // 再开一个窗口,页面与主页面用同一份浏览器数据。没建成时 handler 收到空指针。
    void create_window(const LinuxChromiumWindowOptions& options, LinuxChromiumWindowEvents events,
                       std::function<void(std::shared_ptr<LinuxChromiumWindow>)> handler);
    // 主页面换到了新地址(包括页面自己跳走)。
    void set_navigated_handler(std::function<void(const std::string& url)> handler);
    // 放各个 profile 的目录。
    std::string user_data_path() const;
    // 析构时,浏览器进程退出之后执行。
    void run_after_browser_exit(std::function<void()> task);

    std::string browser_version() const;     // 例如 "Chrome/136.0.7103.59"
    std::string browser_executable() const;

    // 只给 create() 用:Impl 不公开,别处构造不出参数。
    explicit LinuxChromiumWebview(std::unique_ptr<Impl> impl);

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace acecode::desktop
