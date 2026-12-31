#pragma once

// 面板窗口里的页面调用主窗口 binding(纯逻辑,不依赖平台 API)。
//
// 详情面板拉出成面板窗口后,内嵌浏览器页签跟着过去(docs/web-chat/panel-window.md)。
// 面板页面不拿完整的 aceDesktop_* bridge,只拿内嵌浏览器那一组:
//   - 面板页面每个文档创建时多注入 panel_agent_browser_init_script(os)(桌面壳支持
//     内嵌浏览器时),网页侧 lib/panelAgentBrowserBridge.js 看到标记后定义同名的
//     window.aceDesktop_agentBrowser* 函数。
//   - 面板页面 → 原生:JSON 字符串
//       {"type":"acecode:panel-agent-browser:call:v1","id":"<1..64 位>",
//        "name":"aceDesktop_agentBrowser…","args":[…]}
//     Windows / Linux 经 chrome.webview.postMessage(Linux 上那个对象由桌面壳提供,见
//     panel_window_linux.cpp),macOS 经带回复的
//     webkit.messageHandlers.acecodePanelAgentBrowser。只认面板自己的源、只认顶层文档。
//   - 原生把调用交给主窗口同名的 binding(PanelBindingRegistry),调用期间
//     WebHost::binding_caller() 是发起调用的面板窗口,内嵌浏览器据此判断布局来自哪个
//     窗口(agent_browser_surface_window.hpp)。
//   - 原生 → 面板页面:panel_bridge_reply 拼的 JSON 字符串
//       {"type":"acecode:panel-agent-browser:reply:v1","id":…,"result":<binding 的返回值>}
//     Windows 经 PostWebMessageAsString,Linux 派发同样的 message 事件,macOS 是那条
//     消息的回复。

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace acecode::desktop {

inline constexpr char kPanelBridgeCallType[] = "acecode:panel-agent-browser:call:v1";
inline constexpr char kPanelBridgeReplyType[] = "acecode:panel-agent-browser:reply:v1";
inline constexpr char kPanelBridgeMacMessageHandler[] = "acecodePanelAgentBrowser";

// 面板页面能调用的 binding:aceDesktop_agentBrowser 开头、只含字母数字下划线。
bool panel_window_bridge_allows(std::string_view binding_name);

struct PanelBridgeCall {
    std::string id;
    std::string name;
    std::string args_json;  // 实参数组,原样交给 binding
};

// 面板页面发来的调用;格式不对、名字不在白名单里 → 空。
std::optional<PanelBridgeCall> parse_panel_bridge_call(std::string_view message);

// 回给面板页面的 JSON 字符串。result_json 不是合法 JSON 时换成一个失败结果。
std::string panel_bridge_reply(std::string_view id, std::string_view result_json);

// 注入面板页面的标记脚本;os 只认 "windows" / "macos" / "linux",其它返回空串。
std::string panel_agent_browser_init_script(std::string_view os);

// 主窗口注册的、面板页面也能调用的 binding。只在 UI 线程上使用。
class PanelBindingRegistry {
public:
    using Reply = std::function<void(const std::string& result_json)>;
    using Handler = std::function<void(const std::string& args_json, Reply reply)>;

    // 名字不在白名单里时不登记,返回 false。
    bool add(const std::string& name, Handler handler);
    bool contains(const std::string& name) const;

    // 面板窗口 window 调用 name。调用期间(同步那一段)caller() 返回 window;
    // 没有这个 binding、或 binding 抛异常时回复一个失败结果。reply 恰好调用一次。
    void call(void* window, const std::string& name, const std::string& args_json, Reply reply);
    void* caller() const { return caller_; }

private:
    std::unordered_map<std::string, Handler> handlers_;
    void* caller_ = nullptr;
};

} // namespace acecode::desktop
