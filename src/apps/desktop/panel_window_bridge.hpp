#pragma once

// 面板窗口里的页面调用主窗口 binding 的平台接线。消息格式与白名单见
// panel_window_bindings.hpp;Windows 实现在 panel_window_win.cpp,macOS 在
// panel_window_mac.mm,Linux 在 panel_window_linux.cpp(只有用 Chromium 显示界面时才有
// 面板窗口)。全部函数只在 UI 线程上调用。

#include <functional>
#include <string>

namespace acecode::desktop::detail {

using PanelBridgeReply = std::function<void(const std::string& result_json)>;

struct PanelWindowBridge {
    // 面板页面调用了 name(已过白名单,来自面板自己的源与顶层文档);args_json 是
    // 实参数组。window 是面板窗口(HWND / NSWindow* / GtkWindow*)。reply 恰好调用一次,在 UI 线程上。
    std::function<void(void* window,
                       const std::string& name,
                       const std::string& args_json,
                       PanelBridgeReply reply)> call;
    // 面板窗口要没了(销毁之前),或它的网页内容进程退出、页面要重新加载。
    std::function<void(void* window)> release;
    // 面板窗口从最小化恢复(只有 Windows 需要)。
    std::function<void(void* window)> restored;
    // 之后新建的面板窗口里,每个文档创建时多注入的脚本;空 = 不转接。
    std::string init_script;
};

// 换掉当前的接线;传默认值撤掉。已经打开的面板窗口保留创建时注入的脚本。
void install_panel_window_bridge(PanelWindowBridge bridge);

// 在全部面板窗口的页面里执行一段脚本。
void eval_in_panel_windows(const std::string& js);

} // namespace acecode::desktop::detail
