#pragma once

#include "agent/request/swarm_context.hpp"
#include "agent/turn/turn_types.hpp"
#include "config/config.hpp"
#include "experts/expert_registry.hpp"
#include "prompt/diagram_guidance.hpp"
#include "prompt/system_prompt.hpp"
#include "session/todo_state.hpp"
#include "utils/uuid.hpp"
#include <optional>
#include <set>

namespace acecode { class SkillUsageStore; class MemoryService; }

namespace acecode::agent {
class PromptContextCache;

// The skill snapshot is retained for this capture/initial_context operation.
// MemoryService is a nullable borrowed service that outlives this call.
struct RequestContextOptions {
    std::optional<std::string> system_prompt_override;
    std::string cwd;
    std::shared_ptr<const SkillRegistry> skills;
    MemoryService* memory = nullptr;
    // 生效的记忆配置;本会话 /memory off 时 enabled=false(不注入、不给记忆工具)。
    std::optional<MemoryConfig> memory_config;
    std::string memory_project_dir;  // 会话项目目录;空 = 没有工作区,只有全局记忆
    std::string memory_session_key;  // 会话 id;切换 / 恢复会话时记忆快照随之重建
    std::optional<ProjectInstructionsConfig> project_config;
    std::optional<CustomInstructionsConfig> custom_config;
    std::optional<GitContextConfig> git_config;
    std::optional<ExpertDefinition> expert;
    std::string expert_member;
    ToolCapabilityPolicy tool_policy;
    int context_window = 128000;
    bool can_read_images = true;
    bool loop_active = false;
    SwarmContext swarm;
    std::string loop_context;
    std::string delegate_context;
    // 画图说明(prompt/diagram_guidance.hpp):None = 不加;子会话与群聊代答已降为 None。
    DiagramSurface diagram_surface = DiagramSurface::None;
    bool inline_visuals_enabled = false;
    SystemPromptWorktreeState worktree;
    SystemPromptEnvironment environment;
    SystemPromptSandboxState sandbox;
    SystemPromptModelState model;
    SystemPromptWorkspaceFolders folders;
    SkillUsageStore* skill_usage = nullptr; // nullable, borrowed for this call
    int skill_idle_days = 30;
    std::string plan_context;
    // 自动模式（试验）打开期间给主模型的说明;其它模式为空(openspec add-auto-review-mode D10)。
    std::string auto_review_context;
    // 用户关掉「下一步」框时的说明;开着为空。
    std::string next_step_context;
    // 最近一条用户发言来自把图转成静态图片的消息通道时的说明;否则为空。
    std::string channel_figures_context;
    // 当天日期(prompt/system_datetime.hpp::current_prompt_date)。空 = 不发这个分节;
    // 跨天时值变化,请求构造器只追加一条更新,不动静态前缀。
    std::string date_context;
    std::vector<TodoItem> todos;
};

// Every mutable request input is a value. Hook draining and session queries
// happen before build; the builder cannot consume a loop-owned queue.
struct RequestBuildInputs {
    bool replace_generated_context = false;
    bool emergency_profile = false;
    std::string session_cache_key;
    bool memory_active = false;
    std::string system_prompt;
    std::vector<ChatMessage> history;
    std::vector<ToolDef> tool_defs;
    std::vector<ToolDef> builtin_tool_defs;
    std::vector<ToolDef> mcp_tool_defs;
    PromptContextBlock skills;
    std::string skills_catalog_key;
    PromptContextBlock session;
    PromptContextCategoryBytes category_bytes;
    std::string swarm_context;
    std::string hook_context;
    std::string plan_context;
    std::string auto_review_context;
    std::string next_step_context;
    std::string channel_figures_context;
    std::string date_context;
    std::string execution_context;
    std::vector<TodoItem> todos;
};

class ApiRequestBuilder {
public:
    ApiRequestBuilder(ToolExecutor& tools, PromptContextCache& cache)
        : tools_(tools), cache_(cache) {}
    RequestBuildInputs capture(const RequestContextOptions& options,
                               std::vector<ChatMessage> history, bool emergency_profile);
    ApiRequestBundle build(RequestBuildInputs inputs);
    ApiRequestBundle compaction_request(const RequestContextOptions& options,
                                       const std::vector<ChatMessage>& history);
    // Called only when installing a successful replacement history.
    std::optional<ChatMessage> fresh_window_snapshot(const RequestContextOptions& options,
                                      const std::vector<ChatMessage>& replacement_history);
    const std::string& fallback_session_key() const { return fallback_session_key_; }
    std::vector<ChatMessage> initial_context(const RequestContextOptions& options) const;
    std::string static_system_prompt(const RequestContextOptions& options) const;
    static std::set<std::string> dormant_skills(const SkillRegistry* registry,
                                               SkillUsageStore* store, int idle_days);
    // 技能索引额外隐藏的技能:画图说明的 visual 部分不生效时隐藏 inline-visuals,
    // 免得看不到图的会话(TUI / headless / 开关关闭 / 子会话)去画 visual。
    static std::set<std::string> hidden_index_skills(const RequestContextOptions& options);
    static bool memory_active(const RequestContextOptions& options);
    static PromptContextBlock render_memory_snapshot(const RequestContextOptions& options);
    // 压缩 / 线程修复后调用:下一次请求按磁盘重建记忆快照。
    void invalidate_memory_snapshot();
private:
    const PromptContextBlock& frozen_memory_snapshot(const RequestContextOptions& options);
    ToolExecutor& tools_;
    PromptContextCache& cache_;
    const std::string fallback_session_key_ = generate_uuid();
};

} // namespace acecode::agent
