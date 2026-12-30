#include "present.hpp"
#include "session/turn_net_diff.hpp"
#include <algorithm>
#include <map>
#include <set>

namespace acecode::daemon::presentation {
using namespace ace::mobile;
std::string one_line(std::string text, size_t limit) {
    std::replace_if(text.begin(),text.end(),[](unsigned char c) { return c < 0x20; },' ');
    if (text.size() > limit) {
        size_t count = limit;
        while (count && (static_cast<uint8_t>(text[count]) & 0xc0) == 0x80) --count;
        text = text.substr(0,count) + "…";
    }
    return text;
}

namespace {
// What the desktop says in these situations (web/src/i18n systemNotice.js).
// Commands report this way, so without it a command would seem to do nothing.
Json notice(const Json& payload, const Json& meta) {
    static const std::map<std::string,std::string> lines = {
        {"goal_started","目标开始"},{"goal_resumed","目标已恢复"},{"goal_continuing","继续执行目标"},{"goal_overview","目标"},
        {"goal_updated","目标已更新"},{"goal_paused","目标已暂停"},{"goal_cleared","目标已清除"},{"goal_missing","尚未设置目标"},
        {"goal_inactive","目标当前未运行"},{"goal_complete","目标已完成"},{"goal_budget_reached","目标的 token 预算已用尽，自动继续已停止"},
        {"goal_usage_limited","服务商用量已达上限，目标已暂停自动继续"},{"goal_blocked","本轮执行出错，目标已停止自动继续"},
        {"goal_error","目标操作失败"},{"goal_unavailable","目标存储不可用"},{"goal_invalid_budget","目标 token 预算必须是正整数，可使用 K 或 M 后缀"},
        {"goal_invalid_objective","目标内容无效"},{"plan_enabled","计划模式已启用"},{"iteration_limit","已达到执行轮数上限，自动执行已停止"},
        {"init_started","正在分析代码库并编写 AGENTS.md"},{"init_exists","AGENTS.md 已存在，未配置模型，无法自动改进"},
        {"init_created","已创建 AGENTS.md（离线框架）"},{"init_failed","无法写入 AGENTS.md"},{"response_truncated","本回复因长度上限被截断，内容可能不完整"},
        {"memory_flush_done","记忆整理完成"}};
    static const std::set<std::string> verbatim = {"lsp_status","sandbox_status","memory_status","swarm_status","advisor_status"};
    const auto body = text(payload,"content");
    if (flag(meta,"compact_notice")) {
        // Every stage of one compaction updates the same row.
        const auto stage = text(meta,"compact_notice_stage");
        return {{"id","compact:" + text(meta,"compact_notice_id",text(payload,"id"))},{"kind","status"},
                {"text",flag(meta,"compact_notice_complete") ? "上下文已压缩" : stage == "error" ? "上下文压缩失败" : "正在压缩上下文"}};
    }
    const auto told = meta.value("system_notice",Json::object());
    const auto code = text(told,"code");
    const auto line = lines.find(code);
    if (line == lines.end() && !verbatim.count(code)) return {};
    auto shown = line == lines.end() ? body : line->second;
    const auto params = told.is_object() ? told.value("params",Json::object()) : Json::object();
    auto detail = text(params,"objective",text(params,"error"));
    if (params.is_object() && params.contains("goal")) detail = text(params.at("goal"),"objective",detail);
    if (line != lines.end() && !detail.empty()) shown += "：" + one_line(detail,600);
    if (shown.empty()) return {};
    return {{"id",text(payload,"id",digest(shown))},{"kind","status"},{"text",shown.substr(0,shown.size() <= 16384 ? shown.size() : 0)}};
}

// What a finished tool did and to what, on one line: "新建 hello.py".
std::string tool_title(const Json& meta) {
    static const std::map<std::string,std::string> verbs = {
        {"Read","读取"},{"Created","新建"},{"Wrote","写入"},{"Edited","修改"},{"Patched","修改"},{"Deleted","删除"},{"Ran","运行"}};
    const auto summary = meta.value("tool_summary",Json::object());
    const auto verb = verbs.find(text(summary,"verb"));
    const auto object = text(summary,"object");
    if (verb == verbs.end() || object.empty()) return text(meta,"tool_name",text(meta,"tool","工具输出"));
    const auto done = meta.find("tool_success");
    const bool failed = done != meta.end() && done->is_boolean() && !done->get<bool>();
    return verb->second + " " + one_line(object) + (failed ? " 失败" : "");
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
    if (role == "system") return notice(payload,meta);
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

Json tool_started(const Json& payload) {
    static const std::map<std::string,std::string> verbs = {
        {"bash","运行"},{"file_read","读取"},{"file_write","写入"},{"file_edit","修改"}};
    const auto tool = text(payload,"tool"), preview = text(payload,"command_preview");
    const auto args = payload.value("args",Json::object());
    const auto path = args.is_object() ? text(args,"file_path") : std::string();
    const auto verb = verbs.find(tool);
    const auto& object = path.empty() ? preview : path;
    return {{"kind","tool"},{"id","tool:"+text(payload,"tool_call_id")},{"text",preview},
            {"title",verb == verbs.end() || object.empty() ? (tool.empty() ? std::string("工具") : tool)
                                                          : verb->second + " " + one_line(object)}};
}

Json tool_finished(const Json& payload) {
    Json metadata = {{"tool_name",text(payload,"tool")},{"tool_success",flag(payload,"success")}};
    if (payload.contains("summary")) metadata["tool_summary"] = payload.at("summary");
    auto output = text(payload,"output");
    if (output.empty()) output = "(无输出)";
    return message({{"id","tool:"+text(payload,"tool_call_id")},{"role","tool"},
                    {"content",std::move(output)},{"metadata",std::move(metadata)}});
}
} // namespace acecode::daemon::presentation
