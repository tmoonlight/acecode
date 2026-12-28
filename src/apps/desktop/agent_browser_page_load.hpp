#pragma once

// 把 DevTools 协议的 Page / Network / Inspector 事件折算成一页的加载状态(纯逻辑)。
//
// Linux 的内嵌浏览器没有 WebView2 那样的导航事件,只有协议事件,而且不同版本的先后顺序不同
// (失败的请求与错误页谁先到、load 与 DOMContentLoaded 谁先到都不一定),所以集中在这里处理。

#include <string>

#include <nlohmann/json_fwd.hpp>

namespace acecode::desktop {

struct AgentBrowserLoadState {
    std::string url = "about:blank";
    // 取值见 agent_browser_host.hpp 的 kAgentBrowserContentState*。
    std::string content_state;
    std::string failure_kind;
    std::string error;
    bool loading = false;
};

struct AgentBrowserLoadUpdate {
    bool changed = false;
    // 开始打开另一个文档(还没换过去,可能失败或变成下载)。
    bool started = false;
    // 文档已经换掉(包括换成错误页、页面进程退出)。
    bool new_document = false;
    // 文档没换,只有地址变了(锚点、pushState)。
    bool same_document = false;
    // 网页从这一刻起可以显示。
    bool shown = false;
};

class AgentBrowserPageLoad {
public:
    explicit AgentBrowserPageLoad(std::string main_frame_id = {});

    const AgentBrowserLoadState& state() const { return state_; }
    // 当前文档(或正在打开的文档)的编号,换一次就不同。
    const std::string& loader_id() const { return loader_id_; }
    AgentBrowserLoadUpdate on_event(const std::string& method, const nlohmann::json& params);

private:
    AgentBrowserLoadUpdate on_request(const nlohmann::json& params);
    AgentBrowserLoadUpdate on_request_failed(const nlohmann::json& params);
    AgentBrowserLoadUpdate on_committed(const nlohmann::json& params);
    AgentBrowserLoadUpdate on_crashed(const nlohmann::json& params);
    AgentBrowserLoadUpdate show_if_ready();
    void fail(const std::string& net_error);

    std::string main_frame_id_;
    std::string loader_id_;
    bool committed_ = false;
    AgentBrowserLoadState state_;
    // 开始加载之前的状态。变成下载、返回 204 或被取消时回到这里。
    AgentBrowserLoadState before_;
};

// "net::ERR_…" -> 前端认识的失败类别(web/src/lib/agentBrowserSurface.js)。
std::string agent_browser_net_error_kind(const std::string& net_error);

} // namespace acecode::desktop
