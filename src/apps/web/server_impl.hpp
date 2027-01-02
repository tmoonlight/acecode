// server_impl.hpp — Internal header exposing WebServer::Impl for route TUs.
// NOT installed; never included outside src/web/ and src/web/routes/.
#pragma once

#include "server.hpp"

#include "auth.hpp"
#include "origin.hpp"
#include "remote_web.hpp"
#include "remote_web_proxy.hpp"
#include "share_connection.hpp"
#include "session/session_history_page.hpp"
#include "static_assets.hpp"
#include "config/config.hpp"
#include "config/saved_models_editor.hpp"
#include "saved_model_reasoning_sync.hpp"
#include "config/request_headers.hpp"
#include "workspace/workspace_registry.hpp"
#include "hooks/hook_manager.hpp"
#include "environment/data_dir_migration.hpp"
#include "loop/loop_store.hpp"
#include "provider/auth/github_auth.hpp"
#include "provider/auth/xai_auth.hpp"
#include "llm/llm_provider.hpp"
#include "provider/model_pool_status.hpp"
#include "session/ask_user_question_prompter.hpp"
#include "session/attachment_store.hpp"
#include "session/global_session_search.hpp"
#include "session_host/local_session_client.hpp"
#include "session/opencode_import.hpp"
#include "migration/migration_types.hpp"
#include "session/session_attention.hpp"
#include "session/session_client.hpp"
#include "session_host/session_registry.hpp"
#include "session_host/task_suggestion_service.hpp"
#include "session_host/home_intent_prompts.hpp"
#include "weather/weather_client.hpp"
#include "plugin_install/official_plugin_news.hpp"
#include "web/plugin_action_runner.hpp"
#include "web/plugin_options_watch.hpp"
#include "session/session_rewind.hpp"
#include "session/session_serializer.hpp"
#include "session/session_markdown_export.hpp"
#include "session/session_outputs_index.hpp"
#include "session/session_turn_index.hpp"
#include "session/session_storage.hpp"
#include "session/sidebar_tree.hpp"
#include "web/cwd_probe_cache.hpp"
#include "session/todo_state.hpp"
#include "session/session_usage_ledger.hpp"
#include "session/session_writer_lease.hpp"
#include "platform/process/os_process.hpp"
#include "skills/skill_registry.hpp"
#include "experts/expert_registry.hpp"
#include "skills/skill_metadata.hpp"
#include "tool/tool_executor.hpp"
#include "upgrade/apply.hpp"
#include "upgrade/check.hpp"
#include "themes/theme_store.hpp"
#include "web/home_appearance_store.hpp"
#include "utils/logger.hpp"
#include "utils/lifetime_token.hpp"
#include "utils/base64.hpp"
#include "utils/cwd_hash.hpp"
#include "workspace/files_handler.hpp"
#include "web/handlers/fork_handler.hpp"
#include "web/handlers/html_site_handler.hpp"
#include "web/handlers/history_handler.hpp"
#include "web/handlers/grok_auth_handler.hpp"
#include "web/handlers/models_handler.hpp"
#include "web/handlers/permission_mode_handler.hpp"
#include "web/handlers/pinned_sessions_handler.hpp"
#include "web/handlers/builtin_command_handler.hpp"
#include "web/handlers/commands_handler.hpp"
#include "web/handlers/opencode_command_expander.hpp"
#include "skills/skill_command_expander.hpp"
#include "web/handlers/session_list_handler.hpp"
#include "web/handlers/side_chat_handler.hpp"
#include "web/handlers/skills_handler.hpp"
#include "skills/skill_init.hpp"
#include "agent/event_payload/message_payload.hpp"
#include "pty/pty_session_registry.hpp"
#include "version.hpp"

// Crow 头一定在 ASIO_STANDALONE PUBLIC 定义之后才 include。CMakeLists.txt 已
// 给 acecode_testable 加 PUBLIC 的 ASIO_STANDALONE,所以这里直接 include 即可。
#include <cstddef>
#include <crow.h>

#include "utils/utf8_path.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>
#include <cpr/cpr.h>
#include "network/proxy_resolver.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/types.h>
#include <unistd.h>
#endif

#ifdef DELETE
#undef DELETE
#endif
#ifdef GET
#undef GET
#endif
#ifdef POST
#undef POST
#endif
#ifdef PUT
#undef PUT
#endif

namespace acecode { class DesktopAccount; }

namespace acecode::web {

// =====================================================================
// WsConnState — per-WebSocket-connection state
// =====================================================================
struct SideChatWorker {
    std::shared_ptr<SideChatRequestState> request;
    std::atomic<bool> finished{false};
    std::thread thread;
};

struct WsConnState {
    // Nullable borrowed connection; access only under Impl::ws_mu while registered.
    crow::websocket::connection* connection = nullptr;
    // 本机直连(不含远程 Web 代理的 127.0.0.2);只有这类连接收消息通道事件。
    bool trusted_local = false;
    std::string session_id;
    std::unordered_map<std::string, SessionClient::SubscriptionId> subscriptions;
    std::unordered_set<std::string> status_workspaces;
    std::unordered_set<std::string> status_sessions;
    SideChatConnectionState side_chat;
};

// =====================================================================
// SelectionPromptContext — used by session send handler
// =====================================================================
struct SelectionPromptContext {
    nlohmann::json meta = nlohmann::json::array();
    std::string prompt;
};

// =====================================================================
// PageAnnotationPromptContext — used by session send handler
// =====================================================================
struct PageAnnotationPromptContext {
    nlohmann::json meta = nlohmann::json::array();
    std::string prompt;
};

struct ParsedSessionUserInputRequest {
    bool ok = false;
    int status = 400;
    std::string error;
    UserInput input;
    bool worktree_create = false;
    std::string worktree_base;
    std::string worktree_path;
    std::string worktree_name;
    std::string worktree_branch;
    std::string expected_turn_id;
    // 提问插话路由专用:body.request_id,对应 question_request.request_id。
    std::string question_request_id;
    // body.swarm_mode:"star" | "mesh" | "off" | false,旧客户端的 true 等价 star。
    // 缺省 = 沿用会话当前模式。
    std::optional<SwarmMode> swarm_mode;
};

// Where a home (workspace) draft lives. draft_dir holds input_draft.json;
// attachment_project_dir is the project dir whose attachments/.workspace-draft/
// holds the draft's pasted-text attachments. For a real workspace both are
// projects_dir()/<hash>. For "__no_workspace__" the draft stays in the
// no-workspace cache root, but the attachments go to the project dir of that
// root: every subdirectory of the cache root is treated as a no-workspace
// session cwd (list_no_workspace_session_cwds), so an attachments/ folder there
// would show up as a phantom session.
struct WorkspaceDraftLocation {
    std::filesystem::path draft_dir;
    std::filesystem::path attachment_project_dir;
    // Empty for "__no_workspace__" (the draft route reports it that way).
    std::string workspace_hash;
};

// =====================================================================
// Anonymous-namespace free functions shared across route TUs
// (defined in server_helpers.cpp, declared here so routes can use them)
// =====================================================================

nlohmann::json session_event_to_json(const SessionEvent& evt,
                                      const std::string& session_id = {},
                                      const std::string& workspace_hash = {},
                                      const std::string& cwd = {});

nlohmann::json chat_message_to_json(const ChatMessage& m);
nlohmann::json ui_preferences_to_json(const WebUiPreferencesConfig& cfg);
nlohmann::json custom_instructions_to_json(const CustomInstructionsConfig& cfg);
nlohmann::json upgrade_config_to_json(const UpgradeConfig& cfg);
nlohmann::json update_check_to_json(const acecode::upgrade::UpdateCheckResult& result);
bool cwd_is_directory(const std::string& cwd);
bool has_non_whitespace(const std::string& value);
std::string json_string_field(const nlohmann::json& object, const char* key);
int json_positive_int_field(const nlohmann::json& object, const char* key);
std::string truncate_selection_context_text(std::string text);
std::string selection_line_suffix(const nlohmann::json& source);
std::optional<nlohmann::json> sanitized_selection_context_meta(const nlohmann::json& ctx);
SelectionPromptContext build_selection_prompt_context(const nlohmann::json& contexts);
std::string build_selection_augmented_prompt(const SelectionPromptContext& selection,
                                              const std::string& original_text);
std::string build_quoted_context_augmented_prompt(
    const std::string& context_prompt,
    const std::string& original_text);
std::optional<nlohmann::json> sanitized_page_annotations_context_meta(
    const nlohmann::json& ctx);
PageAnnotationPromptContext build_page_annotation_prompt_context(
    const nlohmann::json& contexts);

std::uint64_t parse_seq(const std::string& s);
std::string trim_trailing_slash(std::string value);
std::optional<std::string> preview_blob_mime(const std::string& path);
std::int64_t now_unix_ms();
std::string ascii_lower(std::string s);
bool is_loopback_origin(const std::string& origin);
bool is_loopback_host(const std::string& host);
bool is_same_request_origin(const crow::request& req, const std::string& origin);
void add_loopback_cors_headers(const crow::request& req, crow::response& resp);
void log_unauthorized(const std::string& path, const std::string& client_ip, const char* reason);
AuthResult check_explicit_token(std::string_view server_token,
                                 std::string_view header_token,
                                 std::string_view query_token);

constexpr std::size_t kMaxSelectionContextChars = 40000;
constexpr std::size_t kMaxSelectionAnnotationChars = 4000;
constexpr std::size_t kMaxSelectionAnnotations = 64;
constexpr std::size_t kMaxPageAnnotationPages = 16;
constexpr std::size_t kMaxPageAnnotations = 64;
constexpr std::size_t kMaxPageAnnotationTargets = 64;
constexpr std::size_t kMaxPageAnnotationDifferences = 32;
constexpr std::size_t kMaxPageAnnotationDescriptionChars = 4000;
constexpr std::size_t kMaxPageAnnotationTextChars = 4000;
constexpr std::size_t kMaxPageAnnotationPromptChars = 40000;
constexpr std::size_t kMaxPageAnnotationMetaTextChars = 131072;
constexpr std::size_t kMaxPageAnnotationUrlChars = 2048;
constexpr std::size_t kMaxPageAnnotationTitleChars = 512;
constexpr std::size_t kMaxPageAnnotationElementChars = 64;
constexpr std::size_t kMaxPageAnnotationLocatorChars = 512;

struct UpdateJobStatus {
    std::string job_id;
    std::string state = "pending";
    std::string phase = "checking";
    std::string current_version;
    std::string target_version;
    std::uintmax_t bytes_downloaded = 0;
    std::optional<std::uintmax_t> bytes_total;
    std::string backup_dir;
    std::string error;
    std::string log_path;
    std::string log_error;
    bool restart_required = false;
    bool cancel_requested = false;
    bool automatic = false;
    int automatic_failures = 0;
    // 回滚任务:target_version 是比当前低的旧版本,前端按回滚的文案与重试方式处理。
    bool rollback = false;
};

struct UpdateJobRuntime {
    std::mutex mu;
    std::optional<UpdateJobStatus> current;
    // 最近一次装好、等重启的任务。之后再装更新的版本失败或取消时它仍然有效。
    std::optional<UpdateJobStatus> installed;
    std::shared_ptr<acecode::upgrade::DiagnosticLog> diagnostics;
};

// 在 Crow 完成响应时补齐 CORS,覆盖绕过路由返回助手的全局异常路径。
struct ResponseCorsMiddleware {
    struct context {};

    void before_handle(crow::request& req, crow::response& resp, context&);
    void after_handle(crow::request& req, crow::response& resp, context&) {
        add_loopback_cors_headers(req, resp);
    }
};

// =====================================================================
// WebServer::Impl — hidden pimpl implementation
// =====================================================================
struct WebServer::Impl {
    // Owned by this server. Provider and tool callbacks acquire weak leases.
    std::shared_ptr<DesktopAccount> desktop_account;
    std::mutex account_publication;
    void register_desktop_account();
    void publish_desktop_account();
    WebServerDeps              deps;
    // Captured after CLI/Desktop overrides are applied. Settings mutations
    // persist config-file values, but a live bind change must never move the
    // already-running daemon to a different port.
    const int                  runtime_port;
    crow::App<ResponseCorsMiddleware> app;

    // 静态资源 source(EmbeddedAssetSource / FileSystemAssetSource),按
    // web.static_dir 路径在 register_routes 前实例化。
    std::unique_ptr<AssetSource> assets;

    // ws 注册表: 把 listener / state 与 connection 绑定,断开时清理。
    std::mutex                                                      ws_mu;
    std::unordered_map<crow::websocket::connection*, std::shared_ptr<WsConnState>> ws_connections;
    // Protected by ws_mu. Finished workers are joined/reaped on the next
    // request; shutdown cancels and joins the remaining workers.
    std::vector<std::shared_ptr<SideChatWorker>> side_chat_workers;

    // Crow runs HTTP handlers on multiple worker threads. deps.app_config is a
    // shared mutable object, so every web-side read/write must go through this.
    //
    // 读写纪律(fix session-switch lock convoy):只读/快照路径使用
    // std::shared_lock<std::shared_mutex>,写路径使用
    // std::lock_guard<std::shared_mutex> 独占。两条 resume 路由会全量解析
    // jsonl + 扫 skill 目录 + 建 provider,实测单次 574~824ms;它们持共享锁
    // 时必须允许模型列表、健康状态等 config 只读请求并发通过。settings
    // 变更、refresh_default_session_preferences、saved_models 落盘等写方
    // 必须保持独占。
    mutable std::shared_mutex owned_app_config_mu;
    std::shared_mutex& app_config_mu;

    std::atomic<bool> shutdown_requested{false};
    HomeIntentPromptCache home_intent_prompts;
    weather::WeatherService weather_service;
    // 官方插件目录:插件页的接口与「新插件」后台检测共用一份(含缓存)。
    std::shared_ptr<plugins::OfficialPluginCatalog> official_plugins = std::make_shared<plugins::OfficialPluginCatalog>();
    std::unique_ptr<plugins::CatalogNewsWatcher> plugin_news;
    void start_plugin_news_watch();
    // 设置页按钮的插件程序与选项变更广播(openspec add-plugin-settings-actions)。
    std::unique_ptr<PluginActionRunner> plugin_actions;
    std::unique_ptr<PluginOptionsWatch> plugin_options_watch;
    void refresh_plugin_runtime_now();
    // 插件程序交还的选项写进去之后:立刻核对(刷新运行时 + 广播)。
    void after_plugin_options_written();
    mutable std::mutex listener_state_mu;
    std::string effective_bind;
    int effective_port = 0;
    std::mutex listener_stop_mu;
    // Serializes start/persist and persist/stop transactions from concurrent
    // settings requests without holding the broader app-config lock while a
    // child process reaches readiness.
    std::mutex remote_web_proxy_mu;
    // Stores are shared with owned guest/peer workers, never with remote code.
    std::shared_ptr<share::ShareStore> shares;
    std::shared_ptr<peers::PeerStore> peers;
    std::mutex sharing_mu;
    std::unordered_map<void*, std::shared_ptr<ShareConnection>> pending_sharing;
    std::unordered_map<crow::websocket::connection*, std::shared_ptr<ShareConnection>> sharing_connections;
    ReapingThreadSet sharing_workers;
    JoiningThread sharing_expiry;
    LifetimeToken sharing_lifetime;
    std::atomic<bool> sharing_stopped{false};
    std::mutex sharing_stop_mu;
    void initialize_sharing();
    void stop_sharing();
    void reconcile_share_listener();
    void expire_share_connections();
    std::string share_link(const share::ShareRecord& record);
    std::optional<crow::response> require_share_auth(const crow::request& request, share::ShareRecord& record);
    std::shared_ptr<SessionEntry> acquire_shared_session(const share::ShareRecord& record);
    nlohmann::json shared_messages(const share::ShareRecord& record, const SessionHistoryRequest& request);
    void register_sharing();
    void register_share_socket();
    void register_peers();
    void register_peer_socket();
    void open_sharing_connection(crow::websocket::connection& connection);
    void close_sharing_connection(crow::websocket::connection& connection);
    void handle_guest_message(crow::websocket::connection& connection, const std::string& data);

    // 从磁盘重读 saved_models 合并进内存 —— 连接器钩子(外部登录器)会直接
    // 改写 config.json;不重读的话,下一次任何 save_config 都会把新写入的
    // api_key 抹掉。  (defined in server_helpers.cpp)
    void refresh_saved_models_from_disk();
    std::unique_ptr<SavedModelReasoningSync> model_reasoning_sync;
    void initialize_model_reasoning_sync();
    void request_model_reasoning_sync(const std::string& name = {});
    void refresh_image_generation_tool_locked();
    void refresh_computer_use_tool_locked();
    void refresh_ios_simulator_tool_locked();
    std::mutex image_generation_test_mu;
    std::mutex speech_requests_mu;
    // Cancellation tokens are shared with owned HTTP work, never with the WebServer.
    std::unordered_map<std::string, std::shared_ptr<std::atomic<bool>>> speech_requests;
    std::uint64_t speech_config_generation = 0; // guarded by app_config_mu
    // 串行化 tool-rewrites.json 的读改写(它不在 config.json 里,不受 app_config_mu 管)。
    std::mutex tool_rewrites_mu;
    // 串行化 <data_dir>/rules/*.rules 托管文件的读改写(安全中心 > 命令安全)。
    std::mutex exec_rules_mu;

    mutable std::mutex attention_mu;
    mutable std::unordered_set<std::string> loaded_attention_workspaces;
    mutable std::unordered_map<std::string, std::string> attention_workspace_cwds;
    mutable std::unordered_map<std::string, std::unordered_map<std::string, SessionAttentionRecord>> attention_by_workspace;

    // Attention 落盘节流。
    //
    // note_session_event_for_attention 跑在**发射事件的 AgentLoop worker 线程**
    // 上(EventDispatcher::emit 同步 drain 订阅者),而 Token / Reasoning /
    // Tool* 事件全都会推进 update_cursor + updated_at_ms。改造前每个这样的
    // 事件都会立刻整份重写 workspace 的 attention 文件(tmp + rename)——
    // 实测流式期间事件峰值约 500/s(feedback IQSZ-D0668,日志里相邻两条
    // lastSeq 差值 45 / 92ms),等于每秒几百次文件重写,还是在持 attention_mu
    // 的情况下,并且多会话并发时写的是同一个文件。
    //
    // 现在热路径只标脏,真正落盘由后台 flusher 线程按 kAttentionFlushIntervalMs
    // 合并;状态跃迁(read↔unread↔in_progress / busy 翻转)这种回合边界事件
    // 仍然立即落盘。最坏情况是异常退出丢掉最多一个 flush 周期的游标推进,
    // 下一个事件会重新标记,不影响正确性。
    static constexpr int kAttentionFlushIntervalMs = 1000;
    mutable std::unordered_set<std::string> attention_dirty_workspaces;
    std::condition_variable attention_flush_cv;
    bool attention_flush_stop = false;
    std::thread attention_flush_thread;

    struct SubagentTrackerState {
        std::mutex mu;
        Impl* impl = nullptr;
    };
    std::shared_ptr<SubagentTrackerState> subagent_tracker_state =
        std::make_shared<SubagentTrackerState>();
    mutable std::mutex tracked_subagents_mu;
    std::unordered_map<std::string, SessionClient::SubscriptionId> tracked_subagent_subscriptions;

    // 设置 > 迁移:扫描结果按来源缓存几分钟,执行任务在后台跑会话导入。
    struct MigrationRuntime {
        std::mutex mu;
        struct CachedScan {
            acecode::migration::MigrationScan scan;
            std::chrono::steady_clock::time_point at;
        };
        std::unordered_map<std::string, CachedScan> scans;
        std::unordered_map<std::string, acecode::migration::MigrationJob> jobs;
        std::unordered_map<std::string, std::string> latest_job_by_source;
    };
    std::shared_ptr<MigrationRuntime> migration_runtime = std::make_shared<MigrationRuntime>();

    struct OpencodeImportRuntime {
        std::mutex mu;
        std::unordered_map<std::string, OpencodeImportJobStatus> jobs;
    };
    // Shared with import jobs that can finish after this server is destroyed.
    std::shared_ptr<OpencodeImportRuntime> opencode_import_runtime =
        std::make_shared<OpencodeImportRuntime>();

    std::shared_ptr<UpdateJobRuntime> update_job_runtime =
        std::make_shared<UpdateJobRuntime>();
    std::unique_ptr<acecode::themes::ThemeStore> theme_store;
    std::unique_ptr<HomeAppearanceStore> home_appearance_store;

    // 数据目录迁移任务(openspec: data-directory-relocation):同一 daemon 内只允许
    // 一个;跑的期间消息发送路由返回 409(reject_if_migrating)。
    std::shared_ptr<acecode::environment::DataDirMigrationJob> data_dir_migration =
        std::make_shared<acecode::environment::DataDirMigrationJob>();

    // Daemon-lifetime global search state. The catalog prewarms independently
    // of HTTP requests; content jobs are short, request-scoped batches.
    // Import completion takes only a temporary lease from a weak reference.
    std::shared_ptr<GlobalSessionSearchService> global_session_search;

    explicit Impl(WebServerDeps d)
        : deps(std::move(d)),
          runtime_port(deps.web_cfg ? deps.web_cfg->port : 0),
          app_config_mu(deps.app_config_mutex
              ? *deps.app_config_mutex
              : owned_app_config_mu) {
        subagent_tracker_state->impl = this;
        // 会话多的项目把读到的 meta 另存一份,下次启动不用再逐个打开上千个文件。
        sidebar_metadata_cache.set_index_dir(path_to_utf8(
            path_from_utf8(get_acecode_dir()) / "cache" / "sidebar-meta"));
        start_attention_flusher();
        global_session_search = std::make_shared<GlobalSessionSearchService>(
            projects_dir(), [this] {
                return deps.session_client
                    ? deps.session_client->list_sessions()
                    : std::vector<SessionInfo>{};
            });
        global_session_search->start();
    }
    ~Impl();

    nlohmann::json remote_web_state_json(const crow::request& req) const;
    bool allows_remote_web() const;

    // -----------------------------------------------------------------
    // 鉴权 helper  (defined in server_helpers.cpp)
    // -----------------------------------------------------------------
    AuthResult auth_result_for_request(const crow::request& req,
                                       const std::string& header_token,
                                       const std::string& query_token) const;

    std::optional<crow::response> require_auth(const crow::request& req);
    void add_cors(const crow::request& req, crow::response& resp);
    crow::response with_cors(const crow::request& req, crow::response resp);
    crow::response cors_preflight(const crow::request& req);

    // -----------------------------------------------------------------
    // Workspace helper  (defined in server_helpers.cpp)
    // -----------------------------------------------------------------
    std::string projects_dir() const;
    acecode::desktop::WorkspaceMeta compatibility_workspace() const;
    std::optional<acecode::desktop::WorkspaceMeta> resolve_workspace(const std::string& hash) const;
    std::optional<WorkspaceDraftLocation> workspace_draft_location(const std::string& hash) const;
    bool archived_query_requested(const crow::request& req) const;
    UsageLedgerQuery usage_query_from_request(const crow::request& req) const;
    std::vector<UsageLedgerScope> usage_scopes_for_request(const std::string& workspace_hash) const;
    std::vector<std::string> allowed_file_cwds() const;
    nlohmann::json workspace_to_json(const acecode::desktop::WorkspaceMeta& m) const;

    // -----------------------------------------------------------------
    // Session serialization helper  (defined in server_helpers.cpp)
    // -----------------------------------------------------------------
    static bool token_usage_has_values(const TokenUsage& usage);
    static nlohmann::json token_usage_to_json(const TokenUsage& usage);
    static nlohmann::json token_usage_or_null(const TokenUsage& usage);
    bool session_model_deleted(const std::string& model_name) const;
    nlohmann::json session_info_to_json(const SessionInfo& s, const SessionMeta* m) const;
    nlohmann::json session_meta_to_json(const SessionMeta& m, const std::string& workspace_hash) const;
    void append_session_runtime_snapshot(nlohmann::json& wrapper, const std::string& session_id) const;
    static void append_session_event_cursor(nlohmann::json& wrapper, AgentLoop& loop);
    ParsedSessionUserInputRequest parse_session_user_input_request(
        const std::string& body,
        const std::string& session_id,
        bool allow_worktree,
        // 编辑重发:被替换的那条可能正带着详情面板那一行,有东西可说就再说一次。
        bool force_detail_panel = false);
    crow::response handle_turn_input_request(const crow::request& req,
                                             const std::string& session_id,
                                             bool interrupting);
    // POST /api/sessions/:id/turn/steer/send-now 与 /turn/steer/withdraw:
    // 对一条还没被模型读到的插话「立即发送」或「撤回」(按 client_message_id)。
    crow::response handle_steer_control_request(const crow::request& req,
                                                const std::string& session_id,
                                                bool send_now);
    // POST /api/sessions/:id/questions/interject:提问挂起时的用户插话。
    crow::response handle_question_interject_request(const crow::request& req,
                                                     const std::string& session_id);
    // parent_filter 语义:空 = 常规列表,排除所有 spawn_subagent 子会话;
    // 非空 = 后台任务查询,只返回 parent_session_id == parent_filter 的子会话
    // (active 部分不做 workspace 过滤,子会话跟随父会话归属)。
    // sessions_for_workspace 的分页回执。total 在 total_exact 为 false 时
    // 是个上界:磁盘侧提前停在了 limit 上,只能按目录里的候选文件数报量级。
    struct SessionListPage {
        std::size_t total = 0;
        bool total_exact = true;
        bool has_more = false;
    };

    // 只串行化侧栏分组布局(sidebar_sessions.json)的「读出、改、写回」。
    // 读会话 meta 不在这把锁里:缓存自己按目录加锁,见 SidebarMetadataCache。
    mutable std::mutex sidebar_sessions_mu;
    mutable SidebarMetadataCache sidebar_metadata_cache;
    // 工作目录的磁盘探测(hash、目录还在不在)一律走这里:带缓存、限时,
    // 连不上的目录不会卡住请求。见 cwd_probe_cache.hpp。
    mutable CwdProbeCache cwd_probes;
    // 会话 cwd 的项目 hash / 项目目录:compute_cwd_hash 与
    // SessionStorage::get_project_dir 的限时版。
    std::string cwd_storage_hash(const std::string& cwd) const;
    std::string project_dir_for_cwd(const std::string& cwd) const;
    // 会话记录文件的路径;文件不在返回空。见过一次之后不再访问磁盘。
    std::string existing_session_jsonl_path(const std::string& project_dir,
                                            const std::string& session_id) const;
    mutable std::mutex session_files_mu;
    mutable std::unordered_set<std::string> known_session_files;
    // 一个已登记工作区的会话所在目录;目录不在时按登记的 hash 找。
    std::string workspace_project_dir(const acecode::desktop::WorkspaceMeta& ws) const;
    // 一个会话的记录文件;在内存里的直接取,否则按「工作区提示 → daemon 自己的目录 →
    // 无工作区会话」找,找不到返回空。
    std::string session_history_path(const std::string& id, const std::string& workspace_hint) const;
    // GET /api/sessions/:id/outputs 与 /turns 的增量扫描状态(自带锁)。
    SessionOutputsIndex session_outputs_index;
    SessionTurnIndex session_turn_index;
    nlohmann::json sidebar_session_page(const acecode::desktop::WorkspaceMeta& ws,
                                        bool no_workspace, int limit,
                                        std::set<std::string> expanded,
                                        const std::string& reveal,
                                        const nlohmann::json& move = {},
                                        bool recent_first = false) const;
    crow::response handle_sidebar_sessions(const crow::request& req,
                                           const std::string& workspace_hash);

    nlohmann::json sessions_for_workspace(const acecode::desktop::WorkspaceMeta& ws,
                                          bool archived_only = false,
                                          bool include_no_workspace = false,
                                          const std::string& parent_filter = {},
                                          int limit = 0,
                                          SessionListPage* page_out = nullptr,
                                          bool no_workspace_only = false) const;
    bool session_entry_matches_workspace(const SessionEntry& entry,
                                          const acecode::desktop::WorkspaceMeta& ws) const;
    std::optional<SessionMeta> find_session_meta_for_workspace(
        const acecode::desktop::WorkspaceMeta& ws,
        const std::string& id) const;
    // 以下几个在 no_workspace_sessions.cpp,文件头说明了为什么要缓存。
    std::string no_workspace_cache_root() const;
    // 无工作区会话工作目录的存储 hash;目录存在时记住,之后不再访问磁盘。
    std::string no_workspace_storage_hash(const std::string& cwd) const;
    // 全部无工作区会话的项目目录(每个会话一个)。
    std::vector<std::string> no_workspace_project_dirs() const;
    // 这些目录里的全部会话 meta,走缓存、每次只核对一部分目录;everything 为真时
    // 全部核对。见 SidebarMetadataCache::read_scattered。
    std::vector<SessionMeta> no_workspace_session_metas(bool everything = false) const;
    // 在上面那份缓存里按 id 找一个无工作区会话,找到后重读它的 meta 文件。
    std::optional<SessionMeta> cached_no_workspace_session_meta(const std::string& id,
                                                                bool everything) const;
    mutable std::mutex no_workspace_mu; // 保护下面四个
    mutable std::string no_workspace_default_root;
    mutable std::unordered_map<std::string, std::string> no_workspace_hashes;
    mutable bool no_workspace_full_check_done = false;
    mutable std::chrono::steady_clock::time_point no_workspace_full_check_at{};
    std::vector<SessionMeta> no_workspace_disk_sessions() const;
    // 无工作区的已归档会话,走归档索引而不是逐个目录整读。
    std::vector<SessionMeta> archived_no_workspace_disk_sessions() const;
    // 反馈弹窗「最近会话记录」:这些工作区加上无工作区会话里最近更新的 limit 条。
    // 走侧栏那份 meta 缓存,不为每个工作区重新读一遍全部会话文件。
    nlohmann::json recent_feedback_sessions(
        const std::vector<acecode::desktop::WorkspaceMeta>& workspaces, int limit) const;
    std::optional<SessionMeta> find_no_workspace_session_meta(const std::string& id) const;

    // -----------------------------------------------------------------
    // Session draft/title/todo/response helper  (defined in server_helpers.cpp)
    // -----------------------------------------------------------------
    crow::response set_session_archive_state(const crow::request& req,
                                              const acecode::desktop::WorkspaceMeta& ws,
                                              const std::string& id,
                                              bool archived);
    // 单项路由与批量接口共用。归档返回会话 meta，删除返回 204，失败返回 {"error": ...}。
    struct SessionMutationOutcome {
        int status = 200;
        nlohmann::json body;
    };
    SessionMutationOutcome apply_session_archive_state(const acecode::desktop::WorkspaceMeta& ws,
                                                       const std::string& id,
                                                       bool archived);
    enum class SessionPurgeScope { Archived, SidebarWorkspace, SidebarTask };
    SessionMutationOutcome apply_session_purge(const acecode::desktop::WorkspaceMeta& ws,
                                               const std::string& id,
                                               SessionPurgeScope scope);
    // 永久删除已归档主会话,连同它的全部子会话;子会话不能单独删(409)。
    crow::response purge_session_data(const crow::request& req,
                                      const acecode::desktop::WorkspaceMeta& ws,
                                      const std::string& id);
    crow::response session_input_draft_response(const crow::request& req,
                                                 const std::string& id,
                                                 const std::string& text,
                                                 const nlohmann::json& composer_content = nullptr);
    crow::response session_todos_response(const crow::request& req,
                                           const acecode::desktop::WorkspaceMeta& ws,
                                           const std::string& id,
                                           const std::vector<TodoItem>& todos);
    std::optional<crow::response> parse_session_input_draft_request(const crow::request& req,
                                                                     std::string& text,
                                                                     nlohmann::json& composer_content);
    std::shared_ptr<SessionEntry> active_session_entry_for_workspace(
        const acecode::desktop::WorkspaceMeta& ws,
        const std::string& id) const;
    void emit_session_title_update(SessionEntry& entry) const;
    std::optional<crow::response> parse_session_title_request(const crow::request& req,
                                                               std::string& title);
    crow::response set_session_title_response(const crow::request& req,
                                               const acecode::desktop::WorkspaceMeta& ws,
                                               const std::string& id);
    crow::response get_session_input_draft(const crow::request& req,
                                            const acecode::desktop::WorkspaceMeta& ws,
                                            const std::string& id);
    crow::response set_session_input_draft(const crow::request& req,
                                            const acecode::desktop::WorkspaceMeta& ws,
                                            const std::string& id);
    crow::response clear_session_todos(const crow::request& req,
                                        const acecode::desktop::WorkspaceMeta& ws,
                                        const std::string& id);
    std::filesystem::path pinned_sessions_path_for_workspace(
        const acecode::desktop::WorkspaceMeta& ws) const;
    std::filesystem::path no_workspace_pinned_sessions_path() const;
    std::filesystem::path pinned_session_order_path() const;
    std::vector<std::string> session_ids_for_workspace(
        const acecode::desktop::WorkspaceMeta& ws,
        const std::vector<std::string>& candidates) const;
    std::vector<std::string> session_ids_for_no_workspace(
        const std::vector<std::string>& candidates) const;
    nlohmann::json pinned_sessions_to_json(const acecode::desktop::WorkspaceMeta& ws,
                                            const std::vector<std::string>& session_ids) const;
    nlohmann::json no_workspace_pinned_sessions_to_json(
        const std::vector<std::string>& session_ids) const;
    std::vector<PinnedSessionOrderItem> available_pinned_session_order_items() const;
    nlohmann::json pinned_session_order_to_json(
        const std::vector<PinnedSessionOrderItem>& items) const;

    // -----------------------------------------------------------------
    // Attention state helper  (defined in server_helpers.cpp)
    // -----------------------------------------------------------------
    std::string attention_store_path_for_key(const std::string& storage_key) const;
    void load_attention_workspace_locked(const std::string& workspace_hash,
                                          const std::string& cwd) const;
    // 立即整份重写该 workspace 的 attention 文件。成功后清掉脏标记；
    // 写失败则保留脏标记，交给 flusher 下个周期重试。调用方必须持 attention_mu。
    void save_attention_workspace_locked(const std::string& workspace_hash) const;
    // 把当前所有脏 workspace 落盘。调用方必须持 attention_mu。
    void flush_dirty_attention_workspaces_locked() const;
    void start_attention_flusher();
    void stop_attention_flusher();
    SessionAttentionRecord attention_record_for_session(const std::string& workspace_hash,
                                                         const std::string& cwd,
                                                         const std::string& session_id,
                                                         bool busy) const;
    nlohmann::json attention_payload_for_record(const std::string& session_id,
                                                 const std::string& workspace_hash,
                                                 const std::string& cwd,
                                                 const SessionAttentionRecord& record) const;
    void append_attention_fields(nlohmann::json& o,
                                  const std::string& session_id,
                                  const std::string& workspace_hash,
                                  const std::string& cwd,
                                  bool busy) const;
    std::optional<acecode::desktop::WorkspaceMeta> resolve_session_workspace(
        const std::string& session_id,
        const std::string& workspace_hash_hint = {}) const;
    void broadcast_session_status(const nlohmann::json& payload);
    // 返回送达的本机连接数(代理登录据此判断有没有页面能弹窗)。
    int broadcast_local_event(const std::string& type, const nlohmann::json& payload);
    void note_session_event_for_attention(const std::string& session_id,
                                           const std::string& workspace_hash,
                                           const std::string& cwd,
                                           const SessionEvent& evt);
    // 见 WebServer::track_subagent。给子会话挂一个常驻(不随 WS 连接生灭)的
    // 事件监听器,把它的事件喂给 note_session_event_for_attention,从而在没有
    // 任何 WS 客户端订阅该子会话时也能广播其 session_status(打破「广播需订阅、
    // 订阅需发现、发现需广播」的死锁)。订阅 id 保存在 Impl 中并在析构时
    // 显式 unsubscribe,避免 WebServer 先于 SessionRegistry 析构时留下悬空回调。
    void track_subagent(const std::string& child_session_id);
    // 批量标记已读 / 未读:一次加锁,每个 workspace 的 attention 文件只写一次,
    // 状态变化的会话照常广播 session_status。返回值与 marks 一一对应。
    struct SessionAttentionMark {
        std::string session_id;
        std::string workspace_hash;
        std::string cwd;
        std::uint64_t cursor = 0;
    };
    std::vector<nlohmann::json> mark_sessions_attention(
        const std::vector<SessionAttentionMark>& marks, bool read);
    nlohmann::json mark_session_read_status(const std::string& session_id,
                                             const std::string& workspace_hash,
                                             const std::string& cwd,
                                             std::uint64_t cursor);
    // 会话右键「标记为未读」。与 mark_session_read_status 同一把锁、同样立即落盘并
    // 在状态变化时广播 session_status。
    nlohmann::json mark_session_unread_status(const std::string& session_id,
                                               const std::string& workspace_hash,
                                               const std::string& cwd);
    nlohmann::json status_snapshot_sessions(const acecode::desktop::WorkspaceMeta& ws) const;
    void send_status_snapshot(crow::websocket::connection& conn,
                               const acecode::desktop::WorkspaceMeta& ws);

    // -----------------------------------------------------------------
    // Session options helper  (defined in server_helpers.cpp)
    // -----------------------------------------------------------------
    void refresh_default_session_preferences_for_new_session();
    void refresh_default_session_preferences_for_new_session_locked();
    // 新建会话前调用(取配置写锁):跟上 config.json 的默认模型 / 权限;请求没指定模型
    // (Alt+N、托盘「新建会话」)而「新会话沿用上次选择的模型」开着时,填上次选的模型。
    void prepare_new_session_options(SessionOptions& opts);
    // 内容有变时把 config.json 的模型配置读进内存(手改即时生效);调用方持写锁。
    void sync_model_config_from_disk_locked();
    std::optional<crow::response> parse_session_options(const crow::request& req,
                                                         const acecode::desktop::WorkspaceMeta& ws,
                                                         SessionOptions& opts);
    std::optional<SessionModelState> current_model_state_for_session(
        const std::string& session_id,
        const std::string& workspace_hash_hint = {}) const;
    // 未恢复进内存的会话按 id 找磁盘 meta:有 workspace 提示只查该项目,
    // 否则查进程 cwd + 全部已注册项目,最后查无项目会话。一个 daemon 服务
    // 多个项目,不能只看进程 cwd 的项目目录。
    std::optional<SessionMeta> find_disk_session_meta(
        const std::string& session_id,
        const std::string& workspace_hash_hint = {}) const;
    // 会话 create/resume 路由里逃逸的 std::exception 统一收口:记 ERROR 日志
    // (带 cwd 上下文)并返回 JSON 500 `{error, message, cwd}`。没有这层时异常
    // 交给 Crow 变成裸 "500 Internal Server Error",原因只会写到 stderr ——
    // Desktop 托管的 daemon stderr 指向 NUL,用户与日志两边都看不到任何线索。
    crow::response session_route_failure(const crow::request& req,
                                         const char* error_code,
                                         const std::string& cwd,
                                         const std::exception& e);

    // -----------------------------------------------------------------
    // 路由注册  (each defined in its own routes/routes_*.cpp)
    // -----------------------------------------------------------------
    void register_routes();
    void register_image_generation();
    void register_image_compression();
    void register_network_settings();
    void register_proxy_auth();
    void register_inline_visuals();
    // HTML 文件预览的页面资源站点(routes_html_site.cpp)。GET 走静态兜底路由的
    // serve_path:Crow 1.3.2 的 <path> 模板会破坏 bind,任意深度的路径只能从那里进来。
    void register_html_site();
    void register_slides();
    void register_documents();
    crow::response serve_html_site(const crow::request& req);
    HtmlSiteRegistry html_sites;
    void register_speech_recognition();
    void register_computer_use();
    void register_ios_simulator();
    void register_summary_generation();
    void register_auto_review();
    void register_home_intent_prompts();
    void register_weather();
    void register_tool_rewrites();
    void register_agent_browser();
    void register_memory();
    void register_tool_preamble();
    void register_security();

    void register_health();
    void register_session_diagnostics();
    void register_usage();
    void register_workspaces();
    void register_pinned_sessions();
    void register_session_batch();
    crow::response handle_session_batch(const crow::request& req);
    void register_sessions();
    void register_background_tasks();
    void register_session_outputs();
    void register_session_turns();
    void register_message_edit();
    void register_desktop_office();
    void register_task_suggestions();
    void register_models();
    void register_experts();
    void register_loops();
    void register_ui_preferences();
    void register_themes();
    void register_home_appearance();
    void register_history();
    void register_files();
    void register_file_import();
    void register_fs();
    void register_git();
    void register_lsp();
    void register_skills();
    void register_commands();
    std::mutex mcp_config_mu;
    void register_mcp();
    void register_migration();
    void register_hooks();
    std::mutex plugins_mu;
    void register_plugins();
    void register_plugin_actions();
    void register_feedback();
    void register_pty();
    void register_channels();
    void register_environment();
    void register_websocket();
    void register_static();

    // Settings → 配置 环境端点的辅助(定义在 routes/routes_environment.cpp)。
    // *_locked 版本要求调用方已持有 app_config_mu(共享或独占)。
    nlohmann::json toolchains_payload_locked();
    nlohmann::json console_config_payload_locked();
    // 数据目录迁移进行中 → 409,消息发送路由在入队前调用。
    std::optional<crow::response> reject_if_migrating(const crow::request& req);

    // PTY helpers (defined in routes/routes_pty.cpp)
    std::optional<crow::response> require_pty_access(const crow::request& req);
    nlohmann::json console_shells_payload();

    // WebSocket message/close handlers (defined in routes/routes_ws.cpp)
    void handle_ws_message(crow::websocket::connection& conn, const std::string& data);
    void handle_ws_close(crow::websocket::connection& conn, const std::string& reason);
    void handle_side_chat_message(crow::websocket::connection& conn,
                                  const std::shared_ptr<WsConnState>& state,
                                  const std::string& type,
                                  const nlohmann::json& payload);
    void stop_side_chat_workers();
    LifetimeToken ws_listener_lifetime;
};

} // namespace acecode::web
