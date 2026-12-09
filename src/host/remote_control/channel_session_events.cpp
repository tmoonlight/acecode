#include "channel_session_events.hpp"

#include "llm/inline_visual_blocks.hpp"
#include "tool/task_complete_tool.hpp"

#include <cctype>
#include <utility>

namespace acecode::rc {

namespace {

bool is_blank(const std::string& s) {
    for (unsigned char c : s) {
        if (!std::isspace(c)) return false;
    }
    return true;
}

// 按 Unicode 码点(而非字节)截断到 max_cp;不足则原样返回,不加任何后缀
//(需求:错误"原样"回传、"不超过 300 字")。UTF-8 续字节 0b10xxxxxx 不计入
// 码点数,故中文按"字"计。
std::string truncate_codepoints(const std::string& src, std::size_t max_cp) {
    std::size_t cp = 0;
    for (std::size_t i = 0; i < src.size();) {
        const unsigned char b = static_cast<unsigned char>(src[i]);
        if ((b & 0xC0) == 0x80) { ++i; continue; }  // 续字节:不是新码点起点
        if (cp == max_cp) return src.substr(0, i);
        ++cp;
        ++i;
    }
    return src;
}

}  // namespace

bool resume_session_target_exact(SessionClient& client,
                                 const RcSessionTarget& target) {
    if (target.session_id.empty()) return false;
    SessionOptions opts;
    opts.cwd = target.cwd;
    opts.no_workspace = target.no_workspace;
    opts.workspace_hash = target.no_workspace ? std::string{} : target.workspace_hash;
    return client.resume_session(target.session_id, opts);
}

OutboundEventAction classify_session_event(SessionEventKind kind,
                                           const nlohmann::json& payload) {
    OutboundEventAction action;
    if (!payload.is_object()) return action;

    if (kind == SessionEventKind::Message) {
        if (payload.value("role", std::string{}) != "assistant") return action;
        if (payload.value("is_tool", false)) return action;
        if (!payload.contains("content") || !payload["content"].is_string()) return action;
        std::string content = payload["content"].get<std::string>();
        if (content.empty() || is_blank(content)) return action;
        action.kind = OutboundEventAction::Kind::AssistantText;
        action.text = replace_inline_visual_blocks(content, kInlineVisualPlaceholder);  // visual 只有 Web 画得出来
        return action;
    }

    if (kind == SessionEventKind::ToolStart) {
        // 工具调用一律不出站,唯一例外:task_complete —— 把它的 summary 全文(带「下一步」
        // 框的问题与按钮文字)作为文本回传(不是 "[工具] …" 摘要、不是 JSON 串)。
        const bool is_task_complete =
            payload.value("is_task_complete", false) ||
            payload.value("tool", std::string{}) == "task_complete";
        if (!is_task_complete) return action;  // 其余工具:抑制
        if (!payload.contains("args") || !payload["args"].is_object()) return action;
        std::string text = task_complete_plain_text(payload["args"].dump());
        if (text.empty()) return action;
        action.kind = OutboundEventAction::Kind::AssistantText;
        action.text = std::move(text);
        return action;
    }

    if (kind == SessionEventKind::Error) {
        // 一轮出错:把 reason 原样回传,按字符(码点)截断到 300。
        if (!payload.contains("reason") || !payload["reason"].is_string()) return action;
        std::string reason = payload["reason"].get<std::string>();
        if (reason.empty() || is_blank(reason)) return action;
        action.kind = OutboundEventAction::Kind::AssistantText;
        action.text = truncate_codepoints(reason, 300);
        return action;
    }

    return action;
}

} // namespace acecode::rc
