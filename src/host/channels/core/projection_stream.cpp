// Projection 的助手正文部分:流式草稿(stream_delta / stream_discard)、定稿、「下一步」卡片与
// 出错提示。插件平台没有声明对应能力时,一切照旧(助手文本、按回合合并、错误当正文发)。
// 都在 Projection::mu_ 之内调用。

#include "projection.hpp"

#include "llm/inline_visual_blocks.hpp"
#include "remote_control/channel_session_events.hpp"
#include "tool/task_complete_tool.hpp"

#include <cctype>

namespace acecode::channels::core {
namespace {

std::string context_text(const nlohmann::json& reply_context) {
    return reply_context.is_object() && !reply_context.empty() ? reply_context.dump() : std::string{};
}

bool blank(const std::string& text) {
    for (const unsigned char c : text)
        if (!std::isspace(c)) return false;
    return true;
}

} // namespace

void Projection::stream_token_locked(const std::string& text) {
    if (text.empty() || closed_ || background_) return;
    const auto caps = capabilities();
    if (!caps.text_stream) return;
    if (!stream_) {
        flush_locked();
        stream_.emplace();
        stream_->id = new_stream_id();
    }
    auto& stream = *stream_;
    stream.raw += text;
    if (stream.diverged) return;
    const auto visible = stream_visible_text(stream.raw, caps.supports_card("image"));
    if (visible.size() < stream.emitted.size() || visible.compare(0, stream.emitted.size(), stream.emitted) != 0) {
        // 已发出的草稿不再是可见文本的开头(极少见,例如围栏判断前后不一致):不再推片段,定稿会整段替换。
        stream.diverged = true;
        return;
    }
    if (visible.size() == stream.emitted.size()) return;
    auto delta = visible.substr(stream.emitted.size());
    rc::OutboundMessage message;
    message.type = rc::kStreamDeltaType;
    message.text = delta;
    message.payload = {{"stream_id", stream.id},
                       {"offset", stream.emitted_codepoints},
                       {"interval_ms", caps.stream_interval_ms}};
    message.in_reply_to = context_text(reply_context_);
    hub_.notify_outbound(std::move(message));
    stream.emitted_codepoints += utf8_codepoints(delta);
    stream.emitted += delta;
}

bool Projection::finish_stream_locked(const std::string& text) {
    if (!stream_) return false;
    rc::OutboundMessage message;
    message.type = "assistant_message";
    message.text = text;
    message.payload = {{"stream_id", stream_->id}};
    message.in_reply_to = context_text(reply_context_);
    stream_.reset();
    if (!closed_) hub_.notify_outbound(std::move(message));
    return true;
}

void Projection::discard_stream_locked(const std::string& reason) {
    if (!stream_) return;
    if (!stream_->emitted.empty() && !closed_) {
        rc::OutboundMessage message;
        message.type = "stream_discard";
        message.payload = {{"stream_id", stream_->id}, {"reason", reason}};
        hub_.notify_outbound(std::move(message));
    }
    stream_.reset();
}

std::optional<std::string> Projection::split_figures_locked(const std::string& content, const std::string& stream_id) {
    const auto figures = find_inline_figure_blocks(content);
    if (figures.empty()) return std::nullopt;
    std::string text, rest;
    std::size_t cursor = 0;
    int index = 0;
    for (const auto& figure : figures) {
        text += content.substr(cursor, figure.begin - cursor);
        rest += content.substr(cursor, figure.begin - cursor);
        cursor = figure.end;
        ++index;
        text += figure_marker(index);
        const bool visual = figure.kind == InlineFigureKind::Visual;
        rc::OutboundMessage message;
        message.type = "figure";
        // 画不出来时发的文字:visual 是原来的占位行,mermaid 退回源码。
        message.text = visual ? std::string(kInlineVisualPlaceholder) : content.substr(figure.begin, figure.end - figure.begin);
        message.payload = {{"kind", visual ? "visual" : "mermaid"},
                           {"source", figure.source},
                           {"index", index},
                           {"stream_id", stream_id}};
        message.in_reply_to = context_text(reply_context_);
        pending_figures_.push_back(std::move(message));
    }
    text += content.substr(cursor);
    rest += content.substr(cursor);
    // 整条回复只有图:不另发一条只有「[图 1]」的文字。
    return blank(rest) ? std::string{} : text;
}

bool Projection::assistant_event_locked(const SessionEvent& event, bool batch) {
    const auto& p = event.payload;
    const auto caps = capabilities();
    if (event.kind == SessionEventKind::ToolStart && caps.supports_card("next_step")) {
        const bool task_complete =
            p.value("is_task_complete", false) || p.value("tool", std::string{}) == "task_complete";
        if (task_complete && p.contains("args") && p["args"].is_object()) {
            const auto args = p["args"].dump();
            const auto card = next_step_card(args, task_complete_plain_text(args));
            if (card.is_object()) {
                flush_locked();
                update_cards_locked(cards_.close_tag("next"), "expired", {});
                enqueue_card_locked(card, reply_context_, "next");
                return true;
            }
        }
    }
    const auto output = rc::classify_session_event(event.kind, p);
    const bool has_text = output.kind == rc::OutboundEventAction::Kind::AssistantText && !output.text.empty();
    if (event.kind == SessionEventKind::Error && caps.supports_card("notice")) {
        // 插件能画提示卡片:出错说明不冒充助手正文。
        discard_stream_locked("ended");
        if (has_text) {
            flush_locked();
            enqueue_text_locked(output.text, reply_context_, TextKind::Notice, true);
        }
        return true;
    }
    const bool assistant_message = event.kind == SessionEventKind::Message &&
                                   p.value("role", std::string{}) == "assistant" && !p.value("is_tool", false);
    if (!has_text) {
        if (assistant_message) discard_stream_locked("ended");  // 这一步只有工具调用,草稿作废
        return false;
    }
    if (assistant_message && caps.supports_card("image") && p.contains("content") && p["content"].is_string()) {
        const auto stream_id = stream_ ? stream_->id : std::string{};
        if (const auto text = split_figures_locked(p["content"].get<std::string>(), stream_id)) {
            if (text->empty()) discard_stream_locked("replaced");
            else if (!finish_stream_locked(*text)) enqueue_text_locked(*text, reply_context_, TextKind::Assistant);
            auto figures = std::move(pending_figures_);
            pending_figures_.clear();
            for (auto& figure : figures)
                if (!closed_) hub_.notify_outbound(std::move(figure));
            return false;
        }
    }
    if (assistant_message && finish_stream_locked(output.text)) return false;
    if (batch && !caps.text_stream) {
        if (!batch_.empty()) batch_ += "\n\n";
        batch_ += output.text;
        if (batch_.size() > 32 * 1024) flush_locked();
    } else {
        enqueue_text_locked(output.text, reply_context_, TextKind::Assistant);
    }
    return false;
}

} // namespace acecode::channels::core
