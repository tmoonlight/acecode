#pragma once

// 内嵌浏览器的原生视图挂在哪个窗口(纯逻辑,两个平台的宿主共用)。
//
// 右侧详情面板可以拉出成独立的面板窗口(docs/web-chat/panel-window.md),浏览器页签跟着
// 过去。原生视图(Windows:那一个 ACECodeAgentBrowserWidget 子窗口与其中全部页面的
// controller;macOS:每页的 surface 视图)同一时刻只挂在一个窗口里:主窗口,或者某个
// 面板窗口。规则:
//   - 布局由显示浏览器页签的那个页面送来,带着它所在的窗口(空 = 主窗口)。
//   - 「要显示」的布局来自另一个窗口时,原生视图搬到那个窗口:最后一次要求显示的窗口
//     拥有它。
//   - 「不显示」的布局、隐藏请求来自不拥有它的窗口时忽略:浏览器页签已经在别的窗口里,
//     这边卸载面板时发来的隐藏不能把那边正在看的页面藏掉。
//   - 面板窗口要没了(关窗、渲染进程退出)时,挂在它上面的原生视图先搬回主窗口并隐藏;
//     Windows 上必须早于销毁面板窗口,否则子窗口连同全部页面一起被销毁。
//   - 布局的 revision 只在同一个窗口里比较:两个页面各自计数,换窗口时从新窗口的计数算起。

#include <cstdint>

namespace acecode::desktop {

struct AgentBrowserBounds;

struct AgentBrowserSurfaceRoute {
    // false:忽略这份布局(回复照常成功,不改任何状态)。
    bool apply = true;
    // true:先把原生视图搬到 target 再应用。
    bool move = false;
    void* target = nullptr;
};

class AgentBrowserSurfaceWindow {
public:
    explicit AgentBrowserSurfaceWindow(void* main_window = nullptr);

    void* main_window() const { return main_; }
    // 原生视图此刻挂在哪个窗口。
    void* current() const { return current_; }
    bool in_main() const { return current_ == main_; }

    // caller 送来一份布局(空 = 主窗口)。move 时调用方搬完要调 moved()。
    AgentBrowserSurfaceRoute route_layout(void* caller, bool visible) const;
    void moved(void* target);
    // 隐藏请求(网页卸载浏览器面板):只有当前拥有原生视图的窗口说了算。
    bool accepts_hide(void* caller) const;
    // window 要没了。返回 true 表示原生视图正挂在它上面,调用方要搬回主窗口并隐藏
    // (此时已记为挂在主窗口)。
    bool release(void* window);

private:
    void* normalize(void* window) const;

    void* main_ = nullptr;
    void* current_ = nullptr;
};

// incoming 是不是比上一份布局 previous 旧:只在两份来自同一个窗口时按 revision 比。
bool agent_browser_layout_is_stale(const AgentBrowserBounds& incoming,
                                   const AgentBrowserBounds& previous);

} // namespace acecode::desktop
