#include "present.hpp"
#include "session/turn_net_diff.hpp"

namespace acecode::daemon::presentation {
using namespace ace::mobile;

Json review(const Json& payload) {
    const auto diff = decode_turn_net_diff(payload);
    // Like the desktop, say nothing about a turn that changed no files.
    if (!diff || (diff->complete && diff->files.empty())) return {};
    Json files = Json::array();
    bool complete = diff->complete;
    size_t remaining = 512 * 1024;
    for (const auto& item : diff->files) {
        if (item.file.size() > remaining || files.size() >= 256) { complete = false; break; }
        remaining -= item.file.size();
        Json lines = Json::array();
        for (const auto& hunk : item.hunks) {
            if (remaining < 128) { complete = false; break; }
            lines.push_back("@@ -" + std::to_string(hunk.old_start) + "," + std::to_string(hunk.old_count)
                + " +" + std::to_string(hunk.new_start) + "," + std::to_string(hunk.new_count) + " @@");
            remaining -= 128;
            for (const auto& line : hunk.lines) {
                auto cost = line.text.size() + 5;
                if (cost > remaining) { complete = false; remaining = 0; break; }
                remaining -= cost;
                lines.push_back((line.kind == DiffLineKind::Added ? "+" :
                    line.kind == DiffLineKind::Removed ? "-" : " ") + line.text);
            }
        }
        files.push_back({{"path",item.file},{"additions",item.additions},{"deletions",item.deletions},
                         {"lines",std::move(lines)}});
    }
    return {{"id","diff:"+diff->user_message_uuid},{"kind","review"},{"complete",complete},{"files",std::move(files)}};
}

Json message(const Json& payload) {
    const auto role = text(payload,"role");
    const auto meta = payload.value("metadata",Json::object());
    if (meta.contains("turn_net_diff")) return review(meta.at("turn_net_diff"));
    if (flag(meta,"hidden_goal_context") || flag(meta,"hidden") || flag(payload,"is_meta")) return {};
    const bool tool = role == "tool" || flag(payload,"is_tool");
    if (!tool && role != "assistant" && role != "user" && role != "error") return {};
    auto body = text(meta,"display_text",text(payload,"content"));
    if (body.empty()) return {};
    if (body.size() > 128 * 1024) {
        size_t count = 128 * 1024;
        while (count && (static_cast<uint8_t>(body[count]) & 0xc0) == 0x80) --count;
        body.resize(count);
        body += "\n[已截断]";
    }
    auto id = text(payload,"id");
    if (id.empty()) id = digest(role + body);
    auto kind = tool ? "tool" : role == "error" ? "status" : role;
    Json result = {{"id",id},{"kind",kind},{"text",body}};
    if (tool) result["title"] = text(meta,"tool_name",text(meta,"tool","工具输出"));
    if (auto op = text(meta,"client_message_id"); !op.empty()) result["operation"] = op;
    return result;
}
} // namespace acecode::daemon::presentation
