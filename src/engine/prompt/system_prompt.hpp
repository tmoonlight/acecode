#pragma once

#include "llm/model_family.hpp"
#include "tool/tool_executor.hpp"
#include <cstddef>
#include <set>
#include <string>
#include <vector>

namespace acecode {

class SkillRegistry;
struct ExpertDefinition;
class MemoryRegistry;
struct ProjectInstructionsConfig;
struct CustomInstructionsConfig;
struct MemoryConfig;
struct SkillMetadata;

struct PromptContextBlock {
    // Empty content means the block should not be sent.
    std::string content;
    // Stable key for session-local caching and diagnostics. Empty when content
    // is empty.
    std::string cache_key;
    // Optional diagnostic emitted when a new cached revision is installed.
    std::string warning;
};

enum class SkillMetadataBudgetUnit {
    Tokens,
    Characters,
};

struct SkillMetadataBudget {
    SkillMetadataBudgetUnit unit = SkillMetadataBudgetUnit::Characters;
    std::size_t limit = 0;
};

struct SkillIndexRenderReport {
    std::size_t total_count = 0;
    std::size_t included_count = 0;
    std::size_t omitted_count = 0;
    std::size_t truncated_description_chars = 0;
    std::size_t truncated_description_count = 0;

    std::string warning_message() const;
};

struct SkillIndexRenderResult {
    std::string content;
    // Optional Codex-style root alias table rendered before Available skills.
    std::vector<std::string> skill_root_lines;
    SkillIndexRenderReport report;
};

struct PromptCacheDiagnostics {
    std::string static_system_prompt_hash;
    std::string mutable_context_hash;
    std::string tool_schema_hash;
};

struct PromptContextCategoryBytes {
    std::size_t project_rules = 0;
    std::size_t skills = 0;
    std::size_t dynamic_context = 0;
};

// Optional session worktree facts injected into the static Environment block.
// These change only on EnterWorktree / ExitWorktree (or resume into one), so
// they stay in the cacheable system-prompt prefix with cwd.
// 静态 system prompt 的环境事实(openspec: agent-default-terminal /
// agent-toolchain-directories)。全部只随配置变化、不随时间变化,进 # Environment
// 不打穿 prompt cache 前缀。nullptr = 改动前行为(Windows 标 cmd.exe,无工具链行)。
struct SystemPromptEnvironment {
    std::string terminal_family;    // "cmd" / "powershell" / "bash" / "posix";空 = 未解析
    std::string terminal_program;   // 程序路径或裸名
    // (显示名, 目录),按 Python → Node.js → C# 顺序;空 = 不输出 Toolchains 行。
    std::vector<std::pair<std::string, std::string>> toolchains;
};

struct SystemPromptWorktreeState {
    bool active = false;
    std::string worktree_path;
    std::string worktree_branch;
    std::string original_cwd;
    // spawn_subagent 子会话共享父会话的 worktree:提示改为"父会话拥有它,
    // 别碰 Enter/ExitWorktree",且不给出返回 cwd(免得子代理想回主 checkout)。
    bool inherited = false;
};

struct SystemPromptSandboxState {
    std::string description;
};

// 当前模型的族信息(openspec add-gpt-apply-patch-adaptation)。GPT / Codex 系
// 模型的工具指引改为 apply_patch,并追加一段模型族行为指引。它只随模型切换
// 变化,所以留在可缓存的静态前缀里;nullptr = 改动前行为(file_edit /
// file_write 指引,输出逐字节不变)。
struct SystemPromptModelState {
    std::string model_id;
    ModelFamily family = ModelFamily::Default;
    bool prefers_apply_patch = false;
};

// 「编辑项目」里添加的附加工作目录(workspace.json extra_folders)。只随用户
// 保存变化,留在可缓存的静态前缀里。read_only 是有写边界(worktree / LOOP)时
// 因与主 checkout 重叠而收回写权限的那些;nullptr 或两者皆空 = 不输出任何行。
struct SystemPromptWorkspaceFolders {
    std::vector<std::string> additional;
    std::vector<std::string> read_only;
};

// Build the static system prompt with identity, stable environment info, and
// behavior rules. Per-request context such as current time/CWD, mutable project
// instructions, mutable memory index content, and full tool JSON schemas belong
// outside this string so provider prompt caches can reuse the static prefix
// across turns.
// active_model_can_read_images: 当前模型能否直接看图片附件(来自
// LlmProvider::supports_vision)。它只在切换模型时变化,所以留在可缓存的静态
// 前缀里不会打穿 prompt cache。默认 true 是 fail-open,与 provider 基类同口径。
std::string build_system_prompt(const ToolExecutor& tools, const std::string& cwd,
                                const SkillRegistry* skills = nullptr,
                                const MemoryRegistry* memory = nullptr,
                                const MemoryConfig* memory_cfg = nullptr,
                                const ProjectInstructionsConfig* project_instructions_cfg = nullptr,
                                const ToolCapabilityPolicy* effective_tool_policy = nullptr,
                                const SystemPromptWorktreeState* worktree = nullptr,
                                bool active_model_can_read_images = true,
                                const SystemPromptEnvironment* environment = nullptr,
                                const SystemPromptSandboxState* sandbox = nullptr,
                                const SystemPromptModelState* model = nullptr,
                                const SystemPromptWorkspaceFolders* workspace_folders = nullptr);

// Build provider-visible, session-scoped context blocks. These are assembled
// for the current API request only and must not be persisted into the visible
// transcript.
PromptContextBlock build_project_instructions_context_prompt(
    const std::string& cwd,
    const ProjectInstructionsConfig* cfg);
// 全局自定义指令;开关关闭或文本全是空白时返回空块。
PromptContextBlock build_custom_instructions_context_prompt(
    const CustomInstructionsConfig* cfg);
// 专家自己的自定义指令(expert.json 的 customInstructions,团队成员各用各的)。
// 会话绑定专家时由它代替全局自定义指令;没填就返回空块。
PromptContextBlock build_expert_custom_instructions_context_prompt(
    const ExpertDefinition* expert,
    const std::string& member_id = std::string());

// Skill index injection (openspec/changes/adopt-codex-skill-catalog):
// push a compact name+description+source-locator index into a dedicated,
// request-local high-priority context message so the model can pattern-match
// user requests against installed skills.
// Without this the model has zero visibility into the skill set and never
// calls skills_list proactively.

// Codex-compatible metadata budget: 2% of a known context window in tokens.
// Unknown windows (<=0) fall back to 8000 Unicode characters.
SkillMetadataBudget skills_index_budget(int context_window_tokens);

// Render Codex-compatible flat entries containing name, description, and a
// `file:` locator. Descriptions are capped at 1024 Unicode code points. If the
// full index does not fit, description space is allocated round-robin across
// every skill before any skill is omitted; a root-alias form is selected only
// when it improves the bounded result.
SkillIndexRenderResult format_skills_index_within_budget(
    const std::vector<SkillMetadata>& skills,
    SkillMetadataBudget budget,
    bool skills_list_available = true);

// Wrap the rendered index in a titled block with a content-hash cache key.
// Null registry or empty skill list yields an empty block (not sent).
// `dormant_names` (optional): skill names to hide from the rendered index
// (dormant skills stay available via explicit mention but are not listed).
// `gated_tools` (optional): built-in tools hidden until their skill loads.
// Their skills are never dormant, and a dedicated section lists each tool whose
// skill is installed with its trigger hint, outside the truncatable catalog.
// Requires skill_view, the only way a model can load the gating skill.
PromptContextBlock build_skills_index_context_prompt(
    const SkillRegistry* skills,
    int context_window_tokens,
    bool skill_view_available = true,
    bool skills_list_available = true,
    const std::set<std::string>* dormant_names = nullptr,
    const std::vector<SkillGatedToolInfo>* gated_tools = nullptr);

// gitStatus 快照块(openspec add-git-context):把 collector 采集的快照文本
// 包成带缓存 key 的块。空文本(非仓库/采集失败/disabled)→ 空块不发送。
// 快照按会话缓存由调用方(AgentLoop)负责,这里只做包装。
PromptContextBlock build_git_status_context_prompt(
    const std::string& snapshot_text);

PromptContextBlock build_expert_context_prompt(
    const ExpertDefinition* expert,
    const std::string& member_id = std::string(),
    bool spawn_subagent_available = true);

// memory_snapshot:按会话冻结的记忆快照(build_memory_snapshot_prompt 的结果,
// 由 AgentLoop 的 PromptContextCache 持有);nullptr 或空块 = 不注入记忆。
PromptContextBlock build_session_context_prompt(
    const std::string& cwd,
    const PromptContextBlock* memory_snapshot,
    const ProjectInstructionsConfig* project_instructions_cfg,
    const SkillRegistry* skills = nullptr,
    int context_window_tokens = 0,
    const CustomInstructionsConfig* custom_instructions_cfg = nullptr,
    const std::string& git_status_snapshot = std::string(),
    const ExpertDefinition* expert = nullptr,
    const std::string& expert_member_id = std::string(),
    PromptContextCategoryBytes* category_bytes = nullptr,
    bool skill_view_available = true,
    bool skills_list_available = true,
    bool spawn_subagent_available = true,
    bool include_skill_index = false);

// Build one-turn proactive delegation guidance. Empty output means swarm mode
// is disabled or the effective tool policy cannot expose spawn_subagent.
std::string build_swarm_mode_context_prompt(
    bool enabled,
    bool spawn_subagent_available);

// Deterministic helpers for prompt-cache diagnostics and tests.
std::string prompt_component_hash(const std::string& text);
std::string serialize_tool_schemas_for_prompt_cache(const std::vector<ToolDef>& tools);
PromptCacheDiagnostics build_prompt_cache_diagnostics(
    const std::string& static_system_prompt,
    const std::string& mutable_context,
    const std::vector<ToolDef>& tools);

} // namespace acecode
