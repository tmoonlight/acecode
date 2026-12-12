#pragma once

#include "llm/llm_provider.hpp"
#include "config/saved_models.hpp"
#include "channel_delegate.hpp"
#include "todo_state.hpp"
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace acecode {

class SessionFileReader;

struct SessionLoadDiagnostics {
    std::size_t malformed_complete_records = 0;
    bool ignored_partial_tail = false;
    bool recovered_unterminated_record = false;

    bool recovered() const {
        return malformed_complete_records > 0 ||
               ignored_partial_tail ||
               recovered_unterminated_record;
    }
};

struct SessionLoadResult {
    std::uint64_t start_offset = 0; // Zero for complete-file reads.
    std::vector<ChatMessage> messages;
    SessionLoadDiagnostics diagnostics;
};

// Worktree 会话状态(enter_worktree 工具 / --worktree 启动写入)。
// worktree_path 非空 = 该会话当前工作在 linked worktree 里;resume 时恢复
// (worktree 目录已被外部删除则清空)。老 meta 没有该字段时读出为全空。
struct WorktreeSessionInfo {
    std::string original_cwd;          // 进 worktree 前的会话 cwd
    std::string worktree_path;         // <主仓根>/.acecode/worktrees/<slug>
    std::string worktree_name;         // slug(用户名或随机生成)
    std::string worktree_branch;       // worktree-<slug>
    std::string original_head_commit;  // 创建基线 SHA;exit 时变更计数的比较基点
    // spawn_subagent 从父会话继承而来:子会话共享父会话的 worktree,但不拥有
    // 它 —— ExitWorktree 对继承者拒绝,避免子会话把父会话的工作目录切走或
    // 删掉。随 meta 持久化(仅 true 时写出,老 meta 字节不变)。
    bool inherited = false;

    bool active() const { return !worktree_path.empty(); }
};

struct AdvisorChoice {
    std::string model_name; // Saved profile name only. Empty means off.
    bool full_text = false;
};

struct SessionMeta {
    std::string id;
    std::string cwd;
    std::string created_at;  // ISO 8601
    std::string updated_at;  // ISO 8601
    int message_count = 0;
    std::string summary;
    std::string provider;
    std::string model;
    std::string model_preset;  // optional saved_models name for this session
    std::optional<std::string> reasoning_effort;  // absent = inherit model profile
    ModelSamplingOptions sampling; // Explicit session overrides only.
    std::string title;  // optional window title; empty = unset
    // "user" = explicit rename, "user-cleared" = explicit empty title,
    // "generated" = hidden title generator, "legacy" = pre-provenance
    // metadata that already had a title.
    std::string title_source;
    std::string input_draft;  // optional unsubmitted chat input draft; empty = unset
    nlohmann::json input_draft_content;  // optional versioned composer_content
    std::string permission_mode = "default";  // default | accept-edits | plan | yolo
    std::string pre_plan_permission_mode;  // previous non-plan mode while permission_mode == plan
    int turn_count = 0;  // visible user turns, excluding internal hidden prompts
    TokenUsage last_token_usage;
    TokenUsage session_token_usage;
    std::vector<TodoItem> todos;

    // Web fork 相关元数据(openspec session-fork capability)。
    // 空字符串 = 这个 session 不是从其它 session 分叉出来的。
    // 老 meta 文件没有这两个字段时读出来就是空,序列化时也省略。
    std::string forked_from;       // 源 session id
    std::string fork_message_id;   // 在源 session 哪条消息上分叉(含此条)

    // spawn_subagent 派生的子代理会话:记录父会话 id。非空 = 子会话,
    // 不出现在常规会话列表/侧栏,只出现在父会话的「后台任务」面板。
    // 持久化(与 subagent_depth 的 runtime-only 语义不同):daemon 重启后
    // 子会话依然被识别为后台任务,而不是泄漏进侧栏。空时序列化省略。
    std::string parent_session_id;

    // Current expert identity for this session. Normal conversations may switch
    // it between turns; member is non-empty only for a validated team sub-agent.
    std::string expert_id;
    std::string expert_member_id;

    // Daemon-owned LOOP provenance. This is display/history metadata only:
    // resuming the session does not reactivate LOOP execution policy.
    // Empty loop_id means this session was not directly created by a LOOP run.
    std::string loop_id;
    std::string loop_run_id;

    // Sidebar archive state. Missing field in legacy metadata is false.
    bool archived = false;

    // Session was intentionally created outside the workspace list. It still
    // has a cwd for tool execution/storage, but UI should not bind it to a
    // workspace.
    bool no_workspace = false;

    // 本会话的记忆开关(/memory off|on)。"off" = 不注入记忆、不提供记忆工具、
    // 不参与记忆摘要;空 = 开启(默认,序列化省略)。
    std::string memory_mode;

    // 最近一次承载该会话的入口(tui / daemon / headless)。记忆摘要据此跳过
    // headless 会话;老 meta 没有该字段时为空。
    std::string surface;

    // 会话当前的 worktree 状态。inactive(worktree_path 为空)时序列化省略。
    WorktreeSessionInfo worktree;

    // 会话级蜂群模式:"" = off,"star" / "mesh"。off 时序列化省略。
    std::string swarm_mode;
    AdvisorChoice advisor;
    // 蜂群模式（网状）子 agent 的 canonical 路径(/root/a/b)。网状子 agent 的
    // parent_session_id 恒为树根会话 id(界面归属、冒泡与级联删除都按它走),
    // 真实父子关系由路径表达。根会话与非网状会话为空,序列化省略。
    std::string agent_path;
    // 消息通道的群聊代答身份(channel_delegate.hpp);普通会话不活动,序列化省略。
    ChannelDelegate channel_delegate;
    std::string last_user_message_at; // ISO 8601; human input, not background activity.
    std::string last_turn_outcome; // completed | aborted | error; empty = unknown/pending.
    std::int64_t model_activated_at_ms = 0; // Successful selection/use, independent of UI edits.
};

class SessionStorage {
public:
    // Compute a project hash from working directory path.
    // Returns first 16 hex chars of a hash of the canonical path.
    static std::string compute_project_hash(const std::string& cwd);

    // Generate a new session ID: YYYYMMDD_HHMMSS_<4 hex random>.
    // Existing hyphen IDs retain their identity and remain readable.
    static std::string generate_session_id();

    // Get the project directory for a given CWD: ~/.acecode/projects/<hash>/
    static std::string get_project_dir(const std::string& cwd);

    // Append a single ChatMessage as one JSONL line to a session file.
    // Returns false if the record could not be durably handed to the stream.
    // If a previous crash left an unterminated tail, a newline is inserted
    // first so the new record cannot be swallowed by that damaged fragment.
    static bool append_message(const std::string& session_path, const ChatMessage& msg);

    // Rewrite a session JSONL file with all messages using one stream.
    static void write_messages(const std::string& session_path,
                               const std::vector<ChatMessage>& messages);

    // Load all messages from a JSONL session file.
    // Skips malformed records while preserving later valid records.
    static std::vector<ChatMessage> load_messages(const std::string& session_path);

    // Detailed form used by resume/diagnostic surfaces. A valid final record
    // without a newline is recovered; an invalid final fragment is ignored.
    static SessionLoadResult load_messages_with_diagnostics(
        const std::string& session_path);

    // Reads precisely the captured size. Caller validates identity afterward.
    static SessionLoadResult load_messages_snapshot(const SessionFileReader& reader);

    // Write session metadata to a .meta.json file. Returns true only when the
    // atomic replacement succeeds.
    static bool write_meta(const std::string& meta_path, const SessionMeta& meta);

    // Read session metadata from a .meta.json file.
    // explicitly_empty is set only after successful decoding of a stored integer zero count.
    // contents receives the file text as read (also when it does not decode).
    static SessionMeta read_meta(const std::string& meta_path, bool* explicitly_empty = nullptr,
                                 std::string* contents = nullptr);

    // The JSON form of a meta file, and its decoding. write_meta / read_meta are
    // these plus the file IO, so a cached copy decodes exactly like the file.
    static nlohmann::json meta_to_json(const SessionMeta& meta);
    static SessionMeta meta_from_json(const nlohmann::json& j, bool* explicitly_empty = nullptr);

    // List canonical sessions in a project directory, sorted by updated_at descending.
    // PID-suffixed files are incompatible old data and are ignored.
    static std::vector<SessionMeta> list_sessions(const std::string& project_dir);

    // Metadata-only variant for global discovery/index maintenance. Unlike
    // list_sessions(), it never opens JSONL transcripts to backfill legacy
    // summary/count fields. A non-empty cancellation check is observed before
    // every directory entry so callers can stop even inside a project that
    // contains thousands of sessions; already-read metadata is returned.
    static std::vector<SessionMeta> list_session_metadata(
        const std::string& project_dir,
        const std::function<bool()>& should_cancel = {});

    // list_session_metadata() 的分页结果。sessions 已按 updated_at 降序,
    // 同一秒内按 id 降序保证顺序确定。
    struct MetadataPage {
        std::vector<SessionMeta> sessions;
        // 目录里候选 .meta.json 的总数。accept 过滤之前的上界,截断时
        // 用它给调用方一个「至少这么多」的量级。
        std::size_t candidate_files = 0;
        // 通过 accept 的条数。只有 exhausted 为 true 时才是全量精确值。
        std::size_t accepted = 0;
        // 是否读完了全部候选文件。false 表示提前停在了 limit 上,
        // 或者被 should_cancel 打断。
        bool exhausted = true;
    };

    // 只取最新 N 条的元数据枚举。侧边栏折叠列表一次只显示 5 行,但
    // list_session_metadata() 会把项目目录里每个 .meta.json 都打开一遍 ——
    // 上千会话的目录在 Windows 上(每次 open/close 都过一遍杀软)实测要
    // 数秒,而数据总量只有几百 KB,开销几乎全在 syscall 次数上。
    //
    // 这里先只枚举文件名和 mtime(Windows 的 FindNextFile 顺带返回,不产生
    // 额外 syscall),按 mtime 降序后只打开需要的那几个文件。meta 每次落盘
    // 都会重写,所以 mtime 与文件内的 updated_at 一致;为容忍两者的细微
    // 偏差,实际会多读一小段余量,最终仍按 updated_at 排序后截断。
    //
    // limit <= 0 等价于 list_session_metadata():读全部并返回精确计数。
    // accept 为空表示不过滤。被过滤掉的条目不占用 limit 名额,所以调用方
    // 可以安全地在这里做 archived / 子会话过滤。
    static MetadataPage list_session_metadata_page(
        const std::string& project_dir,
        int limit,
        const std::function<bool(const SessionMeta&)>& accept = {},
        const std::function<bool()>& should_cancel = {});

    // A canonical .meta.json listed without opening it. Metadata is replaced by
    // rename on every write, so no timestamp stored inside is newer than
    // modified_ms (Unix ms, 0 when unknown).
    struct MetaFileStamp {
        std::string meta_path;
        std::int64_t modified_ms = 0;
    };
    static std::vector<MetaFileStamp> list_meta_files(
        const std::string& project_dir,
        const std::function<bool()>& should_cancel = {});

    // std::filesystem last-write ticks as Unix ms (C++17 has no portable cast).
    static std::int64_t file_time_ticks_to_unix_ms(std::int64_t ticks);

    // Canonical session file record used by resume/web history paths.
    struct SessionFileCandidate {
        std::string jsonl_path;
        std::string meta_path;
        int pid = 0;            // Always 0 for canonical files.
        std::int64_t mtime = 0; // file_clock tick count, used for sorting if needed.
    };

    // Find the canonical `<session_id>.jsonl` file in project_dir.
    // PID-suffixed files are incompatible old data and are not returned.
    static std::vector<SessionFileCandidate> find_session_files(
        const std::string& project_dir, const std::string& session_id);

    // Detect incompatible old `<session-id>-<pid>.jsonl` or `.meta.json` data.
    // If session_id is empty, checks whether any such old data exists in project_dir.
    static bool has_incompatible_pid_session_files(
        const std::string& project_dir, const std::string& session_id = "");

    // Get the JSONL file path for a session.
    // Default and pid <= 0 return canonical `<dir>/<id>.jsonl`.
    // pid > 0 returns an old PID-suffixed path for tests/diagnostics only.
    static std::string session_path(const std::string& project_dir,
                                    const std::string& session_id,
                                    int pid = 0);

    // Get the meta file path for a session. pid semantics match session_path.
    static std::string meta_path(const std::string& project_dir,
                                 const std::string& session_id,
                                 int pid = 0);

    // Get current time as ISO 8601 string (UTC)
    static std::string now_iso8601();

    // Permanently delete a session's disk data: `<id>.jsonl`, `<id>.meta.json`
    // and the per-session `<id>/` directory (persisted tool results etc.).
    // Metadata is removed last so a partial failure remains discoverable and
    // retryable. Callers own policy guard rails (archived/sub-agent, not busy).
    static bool purge_session_files(const std::string& project_dir,
                                    const std::string& session_id,
                                    std::string* error = nullptr);

    // 用户消息的「显示文本」:daemon 侧 skill / @session 引用 / 选区展开会把
    // 原文存进 metadata.display_text,模型看到的 content 是展开后的长文本。
    // 界面气泡、会话摘要、自动标题输入都以显示文本为准;没有时回退 content。
    static std::string visible_user_message_text(const ChatMessage& msg);

    // 会话摘要 = 没有标题时的显示标题(侧栏、顶部标题栏、搜索面板共用同一份)。
    // 单行(空白折成一个空格)、UTF-8 安全截到 80 字节并补 "..."。
    // SessionManager 的内存摘要与 list_sessions 补齐旧 meta 走同一实现,
    // 两边逐字节一致。
    static std::string summarize_user_message_text(const std::string& text);
};

} // namespace acecode
