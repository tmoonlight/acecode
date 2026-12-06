#pragma once

#include "utils/lifetime_token.hpp"

namespace acecode::desktop {

class WebHost;
class AgentBrowserHost;

// 内嵌浏览器页签跟着详情面板进面板窗口(docs/web-chat/panel-window.md):面板页面可以
// 调用内嵌浏览器那一组 binding;面板窗口要没了、或它的页面要重新加载时,挂在它上面的
// 原生视图搬回主窗口;面板窗口从最小化恢复后重新摆放。返回的令牌要早于 browser 析构。
[[nodiscard]] acecode::LifetimeToken install_panel_agent_browser_bridge(
    WebHost& host, AgentBrowserHost& browser);

} // namespace acecode::desktop
