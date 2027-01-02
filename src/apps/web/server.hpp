#pragma once

// WebServer: daemon 的 HTTP/WebSocket server(openspec add-web-daemon
// Section 9 + 10)。基于 Crow,内部维护 crow::SimpleApp + 路由注册 +
// per-WS-connection 状态。
//
// 生命周期:
//   - 构造时不监听端口,仅初始化路由与共享状态
//   - run() 阻塞当前线程跑 Crow event loop;直到 stop() 调用或进程收到信号
//   - stop() 触发 Crow app.stop(),同时关闭所有 WebSocket 连接
//
// 线程模型:
//   - HTTP handler 跑在 Crow worker 线程池
//   - WebSocket onmessage 跑在对应连接的 IO 线程
//   - SessionClient::subscribe 注册的 listener 由 AgentLoop worker 线程触发,
//     通过 conn->send_text 发送(send 内部加锁,Crow 保证安全)

#include "config/config.hpp"
#include "platform/native_ui/open_in_explorer.hpp"
#include "upgrade/upgrade.hpp"
#include "provider/auth/relay_pass.hpp"
#include "session/opencode_import.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

namespace acecode {
class LlmProvider;
class HookManager;
class McpManager;
class PtySessionRegistry;
class SessionClient;
class SessionRegistry;
class TaskSuggestionService;
class MemoryRuntime;
class SkillRegistry;
class SkillUsageStore;
class ExpertRegistry;
class ToolExecutor;
struct SessionEntry;
struct SessionMeta;
struct SessionOutputFile;
struct SessionOptions;
} // namespace acecode

namespace acecode::loop {
class LoopStore;
class LoopScheduler;
}

namespace acecode::desktop {
class WorkspaceRegistry;
} // namespace acecode::desktop

namespace acecode::channels::core {
class ChannelHost;
} // namespace acecode::channels::core

namespace acecode::web {

class RemoteWebProxyController;

struct NativeSaveFilePickResult {
    std::optional<std::string> path;
    std::string error;
};

struct WebServerDeps {
    const WebConfig*           web_cfg = nullptr;
    const DaemonConfig*        daemon_cfg = nullptr;
    AppConfig*                 app_config = nullptr;   // mutable: /api/mcp PUT 改这个
    // Optional process-wide AppConfig lock shared with SessionRegistry lazy
    // model reload. Tests/embedders may omit it and use the owned fallback.
    std::shared_mutex*         app_config_mutex = nullptr;
    // 显式 config 落盘路径。空 = 走 save_config(cfg) 默认 ~/.acecode/config.json。
    // daemon worker 启动时填入实际路径;测试 fixture 必须填入临时文件,
    // 否则 PUT /api/mcp 会污染真实用户配置(历史 bug,见 web_server_smoke_test)。
    std::string                config_path;
    // Embedders/tests can disable automatic network discovery.
    bool                       sync_model_reasoning = true;
    // daemon 打开:启动时与之后每 3~4 小时查官方插件目录,有新插件推给页面画红点。
    bool                       watch_plugin_catalog = false;
    std::string                cwd;
    std::string                projects_dir;
    std::string                no_workspace_cache_root;
    std::string                logs_dir;
    std::string                feedback_output_dir;
    std::string                token;                  // 启动期生成,空 = 不强制 (loopback only)
    // true = 本机请求也必须带 token(daemon --require-local-token,安卓 App 用)。
    bool                       require_local_token = false;
    std::string                guid;
    std::int64_t               pid = 0;
    std::int64_t               start_time_unix_ms = 0;
    bool                       desktop_managed = false;
    // 手机连接:"on" 接,"off" 不接(--dangerous)。空 = 程序里没编进这个模块。
    std::string                phones;
    int                        desktop_protocol_version = 0;
    SessionClient*             session_client = nullptr;
    SessionRegistry*           session_registry = nullptr;
    std::shared_ptr<TaskSuggestionService> task_suggestions;
    // 记忆运行时(/api/config/memory、/api/memory*);为空时这些路由返回 503。
    std::shared_ptr<MemoryRuntime> memory;
    ExpertRegistry*            expert_registry = nullptr;
    HookManager*               hook_manager = nullptr;
    ToolExecutor*              tools = nullptr;
    // MCP 运行时管理器(daemon 持有)。/api/mcp/toggle 用它做免重启的运行时
    // enable/disable;null(测试 fixture / 无 MCP)时 toggle 只落盘配置。
    McpManager*                mcp_manager = nullptr;
    acecode::desktop::WorkspaceRegistry* workspace_registry = nullptr;
    // 非 const:PUT /api/skills/:name 要写 cfg.skills.disabled 后调 set_disabled + reload。
    SkillRegistry*             skill_registry = nullptr;
    // Skill usage/dormancy state shared with the TUI session. Null disables
    // usage fields on /api/skills (headless or daemon-only processes).
    SkillUsageStore*           skill_usage_store = nullptr;
    // Daemon-global provider handle retained for routes/fixtures that inspect
    // process-level provider state. Current web session model switching is
    // session-scoped through SessionRegistry.
    std::shared_ptr<LlmProvider>* provider = nullptr;
    std::mutex*                    provider_mu = nullptr;
    bool                       native_folder_picker_enabled = false;
    std::function<std::optional<std::string>()> native_folder_picker;
    // 会话导出等显式写盘操作使用的原生“另存为”回调。参数是预填文件名,
    // 返回值是用户确认的完整文件路径;空 path + 空 error 表示取消。
    std::function<NativeSaveFilePickResult(const std::string&)> native_save_file_picker;
    // Same picker in unrestricted file mode; preserves arbitrary names/extensions.
    std::function<NativeSaveFilePickResult(const std::string&)> native_file_save_picker;
    // POST /api/dialog/pick-file(设置页「浏览」终端程序):原生单文件选择对话框。
    // 返回值同 save picker:有 path = 选中;空 path + 空 error = 取消。null = 501。
    std::function<NativeSaveFilePickResult()> native_open_file_picker;
    // POST /api/open-in-explorer 的执行回调。null = 端点 501(与 native_folder_picker
    // 同款门控,仅 desktop 壳启动的 daemon 填入;webapp 兼容模式与面板窗口依赖它)。
    std::function<desktop::OpenInExplorerResult(const std::string&)> open_in_explorer;
    // Remote Web connection candidates. Empty uses live interface discovery;
    // tests can inject deterministic non-loopback addresses.
    std::function<std::vector<std::string>()> remote_web_hosts;
    // Current computer name used as the first/default remote connection.
    // Empty uses live OS discovery.
    std::function<std::optional<std::string>()> remote_web_computer_name;
    // Daemon-owned reverse proxy lifecycle. Null means proxy-backed remote Web
    // mode is unavailable (primarily legacy/test embeddings).
    RemoteWebProxyController* remote_web_proxy = nullptr;
    // A standalone --bind owns the Web listener for this run, independently
    // of any settings reload. Publish its port only after a successful bind.
    std::string bind_override;
    std::function<bool(int)> publish_listener;
    // 最后一个参数是回滚目标版本(清单里的原文),普通升级为空。
    std::function<int(const AppConfig&,
                      acecode::upgrade::UpgradeProgressCallback,
                      acecode::upgrade::UpgradeCancelCheck,
                      std::string*,
                      const std::string&)> run_update_command;
    // Optional importer for embedders/tests. It runs on an owned background
    // task and must own its captures, never borrow the WebServer.
    using OpencodeImportRunner = std::function<OpencodeImportJobStatus(
        const OpencodeImportOptions&, const OpencodeImportProgress&)>;
    OpencodeImportRunner run_opencode_import;
    bool                       dangerous = false;
    // Web 控制台 PTY 会话注册表(add-console-dock)。null = 控制台不可用,
    // /api/health 报 console.available=false,PTY 路由 404。
    PtySessionRegistry*        pty_registry = nullptr;
    // Daemon-owned LOOP persistence. Null keeps older/test servers compatible
    // and makes /api/loops report an explicit unsupported response.
    acecode::loop::LoopStore*  loop_store = nullptr;
    // Nullable borrowed scheduler; daemon stops WebServer before destroying it.
    acecode::loop::LoopScheduler* loop_scheduler = nullptr;
    std::function<void()>      on_loops_changed;
    std::function<void()>      before_data_dir_copy;
    std::function<void()>      on_data_dir_copy_failure;
    // 消息通道宿主(QQ / Telegram,add-desktop-im-channels)。null = /api/channels 返回 503,
    // 会话列表不带 channel_bound。
    acecode::channels::core::ChannelHost* channel_host = nullptr;
    // 让消息通道的平台跟上插件与连接器目录的变化(daemon 的 ImChannelPlatformSync::sync_now)。
    // 取通道列表与插件管理操作之后调用;为空 = 平台只在启动时确定。
    std::function<void()> sync_channel_platforms;
};

// WebServer::local_request 的结果。没能执行(服务未启动或正在退出)时 status 为 0。
struct LocalReply {
    int status = 0;
    nlohmann::json body;
    bool ok() const { return status >= 200 && status < 300; }
};

class WebServer {
public:
    explicit WebServer(WebServerDeps deps);
    ~WebServer();

    WebServer(const WebServer&) = delete;
    WebServer& operator=(const WebServer&) = delete;

    // 阻塞跑 event loop。返回 0 = 正常退出,非 0 = 启动 / 运行错误。
    int run();

    // 触发 Crow 优雅停服。可由信号 handler / 其它线程调用。
    void stop();

    // 登记一个刚 spawn 的子会话:给它挂一个不依赖 WS 客户端订阅的常驻事件
    // 监听器,使其 busy/idle 转换能广播 session_status —— 否则未被任何 WS 连接
    // 订阅的子会话永不广播状态,父会话前端(useSubagentTasks)在 spawn_subagent
    // wait=true 阻塞期间发现不了它(既无 tool_end 也无 status),子代理的权限请求
    // 永远冒泡不到主会话 UI。daemon 的 SubagentToolDeps.on_spawn 在子会话创建后、
    // 首条输入入队前调用本方法。线程安全(可由 agent worker 线程调用)。
    void track_subagent(const std::string& child_session_id);

    // 连接器钩子改写磁盘 config.json 后,把 saved_models 重读进内存(线程安全)。
    void refresh_saved_models_from_disk();

    // 持 AppConfig 独占锁(Impl::app_config_mu)执行 fn —— daemon 侧非 web
    // 组件读写 cfg_mut 时,借这里与全部 HTTP 路由 / 钩子刷新互斥。fn 内不得再调 WebServer 会拿该锁的方法(不可重入)。
    void with_app_config_lock(const std::function<void()>& fn) const;

    // 只推给本机直连的 WS 连接(不含远程 Web 代理转发进来的连接):
    // 消息通道的 channels_state / channels_bind / channels_request 带二维码与联系人信息。
    // 线程安全。
    void broadcast_local_event(const std::string& type, const nlohmann::json& payload);

    // 给手机连接模块(src/apps/daemon/mobile)用,实现在 session_outline.cpp;都是线程安全的。
    // 电脑侧栏此刻的全部分组:项目按侧栏顺序,最后一组是「任务」(no_workspace)。
    // 每组至多 limit 个顶层行,行的内容与 /session-sidebar 相同。
    nlohmann::json session_outline(int limit) const;
    // 某个分组里的一个会话(workspace_hash 为空 = 「任务」);不属于这个分组时返回空。
    std::optional<SessionMeta> outlined_session(const std::string& workspace_hash,
                                                const std::string& id) const;
    // 在手机上打开过的会话,电脑上的未读点也要消掉。
    void mark_outlined_session_read(const std::string& workspace_hash, const std::string& id,
                                    const std::string& cwd);
    // 新建会话前补上默认模型等偏好,与首页、Alt+N 建会话同一条路。
    void prepare_new_session(SessionOptions& options);
    // 在进程内走一遍本机的某个 HTTP 接口(local_request.cpp),行为与网页调用完全相同。
    // 路径与参数必须由调用方自己拼好,不能转交外面来的内容。
    LocalReply local_request(const std::string& method, const std::string& path,
                             const std::vector<std::pair<std::string, std::string>>& query = {},
                             const nlohmann::json& body = nullptr);
    // 手机中继用的账号凭证(routes_desktop_account.cpp)。会联网,只在专门的后台线程里调。
    RelayPass relay_pass(const std::string& host);
    // 没有桌面页面的后台自己同步登录账号和它的模型,桌面版由页面来同步。会联网。
    // 返回 false 表示这次没连上,可以早点再试。
    bool sync_account();
    // 会话的「产物」,与摘要面板同一份列表(实现在 routes_session_outputs.cpp)。
    std::vector<SessionOutputFile> session_output_files(const SessionEntry& entry);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace acecode::web
