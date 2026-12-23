#include "channel_session_events.hpp"

#include "llm/inline_visual_blocks.hpp"
#include "memory/secret_redaction.hpp"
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

// 按 Unicode 码点截断,UTF-8 续字节不单独计数。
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

std::string channel_error_text(std::string text, const nlohmann::json& metadata) {
    if (is_blank(text)) return {};
    constexpr std::size_t limit = 300;
    int status_code = 0;
    const auto provider = metadata.find("provider_error");
    if (provider != metadata.end() && provider->is_object()) {
        // 只移除适配器拼入的响应,保留 Agent 在响应后追加的恢复建议。
        for (const auto* key : {"pretty_json", "raw_body"}) {
            const auto body = provider->find(key);
            if (body == provider->end() || !body->is_string()) continue;
            const auto& value = body->get_ref<const std::string&>();
            if (value.empty()) continue;
            const auto pos = text.rfind(value);
            if (pos == std::string::npos) continue;
            const auto begin = pos == 0 ? 0 : text.find_last_not_of(" \t\r\n:", pos - 1) + 1;
            text.erase(begin, pos + value.size() - begin);
            break;
        }
        const auto status = provider->find("status_code");
        if (status != provider->end() && status->is_number_integer() && *status >= 400 && *status <= 599) {
            status_code = status->get<int>();
        }
        if (text.empty() || text == "[Error]") {
            text = status_code ? "HTTP " + std::to_string(status_code) : "模型请求失败，请在桌面端查看详情。";
        }
    }
    auto summary = truncate_codepoints(redact_secrets(text).text, limit);
    if (!status_code) return summary;
    // 展示文案可能没有状态码,或状态码在截断范围外。
    const auto code = "HTTP " + std::to_string(status_code);
    if (summary.find(code) == std::string::npos) {
        const std::string prefix = "[Error] ";
        summary.insert(summary.compare(0, prefix.size(), prefix) == 0 ? prefix.size() : 0, code + " ");
    }
    if (status_code == 401) summary += "\n认证失败，请检查模型服务的登录状态或 API Key。";
    return truncate_codepoints(summary, limit);
}

OutboundEventAction classify_session_event(SessionEventKind kind,
                                           const nlohmann::json& payload) {
    OutboundEventAction action;
    if (!payload.is_object()) return action;

    const bool message = kind == SessionEventKind::Message;
    if (message && payload.value("is_tool", false)) return action;
    const auto role = message ? payload.value("role", std::string{}) : std::string{};
    if (kind == SessionEventKind::Error || role == "error") {
        const auto value = payload.find(message ? "content" : "reason");
        if (value == payload.end() || !value->is_string()) return action;
        const auto metadata = payload.find("metadata");
        const nlohmann::json empty;
        action.text = channel_error_text(value->get<std::string>(), metadata == payload.end() ? empty : *metadata);
        if (!action.text.empty()) action.kind = OutboundEventAction::Kind::ErrorText;
        return action;
    }

    if (role == "assistant") {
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

    return action;
}

} // namespace acecode::rc
