#pragma once

// Linux 启动浮窗:独立线程用自己的 X11 连接画图标动画(只有编桌面壳的 Linux 构建里有)。
//
// 启动期间主线程要同步等配置、工作区、后台服务和浏览器,GTK 又只能在主线程用,所以不能靠
// GTK 做动画。Wayland 会话里走 XWayland。时间轴与 Windows 共用 splash_animation.hpp。

#include <functional>
#include <memory>
#include <string>

namespace acecode::desktop {

class LinuxSplashWindow {
    struct Impl;

public:
    // 在主线程、GTK 初始化之后调用。返回空表示这个环境画不了(没有 X,或没有带透明度的
    // 视觉),调用方改用静态图标。
    static std::unique_ptr<LinuxSplashWindow> create();
    ~LinuxSplashWindow();

    LinuxSplashWindow(const LinuxSplashWindow&) = delete;
    LinuxSplashWindow& operator=(const LinuxSplashWindow&) = delete;

    void set_status(const std::string& message);
    // 首屏就绪:播完收尾,到该显示主窗口时在绘制线程上调用 on_reveal,随后淡出。
    // 窗口已经没了就立即在调用线程上调用。析构之后不会再调用。
    void finish(std::function<void()> on_reveal);

    // 只给 create() 用:Impl 不公开,别处构造不出参数。
    explicit LinuxSplashWindow(std::unique_ptr<Impl> impl);

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace acecode::desktop
