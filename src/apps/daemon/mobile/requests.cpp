#include "present.hpp"
#include <algorithm>
#include <set>

namespace acecode::daemon::presentation {
using namespace ace::mobile;

Json approval(const Json& payload, const std::string& cwd) {
    const auto request = text(payload,"request_id");
    const auto args = payload.value("args",Json::object());
    const auto permission = args.is_object() ? args.value("permission",Json::object()) : Json::object();
    auto command = text(args,"command");
    const auto target = text(args,"cwd",text(args,"workdir",cwd));
    const auto mode = text(permission,"sandbox");
    const auto access = text(permission,"request");
    const auto tool = text(payload,"tool");
    bool complete = command.size() <= 32768 && !command.empty() && command.find('\0') == std::string::npos;
    const bool understood = (mode == "full-access" || mode == "workspace-write" || mode == "read-only")
        && (access == "use_default" || access == "require_escalated" || access == "with_additional_permissions");
    auto scope = mode == "full-access" ? std::string("完整访问") :
        mode == "workspace-write" ? std::string("工作区可写") : mode == "read-only" ? std::string("只读") : mode;
    if (permission.contains("additional_permissions"))
        scope += "\n" + permission.at("additional_permissions").dump(2);
    const bool safe = tool == "bash" && complete && understood && !target.empty() &&
        !flag(args,"truncated") && !flag(permission,"truncated") && scope.size() <= 16384;
    return {{"id","permission:" + request},{"request",request},{"kind","approval"},
            {"title",tool == "bash" ? "运行命令" : tool},{"directory",target},
            {"text",complete ? command : ""},{"safe",safe},{"scope",scope.size() <= 16384 ? scope : ""}};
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
