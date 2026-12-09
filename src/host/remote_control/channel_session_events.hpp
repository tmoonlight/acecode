#pragma once

// 消息通道(host/channels)共用的两段纯逻辑:
//   - classify_session_event:daemon 会话事件 → 发往 IM 的出站文本;
//   - resume_session_target_exact:按会话目录条目记录的原始位置恢复会话。

#include "rc_session_navigation.hpp"

#include "session/session_client.hpp"

#include <nlohmann/json.hpp>

#include <string>

namespace acecode::rc {

// Resume a catalog target using the target's original execution identity.
// This deliberately does not fall back to the daemon cwd: a cross-workspace
// or no-workspace target must reopen in exactly the persisted location.
bool resume_session_target_exact(SessionClient& client,
                                 const RcSessionTarget& target);

// IM 通道出站分类(自聊场景专用精简策略):
//   - Message(role=assistant 且非工具、非空白)→ AssistantText(全文回传)。
//   - ToolStart → 一律不出站(None),唯一例外 task_complete:输出其 args.summary
//     全文(作为 AssistantText,不是 "[工具] …" 摘要)。
//   - Error → AssistantText,reason 按字符截断到 300。
//   - 其余(Token 流式增量 / Reasoning / ToolUpdate / Busy / Done...)→ None。
struct OutboundEventAction {
    enum class Kind { None, AssistantText };
    Kind kind = Kind::None;
    std::string text;
};

OutboundEventAction classify_session_event(SessionEventKind kind,
                                           const nlohmann::json& payload);

} // namespace acecode::rc
