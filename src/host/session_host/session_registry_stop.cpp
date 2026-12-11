// SessionRegistry 的「用户停止」:网页停止按钮、消息通道的 /stop、后台任务面板里停子代理
// 都从这里走;单独成文件让 session_registry.cpp 保持在行数基线内。
#include "session_registry.hpp"

#include "agent/agent_loop.hpp"
#include "tool/background_tasks.hpp"

#include <utility>

namespace acecode {

void SessionRegistry::set_agent_tree_stop(AgentTreeStop stop) {
    std::lock_guard<std::mutex> lock(swarm_guard_mu_);
    agent_tree_stop_ = std::move(stop);
}

bool SessionRegistry::stop_by_user(const std::string& id) {
    const auto entry = acquire(id);
    if (!entry || !entry->loop) return false;
    if (entry->parent_session_id.empty()) {
        entry->loop->stop_work(AgentLoop::StopScope::MainSession);
    } else {
        // 父会话在后台等它时由父会话的登记表来停,通知里才分得清是用户停的;父会话正阻塞
        // 等待(没有登记)或不在这里(TUI 主会话,见 SubagentHost)时直接停。
        const auto parent = acquire(entry->parent_session_id);
        std::string error;
        if (!parent || !parent->loop ||
            !parent->loop->background_tasks().stop(id, BackgroundStopCause::User, error)) {
            entry->loop->stop_work(AgentLoop::StopScope::Subagent);
        }
    }
    AgentTreeStop stop_tree;
    {
        std::lock_guard<std::mutex> lock(swarm_guard_mu_);
        stop_tree = agent_tree_stop_;
    }
    if (stop_tree) stop_tree(id);
    return true;
}

} // namespace acecode
