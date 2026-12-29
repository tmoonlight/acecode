#include "present.hpp"
#include <algorithm>
#include <set>

namespace acecode::daemon::presentation {
using namespace ace::mobile;

namespace {
constexpr size_t shown_limit = 128 * 1024;

std::string prefixed(const std::string& body, const char* mark) {
    std::string out;
    for (size_t start = 0; start < body.size();) {
        const auto end = std::min(body.find('\n',start),body.size());
        out += mark + body.substr(start,end - start) + "\n";
        start = end + 1;
    }
    return out;
}

// What a decision covers, in the words of the desktop card. The phone shows
// the text in full: a request it cannot show completely is decided there.
struct Subject {
    std::string style, title, target, text;
};

Subject subject(const std::string& tool, const Json& args, const std::string& cwd) {
    if (tool == "bash")
        return {"command","运行命令",text(args,"cwd",text(args,"workdir",cwd)),text(args,"command")};
    if (tool == "file_write") {
        const auto content = text(args,"content");
        return {"file","写入文件",text(args,"file_path"),content.empty() ? "（空文件）" : content};
    }
    if (tool == "file_edit") {
        return {"file",flag(args,"replace_all") ? "修改文件（所有匹配）" : "修改文件",text(args,"file_path"),
                prefixed(text(args,"old_string"),"- ") + prefixed(text(args,"new_string"),"+ ")};
    }
    if (tool == "apply_patch") {
        for (const auto* key : {"input","patchText","patch"})
            if (!text(args,key).empty()) return {"file","修改文件",cwd,text(args,key)};
    }
    if (tool == "ExitPlanMode") return {"plan","计划审批",cwd,text(args,"plan")};
    if (tool == "EnterPlanMode") return {"plan","进入 Plan 模式",cwd,"先探索并写计划，批准后再改代码。"};
    auto shown = args;
    if (shown.is_object()) shown.erase("permission");
    return {"tool",tool,cwd,shown.dump(2)};
}

// Why it is asking: the automatic check handed it over, or the model's reason.
std::string reason(const Json& args, const Json& permission) {
    std::string note;
    if (const auto review = permission.value("auto_review",Json::object()); !review.empty()) {
        const auto detail = text(review,"reason");
        note = text(review,"why") != "denial_limit" ? "自动检查没有结果，需要你来确认" :
            detail.empty() ? "自动检查拦下了这个操作" : "自动检查拦下了这个操作：" + detail;
    }
    const auto justification = text(args,"justification");
    if (!justification.empty()) note += (note.empty() ? "" : "\n") + justification;
    return note.size() <= 4096 ? note : std::string();
}
} // namespace

Json approval(const Json& payload, const std::string& cwd) {
    const auto request = text(payload,"request_id");
    const auto args = payload.value("args",Json::object());
    const auto permission = args.is_object() ? args.value("permission",Json::object()) : Json::object();
    const auto tool = text(payload,"tool");
    const auto item = subject(tool,args,cwd);
    const bool complete = args.is_object() && !item.text.empty() && item.text.size() <= shown_limit &&
        item.text.find('\0') == std::string::npos && !flag(args,"truncated") && !flag(permission,"truncated");
    bool safe = complete && !item.target.empty();
    bool repeatable = item.style != "plan";
    std::string scope;
    if (tool == "bash") {
        const auto mode = text(permission,"sandbox"), access = text(permission,"request");
        const bool additional = access == "with_additional_permissions";
        safe = safe && (mode == "full-access" || mode == "workspace-write" || mode == "read-only") &&
            (access == "use_default" || access == "require_escalated" || additional);
        scope = mode == "full-access" ? std::string("完整访问") :
            mode == "workspace-write" ? std::string("工作区可写") : mode == "read-only" ? std::string("只读") : mode;
        if (permission.contains("additional_permissions"))
            scope += "\n" + permission.at("additional_permissions").dump(2);
        safe = safe && scope.size() <= 16384;
        repeatable = additional || !text(permission,"always_allow_prefix").empty();
    }
    return {{"id","permission:" + request},{"request",request},{"kind","approval"},{"style",item.style},
            {"title",item.title},{"directory",item.target},{"text",complete ? item.text : ""},
            {"safe",safe},{"repeatable",safe && repeatable},{"note",reason(args,permission)},
            {"scope",scope.size() <= 16384 ? scope : ""}};
}

Json question(const Json& payload) {
    const auto request = text(payload,"request_id");
    auto result = Json::array();
    std::set<std::string> seen;
    if (payload.contains("questions") && payload.at("questions").is_array()) {
        for (const auto& item : payload.at("questions")) {
            auto prompt = text(item,"text",text(item,"question"));
            auto id = text(item,"id",prompt);
            if (prompt.empty() || id.empty() || !seen.insert(id).second || !item.contains("options")) {
                result.clear();
                break;
            }
            auto choices = Json::array();
            std::set<std::string> labels;
            for (const auto& option : item.at("options")) {
                auto label = text(option,"label");
                if (!label.empty() && labels.insert(label).second) choices.push_back({{"id",label},{"label",label}});
            }
            result.push_back({{"id",id},{"prompt",prompt},{"options",choices},{"multiple",flag(item,"multiSelect")},
                              {"custom",!item.contains("allowCustom") || flag(item,"allowCustom")}});
        }
    }
    return {{"id","question:"+request},{"request",request},{"kind","question"},{"questions",result}};
}

std::optional<AskUserQuestionResponse> answer(const Json& row, const Json& input) {
    AskUserQuestionResponse result;
    result.cancelled = flag(input,"cancelled");
    if (result.cancelled) return result;
    const auto& questions = row.at("questions");
    if (questions.empty() || !input.contains("answers") || !input.at("answers").is_array()
        || questions.size() != input.at("answers").size()) return std::nullopt;
    for (size_t i = 0; i < questions.size(); ++i) {
        auto& question = questions.at(i);
        auto& value = input.at("answers").at(i);
        AskUserQuestionAnswer reply;
        reply.question_id = text(value,"question_id");
        reply.custom_text = text(value,"custom_text");
        if (reply.question_id != text(question,"id") || reply.custom_text.size() > 8192 ||
            (!reply.custom_text.empty() && !flag(question,"custom")) ||
            !value.contains("selected") || !value.at("selected").is_array()) return std::nullopt;
        std::set<std::string> choices;
        for (auto& opt : question.at("options")) choices.insert(text(opt,"id"));
        for (auto& selected : value.at("selected")) {
            if (!selected.is_string() || !choices.erase(selected.get<std::string>())) return std::nullopt;
            reply.selected.push_back(selected.get<std::string>());
        }
        const auto count = reply.selected.size() + !reply.custom_text.empty();
        if (!count || (count > 1 && !flag(question,"multiple"))) return std::nullopt;
        result.answers.push_back(std::move(reply));
    }
    return result;
}
} // namespace acecode::daemon::presentation
