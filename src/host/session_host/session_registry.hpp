#pragma once

// SessionRegistry: daemon 进程内多 session 的注册表(openspec add-web-daemon
// 任务 7.2)。TUI 模式不用这个 — TUI 直接持有一个 AgentLoop。
//
// 每个 session 是一个 SessionEntry,内部持有:
//   - AgentLoop(独立 worker thread)
//   - SessionManager(独立 in-memory state; persisted as canonical jsonl + meta)
//   - PermissionManager(独立 session_allowed_,mode/rules 从全局复制)
//   - AsyncPrompter(注入到 AgentLoop)
//
// 共享(整个 daemon 一份):
//   - ProviderAccessor (provider 实例 + 锁,daemon 启动时建立)
//   - ToolExecutor (工具注册表 + MCP)
//   - 全局 cwd
//   - SkillRegistry / MemoryRegistry / 各种 *Config

#include "agent/agent_loop.hpp"
#include "config/config.hpp"
#include "permissions/permissions.hpp"
#include "llm/llm_provider.hpp"
#include "provider/auto_review_model.hpp"
#include "provider/session_model_binding.hpp"
#include "config/saved_models.hpp"
#include "experts/expert_registry.hpp"
#include "skills/skill_registry.hpp"
#include "tool/tool_executor.hpp"
#include "session/ask_user_question_prompter.hpp"
#include "session/permission_prompter.hpp"
#include "session/session_client.hpp"
#include "session/session_manager.hpp"
#include "follow_up_prompt_service.hpp"
#include "utils/joining_thread.hpp"
#include "utils/lifetime_token.hpp"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <deque>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace acecode {

class HookManager;
class MemoryRuntime;
class ActiveSessionPowerGuard;
class McpManager;

std::string default_no_workspace_cache_root();
std::string no_workspace_session_cwd(const std::string& session_id,
                                     const std::string& cache_root = {});
std::vector<std::string> list_no_workspace_session_cwds(const std::string& cache_root = {});

// no-workspace 会话的兜底 meta 查找:先按 id 推导的直连缓存目录读 meta,
// 未命中再枚举缓存根下全部会话目录逐个尝试;只认 meta.no_workspace 的命中。
// 这类会话的 meta 落在 cache/no-workspace/<id>/ 对应的项目目录下,按调用方
// cwd 的常规 workspace 解析永远找不到 —— web resume 路由用这一份兜底。
std::optional<SessionMeta> find_no_workspace_session_meta(const std::string& id,
                                                          const std::string& cache_root = {});

// Per-session owner. Stop the loop explicitly before destroying any dependency;
// prompter pointers are borrowed aliases into the loop, snapshots have shared lifetimes.
struct SessionEntry {
    ~SessionEntry();
    std::string id;
    std::string cwd;
    std::string workspace_hash;
    bool no_workspace = false;
    // spawn_subagent 派生深度(0 = 普通会话)。见 SessionOptions::subagent_depth。
    int subagent_depth = 0;
    // 非空 = spawn_subagent 子会话的父会话 id(随 meta 持久化,resume 恢复)。
    std::string parent_session_id;
    std::string expert_id;
    std::string expert_member_id;
    bool expert_missing = false;
    std::optional<ExpertDefinition> expert;
    // Monotonic UI-binding intent. A metadata-only detach increments this so
    // an older expert switch waiting behind a turn cannot reattach itself.
    std::uint64_t expert_binding_revision = 0;
    bool loop_execution = false;
    std::string loop_id;
    std::string loop_run_id;
    // 只为推送运行状态而挂的常驻订阅个数(WebServer::track_subagent),不算「有人在看」。
    std::atomic<std::size_t> status_listeners{0};
    // spawn_subagent 的主 checkout 监视:父会话在 worktree 里时记下派生时刻
    // 主 checkout 的 git status 行,子会话结束后比对,把绕过 worktree 的写入
    // 附进 wait 结果(见 spawn_subagent_tool.cpp::append_workspace_watch_report)。
    // 只在父会话的工具线程上读写。
    std::string workspace_watch_cwd;
    std::vector<std::string> workspace_watch_baseline;
    // Serializes profile selection, reload, reasoning overrides and request
    // snapshot acquisition, including persistence failure rollback.
    // Never acquire the AgentLoop queue gate while holding this mutex.
    std::mutex model_control_mu;
    // Explicit task override and effective expert + task overlay. Mutations
    // after construction hold model_control_mu; resolvers capture by value.
    ModelSamplingOptions sampling;
    ModelSamplingOptions effective_sampling;
    std::shared_ptr<SessionModelBinding> model_binding;
    std::shared_ptr<SkillRegistry>       skill_registry;
    // Inputs required to re-apply a changed global Skill policy without
    // losing expert package roots or the expert's independent allowlist.
    std::vector<std::filesystem::path>   expert_skill_roots;
    std::optional<std::vector<std::string>> expert_skill_allowlist;
    ToolCapabilityPolicy                tool_capability_policy;
    std::unique_ptr<SessionManager>     sm;
    std::unique_ptr<PermissionManager>  perm;
    std::unique_ptr<AgentLoop>           loop;
    AsyncPrompter*                       prompter = nullptr; // owned by loop after move
    // Nullable borrowed alias; AgentLoop exclusively owns both prompters.
    AskUserQuestionPrompter* ask_prompter = nullptr;
};

// SessionRegistryDeps: 构造 SessionRegistry 时一次性传入的"全局共享物"。
// 通过引用持有,生命周期由调用方保证(典型: daemon worker.cpp)。
struct SessionRegistryDeps {
    AgentLoop::ProviderAccessor      provider_accessor;
    ToolExecutor*                    tools = nullptr;
    std::string                      cwd;
    const AppConfig*                 config = nullptr;
    // Production daemon shares this mutex with WebServer's AppConfig reads and
    // writes. TUI/test adapters may leave it null when config is immutable or
    // externally serialized.
    std::shared_mutex*               config_mutex = nullptr;
    // Optional: reload model profiles from config.json (hand edits) into the
    // live config before a session checks the saved-models revision. Runs
    // before each ordinary send and each model reload; must take config_mutex
    // itself. The daemon wires refresh_model_config_if_changed.
    std::function<void()>            sync_model_config;
    PromptConfigProvider             prompt_config; // Optional owned snapshot publisher (TUI).
    const SkillRegistry*             skill_registry = nullptr;
    const ExpertRegistry*            expert_registry = nullptr;
    // 记忆运行时(create_memory_runtime 创建);全部会话与子会话共用。可空。
    std::shared_ptr<MemoryRuntime>   memory;
    // 写进会话 meta 的入口标识(headless 传 "headless",记忆摘要据此跳过)。
    std::string                      session_surface = "daemon";
    // 系统提示画图说明的显示面:daemon worker 设为 Web;headless / 测试留 None。
    // 只在不传 prompt_config 时生效(TUI 由自己的 prompt_config 提供)。
    DiagramSurface                   diagram_surface = DiagramSurface::None;
    const ProjectInstructionsConfig* project_instructions_cfg = nullptr;
    const CustomInstructionsConfig*  custom_instructions_cfg = nullptr;
    HookManager*                     hook_manager = nullptr;
    // Shared MCP runtime. Explicit expert MCP selections may start a
    // configured server even when its daemon-global default is disabled.
    McpManager*                      mcp_manager = nullptr;
    // Headless resolves its project overlay before applying --enable-mcp.
    bool                             load_project_mcp = true;
    // 全局 PermissionManager(用于派生 per-session perm 的 mode + rules
    // 起始值)。每个 session 自己的 PermissionManager 是独立实例,session_allowed_
    // 不串。
    PermissionManager*               template_permissions = nullptr;
    // Optional process-wide power guard. When present, every session loop
    // contributes its busy/idle transitions to this guard.
    ActiveSessionPowerGuard*          power_guard = nullptr;
    // Empty = ~/.acecode/cache/no-workspace. Tests may override to avoid
    // creating cache directories in the real user home.
    std::string                      no_workspace_cache_root;
    // Optional hidden-title runner override for embedders and deterministic
    // registry tests. Production callers leave this empty and use the
    // configured model provider.
    std::function<std::optional<std::string>(const std::string&)>
                                     auto_title_generator;
    // Optional composer-prediction generator override for tests whose fake model
    // counts requests. Empty = the configured summary-model chain.
    FollowUpPromptService::Generator follow_up_generator;
};

enum class ExpertSwitchStatus {
    Accepted,
    UnknownSession,
    UnknownExpert,
    Failed,
};

struct ExpertSwitchResult {
    ExpertSwitchStatus status = ExpertSwitchStatus::Failed;
    std::optional<ExpertDefinition> expert;
    std::string error;
    bool busy = false;
    bool pending = false;
    bool applied = false;
    std::string effective_boundary;
    std::uint64_t control_sequence = 0;
    bool draft_text_present = false;
    std::string draft_text;
};

enum class ExpertDetachStatus {
    Detached,
    UnknownSession,
    Failed,
};

struct ExpertDetachResult {
    ExpertDetachStatus status = ExpertDetachStatus::Failed;
    std::string error;
    // Detaching only clears the durable/UI binding. The running AgentLoop
    // intentionally retains the expert context it has already loaded.
    bool context_retained = true;
};

class SessionReasoningValidationError : public std::invalid_argument {
public:
    SessionReasoningValidationError()
        : std::invalid_argument("reasoning effort is not supported by the enabled model") {}
};

enum class SessionReasoningStatus { Updated, UnknownSession, InvalidEffort, Unavailable, Failed };

struct SessionReasoningResult {
    SessionReasoningStatus status = SessionReasoningStatus::Failed;
    SessionModelState state;
    std::string error;
};

class SessionRegistry {
public:
    explicit SessionRegistry(SessionRegistryDeps deps);
    ~SessionRegistry();

    // Terminal, idempotent operation from the external owner, never a session
    // worker or registry lifecycle task. Stops admission, joins all producers,
    // and releases session writers even when clients retain entry snapshots.
    void shutdown_all();

    // Reap completed handles and report still running background work.
    std::size_t background_task_count();

    SessionRegistry(const SessionRegistry&) = delete;
    SessionRegistry& operator=(const SessionRegistry&) = delete;

    // 创建新 session。返回的 id 会预分配给 SessionManager,所以后续首次落盘
    // 使用同一个 canonical `<session-id>.jsonl`,不会出现 registry id 与磁盘 id
    // 分裂。
    std::string create(const SessionOptions& opts);

    // 从磁盘历史恢复 session 到 daemon 内存 registry。若 id 已 active,直接
    // 返回 true;若磁盘没有该 id,返回 false。同一 daemon 不允许同 id 双上下文。
    bool resume(const std::string& id, const SessionOptions& opts = {});

    // 找一个 entry 并延长其生命周期。HTTP/WS handler 等跨锁使用 entry 的
    // 调用方应使用 acquire(),避免 destroy() 并发释放对象。
    std::shared_ptr<SessionEntry> acquire(const std::string& id);

    // 兼容旧测试/少量即时读取路径。返回 raw 指针由调用者立刻使用,不要存储;
    // 需要跨锁使用时必须改用 acquire()。
    SessionEntry* lookup(const std::string& id);

    // 销毁 session。abort 当前 LLM/tool + join worker + 移出 map。
    // expected is a call-scoped borrow. When supplied, keep any replacement entry.
    bool destroy(const std::string& id, const SessionEntry* expected = nullptr);

    // 把没人在用的会话连同它的子代理移出内存,归还线程、内存和写入租约;记录都在盘上,之后
    // 照常恢复(session_registry_release.cpp)。正在跑、有后台任务、有活动目标、有页面订阅、
    // 有请求正拿着、属于网状蜂群的都不放。last_seq 由调用方保存,初值 0:两次调用之间会话
    // 发过事件就不放,只更新它。
    enum class IdleRelease { Released, InUse, NotLoaded };
    IdleRelease release_idle_session(const std::string& id, std::uint64_t& last_seq);
    // acquire();会话是本进程刚释放掉的就先恢复。给手里的列表还没刷新的页面用。
    std::shared_ptr<SessionEntry> acquire_or_restore(const std::string& id);

    // Queue lifecycle work on a registry-owned external thread. Self-deletion
    // uses this after its turn boundary so destroy() never joins the AgentLoop
    // from that loop's own worker. All queued tasks are joined on destruction.
    bool enqueue_lifecycle_task(std::function<void()> task);

    // A queued session control retains neither the entry nor the registry.
    // Execution validates the entry identity; callback arguments are borrowed
    // only for this call. Keep captured payloads independent of these owners.
    ControlEnqueueReceipt enqueue_entry_control(
        const std::shared_ptr<SessionEntry>& entry,
        std::function<bool(SessionRegistry&, SessionEntry&)> control);

    // 列出当前 daemon 内活跃 session 的元数据(只看内存,不读磁盘历史)。
    std::vector<SessionInfo> list_active() const;

    // Read or switch the effective model for one active session. Switching
    // affects future turns for that session only; an in-flight turn keeps the
    // provider shared_ptr snapshot it already captured.
    std::optional<SessionModelState> current_model_state(const std::string& id) const;
    SessionReasoningResult set_reasoning_effort(
        const std::string& id, const std::optional<std::string>& effort);
    bool model_profile_used_by_busy_session(const std::string& model_name) const;
    // 先读入 config.json 的改动,再看新建会话能不能按这个名字找到模型(含账号模型)。
    // 定时任务启动前用;没接配置时返回 nullopt。
    std::optional<bool> has_model_profile(const std::string& model_name);
    // Recompute and publish only the context budget for active sessions that
    // still reference model_name. Stable-name edits only: a renamed profile is
    // intentionally not treated as the same reference.
    std::size_t sync_model_context_window(const std::string& model_name,
                                          const ModelProfile& profile);
    bool switch_model(const std::string& id,
                      const ModelProfile& profile,
                      SessionModelState* out = nullptr,
                      std::string* error = nullptr);
    std::optional<SessionModelReloadResult> reload_model_profile(
        const std::string& id,
        bool force);

    // Current active session permission mode. These are intentionally
    // session-scoped so Web UI changes do not affect unrelated sessions.
    std::optional<PermissionMode> permission_mode(const std::string& id) const;
    bool set_permission_mode(const std::string& id, PermissionMode mode);

    // Validate and queue an expert binding update on the session's AgentLoop.
    // The update is serialized with chat turns, persists to session metadata,
    // and rebuilds the component-scoped Skill registry before later turns run.
    ExpertSwitchResult switch_expert(const std::string& id,
                                     const std::string& expert_id,
                                     std::optional<std::string> draft_text =
                                         std::nullopt);

    // Clear only the durable/UI expert binding. This deliberately does not
    // enqueue an AgentLoop control, rebuild prompts or capability registries,
    // or mutate provider context/KV-cache state.
    ExpertDetachResult detach_expert(const std::string& id);

    // Return the currently effective per-session Skill registry as a shared,
    // immutable-lifetime snapshot. Pointer replacement during an expert switch
    // is serialized by the registry mutex.
    std::shared_ptr<const SkillRegistry> skill_registry_snapshot(
        const std::string& id) const;

    // Re-apply a changed daemon-wide Skill policy to every active session
    // while preserving each session's expert package roots and allowlist.
    // Existing registry objects are reconfigured in place so AgentLoop and
    // Skill tools never retain a stale pointer.
    void refresh_skill_policy(const AppConfig& config);

    // Recompute the MCP allowlist inherited by every active session after a
    // global toggle. Explicit expert selections remain authoritative.
    void refresh_mcp_policy(const AppConfig& config);

    // Whether an attached expert in any active session explicitly selects the
    // named MCP server. Used to avoid tearing down shared runtime tools that an
    // expert still needs after the global default is disabled.
    bool expert_requires_mcp_server(const std::string& name,
                                    const std::string& scope = {}) const;

    // 安全中心(openspec add-security-center):设置页改了 config.sandbox / 托管
    // 规则文件之后,把新状态下发到每个活跃会话。经 enqueue_control 与回合串行,
    // 不在模型请求中途翻转策略;空闲会话立即生效。返回入队的会话数。
    std::size_t refresh_sandbox_config(const SandboxConfig& sandbox);
    std::size_t refresh_exec_rules();

    // 工具前言(add-tool-preamble):设置页改了 config.agent_loop.tool_preamble
    // 之后直接下发到每个活跃会话 —— AgentLoop 每次用时取快照,不必等回合边界。
    // 返回下发的会话数。
    std::size_t refresh_tool_preamble_config(const ToolPreambleConfig& cfg);

    // Fire-and-forget hidden title generation for the first visible user input.
    // It never writes to transcript or blocks send_input.
    void maybe_start_auto_title(const std::string& id, const UserInput& input);

    // Daemon-wide default for sessions created after this call. Existing
    // sessions remain session-scoped and are not mutated here.
    PermissionMode default_permission_mode() const;
    void set_default_permission_mode(PermissionMode mode);

    BuiltinCommandResult execute_builtin_command(
        const std::string& id,
        const BuiltinCommandRequest& request);

    // 编辑并重发(session_registry_history.cpp):受理后由会话自己的工作线程截断记录并
    // 开新回合。调用方等 receipt 完成再读 result;没受理时 result 已经是最终结论。
    struct PendingEditedMessage {
        ControlEnqueueReceipt receipt;
        std::shared_ptr<EditedMessageResult> result;
    };
    PendingEditedMessage submit_edited_message(const std::string& id,
                                               const EditedMessageRequest& request);

    // Run a one-turn, tool-free question against the latest provider-facing
    // context snapshot. This never mutates AgentLoop/SessionManager state.
    SideQuestionResult ask_side_question(const std::string& id,
                                         const std::string& question);
    // Streaming side chat; the model may call read-only built-in tools only.
    SideChatResult stream_side_chat(const std::string& id,
                                    const std::string& question,
                                    const std::vector<SideChatMessage>& history,
                                    SideChatCancellation& cancellation,
                                    const SideChatStreamCallback& callback,
                                    const SideChatToolCallback& on_tool = {},
                                    const SideChatMainSessionSender& send_to_main = {},
                                    const SideChatInputOptions& input = {});

    // Resolve persisted metadata to displayable model state without activating
    // the session. Used by web endpoints for inactive disk sessions.
    std::optional<SessionModelState> model_state_from_meta(const SessionMeta& meta) const;

    // 当前活跃 session 数(测试 / 监控用)。
    std::size_t size() const;

    // 无工作区会话的缓存根;空 = 默认 ~/.acecode/cache/no-workspace。
    const std::string& no_workspace_cache_root() const { return deps_.no_workspace_cache_root; }

    // ---- git 感知辅助(openspec add-webui-git-session-pill)----

    // workspace cwd 下是否有会话正在跑回合。checkout 安全门:agent 写文件
    // 写一半被切分支是数据灾难,保守到整个 workspace 粒度。
    bool any_busy_in_cwd(const std::string& cwd) const;

    // 本 daemon 里是否有任何会话正在跑回合(数据目录迁移的前置门:复制期间
    // 有会话落盘会让新目录少数据)。
    bool any_busy() const;

    // 判定条件与 any_busy 相同的会话 id 列表(按字典序排序)。用途是数据目录迁移被
    // SESSIONS_BUSY 拒绝时,在日志与 409 响应里列出到底是哪些会话占着 —— 只给一个
    // bool 时,用户看到「有会话在运行」却找不到是哪个。
    std::vector<std::string> busy_session_ids() const;

    // checkout 成功后标记该 workspace 全部会话的 gitStatus 快照过期
    // (AgentLoop::invalidate_git_snapshot,线程安全)。
    void invalidate_git_snapshots_in_cwd(const std::string& cwd);

    // Web 首条消息的 worktree 前置步骤:为"尚无消息"的会话创建(或复用)
    // `ses-<id前8位>` worktree(基线 = base_branch,空 = 默认 origin/<默认分支>
    // 策略)并切会话 cwd。会话存储位置不动(与 EnterWorktree 工具同语义)。
    struct WebWorktreeResult {
        bool ok = false;
        int http_status = 500;     // 失败时给路由层的语义状态码
        std::string error;
        std::string worktree_path;
        std::string worktree_branch;
    };
    WebWorktreeResult enter_worktree_for_web(const std::string& id,
                                             const std::string& base_branch);

    // 用户停止一个会话(session_registry_stop.cpp)。主会话:停回合和它的子代理,后台命令
    // 继续跑;子代理:连同它启动的后台命令一起停,父会话的后台任务记为「用户停的」。
    // 只想中止回合(修复会话、关闭流程)直接用 AgentLoop::abort()。
    bool stop_by_user(const std::string& id);
    // Installed by MeshAgentService: stops every mesh agent below the session.
    using AgentTreeStop = std::function<void(const std::string& session_id)>;
    void set_agent_tree_stop(AgentTreeStop stop);

    // ---- 蜂群模式(会话级 off / star / mesh,session_registry_swarm.cpp)----
    // Installed by MeshAgentService: a non-empty result refuses the change
    // (leaving mesh while the agent tree still has running work).
    using SwarmModeGuard = std::function<std::string(
        const std::string& session_id, SwarmMode from, SwarmMode to)>;
    void set_swarm_mode_guard(SwarmModeGuard guard);
    // Persists the mode and publishes it for the session's next turn.
    bool set_swarm_mode(const std::string& id, SwarmMode mode, std::string* error = nullptr);
    std::optional<SwarmMode> swarm_mode(const std::string& id) const;
    // 自动模式:当前配置下的裁决模型(没配置或名字已不存在时 profile 为空)。
    AutoReviewModelChoice auto_review_model_snapshot() const;
    // 输入框预测消息:回合结束时生成并存盘,打开会话只读(session_registry_follow_up.cpp)。
    FollowUpPromptService& follow_up_prompts() { return follow_up_prompts_; }

    // Request-builder view of a mode: mesh roots are /root, children keep path.
    agent::SwarmContext swarm_context_for(SwarmMode mode, const std::string& agent_path) const;

private:
    agent::SwarmContext apply_swarm_identity(SessionEntry& entry, const SessionOptions& opts,
                                             const SessionMeta* resumed_meta);
    BuiltinCommandResult execute_swarm_builtin(SessionEntry& entry,
                                               const BuiltinCommandRequest& request);
    BuiltinCommandResult execute_advisor_builtin(SessionEntry& entry, const BuiltinCommandRequest& request);
    std::optional<ModelProfile> advisor_profile_snapshot(const std::string& name) const;
    SessionPromptConfig prompt_config_snapshot() const;
    std::shared_ptr<SessionEntry> make_entry_locked(const std::string& id,
                                                     const SessionOptions& opts,
                                                     const SessionMeta* resumed_meta);
    void restore_loop_history(SessionEntry& entry,
                              const std::vector<ChatMessage>& messages) const;
    // 在会话的工作线程上执行;返回 false 时对话原样保留,原因写进 result。
    bool remove_from_user_message(SessionEntry& entry, const std::string& user_message_id,
                                  bool restore_files, EditedMessageResult& result) const;
    void start_auto_title_attempt(const std::string& id, std::string text);
    void finish_auto_title_attempt(const std::string& id,
                                    const std::optional<std::string>& title);
    bool begin_creation();
    void end_creation();
    void handle_auto_title_turn_finished(const std::string& id,
                                         const std::string& status);
    void start_follow_up_prompt(const std::string& id, const std::string& status);

    // 释放过的会话:在哪恢复,以及只存在于内存里的定时任务执行身份。
    struct ReleasedSession {
        std::string id;
        SessionOptions options;
    };
    const SessionOptions* find_released_locked(const std::string& id) const;
    void remember_released_locked(ReleasedSession session);
    void forget_released_locked(const std::string& id);

    SessionRegistryDeps                                          deps_;
    mutable std::mutex                                            mu_;
    std::unordered_map<std::string, std::shared_ptr<SessionEntry>> entries_;
    std::deque<ReleasedSession> released_; // 旧的在前,受 mu_ 保护。
    std::atomic<bool>                                              shutting_down_{false};
    std::mutex shutdown_mu_;
    std::mutex creation_mu_;
    std::condition_variable creation_cv_;
    std::size_t creations_in_flight_ = 0;
    // 同 id resume 单飞:web 端 resume 从独占 app_config_mu 降级为共享锁后,
    // 同一会话的并发 resume 不再被外层锁偶然串行化。两个 make_entry 同时
    // 跑会各自 start_session / 抢 writer lease,输家析构时还可能把赢家的
    // lease 清掉 —— 必须在入口处按 id 串行,后到者等首个完成后直接命中
    // entries_ 返回。
    std::mutex                                                    resume_inflight_mu_;
    std::condition_variable                                       resume_inflight_cv_;
    std::unordered_set<std::string>                               resume_inflight_;
    std::unordered_set<std::string> releasing_; // 受 resume_inflight_mu_ 保护。
    mutable std::mutex swarm_guard_mu_;
    SwarmModeGuard swarm_guard_;
    AgentTreeStop agent_tree_stop_; // Guarded by swarm_guard_mu_.
    FollowUpPromptService follow_up_prompts_;
    ReapingThreadSet title_threads_;
    ReapingThreadSet lifecycle_threads_;
    LifetimeToken lifetime_;
};

} // namespace acecode
