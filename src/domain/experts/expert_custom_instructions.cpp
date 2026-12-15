// 专家自定义指令:expert.json 顶层的 customInstructions。
//
// 会话绑定专家时,它代替设置 > 个性化里的全局自定义指令(全局的文本和开关都不再
// 生效,见 system_prompt.cpp::build_session_context_prompt)。只有单专家能写;
// 专家团的主理人和成员各用被引用专家自己的,由 list() 投影成员时随 Agent 复制。
#include "expert_registry.hpp"

#include "utils/encoding.hpp"

namespace acecode {
namespace {

using json = nlohmann::json;

constexpr const char* kManifestKey = "customInstructions";
constexpr std::size_t kMaxExpertCustomInstructionsBytes = 64 * 1024;

bool has_non_whitespace(const std::string& value) {
    return value.find_first_not_of(" \t\r\n") != std::string::npos;
}

bool validate_text(const json& value, const char* field, std::string* out,
                   std::string* error) {
    if (value.is_null()) {
        out->clear();
        return true;
    }
    if (!value.is_string()) {
        if (error) *error = std::string(field) + " must be a string";
        return false;
    }
    *out = value.get<std::string>();
    if (out->size() > kMaxExpertCustomInstructionsBytes || !is_valid_utf8(*out)) {
        if (error) *error = std::string(field) + " must be valid UTF-8 up to 64 KiB";
        return false;
    }
    return true;
}

} // namespace

bool load_expert_custom_instructions(const json& manifest,
                                     std::vector<ExpertAgent>* agents,
                                     std::string* error) {
    const auto it = manifest.find(kManifestKey);
    if (it == manifest.end()) return true;
    std::string text;
    if (!validate_text(*it, kManifestKey, &text, error)) return false;
    if (!agents) return true;
    for (auto& agent : *agents) agent.custom_instructions = text;
    return true;
}

bool read_expert_draft_custom_instructions(const json& value,
                                           ExpertDraft* draft,
                                           std::string* error) {
    auto it = value.find("custom_instructions");
    const char* field = "custom_instructions";
    if (it == value.end()) {
        it = value.find(kManifestKey);
        field = kManifestKey;
    }
    if (it == value.end()) return true;
    std::string text;
    if (!validate_text(*it, field, &text, error)) return false;
    if (draft->type == ExpertType::Team && has_non_whitespace(text)) {
        if (error) *error = "expert teams use each referenced member's custom instructions";
        return false;
    }
    draft->custom_instructions = std::move(text);
    draft->custom_instructions_present = true;
    return true;
}

void write_expert_custom_instructions(json* manifest, const ExpertDraft& draft) {
    if (!manifest || !draft.custom_instructions_present ||
        draft.type != ExpertType::Agent) {
        return;
    }
    if (has_non_whitespace(draft.custom_instructions)) {
        (*manifest)[kManifestKey] = draft.custom_instructions;
    } else {
        manifest->erase(kManifestKey);
    }
}

void add_expert_custom_instructions_json(json* result,
                                         const ExpertDefinition& expert) {
    if (!result || expert.type != ExpertType::Agent) return;
    const ExpertAgent* lead = expert.selected_agent();
    (*result)["custom_instructions"] = lead ? lead->custom_instructions : std::string();
}

} // namespace acecode
