#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>
#include "config/saved_models.hpp"

namespace acecode {

enum class ExpertType {
    Agent,
    Team,
};

inline constexpr std::array<std::string_view, 3> kExpertAvatarStates = {
    "working",
    "needs_attention",
    "idle",
};
inline constexpr std::uintmax_t kMaxExpertAvatarBytes = 8 * 1024 * 1024;

using ExpertStateAvatars = std::map<std::string, std::string>;

bool is_known_expert_avatar_state(std::string_view state);
bool is_supported_expert_avatar_mime(std::string_view mime);
bool validate_expert_avatar_file(const std::filesystem::path& path,
                                 std::string* error = nullptr);

// Each capability class is independently optional:
//   nullopt      -> inherit the globally available capability set
//   empty vector -> explicitly allow none
//   values       -> allow only the named identifiers
//
// The manifest's existing top-level "skills" field is intentionally unrelated:
// it contains package-local Skill directories, while this structure contains
// stable names selected from the runtime capability catalog.
struct ExpertCapabilityScopes {
    std::optional<std::vector<std::string>> skills;
    std::optional<std::vector<std::string>> mcp_servers;
    std::optional<std::vector<std::string>> tools;
};

struct ExpertAgent {
    std::string id;
    std::string display_name;
    std::string profession;
    std::string instructions;
    std::filesystem::path document_path;
    std::vector<std::filesystem::path> skill_roots;
    ExpertCapabilityScopes capabilities;
    ModelSamplingOptions sampling;
    // expert.json 顶层 customInstructions;团队投影成员时随 Agent 一起复制。
    // 只能加在末尾:load_package 与测试按位置聚合初始化。
    std::string custom_instructions;
};

struct ExpertDefinition {
    std::string id;
    std::string version;
    ExpertType type = ExpertType::Agent;
    std::string display_name;
    std::string profession;
    std::string description;
    std::string avatar_path;
    // Package-relative values are safe for managed-detail DTOs. Resolved
    // values are validated contained files and never leave the process.
    ExpertStateAvatars state_avatar_refs;
    ExpertStateAvatars state_avatar_paths;
    std::string default_init_prompt;
    std::vector<std::string> tags;
    std::vector<std::string> expertise;
    std::vector<std::string> quick_prompts;
    std::string created_at;
    std::string updated_at;
    ExpertCapabilityScopes capabilities;

    ModelSamplingOptions sampling;

    std::string lead_agent_id;
    std::vector<ExpertAgent> agents;
    std::vector<std::string> member_agent_ids;
    std::vector<std::filesystem::path> skill_roots;
    bool references_existing_experts = false;
    std::string lead_expert_id;
    std::vector<std::string> member_expert_ids;

    std::filesystem::path package_root;
    std::string source; // "workspace" or "global"
    bool managed_global = false;

    const ExpertAgent* agent(const std::string& agent_id) const;
    const ExpertAgent* selected_agent(const std::string& member_id = {}) const;
    std::string avatar_identity(const std::string& member_id = {}) const;
    std::vector<std::filesystem::path> selected_skill_roots(
        const std::string& member_id = {}) const;
    ExpertCapabilityScopes selected_capabilities(
        const std::string& member_id = {}) const;
    ModelSamplingOptions selected_sampling(const std::string& member_id = {}) const;
    bool is_declared_member(const std::string& member_id) const;
};

struct ExpertDiagnostic {
    std::string path;
    std::string message;
};

struct ExpertAgentDraft {
    std::string id;
    std::string display_name;
    std::string profession;
    std::string instructions;
};

struct ExpertDraft {
    std::string id;
    std::string version = "1.0.0";
    ExpertType type = ExpertType::Agent;
    std::string display_name;
    std::string profession;
    std::string description;
    std::string default_init_prompt;
    std::vector<std::string> tags;
    std::vector<std::string> expertise;
    std::vector<std::string> quick_prompts;
    std::string created_at;
    std::string updated_at;
    ExpertCapabilityScopes capabilities;
    // Records whether the payload included a capabilities object. Updates are
    // authoritative either way: omitted managed scope keys mean inheritance,
    // while unknown capability extension keys remain package-owned data.
    bool capabilities_present = false;
    ModelSamplingOptions sampling;
    // Omission preserves existing package data; null/{} explicitly clears it.
    bool sampling_present = false;
    ExpertStateAvatars state_avatars;
    // Omitted preserves package-owned state data; a present object is
    // authoritative for the three known state keys, including explicit clear.
    bool state_avatars_present = false;
    // 单专家的自定义指令:缺省保留包里原值,显式空串清除。
    std::string custom_instructions;
    bool custom_instructions_present = false;
    ExpertAgentDraft lead;
    std::string lead_expert_id;
    std::vector<std::string> member_expert_ids;
};

class ExpertRegistry {
public:
    // Empty uses ~/.acecode/experts. Tests can inject a contained temporary root.
    explicit ExpertRegistry(std::filesystem::path global_root = {});

    const std::filesystem::path& global_root() const { return global_root_; }

    std::vector<ExpertDefinition> list(
        const std::string& working_dir,
        std::vector<ExpertDiagnostic>* diagnostics = nullptr) const;

    std::optional<ExpertDefinition> find(
        const std::string& working_dir,
        const std::string& id,
        std::vector<ExpertDiagnostic>* diagnostics = nullptr) const;

    bool create_global(const ExpertDraft& draft,
                       std::string* error = nullptr,
                       const std::string& working_dir = {}) const;
    bool update_global(const std::string& id,
                       const ExpertDraft& draft,
                       std::string* error = nullptr,
                       const std::string& working_dir = {}) const;
    bool delete_global(const std::string& id, std::string* error = nullptr) const;

    static bool valid_id(const std::string& id);
    static std::optional<ExpertDraft> draft_from_json(
        const nlohmann::json& value,
        std::string* error = nullptr);

private:
    std::filesystem::path global_root_;
    // Registry discovery and package transactions share deterministic
    // recovery paths. Serialize them per registry, including nested list/find
    // calls made by CRUD validation.
    mutable std::recursive_mutex io_mu_;
};

nlohmann::json expert_definition_to_json(const ExpertDefinition& expert,
                                         bool include_instructions = false);

// 专家自定义指令(expert_custom_instructions.cpp):清单顶层 customInstructions。
// load 写进包里每个 Agent;read 接受 custom_instructions / customInstructions,
// 缺省不动、空串清除,专家团不能写非空值;write 只对单专家生效;
// add 只在详情响应里加 custom_instructions。
bool load_expert_custom_instructions(const nlohmann::json& manifest,
                                     std::vector<ExpertAgent>* agents,
                                     std::string* error);
bool read_expert_draft_custom_instructions(const nlohmann::json& value,
                                           ExpertDraft* draft,
                                           std::string* error);
void write_expert_custom_instructions(nlohmann::json* manifest,
                                      const ExpertDraft& draft);
void add_expert_custom_instructions_json(nlohmann::json* result,
                                         const ExpertDefinition& expert);

const char* to_string(ExpertType type);

} // namespace acecode
