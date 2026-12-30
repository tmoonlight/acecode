#include "present.hpp"
#include "session/turn_net_diff.hpp"
#include <algorithm>
#include <map>

namespace acecode::daemon::presentation {
using namespace ace::mobile;
namespace {
// What a finished tool did and to what, on one line: "新建 hello.py".
std::string tool_title(const Json& meta) {
    static const std::map<std::string,std::string> verbs = {
        {"Read","读取"},{"Created","新建"},{"Wrote","写入"},{"Edited","修改"},{"Patched","修改"},{"Deleted","删除"},{"Ran","运行"}};
    const auto summary = meta.value("tool_summary",Json::object());
    const auto verb = verbs.find(text(summary,"verb"));
    auto object = text(summary,"object");
    if (verb == verbs.end() || object.empty()) return text(meta,"tool_name",text(meta,"tool","工具输出"));
    std::replace_if(object.begin(),object.end(),[](unsigned char c) { return c < 0x20; },' ');
    if (object.size() > 160) {
        size_t count = 160;
        while (count && (static_cast<uint8_t>(object[count]) & 0xc0) == 0x80) --count;
        object = object.substr(0,count) + "…";
    }
    const auto done = meta.find("tool_success");
    const bool failed = done != meta.end() && done->is_boolean() && !done->get<bool>();
    return verb->second + " " + object + (failed ? " 失败" : "");
}
} // namespace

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
    Json attached = Json::array();
    if (role == "user") {
        for (const auto& item : meta.value("attachments",Json::array()))
            if (item.is_object() && attached.size() < 16) attached.push_back(text(item,"name"));
    }
    if (body.empty() && attached.empty()) return {};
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
    if (!attached.empty()) result["attachments"] = std::move(attached);
    if (tool) result["title"] = tool_title(meta);
    if (auto op = text(meta,"client_message_id"); !op.empty()) result["operation"] = op;
    return result;
}
} // namespace acecode::daemon::presentation
