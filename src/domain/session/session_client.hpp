#pragma once

// SessionClient: 会话客户端抽象层(openspec add-web-daemon Section 7)。
//
// 一个 SessionClient 给"上层调用者"(daemon HTTP handler / 浏览器侧 RemoteClient
// / 未来 IDE 插件等)提供统一接口去管理 AgentLoop 实例:create/list/destroy +
// 订阅事件流 + 发输入 + 回应权限请求 + abort。
//
// v1 只有一个实现 LocalSessionClient(同进程,直接持有 SessionRegistry)。
// 浏览器侧的 RemoteSessionClient 由前端 change(add-web-chat-ui)落地。
//
// 设计原则:
//   - 接口 hpp 不依赖任何具体实现头(只 string + json + functional + 标准库)
//   - SessionEvent 是事件流的最小公共表示;AgentLoop 内部产物经 adapter 转过来
//   - SessionClient 方法可阻塞(create/list);事件订阅是 push 模式(回调)

#include "config/saved_models.hpp"

#include <cstdint>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "llm/llm_provider.hpp"
#include "session_storage.hpp"

namespace acecode {

// ----- 事件流 -----

// SessionEvent::Kind 与 spec design.md WS 协议的 type 一一对应。
// 服务端 → 客户端方向。
enum class SessionEventKind {
    Token,             // payload: {"text": "..."}
    Reasoning,         // payload: {"text": "..."} (DeepSeek thinking 等)
    AgentProgress,     // payload: {"phase":"...", "label":"...", ...} (Web activity indicator)
    ModelStepStart,    // payload: {"step_index":N}
    ModelStepFinish,   // payload: {"step_index":N,"reason":"...","usage":{...}}
    Message,           // payload: 一条完整 ChatMessage(JSON 序列化形式)
    ToolStart,         // payload: {"tool":"...", "command_preview":"..."}
    ToolUpdate,        // payload: {"tool":"...", "tail":[...], "partial":"...", "total_lines":N, "total_bytes":N}
    ToolEnd,           // payload: {"tool":"...", "result_summary": {...}, "ok": bool}
    TurnDiff,          // payload: persisted turn_net_diff record
    PermissionRequest, // payload: {"request_id":"...", "tool":"...", "args": {...}}
    PermissionClosed,  // payload: {"request_id":"...","choice":"...","reason":"..."}
    QuestionRequest,   // payload: {"request_id":"...", "questions":[...]} (AskUserQuestion 工具)
    QuestionClosed,    // payload: {"request_id":"...", "reason":"..."} (AskUserQuestion lifecycle)
    Usage,             // payload: {"input": N, "output": N, ...}
    // Full visible transcript replacement for retry/recovery cleanup. Normal
    // compact success appends marker messages and a hidden checkpoint instead.
    TranscriptReplace, // payload: {"messages": [...]}
    // The user edited a message: it and everything after it left the
    // conversation. The edited message follows as an ordinary new turn.
    TranscriptRewound, // payload: {"user_message_id":"..."}
    GoalUpdated,       // payload: {"session_id":"...", "goal": {...}}
    GoalCleared,       // payload: {"session_id":"..."}
    TodoUpdated,       // payload: {"session_id":"...", "todos": [...], "summary": {...}}
    BackgroundTask,    // payload: {"task": {...}} 后台命令 / 后台子代理开始、结束或状态变化
    SessionUpdated,    // payload: {"session_id":"...", "title":"...", ...}
    BusyChanged,       // payload: {"busy":bool,"outcome"?:...,"turn_id"?:...,"usage"?:{...}}
    Done,              // regular turn: {"outcome":...,"turn_id":"...","usage":{...}}
    Error,             // payload: {"reason":"...", "request_id":"..."(可选)}
};

struct SessionEvent {
    SessionEventKind kind;
    std::uint64_t    seq = 0;        // 该 session 内单调递增,从 1 开始
    std::int64_t     timestamp_ms = 0;
    nlohmann::json   payload;
    // Delivery provenance only. The dispatcher marks catch-up copies, never
    // the retained event or its application payload.
    bool            replayed = false;
};

// ----- 客户端 → 服务端的命令 -----

enum class PermissionDecisionChoice {
    Allow,
    Deny,
    AllowSession,  // = AlwaysAllow,这次允许 + 本 session 内不再问
    AllowScoped,   // bash:只放行确认框建议的目录(会话授权),留在沙盒里执行
    AllowRemember, // bash:允许 + 把命令前缀写进规则文件
};

struct PermissionDecision {
    std::string request_id;
    PermissionDecisionChoice choice = PermissionDecisionChoice::Deny;
};

enum class BuiltinCommandStatus {
    Accepted,
    UnknownSession,
    UnsupportedCommand,
    Failed,
};

struct BuiltinCommandRequest {
    std::string name;
    std::string args;
    std::string display_text;
};

struct BuiltinCommandResult {
    BuiltinCommandStatus status = BuiltinCommandStatus::Failed;
    std::string message;
};

enum class TurnSteerStatus {
    Accepted,
    InvalidInput,
    UnknownSession,
    NoActiveTurn,
    NonSteerable,
    TurnMismatch,
    QueueFull,
    // interject_question 专用:request_id 对应的问题已不再挂起(已回答 /
    // 超时 / 关闭 / 会话没有异步提问通道)。输入未被提交,调用方退回普通路径。
    NoPendingQuestion,
    // send_steer_now / withdraw_steer 专用:这条插话已不在待送达队列里
    // (模型已经读到、随回合结束丢弃,或从未插进来)。什么都没改变。
    NotPending,
};

// 「编辑并重发」:最后一条用户消息连同它之后的内容移出对话,再以 input 开新回合。
struct EditedMessageRequest {
    std::string user_message_id;  // 调用方看到的最后一条用户消息;已不是最后一条就拒绝
    UserInput input;
    bool restore_files = false;   // 先把这条消息之后改动过的文件还原
};

enum class EditedMessageStatus {
    Accepted,
    UnknownSession,
    Busy,              // 有回合在跑或在排队
    NotLatest,         // user_message_id 不是最后一条用户消息
    FilesNotRestored,  // 文件没能全部还原,对话原样保留
    Failed,            // 记录没能改写,对话原样保留
};

struct EditedMessageResult {
    EditedMessageStatus status = EditedMessageStatus::Failed;
    std::string message;
    std::vector<std::string> files_changed;

    bool accepted() const { return status == EditedMessageStatus::Accepted; }
};

struct TurnSteerResult {
    TurnSteerStatus status = TurnSteerStatus::NoActiveTurn;
    std::string turn_id;
    std::string message;

    bool accepted() const { return status == TurnSteerStatus::Accepted; }
};

enum class SideQuestionStatus {
    Ok,
    InvalidQuestion,
    UnknownSession,
    ContextNotReady,
    ProviderUnavailable,
    Failed,
};

struct SideQuestionResult {
    SideQuestionStatus status = SideQuestionStatus::Failed;
    std::string question;
    std::string answer;
    std::string error;
    // Read-only tool calls made while answering, e.g. "file_read src/a.cpp".
    std::vector<std::string> tools_used;
};

constexpr std::size_t kMaxSideQuestionBytes = 16000;

// 侧边对话发到主会话的结果:Steered = 主会话正在运行,插入当前回合、下一步读到;
// Started = 主会话空闲,以这条消息开始新一轮;Queued = 主会话在忙但当前回合不接受
// 插话,排到下一轮。消息在主会话里是带 metadata.side_chat 的用户消息。
enum class SideChatDelivery {
    Steered,
    Started,
    Queued,
    UnknownSession,
    Unavailable,
};

struct SideChatDeliveryResult {
    SideChatDelivery status = SideChatDelivery::Unavailable;
    std::string message;

    bool delivered() const {
        return status == SideChatDelivery::Steered || status == SideChatDelivery::Started ||
               status == SideChatDelivery::Queued;
    }
};

inline const char* side_chat_delivery_name(SideChatDelivery status) {
    switch (status) {
    case SideChatDelivery::Steered: return "steered";
    case SideChatDelivery::Started: return "started";
    case SideChatDelivery::Queued: return "queued";
    case SideChatDelivery::UnknownSession: return "unknown_session";
    case SideChatDelivery::Unavailable: break;
    }
    return "unavailable";
}

// ----- Session 创建参数 -----

struct SessionOptions {
    // Workspace execution context. Empty cwd = use the daemon compatibility
    // workspace. workspace_hash is optional when cwd is provided and will be
    // derived from cwd by the registry.
    std::string cwd;
    std::string workspace_hash;
    bool no_workspace = false;
    // Internal continuation launch: keep the source task's actual workspace
    // and storage scope. Ordinary API creation always allocates its own cache.
    bool reuse_no_workspace_cwd = false;

    // 可选 model override(对应 saved_models.name)。
    // 留空 = 用 daemon 启动时的 default。
    std::string model_name;
    // Session-local reasoning choice. Missing inherits the saved model profile.
    std::optional<std::string> reasoning_effort;
    // Per-agent sampling, layered over expert and saved model defaults.
    std::optional<ModelSamplingOptions> sampling;

    // 可选 permission mode override(default / auto / plan / yolo;accept-edits 是 auto 的别名)。
    // 留空 = 用 daemon/TUI 共享默认值。
    std::string permission_mode;

    // 可选初始系统消息或 prompt 注入。v1 留空。
    std::string initial_user_message;

    // Optional initial expert binding for this session. expert_member_id is
    // reserved for validated team-member child sessions created internally by
    // spawn_subagent; ordinary clients select only expert_id and may later
    // switch it through the active-session API.
    std::string expert_id;
    std::string expert_member_id;

    // 是否在 session 创建后立刻启动 agent loop 处理 initial_user_message。
    // 留 false 让客户端控制时机。
    bool auto_start = false;

    // 子代理派生深度:0 = 普通会话,1 = spawn_subagent 创建的子会话。
    // 子代理不允许再派生(spawn_subagent 工具按此拒绝),防递归失控。
    int subagent_depth = 0;

    // spawn_subagent 派生时的父会话 id。非空 → 写入 meta 持久化,子会话
    // 从常规列表隐藏、归入父会话的「后台任务」面板;daemon 重启后依然生效。
    std::string parent_session_id;

    // 蜂群模式 off / star / mesh;空 = create 时 off、resume 时沿用 meta。
    std::string swarm_mode;
    // 网状子 agent 的 canonical 路径(agent_spawn 派生时填,parent_session_id
    // 此时恒为树根会话 id);根会话与非网状会话为空。
    std::string agent_path;

    // 可选调用方自定的新会话 id(headless -p --session-id:脚本免解析
    // stdout 即可确定性地 --resume)。留空 = registry 自动生成。调用方
    // 负责保证 id 文件名安全且未被占用;registry 不做碰撞检查。
    std::string preset_session_id;

    // Daemon-owned LOOP execution metadata. Ordinary interactive sessions
    // leave these empty/false. The system context is provider-facing only and
    // is never persisted as a visible user message.
    bool loop_execution = false;
    std::string loop_id;
    std::string loop_run_id;
    std::string loop_system_context;

    // spawn_subagent 继承项。inherited_worktree 非空 = 子会话共享父会话的
    // worktree(registry 标 inherited,子会话不拥有它,并把 AgentLoop 的 cwd
    // 切进 worktree);此时 cwd 字段传父会话进 worktree 前的 workspace cwd,
    // 让子会话与父会话落在同一个 project dir —— 「后台任务」面板按父会话
    // cwd 扫盘,子会话建在 worktree 路径的 project dir 下会在结束后消失。
    // write_root 非空 = 父会话的写边界根,子会话没有 worktree / LOOP 身份时
    // 靠它兜底。
    WorktreeSessionInfo inherited_worktree;
    std::string write_root;

    // External channel sessions must not inherit a host's local-only bypass.
    bool inherit_dangerous_mode = true;
};

// ----- Current session model state -----

struct SessionModelState {
    // Selected saved_models entry name, or an ad-hoc "(session:...)"
    // name for legacy metadata without a saved-model reference.
    std::string name;
    std::string provider;
    std::string model;
    int         context_window = 0;
    // True when name points to a saved model that no longer exists in global
    // configuration. provider/model stay empty so callers do not treat it as
    // a usable provider.
    bool        deleted = false;
    std::string models_dev_provider_id;
    std::optional<ModelReasoningOptions> reasoning;
    std::optional<std::string> reasoning_effort;
};

// ----- Session 元数据(给 list_sessions 用) -----

struct SessionInfo {
    std::string id;
    std::string cwd;
    std::string workspace_hash;
    std::string created_at;       // ISO 8601
    std::string updated_at;
    std::string summary;          // 最后一条 user 消息的截断
    std::string model_name;       // saved_models name / ad-hoc
    std::string provider;
    std::string model;
    int         context_window = 0;
    bool        model_deleted = false;
    std::string title;
    std::string title_source;
    int         message_count = 0;
    int         turn_count = 0;
    std::string permission_mode = "default";
    TokenUsage  last_token_usage;
    TokenUsage  session_token_usage;
    bool        active = false;   // 是否在 SessionRegistry 内存活
    bool        busy = false;     // 是否正在处理当前轮
    bool        no_workspace = false;
    std::string parent_session_id; // 非空 = spawn_subagent 子会话(后台任务)
    std::string swarm_mode = "off"; // off | star | mesh
    std::string agent_path;        // 网状子 agent 的 canonical 路径
    std::string active_turn_id;   // 非空 = 当前可接受 steering 的 regular turn
    std::string expert_id;
    std::string expert_member_id;
    std::string expert_display_name;
    std::string expert_type;
    std::string expert_source;
    bool        expert_missing = false;
    // Active managed worktree snapshot. `cwd` intentionally remains the
    // workspace/session-storage root; this field is the current file/tool root.
    std::string worktree_path;
    std::string worktree_name;
    std::string worktree_branch;
    std::string last_user_message_at;
    std::string last_turn_outcome;
    std::int64_t model_activated_at_ms = 0;
};

// ----- AskUserQuestion 回应(client→server) -----

// 一个仍在等待整批回答的 AskUserQuestion 请求快照。created_at/deadline
// 使用同一进程内的 steady clock，避免系统时钟调整导致 channel 侧重算超时。
// order 是 prompter 内的创建顺序，用于订阅实时事件后再合并快照时保持 FIFO。
struct PendingQuestionRequestSnapshot {
    using Clock = std::chrono::steady_clock;

    std::string request_id;
    nlohmann::json questions = nlohmann::json::array();
    std::uint64_t order = 0;
    Clock::time_point created_at{};
    std::optional<Clock::time_point> deadline;
};

// 注: 完整的结构体定义在 ask_user_question_prompter.hpp。这里 fwd 声明,
// 让 SessionClient 接口不强依赖 prompter 头(它属于 daemon 实现细节)。
struct AskUserQuestionResponse;

// respond_question 的原子 first-wins 结果。Closed 同时覆盖未知、已回答、
// 已超时和已结束 request id；UnknownSession 单独暴露路由失效。
enum class QuestionResponseStatus {
    Accepted,
    Closed,
    UnknownSession,
};

// ----- 主接口 -----

class SessionClient {
public:
    using EventListener = std::function<void(const SessionEvent&)>;
    using SubscriptionId = std::uint64_t;

    virtual ~SessionClient() = default;

    // 创建一个新 session,返回 session_id。同步阻塞直到 SessionRegistry 完成
    // 注册 + AgentLoop 起线程。
    virtual std::string create_session(const SessionOptions& opts) = 0;

    // 从当前 cwd 的磁盘历史恢复一个 session 到内存 registry。若该 id 已经
    // active,直接返回 true,不在同一 daemon 内创建第二份同 id 上下文。
    virtual bool resume_session(const std::string& id, const SessionOptions& opts = {}) = 0;

    // 列出当前 daemon 内的 session(内存活跃 + 磁盘历史合并去重)。
    virtual std::vector<SessionInfo> list_sessions() = 0;

    // 销毁 session: abort 当前轮 + join worker + 从 registry 移除。
    // 不会删除磁盘上的 jsonl/meta 文件(那是 cleanup_old_sessions 的事)。
    virtual void destroy_session(const std::string& id) = 0;

    // 订阅事件流。`since_seq` > 0 时,先回放缓存里 seq > since_seq 的旧事件
    // (供断线重连补齐),再继续推实时新事件。返回 SubscriptionId 用于退订。
    virtual SubscriptionId subscribe(const std::string& session_id,
                                       EventListener on_event,
                                       std::uint64_t since_seq = 0) = 0;

    // Explicit recovery replay, including sequence 1 when since_seq == 0.
    // Existing transports retain their legacy subscription behavior by default.
    virtual SubscriptionId subscribe_replay(const std::string& session_id,
                                            EventListener on_event,
                                            std::uint64_t since_seq = 0) {
        return subscribe(session_id, std::move(on_event), since_seq);
    }

    // 退订(线程安全)。
    virtual void unsubscribe(const std::string& session_id, SubscriptionId sub) = 0;
    // Transports without a local delivery gate retain their legacy behavior.
    virtual void unsubscribe_and_wait(const std::string& session_id, SubscriptionId sub) {
        unsubscribe(session_id, sub);
    }

    // 发送一条用户输入。非阻塞,内部入队到 AgentLoop worker。
    // 返回 false 表示 session 不在当前 registry 中。
    virtual bool send_input(const std::string& session_id, const std::string& text) = 0;

    // 与上面相同,但允许 daemon 在 LLM-prompt 与 UI-display 之间分离 —
    // `text` 进 LLM history(可能是 daemon 端 expander 展开过的字符串),
    // `display_text` 进 ChatMessage.metadata.display_text 给 UI 渲染原文。
    // 默认实现直接退化到单参版本(忽略 display_text);LocalSessionClient 会重写。
    virtual bool send_input(const std::string& session_id,
                              const std::string& text,
                              const std::string& display_text) {
        (void)display_text;
        return send_input(session_id, text);
    }

    // Structured variant used by multimodal clients. Implementations that do
    // not understand attachments degrade to the visible text.
    virtual bool send_input(const std::string& session_id, const UserInput& input) {
        return send_input(session_id, input.text, input.display_text);
    }

    // Reuse the exact trailing user message without appending new input.
    // Implementations must check the transcript and worker queue atomically.
    virtual bool retry_last_user_message(const std::string& session_id,
                                         const std::string& expected_user_message_id,
                                         std::string& error) {
        (void)session_id;
        (void)expected_user_message_id;
        error = "retrying the last user message is unavailable";
        return false;
    }

    // Replace the last user message: drop it and everything after it, then run
    // the edited input as a new turn. Returns once the transcript was rewritten;
    // any other status leaves the conversation unchanged.
    virtual EditedMessageResult resend_edited_message(const std::string& session_id,
                                                      const EditedMessageRequest& request) {
        (void)session_id;
        (void)request;
        return {EditedMessageStatus::Failed, "editing messages is unavailable", {}};
    }

    // Append input to the currently running regular turn. Implementations must
    // validate expected_turn_id atomically with enqueueing so callers cannot
    // accidentally steer a replacement turn.
    virtual TurnSteerResult steer_input(const std::string& session_id,
                                        const std::string& expected_turn_id,
                                        const UserInput& input) {
        (void)session_id;
        (void)expected_turn_id;
        (void)input;
        return {
            TurnSteerStatus::NonSteerable,
            {},
            "active-turn steering is unavailable",
        };
    }

    // Deliver a message the user sent from the side chat: steer it into the
    // running turn, otherwise start (or queue) a new turn with it.
    virtual SideChatDeliveryResult send_side_chat_message(const std::string& session_id,
                                                          const std::string& text) {
        (void)session_id;
        (void)text;
        return {SideChatDelivery::Unavailable, "sending to the main session is unavailable"};
    }

    // Abort the matching active turn after atomically promising the input as a
    // new high-priority regular turn. The default keeps remote/legacy clients
    // source-compatible while reporting that the operation is unavailable.
    virtual TurnSteerResult interrupt_turn(
        const std::string& session_id,
        const std::string& expected_turn_id,
        const UserInput& input) {
        (void)session_id;
        (void)expected_turn_id;
        (void)input;
        return {
            TurnSteerStatus::NonSteerable,
            {},
            "interrupting turn steering is unavailable",
        };
    }

    // 提问挂起时的用户插话:把 request_id 对应的 AskUserQuestion 以「用户
    // 改为直接输入」收掉,并把 input 作为同回合 steering 输入排在该工具
    // 结果之后提交(AgentLoop::interject_question)。不 abort、不开新回合。
    // 问题已不再挂起 → NoPendingQuestion,输入未提交。默认实现报不可用,
    // 保持远程 / 旧客户端源码兼容。
    virtual TurnSteerResult interject_question(
        const std::string& session_id,
        const std::string& request_id,
        const UserInput& input,
        const std::string& expected_turn_id = {}) {
        (void)session_id;
        (void)request_id;
        (void)input;
        (void)expected_turn_id;
        return {
            TurnSteerStatus::NonSteerable,
            {},
            "question interjection is unavailable",
        };
    }

    // 「立即发送」一条已插进当前回合、但模型还没读到的插话(按 client_message_id 找):
    // 把它连同排在它前面的插话提成高优先级回合,并打断当前回合。与 interrupt_turn
    // 不同,这里不带新输入,所以不会把同一条消息发两次;模型已读到 → NotPending。
    virtual TurnSteerResult send_steer_now(const std::string& session_id,
                                           const std::string& expected_turn_id,
                                           const std::string& client_message_id) {
        (void)session_id;
        (void)expected_turn_id;
        (void)client_message_id;
        return {TurnSteerStatus::NonSteerable, {}, "sending a steer now is unavailable"};
    }

    // 撤回一条模型还没读到的插话(按 client_message_id 找),不影响当前回合;
    // 模型已读到 → NotPending。
    virtual TurnSteerResult withdraw_steer(const std::string& session_id,
                                           const std::string& client_message_id) {
        (void)session_id;
        (void)client_message_id;
        return {TurnSteerStatus::NonSteerable, {}, "withdrawing a steer is unavailable"};
    }

    // Execute a daemon-owned builtin command, currently limited to `/init` and
    // `/compact`. This is intentionally separate from send_input so command
    // text is not skill-expanded or sent to the model as an ordinary message.
    virtual BuiltinCommandResult execute_builtin_command(
        const std::string& session_id,
        const BuiltinCommandRequest& request) = 0;

    // 回应一个之前推送的 permission_request。线程安全。
    // 未知 request_id / 已超时的请求 = no-op。
    virtual void respond_permission(const std::string& session_id,
                                     const PermissionDecision& decision) = 0;

    // 回应一个之前推送的 question_request(AskUserQuestion 工具)。线程安全。
    // first-wins:只有真正写入 pending response 的调用返回 Accepted。
    virtual QuestionResponseStatus respond_question(
        const std::string& session_id,
        const std::string& request_id,
        const AskUserQuestionResponse& response) = 0;

    // 获取 session 当前未决 QuestionRequest 的创建顺序快照。空 vector 表示
    // session 支持该边界但当前没有请求；nullopt 表示未知 session 或实现不支持。
    virtual std::optional<std::vector<PendingQuestionRequestSnapshot>>
    snapshot_pending_questions(const std::string& session_id) {
        (void)session_id;
        return std::nullopt;
    }

    // 请求中止当前轮(不销毁 session)。
    virtual void abort(const std::string& session_id) = 0;
};

// ----- helpers (header-only) -----

inline const char* to_string(SessionEventKind k) {
    switch (k) {
        case SessionEventKind::Token:             return "token";
        case SessionEventKind::Reasoning:         return "reasoning";
        case SessionEventKind::AgentProgress:     return "agent_progress";
        case SessionEventKind::ModelStepStart:    return "model_step_start";
        case SessionEventKind::ModelStepFinish:   return "model_step_finish";
        case SessionEventKind::Message:           return "message";
        case SessionEventKind::ToolStart:         return "tool_start";
        case SessionEventKind::ToolUpdate:        return "tool_update";
        case SessionEventKind::ToolEnd:           return "tool_end";
        case SessionEventKind::TurnDiff:          return "turn_diff";
        case SessionEventKind::PermissionRequest: return "permission_request";
        case SessionEventKind::PermissionClosed:  return "permission_closed";
        case SessionEventKind::QuestionRequest:   return "question_request";
        case SessionEventKind::QuestionClosed:    return "question_closed";
        case SessionEventKind::Usage:             return "usage";
        case SessionEventKind::TranscriptReplace: return "transcript_replace";
        case SessionEventKind::TranscriptRewound: return "transcript_rewound";
        case SessionEventKind::GoalUpdated:       return "goal_updated";
        case SessionEventKind::GoalCleared:       return "goal_cleared";
        case SessionEventKind::TodoUpdated:       return "todo_updated";
        case SessionEventKind::BackgroundTask:    return "background_task";
        case SessionEventKind::SessionUpdated:    return "session_updated";
        case SessionEventKind::BusyChanged:       return "busy_changed";
        case SessionEventKind::Done:              return "done";
        case SessionEventKind::Error:             return "error";
    }
    return "unknown";
}

inline const char* to_string(PermissionDecisionChoice c) {
    switch (c) {
        case PermissionDecisionChoice::Allow:         return "allow";
        case PermissionDecisionChoice::Deny:          return "deny";
        case PermissionDecisionChoice::AllowSession:  return "allow_session";
        case PermissionDecisionChoice::AllowScoped:   return "allow_scoped";
        case PermissionDecisionChoice::AllowRemember: return "allow_remember";
    }
    return "deny";
}

inline const char* to_string(TurnSteerStatus status) {
    switch (status) {
        case TurnSteerStatus::Accepted:       return "accepted";
        case TurnSteerStatus::InvalidInput:   return "invalid_input";
        case TurnSteerStatus::UnknownSession: return "unknown_session";
        case TurnSteerStatus::NoActiveTurn:   return "no_active_turn";
        case TurnSteerStatus::NonSteerable:   return "non_steerable";
        case TurnSteerStatus::TurnMismatch:   return "turn_mismatch";
        case TurnSteerStatus::QueueFull:      return "queue_full";
        case TurnSteerStatus::NoPendingQuestion: return "no_pending_question";
        case TurnSteerStatus::NotPending:     return "not_pending";
    }
    return "no_active_turn";
}

inline std::optional<PermissionDecisionChoice>
parse_permission_choice(const std::string& s) {
    if (s == "allow")          return PermissionDecisionChoice::Allow;
    if (s == "deny")           return PermissionDecisionChoice::Deny;
    if (s == "allow_session")  return PermissionDecisionChoice::AllowSession;
    if (s == "allow_scoped")   return PermissionDecisionChoice::AllowScoped;
    if (s == "allow_remember") return PermissionDecisionChoice::AllowRemember;
    return std::nullopt;
}

} // namespace acecode
