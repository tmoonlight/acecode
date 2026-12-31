#pragma once

// 桌面壳窗口里的一个网页视图(内嵌浏览器的一页),只有 Linux + Chromium 才有。
//
// 它是浏览器自己的一个窗口,盖在界面之上;要让界面的菜单露出来就在上面挖孔。坐标都是
// 设备像素,原点是界面网页的左上角。全部函数只能在 GTK 主线程调用。

#include <functional>
#include <string>
#include <vector>

namespace acecode::desktop {

struct AgentBrowserOcclusionRect;

class LinuxChromiumView {
public:
    // ok 为 false 时第二个参数是浏览器给的错误说明,否则是 JSON 结果。
    using CommandHandler = std::function<void(bool ok, const std::string& result)>;

    virtual ~LinuxChromiumView() = default;

    // 向这一页发 DevTools 协议命令。发不出去时当场以失败回调;浏览器中途退出时不会有回调。
    virtual void send_command(const std::string& method, const std::string& params_json,
                              CommandHandler handler = {}) = 0;
    // DevTools 协议事件。默认开着 Page 域;另外会收到 Target.targetCrashed。
    virtual void set_event_handler(
        std::function<void(const std::string& method, const std::string& params_json)> handler) = 0;
    // 网页要开新窗口;窗口本身已被拦下。
    virtual void set_new_window_handler(std::function<void(const std::string& url)> handler) = 0;
    // 网页自己关掉了窗口(window.close())。自己调 close() 不会触发。
    virtual void set_closed_handler(std::function<void()> handler) = 0;

    // 挪到另一个窗口里:LinuxChromiumWindow 所在的 GtkWindow*,空 = 主窗口。位置不变。
    virtual void move_to_window(void* window) = 0;
    virtual void set_bounds(int x, int y, int width, int height) = 0;
    virtual void set_occlusions(const std::vector<AgentBrowserOcclusionRect>& occlusions) = 0;
    virtual void set_visible(bool visible) = 0;
    // 看不见的页面默认不画;截图、点击之前要让它画。
    virtual void set_drawing_while_hidden(bool enabled) = 0;
    // 关掉后鼠标落到下面的界面上。
    virtual void set_input_enabled(bool enabled) = 0;
    virtual void focus() = 0;
    // 在单独的窗口里打开开发者工具。
    virtual void open_developer_tools() = 0;
    virtual void close() = 0;
    // DevTools 协议里这一页的编号,也是主框架的 frameId。
    virtual std::string target_id() const = 0;
};

} // namespace acecode::desktop
