// 覆盖 src/web/server.{hpp,cpp} 的 HTTP 路由 + 鉴权路径(spec Section 9 + 11)。
// 起一个真 WebServer 在随机端口 + cpr 客户端打全部 endpoint,验证:
//   - GET /api/health 不需要 token 也能通(loopback)
//   - POST /api/sessions 创建 session + GET 看到它
//   - DELETE 后 GET 看不到
//   - GET /api/sessions/<id>/messages 返回 events+messages
//   - GET /api/skills 全量扫描 workspace 项目链 + 全局根,项目 skill 带 source
//   - GET /api/mcp 返回当前 mcp_servers
//   - MCP 配置校验、项目范围与无运行时的 reload 返回 503
//   - 远程 IP(非 loopback)模拟 → 这里用 cpr 走 127.0.0.1 不容易模拟,所以
//     远程鉴权由 auth_test.cpp 单元覆盖,这里只验路由 wiring 通的部分
//
// WebSocket 关停回归使用本地原始协议探针;其余交互协议仍由端到端测试覆盖。

#include <asio.hpp>
#include <gtest/gtest.h>
#include <httplib.h>
#include <sqlite3.h>
#include "utils/uuid.hpp"
#include "computer_use/runtime.hpp"

#include "provider/auth/github_auth.hpp"
#include "provider/auth/xai_auth.hpp"
#include "config/config.hpp"
#include "speech/speech_client.hpp"
#include "test_support/network/crow_test_server.hpp"
#include "web/static_assets.hpp"
#include "security/audit_log.hpp"
#include "environment/data_dir_migration.hpp"
#include "environment/terminal_runtime.hpp"
#include "pty/pty_session_registry.hpp"
#include "environment/toolchains.hpp"
#include "config/config_recovery.hpp"
#include "config/model_config_refresh.hpp"
#include "config/saved_models.hpp"
#include "image/image_processor.hpp"
#include "config/saved_models_revision.hpp"
#include "permissions/permissions.hpp"
#include "desktop/daemon_supervisor.hpp"
#include "workspace/workspace_registry.hpp"
#include "experts/expert_registry.hpp"
#include "hooks/hook_manager.hpp"
#include "loop/loop_store.hpp"
#include "loop/loop_scheduler.hpp"
#include "prompt/system_prompt.hpp"
#include "llm/tool_protocol_names.hpp"
#include "llm/message_predicates.hpp"
#include "tool/tool_rewrites.hpp"
#include "provider/cwd_model_override.hpp"
#include "provider/models_dev_registry.hpp"
#include "session_host/local_session_client.hpp"
#include "session/attachment_store.hpp"
#include "session/pasted_text_attachment.hpp"
#include "session/session_manager.hpp"
#include "session/session_serializer.hpp"
#include "session/request_context_record.hpp"
#include "session/session_pin_store.hpp"
#include "session_host/session_registry.hpp"
#include "session_host/session_auto_title.hpp"
#include "session/session_storage.hpp"
#include "session/session_trajectory.hpp"
#include "session/session_user_message_search.hpp"
#include "session/todo_state.hpp"
#include "session_host/task_suggestion_service.hpp"
#include "session_host/thread_service.hpp"
#include "session_host/tools/thread_tools.hpp"
#include "session_host/memory_command.hpp"
#include "session_host/memory_runtime.hpp"
#include "memory/memory_service.hpp"
#include "session/session_usage_ledger.hpp"
#include "skills/skill_registry.hpp"
#include "test_support/repo_root.hpp"
#include "themes/theme_store.hpp"
#include "test_support/themes/theme_test_resources.hpp"
#include "tool/ask_user_question_tool.hpp"
#include "tool/mtime_tracker.hpp"
#include "tool/tool_executor.hpp"
#include "tool/vision_subagent_tool.hpp"
#include "session_host/tools/task_suggestion_tools.hpp"
#include "upgrade/diagnostics.hpp"
#include "upgrade/manifest.hpp"
#include "test_support/agent/stub_provider.hpp"
#include "utils/base64.hpp"
#include "utils/abandonable_call.hpp"
#include "utils/scope_exit.hpp"
#include "utils/encoding.hpp"
#include "utils/cwd_hash.hpp"
#include "utils/state_file.hpp"
#include "utils/logger.hpp"
#include "utils/text_file_buffer.hpp"
#include "utils/utf8_path.hpp"
#include "web/handlers/fs_browser_handler.hpp"
#include "web/handlers/channels_handler.hpp"
#include "channels/core/host.hpp"
#include "test_support/channels/core_fakes.hpp"
#include "web/remote_web_proxy.hpp"
#include "agent/event_payload/message_payload.hpp"
#include "web/server.hpp"
#include "share/invite_link.hpp"
#include "network/websocket_client.hpp"
#include "web/handlers/models_handler.hpp"
#include "worktree/worktree_manager.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cpr/cpr.h>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <future>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <shared_mutex>
#include <thread>
#include <zip.h>

using namespace std::chrono_literals;
using nlohmann::json;

namespace {

void install_test_provider(
    acecode::SessionEntry& entry,
    std::shared_ptr<acecode::LlmProvider> provider) {
    const auto state = entry.model_binding->state_snapshot();
    entry.model_binding->install_runtime_snapshot(
        std::move(provider), state, entry.model_binding->applied_revision());
}

// 让 OS 选择当前可用端口，再交给 Crow 绑定。端口探测与 Crow 绑定之间仍有
// 极短竞态，但比固定递增端口可靠，且不会撞上机器已有的 HTTP.sys 监听。
int pick_test_port() {
    return acecode::desktop::pick_free_loopback_port();
}

std::filesystem::path path_from_utf8(const std::string& s) {
#ifdef _WIN32
    return std::filesystem::path(acecode::utf8_to_wide(s));
#else
    return std::filesystem::path(s);
#endif
}

void write_skill_md(const std::filesystem::path& root,
                    const std::string& name,
                    const std::string& description) {
    const auto dir = root / "general" / name;
    std::filesystem::create_directories(dir);
    std::ofstream ofs(dir / "SKILL.md", std::ios::binary);
    ofs << "---\n"
        << "name: " << name << "\n"
        << "description: " << description << "\n"
        << "---\n\n# " << name << "\n";
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs << text;
}

std::string read_text(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    return std::string(
        std::istreambuf_iterator<char>(ifs),
        std::istreambuf_iterator<char>());
}

std::string url_encode_component(const std::string& value) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size());
    for (unsigned char ch : value) {
        const bool safe =
            (ch >= 'A' && ch <= 'Z') ||
            (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~';
        if (safe) {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('%');
            out.push_back(kHex[ch >> 4]);
            out.push_back(kHex[ch & 0x0f]);
        }
    }
    return out;
}

std::string read_zip_entry(const std::filesystem::path& zip_path,
                           const std::string& entry) {
    int err = 0;
    zip_t* archive = zip_open(acecode::path_to_utf8(zip_path).c_str(), ZIP_RDONLY, &err);
    if (!archive) return {};
    zip_int64_t index = zip_name_locate(archive, entry.c_str(), ZIP_FL_ENC_UTF_8);
    if (index < 0) {
        zip_close(archive);
        return {};
    }
    zip_stat_t st;
    zip_stat_init(&st);
    if (zip_stat_index(archive, static_cast<zip_uint64_t>(index), 0, &st) != 0) {
        zip_close(archive);
        return {};
    }
    zip_file_t* file = zip_fopen_index(archive, static_cast<zip_uint64_t>(index), 0);
    if (!file) {
        zip_close(archive);
        return {};
    }
    std::string out(static_cast<std::size_t>(st.size), '\0');
    zip_int64_t read = zip_fread(file, out.data(), out.size());
    zip_fclose(file);
    zip_close(archive);
    if (read < 0) return {};
    out.resize(static_cast<std::size_t>(read));
    return out;
}

bool zip_entry_exists(const std::filesystem::path& zip_path,
                      const std::string& entry) {
    int err = 0;
    zip_t* archive = zip_open(acecode::path_to_utf8(zip_path).c_str(), ZIP_RDONLY, &err);
    if (!archive) return false;
    const bool exists =
        zip_name_locate(archive, entry.c_str(), ZIP_FL_ENC_UTF_8) >= 0;
    zip_close(archive);
    return exists;
}

class BlockingProvider : public acecode::LlmProvider {
public:
    acecode::ChatResponse chat(const std::vector<acecode::ChatMessage>&,
                               const std::vector<acecode::ToolDef>&) override {
        acecode::ChatResponse resp;
        resp.content = "unused";
        resp.finish_reason = "stop";
        return resp;
    }

    void chat_stream(const std::vector<acecode::ChatMessage>&,
                     const std::vector<acecode::ToolDef>&,
                     const acecode::StreamCallback&,
                     std::atomic<bool>* abort_flag = nullptr) override {
        {
            std::lock_guard<std::mutex> lk(mu_);
            started_ = true;
        }
        cv_.notify_all();
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait(lk, [&] {
            return released_ || (abort_flag && abort_flag->load());
        });
    }

    bool wait_for_started(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lk(mu_);
        return cv_.wait_for(lk, timeout, [&] { return started_; });
    }

    void release() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            released_ = true;
        }
        cv_.notify_all();
    }

    std::string name() const override { return "blocking-stub"; }
    bool is_authenticated() override { return true; }
    std::string model() const override { return "blocking-stub"; }
    void set_model(const std::string&) override {}

private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool started_ = false;
    bool released_ = false;
};

class BlockingResumeLocalSessionClient final
    : public acecode::LocalSessionClient {
public:
    explicit BlockingResumeLocalSessionClient(
        acecode::SessionRegistry& registry)
        : acecode::LocalSessionClient(registry) {}

    bool resume_session(
        const std::string&,
        const acecode::SessionOptions& = {}) override {
        {
            std::lock_guard<std::mutex> lock(mu_);
            started_ = true;
        }
        cv_.notify_all();

        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [this] { return released_; });
        return true;
    }

    bool wait_for_started(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mu_);
        return cv_.wait_for(lock, timeout, [this] { return started_; });
    }

    void release() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            released_ = true;
        }
        cv_.notify_all();
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool started_ = false;
    bool released_ = false;
};

// 会话 create / resume / destroy 一律抛 std::runtime_error 的 SessionClient。
// 用来模拟 SessionRegistry 深处逃逸出来的非 invalid_argument 异常(线上案例:
// 中文 cwd 触发 std::filesystem::path 的代码页转换抛 std::system_error),
// 验证路由层与 Crow 全局兜底把它变成带原因的 JSON 500 而不是空 body。
class ThrowingSessionClient final : public acecode::LocalSessionClient {
public:
    explicit ThrowingSessionClient(acecode::SessionRegistry& registry)
        : acecode::LocalSessionClient(registry) {}

    std::string create_session(const acecode::SessionOptions&) override {
        throw std::runtime_error("boom: create");
    }
    bool resume_session(const std::string&,
                        const acecode::SessionOptions& = {}) override {
        throw std::runtime_error("boom: resume");
    }
    void destroy_session(const std::string&) override {
        throw std::runtime_error("boom: destroy");
    }
};

class TurnSteeringProvider : public acecode::LlmProvider {
public:
    acecode::ChatResponse chat(const std::vector<acecode::ChatMessage>&,
                               const std::vector<acecode::ToolDef>&) override {
        acecode::ChatResponse response;
        response.content = "side";
        response.finish_reason = "stop";
        return response;
    }

    void chat_stream(
        const std::vector<acecode::ChatMessage>& messages,
        const std::vector<acecode::ToolDef>&,
        const acecode::StreamCallback& callback,
        std::atomic<bool>* abort_flag = nullptr) override {
        // 旁路问题(同步 /side-question)走流式只读工具循环,带侧边对话指令;
        // 它不计入主回合,也不等待主回合的放行。
        if (std::any_of(messages.begin(), messages.end(), [](const auto& message) {
                return message.content.find("read-only side conversation") != std::string::npos;
            })) {
            acecode::StreamEvent side;
            side.type = acecode::StreamEventType::Delta;
            side.content = "side";
            callback(side);
            acecode::StreamEvent side_done;
            side_done.type = acecode::StreamEventType::Done;
            callback(side_done);
            return;
        }
        int call_index = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            call_index = call_count_++;
            requests_.push_back(messages);
            if (call_index == 0) first_started_ = true;
        }
        cv_.notify_all();

        if (call_index == 0) {
            std::unique_lock<std::mutex> lk(mu_);
            while (!first_released_ &&
                   !(abort_flag && abort_flag->load())) {
                cv_.wait_for(lk, 10ms);
            }
        }

        acecode::StreamEvent delta;
        delta.type = acecode::StreamEventType::Delta;
        delta.content = call_index == 0 ? "intermediate" : "final";
        callback(delta);
        acecode::StreamEvent done;
        done.type = acecode::StreamEventType::Done;
        callback(done);
    }

    bool wait_for_first_started(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lk(mu_);
        return cv_.wait_for(lk, timeout, [this] { return first_started_; });
    }

    void release_first() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            first_released_ = true;
        }
        cv_.notify_all();
    }

    int call_count() const {
        std::lock_guard<std::mutex> lk(mu_);
        return call_count_;
    }

    std::vector<acecode::ChatMessage> request(int index) const {
        std::lock_guard<std::mutex> lk(mu_);
        if (index < 0 ||
            static_cast<std::size_t>(index) >= requests_.size()) {
            return {};
        }
        return requests_[static_cast<std::size_t>(index)];
    }

    std::string name() const override { return "turn-steering-stub"; }
    bool is_authenticated() override { return true; }
    std::string model() const override { return "turn-steering-stub"; }
    void set_model(const std::string&) override {}

private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool first_started_ = false;
    bool first_released_ = false;
    int call_count_ = 0;
    std::vector<std::vector<acecode::ChatMessage>> requests_;
};

class FakeRemoteWebProxyController final
    : public acecode::web::RemoteWebProxyController {
public:
    acecode::web::RemoteWebProxyStatus status() override {
        return status_;
    }

    acecode::web::RemoteWebProxyStatus start(
        int configured_port,
        int target_port) override {
        ++start_calls;
        status_ = {};
        status_.configured = true;
        if (fail_start) {
            status_.error = "test proxy bind failed";
            return status_;
        }
        status_.running = true;
        status_.ipv6 = true;
        status_.pid = 4242;
        status_.port = configured_port != 0
            ? configured_port
            : (target_port < 65535 ? target_port + 1 : target_port - 1);
        return status_;
    }

    acecode::web::RemoteWebProxyStatus stop() override {
        ++stop_calls;
        status_ = {};
        return status_;
    }

    bool fail_start = false;
    int start_calls = 0;
    int stop_calls = 0;

private:
    acecode::web::RemoteWebProxyStatus status_;
};

struct WebServerFixture {
    using SessionClientFactory = std::function<
        std::unique_ptr<acecode::LocalSessionClient>(
            acecode::SessionRegistry&)>;
    using NativeSaveFilePicker = std::function<
        acecode::web::NativeSaveFilePickResult(const std::string&)>;
    struct NativeSavePickerTag {};
    struct SideQuestionProviderTag {};
    struct NoSessionRegistryTag {};
    struct TaskSuggestionsTag {};
    struct PtyTag {};
    struct ReasoningSyncTag {};
    struct OpencodeImportTag {};

    acecode::ToolExecutor tools;
    acecode::PermissionManager template_perm;
    acecode::SkillRegistry skill_registry;
    acecode::AppConfig cfg;
    // 记忆运行时:全局目录与状态库落在 tmp_dir/memory(openspec unify-memory-system)。
    std::shared_ptr<acecode::MemoryRuntime> memory_runtime;
    std::shared_mutex app_config_mu;
    acecode::WebConfig web_cfg;
    acecode::DaemonConfig daemon_cfg;
    std::unique_ptr<acecode::desktop::WorkspaceRegistry> workspace_registry;
    std::unique_ptr<acecode::ExpertRegistry> expert_registry;

    std::unique_ptr<acecode::SessionRegistry> registry;
    std::unique_ptr<acecode::LocalSessionClient> client;
    std::shared_ptr<acecode::TaskSuggestionService> task_suggestions;
    std::unique_ptr<acecode::HookManager> hook_manager;
    std::unique_ptr<acecode::loop::LoopStore> loop_store;
    std::unique_ptr<acecode::loop::LoopScheduler> loop_scheduler;
    std::unique_ptr<FakeRemoteWebProxyController> remote_web_proxy;
    std::unique_ptr<acecode::web::WebServer> server;
    std::unique_ptr<acecode::PtySessionRegistry> pty_registry;
    // 消息通道宿主:每个夹具都接上(未 start 时不建线程、不读盘),通道用例里再 start。
    // 传输层是假的,凭据校验对 token "bad:token" 失败。
    std::shared_ptr<acecode::channels::core::Broadcast> channel_broadcast =
        std::make_shared<acecode::channels::core::Broadcast>();
    std::unique_ptr<acecode::channels::core::ChannelHost> channel_host;
    std::mutex channel_mu;
    std::vector<std::shared_ptr<acecode::channels::core::test::FakeTransport>> channel_transports;
    std::atomic<bool> channel_verbose{false};
    std::atomic<bool> channel_verbose_fails{false};

    std::thread server_thread;
    int port = 0;
    std::filesystem::path tmp_dir;
    std::filesystem::path cwd_dir;
    std::filesystem::path projects_dir;
    std::filesystem::path no_workspace_cache_root;
    std::filesystem::path logs_dir;
    std::filesystem::path feedback_dir;
    std::filesystem::path state_file_path;
    std::string cwd;
    std::string project_dir;
    struct UpdateRollbackTargets {
        std::mutex mu;
        std::vector<std::string> versions;
    };
    // 每次升级任务调用替身时传入的回滚目标版本(普通升级记空串)。
    std::shared_ptr<UpdateRollbackTargets> update_rollback_targets =
        std::make_shared<UpdateRollbackTargets>();

    explicit WebServerFixture(
        bool register_default_workspace = true,
        bool native_folder_picker_enabled = false,
        std::function<std::optional<std::string>()> native_folder_picker = {},
        bool attach_skill_registry = true,
        std::function<int(const acecode::AppConfig&,
                          acecode::upgrade::UpgradeProgressCallback,
                          acecode::upgrade::UpgradeCancelCheck,
                          std::string*)> run_update_command = {},
        std::function<acecode::desktop::OpenInExplorerResult(const std::string&)> open_in_explorer = {},
        bool dangerous = false,
        std::function<std::vector<std::string>()> remote_web_hosts = {},
        SessionClientFactory session_client_factory = {},
        bool desktop_managed = false,
        NativeSaveFilePicker native_save_file_picker = {},
        std::shared_ptr<acecode::LlmProvider> registry_provider = {},
        bool expose_session_registry = true,
        bool enable_task_suggestions = false,
        bool enable_pty = false,
        std::function<void(acecode::AppConfig&)> initialize_reasoning_models = {},
        acecode::web::WebServerDeps::OpencodeImportRunner run_opencode_import = {},
        std::string bind_override = {}) {
        port = pick_test_port();
        web_cfg.bind = "127.0.0.1";
        web_cfg.port = port;
        cfg.web = web_cfg;
        cfg.daemon = daemon_cfg;
        acecode::ModelProfile default_model;
        default_model.name = "fixture-copilot";
        default_model.provider = "copilot";
        default_model.model = "gpt-4o";
        cfg.saved_models.push_back(default_model);
        if (initialize_reasoning_models) initialize_reasoning_models(cfg);

        // PUT /api/mcp 走 save_config 落盘 — 必须指向临时目录,否则
        // 会覆盖真实的 ~/.acecode/config.json(历史 bug,曾把测试用的
        // /usr/bin/python3 -m myserver MCP server 写进用户配置)。
        std::random_device rd;
        tmp_dir = std::filesystem::temp_directory_path() /
                  ("acecode_web_test_" + std::to_string(rd()));
        std::filesystem::create_directories(tmp_dir);
        cwd_dir = tmp_dir / "cwd";
        std::filesystem::create_directories(cwd_dir);
        projects_dir = tmp_dir / "projects";
        std::filesystem::create_directories(projects_dir);
        no_workspace_cache_root = tmp_dir / "cache" / "no-workspace";
        std::filesystem::create_directories(no_workspace_cache_root);
        logs_dir = tmp_dir / "logs";
        std::filesystem::create_directories(logs_dir);
        feedback_dir = tmp_dir / "feedback";
        std::filesystem::create_directories(feedback_dir);
        state_file_path = tmp_dir / "state.json";
        acecode::set_state_file_path_for_test(state_file_path.string());
        expert_registry = std::make_unique<acecode::ExpertRegistry>(tmp_dir / "experts");
        cwd = cwd_dir.string();
        workspace_registry = std::make_unique<acecode::desktop::WorkspaceRegistry>();
        if (register_default_workspace) {
            workspace_registry->register_new(projects_dir.string(), cwd);
        } else {
            acecode::desktop::ensure_workspace_metadata(projects_dir.string(), cwd);
        }
        workspace_registry->scan(projects_dir.string());
        project_dir = acecode::SessionStorage::get_project_dir(cwd);
        std::filesystem::remove_all(project_dir);

        hook_manager = std::make_unique<acecode::HookManager>(
            acecode::HookRegistrySnapshot{});
        memory_runtime = acecode::create_memory_runtime(
            cfg, acecode::path_to_utf8(tmp_dir), acecode::MemorySurface::Daemon);
        acecode::SessionRegistryDeps deps;
        deps.memory = memory_runtime;
        deps.provider_accessor = [registry_provider] { return registry_provider; };
        deps.tools = &tools;
        deps.cwd = cwd;
        deps.no_workspace_cache_root = no_workspace_cache_root.string();
        deps.config = registry_provider ? nullptr : &cfg;
        deps.config_mutex = registry_provider ? nullptr : &app_config_mu;
        if (!registry_provider) {
            // 与 worker.cpp 相同接线:发消息 / 刷新会话模型前读入手改过的 config.json。
            deps.sync_model_config = [config = &cfg, mu = &app_config_mu,
                                      path = (tmp_dir / "config.json").string()] {
                std::lock_guard<std::shared_mutex> lock(*mu);
                acecode::refresh_model_config_if_changed(*config, path);
            };
        }
        deps.expert_registry = expert_registry.get();
        deps.template_permissions = &template_perm;
        deps.hook_manager = hook_manager.get();
        // 回合结束会生成输入框预测;这里的假模型按请求数断言,预测不能混进去
        // (预测本身在 follow_up_prompt_route_test.cpp 里测)。
        deps.follow_up_generator = [](const acecode::AppConfig&, const std::string&,
                                      const acecode::FollowUpContext&,
                                      std::shared_ptr<const std::atomic<bool>>) {
            return std::optional<std::string>{};
        };
        registry = std::make_unique<acecode::SessionRegistry>(std::move(deps));
        client = session_client_factory
            ? session_client_factory(*registry)
            : std::make_unique<acecode::LocalSessionClient>(*registry);
        if (enable_task_suggestions) {
            task_suggestions = std::make_shared<acecode::TaskSuggestionService>(
                acecode::TaskSuggestionService::Deps{
                    registry.get(), client.get(), &cfg, &app_config_mu});
            acecode::register_task_suggestion_tools(tools, task_suggestions);
        }
        loop_store = std::make_unique<acecode::loop::LoopStore>(tmp_dir / "loops.sqlite3");
        acecode::loop::StoreError loop_error;
        if (!loop_store->initialize(&loop_error)) {
            throw std::runtime_error("failed to initialize LOOP test store: " + loop_error.message);
        }

        loop_scheduler = std::make_unique<acecode::loop::LoopScheduler>(
            *loop_store, *registry, *client, cfg);
        acecode::web::WebServerDeps wdeps;
        wdeps.web_cfg = &cfg.web;
        wdeps.daemon_cfg = &cfg.daemon;
        wdeps.app_config = &cfg;
        wdeps.sync_model_reasoning = static_cast<bool>(initialize_reasoning_models);
        wdeps.app_config_mutex = &app_config_mu;
        wdeps.config_path = (tmp_dir / "config.json").string();
        wdeps.cwd = cwd;
        wdeps.no_workspace_cache_root = no_workspace_cache_root.string();
        wdeps.token = "smoke-token";
        wdeps.logs_dir = logs_dir.string();
        wdeps.feedback_output_dir = feedback_dir.string();
        wdeps.guid = "test-guid-aaaa-bbbb";
        wdeps.pid = 12345;
        wdeps.start_time_unix_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
        wdeps.session_client = client.get();
        wdeps.task_suggestions = task_suggestions;
        wdeps.memory = memory_runtime;
        wdeps.session_registry = expose_session_registry
            ? registry.get()
            : nullptr;
        wdeps.expert_registry = expert_registry.get();
        wdeps.hook_manager = hook_manager.get();
        wdeps.tools = &tools;
        wdeps.projects_dir = projects_dir.string();
        wdeps.workspace_registry = workspace_registry.get();
        wdeps.native_folder_picker_enabled = native_folder_picker_enabled;
        wdeps.native_folder_picker = std::move(native_folder_picker);
        wdeps.native_file_save_picker = native_save_file_picker;
        wdeps.native_save_file_picker = std::move(native_save_file_picker);
        wdeps.open_in_explorer = std::move(open_in_explorer);
        wdeps.remote_web_hosts = std::move(remote_web_hosts);
        wdeps.remote_web_computer_name = [] {
            return std::optional<std::string>("ACE-TEST-PC");
        };
        remote_web_proxy =
            std::make_unique<FakeRemoteWebProxyController>();
        if (bind_override.empty()) {
            wdeps.remote_web_proxy = remote_web_proxy.get();
        } else {
            wdeps.bind_override = std::move(bind_override);
            wdeps.publish_listener = [expected = port](int actual) { return actual == expected; };
        }
        if (run_update_command) {
            // 测试里的升级替身沿用四参数写法;回滚目标版本记进 update_rollback_targets。
            wdeps.run_update_command =
                [runner = std::move(run_update_command), targets = update_rollback_targets](
                    const acecode::AppConfig& config,
                    acecode::upgrade::UpgradeProgressCallback publish,
                    acecode::upgrade::UpgradeCancelCheck cancel_check,
                    std::string* error,
                    const std::string& rollback_version) {
                    {
                        std::lock_guard<std::mutex> lock(targets->mu);
                        targets->versions.push_back(rollback_version);
                    }
                    return runner(config, std::move(publish), std::move(cancel_check), error);
                };
        }
        wdeps.run_opencode_import = std::move(run_opencode_import);
        wdeps.skill_registry = attach_skill_registry ? &skill_registry : nullptr;
        wdeps.dangerous = dangerous;
        wdeps.loop_store = loop_store.get();
        wdeps.loop_scheduler = loop_scheduler.get();
        wdeps.desktop_managed = desktop_managed;
        if (enable_pty) {
            pty_registry = std::make_unique<acecode::PtySessionRegistry>(
#ifdef _WIN32
                acecode::PtyBackendKind::Pipe,
#else
                acecode::PtyBackendKind::PosixPty,
#endif
                cwd, "");
            wdeps.pty_registry = pty_registry.get();
        }

        {
            acecode::channels::core::HostServices channel_services;
            channel_services.conversation.sessions = client.get();
            channel_services.conversation.session_cwd = [this](const std::string& id) {
                auto entry = registry->acquire(id);
                return entry ? entry->cwd : std::string{};
            };
            channel_services.broadcast = [broadcast = channel_broadcast](const std::string& type,
                                                                         const json& payload) {
                if (*broadcast) (*broadcast)(type, payload);
            };
            channel_services.conversation.verbose.reload = [this] { return channel_verbose.load(); };
            channel_services.conversation.verbose.set = [this](bool verbose, std::string*) {
                if (channel_verbose_fails) return false;
                channel_verbose = verbose;
                return true;
            };
            channel_services.make_transport = [this](const std::string& platform,
                                                     const acecode::channels::core::PlatformConfig&,
                                                     acecode::channels::core::ChannelStore&) {
                auto transport = std::make_shared<acecode::channels::core::test::FakeTransport>(platform);
                std::lock_guard<std::mutex> lock(channel_mu);
                channel_transports.push_back(transport);
                return transport;
            };
            channel_services.validate_credentials = [](const std::string&, const json& credentials,
                                                       std::string* error) {
                if (credentials.value("token", std::string{}) == "bad:token") {
                    *error = "Token 无效";
                    return json(nullptr);
                }
                return credentials;
            };
            channel_host = std::make_unique<acecode::channels::core::ChannelHost>(
                tmp_dir / "channels", std::move(channel_services));
            wdeps.channel_host = channel_host.get();
        }
        server = std::make_unique<acecode::web::WebServer>(std::move(wdeps));
        *channel_broadcast = [srv = server.get()](const std::string& type, const json& payload) {
            srv->broadcast_local_event(type, payload);
        };
        server_thread = std::thread([this] { server->run(); });

        // 等 server 监听就绪 — 用 cpr 探活到 /api/health 通为止,最多 3s
        auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(50ms);
            auto r = cpr::Get(cpr::Url{"http://127.0.0.1:" + std::to_string(port) + "/api/health"},
                              cpr::Timeout{500});
            if (r.status_code == 200) return;
        }
        // 起不来的话后续测试会失败 — 不在这里 throw,让 GTest 给清晰报错
    }

    explicit WebServerFixture(
        NativeSavePickerTag,
        NativeSaveFilePicker native_save_file_picker,
        bool desktop_managed = false)
        : WebServerFixture(
              true,
              true,
              {},
              true,
              {},
              {},
              false,
              {},
              {},
              desktop_managed,
              std::move(native_save_file_picker)) {}

    explicit WebServerFixture(
        SideQuestionProviderTag,
        std::shared_ptr<acecode::LlmProvider> registry_provider)
        : WebServerFixture(
              true,
              false,
              {},
              true,
              {},
              {},
              false,
              {},
              {},
              false,
              {},
              std::move(registry_provider)) {}

    explicit WebServerFixture(NoSessionRegistryTag)
        : WebServerFixture(
              true,
              false,
              {},
              true,
              {},
              {},
              false,
              {},
              {},
              false,
              {},
              std::shared_ptr<acecode::LlmProvider>{},
              false) {}

    explicit WebServerFixture(
        ReasoningSyncTag, std::function<void(acecode::AppConfig&)> initialize)
        : WebServerFixture(true, false, {}, true, {}, {}, false, {}, {},
                           false, {}, {}, true, false, false, std::move(initialize)) {}

    explicit WebServerFixture(OpencodeImportTag,
        acecode::web::WebServerDeps::OpencodeImportRunner run_import)
        : WebServerFixture(true, false, {}, true, {}, {}, false, {}, {},
                           false, {}, {}, true, false, false, {}, std::move(run_import)) {}

    explicit WebServerFixture(TaskSuggestionsTag)
        : WebServerFixture(true, false, {}, true, {}, {}, false, {}, {},
                           false, {}, {}, true, true) {}

    explicit WebServerFixture(PtyTag)
        : WebServerFixture(true, false, {}, true, {}, {}, false, {}, {},
                           false, {}, {}, true, false, true) {}

    explicit WebServerFixture(
        std::function<std::vector<std::string>()> remote_web_hosts,
        bool dangerous = false)
        : WebServerFixture(
              true,
              false,
              {},
              true,
              {},
              {},
              dangerous,
              std::move(remote_web_hosts)) {}

    explicit WebServerFixture(SessionClientFactory session_client_factory)
        : WebServerFixture(
              true,
              false,
              {},
              true,
              {},
              {},
              false,
              {},
              std::move(session_client_factory)) {}

    struct DesktopManagedTag {};

    explicit WebServerFixture(DesktopManagedTag)
        : WebServerFixture(
              true,
              false,
              {},
              true,
              {},
              {},
              false,
              {},
              {},
              true) {}

    ~WebServerFixture() {
        if (channel_host) channel_host->stop();
        if (server) server->stop();
        if (server_thread.joinable()) server_thread.join();

        // Message endpoints enqueue AgentLoop work and may return before the
        // turn reaches its terminal persistence. Stop every session worker
        // while its project/checkpoint directories still exist; deleting the
        // fixture tree first races those terminal writes and can crash during
        // member destruction.
        *channel_broadcast = nullptr;
        server.reset();
        channel_host.reset();
        if (task_suggestions) task_suggestions->shutdown();
        task_suggestions.reset();
        loop_scheduler.reset();
        client.reset();
        registry.reset();
        loop_store.reset();
        hook_manager.reset();
        remote_web_proxy.reset();

        acecode::set_state_file_path_for_test("");
        std::error_code ec;
        std::filesystem::remove_all(project_dir, ec);
        std::filesystem::remove_all(tmp_dir, ec);
    }

    std::string url(const std::string& path) {
        return "http://127.0.0.1:" + std::to_string(port) + path;
    }
};

struct LocalUpdateServer {
    httplib::Server svr;
    int port = 0;
    std::thread th;

    explicit LocalUpdateServer(std::function<void(httplib::Server&)> setup) {
        setup(svr);
        port = svr.bind_to_any_port("127.0.0.1");
        th = std::thread([this] { svr.listen_after_bind(); });
        for (int i = 0; i < 50 && !svr.is_running(); ++i) {
            std::this_thread::sleep_for(10ms);
        }
    }

    ~LocalUpdateServer() {
        svr.stop();
        if (th.joinable()) th.join();
    }

    std::string base_url() const {
        return "http://127.0.0.1:" + std::to_string(port) + "/";
    }
};

std::string update_manifest_for(const std::string& version,
                                const std::string& target = {}) {
    const std::string package_target = target.empty()
        ? acecode::upgrade::manifest_target_for_platform(
              acecode::upgrade::current_target())
        : target;
    return R"({
      "schema_version": 1,
      "latest": ")" + version + R"(",
      "releases": [
        {
          "version": ")" + version + R"(",
          "published_at": "2026-07-20T08:00:00Z",
          "notes": "Desktop release tip.",
          "packages": [
          {"target": ")" + package_target + R"(", "file": "acecode.zip", "sha256": ")" + std::string(64, 'a') + R"("}
        ]}
      ]
    })";
}

struct CwdModelOverrideCleanup {
    std::string cwd;
    ~CwdModelOverrideCleanup() {
        if (!cwd.empty()) acecode::remove_cwd_model_override(cwd);
    }
};

struct RemoveTreeOnExit {
    std::filesystem::path path;
    ~RemoveTreeOnExit() {
        std::error_code ec;
        if (!path.empty()) std::filesystem::remove_all(path, ec);
    }
};

#ifdef _WIN32
constexpr const char* kHomeEnvName = "USERPROFILE";
#else
constexpr const char* kHomeEnvName = "HOME";
#endif

std::optional<std::string> get_env_value(const char* name) {
    const char* value = std::getenv(name);
    if (!value) return std::nullopt;
    return std::string(value);
}

void set_env_value(const char* name, const std::optional<std::string>& value) {
#ifdef _WIN32
    _putenv_s(name, value ? value->c_str() : "");
#else
    if (value) {
        setenv(name, value->c_str(), 1);
    } else {
        unsetenv(name);
    }
#endif
}

struct ScopedHomeOverride {
    std::optional<std::string> old_home;
    std::filesystem::path path;

    explicit ScopedHomeOverride(const std::filesystem::path& new_home)
        : old_home(get_env_value(kHomeEnvName)), path(new_home) {
        std::filesystem::create_directories(path);
        set_env_value(kHomeEnvName, path.string());
    }

    ~ScopedHomeOverride() {
        set_env_value(kHomeEnvName, old_home);
    }
};

struct ScopedEnvOverride {
    std::string name;
    std::optional<std::string> old_value;

    ScopedEnvOverride(const char* env_name, const std::optional<std::string>& value)
        : name(env_name), old_value(get_env_value(env_name)) {
        set_env_value(name.c_str(), value);
    }

    ~ScopedEnvOverride() {
        set_env_value(name.c_str(), old_value);
    }
};

struct EnvironmentRuntimeRestore {
    std::string path = acecode::environment::current_process_path();
    ~EnvironmentRuntimeRestore() {
        acecode::environment::set_process_path(path);
        acecode::environment::reset_toolchain_runtime_for_test();
        acecode::environment::terminal().reset_for_test();
        acecode::environment::reset_data_dir_write_gate_for_test();
        acecode::reset_data_dir_cache_for_test();
    }
};

TEST(SettingsEnvironmentSmoke, SavesToolDirectoriesAndRejectsInvalidDraftsAtomically) {
    EnvironmentRuntimeRestore restore;
    WebServerFixture fx;
    auto put = [&](const std::string& path, const json& body) {
        return cpr::Put(cpr::Url{fx.url(path)}, cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()});
    };
    auto good = put("/api/config/toolchains", {{"node", fx.cwd}});
    ASSERT_EQ(good.status_code, 200) << good.text;
    EXPECT_EQ(fx.cfg.toolchains.node, fx.cwd);
    const auto disk = read_text(fx.tmp_dir / "config.json");
    auto bad = put("/api/config/toolchains", {{"node", "missing-relative-dir"}, {"python", fx.cwd}});
    EXPECT_EQ(bad.status_code, 400);
    EXPECT_EQ(fx.cfg.toolchains.node, fx.cwd);
    EXPECT_TRUE(fx.cfg.toolchains.python.empty());
    EXPECT_EQ(read_text(fx.tmp_dir / "config.json"), disk);
    auto terminal = put("/api/console/config", {{"default_shell", "not-a-shell"}, {"shell_path", fx.cwd}});
    EXPECT_EQ(terminal.status_code, 400) << terminal.text;
    EXPECT_TRUE(fx.cfg.console.default_shell.empty());
    EXPECT_EQ(read_text(fx.tmp_dir / "config.json"), disk);
    auto picker = cpr::Post(cpr::Url{fx.url("/api/dialog/pick-folder")});
    EXPECT_EQ(picker.status_code, 501);
    auto file_picker = cpr::Post(cpr::Url{fx.url("/api/dialog/pick-file")});
    EXPECT_EQ(file_picker.status_code, 501);
}

TEST(SettingsEnvironmentSmoke, MigratesInTempProfileAndRequiresRestartBeforeFurtherWrites) {
    EnvironmentRuntimeRestore restore;
    RemoveTreeOnExit temp{std::filesystem::temp_directory_path() / ("ace-settings-http-" + std::to_string(std::random_device{}()))};
    ScopedHomeOverride home(temp.path / "home");
    acecode::reset_data_dir_cache_for_test();
    const auto source = acecode::path_from_utf8(acecode::get_acecode_dir());
    write_text(source / "config.json", "{}");
    write_text(source / "memory/MEMORY.md", "keep this memory");
    WebServerFixture fx;
    const auto target = temp.path / "moved";
    auto started = cpr::Post(cpr::Url{fx.url("/api/config/data-dir/migrate")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{json{{"target", acecode::path_to_utf8(target)}}.dump()});
    ASSERT_EQ(started.status_code, 202) << started.text;
    json progress;
    for (int i = 0; i < 150; ++i) {
        auto response = cpr::Get(cpr::Url{fx.url("/api/config/data-dir/migration")});
        ASSERT_EQ(response.status_code, 200) << response.text;
        progress = json::parse(response.text);
        if (progress["state"] != "running") break;
        std::this_thread::sleep_for(20ms);
    }
    ASSERT_EQ(progress["state"], "done") << progress;
    // 进度 JSON 带 skipped_files(Agent Browser profile 尽力复制跳过的文件数);
    // 这个数据目录里没有浏览器 profile,应为 0。前端据它决定是否提示需要重新登录。
    ASSERT_TRUE(progress.contains("skipped_files")) << progress;
    EXPECT_EQ(progress["skipped_files"].get<unsigned long long>(), 0u);
    EXPECT_EQ(read_text(target / "memory/MEMORY.md"), "keep this memory");
    EXPECT_TRUE(std::filesystem::exists(source / "memory/MEMORY.md"));
    auto blocked = cpr::Put(cpr::Url{fx.url("/api/config/toolchains")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"node":""})"});
    EXPECT_EQ(blocked.status_code, 409);
    auto before_restart = json::parse(cpr::Get(cpr::Url{fx.url("/api/config/data-dir")}).text);
    EXPECT_FALSE(before_restart["redirect_active"].get<bool>());
    auto premature_delete = cpr::Post(cpr::Url{fx.url("/api/config/data-dir/cleanup")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"action":"delete"})"});
    EXPECT_EQ(premature_delete.status_code, 409);
    EXPECT_TRUE(std::filesystem::exists(source / "memory/MEMORY.md"));
    acecode::reset_data_dir_cache_for_test();
    auto after_restart = json::parse(cpr::Get(cpr::Url{fx.url("/api/config/data-dir")}).text);
    EXPECT_TRUE(after_restart["redirect_active"].get<bool>());
    auto keep = cpr::Post(cpr::Url{fx.url("/api/config/data-dir/cleanup")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"action":"keep"})"});
    ASSERT_EQ(keep.status_code, 200) << keep.text;
    EXPECT_FALSE(json::parse(keep.text)["cleanup_pending"].get<bool>());
}

// 场景:某个会话的 worker 上挂着一个还没执行完的 control,此时发起数据目录迁移。
// 期望:409 SESSIONS_BUSY,并在 busy_sessions 里列出该会话 id。
TEST(SettingsEnvironmentSmoke, RefusesMigrationWhileWorkerControlIsPending) {
    EnvironmentRuntimeRestore restore;
    WebServerFixture fx;
    auto response = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(response.status_code, 201) << response.text;
    auto entry = fx.registry->acquire(json::parse(response.text).at("id").get<std::string>());
    ASSERT_TRUE(entry);
    std::mutex mu;
    std::condition_variable cv;
    bool released = false;
    entry->loop->enqueue_control([&] {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [&] { return released; });
        return true;
    });
    EXPECT_TRUE(fx.registry->any_busy());
    // busy_session_ids 与 any_busy 同一判定:挂着未执行完的 control 的会话要被列出来。
    const std::string sid = entry->id;
    EXPECT_EQ(fx.registry->busy_session_ids(), std::vector<std::string>{sid});
    auto migration = cpr::Post(cpr::Url{fx.url("/api/config/data-dir/migrate")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"target", (fx.tmp_dir / "moved").string()}}.dump()});
    EXPECT_EQ(migration.status_code, 409) << migration.text;
    // 409 响应附带 busy_sessions(附加字段,error / message 不变)。修复前只有一个
    // 「有会话在运行」,用户与日志都无从知道是哪个会话占着。
    const auto refused = json::parse(migration.text);
    EXPECT_EQ(refused.value("error", ""), "SESSIONS_BUSY");
    ASSERT_TRUE(refused.contains("busy_sessions")) << migration.text;
    EXPECT_EQ(refused["busy_sessions"].get<std::vector<std::string>>(), std::vector<std::string>{sid});
    { std::lock_guard<std::mutex> lock(mu); released = true; }
    cv.notify_all();
    // Join the callback before destroying its synchronization state.
    entry->loop->shutdown();
}

// 场景:请求体里带非法 UTF-8 字节。nlohmann 的 parse_error 会把读到的原始字节原样放进
// 「last read: '...'」,于是 BAD_JSON 的 message 本身就是非法 UTF-8。
// 期望:环境路由的 json_response 用 error_handler_t::replace 序列化,响应仍是 400 + 合法
// JSON,error=BAD_JSON,message 是合法 UTF-8(非法字节被换成 U+FFFD)。
// bug 表现:修复前 body.dump() 抛 type_error.316,被全局异常处理收成 500;迁移失败时
// GBK 的 OS 错误文本走的是同一条出口,/migration 与 /data-dir 因此每次轮询都 500。
// 字节选择:GBK 的「一」= D2 BB 恰好是合法 UTF-8(解码为 U+04BB),不能拿来当反例;
// 这里用 D2 后面紧跟引号(前导字节缺续字节)和单独的 FF(永远不是合法 UTF-8)。
TEST(SettingsEnvironmentSmoke, InvalidUtf8InErrorTextStillReturnsJson) {
    EnvironmentRuntimeRestore restore;
    WebServerFixture fx;
    const std::vector<std::string> bodies = {
        std::string("{\"target\":\"") + "\xD2" + "\"}",
        std::string("\xFF"),
    };
    for (const std::string route : {"/api/config/data-dir/migrate", "/api/config/toolchains"}) {
        for (const auto& body : bodies) {
            ASSERT_FALSE(acecode::is_valid_utf8(body));
            const auto response = route == "/api/config/toolchains"
                ? cpr::Put(cpr::Url{fx.url(route)}, cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body})
                : cpr::Post(cpr::Url{fx.url(route)}, cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body});
            EXPECT_EQ(response.status_code, 400) << route << " " << response.text;
            json parsed;
            ASSERT_NO_THROW(parsed = json::parse(response.text)) << route;
            EXPECT_EQ(parsed.value("error", ""), "BAD_JSON") << route;
            const auto message = parsed.value("message", "");
            EXPECT_FALSE(message.empty()) << route;
            EXPECT_TRUE(acecode::is_valid_utf8(message)) << route;
        }
    }
}

std::string lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string response_header(const cpr::Response& r, const std::string& name) {
    auto want = lower_ascii(name);
    for (const auto& [k, v] : r.header) {
        if (lower_ascii(k) == want) return v;
    }
    return {};
}

} // namespace

// 场景: /api/health 是无 token 探活路径,loopback 总是 200,返回 JSON 含
// guid/pid/port/version/cwd/uptime_seconds 这 6 个字段(spec 9.2)。
namespace {

// 嵌入资源表里第一个 Vite 产物 chunk(assets/<name>-<hash>.js);前端没构建时为空。
std::string first_embedded_hashed_chunk() {
    for (const auto& [name, asset] : acecode::web::embedded_asset_map()) {
        if (name.rfind("assets/", 0) == 0 && name.size() > 3 &&
            name.compare(name.size() - 3, 3, ".js") == 0) {
            return name;
        }
    }
    return {};
}

} // namespace

// 触发场景:浏览器第二次打开页面(Desktop 切工作区是整页导航)时带上次的 ETag 来问。
// 曾经 index.html 只回 no-cache 没有验证器,每次整页加载都全量重下 13 MB 的单文件
// 前端。期望行为:200 带强 ETag;If-None-Match 命中回 304 且无 body、仍带
// ETag / Cache-Control;gzip 与 identity 两种表示的 ETag 不同(各自对得上);
// 弱比较接受 W/ 前缀与列表;不认识的 ETag 照常 200;SPA 兜底与 / 同一份验证器。
TEST(WebServerHttp, StaticAssetsRevalidateWithEtag) {
    WebServerFixture fx;
    const cpr::Header identity{{"Accept-Encoding", "identity"}};
    auto first = cpr::Get(cpr::Url{fx.url("/")}, identity);
    ASSERT_EQ(first.status_code, 200);
    const std::string etag = first.header["ETag"];
    ASSERT_FALSE(etag.empty());
    EXPECT_EQ(etag.front(), '"');
    EXPECT_EQ(etag.back(), '"');
    EXPECT_EQ(first.header["Cache-Control"], "no-cache");
    EXPECT_FALSE(first.text.empty());

    auto revalidated = cpr::Get(cpr::Url{fx.url("/")},
                                cpr::Header{{"Accept-Encoding", "identity"},
                                            {"If-None-Match", etag}});
    EXPECT_EQ(revalidated.status_code, 304);
    EXPECT_TRUE(revalidated.text.empty());
    EXPECT_EQ(revalidated.header["ETag"], etag);
    EXPECT_EQ(revalidated.header["Cache-Control"], "no-cache");
    EXPECT_EQ(revalidated.header["Referrer-Policy"], "no-referrer");

    auto weak_list = cpr::Get(cpr::Url{fx.url("/")},
                              cpr::Header{{"Accept-Encoding", "identity"},
                                          {"If-None-Match", "\"stale\", W/" + etag}});
    EXPECT_EQ(weak_list.status_code, 304);

    auto stale = cpr::Get(cpr::Url{fx.url("/")},
                          cpr::Header{{"Accept-Encoding", "identity"},
                                      {"If-None-Match", "\"stale\""}});
    EXPECT_EQ(stale.status_code, 200);
    EXPECT_EQ(stale.text, first.text);

    auto gzipped = cpr::Get(cpr::Url{fx.url("/")},
                            cpr::Header{{"Accept-Encoding", "gzip"},
                                        {"If-None-Match", etag}});
    if (gzipped.header["Content-Encoding"] == "gzip") {
        // identity 的 ETag 对 gzip 表示不算命中,回 200 并给出 gzip 自己的 ETag。
        EXPECT_EQ(gzipped.status_code, 200);
        EXPECT_NE(gzipped.header["ETag"], etag);
        EXPECT_EQ(gzipped.header["Vary"], "Accept-Encoding");
        auto gz_again = cpr::Get(cpr::Url{fx.url("/")},
                                 cpr::Header{{"Accept-Encoding", "gzip"},
                                             {"If-None-Match", gzipped.header["ETag"]}});
        EXPECT_EQ(gz_again.status_code, 304);
        EXPECT_EQ(gz_again.header["Vary"], "Accept-Encoding");
    }

    auto spa = cpr::Get(cpr::Url{fx.url("/sessions/not-a-real-route")}, identity);
    EXPECT_EQ(spa.status_code, 200);
    EXPECT_EQ(spa.header["ETag"], etag);
    auto spa_cached = cpr::Get(cpr::Url{fx.url("/sessions/not-a-real-route")},
                               cpr::Header{{"Accept-Encoding", "identity"},
                                           {"If-None-Match", etag}});
    EXPECT_EQ(spa_cached.status_code, 304);
}

// 触发场景:前端拆成按内容哈希命名的 chunk(assets/<name>-<hash>.js)后,浏览器
// 第一次加载把它们存进缓存。期望行为:assets/ 下的文件回 immutable(一年内不再问),
// 名字固定的资源(图标)仍是 no-cache + ETag;旧的 ?v= 入口保持 immutable。
TEST(WebServerHttp, HashedAssetsAreImmutableWhileNamedAssetsRevalidate) {
    WebServerFixture fx;
    const cpr::Header identity{{"Accept-Encoding", "identity"}};
    auto icon = cpr::Get(cpr::Url{fx.url("/vs-icons/Copy.svg")}, identity);
    ASSERT_EQ(icon.status_code, 200);
    EXPECT_EQ(icon.header["Content-Type"], "image/svg+xml");
    EXPECT_EQ(icon.header["Cache-Control"], "no-cache");
    ASSERT_FALSE(icon.header["ETag"].empty());
    auto icon_cached = cpr::Get(cpr::Url{fx.url("/vs-icons/Copy.svg")},
                                cpr::Header{{"Accept-Encoding", "identity"},
                                            {"If-None-Match", icon.header["ETag"]}});
    EXPECT_EQ(icon_cached.status_code, 304);

    auto versioned = cpr::Get(cpr::Url{fx.url("/vs-icons/Copy.svg?v=fixture")}, identity);
    ASSERT_EQ(versioned.status_code, 200);
    EXPECT_EQ(versioned.header["Cache-Control"], "public, max-age=31536000, immutable");

    const std::string chunk = first_embedded_hashed_chunk();
    if (chunk.empty()) {
        GTEST_SKIP() << "embedded frontend has no assets/ chunk (web/dist not built)";
    }
    auto chunk_response = cpr::Get(cpr::Url{fx.url("/" + chunk)}, identity);
    ASSERT_EQ(chunk_response.status_code, 200) << chunk;
    EXPECT_EQ(chunk_response.header["Content-Type"], "application/javascript; charset=utf-8");
    EXPECT_EQ(chunk_response.header["Cache-Control"], "public, max-age=31536000, immutable");
    EXPECT_FALSE(chunk_response.header["ETag"].empty());
    EXPECT_FALSE(chunk_response.text.empty());
}

// 触发场景:前端拆成多个文件后,浏览器在同一条 keep-alive 连接上连续请求
// index.html、/assets/ 下的 chunk、图标、/api/health,再回到 index.html。
// Crow 1.3.2 的 catchall 路由曾污染同一连接上的下一个请求(第二个响应
// Content-Length:0、丢 Content-Type),这正是前端此前整包 inline 进 index.html
// 的原因;静态路由改成按层数显式注册后这条链路必须一直通。
// 期望行为:同一连接上每个响应都带正确 Content-Type 与完整 body,顺序无关。
TEST(WebServerHttp, StaticAssetsKeepAliveConnectionServesEverySequentialResponse) {
    WebServerFixture fx;
    httplib::Client client("127.0.0.1", fx.port);
    client.set_keep_alive(true);
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(10, 0);
    const httplib::Headers identity{{"Accept-Encoding", "identity"}};

    auto index = client.Get("/", identity);
    ASSERT_TRUE(index) << httplib::to_string(index.error());
    EXPECT_EQ(index->status, 200);
    EXPECT_EQ(index->get_header_value("Content-Type"), "text/html; charset=utf-8");
    ASSERT_FALSE(index->body.empty());

    const std::string chunk = first_embedded_hashed_chunk();
    if (!chunk.empty()) {
        auto chunk_response = client.Get("/" + chunk, identity);
        ASSERT_TRUE(chunk_response) << httplib::to_string(chunk_response.error());
        EXPECT_EQ(chunk_response->status, 200) << chunk;
        EXPECT_EQ(chunk_response->get_header_value("Content-Type"),
                  "application/javascript; charset=utf-8");
        EXPECT_FALSE(chunk_response->body.empty());
    }

    auto icon = client.Get("/vs-icons/Copy.svg", identity);
    ASSERT_TRUE(icon) << httplib::to_string(icon.error());
    EXPECT_EQ(icon->status, 200);
    EXPECT_EQ(icon->get_header_value("Content-Type"), "image/svg+xml");
    EXPECT_FALSE(icon->body.empty());

    auto health = client.Get("/api/health", identity);
    ASSERT_TRUE(health) << httplib::to_string(health.error());
    EXPECT_EQ(health->status, 200);
    EXPECT_NE(health->get_header_value("Content-Type").find("application/json"), std::string::npos);
    EXPECT_TRUE(json::parse(health->body).contains("guid"));

    auto deep_fallback = client.Get("/a/b/c/d/e/deep-spa-route", identity);
    ASSERT_TRUE(deep_fallback) << httplib::to_string(deep_fallback.error());
    EXPECT_EQ(deep_fallback->status, 200);
    EXPECT_EQ(deep_fallback->get_header_value("Content-Type"), "text/html; charset=utf-8");
    EXPECT_EQ(deep_fallback->body, index->body);

    auto again = client.Get("/", identity);
    ASSERT_TRUE(again) << httplib::to_string(again.error());
    EXPECT_EQ(again->status, 200);
    EXPECT_EQ(again->get_header_value("Content-Type"), "text/html; charset=utf-8");
    EXPECT_EQ(again->body, index->body);

    auto health_again = client.Get("/api/health", identity);
    ASSERT_TRUE(health_again) << httplib::to_string(health_again.error());
    EXPECT_EQ(health_again->status, 200);
    EXPECT_NE(health_again->get_header_value("Content-Type").find("application/json"),
              std::string::npos);
    EXPECT_TRUE(json::parse(health_again->body).contains("guid"));
}

TEST(WebServerHttp, HealthEndpointReturnsBasicMetadata) {
    WebServerFixture fx;
    auto r = cpr::Get(cpr::Url{fx.url("/api/health")});
    ASSERT_EQ(r.status_code, 200);
    auto j = json::parse(r.text);
    EXPECT_TRUE(j.contains("guid"));
    EXPECT_TRUE(j.contains("pid"));
    EXPECT_TRUE(j.contains("port"));
    EXPECT_TRUE(j.contains("version"));
    EXPECT_TRUE(j.contains("cwd"));
    EXPECT_TRUE(j.contains("uptime_seconds"));
    EXPECT_EQ(j["guid"], "test-guid-aaaa-bbbb");
    EXPECT_EQ(j["pid"], 12345);
    EXPECT_EQ(j["port"], fx.port);
    EXPECT_EQ(j["desktop_managed"], false);
    EXPECT_EQ(j["desktop_protocol_version"], 0);

    // desktop.notifications 默认五个 bool 全 true,health 透传给前端做抑制规则判定。
    // 见 openspec/changes/add-windows-wintoast-completion-notifications。
    ASSERT_TRUE(j.contains("notifications"));
    ASSERT_TRUE(j["notifications"].is_object());
    EXPECT_EQ(j["notifications"]["enabled"], true);
    EXPECT_EQ(j["notifications"]["on_permission"], true);
    EXPECT_EQ(j["notifications"]["on_question"], true);
    EXPECT_EQ(j["notifications"]["on_completion"], true);
    EXPECT_EQ(j["notifications"]["suppress_when_focused"], true);

    ASSERT_TRUE(j.contains("features"));
    ASSERT_TRUE(j["features"].contains("completed_turn_self_heal"));
    EXPECT_EQ(j["features"]["completed_turn_self_heal"]["enabled"], true);
}

TEST(WebServerHttp, PtyOwnerProtocolFiltersAndTransfersWithoutRestart) {
    WebServerFixture fx(WebServerFixture::PtyTag{});
    const auto post = [&](const std::string& route, const json& body) {
        return cpr::Post(cpr::Url{fx.url(route)},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{body.dump()}, cpr::Timeout{10000});
    };
    auto created = post("/api/pty", {{"owner_id", "draft:http"}, {"title", "HTTP draft"}});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto original = json::parse(created.text);
    EXPECT_EQ(original.at("owner_id"), "draft:http");
    auto other = cpr::Get(cpr::Url{fx.url("/api/pty?owner_id=session%3Aother")});
    ASSERT_EQ(other.status_code, 200);
    EXPECT_TRUE(json::parse(other.text).at("sessions").empty());
    auto moved = post("/api/pty/transfer-owner", {{"from_owner", "draft:http"}, {"to_owner", "session:http"}});
    ASSERT_EQ(moved.status_code, 204) << moved.text;
    auto own = cpr::Get(cpr::Url{fx.url("/api/pty?owner_id=session%3Ahttp")});
    ASSERT_EQ(own.status_code, 200) << own.text;
    const auto sessions = json::parse(own.text).at("sessions");
    ASSERT_EQ(sessions.size(), 1u);
    EXPECT_EQ(sessions[0].at("pid"), original.at("pid"));
    EXPECT_EQ(sessions[0].at("id"), original.at("id"));
    auto late = post("/api/pty", {{"owner_id", "draft:http"}});
    ASSERT_EQ(late.status_code, 201) << late.text;
    EXPECT_EQ(json::parse(late.text).at("owner_id"), "session:http");
    EXPECT_EQ(post("/api/pty/transfer-owner", {{"from_owner", "session:http"}, {"to_owner", "session:other"}}).status_code, 409);
    EXPECT_EQ(post("/api/pty/transfer-owner", json::object()).status_code, 400);
}

TEST(WebServerHttp, DesktopMultiInstancePersistsAndReadsOtherInstancesChanges) {
    WebServerFixture fx;
    const std::string route = "/api/config/desktop-multi-instance";
    auto get = [&] { return cpr::Get(cpr::Url{fx.url(route)}); };
    auto put = [&](bool enabled) {
        return cpr::Put(cpr::Url{fx.url(route)},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"enabled", enabled}}.dump()});
    };
    auto initial = get();
    ASSERT_EQ(initial.status_code, 200) << initial.text;
    EXPECT_EQ(json::parse(initial.text)["enabled"], false);
    EXPECT_EQ(response_header(initial, "Cache-Control"), "no-store");
    auto enabled = put(true);
    ASSERT_EQ(enabled.status_code, 200) << enabled.text;
    EXPECT_TRUE(fx.cfg.desktop.allow_multiple_instances);
    const auto config_path = (fx.tmp_dir / "config.json").string();
    auto from_other_instance = acecode::load_config_from_path(config_path, false);
    EXPECT_TRUE(from_other_instance.desktop.allow_multiple_instances);
    from_other_instance.desktop.allow_multiple_instances = false;
    from_other_instance.web_ui.font_size = "large";
    acecode::save_config(from_other_instance, config_path);
    auto refreshed = get();
    ASSERT_EQ(refreshed.status_code, 200) << refreshed.text;
    EXPECT_EQ(json::parse(refreshed.text)["enabled"], false);
    EXPECT_FALSE(fx.cfg.desktop.allow_multiple_instances);
    ASSERT_EQ(put(true).status_code, 200);
    EXPECT_EQ(acecode::load_config_from_path(config_path, false).web_ui.font_size, "large");
    ASSERT_EQ(put(false).status_code, 200);
    EXPECT_FALSE(acecode::load_config_from_path(config_path, false)
                     .desktop.allow_multiple_instances);
}

TEST(WebServerHttp, DesktopMultiInstanceRejectsUnauthorizedAndInvalidRequests) {
    WebServerFixture fx;
    const std::string route = "/api/config/desktop-multi-instance";
    const cpr::Header denied{{"Origin", "http://localhost:5173"}};
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url(route)}, denied).status_code, 401);
    EXPECT_EQ(cpr::Put(cpr::Url{fx.url(route)}, denied,
        cpr::Body{R"({"enabled":true})"}).status_code, 401);
    for (const auto* body : {"{", "{}", "null", R"({"enabled":"true"})",
                             R"({"enabled":1})"}) {
        auto result = cpr::Put(cpr::Url{fx.url(route)},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body});
        EXPECT_EQ(result.status_code, 400) << result.text;
        EXPECT_FALSE(fx.cfg.desktop.allow_multiple_instances);
    }
}

TEST(WebServerHttp, DesktopMultiInstancePersistenceFailureKeepsPreviousValue) {
    WebServerFixture fx;
    std::filesystem::create_directory(fx.tmp_dir / "config.json");
    auto result = cpr::Put(cpr::Url{fx.url("/api/config/desktop-multi-instance")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"enabled":true})"});
    EXPECT_EQ(result.status_code, 500) << result.text;
    EXPECT_EQ(json::parse(result.text)["error"], "CONFIG_FAILED");
    EXPECT_FALSE(fx.cfg.desktop.allow_multiple_instances);
}

TEST(WebServerHttp, DesktopNotificationSettingDefaultsOnAndPersistsChanges) {
    WebServerFixture fx;

    auto initial = cpr::Get(
        cpr::Url{fx.url("/api/config/desktop-notifications")});
    ASSERT_EQ(initial.status_code, 200) << initial.text;
    auto initial_json = json::parse(initial.text);
    EXPECT_EQ(initial_json["enabled"], true);
    EXPECT_EQ(initial_json["on_permission"], true);
    EXPECT_EQ(initial_json["on_question"], true);
    EXPECT_EQ(initial_json["on_completion"], true);

    auto put = cpr::Put(
        cpr::Url{fx.url("/api/config/desktop-notifications")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"enabled":false})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    auto body = json::parse(put.text);
    EXPECT_EQ(body["enabled"], false);
    EXPECT_FALSE(fx.cfg.desktop.notifications.enabled);

    auto health = cpr::Get(cpr::Url{fx.url("/api/health")});
    ASSERT_EQ(health.status_code, 200) << health.text;
    EXPECT_EQ(json::parse(health.text)["notifications"]["enabled"], false);

    std::ifstream ifs(fx.tmp_dir / "config.json");
    ASSERT_TRUE(ifs.is_open());
    auto saved = json::parse(ifs);
    EXPECT_EQ(saved["desktop"]["notifications"]["enabled"], false);
    EXPECT_FALSE(saved["desktop"]["notifications"].contains("on_permission"));
}

TEST(WebServerHttp, DesktopNotificationSettingRejectsInvalidPayload) {
    WebServerFixture fx;
    auto put = cpr::Put(
        cpr::Url{fx.url("/api/config/desktop-notifications")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"enabled":"yes"})"});
    ASSERT_EQ(put.status_code, 400) << put.text;
    EXPECT_EQ(json::parse(put.text)["error"], "BAD_REQUEST");
    EXPECT_TRUE(fx.cfg.desktop.notifications.enabled);
}

TEST(WebServerHttp, ExplicitLoopbackBindPreventsWildcardProxyChanges) {
    WebServerFixture fx(true, false, {}, true, {}, {}, false, {}, {}, false, {},
                        {}, true, false, false, {}, {}, "127.0.0.1");
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        fx.cfg.web.remote_enabled = true;
    }
    const cpr::Url endpoint{fx.url("/api/config/remote-web")};
    const auto state = cpr::Get(endpoint);
    ASSERT_EQ(state.status_code, 200);
    const auto body = json::parse(state.text);
    EXPECT_EQ(body["daemon_bind"], "127.0.0.1");
    EXPECT_EQ(body["daemon_port"], fx.port);
    EXPECT_FALSE(body["effective_enabled"].get<bool>());
    EXPECT_EQ(body["proxy_state"], "stopped");
    EXPECT_TRUE(body["connections"].empty());
    const auto change = cpr::Put(endpoint, cpr::Header{{"Content-Type", "application/json"}},
                                 cpr::Body{R"({"enabled":true})"});
    EXPECT_EQ(change.status_code, 409);
    EXPECT_EQ(json::parse(change.text)["error"], "DAEMON_BIND_OVERRIDE");
    EXPECT_EQ(fx.remote_web_proxy->start_calls, 0);
}

TEST(WebServerHttp, RemoteWebModeControlsProxyAndKeepsDaemonListenerAlive) {
    WebServerFixture fx(
        std::function<std::vector<std::string>()>([] {
            return std::vector<std::string>{
                "192.168.50.20",
                "192.168.50.20",
                "127.0.0.1",
            };
        }));

    auto initial = cpr::Get(
        cpr::Url{fx.url("/api/config/remote-web")});
    ASSERT_EQ(initial.status_code, 200) << initial.text;
    EXPECT_EQ(response_header(initial, "Cache-Control"), "no-store");
    auto initial_json = json::parse(initial.text);
    EXPECT_FALSE(initial_json["enabled"].get<bool>());
    EXPECT_FALSE(initial_json["effective_enabled"].get<bool>());
    EXPECT_FALSE(initial_json["applying"].get<bool>());
    EXPECT_EQ(initial_json["daemon_bind"], "127.0.0.1");
    EXPECT_EQ(initial_json["daemon_port"], fx.port);
    EXPECT_EQ(initial_json["proxy_state"], "stopped");
    EXPECT_TRUE(initial_json["connections"].empty());

    auto enabled = cpr::Put(
        cpr::Url{fx.url("/api/config/remote-web")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"enabled":true})"});
    ASSERT_EQ(enabled.status_code, 200) << enabled.text;
    EXPECT_EQ(response_header(enabled, "Cache-Control"), "no-store");
    auto enabled_json = json::parse(enabled.text);
    EXPECT_TRUE(enabled_json["enabled"].get<bool>());
    EXPECT_TRUE(enabled_json["effective_enabled"].get<bool>());
    EXPECT_FALSE(enabled_json["applying"].get<bool>());
    EXPECT_EQ(enabled_json["configured_bind"], "127.0.0.1");
    EXPECT_EQ(enabled_json["daemon_bind"], "127.0.0.1");
    EXPECT_EQ(enabled_json["daemon_port"], fx.port);
    EXPECT_EQ(enabled_json["effective_bind"], "0.0.0.0");
    EXPECT_EQ(enabled_json["proxy_state"], "running");
    EXPECT_EQ(enabled_json["proxy_pid"], 4242);
    const int proxy_port = fx.port < 65535 ? fx.port + 1 : fx.port - 1;
    EXPECT_EQ(enabled_json["port"], proxy_port);
    ASSERT_EQ(enabled_json["connections"].size(), 2u);
    EXPECT_EQ(enabled_json["connections"][0]["host"], "ACE-TEST-PC");
    EXPECT_EQ(enabled_json["connections"][0]["kind"], "computer_name");
    EXPECT_EQ(
        enabled_json["connections"][0]["url"],
        "http://ACE-TEST-PC:" + std::to_string(proxy_port) +
            "/?token=smoke-token");
    EXPECT_EQ(enabled_json["connections"][1]["host"], "192.168.50.20");
    EXPECT_EQ(enabled_json["connections"][1]["kind"], "network_address");
    EXPECT_EQ(
        enabled_json["connections"][1]["url"],
        "http://192.168.50.20:" + std::to_string(proxy_port) +
            "/?token=smoke-token");

    auto health = cpr::Get(cpr::Url{fx.url("/api/health")});
    ASSERT_EQ(health.status_code, 200) << health.text;
    EXPECT_EQ(json::parse(health.text)["guid"], "test-guid-aaaa-bbbb");

    const auto persisted = acecode::load_config_from_path(
        (fx.tmp_dir / "config.json").string());
    EXPECT_EQ(persisted.web.bind, "127.0.0.1");
    EXPECT_TRUE(persisted.web.remote_enabled);

    auto disabled = cpr::Put(
        cpr::Url{fx.url("/api/config/remote-web")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"enabled":false})"});
    ASSERT_EQ(disabled.status_code, 200) << disabled.text;
    const auto disabled_json = json::parse(disabled.text);
    EXPECT_FALSE(disabled_json["enabled"].get<bool>());
    EXPECT_FALSE(disabled_json["effective_enabled"].get<bool>());
    EXPECT_EQ(disabled_json["daemon_port"], fx.port);
    EXPECT_EQ(disabled_json["proxy_state"], "stopped");
    EXPECT_EQ(fx.remote_web_proxy->start_calls, 1);
    EXPECT_EQ(fx.remote_web_proxy->stop_calls, 1);
    EXPECT_EQ(fx.cfg.web.bind, "127.0.0.1");

    auto health_after_disable = cpr::Get(cpr::Url{fx.url("/api/health")});
    ASSERT_EQ(health_after_disable.status_code, 200)
        << health_after_disable.text;
}

TEST(WebServerHttp, RealProxyRequiresTokenAndForwardsAuthenticatedHealth) {
    WebServerFixture fx;
    acecode::web::RemoteWebTcpProxy proxy;
    std::string proxy_error;
    ASSERT_TRUE(proxy.start(0, fx.port, &proxy_error)) << proxy_error;
    const int proxy_port = proxy.port();
    std::thread proxy_thread([&] { proxy.run(); });

    // 分享监听可在远程 Web 关闭时继续存在,但完整 daemon token 只有
    // 开启远程 Web 后才可经代理访问管理接口,再次关闭后必须立即失效。
    const auto disabled = cpr::Get(cpr::Url{
        "http://127.0.0.1:" + std::to_string(proxy_port) +
        "/api/health?token=smoke-token"});
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        fx.cfg.web.remote_enabled = true;
    }
    const auto unauthenticated = cpr::Get(cpr::Url{
        "http://127.0.0.1:" + std::to_string(proxy_port) + "/api/health"});
    const auto authenticated = cpr::Get(cpr::Url{
        "http://127.0.0.1:" + std::to_string(proxy_port) +
        "/api/health?token=smoke-token"});
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        fx.cfg.web.remote_enabled = false;
    }
    const auto disabled_again = cpr::Get(cpr::Url{
        "http://127.0.0.1:" + std::to_string(proxy_port) +
        "/api/health?token=smoke-token"});

    proxy.stop();
    if (proxy_thread.joinable()) proxy_thread.join();
    EXPECT_EQ(disabled.status_code, 401) << disabled.text;
    EXPECT_EQ(disabled_again.status_code, 401) << disabled_again.text;
    EXPECT_EQ(unauthenticated.status_code, 401) << unauthenticated.text;
    ASSERT_EQ(authenticated.status_code, 200) << authenticated.text;
    EXPECT_EQ(json::parse(authenticated.text)["guid"], "test-guid-aaaa-bbbb");
}

TEST(WebServerHttp, RemoteWebModeRepeatedTogglesPreserveRuntimePortOverride) {
    WebServerFixture fx(
        std::function<std::vector<std::string>()>([] {
            return std::vector<std::string>{"192.168.50.20"};
        }));

    // Desktop starts the daemon with a per-run port override while config.json
    // can still contain the previous run's port. A proxy-only mutation must
    // not move the local listener back to that persisted port.
    acecode::AppConfig persisted = fx.cfg;
    persisted.web.port = 65530;
    acecode::save_config(
        persisted,
        (fx.tmp_dir / "config.json").string());

    const std::array<bool, 6> modes{
        true,
        false,
        true,
        false,
        true,
        false,
    };
    for (const bool enabled : modes) {
        auto mutation = cpr::Put(
            cpr::Url{fx.url("/api/config/remote-web")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{enabled
                ? R"({"enabled":true})"
                : R"({"enabled":false})"});
        ASSERT_EQ(mutation.status_code, 200) << mutation.text;
        EXPECT_EQ(
            json::parse(mutation.text)["configured_enabled"],
            enabled);

        const auto state = json::parse(mutation.text);
        EXPECT_EQ(state["effective_enabled"], enabled);
        EXPECT_EQ(state["daemon_port"], fx.port);
        EXPECT_EQ(
            state["port"],
            enabled ? (fx.port < 65535 ? fx.port + 1 : fx.port - 1) : 0);

        auto health = cpr::Get(cpr::Url{fx.url("/api/health")});
        ASSERT_EQ(health.status_code, 200) << health.text;
        EXPECT_EQ(json::parse(health.text)["port"], fx.port);
        EXPECT_EQ(fx.cfg.web.port, fx.port);
    }

    const auto saved = acecode::load_config_from_path(
        (fx.tmp_dir / "config.json").string());
    EXPECT_EQ(saved.web.port, 65530);
    EXPECT_EQ(saved.web.bind, "127.0.0.1");
    EXPECT_FALSE(saved.web.remote_enabled);
}

TEST(WebServerHttp, RemoteWebProxyStartFailureDoesNotPersistOrRebindDaemon) {
    WebServerFixture fx;
    fx.remote_web_proxy->fail_start = true;

    auto response = cpr::Put(
        cpr::Url{fx.url("/api/config/remote-web")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"enabled":true})"});
    ASSERT_EQ(response.status_code, 502) << response.text;
    EXPECT_EQ(
        json::parse(response.text)["error"],
        "REMOTE_WEB_PROXY_START_FAILED");
    EXPECT_FALSE(fx.cfg.web.remote_enabled);
    EXPECT_EQ(fx.cfg.web.bind, "127.0.0.1");
    EXPECT_FALSE(std::filesystem::exists(fx.tmp_dir / "config.json"));

    auto health = cpr::Get(cpr::Url{fx.url("/api/health")});
    ASSERT_EQ(health.status_code, 200) << health.text;
}

TEST(WebServerHttp, ConfiguredButFailedProxyReportsSplitRuntimeState) {
    WebServerFixture fx;
    fx.remote_web_proxy->fail_start = true;
    const auto proxy = fx.remote_web_proxy->start(0, fx.port);
    ASSERT_FALSE(proxy.running);
    fx.server->with_app_config_lock([&] {
        fx.cfg.web.remote_enabled = true;
    });

    auto response = cpr::Get(
        cpr::Url{fx.url("/api/config/remote-web")});
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto state = json::parse(response.text);
    EXPECT_TRUE(state["configured_enabled"].get<bool>());
    EXPECT_FALSE(state["effective_enabled"].get<bool>());
    EXPECT_EQ(state["proxy_state"], "failed");
    EXPECT_EQ(state["error"], "test proxy bind failed");
    EXPECT_TRUE(state["connections"].empty());
}

TEST(WebServerHttp, RemoteWebModeRejectsDangerousModeWithoutPersisting) {
    WebServerFixture fx(
        std::function<std::vector<std::string>()>([] {
            return std::vector<std::string>{"192.168.50.20"};
        }),
        true);

    auto response = cpr::Put(
        cpr::Url{fx.url("/api/config/remote-web")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"enabled":true})"});
    ASSERT_EQ(response.status_code, 409) << response.text;
    EXPECT_EQ(
        json::parse(response.text)["error"],
        "DANGEROUS_MODE_REMOTE_WEB_FORBIDDEN");
    EXPECT_EQ(fx.cfg.web.bind, "127.0.0.1");
    EXPECT_FALSE(fx.cfg.web.remote_enabled);
    EXPECT_EQ(fx.remote_web_proxy->start_calls, 0);
    EXPECT_FALSE(std::filesystem::exists(fx.tmp_dir / "config.json"));
}

TEST(WebServerHttp, StaticDocumentPreventsTokenReferrerPropagation) {
    WebServerFixture fx;
    auto response = cpr::Get(cpr::Url{fx.url("/?token=smoke-token")});
    ASSERT_EQ(response.status_code, 200);
    EXPECT_EQ(
        response_header(response, "Referrer-Policy"),
        "no-referrer");
}

TEST(WebServerHttp, UiLocaleDefaultsChineseAndPersistsCanonicalPreference) {
    WebServerFixture fx;

    auto initial = cpr::Get(cpr::Url{fx.url("/api/config/ui-locale")});
    ASSERT_EQ(initial.status_code, 200) << initial.text;
    EXPECT_EQ(json::parse(initial.text)["locale"], "zh-CN");

    auto put = cpr::Put(
        cpr::Url{fx.url("/api/config/ui-locale")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"locale":"en-US"})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    EXPECT_EQ(json::parse(put.text)["locale"], "en-US");
    EXPECT_EQ(fx.cfg.ui.locale, "en-US");

    std::ifstream input(fx.tmp_dir / "config.json");
    ASSERT_TRUE(input.is_open());
    EXPECT_EQ(json::parse(input)["ui"]["locale"], "en-US");
}

TEST(WebServerHttp, UiLocaleRejectsInvalidPayloadWithoutMutation) {
    WebServerFixture fx;
    auto invalid_value = cpr::Put(
        cpr::Url{fx.url("/api/config/ui-locale")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"locale":"fr-FR"})"});
    ASSERT_EQ(invalid_value.status_code, 400) << invalid_value.text;
    EXPECT_EQ(json::parse(invalid_value.text)["error"], "INVALID_UI_LOCALE");
    EXPECT_EQ(fx.cfg.ui.locale, "zh-CN");

    auto invalid_shape = cpr::Put(
        cpr::Url{fx.url("/api/config/ui-locale")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"locale":true})"});
    ASSERT_EQ(invalid_shape.status_code, 400) << invalid_shape.text;
    EXPECT_EQ(json::parse(invalid_shape.text)["error"], "BAD_REQUEST");
    EXPECT_EQ(fx.cfg.ui.locale, "zh-CN");
}

TEST(WebServerHttp, LoopManualRunRequiresAuthAndUsesScheduler) {
    WebServerFixture fx;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    acecode::loop::LoopDefinition definition;
    definition.name = "Run now";
    definition.prompt = "Test manual launch";
    // Deliberately unavailable: accepted execution fails locally without network IO.
    definition.model_name = "missing-manual-test-model";
    definition.enabled = true;
    definition.schedule.kind = acecode::loop::ScheduleKind::Once;
    definition.schedule.once_at_ms = now + 60'000;
    auto created = fx.loop_store->create_loop(definition, now);
    ASSERT_TRUE(created);
    const auto route = "/api/loops/" + created->id + "/run";
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url(route)},
        cpr::Header{{"Origin", "http://localhost:5173"}}).status_code, 401);
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url(route)}).status_code, 503);
    ASSERT_TRUE(fx.loop_scheduler->start());
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url("/api/loops/missing/run")}).status_code, 404);
    auto active = fx.loop_store->claim_now(created->id, now, "test-owner");
    ASSERT_TRUE(active.run);
    auto accepted = cpr::Post(cpr::Url{fx.url(route)});
    ASSERT_EQ(accepted.status_code, 202) << accepted.text;
    EXPECT_EQ(json::parse(accepted.text)["loop_id"], created->id);
    const auto run_id = json::parse(accepted.text)["id"].get<std::string>();
    EXPECT_NE(run_id, active.run->id);
    ASSERT_TRUE(fx.loop_store->interrupt_owner_runs("test-owner", now));
    bool model_failed = false;
    for (int i = 0; i < 100 && !model_failed; ++i) {
        for (const auto& run : fx.loop_store->list_runs(created->id)) {
            if (run.id == run_id) model_failed = run.reason == "model_unavailable";
        }
        if (!model_failed) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(model_failed);
    fx.loop_scheduler->stop();
    EXPECT_EQ(fx.loop_store->list_runs(created->id).size(), 2u);
    EXPECT_TRUE(fx.loop_store->get_loop(created->id)->enabled);
    EXPECT_EQ(fx.loop_store->get_loop(created->id)->next_run_at_ms, created->next_run_at_ms);
}

TEST(WebServerHttp, LoopCrudEnableSameTimeAndRunHistory) {
    WebServerFixture fx;
    const auto workspace = fx.workspace_registry->list().front();
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    auto body_for = [&](const std::string& name, bool with_workspace) {
        json body{
            {"name", name},
            {"prompt", "Inspect the code and report actionable issues."},
            {"model_name", "fixture-copilot"},
            {"permission_mode", "yolo"},
            {"schedule", {
                {"kind", "interval"},
                {"interval_value", 2},
                {"interval_unit", "hours"},
                {"anchor_ms", now + 3600000},
            }},
        };
        if (with_workspace) {
            body["workspace_hash"] = workspace.hash;
            body["workspace_cwd"] = workspace.cwd;
        }
        return body;
    };

    auto create = cpr::Post(cpr::Url{fx.url("/api/loops")},
                            cpr::Body{body_for("Review code", true).dump()},
                            cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(create.status_code, 201) << create.text;
    auto created = json::parse(create.text);
    ASSERT_TRUE(created.contains("id"));
    EXPECT_FALSE(created.contains("schedule_expr"));
    const std::string id = created["id"].get<std::string>();

    auto list = cpr::Get(cpr::Url{fx.url("/api/loops")});
    ASSERT_EQ(list.status_code, 200);
    auto listed = json::parse(list.text)["loops"];
    ASSERT_EQ(listed.size(), 1);
    EXPECT_TRUE(listed[0]["latest_run"].is_null());

    acecode::loop::StoreError claim_error;
    auto claimed = fx.loop_store->claim_due(now + 3 * 60 * 60 * 1000,
                                             "web-list-owner", &claim_error);
    ASSERT_TRUE(claim_error.code.empty()) << claim_error.message;
    ASSERT_EQ(claimed.disposition, acecode::loop::ClaimDisposition::Claimed);
    ASSERT_TRUE(claimed.loop.has_value());
    ASSERT_TRUE(claimed.run.has_value());
    EXPECT_EQ(claimed.loop->id, id);

    list = cpr::Get(cpr::Url{fx.url("/api/loops")});
    ASSERT_EQ(list.status_code, 200);
    listed = json::parse(list.text)["loops"];
    ASSERT_EQ(listed.size(), 1);
    ASSERT_TRUE(listed[0]["latest_run"].is_object());
    EXPECT_EQ(listed[0]["latest_run"]["status"], "running");
    EXPECT_EQ(listed[0]["latest_run"]["loop_id"], id);

    auto get = cpr::Get(cpr::Url{fx.url("/api/loops/" + id)});
    ASSERT_EQ(get.status_code, 200);
    EXPECT_EQ(json::parse(get.text)["name"], "Review code");

    // 同一工作区、同样时间的第二个任务直接创建成功:同一工作区的任务可以同时运行,
    // 以前这里是 409 SCHEDULE_CONFLICT。
    auto same_time = cpr::Post(cpr::Url{fx.url("/api/loops")},
                               cpr::Body{body_for("Same time review", true).dump()},
                               cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(same_time.status_code, 201) << same_time.text;

    auto no_workspace = cpr::Post(cpr::Url{fx.url("/api/loops")},
                                  cpr::Body{body_for("Independent review", false).dump()},
                                  cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(no_workspace.status_code, 201) << no_workspace.text;

    auto disable = cpr::Put(cpr::Url{fx.url("/api/loops/" + id + "/enabled")},
                            cpr::Body{R"({"enabled":false})"},
                            cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(disable.status_code, 200) << disable.text;
    EXPECT_FALSE(json::parse(disable.text)["enabled"].get<bool>());

    auto runs = cpr::Get(cpr::Url{fx.url("/api/loops/" + id + "/runs")});
    ASSERT_EQ(runs.status_code, 200);
    ASSERT_EQ(json::parse(runs.text)["runs"].size(), 1);
    EXPECT_EQ(json::parse(runs.text)["runs"][0]["status"], "running");

    auto updated_body = body_for("Updated review", true);
    updated_body["enabled"] = false;
    auto update = cpr::Put(cpr::Url{fx.url("/api/loops/" + id)},
                           cpr::Body{updated_body.dump()},
                           cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(update.status_code, 200) << update.text;
    EXPECT_EQ(json::parse(update.text)["name"], "Updated review");

    auto remove = cpr::Delete(cpr::Url{fx.url("/api/loops/" + id)});
    ASSERT_EQ(remove.status_code, 200);
    EXPECT_TRUE(json::parse(remove.text)["ok"].get<bool>());
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/loops/" + id)}).status_code, 404);
}

TEST(WebServerHttp, LoopValidationRejectsMissingModelAndUnregisteredWorkspace) {
    WebServerFixture fx;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    json body{
        {"name", "Bad LOOP"},
        {"prompt", "Do work"},
        {"model_name", "missing-model"},
        {"permission_mode", "yolo"},
        {"schedule", {{"kind", "once"}, {"once_at_ms", now + 60000}}},
    };
    auto missing_model = cpr::Post(cpr::Url{fx.url("/api/loops")},
                                   cpr::Body{body.dump()},
                                   cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(missing_model.status_code, 400);
    EXPECT_EQ(json::parse(missing_model.text)["error"], "INVALID_MODEL");

    body["model_name"] = "fixture-copilot";
    body["workspace_hash"] = "not-registered";
    body["workspace_cwd"] = fx.cwd;
    auto missing_workspace = cpr::Post(cpr::Url{fx.url("/api/loops")},
                                       cpr::Body{body.dump()},
                                       cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(missing_workspace.status_code, 400);
    EXPECT_EQ(json::parse(missing_workspace.text)["error"], "INVALID_WORKSPACE");

    // 桌面版登录账号的模型随页面同步发布进 desktop_catalog,页面上也能选作定时任务的模型。
    // 回归:以前只认本地保存的模型,只用账号登录的用户建任务一律 INVALID_MODEL。
    auto catalog = std::make_shared<acecode::DesktopCatalog>();
    acecode::ModelProfile aurora;
    aurora.name = "(acecode:42) aurora";
    aurora.model = "aurora";
    catalog->profiles.push_back(aurora);
    {
        std::unique_lock<std::shared_mutex> lock(fx.app_config_mu);
        fx.cfg.desktop_catalog = catalog;
    }
    body["model_name"] = aurora.name;
    body.erase("workspace_hash");
    body.erase("workspace_cwd");
    auto account_model = cpr::Post(cpr::Url{fx.url("/api/loops")},
                                   cpr::Body{body.dump()},
                                   cpr::Header{{"Content-Type", "application/json"}});
    EXPECT_EQ(account_model.status_code, 201) << account_model.text;
}

TEST(WebServerHttp, LoopBadJsonReturns400WithoutThrowing) {
    WebServerFixture fx;
    auto create = cpr::Post(cpr::Url{fx.url("/api/loops")},
                            cpr::Body{"{not-json"},
                            cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(create.status_code, 400);
    EXPECT_EQ(json::parse(create.text)["error"], "BAD_JSON");

    auto enable = cpr::Put(cpr::Url{fx.url("/api/loops/unknown/enabled")},
                           cpr::Body{"{not-json"},
                           cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(enable.status_code, 400);
    EXPECT_EQ(json::parse(enable.text)["error"], "BAD_REQUEST");
}

void create_opencode_import_db(const std::filesystem::path& db_path,
                               const std::string& cwd) {
    std::filesystem::create_directories(db_path.parent_path());
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open_v2(acecode::path_to_utf8(db_path).c_str(),
                              &db,
                              SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                              nullptr), SQLITE_OK);
    auto exec = [&](const char* sql) {
        char* raw_error = nullptr;
        int rc = sqlite3_exec(db, sql, nullptr, nullptr, &raw_error);
        std::string error = raw_error ? raw_error : "";
        sqlite3_free(raw_error);
        ASSERT_EQ(rc, SQLITE_OK) << error;
    };
    exec(
        "CREATE TABLE project (id TEXT PRIMARY KEY, worktree TEXT);"
        "CREATE TABLE session ("
        "id TEXT PRIMARY KEY, project_id TEXT, directory TEXT, title TEXT,"
        "time_created INTEGER, time_updated INTEGER, time_archived INTEGER, model TEXT"
        ");"
        "CREATE TABLE message ("
        "id TEXT PRIMARY KEY, session_id TEXT, time_created INTEGER, time_updated INTEGER, data TEXT"
        ");"
        "CREATE TABLE part ("
        "id TEXT PRIMARY KEY, message_id TEXT, session_id TEXT, time_created INTEGER, time_updated INTEGER, data TEXT"
        ");"
        "INSERT INTO project(id, worktree) VALUES('proj', '');");

    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db,
        "INSERT INTO session(id, project_id, directory, title, time_created, time_updated, time_archived, model) "
        "VALUES('ses-route', 'proj', ?, 'Route import', 1700000000000, 1700000010000, 0, "
        "'{\"providerID\":\"opencode\",\"modelID\":\"big-pickle\"}');",
        -1, &stmt, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_bind_text(stmt, 1, cwd.c_str(), -1, SQLITE_TRANSIENT), SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);
    stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db,
        "INSERT INTO session(id, project_id, directory, title, time_created, time_updated, time_archived, model) "
        "VALUES('ses-route-archived', 'proj', ?, 'Archived route import', 1700000000000, 1700000020000, 1700000030000, "
        "'{\"providerID\":\"opencode\",\"modelID\":\"big-pickle\"}');",
        -1, &stmt, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_bind_text(stmt, 1, cwd.c_str(), -1, SQLITE_TRANSIENT), SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);
    exec(
        "INSERT INTO message(id, session_id, time_created, time_updated, data) "
        "VALUES('msg-route', 'ses-route', 1700000000000, 1700000000000, '{\"role\":\"user\"}');"
        "INSERT INTO part(id, message_id, session_id, time_created, time_updated, data) "
        "VALUES('prt-route', 'msg-route', 'ses-route', 1700000000000, 1700000000000, "
        "'{\"type\":\"text\",\"text\":\"hello from opencode\"}');"
        "INSERT INTO message(id, session_id, time_created, time_updated, data) "
        "VALUES('msg-route-archived', 'ses-route-archived', 1700000000000, 1700000000000, '{\"role\":\"user\"}');"
        "INSERT INTO part(id, message_id, session_id, time_created, time_updated, data) "
        "VALUES('prt-route-archived', 'msg-route-archived', 'ses-route-archived', 1700000000000, 1700000000000, "
        "'{\"type\":\"text\",\"text\":\"hello from archived opencode\"}');");
    sqlite3_close(db);
}

TEST(WebServerHttp, HealthReportsCompletedTurnSelfHealFeatureWhenDisabled) {
    WebServerFixture fx;
    fx.cfg.features.completed_turn_self_heal = false;

    auto r = cpr::Get(cpr::Url{fx.url("/api/health")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);

    ASSERT_TRUE(j.contains("features"));
    ASSERT_TRUE(j["features"].contains("completed_turn_self_heal"));
    EXPECT_EQ(j["features"]["completed_turn_self_heal"]["enabled"], false);
}

TEST(WebServerHttp, UsageEndpointAggregatesLedgerRecords) {
    WebServerFixture fx;

    acecode::UsageLedgerRecord first;
    first.timestamp_ms = acecode::usage_now_unix_ms();
    first.timestamp = acecode::usage_iso8601_from_unix_ms(first.timestamp_ms);
    first.session_id = "usage-session-a";
    first.cwd = fx.cwd;
    first.provider = "openai";
    first.model = "gpt-4o";
    first.model_preset = "gpt-4o";
    first.surface = "web";
    first.usage.prompt_tokens = 1000;
    first.usage.completion_tokens = 250;
    first.usage.total_tokens = 1250;
    first.usage.cache_read_tokens = 300;
    first.usage.has_data = true;
    acecode::append_usage_ledger_record(fx.project_dir, first);

    acecode::UsageLedgerRecord second = first;
    second.session_id = "usage-session-b";
    second.usage.prompt_tokens = 500;
    second.usage.completion_tokens = 100;
    second.usage.total_tokens = 600;
    second.usage.cache_read_tokens = 0;
    second.usage.has_data = false;
    acecode::append_usage_ledger_record(fx.project_dir, second);

    auto r = cpr::Get(cpr::Url{fx.url("/api/usage?days=7")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    ASSERT_TRUE(j["summary"].is_object());
    EXPECT_EQ(j["summary"]["records"], 2);
    EXPECT_EQ(j["summary"]["estimated_records"], 1);
    EXPECT_EQ(j["summary"]["session_count"], 2);
    EXPECT_EQ(j["summary"]["totals"]["total_tokens"], 1850);
    ASSERT_FALSE(j["daily"].empty());
    ASSERT_FALSE(j["models"].empty());
    EXPECT_EQ(j["models"][0]["label"], "gpt-4o");
    ASSERT_FALSE(j["workspaces"].empty());
    EXPECT_EQ(j["metadata"]["days"], 7);
    EXPECT_EQ(j["metadata"]["forward_only"], true);
}

// 场景: 跨端口 Web/Desktop fetch 只接受 loopback Origin,且不能因为 remote_ip
// 是 loopback 就绕过 token。preflight 本身不带 token,实际请求必须带。
TEST(WebServerHttp, TaskSuggestionsOfferWithoutExecutionAndStaySourceScoped) {
    WebServerFixture fx(WebServerFixture::TaskSuggestionsTag{});
    // An isolated unborn repository avoids inheriting a developer's parent Git
    // checkout and cannot accidentally provision a worktree outside the fixture.
    ASSERT_TRUE(acecode::worktree::run_git({"init", "-b", "main"}, fx.cwd).ok());
    const auto source = fx.registry->create({});
    const auto other = fx.registry->create({});
    ASSERT_FALSE(source.empty());
    ASSERT_FALSE(other.empty());
    acecode::ToolContext context;
    context.session_manager = fx.registry->acquire(source)->sm.get();
    const std::string draft = R"({"title":"Fix unrelated event delivery","description":"A cache listener has no sender.","prompt":"Inspect the sender and receiver; repair the missing dispatch and run the focused event tests."})";
    ASSERT_TRUE(fx.tools.has_tool("suggest_task"));
    EXPECT_FALSE(fx.tools.has_tool("accept_task_suggestion"));
    const auto offered = fx.tools.execute("suggest_task", draft, context);
    ASSERT_TRUE(offered.success) << offered.output;
    const auto suggestion = json::parse(offered.output).at("suggestion");
    const auto id = suggestion.at("id").get<std::string>();
    EXPECT_EQ(suggestion.at("status"), "pending");
    EXPECT_TRUE(suggestion.value("target_session_id", std::string{}).empty());
    const auto duplicate = fx.tools.execute("suggest_task", draft, context);
    ASSERT_TRUE(duplicate.success) << duplicate.output;
    EXPECT_EQ(json::parse(duplicate.output)["suggestion"]["id"], id);
    EXPECT_FALSE(fx.registry->acquire(source)->loop->has_pending_work());

    const auto path = "/api/sessions/" + source + "/suggestions";
    const auto listed = cpr::Get(cpr::Url{fx.url(path)});
    ASSERT_EQ(listed.status_code, 200) << listed.text;
    const auto body = json::parse(listed.text);
    ASSERT_EQ(body.at("suggestions").size(), 1u);
    EXPECT_FALSE(body.at("worktree_available").get<bool>());
    const auto other_list = cpr::Get(cpr::Url{fx.url("/api/sessions/" + other + "/suggestions")});
    ASSERT_EQ(other_list.status_code, 200);
    EXPECT_TRUE(json::parse(other_list.text).at("suggestions").empty());
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url("/api/sessions/" + other + "/suggestions/" + id + "/dismiss")}).status_code, 409);
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/sessions/unknown-source/suggestions")}).status_code, 404);

    const auto accept = cpr::Url{fx.url(path + "/" + id + "/accept")};
    for (const auto* invalid : {"{}", "[]", "{\"location\":42}",
                              "{\"location\":\"current_branch\",\"prompt\":\"injected\"}"}) {
        EXPECT_EQ(cpr::Post(accept, cpr::Body{invalid}).status_code, 400);
    }
    const auto dismissed = cpr::Post(cpr::Url{fx.url(path + "/" + id + "/dismiss")});
    ASSERT_EQ(dismissed.status_code, 200) << dismissed.text;
    EXPECT_EQ(json::parse(dismissed.text)["suggestion"]["status"], "dismissed");
    EXPECT_EQ(cpr::Post(accept, cpr::Body{R"({"location":"current_branch"})"}).status_code, 409);
    const auto no_context = fx.tools.execute("suggest_task", draft);
    EXPECT_FALSE(no_context.success);
}

TEST(WebServerHttp, TaskSuggestionsAuthenticateEveryRouteAndKeepFailedTargetReceipt) {
    WebServerFixture fx(WebServerFixture::TaskSuggestionsTag{});
    ASSERT_TRUE(acecode::worktree::run_git({"init", "-b", "main"}, fx.cwd).ok());
    const auto source = fx.registry->create({});
    auto offered = fx.task_suggestions->propose(source,
        {{"title", "Repair a separate cache"}, {"description", "Evidence from a listener."},
         {"prompt", "Repair the cache and validate its events."}});
    ASSERT_TRUE(offered.ok) << offered.error;
    const auto id = offered.value["suggestion"]["id"].get<std::string>();
    const auto path = "/api/sessions/" + source + "/suggestions";
    const cpr::Header denied{{"Origin", "http://localhost:5173"}};
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url(path)}, denied).status_code, 401);
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url(path + "/" + id + "/accept")}, denied,
        cpr::Body{R"({"location":"current_branch"})"}).status_code, 401);
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url(path + "/" + id + "/dismiss")}, denied).status_code, 401);
    const cpr::Header authorized{{"Origin", "http://localhost:5173"},
                                 {"X-ACECode-Token", "smoke-token"}};
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url(path)}, authorized).status_code, 200);

    // No committed HEAD: retain one failed receipt, never silently use the
    // current directory or allocate a fresh task when the user retries.
    const auto accept = cpr::Url{fx.url(path + "/" + id + "/accept")};
    const auto first = cpr::Post(accept, cpr::Body{R"({"location":"worktree"})"});
    ASSERT_EQ(first.status_code, 202) << first.text;
    const auto record = json::parse(first.text).at("suggestion");
    EXPECT_EQ(record.at("status"), "failed");
    const auto target = record.at("target_session_id").get<std::string>();
    ASSERT_FALSE(target.empty());
    const auto retried = cpr::Post(accept, cpr::Body{R"({"location":"worktree"})"});
    ASSERT_EQ(retried.status_code, 202) << retried.text;
    EXPECT_EQ(json::parse(retried.text)["suggestion"]["target_session_id"], target);
    EXPECT_FALSE(fx.registry->acquire(target));
    EXPECT_EQ(cpr::Post(accept, cpr::Body{R"({"location":"current_branch"})"}).status_code, 409);
}

TEST(WebServerHttp, TaskSuggestionsWithoutHostReturnNotFound) {
    WebServerFixture fx;
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/sessions/source/suggestions")}).status_code, 404);
}

TEST(WebServerHttp, CorsCrossOriginLoopbackRequiresToken) {
    WebServerFixture fx;
    const std::string origin = "http://localhost:5173";

    auto no_token = cpr::Get(cpr::Url{fx.url("/api/sessions")},
                             cpr::Header{{"Origin", origin}});
    EXPECT_EQ(no_token.status_code, 401);
    EXPECT_EQ(response_header(no_token, "Access-Control-Allow-Origin"), origin);

    auto with_token = cpr::Get(cpr::Url{fx.url("/api/sessions")},
                               cpr::Header{{"Origin", origin},
                                           {"X-ACECode-Token", "smoke-token"}});
    EXPECT_EQ(with_token.status_code, 200);
    EXPECT_EQ(response_header(with_token, "Access-Control-Allow-Origin"), origin);
    const std::string cors_header = "\r\nAccess-Control-Allow-Origin:";
    const auto first_cors_header = with_token.raw_header.find(cors_header);
    ASSERT_NE(first_cors_header, std::string::npos);
    EXPECT_EQ(with_token.raw_header.find(cors_header, first_cors_header + 1),
              std::string::npos);

    auto bad_origin = cpr::Get(cpr::Url{fx.url("/api/sessions")},
                               cpr::Header{{"Origin", "http://example.com"},
                                           {"X-ACECode-Token", "smoke-token"}});
    EXPECT_EQ(bad_origin.status_code, 401);
    EXPECT_EQ(response_header(bad_origin, "Access-Control-Allow-Origin"), "");
}

// 场景:127.0.0.1 与 localhost 是同一个 loopback daemon 的常见混用方式。
// 同端口 alias 不应被当成跨 daemon fetch/WS,否则无 token 的本机 standalone
// 页面会被误拒。
TEST(WebServerHttp, LoopbackAliasSamePortDoesNotRequireToken) {
    WebServerFixture fx;
    const std::string origin = "http://127.0.0.1:" + std::to_string(fx.port);
    auto r = cpr::Get(cpr::Url{"http://localhost:" + std::to_string(fx.port) + "/api/sessions"},
                      cpr::Header{{"Origin", origin}});
    EXPECT_EQ(r.status_code, 200) << r.text;
    EXPECT_EQ(response_header(r, "Access-Control-Allow-Origin"), origin);
}

TEST(WebServerHttp, HooksEndpointListsTrustsDisablesEnablesAndRefreshesProjectHooks) {
    auto temp_home = std::filesystem::temp_directory_path() /
                     ("acecode_hooks_api_home_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{temp_home};
    ScopedHomeOverride home(temp_home);
    WebServerFixture fx;

    auto empty = cpr::Get(cpr::Url{fx.url("/api/hooks")});
    ASSERT_EQ(empty.status_code, 200) << empty.text;
    EXPECT_TRUE(json::parse(empty.text)["hooks"].empty());

    auto preflight = cpr::Options(
        cpr::Url{fx.url("/api/hooks")},
        cpr::Header{{"Origin", "http://localhost:5173"},
                    {"Access-Control-Request-Method", "GET"}});
    EXPECT_EQ(preflight.status_code, 204);

    write_text(fx.cwd_dir / ".codex" / "hooks.json", R"({
        "hooks": {
            "PreToolUse": [
                {
                    "matcher": "Bash",
                    "hooks": [
                        {
                            "type": "command",
                            "command": "echo hook",
                            "timeout": 5,
                            "statusMessage": "Checking tool"
                        }
                    ]
                }
            ]
        }
    })");

    auto refresh = cpr::Post(cpr::Url{fx.url("/api/hooks/refresh")});
    ASSERT_EQ(refresh.status_code, 200) << refresh.text;
    auto body = json::parse(refresh.text);
    ASSERT_EQ(body["hooks"].size(), 1u);
    const std::string hook_id = body["hooks"][0]["id"].get<std::string>();
    const std::string encoded_hook_id = url_encode_component(hook_id);
    EXPECT_EQ(body["hooks"][0]["event_name"], "PreToolUse");
    EXPECT_EQ(body["hooks"][0]["matcher"], "Bash");
    EXPECT_EQ(body["hooks"][0]["command"], "echo hook");
    EXPECT_EQ(body["hooks"][0]["trust_status"], "pending_review");
    EXPECT_EQ(body["hooks"][0]["pending_review"], true);

    auto trust = cpr::Post(cpr::Url{fx.url("/api/hooks/" + encoded_hook_id + "/trust")});
    ASSERT_EQ(trust.status_code, 200) << trust.text;
    body = json::parse(trust.text);
    ASSERT_EQ(body["hooks"].size(), 1u);
    EXPECT_EQ(body["hooks"][0]["trust_status"], "trusted");
    EXPECT_EQ(body["hooks"][0]["trusted"], true);
    EXPECT_TRUE(std::filesystem::is_regular_file(temp_home / ".acecode" / "hooks_state.json"));

    auto disable = cpr::Post(cpr::Url{fx.url("/api/hooks/" + encoded_hook_id + "/disable")});
    ASSERT_EQ(disable.status_code, 200) << disable.text;
    body = json::parse(disable.text);
    ASSERT_EQ(body["hooks"].size(), 1u);
    EXPECT_EQ(body["hooks"][0]["trust_status"], "disabled");
    EXPECT_EQ(body["hooks"][0]["disabled"], true);

    auto enable = cpr::Post(cpr::Url{fx.url("/api/hooks/" + encoded_hook_id + "/enable")});
    ASSERT_EQ(enable.status_code, 200) << enable.text;
    body = json::parse(enable.text);
    ASSERT_EQ(body["hooks"].size(), 1u);
    EXPECT_EQ(body["hooks"][0]["trust_status"], "trusted");
    EXPECT_EQ(body["hooks"][0]["disabled"], false);

    auto reloaded = cpr::Post(cpr::Url{fx.url("/api/hooks/refresh")});
    ASSERT_EQ(reloaded.status_code, 200) << reloaded.text;
    body = json::parse(reloaded.text);
    ASSERT_EQ(body["hooks"].size(), 1u);
    EXPECT_EQ(body["hooks"][0]["trust_status"], "trusted");

    auto unknown = cpr::Post(cpr::Url{fx.url("/api/hooks/missing-hook/trust")});
    ASSERT_EQ(unknown.status_code, 404) << unknown.text;
    EXPECT_EQ(json::parse(unknown.text)["error"], "HOOK_NOT_FOUND");
}

TEST(WebServerHttp, HooksEndpointTogglesLegacyConfigEnabledFlag) {
    auto temp_home = std::filesystem::temp_directory_path() /
                     ("acecode_hooks_legacy_home_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{temp_home};
    ScopedHomeOverride home(temp_home);

    const auto hooks_path = temp_home / ".acecode" / "hooks.json";
    write_text(hooks_path, R"({
        "version": 1,
        "enabled": true,
        "events": {
            "startup.before_model_load": [
                {"id": "legacy-startup", "command": "node", "args": ["hook.js"]}
            ]
        }
    })");

    WebServerFixture fx;

    auto refresh = cpr::Post(cpr::Url{fx.url("/api/hooks/refresh")});
    ASSERT_EQ(refresh.status_code, 200) << refresh.text;
    auto body = json::parse(refresh.text);
    ASSERT_EQ(body["hooks"].size(), 1u);
    const std::string hook_id = body["hooks"][0]["id"].get<std::string>();
    const std::string encoded_hook_id = url_encode_component(hook_id);
    EXPECT_EQ(body["hooks"][0]["legacy_direct"], true);
    EXPECT_EQ(body["hooks"][0]["trust_status"], "trusted");

    auto disable = cpr::Post(cpr::Url{fx.url("/api/hooks/" + encoded_hook_id + "/disable")});
    ASSERT_EQ(disable.status_code, 200) << disable.text;
    body = json::parse(disable.text);
    ASSERT_EQ(body["hooks"].size(), 1u);
    EXPECT_EQ(body["hooks"][0]["trust_status"], "disabled");
    {
        std::ifstream ifs(hooks_path, std::ios::binary);
        auto disk = json::parse(ifs);
        EXPECT_FALSE(disk["enabled"].get<bool>());
    }

    auto enable = cpr::Post(cpr::Url{fx.url("/api/hooks/" + encoded_hook_id + "/enable")});
    ASSERT_EQ(enable.status_code, 200) << enable.text;
    body = json::parse(enable.text);
    ASSERT_EQ(body["hooks"].size(), 1u);
    EXPECT_EQ(body["hooks"][0]["trust_status"], "trusted");
    {
        std::ifstream ifs(hooks_path, std::ios::binary);
        auto disk = json::parse(ifs);
        EXPECT_TRUE(disk["enabled"].get<bool>());
    }
}

TEST(WebServerHttp, HooksEndpointRejectsManagedHookDisable) {
    auto temp_home = std::filesystem::temp_directory_path() /
                     ("acecode_hooks_managed_home_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{temp_home};
    ScopedHomeOverride home(temp_home);
    WebServerFixture fx;

    acecode::HookSource source;
    source.scope = acecode::HookSourceScope::Managed;
    source.format = acecode::HookSourceFormat::CodexJson;
    source.path = "managed-hooks";
    source.id = acecode::make_hook_source_id(source.scope, source.format, source.path);
    source.managed = true;

    auto snapshot = acecode::parse_codex_hooks_json_source(nlohmann::json::parse(R"({
        "hooks": {
            "SessionStart": [
                {"hooks": [{"type": "command", "command": "echo managed"}]}
            ]
        }
    })"), source);
    acecode::HookTrustStore store;
    acecode::apply_hook_trust_state(snapshot, store, true);
    ASSERT_EQ(snapshot.hooks.size(), 1u);
    const std::string hook_id = snapshot.hooks[0].id;
    fx.hook_manager->refresh_registry(std::move(snapshot));

    auto r = cpr::Post(cpr::Url{fx.url("/api/hooks/" +
                                       url_encode_component(hook_id) +
                                       "/disable")});
    ASSERT_EQ(r.status_code, 409) << r.text;
    EXPECT_EQ(json::parse(r.text)["error"], "HOOK_MANAGED");
}

// 场景: POST /api/sessions 返回 201 + {session_id};立刻 GET /api/sessions
// 应包含这一条 active=true(spec 9.3 + 9.4)。
TEST(WebServerHttp, CreateSessionThenListShowsActive) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    auto created = json::parse(post.text);
    auto sid = created["session_id"].get<std::string>();
    EXPECT_FALSE(sid.empty());
    EXPECT_EQ(created["id"], sid);

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    acecode::ChatMessage msg;
    msg.role = "user";
    msg.content = "hello from web";
    entry->sm->on_message(msg);
    entry->sm->finalize();

    auto list = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(list.status_code, 200);
    auto arr = json::parse(list.text);
    bool found = false;
    int occurrences = 0;
    for (const auto& s : arr) {
        if (s["id"] == sid) {
            occurrences++;
            EXPECT_TRUE(s["active"].get<bool>());
            EXPECT_EQ(s["message_count"], 1);
            EXPECT_EQ(s["attention_state"], "read");
            EXPECT_EQ(s["read_state"], "read");
            EXPECT_TRUE(s.contains("status_cursor"));
            EXPECT_TRUE(s.contains("read_cursor"));
            EXPECT_TRUE(s.contains("update_cursor"));
            found = true;
        }
    }
    EXPECT_TRUE(found) << "新建的 session 必须出现在列表中";
    EXPECT_EQ(occurrences, 1) << "active 与 disk meta 必须合并为同一条";
}

TEST(WebServerHttp, AttentionPersistenceRetriesFailedFlushAndDrainsOnShutdown) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    auto created_response = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(created_response.status_code, 201) << created_response.text;
    const std::string sid =
        json::parse(created_response.text).value("session_id", std::string{});
    ASSERT_FALSE(sid.empty());

    auto entry = fx.registry->acquire(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->loop, nullptr);
    ASSERT_EQ(entry->workspace_hash, hash);
    fx.server->track_subagent(sid);

    const auto state_path =
        std::filesystem::path(fx.project_dir) / "session_read_state.json";
    entry->loop->events().emit(
        acecode::SessionEventKind::BusyChanged, json{{"busy", true}});
    ASSERT_TRUE(std::filesystem::is_regular_file(state_path));

    // 用非空目录占住最终文件名，使下一次 periodic flush 的 rename 必然失败。
    // 清掉障碍后如果 dirty 标记仍在，后续周期会自动重试并写出 token 游标。
    std::error_code ec;
    std::filesystem::remove(state_path, ec);
    ASSERT_FALSE(ec);
    std::filesystem::create_directories(state_path);
    write_text(state_path / "keep", "block rename");
    entry->loop->events().emit(
        acecode::SessionEventKind::Token, json{{"text", "first"}});

    std::this_thread::sleep_for(1500ms);
    ASSERT_TRUE(std::filesystem::is_directory(state_path));
    std::filesystem::remove_all(state_path, ec);
    ASSERT_FALSE(ec);

    const auto retry_deadline = std::chrono::steady_clock::now() + 2500ms;
    while (std::chrono::steady_clock::now() < retry_deadline &&
           !std::filesystem::is_regular_file(state_path)) {
        std::this_thread::sleep_for(50ms);
    }
    ASSERT_TRUE(std::filesystem::is_regular_file(state_path));

    const auto read_state = [&] {
        std::ifstream in(state_path, std::ios::binary);
        EXPECT_TRUE(in.good());
        return json::parse(in);
    };
    const auto retried = read_state();
    const auto persisted_cursor =
        retried["sessions"][sid].value("update_cursor", std::uint64_t{0});
    EXPECT_GT(persisted_cursor, 0u);

    // 再产生一个同状态 token 后立即销毁 WebServer。析构必须先拆 producer，
    // 再做 final flush + join，确保最后的 dirty cursor 已落盘。
    std::this_thread::sleep_for(2ms);
    entry->loop->events().emit(
        acecode::SessionEventKind::Token, json{{"text", "second"}});
    fx.server->stop();
    if (fx.server_thread.joinable()) fx.server_thread.join();
    fx.server.reset();

    const auto drained = read_state();
    EXPECT_GT(
        drained["sessions"][sid].value("update_cursor", std::uint64_t{0}),
        persisted_cursor);
}

// 场景:旧的 /rc 绑定标记随旧远程控制协议删除。
// 期望:会话列表的每一项都不再带 remote_control_bound 字段。
TEST(WebServerHttp, SessionListNoLongerCarriesRemoteControlBound) {
    WebServerFixture fx;
    auto created = cpr::Post(
        cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto listed = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(listed.status_code, 200) << listed.text;
    const auto sessions = json::parse(listed.text);
    ASSERT_FALSE(sessions.empty());
    for (const auto& session : sessions) {
        EXPECT_FALSE(session.contains("remote_control_bound")) << session.dump();
    }
}

// 场景:远程 Web 代理转发进来的请求(源地址 127.0.0.2)带着正确 token 访问消息通道接口。
// 期望:返回 403,不泄露任何通道配置;本机直连照常 200。
TEST(WebServerHttp, ChannelRoutesRejectNonLocalClients) {
    WebServerFixture fx;
    fx.channel_host->start();
    const auto remote = cpr::Get(cpr::Url{fx.url("/api/channels")},
                                 cpr::Header{{"X-ACECode-Token", "smoke-token"}},
                                 cpr::Interface{"127.0.0.2"}, cpr::Timeout{3000});
    if (remote.status_code == 0) GTEST_SKIP() << "本机不能以 127.0.0.2 为源地址发起连接: " << remote.error.message;
    EXPECT_EQ(remote.status_code, 403) << remote.text;
    EXPECT_EQ(json::parse(remote.text).value("error", ""), "LOCAL_ONLY");
    EXPECT_EQ(remote.text.find("platforms"), std::string::npos);
    const auto local = cpr::Get(cpr::Url{fx.url("/api/channels")});
    ASSERT_EQ(local.status_code, 200) << local.text;
    EXPECT_EQ(json::parse(local.text)["platforms"].size(), acecode::channels::core::platform_specs().size());
}

// 场景:设置页保存 Telegram token、打开再关闭开关;以及各种错误请求。
// 期望:返回的快照只含 token 尾号;打开立即连接(假传输层被启动),关闭立即断开;
// 校验失败的凭据不保存;非法请求体 400、未知平台 404。
TEST(WebServerHttp, ChannelCredentialsAreMaskedAndToggleRoundTrips) {
    WebServerFixture fx;
    fx.channel_host->start();
    const auto platform_of = [](const json& snapshot, const std::string& name) {
        for (const auto& item : snapshot["platforms"])
            if (item.value("platform", "") == name) return item;
        return json(json::object());
    };
    const cpr::Header headers{{"Content-Type", "application/json"}};

    const auto bad = cpr::Put(cpr::Url{fx.url("/api/channels/telegram/credentials")}, headers,
                              cpr::Body{R"({"token":"bad:token"})"});
    EXPECT_EQ(bad.status_code, 400) << bad.text;
    EXPECT_EQ(json::parse(bad.text).value("message", ""), "Token 无效");

    const auto saved = cpr::Put(cpr::Url{fx.url("/api/channels/telegram/credentials")}, headers,
                                cpr::Body{R"({"token":"100:abcdefgh1234"})"});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    EXPECT_EQ(saved.text.find("abcdefgh1234"), std::string::npos);
    EXPECT_EQ(platform_of(json::parse(saved.text), "telegram").value("credential_hint", ""), "****1234");
    const auto listed = cpr::Get(cpr::Url{fx.url("/api/channels")});
    ASSERT_EQ(listed.status_code, 200);
    EXPECT_EQ(listed.text.find("abcdefgh1234"), std::string::npos);

    const auto enabled = cpr::Post(cpr::Url{fx.url("/api/channels/telegram/enabled")}, headers,
                                   cpr::Body{R"({"enabled":true})"});
    ASSERT_EQ(enabled.status_code, 200) << enabled.text;
    EXPECT_EQ(platform_of(json::parse(enabled.text), "telegram").value("state", ""), "connected");
    std::shared_ptr<acecode::channels::core::test::FakeTransport> transport;
    {
        std::lock_guard<std::mutex> lock(fx.channel_mu);
        ASSERT_EQ(fx.channel_transports.size(), 1u);
        transport = fx.channel_transports[0];
    }
    EXPECT_EQ(transport->starts, 1);

    const auto disabled = cpr::Post(cpr::Url{fx.url("/api/channels/telegram/enabled")}, headers,
                                    cpr::Body{R"({"enabled":false})"});
    ASSERT_EQ(disabled.status_code, 200) << disabled.text;
    EXPECT_EQ(platform_of(json::parse(disabled.text), "telegram").value("state", ""), "disabled");
    EXPECT_EQ(transport->stops, 1);

    EXPECT_EQ(cpr::Post(cpr::Url{fx.url("/api/channels/telegram/enabled")}, headers,
                        cpr::Body{R"({"enabled":"yes"})"}).status_code, 400);
    EXPECT_EQ(cpr::Put(cpr::Url{fx.url("/api/channels/telegram/credentials")}, headers,
                       cpr::Body{R"({"password":"x"})"}).status_code, 400);
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url("/api/channels/wechat/enabled")}, headers,
                        cpr::Body{R"({"enabled":true})"}).status_code, 404);
    EXPECT_EQ(cpr::Delete(cpr::Url{fx.url("/api/channels/telegram/access/admin")}).status_code, 400);
}

// 场景:设置页打开「发送每一步的回复」;请求体不合法;配置写盘失败。
// 期望:成功时返回的快照就是新值,再次读取一致;不合法 400 BAD_REQUEST;写盘失败 400 并说明,值不变。
TEST(WebServerHttp, ChannelsSettingsRoundTripVerbose) {
    WebServerFixture fx;
    fx.channel_host->start();
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const cpr::Url url{fx.url("/api/channels/settings")};
    EXPECT_EQ(json::parse(cpr::Get(cpr::Url{fx.url("/api/channels")}).text)["settings"], (json{{"verbose", false}}));
    const auto saved = cpr::Put(url, headers, cpr::Body{R"({"verbose":true})"});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    EXPECT_EQ(json::parse(saved.text)["settings"], (json{{"verbose", true}}));
    EXPECT_TRUE(fx.channel_verbose);
    const auto bad = cpr::Put(url, headers, cpr::Body{R"({"verbose":"off"})"});
    EXPECT_EQ(bad.status_code, 400);
    EXPECT_EQ(json::parse(bad.text).value("error", ""), "BAD_REQUEST");
    fx.channel_verbose_fails = true;
    const auto failed = cpr::Put(url, headers, cpr::Body{R"({"verbose":false})"});
    EXPECT_EQ(failed.status_code, 400);
    EXPECT_EQ(json::parse(failed.text).value("message", ""), "保存设置失败");
    EXPECT_EQ(json::parse(cpr::Get(cpr::Url{fx.url("/api/channels")}).text)["settings"], (json{{"verbose", true}}));
}

// 场景:机主在 Telegram 里发出第一条消息,通道为其新建并绑定一个无项目会话。
// 期望:会话列表里只有这个会话带 channel_bound:{platform:"telegram"},其它会话不带该字段。
TEST(WebServerHttp, SessionListMarksChannelBoundSessions) {
    WebServerFixture fx;
    fx.channel_host->start();
    const auto other = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                                 cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({})"});
    ASSERT_EQ(other.status_code, 201) << other.text;
    const auto other_id = json::parse(other.text).value("session_id", std::string{});
    auto& telegram = fx.channel_host->platform("telegram");
    telegram.set_credentials({{"token", "100:abcdefgh1234"}});
    telegram.set_owner("user:1", "机主");
    telegram.set_enabled(true);
    std::shared_ptr<acecode::channels::core::test::FakeTransport> transport;
    {
        std::lock_guard<std::mutex> lock(fx.channel_mu);
        ASSERT_FALSE(fx.channel_transports.empty());
        transport = fx.channel_transports.back();
    }
    transport->inject(acecode::channels::core::test::message(
        acecode::channels::core::test::private_address("1"), "你好", "m1"));
    ASSERT_TRUE(acecode::channels::core::test::wait_until([&] { return !fx.channel_host->bound_sessions().empty(); }));
    const auto bound_id = fx.channel_host->bound_sessions().begin()->first;

    const auto listed = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(listed.status_code, 200) << listed.text;
    bool saw_bound = false;
    bool saw_other = false;
    for (const auto& session : json::parse(listed.text)) {
        const auto id = session.value("id", std::string{});
        if (id == bound_id) {
            saw_bound = true;
            ASSERT_TRUE(session.contains("channel_bound")) << session.dump();
            EXPECT_EQ(session["channel_bound"].value("platform", ""), "telegram");
        } else if (id == other_id) {
            saw_other = true;
            EXPECT_FALSE(session.contains("channel_bound"));
        }
    }
    EXPECT_TRUE(saw_bound);
    EXPECT_TRUE(saw_other);
}

TEST(WebServerHttp, ExportSessionMarkdownUsesSuggestedAndUserSelectedFilename) {
    const auto export_dir = std::filesystem::temp_directory_path() /
                            ("acecode_session_export_success_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{export_dir};
    std::filesystem::create_directories(export_dir);
    const auto selected_path = export_dir / "custom-export-name";
    const auto expected_path = export_dir / "custom-export-name.md";
    std::atomic<bool> received_expected_suggestion{false};
    WebServerFixture fx(
        WebServerFixture::NativeSavePickerTag{},
        [selected_path, &received_expected_suggestion](const std::string& suggested) {
            received_expected_suggestion.store(
                suggested == "导出成功测试.md",
                std::memory_order_relaxed);
            return acecode::web::NativeSaveFilePickResult{
                std::optional<std::string>(selected_path.string()),
                {},
            };
        });

    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    const auto created = json::parse(post.text);
    const auto sid = created["session_id"].get<std::string>();
    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);

    acecode::ChatMessage user;
    user.role = "user";
    user.content = "请导出这段会话";
    user.timestamp = "2026-07-12T10:00:00Z";
    entry->sm->on_message(user);
    acecode::ChatMessage assistant;
    assistant.role = "assistant";
    assistant.content = "已完成导出准备。";
    assistant.timestamp = "2026-07-12T10:00:01Z";
    entry->sm->on_message(assistant);
    entry->sm->set_session_title("导出成功测试");

    auto exported = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + url_encode_component(sid) + "/export-markdown")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"workspace_hash", created.value("workspace_hash", "")}}.dump()});
    ASSERT_EQ(exported.status_code, 200) << exported.text;
    const auto result = json::parse(exported.text);
    EXPECT_TRUE(result["ok"].get<bool>());
    EXPECT_FALSE(result["cancelled"].get<bool>());
    EXPECT_TRUE(received_expected_suggestion.load(std::memory_order_relaxed));
    EXPECT_EQ(result["filename"], "custom-export-name.md");
    EXPECT_TRUE(std::filesystem::is_regular_file(expected_path));

    std::vector<std::filesystem::path> files;
    for (const auto& item : std::filesystem::directory_iterator(export_dir)) {
        if (item.is_regular_file()) files.push_back(item.path());
    }
    ASSERT_EQ(files.size(), 1u);
    std::ifstream input(files.front(), std::ios::binary);
    const std::string markdown((std::istreambuf_iterator<char>(input)), {});
    EXPECT_NE(markdown.find("# 导出成功测试"), std::string::npos);
    EXPECT_NE(markdown.find("请导出这段会话"), std::string::npos);
    EXPECT_NE(markdown.find("已完成导出准备。"), std::string::npos);
}

TEST(WebServerHttp, ExportSessionMarkdownCancellationDoesNotCreateFile) {
    const auto export_dir = std::filesystem::temp_directory_path() /
                            ("acecode_session_export_cancel_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{export_dir};
    std::filesystem::create_directories(export_dir);
    WebServerFixture fx(
        WebServerFixture::NativeSavePickerTag{},
        [](const std::string&) {
            return acecode::web::NativeSaveFilePickResult{};
        });

    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    const auto sid = json::parse(post.text)["session_id"].get<std::string>();
    auto exported = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + url_encode_component(sid) + "/export-markdown")});
    ASSERT_EQ(exported.status_code, 200) << exported.text;
    EXPECT_TRUE(json::parse(exported.text)["cancelled"].get<bool>());
    std::size_t file_count = 0;
    for (const auto& item : std::filesystem::directory_iterator(export_dir)) {
        if (item.is_regular_file()) ++file_count;
    }
    EXPECT_EQ(file_count, 0u);
}

TEST(WebServerHttp, ExportSessionMarkdownReportsPickerUnavailableAndWriteFailure) {
    WebServerFixture unavailable;
    auto post = cpr::Post(cpr::Url{unavailable.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    const auto sid = json::parse(post.text)["session_id"].get<std::string>();
    auto unavailable_result = cpr::Post(
        cpr::Url{unavailable.url("/api/sessions/" + url_encode_component(sid) + "/export-markdown")});
    EXPECT_EQ(unavailable_result.status_code, 501);
    EXPECT_EQ(json::parse(unavailable_result.text)["error"], "native save-file picker unavailable");

    const auto not_folder = std::filesystem::temp_directory_path() /
                            ("acecode_session_export_not_folder_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{not_folder};
    std::ofstream(not_folder) << "not a folder";
    WebServerFixture write_failure(
        WebServerFixture::NativeSavePickerTag{},
        [not_folder](const std::string&) {
            return acecode::web::NativeSaveFilePickResult{
                std::optional<std::string>((not_folder / "session.md").string()),
                {},
            };
        });
    auto write_post = cpr::Post(cpr::Url{write_failure.url("/api/sessions")},
                                cpr::Header{{"Content-Type", "application/json"}},
                                cpr::Body{R"({})"});
    ASSERT_EQ(write_post.status_code, 201) << write_post.text;
    const auto write_sid = json::parse(write_post.text)["session_id"].get<std::string>();
    auto write_result = cpr::Post(
        cpr::Url{write_failure.url("/api/sessions/" + url_encode_component(write_sid) + "/export-markdown")});
    EXPECT_EQ(write_result.status_code, 400);
    EXPECT_EQ(json::parse(write_result.text)["error"], "destination directory unavailable");

    WebServerFixture picker_failure(
        WebServerFixture::NativeSavePickerTag{},
        [](const std::string&) {
            return acecode::web::NativeSaveFilePickResult{
                std::nullopt,
                "save dialog failed",
            };
        });
    auto picker_post = cpr::Post(cpr::Url{picker_failure.url("/api/sessions")},
                                 cpr::Header{{"Content-Type", "application/json"}},
                                 cpr::Body{R"({})"});
    ASSERT_EQ(picker_post.status_code, 201) << picker_post.text;
    const auto picker_sid = json::parse(picker_post.text)["session_id"].get<std::string>();
    auto picker_result = cpr::Post(
        cpr::Url{picker_failure.url("/api/sessions/" + url_encode_component(picker_sid) + "/export-markdown")});
    EXPECT_EQ(picker_result.status_code, 500);
    EXPECT_EQ(json::parse(picker_result.text)["error"], "save dialog failed");
}

// 场景:active session 走 SessionInfo 序列化,也必须保留持久化 meta 中的
// worktree 状态,否则侧栏刷新后当前会话会丢失 worktree 标识。
TEST(WebServerHttp, ActiveWorktreeSessionListIncludesWorktreeState) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    const auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    EXPECT_EQ(entry->sm->ensure_active_session_id(), sid);

    acecode::WorktreeSessionInfo worktree;
    worktree.original_cwd = fx.cwd;
    worktree.worktree_path = fx.cwd + "/.acecode/worktrees/ses-active-list";
    worktree.worktree_name = "ses-active-list";
    worktree.worktree_branch = "worktree-ses-active-list";
    const auto worktree_path = path_from_utf8(worktree.worktree_path);
    write_text(worktree_path / "docs" / "design.md", "# Worktree design\n");
    entry->sm->set_active_worktree(worktree);

    auto list = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(list.status_code, 200) << list.text;
    const auto sessions = json::parse(list.text);
    const auto found = std::find_if(sessions.begin(), sessions.end(), [&](const auto& item) {
        return item.value("id", std::string{}) == sid;
    });
    ASSERT_NE(found, sessions.end());
    EXPECT_TRUE((*found)["active"].get<bool>());
    EXPECT_EQ((*found)["cwd"], fx.cwd);
    ASSERT_TRUE(found->contains("worktree"));
    EXPECT_EQ((*found)["worktree"]["name"], "ses-active-list");
    EXPECT_EQ((*found)["worktree"]["branch"], "worktree-ses-active-list");
    EXPECT_EQ((*found)["worktree"]["path"], worktree.worktree_path);

    auto content = cpr::Get(
        cpr::Url{fx.url("/api/files/content")},
        cpr::Parameters{
            {"cwd", worktree.worktree_path},
            {"path", "docs/design.md"},
        });
    ASSERT_EQ(content.status_code, 200) << content.text;
    EXPECT_EQ(content.text, "# Worktree design\n");

    const auto outside_path = fx.cwd_dir / "main-only.md";
    write_text(outside_path, "main checkout only\n");
    auto outside_worktree = cpr::Get(
        cpr::Url{fx.url("/api/files/content")},
        cpr::Parameters{
            {"cwd", worktree.worktree_path},
            {"path", acecode::path_to_utf8(outside_path)},
        });
    ASSERT_EQ(outside_worktree.status_code, 200) << outside_worktree.text;
    EXPECT_EQ(outside_worktree.text, "main checkout only\n");

    const auto unrelated_cwd = fx.tmp_dir / "unregistered-root";
    write_text(unrelated_cwd / "unknown.md", "unknown\n");
    auto unrelated = cpr::Get(
        cpr::Url{fx.url("/api/files/content")},
        cpr::Parameters{
            {"cwd", acecode::path_to_utf8(unrelated_cwd)},
            {"path", "unknown.md"},
        });
    ASSERT_EQ(unrelated.status_code, 200) << unrelated.text;
    EXPECT_EQ(unrelated.text, "unknown\n");
}

// 首条消息创建 worktree 时,前端必须从 202 响应立即拿到真实路径；不能等下一次
// session list 刷新,否则这一轮生成的文档链接仍会按主工作区 cwd 解析。
TEST(WebServerHttp, FirstWorktreeMessageReturnsCreatedWorkingRoot) {
    if (!acecode::worktree::run_git({"--version"}, "").ok()) {
        GTEST_SKIP() << "git not available on this machine";
    }

    WebServerFixture fx;
    ASSERT_TRUE(acecode::worktree::run_git({"init", "-b", "main"}, fx.cwd).ok());
    ASSERT_TRUE(acecode::worktree::run_git(
        {"config", "user.email", "t@acecode.local"}, fx.cwd).ok());
    ASSERT_TRUE(acecode::worktree::run_git(
        {"config", "user.name", "acecode-test"}, fx.cwd).ok());
    write_text(fx.cwd_dir / "README.md", "worktree response fixture\n");
    ASSERT_TRUE(acecode::worktree::run_git({"add", "."}, fx.cwd).ok());
    ASSERT_TRUE(acecode::worktree::run_git(
        {"commit", "-m", "initial fixture"}, fx.cwd).ok());

    auto created = cpr::Post(
        cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto sid = json::parse(created.text)["session_id"].get<std::string>();

    auto queued = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + url_encode_component(sid) + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({
            "text":"create a worktree document",
            "worktree":{"create":true,"base":"main"}
        })"});
    ASSERT_EQ(queued.status_code, 202) << queued.text;
    const auto response = json::parse(queued.text);
    EXPECT_TRUE(response["queued"].get<bool>());
    ASSERT_TRUE(response.contains("worktree"));
    EXPECT_EQ(response["worktree"]["name"], "ses-" + sid);
    EXPECT_EQ(response["worktree"]["branch"], "worktree-ses-" + sid);
    const auto worktree_path = response["worktree"]["path"].get<std::string>();
    EXPECT_FALSE(worktree_path.empty());
    EXPECT_TRUE(std::filesystem::exists(path_from_utf8(worktree_path) / ".git"));

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    EXPECT_EQ(entry->cwd, fx.cwd);
    EXPECT_EQ(entry->sm->active_worktree().worktree_path, worktree_path);
}

TEST(WebServerHttp, LoopSessionListIncludesOriginWhileActiveAndAfterDestroy) {
    WebServerFixture fx;
    acecode::SessionOptions options;
    options.preset_session_id = "loop-session-list";
    options.loop_execution = true;
    options.loop_id = "loop-1";
    options.loop_run_id = "run-1";
    const auto sid = fx.registry->create(options);
    ASSERT_EQ(sid, "loop-session-list");

    auto find_session = [&](const json& sessions) {
        return std::find_if(sessions.begin(), sessions.end(), [&](const auto& item) {
            return item.value("id", std::string{}) == sid;
        });
    };

    auto list = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(list.status_code, 200) << list.text;
    auto sessions = json::parse(list.text);
    auto found = find_session(sessions);
    ASSERT_NE(found, sessions.end());
    EXPECT_TRUE((*found)["active"].get<bool>());
    ASSERT_TRUE(found->contains("loop_execution"));
    EXPECT_EQ((*found)["loop_execution"]["loop_id"], "loop-1");
    EXPECT_EQ((*found)["loop_execution"]["run_id"], "run-1");

    auto entry = fx.registry->acquire(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    EXPECT_EQ(entry->sm->ensure_active_session_id(), sid);
    entry.reset();
    fx.registry->destroy(sid);

    list = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(list.status_code, 200) << list.text;
    sessions = json::parse(list.text);
    found = find_session(sessions);
    ASSERT_NE(found, sessions.end());
    EXPECT_FALSE((*found)["active"].get<bool>());
    ASSERT_TRUE(found->contains("loop_execution"));
    EXPECT_EQ((*found)["loop_execution"]["loop_id"], "loop-1");
    EXPECT_EQ((*found)["loop_execution"]["run_id"], "run-1");
}

// A search releases deferred warmup immediately; discovery remains progressive.
static cpr::Response completed_user_message_search(WebServerFixture& fx, const std::string& query) {
    cpr::Response response;
    const auto request_id = acecode::generate_uuid();
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
        response = cpr::Get(cpr::Url{fx.url("/api/session-search/user-messages")},
            cpr::Parameters{{"q", query}, {"request_id", request_id}});
        if (response.status_code != 200) return response;
        if (json::parse(response.text)["progress"].value("complete", false)) return response;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);
    ADD_FAILURE() << "search did not complete: " << response.text;
    return response;
}

TEST(WebServerHttp, SessionUserMessageSearchFindsTextAndAttachmentNames) {
    WebServerFixture fx;
    const std::string search_project_dir =
        (fx.projects_dir / acecode::compute_cwd_hash(fx.cwd)).string();

    const std::string sid = "20260708-000000-0abc";
    acecode::ChatMessage user;
    user.role = "user";
    user.content = "请帮我设计 sqlite索引 的方案";
    user.uuid = "u1";
    acecode::ChatMessage hidden;
    hidden.role = "user";
    hidden.content = "quarterly-secret";
    hidden.metadata = json{{"hidden_goal_context", true}};
    acecode::ChatMessage attachment;
    attachment.role = "user";
    attachment.content = "";
    attachment.uuid = "u2";
    attachment.content_parts = json::array({
        json{{"type", "file"},
             {"attachment", json{{"id", "att1"},
                                  {"name", "report-final.pdf"},
                                  {"path", "C:/private/report-final.pdf"}}}},
    });
    acecode::SessionStorage::write_messages(
        acecode::SessionStorage::session_path(search_project_dir, sid),
        {user, hidden, attachment});

    acecode::SessionMeta meta;
    meta.id = sid;
    meta.cwd = fx.cwd;
    meta.created_at = "2026-07-08T00:00:00Z";
    meta.updated_at = "2026-07-08T00:01:00Z";
    meta.message_count = 3;
    meta.turn_count = 2;
    meta.title = "unrelated title";
    meta.summary = "unrelated summary";
    acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(search_project_dir, sid), meta);

    auto text = completed_user_message_search(fx, "sqlite索引");
    ASSERT_EQ(text.status_code, 200) << text.text;
    auto text_body = json::parse(text.text);
    ASSERT_TRUE(text_body["matches"].is_array());
    ASSERT_EQ(text_body["matches"].size(), 1u);
    EXPECT_EQ(text_body["matches"][0]["id"], sid);
    EXPECT_EQ(text_body["matches"][0]["workspace_hash"], acecode::compute_cwd_hash(fx.cwd));
    EXPECT_TRUE(text_body["matches"][0].contains("search_match"));
    EXPECT_NE(text_body["matches"][0]["search_match"]["snippet"].get<std::string>().find("sqlite索引"),
              std::string::npos);
    EXPECT_FALSE(text_body["matches"][0].contains("messages"));

    auto file = completed_user_message_search(fx, "report-final");
    ASSERT_EQ(file.status_code, 200) << file.text;
    auto file_body = json::parse(file.text);
    ASSERT_EQ(file_body["matches"].size(), 1u);
    ASSERT_TRUE(file_body["matches"][0]["search_match"]["attachments"].is_array());
    ASSERT_EQ(file_body["matches"][0]["search_match"]["attachments"].size(), 1u);
    EXPECT_EQ(file_body["matches"][0]["search_match"]["attachments"][0], "report-final.pdf");
    EXPECT_EQ(file_body["matches"][0]["search_match"]["snippet"].get<std::string>().find("C:/private"),
              std::string::npos);

    auto hidden_result = completed_user_message_search(fx, "quarterly-secret");
    ASSERT_EQ(hidden_result.status_code, 200) << hidden_result.text;
    EXPECT_TRUE(json::parse(hidden_result.text)["matches"].empty());
}

TEST(WebServerHttp, SessionUserMessageSearchReturnsNoMatchesForEmptyQuery) {
    WebServerFixture fx;
    auto empty = completed_user_message_search(fx, "   ");
    ASSERT_EQ(empty.status_code, 200) << empty.text;
    auto body = json::parse(empty.text);
    ASSERT_TRUE(body["matches"].is_array());
    EXPECT_TRUE(body["matches"].empty());
}

// 回归:Crow 的 url_params.get() 返回值已做过一次 URL decode('+'→空格、
// %xx 解码)。修复前路由里又手写 decode 了一遍,查询里的字面 '+' 被二次
// 解码成空格("C++"→"C  ")、'%' 序列被错误展开,内容明明存在却搜不到。
TEST(WebServerHttp, SessionUserMessageSearchKeepsLiteralPlusAndPercent) {
    WebServerFixture fx;
    const std::string search_project_dir =
        (fx.projects_dir / acecode::compute_cwd_hash(fx.cwd)).string();

    const std::string sid = "20260708-000001-0abd";
    acecode::ChatMessage user;
    user.role = "user";
    user.content = "帮我优化 C++ 模板,目标覆盖率 95%";
    user.uuid = "u1";
    acecode::SessionStorage::write_messages(
        acecode::SessionStorage::session_path(search_project_dir, sid), {user});

    acecode::SessionMeta meta;
    meta.id = sid;
    meta.cwd = fx.cwd;
    meta.created_at = "2026-07-08T00:00:00Z";
    meta.updated_at = "2026-07-08T00:01:00Z";
    meta.message_count = 1;
    meta.turn_count = 1;
    meta.title = "unrelated title";
    acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(search_project_dir, sid), meta);

    // cpr 会把 "C++" 编码为 q=C%2B%2B,服务端只应 decode 一次。
    auto plus = completed_user_message_search(fx, "C++");
    ASSERT_EQ(plus.status_code, 200) << plus.text;
    ASSERT_EQ(json::parse(plus.text)["matches"].size(), 1u)
        << "字面 '+' 被二次解码成空格,导致查询不命中";

    auto percent = completed_user_message_search(fx, "95%");
    ASSERT_EQ(percent.status_code, 200) << percent.text;
    ASSERT_EQ(json::parse(percent.text)["matches"].size(), 1u)
        << "字面 '%' 被二次解码,导致查询不命中";
}

TEST(WebServerHttp, GlobalSessionSearchIncludesHiddenAndMarkerlessProjects) {
    WebServerFixture fx;

    const auto hidden_cwd_path = fx.tmp_dir / "global-hidden-cwd";
    const auto markerless_cwd_path = fx.tmp_dir / "global-markerless-cwd";
    const auto broken_cwd_path = fx.tmp_dir / "global-broken-index-cwd";
    std::filesystem::create_directories(hidden_cwd_path);
    std::filesystem::create_directories(markerless_cwd_path);
    std::filesystem::create_directories(broken_cwd_path);
    const std::string hidden_cwd = hidden_cwd_path.string();
    const std::string markerless_cwd = markerless_cwd_path.string();
    const std::string broken_cwd = broken_cwd_path.string();
    const std::string hidden_hash = acecode::compute_cwd_hash(hidden_cwd);
    const std::string markerless_hash = acecode::compute_cwd_hash(markerless_cwd);
    const std::string broken_hash = acecode::compute_cwd_hash(broken_cwd);
    const auto hidden_project = fx.projects_dir / hidden_hash;
    const auto markerless_project = fx.projects_dir / markerless_hash;
    const auto broken_project = fx.projects_dir / broken_hash;
    std::filesystem::create_directories(hidden_project);
    std::filesystem::create_directories(markerless_project);
    std::filesystem::create_directories(broken_project);
    write_text(hidden_project / "workspace.json", json{
        {"cwd", hidden_cwd},
        {"name", "Hidden Search Project"},
        {"desktop_visible", false},
    }.dump());

    auto seed = [](const std::filesystem::path& project,
                   const std::string& cwd,
                   const std::string& id,
                   const std::string& updated_at,
                   bool archived = false,
                   const std::string& parent = std::string{}) {
        acecode::SessionMeta meta;
        meta.id = id;
        meta.cwd = cwd;
        meta.created_at = updated_at;
        meta.updated_at = updated_at;
        meta.title = "title-" + id;
        meta.summary = "summary-" + id;
        meta.message_count = 1;
        meta.turn_count = 1;
        meta.archived = archived;
        meta.parent_session_id = parent;
        ASSERT_TRUE(acecode::SessionStorage::write_meta(
            acecode::SessionStorage::meta_path(project.string(), id), meta));
    };

    const std::string hidden_id = "global-hidden-session";
    const std::string markerless_id = "global-markerless-session";
    seed(hidden_project, hidden_cwd, hidden_id, "2026-08-20T01:00:00Z");
    seed(markerless_project, markerless_cwd, markerless_id, "2026-08-20T02:00:00Z");
    seed(hidden_project, hidden_cwd, "global-archived", "2026-08-20T03:00:00Z", true);
    seed(hidden_project, hidden_cwd, "global-child", "2026-08-20T04:00:00Z", false,
         hidden_id);

    acecode::ChatMessage hidden_message;
    hidden_message.role = "user";
    hidden_message.content = "global-hidden-content-needle";
    acecode::SessionStorage::write_messages(
        acecode::SessionStorage::session_path(hidden_project.string(), hidden_id),
        {hidden_message});

    // One project has a valid session but an unusable derived SQLite index.
    // Its failure must not suppress matches from other projects.
    seed(broken_project, broken_cwd, "global-broken-index", "2026-08-20T05:00:00Z");
    acecode::ChatMessage broken_message;
    broken_message.role = "user";
    broken_message.content = "unrelated broken project content";
    acecode::SessionStorage::write_messages(
        acecode::SessionStorage::session_path(
            broken_project.string(), "global-broken-index"),
        {broken_message});
    std::filesystem::create_directories(
        broken_project / "user_message_search.sqlite3");

    auto preflight = cpr::Options(
        cpr::Url{fx.url("/api/session-search/sessions")},
        cpr::Header{{"Origin", "http://localhost:5173"},
                    {"Access-Control-Request-Method", "GET"}});
    EXPECT_EQ(preflight.status_code, 204);

    cpr::Response response;
    json body;
    const auto catalog_deadline = std::chrono::steady_clock::now() + 3s;
    do {
        response = cpr::Get(
            cpr::Url{fx.url("/api/session-search/sessions")},
            cpr::Parameters{{"request_id", "hidden-catalog-smoke"}});
        ASSERT_EQ(response.status_code, 200) << response.text;
        body = json::parse(response.text);
        if (body["progress"].value("complete", false)) break;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < catalog_deadline);
    ASSERT_TRUE(body["progress"].value("complete", false)) << response.text;
    ASSERT_TRUE(body["sessions"].is_array());
    ASSERT_TRUE(body["errors"].is_array());
    auto find_session = [&](const std::string& id) {
        return std::find_if(
            body["sessions"].begin(), body["sessions"].end(),
            [&](const auto& item) {
                return item.value("id", std::string{}) == id;
            });
    };

    const auto hidden = find_session(hidden_id);
    ASSERT_NE(hidden, body["sessions"].end());
    EXPECT_EQ((*hidden)["workspace_hash"], hidden_hash);
    EXPECT_EQ((*hidden)["workspaceName"], "Hidden Search Project");
    EXPECT_EQ((*hidden)["workspace_cwd"], hidden_cwd);
    EXPECT_FALSE((*hidden)["workspace_visible"].get<bool>());

    const auto markerless = find_session(markerless_id);
    ASSERT_NE(markerless, body["sessions"].end());
    EXPECT_EQ((*markerless)["workspace_hash"], markerless_hash);
    EXPECT_EQ((*markerless)["workspace_cwd"], markerless_cwd);
    EXPECT_FALSE((*markerless)["workspace_visible"].get<bool>());
    EXPECT_EQ(find_session("global-archived"), body["sessions"].end());
    EXPECT_EQ(find_session("global-child"), body["sessions"].end());

    auto visible_workspaces = cpr::Get(cpr::Url{fx.url("/api/workspaces")});
    ASSERT_EQ(visible_workspaces.status_code, 200) << visible_workspaces.text;
    for (const auto& workspace : json::parse(visible_workspaces.text)) {
        EXPECT_NE(workspace.value("hash", std::string{}), hidden_hash);
        EXPECT_NE(workspace.value("hash", std::string{}), markerless_hash);
    }

    cpr::Response content;
    json content_body;
    const auto content_deadline = std::chrono::steady_clock::now() + 3s;
    do {
        content = cpr::Get(
            cpr::Url{fx.url("/api/session-search/user-messages")},
            cpr::Parameters{{"q", "global-hidden-content-needle"}, {"limit", "10"},
                            {"request_id", "hidden-content-smoke"}});
        ASSERT_EQ(content.status_code, 200) << content.text;
        content_body = json::parse(content.text);
        if (content_body["progress"].value("complete", false)) {
            break;
        }
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < content_deadline);

    ASSERT_TRUE(content_body["progress"].value("complete", false)) << content.text;
    ASSERT_TRUE(content_body["matches"].is_array()) << content.text;
    const auto& matches = content_body["matches"];
    ASSERT_EQ(matches.size(), 1u) << content.text;
    EXPECT_EQ(matches[0]["id"], hidden_id);
    EXPECT_EQ(matches[0]["workspace_hash"], hidden_hash);
    EXPECT_FALSE(matches[0]["workspace_visible"].get<bool>());

    // Markerless session metadata is also sufficient for safe read-only
    // workspace resolution; the configured test storage root is intentionally
    // separate from SessionStorage's real root, so this list is empty.
    auto markerless_scoped = cpr::Get(cpr::Url{
        fx.url("/api/workspaces/" + markerless_hash + "/sessions")});
    EXPECT_EQ(markerless_scoped.status_code, 200) << markerless_scoped.text;
}

TEST(WebServerHttp, HiddenWorkspaceSearchResultResumesWithoutBecomingVisible) {
    WebServerFixture fx;
    const auto hidden_cwd_path = fx.tmp_dir / "resumable-hidden-cwd";
    std::filesystem::create_directories(hidden_cwd_path);
    const std::string hidden_cwd = hidden_cwd_path.string();
    const std::string hidden_hash = acecode::compute_cwd_hash(hidden_cwd);
    const auto catalog_project = fx.projects_dir / hidden_hash;
    std::filesystem::create_directories(catalog_project);
    const auto marker_path = catalog_project / "workspace.json";
    write_text(marker_path, json{
        {"cwd", hidden_cwd},
        {"name", "Resumable Hidden"},
        {"desktop_visible", false},
    }.dump());

    const std::string sid = "global-hidden-resume";
    acecode::SessionMeta meta;
    meta.id = sid;
    meta.cwd = hidden_cwd;
    meta.created_at = "2026-08-20T06:00:00Z";
    meta.updated_at = meta.created_at;
    meta.title = "Resume hidden search result";
    meta.summary = "hidden resume";
    meta.message_count = 1;
    meta.turn_count = 1;
    ASSERT_TRUE(acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(catalog_project.string(), sid), meta));

    const auto runtime_project = path_from_utf8(
        acecode::SessionStorage::get_project_dir(hidden_cwd));
    RemoveTreeOnExit cleanup{runtime_project};
    std::filesystem::remove_all(runtime_project);
    std::filesystem::create_directories(runtime_project);
    ASSERT_TRUE(acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(runtime_project.string(), sid), meta));
    acecode::ChatMessage message;
    message.role = "user";
    message.content = "resume this hidden conversation";
    acecode::SessionStorage::write_messages(
        acecode::SessionStorage::session_path(runtime_project.string(), sid),
        {message});

    cpr::Response catalog;
    json catalog_body;
    const auto catalog_deadline = std::chrono::steady_clock::now() + 3s;
    do {
        catalog = cpr::Get(
            cpr::Url{fx.url("/api/session-search/sessions")},
            cpr::Parameters{{"request_id", "hidden-resume-smoke"}});
        ASSERT_EQ(catalog.status_code, 200) << catalog.text;
        catalog_body = json::parse(catalog.text);
        if (catalog_body["progress"].value("complete", false)) break;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < catalog_deadline);
    ASSERT_TRUE(catalog_body["progress"].value("complete", false)) << catalog.text;
    auto sessions = catalog_body["sessions"];
    auto found = std::find_if(sessions.begin(), sessions.end(), [&](const auto& item) {
        return item.value("id", std::string{}) == sid;
    });
    ASSERT_NE(found, sessions.end());
    EXPECT_FALSE((*found)["workspace_visible"].get<bool>());

    auto resume = cpr::Post(cpr::Url{fx.url(
        "/api/workspaces/" + hidden_hash + "/sessions/" + sid + "/resume")});
    ASSERT_EQ(resume.status_code, 200) << resume.text;
    EXPECT_EQ(json::parse(resume.text)["workspace_hash"], hidden_hash);
    auto entry = fx.registry->acquire(sid);
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->cwd, hidden_cwd);
    EXPECT_EQ(entry->workspace_hash, hidden_hash);
    entry.reset();

    const auto marker = json::parse(read_text(marker_path));
    EXPECT_FALSE(marker["desktop_visible"].get<bool>());
    auto visible_workspaces = cpr::Get(cpr::Url{fx.url("/api/workspaces")});
    ASSERT_EQ(visible_workspaces.status_code, 200) << visible_workspaces.text;
    for (const auto& workspace : json::parse(visible_workspaces.text)) {
        EXPECT_NE(workspace.value("hash", std::string{}), hidden_hash);
    }

    fx.client->destroy_session(sid);
}

TEST(WebServerHttp, IncrementalSessionSearchIsBoundedMinimalPagedAndCancellable) {
    WebServerFixture fx;
    std::vector<std::filesystem::path> seeded_projects;
    for (int i = 0; i < 55; ++i) {
        const auto cwd_path = fx.tmp_dir / ("bounded-search-cwd-" + std::to_string(i));
        std::filesystem::create_directories(cwd_path);
        const std::string cwd = cwd_path.string();
        const std::string hash = acecode::compute_cwd_hash(cwd);
        const auto project = fx.projects_dir / hash;
        std::filesystem::create_directories(project);
        seeded_projects.push_back(project);
        acecode::SessionMeta meta;
        meta.id = "bounded-session-" + std::to_string(i);
        meta.cwd = cwd;
        meta.created_at = "2026-08-23T02:00:" + std::to_string(100 + i) + "Z";
        meta.updated_at = meta.created_at;
        meta.title = "Bounded task " + std::to_string(i);
        meta.summary = "must stay minimal";
        meta.input_draft = "must-not-leak";
        meta.todos.push_back(acecode::TodoItem{
            "todo-1", "secret todo", "pending"});
        ASSERT_TRUE(acecode::SessionStorage::write_meta(
            acecode::SessionStorage::meta_path(project.string(), meta.id), meta));
    }

    cpr::Response first_response;
    json first;
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
        first_response = cpr::Get(
            cpr::Url{fx.url("/api/session-search/sessions")},
            cpr::Parameters{{"request_id", "bounded-http"}, {"limit", "100"}});
        ASSERT_EQ(first_response.status_code, 200) << first_response.text;
        first = json::parse(first_response.text);
        if (first["progress"].value("complete", false)) break;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);

    ASSERT_TRUE(first["progress"].value("complete", false));
    ASSERT_EQ(first["sessions"].size(), 50u);
    ASSERT_TRUE(first["next_cursor"].is_string());
    const auto& item = first["sessions"][0];
    EXPECT_FALSE(item.contains("input_draft"));
    EXPECT_FALSE(item.contains("todos"));
    EXPECT_FALSE(item.contains("token_usage"));
    EXPECT_FALSE(item.contains("permission_mode"));
    EXPECT_TRUE(item.contains("id"));
    EXPECT_TRUE(item.contains("workspace_hash"));

    auto second_response = cpr::Get(
        cpr::Url{fx.url("/api/session-search/sessions")},
        cpr::Parameters{{"request_id", "bounded-http"}, {"limit", "50"},
                        {"cursor", first["next_cursor"].get<std::string>()}});
    ASSERT_EQ(second_response.status_code, 200) << second_response.text;
    const auto second = json::parse(second_response.text);
    EXPECT_EQ(second["sessions"].size(), 5u);
    EXPECT_TRUE(second["next_cursor"].is_null());

    auto cancel_first = cpr::Post(cpr::Url{
        fx.url("/api/session-search/requests/bounded-http/cancel")});
    auto cancel_second = cpr::Post(cpr::Url{
        fx.url("/api/session-search/requests/bounded-http/cancel")});
    ASSERT_EQ(cancel_first.status_code, 200) << cancel_first.text;
    ASSERT_EQ(cancel_second.status_code, 200) << cancel_second.text;
    EXPECT_FALSE(json::parse(cancel_first.text)["already_cancelled"].get<bool>());
    EXPECT_TRUE(json::parse(cancel_second.text)["already_cancelled"].get<bool>());

    auto late = cpr::Get(
        cpr::Url{fx.url("/api/session-search/sessions")},
        cpr::Parameters{{"request_id", "bounded-http"}});
    ASSERT_EQ(late.status_code, 200) << late.text;
    const auto late_body = json::parse(late.text);
    EXPECT_TRUE(late_body["sessions"].empty());
    EXPECT_TRUE(late_body["progress"].value("paused", false));
}

// 场景: 已有对话从 composer 选择专家时保持当前 session。端点先验证专家,
// 再把专家 prompt/Skills 与消息放进同一 worker 队列,最终持久化新 binding。
TEST(WebServerHttp, SessionExpertEndpointSwitchesActiveSessionInPlace) {
    WebServerFixture fx;
    acecode::ExpertDraft expert;
    expert.id = "reviewer";
    expert.display_name = "Code Reviewer";
    expert.profession = "Reviewer";
    expert.description = "Reviews active conversations.";
    expert.lead = {
        "lead",
        "Lead Reviewer",
        "Reviewer",
        "Review the current conversation carefully.",
    };
    std::string error;
    ASSERT_TRUE(fx.expert_registry->create_global(expert, &error)) << error;

    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    const auto sid = json::parse(post.text)["session_id"].get<std::string>();
    auto entry = fx.registry->acquire(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    entry->sm->set_input_draft("persist expert endpoint");

    auto put = cpr::Put(cpr::Url{fx.url("/api/sessions/" + sid + "/expert")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{
                            R"({"expert_id":"reviewer","draft_text":"updated draft"})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    const auto payload = json::parse(put.text);
    EXPECT_EQ(payload["id"], "reviewer");
    EXPECT_EQ(payload["display_name"], "Code Reviewer");
    EXPECT_EQ(payload["expert"]["id"], "reviewer");
    EXPECT_TRUE(payload["accepted"].get<bool>());
    const bool applied_in_response = payload["applied"].get<bool>();
    EXPECT_EQ(payload["queued"].get<bool>(), !applied_in_response);
    EXPECT_EQ(payload["pending"].get<bool>(), !applied_in_response);
    EXPECT_FALSE(payload["busy"].get<bool>());
    EXPECT_EQ(payload["effective_boundary"],
              applied_in_response ? "applied" : "queued_control");
    EXPECT_GT(payload["control_sequence"].get<std::uint64_t>(), 0u);
    EXPECT_EQ(payload["receipt"]["sequence"],
              payload["control_sequence"]);
    EXPECT_EQ(payload["receipt"]["expert_id"], "reviewer");
    EXPECT_EQ(payload["receipt"]["applied"], applied_in_response);
    EXPECT_EQ(payload["receipt"]["state"],
              applied_in_response ? "applied" : "queued");
    EXPECT_EQ(payload["draft_text"], "updated draft");

    bool applied = false;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        auto active = fx.registry->list_active();
        if (active.size() == 1 && active.front().expert_id == "reviewer") {
            applied = true;
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    ASSERT_TRUE(applied);
    EXPECT_EQ(entry->sm->current_input_draft(), "updated draft");
    const auto meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid));
    EXPECT_EQ(meta.expert_id, "reviewer");
    EXPECT_EQ(meta.input_draft, "updated draft");

    auto invalid = cpr::Put(
        cpr::Url{fx.url("/api/sessions/" + sid + "/expert")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{
            R"({"expert_id":"missing","draft_text":"must not apply"})"});
    EXPECT_EQ(invalid.status_code, 400) << invalid.text;
    EXPECT_EQ(entry->sm->current_expert_id(), "reviewer");
    EXPECT_EQ(entry->sm->current_input_draft(), "updated draft");

    auto invalid_draft = cpr::Put(
        cpr::Url{fx.url("/api/sessions/" + sid + "/expert")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"expert_id":"reviewer","draft_text":42})"});
    EXPECT_EQ(invalid_draft.status_code, 400) << invalid_draft.text;
    EXPECT_EQ(entry->sm->current_input_draft(), "updated draft");

    ASSERT_TRUE(entry->expert.has_value());
    const auto* retained_expert = &*entry->expert;
    const auto retained_policy = entry->tool_capability_policy;
    auto detached = cpr::Delete(
        cpr::Url{fx.url("/api/sessions/" + sid + "/expert")});
    ASSERT_EQ(detached.status_code, 200) << detached.text;
    const auto detached_payload = json::parse(detached.text);
    EXPECT_TRUE(detached_payload["detached"].get<bool>());
    EXPECT_TRUE(detached_payload["context_retained"].get<bool>());
    EXPECT_EQ(detached_payload["expert_id"], "");
    EXPECT_TRUE(entry->expert_id.empty());
    EXPECT_TRUE(entry->sm->current_expert_id().empty());
    EXPECT_EQ(entry->sm->current_input_draft(), "updated draft");
    ASSERT_TRUE(entry->expert.has_value());
    EXPECT_EQ(&*entry->expert, retained_expert);
    EXPECT_EQ(entry->tool_capability_policy.builtin_tools,
              retained_policy.builtin_tools);
    EXPECT_EQ(entry->tool_capability_policy.mcp_servers,
              retained_policy.mcp_servers);
    const auto detached_meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid));
    EXPECT_TRUE(detached_meta.expert_id.empty());
    EXPECT_EQ(detached_meta.input_draft, "updated draft");

    auto unknown = cpr::Put(
        cpr::Url{fx.url("/api/sessions/missing-session/expert")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"expert_id":"reviewer"})"});
    EXPECT_EQ(unknown.status_code, 404) << unknown.text;

    auto unknown_detach = cpr::Delete(
        cpr::Url{fx.url("/api/sessions/missing-session/expert")});
    EXPECT_EQ(unknown_detach.status_code, 404) << unknown_detach.text;
}

TEST(WebServerHttp, BusyExpertSwitchAppliesDraftAtTheSameQueueBoundary) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    std::string error;
    auto reviewer = acecode::ExpertDraft{};
    reviewer.id = "reviewer";
    reviewer.display_name = "Reviewer";
    reviewer.lead = {
        "lead", "Reviewer", "Review", "Review the current request.",
    };
    auto writer = reviewer;
    writer.id = "writer";
    writer.display_name = "Writer";
    writer.lead.instructions = "Write the requested result.";
    ASSERT_TRUE(fx.expert_registry->create_global(reviewer, &error)) << error;
    ASSERT_TRUE(fx.expert_registry->create_global(writer, &error)) << error;

    auto create = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"expert_id", "reviewer"}}.dump()});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string sid = json::parse(create.text).value("id", "");
    ASSERT_FALSE(sid.empty());
    auto entry = fx.registry->acquire(sid);
    ASSERT_NE(entry, nullptr);
    entry->sm->set_input_draft("reviewer draft");

    auto provider = std::make_shared<BlockingProvider>();
    install_test_provider(*entry, provider);
    auto chat = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", "keep this turn on reviewer"}}.dump()});
    ASSERT_EQ(chat.status_code, 202) << chat.text;
    ASSERT_TRUE(provider->wait_for_started(2s));

    auto put = cpr::Put(
        cpr::Url{fx.url("/api/sessions/" + sid + "/expert")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"expert_id", "writer"},
            {"draft_text", "writer draft"},
        }.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    const auto payload = json::parse(put.text);
    EXPECT_TRUE(payload["accepted"].get<bool>());
    EXPECT_TRUE(payload["queued"].get<bool>());
    EXPECT_TRUE(payload["pending"].get<bool>());
    EXPECT_TRUE(payload["busy"].get<bool>());
    EXPECT_FALSE(payload["applied"].get<bool>());
    EXPECT_EQ(payload["effective_boundary"], "next_turn");
    EXPECT_EQ(payload["receipt"]["state"], "queued");
    EXPECT_EQ(entry->sm->current_expert_id(), "reviewer");
    EXPECT_EQ(entry->sm->current_input_draft(), "reviewer draft");

    provider->release();
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while ((entry->sm->current_expert_id() != "writer" ||
            entry->loop->is_busy()) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_EQ(entry->sm->current_expert_id(), "writer");
    EXPECT_EQ(entry->sm->current_input_draft(), "writer draft");
    const auto persisted = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid));
    EXPECT_EQ(persisted.expert_id, "writer");
    EXPECT_EQ(persisted.input_draft, "writer draft");

    auto clear = cpr::Put(
        cpr::Url{fx.url("/api/sessions/" + sid + "/expert")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"expert_id", "writer"},
            {"draft_text", ""},
        }.dump()});
    ASSERT_EQ(clear.status_code, 200) << clear.text;
    const auto clear_deadline =
        std::chrono::steady_clock::now() + 2s;
    while (!entry->sm->current_input_draft().empty() &&
           std::chrono::steady_clock::now() < clear_deadline) {
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_TRUE(entry->sm->current_input_draft().empty());
}

TEST(WebServerHttp, SessionSlashExpansionHonorsExplicitExpertSkillScope) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    fx.cfg.skills.reuse_opencode = false;
    write_text(
        fx.cwd_dir / ".acecode" / "skills" / "allowed-skill" / "SKILL.md",
        "---\nname: allowed-skill\ndescription: Allowed workflow\n---\n\n"
        "Follow the allowed workflow.\n");
    write_text(
        fx.cwd_dir / ".acecode" / "skills" / "blocked-skill" / "SKILL.md",
        "---\nname: blocked-skill\ndescription: Blocked workflow\n---\n\n"
        "This workflow must not expand.\n");

    acecode::ExpertDraft expert;
    expert.id = "skill-limited";
    expert.display_name = "Skill Limited";
    expert.lead = {
        "lead", "Skill Limited", "Tester", "Use only selected skills.",
    };
    expert.capabilities.skills =
        std::vector<std::string>{"allowed-skill"};
    std::string error;
    ASSERT_TRUE(fx.expert_registry->create_global(expert, &error)) << error;

    auto create = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"expert_id", "skill-limited"}}.dump()});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string sid = json::parse(create.text).value("id", "");
    auto entry = fx.registry->acquire(sid);
    ASSERT_NE(entry, nullptr);
    auto skills = fx.registry->skill_registry_snapshot(sid);
    ASSERT_NE(skills, nullptr);
    EXPECT_TRUE(skills->find("allowed-skill").has_value());
    EXPECT_FALSE(skills->find("blocked-skill").has_value());

    auto submit_and_wait = [&](const std::string& text,
                               std::size_t expected_user_count) {
        auto response = cpr::Post(
            cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"text", text}}.dump()});
        EXPECT_EQ(response.status_code, 202) << response.text;
        const auto deadline =
            std::chrono::steady_clock::now() + 2s;
        while (std::chrono::steady_clock::now() < deadline) {
            std::size_t count = 0;
            for (const auto& message : entry->loop->messages()) {
                if (acecode::is_real_user_message(message)) ++count;
            }
            if (count >= expected_user_count && !entry->loop->is_busy()) {
                break;
            }
            std::this_thread::sleep_for(5ms);
        }
    };
    auto user_messages = [&] {
        std::vector<acecode::ChatMessage> result;
        for (const auto& message : entry->loop->messages()) {
            if (acecode::is_real_user_message(message)) result.push_back(message);
        }
        return result;
    };

    submit_and_wait("/blocked-skill inspect", 1);
    auto users = user_messages();
    ASSERT_GE(users.size(), 1u);
    EXPECT_EQ(users[0].content, "/blocked-skill inspect");
    EXPECT_FALSE(users[0].metadata.contains("display_text"));

    submit_and_wait("/allowed-skill inspect", 2);
    users = user_messages();
    ASSERT_GE(users.size(), 2u);
    EXPECT_NE(users[1].content.find("allowed-skill"),
              std::string::npos);
    EXPECT_NE(users[1].content, "/allowed-skill inspect");
    EXPECT_EQ(users[1].metadata.value("display_text", ""),
              "/allowed-skill inspect");

    // Explicit expert scopes take precedence over global enablement. The
    // policy refresh must keep this session's selected Skill available.
    auto disable = cpr::Put(
        cpr::Url{fx.url(
            "/api/skills/allowed-skill?workspace=" + hash)},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"enabled":false})"});
    ASSERT_EQ(disable.status_code, 200) << disable.text;
    auto refreshed = fx.registry->skill_registry_snapshot(sid);
    ASSERT_EQ(refreshed, skills);
    EXPECT_FALSE(refreshed->list().empty());
    EXPECT_TRUE(refreshed->find("allowed-skill").has_value());
    EXPECT_FALSE(acecode::build_skills_index_context_prompt(
                     refreshed.get(), 128000, true, true)
                     .content.empty());

    submit_and_wait("/allowed-skill after-disable", 3);
    users = user_messages();
    ASSERT_GE(users.size(), 3u);
    EXPECT_NE(users[2].content, "/allowed-skill after-disable");
    EXPECT_EQ(users[2].metadata.value("display_text", ""),
              "/allowed-skill after-disable");
}

// 场景: Web 状态栏/设置页切换权限模式走真实 daemon API,必须立即更新
// 当前 active session 的 PermissionManager,否则 Yolo/Plan 会停留在旧状态。
TEST(WebServerHttp, SessionPermissionModeEndpointUpdatesActiveSession) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto get_initial = cpr::Get(cpr::Url{fx.url("/api/sessions/" + sid + "/permissions")});
    ASSERT_EQ(get_initial.status_code, 200) << get_initial.text;
    EXPECT_EQ(json::parse(get_initial.text)["mode"], "default");

    auto put = cpr::Put(cpr::Url{fx.url("/api/sessions/" + sid + "/permissions")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{R"({"mode":"yolo"})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    EXPECT_EQ(json::parse(put.text)["mode"], "yolo");

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->perm, nullptr);
    EXPECT_EQ(entry->perm->mode(), acecode::PermissionMode::Yolo);
    EXPECT_TRUE(entry->perm->should_auto_allow("bash", false));

    auto meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid));
    EXPECT_EQ(meta.permission_mode, "yolo");

    auto put_plan = cpr::Put(cpr::Url{fx.url("/api/sessions/" + sid + "/permissions")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{R"({"mode":"plan"})"});
    ASSERT_EQ(put_plan.status_code, 200) << put_plan.text;
    EXPECT_EQ(json::parse(put_plan.text)["mode"], "plan");
    EXPECT_EQ(entry->perm->mode(), acecode::PermissionMode::Plan);
    EXPECT_EQ(entry->perm->pre_plan_mode(), acecode::PermissionMode::Yolo);

    meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid));
    EXPECT_EQ(meta.permission_mode, "plan");
    EXPECT_EQ(meta.pre_plan_permission_mode, "yolo");
    EXPECT_TRUE(std::filesystem::exists(entry->sm->current_plan_file_path()));
}

// 场景: 权限模式端点应拒绝未知 mode,避免前端 typo 把 daemon 状态改坏。
TEST(WebServerHttp, SessionPermissionModeRejectsInvalidMode) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto put = cpr::Put(cpr::Url{fx.url("/api/sessions/" + sid + "/permissions")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{R"({"mode":"always"})"});
    EXPECT_EQ(put.status_code, 400) << put.text;
    auto mode = fx.registry->permission_mode(sid);
    ASSERT_TRUE(mode.has_value());
    EXPECT_EQ(*mode, acecode::PermissionMode::Default);
}

// 场景:重启 daemon 后会话还没恢复进内存,前端打开会话时先 GET /permissions
// 读权限。无项目会话(侧栏「任务」)与其它项目的会话,meta 都不在 daemon
// 进程 cwd 的项目目录里。
// 期望:按会话 id 找到它自己的 meta,返回保存的 yolo / auto;带 workspace
// 提示时只在该项目里找,提示指向别的项目就 404。
// 回归:修复前这里只读进程 cwd 的项目目录,两类会话一律 404,前端回退显示
// 「默认权限」—— 用户每次重启都看到权限被重置成默认(运行时其实按 meta 恢复)。
TEST(WebServerHttp, SessionPermissionModeReadsInactiveSessionFromItsOwnProject) {
    WebServerFixture fx;
    const auto permissions_url = [&](const std::string& sid, const std::string& hash = {}) {
        return cpr::Url{fx.url("/api/sessions/" + sid + "/permissions" +
                               (hash.empty() ? std::string{} : "?workspace=" + hash))};
    };
    const auto write_disk_session = [](const std::string& project_dir,
                                       acecode::SessionMeta meta) {
        std::filesystem::create_directories(path_from_utf8(project_dir));
        write_text(path_from_utf8(acecode::SessionStorage::session_path(project_dir, meta.id)),
                   "{\"role\":\"user\",\"content\":\"hello\"}\n");
        return acecode::SessionStorage::write_meta(
            acecode::SessionStorage::meta_path(project_dir, meta.id), meta);
    };

    // 无项目会话:meta 在 no-workspace 缓存下该会话自己的项目目录。
    const std::string task_sid = "20261104-090000-a1b2";
    const std::string task_cwd =
        acecode::no_workspace_session_cwd(task_sid, fx.no_workspace_cache_root.string());
    std::filesystem::create_directories(path_from_utf8(task_cwd));
    const std::string task_project = acecode::SessionStorage::get_project_dir(task_cwd);
    RemoveTreeOnExit task_cleanup{path_from_utf8(task_project)};
    acecode::SessionMeta task_meta;
    task_meta.id = task_sid;
    task_meta.cwd = task_cwd;
    task_meta.no_workspace = true;
    task_meta.permission_mode = "yolo";
    ASSERT_TRUE(write_disk_session(task_project, task_meta));

    // 另一个已注册项目里的会话。
    const auto other_cwd_path = fx.tmp_dir / "other-permission-project";
    std::filesystem::create_directories(other_cwd_path);
    const std::string other_cwd = other_cwd_path.string();
    const auto other_hash =
        fx.workspace_registry->register_new(fx.projects_dir.string(), other_cwd).hash;
    const std::string other_project = acecode::SessionStorage::get_project_dir(other_cwd);
    RemoveTreeOnExit other_cleanup{path_from_utf8(other_project)};
    acecode::SessionMeta other_meta;
    other_meta.id = "20261104-090100-c3d4";
    other_meta.cwd = other_cwd;
    other_meta.permission_mode = "auto";
    ASSERT_TRUE(write_disk_session(other_project, other_meta));

    ASSERT_FALSE(fx.registry->permission_mode(task_sid).has_value());
    ASSERT_FALSE(fx.registry->permission_mode(other_meta.id).has_value());

    auto task = cpr::Get(permissions_url(task_sid));
    ASSERT_EQ(task.status_code, 200) << task.text;
    EXPECT_EQ(json::parse(task.text)["mode"], "yolo");

    auto other = cpr::Get(permissions_url(other_meta.id));
    ASSERT_EQ(other.status_code, 200) << other.text;
    EXPECT_EQ(json::parse(other.text)["mode"], "auto");

    auto hinted = cpr::Get(permissions_url(other_meta.id, other_hash));
    ASSERT_EQ(hinted.status_code, 200) << hinted.text;
    EXPECT_EQ(json::parse(hinted.text)["mode"], "auto");

    auto wrong_hint = cpr::Get(permissions_url(
        other_meta.id, acecode::compute_cwd_hash(fx.cwd)));
    EXPECT_EQ(wrong_hint.status_code, 404) << wrong_hint.text;

    auto unknown = cpr::Get(permissions_url("20261104-090200-e5f6"));
    EXPECT_EQ(unknown.status_code, 404) << unknown.text;
}

// 场景:管理界面的默认权限模式必须持久化到配置,同步 daemon 新会话模板,
// 并让后续新建 session 继承该模式。
TEST(WebServerHttp, DefaultPermissionModeEndpointAppliesToNewSessions) {
    WebServerFixture fx;

    auto initial = cpr::Get(cpr::Url{fx.url("/api/config/default-permission-mode")});
    ASSERT_EQ(initial.status_code, 200) << initial.text;
    EXPECT_EQ(json::parse(initial.text)["mode"], "default");

    auto put = cpr::Put(cpr::Url{fx.url("/api/config/default-permission-mode")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{R"({"mode":"accept-edits"})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    EXPECT_EQ(json::parse(put.text)["mode"], "auto");
    EXPECT_EQ(fx.cfg.default_permission_mode, "auto");
    EXPECT_EQ(fx.registry->default_permission_mode(), acecode::PermissionMode::Auto);

    auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{R"({})"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    auto sid = json::parse(created.text)["session_id"].get<std::string>();
    auto mode = fx.registry->permission_mode(sid);
    ASSERT_TRUE(mode.has_value());
    EXPECT_EQ(*mode, acecode::PermissionMode::Auto);
    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    EXPECT_EQ(entry->sm->current_permission_mode(), "auto");

    acecode::ChatMessage msg;
    msg.role = "user";
    msg.content = "persist permission mode";
    entry->sm->on_message(msg);

    auto meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid));
    EXPECT_EQ(meta.permission_mode, "auto");

    std::ifstream ifs(fx.tmp_dir / "config.json");
    ASSERT_TRUE(ifs.is_open());
    auto saved = json::parse(ifs);
    EXPECT_EQ(saved["default_permission_mode"], "auto");
}

// 场景:Desktop/Web 首页状态栏选择的权限模式会作为 create-session 显式输入,
// 覆盖全局默认值并初始化新 session 的 PermissionManager/metadata。
TEST(WebServerHttp, CreateSessionAcceptsExplicitPermissionMode) {
    WebServerFixture fx;

    auto put_default = cpr::Put(cpr::Url{fx.url("/api/config/default-permission-mode")},
                                cpr::Header{{"Content-Type", "application/json"}},
                                cpr::Body{R"({"mode":"yolo"})"});
    ASSERT_EQ(put_default.status_code, 200) << put_default.text;

    auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{R"({"permission_mode":"plan"})"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    auto sid = json::parse(created.text)["session_id"].get<std::string>();

    auto mode = fx.registry->permission_mode(sid);
    ASSERT_TRUE(mode.has_value());
    EXPECT_EQ(*mode, acecode::PermissionMode::Plan);
    EXPECT_EQ(fx.registry->default_permission_mode(), acecode::PermissionMode::Yolo);
    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->perm, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    EXPECT_EQ(entry->perm->pre_plan_mode(), acecode::PermissionMode::Default);
    EXPECT_EQ(entry->sm->current_permission_mode(), "plan");
    EXPECT_EQ(entry->sm->current_pre_plan_permission_mode(), "default");

    acecode::ChatMessage msg;
    msg.role = "user";
    msg.content = "persist explicit permission mode";
    entry->sm->on_message(msg);

    auto meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid));
    EXPECT_EQ(meta.permission_mode, "plan");
    EXPECT_EQ(meta.pre_plan_permission_mode, "default");
}

// 场景:create-session 请求体中的权限模式 typo 不能静默退回 default。
TEST(WebServerHttp, CreateSessionRejectsInvalidExplicitPermissionMode) {
    WebServerFixture fx;

    auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{R"({"permission_mode":"always"})"});
    EXPECT_EQ(created.status_code, 400) << created.text;
    auto body = json::parse(created.text);
    EXPECT_EQ(body["error"], "INVALID_PERMISSION_MODE");
}

// 场景:Web 新建任务页先开了浏览器,页面已按前端预留的会话 id 归属;发送首条消息时
// 带着 session_id 建会话。
// 期望:daemon 沿用这个 id;非法 id(太短、含路径字符、非字符串、超长)返回 400
// INVALID_SESSION_ID;id 已被活跃会话或磁盘上的会话占用返回 409 SESSION_ID_EXISTS,
// 绝不续写已有 transcript,也不会多建出会话。
TEST(WebServerHttp, CreateSessionAdoptsClientReservedSessionId) {
    WebServerFixture fx;
    auto create = [&](const json& body) {
        return cpr::Post(cpr::Url{fx.url("/api/sessions")},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{body.dump()});
    };

    const std::string reserved = "20261110_083015_4f2a";
    auto created = create({{"session_id", reserved}});
    ASSERT_EQ(created.status_code, 201) << created.text;
    EXPECT_EQ(json::parse(created.text)["session_id"], reserved);
    ASSERT_NE(fx.registry->lookup(reserved), nullptr);

    auto active_duplicate = create({{"session_id", reserved}});
    EXPECT_EQ(active_duplicate.status_code, 409) << active_duplicate.text;
    EXPECT_EQ(json::parse(active_duplicate.text)["error"], "SESSION_ID_EXISTS");
    EXPECT_EQ(fx.registry->list_active().size(), 1u);

    // 只在磁盘上的会话(从注册表移除但文件保留)同样算占用。
    auto* entry = fx.registry->lookup(reserved);
    ASSERT_NE(entry, nullptr);
    acecode::ChatMessage msg;
    msg.role = "user";
    msg.content = "persist reserved session";
    entry->sm->on_message(msg);
    ASSERT_EQ(cpr::Delete(cpr::Url{fx.url("/api/sessions/" + reserved)}).status_code, 204);
    ASSERT_TRUE(std::filesystem::exists(path_from_utf8(
        acecode::SessionStorage::meta_path(fx.project_dir, reserved))));
    auto disk_duplicate = create({{"session_id", reserved}});
    EXPECT_EQ(disk_duplicate.status_code, 409) << disk_duplicate.text;
    EXPECT_EQ(json::parse(disk_duplicate.text)["error"], "SESSION_ID_EXISTS");
    EXPECT_EQ(fx.registry->lookup(reserved), nullptr);

    // 下限 8 个字符同时挡掉 CON / NUL 这类 Windows 保留设备名。
    for (const auto& invalid : std::vector<json>{"short", "CON", "../../escape_id",
            "has space id", 42, std::string(65, 'a')}) {
        auto rejected = create({{"session_id", invalid}});
        EXPECT_EQ(rejected.status_code, 400) << rejected.text;
        EXPECT_EQ(json::parse(rejected.text)["error"], "INVALID_SESSION_ID");
    }
    EXPECT_TRUE(fx.registry->list_active().empty());
}

// 触发场景:会话连续发了三次模型请求(磁盘上是增量形式:相同的历史只写一次),
// 轨迹页面取最后两条记录。
// 期望:接口返回的 model_request 已经还原 —— messages 只有 system 消息,
// messages_total 是那次请求实际的消息数,tools 是完整工具表,磁盘上的编码字段
// (messages_base / tools_hash / _h)一个都不外露;并报告前面还有更早的记录。
// 回归:旧实现每次请求把整份历史写一遍,单个会话的轨迹文件到过 6.4 GB,接口又
// 把整份文件读进内存。页面只用系统提示和工具表,所以接口只还原这两样。
TEST(WebServerHttp, TrajectoryRouteRestoresDeltaEncodedRequests) {
    WebServerFixture fx;
    auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{R"({"no_workspace":true})"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto sid = json::parse(created.text)["session_id"].get<std::string>();
    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    EXPECT_EQ(entry->sm->ensure_active_session_id(), sid);

    const json system = {{"role", "system"}, {"content", "system-prompt"}};
    const json tools = json::array({json{{"name", "probe"}}});
    std::vector<std::string> history{system.dump()};
    for (int step = 1; step <= 3; ++step) {
        history.push_back(json{{"role", "user"},
                               {"content", "turn " + std::to_string(step)}}.dump());
        ASSERT_TRUE(entry->sm->record_model_request(
            {{"step_index", step}}, history, tools.dump()));
    }

    auto response = cpr::Get(cpr::Url{
        fx.url("/api/sessions/" + sid + "/trajectory?tail=1&limit=2")});
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto body = json::parse(response.text);
    ASSERT_EQ(body["records"].size(), 2u);
    EXPECT_EQ(body["source"], "recorded");
    EXPECT_EQ(body["recorded_has_older"], true);
    EXPECT_EQ(body["recorded_latest_sequence"], 3);
    EXPECT_EQ(body["diagnostics"]["recorded_skipped_oversize"], false);
    const auto& last = body["records"][1];
    EXPECT_EQ(last["type"], "model_request");
    EXPECT_EQ(last["sequence"], 3);
    EXPECT_EQ(last["payload"]["messages"], json::array({system}));
    EXPECT_EQ(last["payload"]["messages_total"], 4);
    EXPECT_EQ(last["payload"]["tools"], tools);
    EXPECT_FALSE(last["payload"].contains("messages_base"));
    EXPECT_FALSE(last["payload"].contains("tools_hash"));
    EXPECT_EQ(response.text.find("\"_h\""), std::string::npos);
}

// 场景:首页选择"不使用工作区"创建的 session 要出现在兼容会话列表,
// 但不能出现在任何 workspace-scoped 会话列表里。
TEST(WebServerHttp, CreateNoWorkspaceSessionIsListedOutsideWorkspaces) {
    WebServerFixture fx;
    const std::string default_hash = acecode::compute_cwd_hash(fx.cwd);

    auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{R"({"no_workspace":true})"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    auto body = json::parse(created.text);
    const auto sid = body["session_id"].get<std::string>();
    EXPECT_EQ(body["workspace_hash"], "");
    EXPECT_EQ(body["cwd"], "");
    EXPECT_EQ(body["no_workspace"], true);

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    const std::string expected_cwd =
        acecode::no_workspace_session_cwd(sid, fx.no_workspace_cache_root.string());
    EXPECT_TRUE(entry->no_workspace);
    EXPECT_TRUE(entry->workspace_hash.empty());
    EXPECT_EQ(entry->cwd, expected_cwd);
    EXPECT_TRUE(std::filesystem::is_directory(expected_cwd));
    ASSERT_NE(entry->sm, nullptr);
    EXPECT_EQ(entry->sm->ensure_active_session_id(), sid);
    ASSERT_TRUE(entry->sm->record_trajectory_event(
        "model_request", {{"step_index", 1}}, 2000));
    auto trajectory = cpr::Get(cpr::Url{
        fx.url("/api/sessions/" + sid + "/trajectory")});
    ASSERT_EQ(trajectory.status_code, 200) << trajectory.text;
    const auto trajectory_body = json::parse(trajectory.text);
    EXPECT_EQ(trajectory_body["workspace_hash"], "");
    EXPECT_EQ(trajectory_body["no_workspace"], true);
    ASSERT_EQ(trajectory_body["records"].size(), 1u);
    EXPECT_EQ(trajectory_body["records"][0]["type"], "model_request");
    const auto no_workspace_project_dir =
        acecode::SessionStorage::get_project_dir(expected_cwd);
    auto meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(no_workspace_project_dir, sid));
    EXPECT_TRUE(meta.no_workspace);
    EXPECT_EQ(meta.cwd, expected_cwd);
    EXPECT_TRUE(acecode::SessionStorage::list_sessions(fx.project_dir).empty());

    auto compat_list = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(compat_list.status_code, 200) << compat_list.text;
    auto compat = json::parse(compat_list.text);
    auto compat_it = std::find_if(compat.begin(), compat.end(), [&](const auto& item) {
        return item.value("id", std::string{}) == sid;
    });
    ASSERT_NE(compat_it, compat.end());
    EXPECT_EQ((*compat_it)["workspace_hash"], "");
    EXPECT_EQ((*compat_it)["cwd"], "");
    EXPECT_EQ((*compat_it)["no_workspace"], true);

    auto workspace_list = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + default_hash + "/sessions")});
    ASSERT_EQ(workspace_list.status_code, 200) << workspace_list.text;
    auto scoped = json::parse(workspace_list.text);
    EXPECT_TRUE(std::none_of(scoped.begin(), scoped.end(), [&](const auto& item) {
        return item.value("id", std::string{}) == sid;
    }));

    // An active id must not make a wrong workspace-scoped resume look valid.
    auto wrong_resume = cpr::Post(cpr::Url{
        fx.url("/api/workspaces/" + default_hash + "/sessions/" + sid + "/resume")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({})"});
    EXPECT_EQ(wrong_resume.status_code, 404) << wrong_resume.text;
    auto* still_active = fx.registry->lookup(sid);
    ASSERT_NE(still_active, nullptr);
    EXPECT_TRUE(still_active->no_workspace);
    EXPECT_EQ(still_active->cwd, expected_cwd);

    fx.client->destroy_session(sid);
    auto inactive_list = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(inactive_list.status_code, 200) << inactive_list.text;
    auto inactive = json::parse(inactive_list.text);
    auto inactive_it = std::find_if(inactive.begin(), inactive.end(), [&](const auto& item) {
        return item.value("id", std::string{}) == sid;
    });
    ASSERT_NE(inactive_it, inactive.end());
    EXPECT_EQ((*inactive_it)["active"], false);
    EXPECT_EQ((*inactive_it)["workspace_hash"], "");
    EXPECT_EQ((*inactive_it)["cwd"], "");
    EXPECT_EQ((*inactive_it)["no_workspace"], true);

    auto resumed = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/resume")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{R"({})"});
    ASSERT_EQ(resumed.status_code, 200) << resumed.text;
    auto resumed_body = json::parse(resumed.text);
    EXPECT_EQ(resumed_body["workspace_hash"], "");
    EXPECT_EQ(resumed_body["cwd"], "");
    EXPECT_EQ(resumed_body["no_workspace"], true);
    auto* resumed_entry = fx.registry->lookup(sid);
    ASSERT_NE(resumed_entry, nullptr);
    EXPECT_TRUE(resumed_entry->no_workspace);
    EXPECT_EQ(resumed_entry->cwd, expected_cwd);

    std::filesystem::remove_all(no_workspace_project_dir);
}

// 从无工作区会话调用 AI 创建工具后,侧栏使用的接口必须列出新会话。
TEST(WebServerHttp, ToolCreatedNoWorkspaceThreadAppearsInSidebarList) {
    class PersistingClient final : public acecode::LocalSessionClient {
    public:
        explicit PersistingClient(acecode::SessionRegistry& registry)
            : LocalSessionClient(registry), registry_(registry) {}
        bool send_input(const std::string& id, const std::string& text) override {
            auto entry = registry_.acquire(id);
            if (!entry || !entry->sm) return false;
            acecode::ChatMessage message;
            message.role = "user";
            message.content = text;
            entry->sm->on_message(message);
            return true;
        }
    private:
        acecode::SessionRegistry& registry_; // Borrowed; fixture owns both.
    };
    WebServerFixture fx(true, false, {}, true, {}, {}, false, {},
        [](acecode::SessionRegistry& registry) {
            return std::make_unique<PersistingClient>(registry);
        });
    auto deps = std::make_shared<acecode::ThreadToolDeps>();
    deps->service = std::make_shared<acecode::ThreadService>(
        acecode::ThreadService::Deps{fx.registry.get(), fx.client.get()});
    acecode::register_codex_thread_tools(fx.tools, deps);
    acecode::SessionOptions options;
    options.no_workspace = true;
    auto caller = fx.registry->acquire(fx.registry->create(options));
    ASSERT_NE(caller, nullptr);
    const auto caller_project = acecode::SessionStorage::get_project_dir(caller->cwd);
    acecode::ToolContext context;
    context.cwd = caller->cwd;
    context.session_manager = caller->sm.get();
    const auto created = fx.tools.execute("create_thread",
        R"({"prompt":"hello","title":"Created by AI"})", context);
    ASSERT_TRUE(created.success) << created.output;
    const auto body = json::parse(created.output);
    const auto id = body["threadId"].get<std::string>();
    const auto project = acecode::SessionStorage::get_project_dir(body["cwd"]);
    for (bool active : {true, false}) {
        if (!active) fx.client->destroy_session(id);
        const auto response = cpr::Get(cpr::Url{fx.url("/api/sessions?scope=no-workspace")});
        ASSERT_EQ(response.status_code, 200) << response.text;
        const auto rows = json::parse(response.text);
        const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
            return row.value("id", std::string{}) == id;
        });
        ASSERT_NE(found, rows.end());
        EXPECT_EQ((*found)["title"], "Created by AI");
        EXPECT_EQ((*found)["no_workspace"], true);
        EXPECT_EQ((*found)["workspace_hash"], "");
        EXPECT_EQ((*found)["active"], active);
    }
    fx.client->destroy_session(caller->id);
    caller.reset();
    std::filesystem::remove_all(project);
    std::filesystem::remove_all(caller_project);
}

// 场景:会话列表只在规范 JSONL 已经实际落盘时暴露 session_path。
// 活跃与 inactive 列表必须指向同一个由 SessionStorage 生成的文件。
TEST(WebServerHttp, SessionListExposesOnlyExistingCanonicalJsonlPath) {
    WebServerFixture fx;
    const std::string workspace_hash = acecode::compute_cwd_hash(fx.cwd);

    auto created = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + workspace_hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const std::string sid =
        json::parse(created.text)["session_id"].get<std::string>();

    auto find_session = [&](const json& sessions) -> const json* {
        for (const auto& item : sessions) {
            if (item.value("id", std::string{}) == sid) return &item;
        }
        return nullptr;
    };
    auto list_sessions = [&]() {
        auto response = cpr::Get(cpr::Url{
            fx.url("/api/workspaces/" + workspace_hash + "/sessions")});
        EXPECT_EQ(response.status_code, 200) << response.text;
        return json::parse(response.text);
    };

    auto before = list_sessions();
    const json* before_item = find_session(before);
    ASSERT_NE(before_item, nullptr);
    EXPECT_EQ(before_item->value("session_path", std::string{}), "");

    const std::string expected_path =
        acecode::SessionStorage::session_path(fx.project_dir, sid);
    acecode::ChatMessage message;
    message.role = "user";
    message.content = "persisted session";
    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    entry->sm->on_message(message);
    ASSERT_TRUE(std::filesystem::is_regular_file(expected_path));

    auto active = list_sessions();
    const json* active_item = find_session(active);
    ASSERT_NE(active_item, nullptr);
    EXPECT_EQ(active_item->value("session_path", std::string{}), expected_path);

    fx.client->destroy_session(sid);
    auto inactive = list_sessions();
    const json* inactive_item = find_session(inactive);
    ASSERT_NE(inactive_item, nullptr);
    EXPECT_EQ(inactive_item->value("active", true), false);
    EXPECT_EQ(inactive_item->value("session_path", std::string{}), expected_path);
}

TEST(WebServerHttp, WorkspaceSessionListLimitReturnsEnvelope) {
    WebServerFixture fx;
    const std::string workspace_hash = acecode::compute_cwd_hash(fx.cwd);

    auto create = [&]() {
        auto response = cpr::Post(
            cpr::Url{fx.url("/api/workspaces/" + workspace_hash + "/sessions")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{R"({})"});
        EXPECT_EQ(response.status_code, 201) << response.text;
        return json::parse(response.text).value("session_id", std::string{});
    };
    const std::string first = create();
    const std::string second = create();
    ASSERT_FALSE(first.empty());
    ASSERT_FALSE(second.empty());

    auto unlimited = cpr::Get(cpr::Url{
        fx.url("/api/workspaces/" + workspace_hash + "/sessions")});
    ASSERT_EQ(unlimited.status_code, 200) << unlimited.text;
    auto unlimited_body = json::parse(unlimited.text);
    ASSERT_TRUE(unlimited_body.is_array());
    ASSERT_GE(unlimited_body.size(), 2u);

    auto limited = cpr::Get(cpr::Url{
        fx.url("/api/workspaces/" + workspace_hash + "/sessions?limit=1")});
    ASSERT_EQ(limited.status_code, 200) << limited.text;
    auto limited_body = json::parse(limited.text);
    ASSERT_TRUE(limited_body.is_object());
    ASSERT_TRUE(limited_body.contains("sessions"));
    ASSERT_TRUE(limited_body.at("sessions").is_array());
    EXPECT_EQ(limited_body.at("sessions").size(), 1u);
    EXPECT_GE(limited_body.value("total", 0), 2);

    // 截断必须发生在排序之后。旧实现把内存活跃会话和磁盘会话各自成段地
    // push,截断落在这个拼接顺序上 —— 取出来的第一条并不保证是最新那条。
    // 这里不写死是哪个会话(同秒创建时 id 的随机后缀决定先后),只要求
    // 「limit=1 拿到的」与「全量列表的第一条」是同一个。
    ASSERT_FALSE(unlimited_body.empty());
    EXPECT_EQ(limited_body.at("sessions")[0].value("id", std::string{}),
              unlimited_body[0].value("id", std::string{}));

    // 还有没返回的行时 has_more 必须为真:前端据此决定展开时是否补发
    // 一次全量请求。
    EXPECT_TRUE(limited_body.value("has_more", false));

    // limit 大于实际条数:目录被完整读过一遍,total 是精确值,也没有更多。
    auto roomy = cpr::Get(cpr::Url{
        fx.url("/api/workspaces/" + workspace_hash + "/sessions?limit=50")});
    ASSERT_EQ(roomy.status_code, 200) << roomy.text;
    auto roomy_body = json::parse(roomy.text);
    ASSERT_TRUE(roomy_body.is_object());
    EXPECT_FALSE(roomy_body.value("has_more", true));
    EXPECT_TRUE(roomy_body.value("total_exact", false));
    EXPECT_EQ(roomy_body.at("sessions").size(), unlimited_body.size());

    fx.client->destroy_session(first);
    fx.client->destroy_session(second);
}

// 场景:daemon 运行期间 TUI/其它进程改写 config.json 的默认模型和默认
// 权限模式,后续 create-session 必须在解析前观察磁盘新值。
TEST(WebServerHttp, CreateSessionRefreshesExternalDefaultPreferences) {
    WebServerFixture fx;

    acecode::AppConfig disk = fx.cfg;
    acecode::ModelProfile slow;
    slow.name = "slow";
    slow.provider = "copilot";
    slow.model = "gpt-slow";
    disk.saved_models.push_back(slow);
    disk.default_model_name = "slow";
    disk.default_permission_mode = "yolo";
    acecode::save_config(disk, (fx.tmp_dir / "config.json").string());

    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_TRUE(entry->model_binding);
    const auto model_state = entry->model_binding->state_snapshot();
    EXPECT_EQ(model_state.name, "slow");
    EXPECT_EQ(model_state.model, "gpt-slow");
    auto mode = fx.registry->permission_mode(sid);
    ASSERT_TRUE(mode.has_value());
    EXPECT_EQ(*mode, acecode::PermissionMode::Yolo);
    EXPECT_EQ(fx.cfg.default_model_name, "slow");
    EXPECT_EQ(fx.cfg.default_permission_mode, "yolo");
}

// 场景:默认权限模式 API 拒绝非法 mode,且不修改内存配置或新会话模板。
TEST(WebServerHttp, DefaultPermissionModeRejectsInvalidMode) {
    WebServerFixture fx;
    fx.cfg.default_permission_mode = "yolo";
    fx.registry->set_default_permission_mode(acecode::PermissionMode::Yolo);

    auto put = cpr::Put(cpr::Url{fx.url("/api/config/default-permission-mode")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{R"({"mode":"always"})"});
    EXPECT_EQ(put.status_code, 400) << put.text;
    EXPECT_EQ(fx.cfg.default_permission_mode, "yolo");
    EXPECT_EQ(fx.registry->default_permission_mode(), acecode::PermissionMode::Yolo);
}

// Workspace ordering persists independently of the browser origin, and errors
// expose stable codes through the API client's canonical `error` field.
TEST(WebServerHttp, WorkspaceOrderPersistsAndRejectsInvalidOrStaleLists) {
    WebServerFixture fx;
    const auto first = acecode::compute_cwd_hash(fx.cwd);
    const auto second = fx.workspace_registry->register_new(
        fx.projects_dir.string(), (fx.tmp_dir / "other-order-workspace").string()).hash;
    const std::vector<std::string> expected{second, first};
    auto save = [&](const std::string& body) {
        return cpr::Put(cpr::Url{fx.url("/api/workspaces/order")},
                        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body});
    };
    const auto saved = save(json{{"hashes", expected}}.dump());
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    EXPECT_EQ(json::parse(saved.text)["hashes"], expected);

    const auto listed = cpr::Get(cpr::Url{fx.url("/api/workspaces")});
    ASSERT_EQ(listed.status_code, 200) << listed.text;
    const auto workspaces = json::parse(listed.text);
    ASSERT_EQ(workspaces.size(), 2u);
    EXPECT_EQ(workspaces[0]["hash"], second);
    EXPECT_EQ(workspaces[1]["hash"], first);

    for (const std::string raw : {"{broken", "[]", "{}", "{\"hashes\":false}",
                                 "{\"hashes\":[1]}", "{\"hashes\":[\"\"]}"}) {
        const auto invalid = save(raw);
        ASSERT_EQ(invalid.status_code, 400) << raw;
        EXPECT_EQ(json::parse(invalid.text)["error"], "BAD_REQUEST");
        EXPECT_TRUE(json::parse(invalid.text)["message"].is_string());
    }
    EXPECT_EQ(save(json{{"hashes", {first, first}}}.dump()).status_code, 400);
    for (const auto& hashes : std::vector<std::vector<std::string>>{
             {first}, {first, "unknown"}, {}}) {
        const auto conflict = save(json{{"hashes", hashes}}.dump());
        ASSERT_EQ(conflict.status_code, 409) << conflict.text;
        EXPECT_EQ(json::parse(conflict.text)["error"], "WORKSPACE_ORDER_CONFLICT");
        EXPECT_TRUE(json::parse(conflict.text)["message"].is_string());
    }
    acecode::desktop::WorkspaceRegistry restarted;
    restarted.scan(fx.projects_dir.string());
    ASSERT_EQ(restarted.list().size(), 2u);
    EXPECT_EQ(restarted.list()[0].hash, second);
    EXPECT_EQ(restarted.list()[1].hash, first);

    ASSERT_TRUE(restarted.hide(fx.projects_dir.string(), second));
    EXPECT_EQ(save(json{{"hashes", expected}}.dump()).status_code, 409);
    const auto visible = save(json{{"hashes", {first}}}.dump());
    EXPECT_EQ(visible.status_code, 200) << visible.text;
    std::filesystem::create_directory(fx.projects_dir / "workspace_order.json.tmp");
    const auto failed = save(json{{"hashes", {first}}}.dump());
    ASSERT_EQ(failed.status_code, 500) << failed.text;
    EXPECT_EQ(json::parse(failed.text)["error"], "PERSIST_FAILED");
    EXPECT_TRUE(json::parse(failed.text)["message"].is_string());
}

// 场景:「编辑项目」对话框经 PUT /api/workspaces/:hash 保存名称 + 图标 + 附加文件夹。
// 期望:200 返回新 workspace;GET /api/workspaces 带 icon / extra_folders;默认图标
// (icon:null)时字段为 null;缺省 extra_folders 保持原值;非法附加文件夹 400 且不写盘;
// 未知 hash 404。/api/workspaces/order 这条静态路由不被 <string> 路由抢走。
TEST(WebServerHttp, WorkspaceProfileUpdateRoundTrips) {
    WebServerFixture fx;
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto extra = fx.tmp_dir / "extra-folder";
    std::filesystem::create_directories(extra);
    const std::string extra_path = acecode::path_to_utf8(extra);
    auto put = [&](const std::string& target, const json& body) {
        return cpr::Put(cpr::Url{fx.url("/api/workspaces/" + target)},
                        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()});
    };

    const auto saved = put(hash, {{"name", "  renamed  "},
                                  {"icon", {{"id", "music"}, {"color", "blue"}}},
                                  {"extra_folders", {extra_path}}});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    const auto body = json::parse(saved.text);
    EXPECT_EQ(body["name"], "renamed");
    EXPECT_EQ(body["icon"]["id"], "music");
    EXPECT_EQ(body["extra_folders"], json::array({extra_path}));

    const auto listed = json::parse(cpr::Get(cpr::Url{fx.url("/api/workspaces")}).text);
    ASSERT_EQ(listed.size(), 1u);
    EXPECT_EQ(listed[0]["icon"]["color"], "blue");
    EXPECT_EQ(listed[0]["extra_folders"], json::array({extra_path}));

    // 只改名称与图标(恢复默认)时,附加文件夹保持原值。
    const auto reset = put(hash, {{"name", "renamed"}, {"icon", nullptr}});
    ASSERT_EQ(reset.status_code, 200) << reset.text;
    EXPECT_TRUE(json::parse(reset.text)["icon"].is_null());
    EXPECT_EQ(json::parse(reset.text)["extra_folders"], json::array({extra_path}));

    const auto missing = put(hash, {{"name", "renamed"},
        {"extra_folders", {acecode::path_to_utf8(fx.tmp_dir / "does-not-exist")}}});
    ASSERT_EQ(missing.status_code, 400) << missing.text;
    EXPECT_EQ(json::parse(missing.text)["error"], "BAD_REQUEST");
    EXPECT_EQ(fx.workspace_registry->get(hash)->extra_folders,
              (std::vector<std::string>{extra_path}));

    EXPECT_EQ(put(hash, {{"name", ""}}).status_code, 400);
    EXPECT_EQ(put(hash, {{"icon", {{"id", "music"}}}}).status_code, 400);
    EXPECT_EQ(put("ffffffffffffffff", {{"name", "x"}}).status_code, 404);
    EXPECT_EQ(put("..%2F..%2Fescape", {{"name", "x"}}).status_code, 404);

    const auto order = cpr::Put(cpr::Url{fx.url("/api/workspaces/order")},
                                cpr::Header{{"Content-Type", "application/json"}},
                                cpr::Body{json{{"hashes", {hash}}}.dump()});
    EXPECT_EQ(order.status_code, 200) << order.text;
}

// 场景:网页模式(无 Desktop 桥接)在「编辑项目」里点「移除本地项目」。
// 期望:DELETE /api/workspaces/:hash 只把项目从列表隐藏(workspace.json 仍在,
// 附加文件夹等字段保留);未知 hash → 404。
TEST(WebServerHttp, WorkspaceRemoveHidesWithoutDeletingMarker) {
    WebServerFixture fx;
    const auto second = fx.workspace_registry->register_new(
        fx.projects_dir.string(), (fx.tmp_dir / "removable-workspace").string()).hash;

    const auto removed = cpr::Delete(cpr::Url{fx.url("/api/workspaces/" + second)});
    ASSERT_EQ(removed.status_code, 200) << removed.text;
    EXPECT_TRUE(json::parse(removed.text)["ok"].get<bool>());
    const auto listed = json::parse(cpr::Get(cpr::Url{fx.url("/api/workspaces")}).text);
    for (const auto& workspace : listed) EXPECT_NE(workspace["hash"], second);
    EXPECT_TRUE(std::filesystem::exists(fx.projects_dir / second / "workspace.json"));

    EXPECT_EQ(cpr::Delete(cpr::Url{fx.url("/api/workspaces/ffffffffffffffff")}).status_code, 404);
}

// 场景: 共享 daemon 暴露 workspace registry,每个 workspace 有独立 session
// lifecycle endpoint。创建/列表响应必须携带 workspace_hash/cwd。
TEST(WebServerHttp, WorkspaceScopedSessionLifecycle) {
    WebServerFixture fx;
    const std::string default_hash = acecode::compute_cwd_hash(fx.cwd);

    auto get_ws = cpr::Get(cpr::Url{fx.url("/api/workspaces")});
    ASSERT_EQ(get_ws.status_code, 200) << get_ws.text;
    auto ws_list = json::parse(get_ws.text);
    ASSERT_TRUE(ws_list.is_array());
    ASSERT_FALSE(ws_list.empty());
    EXPECT_EQ(ws_list[0]["hash"], default_hash);
    EXPECT_EQ(ws_list[0]["cwd"], fx.cwd);

    auto other_cwd_path = fx.tmp_dir / "other-cwd";
    std::filesystem::create_directories(other_cwd_path);
    const std::string other_cwd = other_cwd_path.string();
    const std::string other_hash = acecode::compute_cwd_hash(other_cwd);
    auto post_ws = cpr::Post(cpr::Url{fx.url("/api/workspaces")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"cwd", other_cwd}}.dump()});
    ASSERT_EQ(post_ws.status_code, 201) << post_ws.text;
    auto ws = json::parse(post_ws.text);
    EXPECT_EQ(ws["hash"], other_hash);
    EXPECT_EQ(ws["cwd"], other_cwd);

    auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + other_hash + "/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    auto created = json::parse(create.text);
    ASSERT_TRUE(created.contains("session_id"));
    EXPECT_EQ(created["workspace_hash"], other_hash);
    EXPECT_EQ(created["cwd"], other_cwd);

    auto list = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + other_hash + "/sessions")});
    ASSERT_EQ(list.status_code, 200) << list.text;
    auto sessions = json::parse(list.text);
    ASSERT_TRUE(sessions.is_array());
    ASSERT_EQ(sessions.size(), 1u);
    EXPECT_EQ(sessions[0]["id"], created["session_id"]);
    EXPECT_EQ(sessions[0]["workspace_hash"], other_hash);
    EXPECT_EQ(sessions[0]["cwd"], other_cwd);
}

TEST(WebServerHttp, WorktreeSessionPreviewUsesExecutionDirectoryAfterResume) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    const auto create = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string id = json::parse(create.text).at("session_id").get<std::string>();
    const auto worktree_dir = fx.cwd_dir / ".acecode" / "worktrees" / ("ses-" + id);
    std::filesystem::create_directories(worktree_dir);
    write_text(worktree_dir / "pelican-bicycle.html", "worktree page");

    auto entry = fx.registry->acquire(id);
    ASSERT_TRUE(entry);
    ASSERT_EQ(entry->sm->ensure_active_session_id(), id);
    acecode::WorktreeSessionInfo worktree;
    worktree.original_cwd = fx.cwd;
    worktree.worktree_path = acecode::path_to_utf8(worktree_dir);
    worktree.worktree_name = "ses-" + id;
    worktree.worktree_branch = "worktree-" + worktree.worktree_name;
    entry->sm->set_active_worktree(worktree);
    entry->loop->set_cwd(worktree.worktree_path);
    acecode::ChatMessage message;
    message.role = "user";
    message.content = "create pelican bicycle page";
    message.uuid = "worktree-user";
    entry->sm->on_message(message);
    entry.reset();

    const auto list = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")});
    ASSERT_EQ(list.status_code, 200) << list.text;
    const auto active = json::parse(list.text);
    ASSERT_EQ(active.size(), 1u);
    EXPECT_EQ(active[0]["cwd"], fx.cwd);
    EXPECT_EQ(active[0]["working_cwd"], worktree.worktree_path);
    EXPECT_EQ(active[0]["worktree"]["path"], worktree.worktree_path);

    cpr::Response catalog_response;
    json catalog;
    const auto catalog_deadline = std::chrono::steady_clock::now() + 3s;
    do {
        catalog_response = cpr::Get(
            cpr::Url{fx.url("/api/session-search/sessions")},
            cpr::Parameters{{"request_id", "worktree-preview-root"}});
        ASSERT_EQ(catalog_response.status_code, 200) << catalog_response.text;
        catalog = json::parse(catalog_response.text);
        if (catalog["progress"].value("complete", false)) break;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < catalog_deadline);
    ASSERT_TRUE(catalog["progress"].value("complete", false)) << catalog_response.text;
    const auto found = std::find_if(catalog["sessions"].begin(),
                                    catalog["sessions"].end(),
                                    [&](const auto& item) {
                                        return item.value("id", std::string{}) == id;
                                    });
    ASSERT_NE(found, catalog["sessions"].end());
    EXPECT_EQ((*found)["cwd"], fx.cwd);
    EXPECT_EQ((*found)["working_cwd"], worktree.worktree_path);
    EXPECT_EQ((*found)["worktree"]["path"], worktree.worktree_path);

    const auto active_resume = cpr::Post(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/" + id + "/resume")});
    ASSERT_EQ(active_resume.status_code, 200) << active_resume.text;
    const auto resumed_active = json::parse(active_resume.text);
    EXPECT_EQ(resumed_active["cwd"], fx.cwd);
    EXPECT_EQ(resumed_active["working_cwd"], worktree.worktree_path);
    EXPECT_EQ(resumed_active["worktree"]["path"], worktree.worktree_path);

    const auto content = cpr::Get(
        cpr::Url{fx.url("/api/files/content")},
        cpr::Parameters{{"cwd", resumed_active["working_cwd"].get<std::string>()},
                        {"path", "pelican-bicycle.html"}});
    ASSERT_EQ(content.status_code, 200) << content.text;
    EXPECT_EQ(content.text, "worktree page");

    fx.registry->destroy(id);
    const auto inactive_list = cpr::Get(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions")});
    ASSERT_EQ(inactive_list.status_code, 200) << inactive_list.text;
    const auto inactive = json::parse(inactive_list.text);
    ASSERT_EQ(inactive.size(), 1u);
    EXPECT_EQ(inactive[0]["cwd"], fx.cwd);
    EXPECT_EQ(inactive[0]["working_cwd"], worktree.worktree_path);
    EXPECT_EQ(inactive[0]["worktree"]["path"], worktree.worktree_path);

    const auto restored = cpr::Post(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/" + id + "/resume")});
    ASSERT_EQ(restored.status_code, 200) << restored.text;
    EXPECT_EQ(json::parse(restored.text)["working_cwd"], worktree.worktree_path);
    EXPECT_EQ(json::parse(restored.text)["worktree"]["path"], worktree.worktree_path);

    const auto global_resume = cpr::Post(cpr::Url{
        fx.url("/api/sessions/" + id + "/resume")});
    ASSERT_EQ(global_resume.status_code, 200) << global_resume.text;
    EXPECT_EQ(json::parse(global_resume.text)["working_cwd"], worktree.worktree_path);

    fx.registry->destroy(id);
    ASSERT_TRUE(std::filesystem::remove(worktree_dir / "pelican-bicycle.html"));
    ASSERT_TRUE(std::filesystem::remove(worktree_dir));
    const auto missing_worktree = cpr::Post(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/" + id + "/resume")});
    ASSERT_EQ(missing_worktree.status_code, 200) << missing_worktree.text;
    const auto recovered = json::parse(missing_worktree.text);
    EXPECT_EQ(recovered["working_cwd"], fx.cwd);
    EXPECT_TRUE(recovered["worktree"].is_null());
}

// 回归(2026-09-11 用户反馈:「新建会话失败:HTTP 500: 500 Internal Server Error」):
// Desktop 目录选择器注册 workspace 用的是正斜杠形态,例如
// `E:/SS项目数据库/SS项目数据库V2.0`。该 cwd 一路以 UTF-8 string 传到
// SessionRegistry::make_entry_locked → load_cwd_model_override(opts.cwd);修复前
// 后者的参数是 std::filesystem::path,MSVC 的隐式 string→path 转换按系统 ANSI
// 代码页 + MB_ERR_INVALID_CHARS 解码 —— `库/` 的字节 `93 2F` 在 GBK(CP936)里
// 0x2F 不是合法尾字节,MultiByteToWideChar 报 1113,构造 path 抛 std::system_error,
// 路由只接 invalid_argument,于是 Crow 回裸 500,daemon 日志里只剩一行
// `workspace registered`。
// 触发场景:注册一个目录名含奇数个 CJK 字符、后面紧跟 `/` 的 workspace,再
// POST 新建会话。
// 期望行为:201,响应里的 cwd 与注册时逐字节相同;列表接口能看到这条会话。
// 注意:该用例只有在系统代码页是 CJK 双字节页(如 zh-CN 的 936)的机器上才会在
// 修复前失败;CI(1252)上修复前后都过 —— 真正跨代码页的哨兵是
// tests/provider/cwd_model_override_test.cpp 里的 hash 一致性用例。
TEST(WebServerHttp, WorkspaceSessionCreateWorksForCjkCwdRegisteredWithForwardSlashes) {
    WebServerFixture fx;
    const std::string cjk_cwd =
        acecode::path_to_utf8_generic(fx.tmp_dir) + "/SS项目数据库/SS项目数据库V2.0";
    std::filesystem::create_directories(path_from_utf8(cjk_cwd));
    const std::string cjk_hash = acecode::compute_cwd_hash(cjk_cwd);
    RemoveTreeOnExit project_cleanup{
        path_from_utf8(acecode::SessionStorage::get_project_dir(cjk_cwd)),
    };

    auto post_ws = cpr::Post(cpr::Url{fx.url("/api/workspaces")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"cwd", cjk_cwd}}.dump()});
    ASSERT_EQ(post_ws.status_code, 201) << post_ws.text;
    EXPECT_EQ(json::parse(post_ws.text)["cwd"], cjk_cwd);

    auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + cjk_hash + "/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    auto created = json::parse(create.text);
    ASSERT_TRUE(created.contains("session_id"));
    EXPECT_EQ(created["workspace_hash"], cjk_hash);
    EXPECT_EQ(created["cwd"], cjk_cwd);

    auto list = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + cjk_hash + "/sessions")});
    ASSERT_EQ(list.status_code, 200) << list.text;
    auto sessions = json::parse(list.text);
    ASSERT_TRUE(sessions.is_array());
    ASSERT_EQ(sessions.size(), 1u);
    EXPECT_EQ(sessions[0]["id"], created["session_id"]);
}

// 场景:SessionClient 的 create / resume 抛出非 invalid_argument 的 std::exception
// (ThrowingSessionClient 模拟 SessionRegistry 深处的运行期异常)。
// 期望行为:四条会话路由(workspace 级 + 兼容级各一对 create/resume)都回 500,
// body 是 JSON `{error, message, cwd}`,message 带上异常原文,cwd 是会话目录 ——
// 前端 toast 直接显示原因,而不是修复前的裸 "500 Internal Server Error"。
TEST(WebServerHttp, SessionRoutesReportEscapedExceptionsAsJson500) {
    WebServerFixture fx(WebServerFixture::SessionClientFactory{
        [](acecode::SessionRegistry& registry)
            -> std::unique_ptr<acecode::LocalSessionClient> {
            return std::make_unique<ThrowingSessionClient>(registry);
        }});
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    const cpr::Header json_header{{"Content-Type", "application/json"}};

    struct Case {
        std::string path;
        std::string error_code;
        std::string message_fragment;
    };
    const std::vector<Case> cases = {
        {"/api/workspaces/" + hash + "/sessions", "SESSION_CREATE_FAILED", "boom: create"},
        {"/api/sessions", "SESSION_CREATE_FAILED", "boom: create"},
        // 无 workspace 归属前置检查的 resume 直达 SessionClient,ThrowingSessionClient
        // 抛异常应被转成带原因的 JSON 500。
        {"/api/sessions/20260911-000000-dead/resume",
         "SESSION_RESUME_FAILED", "boom: resume"},
    };
    for (const auto& c : cases) {
        auto r = cpr::Post(cpr::Url{fx.url(c.path)}, json_header, cpr::Body{R"({})"});
        EXPECT_EQ(r.status_code, 500) << c.path << ": " << r.text;
        EXPECT_NE(r.header["Content-Type"].find("application/json"), std::string::npos)
            << c.path << ": " << r.header["Content-Type"];
        json body;
        ASSERT_NO_THROW(body = json::parse(r.text)) << c.path << ": " << r.text;
        EXPECT_EQ(body.value("error", ""), c.error_code) << c.path;
        EXPECT_NE(body.value("message", "").find(c.message_fragment), std::string::npos)
            << c.path << ": " << r.text;
        EXPECT_EQ(body.value("cwd", ""), fx.cwd) << c.path;
    }

    // 带 workspace 的 resume 对磁盘上不存在的 session 先做归属校验,直接 404
    // (引入自“无工作区会话恢复”改动),不会到达 SessionClient,因此不抛 500。
    auto missing_resume = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions/20260911-000000-dead/resume")},
        json_header, cpr::Body{R"({})"});
    EXPECT_EQ(missing_resume.status_code, 404) << missing_resume.text;
    EXPECT_NE(missing_resume.header["Content-Type"].find("application/json"), std::string::npos)
        << missing_resume.header["Content-Type"];
    json missing_body;
    ASSERT_NO_THROW(missing_body = json::parse(missing_resume.text)) << missing_resume.text;
    EXPECT_EQ(missing_body.value("error", ""), "session not found") << missing_resume.text;
}

// 场景:没有路由级 try/catch 的 handler(DELETE /api/sessions/:id 直接调
// destroy_session)抛 std::exception,走 Crow 的全局 exception_handler。
// 期望行为:修复前 Crow 默认实现回空 body 的 500、原因只写 stderr(Desktop 下是
// NUL);现在回 JSON `{error:"INTERNAL_ERROR", message:<异常原文>}`。
TEST(WebServerHttp, UncaughtRouteExceptionBecomesJson500) {
    WebServerFixture fx(WebServerFixture::SessionClientFactory{
        [](acecode::SessionRegistry& registry)
            -> std::unique_ptr<acecode::LocalSessionClient> {
            return std::make_unique<ThrowingSessionClient>(registry);
        }});

    auto r = cpr::Delete(cpr::Url{fx.url("/api/sessions/20260911-000000-dead")});
    EXPECT_EQ(r.status_code, 500) << r.text;
    EXPECT_NE(r.header["Content-Type"].find("application/json"), std::string::npos)
        << r.header["Content-Type"];
    json body;
    ASSERT_NO_THROW(body = json::parse(r.text)) << r.text;
    EXPECT_EQ(body.value("error", ""), "INTERNAL_ERROR");
    EXPECT_NE(body.value("message", "").find("boom: destroy"), std::string::npos) << r.text;

    // 支持的跨端口客户端必须能读到相同 JSON,而非被浏览器 CORS 拦截。
    const std::string origin = "http://localhost:5173";
    auto cross_origin = cpr::Delete(
        cpr::Url{fx.url("/api/sessions/20260911-000000-dead")},
        cpr::Header{{"Origin", origin}, {"X-ACECode-Token", "smoke-token"}});
    EXPECT_EQ(cross_origin.status_code, 500) << cross_origin.text;
    EXPECT_EQ(response_header(cross_origin, "Access-Control-Allow-Origin"), origin);
    EXPECT_EQ(response_header(cross_origin, "Vary"), "Origin");
    ASSERT_NO_THROW(body = json::parse(cross_origin.text));
    EXPECT_EQ(body.value("error", ""), "INTERNAL_ERROR");
    EXPECT_NE(body.value("message", "").find("boom: destroy"), std::string::npos);
}

TEST(WebServerHttp, WorkspaceHintLoadsInactiveTranscriptFromRequestedProject) {
    WebServerFixture fx;
    const auto other_cwd_path = fx.tmp_dir / "transcript-workspace";
    std::filesystem::create_directories(other_cwd_path);
    const std::string other_cwd = other_cwd_path.string();
    const std::string other_hash = acecode::compute_cwd_hash(other_cwd);

    auto post_workspace = cpr::Post(
        cpr::Url{fx.url("/api/workspaces")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"cwd", other_cwd}}.dump()});
    ASSERT_EQ(post_workspace.status_code, 201) << post_workspace.text;

    const auto other_project_dir =
        acecode::SessionStorage::get_project_dir(other_cwd);
    RemoveTreeOnExit project_cleanup{
        path_from_utf8(other_project_dir),
    };
    acecode::SessionManager writer;
    writer.start_session(other_cwd, "stub", "stub-model");
    acecode::ChatMessage user;
    user.role = "user";
    user.content = "workspace-targeted transcript";
    writer.on_message(user);
    const std::string session_id = writer.current_session_id();
    ASSERT_FALSE(session_id.empty());
    writer.finalize();

    auto response = cpr::Get(cpr::Url{fx.url(
        "/api/sessions/" + session_id +
        "/messages?since=0&workspace=" + other_hash)});
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto payload = json::parse(response.text);
    ASSERT_TRUE(payload.is_object());
    ASSERT_TRUE(payload.contains("messages"));
    ASSERT_EQ(payload["messages"].size(), 1u);
    EXPECT_EQ(
        payload["messages"][0]["content"],
        "workspace-targeted transcript");
}

TEST(WebServerHttp, OpencodeImportRoutesPreviewStartPollAndRejectUnknownWorkspace) {
    auto db_root = std::filesystem::temp_directory_path() /
                   ("acecode_opencode_route_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{db_root};
    const auto db_path = db_root / "opencode.db";

    WebServerFixture fx;
    create_opencode_import_db(db_path, fx.cwd);
    ScopedEnvOverride opencode_db("OPENCODE_DB", acecode::path_to_utf8(db_path));

    auto workspaces_response = cpr::Get(cpr::Url{fx.url("/api/workspaces")});
    ASSERT_EQ(workspaces_response.status_code, 200) << workspaces_response.text;
    auto workspaces = json::parse(workspaces_response.text);
    ASSERT_FALSE(workspaces.empty());
    const std::string hash = workspaces[0]["hash"].get<std::string>();
    const std::string encoded_hash = url_encode_component(hash);

    auto preview = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + encoded_hash + "/opencode-import")});
    ASSERT_EQ(preview.status_code, 200) << preview.text;
    auto preview_json = json::parse(preview.text);
    EXPECT_EQ(preview_json["available"], true);
    EXPECT_EQ(preview_json["count"], 2);
    ASSERT_TRUE(preview_json["sessions"].is_array());
    ASSERT_EQ(preview_json["sessions"].size(), 2u);
    auto archived = std::find_if(preview_json["sessions"].begin(), preview_json["sessions"].end(), [](const auto& session) {
        return session.value("id", std::string{}) == "ses-route-archived";
    });
    ASSERT_NE(archived, preview_json["sessions"].end());
    EXPECT_EQ((*archived)["archived"], true);

    auto unknown_preview = cpr::Get(cpr::Url{fx.url("/api/workspaces/missing/opencode-import")});
    EXPECT_EQ(unknown_preview.status_code, 404);

    auto started = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + encoded_hash + "/opencode-import")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"session_ids", json::array({"ses-route"})}}.dump()});
    ASSERT_EQ(started.status_code, 202) << started.text;
    auto started_json = json::parse(started.text);
    EXPECT_EQ(started_json["total"], 1);
    const std::string job_id = started_json["job_id"].get<std::string>();
    ASSERT_FALSE(job_id.empty());

    json status;
    for (int i = 0; i < 20; ++i) {
        std::this_thread::sleep_for(50ms);
        auto poll = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + encoded_hash +
                                             "/opencode-import/" + url_encode_component(job_id))});
        ASSERT_EQ(poll.status_code, 200) << poll.text;
        status = json::parse(poll.text);
        if (status["state"] == "complete" || status["state"] == "failed") break;
    }
    EXPECT_EQ(status["state"], "complete") << status.dump();
    EXPECT_EQ(status["imported"], 1);
    EXPECT_EQ(status["total"], 1);

    auto sessions_response = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + encoded_hash + "/sessions")});
    ASSERT_EQ(sessions_response.status_code, 200) << sessions_response.text;
    auto session_list = json::parse(sessions_response.text);
    ASSERT_FALSE(session_list.empty());
    EXPECT_EQ(session_list[0]["title"], "Route import");
}

// 场景:workspace 下有 .agent/skills 时,GET /api/commands?workspace=<hash>
// 必须同时返回基础 builtin 命令与该 workspace 的 skill,否则前端输入 `/`
// 只能看到空下拉或看不到 skill。
TEST(WebServerHttp, CommandsEndpointReturnsBuiltinsAndWorkspaceSkills) {
    WebServerFixture fx(true, false, {}, false);
    write_skill_md(fx.cwd_dir / ".agent" / "skills", "api-calculator", "Exact math helper");

    auto workspaces = cpr::Get(cpr::Url{fx.url("/api/workspaces")});
    ASSERT_EQ(workspaces.status_code, 200) << workspaces.text;
    auto ws_list = json::parse(workspaces.text);
    ASSERT_TRUE(ws_list.is_array());
    ASSERT_FALSE(ws_list.empty());
    const auto hash = ws_list[0]["hash"].get<std::string>();

    auto r = cpr::Get(cpr::Url{fx.url("/api/commands?workspace=" + hash)});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);

    ASSERT_TRUE(body.contains("builtins"));
    ASSERT_TRUE(body["builtins"].is_array());
    ASSERT_GE(body["builtins"].size(), 2u);
    EXPECT_EQ(body["builtins"][0]["name"].get<std::string>(), "init");
    EXPECT_EQ(body["builtins"][1]["name"].get<std::string>(), "compact");

    ASSERT_TRUE(body.contains("skills"));
    bool found = false;
    for (const auto& skill : body["skills"]) {
        if (skill["name"].get<std::string>() == "api-calculator") {
            found = true;
            EXPECT_EQ(skill["description"].get<std::string>(), "Exact math helper");
        }
    }
    EXPECT_TRUE(found) << r.text;
}

// 场景:显式空 workspace 查询代表「无工作区」。此时全局 skill 仍应进入
// 斜杠补全,但 daemon 启动 cwd 下的项目 skill 不得泄漏；完全省略查询参数
// 仍保留旧客户端只拿 builtins 的兼容响应。
TEST(WebServerHttp, CommandsEndpointReturnsGlobalSkillsForExplicitNoWorkspace) {
    WebServerFixture fx(true, false, {}, false);
    const auto global_root = fx.tmp_dir / "global-skills";
    write_skill_md(global_root, "api-global-only", "Global helper");
    write_skill_md(fx.cwd_dir / ".agent" / "skills",
                   "api-daemon-project-only", "Project helper");
    fx.cfg.skills.external_dirs = {global_root.string()};

    auto explicit_none = cpr::Get(cpr::Url{fx.url("/api/commands?workspace=")});
    ASSERT_EQ(explicit_none.status_code, 200) << explicit_none.text;
    auto body = json::parse(explicit_none.text);
    ASSERT_TRUE(body.contains("commands"));
    EXPECT_TRUE(body["commands"].empty());
    ASSERT_TRUE(body.contains("skills"));

    bool found_global = false;
    bool found_project = false;
    for (const auto& skill : body["skills"]) {
        const auto name = skill["name"].get<std::string>();
        found_global = found_global || name == "api-global-only";
        found_project = found_project || name == "api-daemon-project-only";
    }
    EXPECT_TRUE(found_global) << explicit_none.text;
    EXPECT_FALSE(found_project) << explicit_none.text;

    auto legacy = cpr::Get(cpr::Url{fx.url("/api/commands")});
    ASSERT_EQ(legacy.status_code, 200) << legacy.text;
    auto legacy_body = json::parse(legacy.text);
    EXPECT_FALSE(legacy_body.contains("commands"));
    EXPECT_FALSE(legacy_body.contains("skills"));
}

// 场景: native folder picker API 只给 Desktop 启动的 daemon 用。standalone
// 默认关闭时必须拒绝,且不能调用 picker callback。
TEST(WebServerHttp, NativeFolderPickerEndpointRejectsWhenDisabled) {
    bool called = false;
    WebServerFixture fx(true, false, [&called]() -> std::optional<std::string> {
        called = true;
        return std::string{"should-not-be-called"};
    });

    auto pick = cpr::Post(cpr::Url{fx.url("/api/workspaces/pick-folder")});
    ASSERT_EQ(pick.status_code, 501) << pick.text;
    auto body = json::parse(pick.text);
    EXPECT_EQ(body["error"], "native folder picker unavailable");
    EXPECT_FALSE(called);
}

// 场景: 用户取消 OS 目录选择器时 route 返回 JSON null,不注册新 workspace。
TEST(WebServerHttp, NativeFolderPickerEndpointReturnsNullOnCancel) {
    bool called = false;
    WebServerFixture fx(true, true, [&called]() -> std::optional<std::string> {
        called = true;
        return std::nullopt;
    });
    const auto before = fx.workspace_registry->list().size();

    auto pick = cpr::Post(cpr::Url{fx.url("/api/workspaces/pick-folder")});
    ASSERT_EQ(pick.status_code, 200) << pick.text;
    EXPECT_EQ(pick.text, "null");
    EXPECT_TRUE(called);
    EXPECT_EQ(fx.workspace_registry->list().size(), before);
}

// 场景: Desktop webapp 模式通过 daemon endpoint 调原生 picker。选中目录后
// daemon 应注册 workspace 并返回与 /api/workspaces 相同的 metadata schema。
TEST(WebServerHttp, NativeFolderPickerEndpointRegistersSelectedFolder) {
    auto picked_path = std::filesystem::temp_directory_path() /
        ("acecode_picked_workspace_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(picked_path);
    RemoveTreeOnExit cleanup{picked_path};

    std::string picked = picked_path.string();
    std::string expected_cwd = picked;
    for (auto& c : expected_cwd) {
        if (c == '\\') c = '/';
    }
    const std::string expected_hash = acecode::compute_cwd_hash(expected_cwd);

    bool called = false;
    WebServerFixture fx(true, true, [&called, picked]() -> std::optional<std::string> {
        called = true;
        return picked;
    });

    auto pick = cpr::Post(cpr::Url{fx.url("/api/workspaces/pick-folder")});
    ASSERT_EQ(pick.status_code, 200) << pick.text;
    EXPECT_TRUE(called);
    auto body = json::parse(pick.text);
    EXPECT_EQ(body["hash"], expected_hash);
    EXPECT_EQ(body["cwd"], expected_cwd);
    EXPECT_EQ(body["available"], true);

    auto get_ws = cpr::Get(cpr::Url{fx.url("/api/workspaces")});
    ASSERT_EQ(get_ws.status_code, 200) << get_ws.text;
    auto workspaces = json::parse(get_ws.text);
    bool found = false;
    for (const auto& ws : workspaces) {
        if (ws.value("hash", "") == expected_hash) {
            found = true;
            EXPECT_EQ(ws["cwd"], expected_cwd);
        }
    }
    EXPECT_TRUE(found);
}

// 场景:新建项目弹窗需要在创建前显示默认位置。该位置是 projects 元数据目录
// 的同级 workspaces,不能把用户源码混进 hash 元数据目录。
TEST(WebServerHttp, ProjectDefaultsExposeSiblingGlobalWorkspaceRoot) {
    WebServerFixture fx;

    auto defaults = cpr::Get(cpr::Url{fx.url("/api/projects/defaults")});
    ASSERT_EQ(defaults.status_code, 200) << defaults.text;
    const auto body = json::parse(defaults.text);
    const auto expected = acecode::path_to_utf8_generic(
        (fx.tmp_dir / "workspaces").lexically_normal());
    EXPECT_EQ(body["parent_dir"], expected);
    EXPECT_FALSE(std::filesystem::exists(fx.tmp_dir / "workspaces"));
}

// 场景:默认位置创建时后端负责安全命名、真正建目录、注册 workspace,并把
// 最终目录名返回给前端。第二次同名不能收养或覆盖已有目录。
TEST(WebServerHttp, CreateProjectNormalizesCreatesRegistersAndRejectsCollision) {
    WebServerFixture fx;
    const json request_body{{"name", " alpha/api:test "}};

    auto created = cpr::Post(cpr::Url{fx.url("/api/projects")},
                             cpr::Body{request_body.dump()},
                             cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto body = json::parse(created.text);
    EXPECT_EQ(body["directory_name"], "alpha-api-test");
    EXPECT_EQ(body["name"], "alpha-api-test");
    EXPECT_EQ(body["sanitized"], true);
    const auto expected_path = fx.tmp_dir / "workspaces" / "alpha-api-test";
    EXPECT_TRUE(std::filesystem::is_directory(expected_path));
    std::error_code equivalent_error;
    EXPECT_TRUE(std::filesystem::equivalent(
        path_from_utf8(body["cwd"].get<std::string>()),
        expected_path,
        equivalent_error)) << equivalent_error.message();

    const auto workspace = fx.workspace_registry->get(
        body["hash"].get<std::string>());
    ASSERT_TRUE(workspace.has_value());
    EXPECT_EQ(workspace->cwd, body["cwd"]);

    auto collision = cpr::Post(cpr::Url{fx.url("/api/projects")},
                               cpr::Body{request_body.dump()},
                               cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(collision.status_code, 409) << collision.text;
    EXPECT_EQ(json::parse(collision.text)["error"], "PROJECT_ALREADY_EXISTS");
    EXPECT_TRUE(std::filesystem::is_directory(expected_path));
}

// 场景:自定义位置必须是已存在的绝对目录。相对路径不能在 daemon cwd 下被
// 悄悄解释,不存在的位置也不能被隐式创建成任意父目录树。
TEST(WebServerHttp, CreateProjectRejectsInvalidCustomParent) {
    WebServerFixture fx;

    auto relative = cpr::Post(cpr::Url{fx.url("/api/projects")},
                              cpr::Body{R"({"name":"demo","parent_dir":"relative"})"},
                              cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(relative.status_code, 400) << relative.text;
    EXPECT_EQ(json::parse(relative.text)["error"],
              "PROJECT_PARENT_ABSOLUTE_REQUIRED");

    const auto missing_path = fx.tmp_dir / "missing-parent";
    auto missing = cpr::Post(cpr::Url{fx.url("/api/projects")},
                             cpr::Body{json{{"name", "demo"},
                                            {"parent_dir", missing_path.string()}}.dump()},
                             cpr::Header{{"Content-Type", "application/json"}});
    ASSERT_EQ(missing.status_code, 400) << missing.text;
    EXPECT_EQ(json::parse(missing.text)["error"], "PROJECT_PARENT_NOT_FOUND");
    EXPECT_FALSE(std::filesystem::exists(missing_path));
}

// 场景: open-in-explorer 端点与 native folder picker 同款门控 —— 回调未注入
// (standalone daemon / 非 desktop 启动)时必须 501,不能有任何副作用。
// 回归: webapp 兼容模式右键菜单「在资源管理器中打开」首次落地(原先只有
// webview bridge 一条通路,Edge app 模式完全不可用)。
TEST(WebServerHttp, OpenInExplorerEndpointRejectsWhenUnavailable) {
    WebServerFixture fx;

    auto r = cpr::Post(cpr::Url{fx.url("/api/open-in-explorer")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{R"({"path":"C:/anywhere"})"});
    ASSERT_EQ(r.status_code, 501) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["error"], "open in explorer unavailable");
}

// 场景: 请求体缺 path(或为空)时 400,回调不能被调用 —— 校验顺序是
// 门控 → 形参 → 执行,空路径不应该走到执行层。
TEST(WebServerHttp, OpenInExplorerEndpointRequiresPath) {
    bool called = false;
    WebServerFixture fx(true, false, {}, true, {},
                        [&called](const std::string&) {
                            called = true;
                            return acecode::desktop::OpenInExplorerResult{true};
                        });

    auto r = cpr::Post(cpr::Url{fx.url("/api/open-in-explorer")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{R"({})"});
    ASSERT_EQ(r.status_code, 400) << r.text;
    EXPECT_FALSE(called);

    auto bad = cpr::Post(cpr::Url{fx.url("/api/open-in-explorer")},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{"not json"});
    ASSERT_EQ(bad.status_code, 400) << bad.text;
    EXPECT_FALSE(called);
}

// 场景: 回调成功 → 200 带实际打开的位置(退到上级文件夹时带 fallback);
// 回调报错 → 400 带原因代号。页面按这两个字段选提示文案,必须原样带回。
TEST(WebServerHttp, OpenInExplorerEndpointForwardsCallbackResult) {
    using acecode::desktop::OpenInExplorerFallback;
    std::string received_path;
    acecode::desktop::OpenInExplorerResult next_result{
        true, "", "", "D:/", OpenInExplorerFallback::Missing};
    WebServerFixture fx(true, false, {}, true, {},
                        [&](const std::string& path) {
                            received_path = path;
                            return next_result;
                        });

    auto ok = cpr::Post(cpr::Url{fx.url("/api/open-in-explorer")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{R"({"path":"D:/proj"})"});
    ASSERT_EQ(ok.status_code, 200) << ok.text;
    EXPECT_EQ(json::parse(ok.text),
              (json{{"ok", true}, {"path", "D:/"}, {"fallback", "missing"}}));
    EXPECT_EQ(received_path, "D:/proj");

    next_result = {false, "mock file manager failure", "launch_failed", "",
                   OpenInExplorerFallback::None};
    auto rejected = cpr::Post(cpr::Url{fx.url("/api/open-in-explorer")},
                              cpr::Header{{"Content-Type", "application/json"}},
                              cpr::Body{R"({"path":"D:/elsewhere"})"});
    ASSERT_EQ(rejected.status_code, 400) << rejected.text;
    EXPECT_EQ(json::parse(rejected.text),
              (json{{"ok", false}, {"code", "launch_failed"},
                    {"error", "mock file manager failure"}}));
}

// 场景:desktop bridge 直接改 workspace.json 后,daemon 的 /api/workspaces
// 需要重新扫描磁盘,否则左侧项目名会被旧的 daemon 内存值覆盖。
TEST(WebServerHttp, WorkspaceListRefreshesExternalRename) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);

    acecode::desktop::WorkspaceRegistry external;
    external.scan(fx.projects_dir.string());
    ASSERT_TRUE(external.set_name(fx.projects_dir.string(), hash, "renamed-from-desktop"));

    auto get_ws = cpr::Get(cpr::Url{fx.url("/api/workspaces")});
    ASSERT_EQ(get_ws.status_code, 200) << get_ws.text;
    auto ws_list = json::parse(get_ws.text);
    ASSERT_TRUE(ws_list.is_array());
    ASSERT_FALSE(ws_list.empty());
    EXPECT_EQ(ws_list[0]["hash"], hash);
    EXPECT_EQ(ws_list[0]["name"], "renamed-from-desktop");
}

// 场景:在非 daemon 启动 cwd 的 workspace 里 fork,新 session 必须用源
// workspace cwd 装回 registry；否则前端切到新 fork 时 WS 会报 unknown session。
TEST(WebServerHttp, ForkWorkspaceSessionResumesInSourceWorkspace) {
    WebServerFixture fx;

    auto other_cwd_path = fx.tmp_dir / "fork-cwd";
    std::filesystem::create_directories(other_cwd_path);
    const std::string other_cwd = other_cwd_path.string();
    const std::string other_hash = acecode::compute_cwd_hash(other_cwd);
    write_text(other_cwd_path / ".acecode" / "skills" / "fork-skill" /
                   "SKILL.md",
               "---\nname: fork-skill\ndescription: Fork skill\n---\n");
    fx.cfg.skills.reuse_opencode = false;

    acecode::ExpertDraft fork_expert;
    fork_expert.id = "fork-expert";
    fork_expert.display_name = "Fork Expert";
    fork_expert.lead = {
        "lead", "Fork Expert", "Tester", "Keep the fork scoped.",
    };
    fork_expert.capabilities.skills =
        std::vector<std::string>{"fork-skill"};
    fork_expert.capabilities.mcp_servers =
        std::vector<std::string>{};
    fork_expert.capabilities.tools =
        std::vector<std::string>{};
    std::string expert_error;
    ASSERT_TRUE(fx.expert_registry->create_global(
        fork_expert, &expert_error, other_cwd)) << expert_error;

    auto post_ws = cpr::Post(cpr::Url{fx.url("/api/workspaces")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"cwd", other_cwd}}.dump()});
    ASSERT_EQ(post_ws.status_code, 201) << post_ws.text;

    auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + other_hash + "/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{json{{"expert_id", "fork-expert"}}.dump()});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string sid = json::parse(create.text)["session_id"].get<std::string>();

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->expert_id, "fork-expert");
    ASSERT_NE(entry->skill_registry, nullptr);
    EXPECT_TRUE(entry->skill_registry->find("fork-skill").has_value());
    ASSERT_TRUE(entry->tool_capability_policy.builtin_tools.has_value());
    EXPECT_TRUE(entry->tool_capability_policy.builtin_tools->empty());
    ASSERT_TRUE(entry->tool_capability_policy.mcp_servers.has_value());
    EXPECT_TRUE(entry->tool_capability_policy.mcp_servers->empty());
    acecode::ChatMessage msg;
    msg.role = "user";
    msg.content = "fork from workspace";
    msg.uuid = "u-workspace-fork";
    entry->loop->push_message(msg);
    entry->sm->on_message(msg);

    auto fork = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/fork")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{json{{"at_message_id", "u-workspace-fork"}}.dump()});
    ASSERT_EQ(fork.status_code, 200) << fork.text;
    auto body = json::parse(fork.text);
    const std::string new_id = body["session_id"].get<std::string>();
    EXPECT_EQ(body["workspace_hash"], other_hash);
    EXPECT_EQ(body["cwd"], other_cwd);

    auto* forked = fx.registry->lookup(new_id);
    ASSERT_NE(forked, nullptr);
    EXPECT_EQ(forked->workspace_hash, other_hash);
    EXPECT_EQ(forked->cwd, other_cwd);
    EXPECT_EQ(forked->expert_id, "fork-expert");
    ASSERT_NE(forked->skill_registry, nullptr);
    EXPECT_TRUE(forked->skill_registry->find("fork-skill").has_value());
    ASSERT_TRUE(forked->tool_capability_policy.builtin_tools.has_value());
    EXPECT_TRUE(forked->tool_capability_policy.builtin_tools->empty());

    // A later explicit resume goes through the same constructor path and must
    // rebuild the persisted expert's Skill and tool scopes.
    fx.registry->destroy(new_id);
    ASSERT_EQ(fx.registry->lookup(new_id), nullptr);
    acecode::SessionOptions resume_options;
    resume_options.cwd = other_cwd;
    resume_options.workspace_hash = other_hash;
    ASSERT_TRUE(fx.registry->resume(new_id, resume_options));
    auto* resumed = fx.registry->lookup(new_id);
    ASSERT_NE(resumed, nullptr);
    EXPECT_EQ(resumed->expert_id, "fork-expert");
    ASSERT_NE(resumed->skill_registry, nullptr);
    EXPECT_TRUE(resumed->skill_registry->find("fork-skill").has_value());
    ASSERT_TRUE(resumed->tool_capability_policy.builtin_tools.has_value());
    EXPECT_TRUE(resumed->tool_capability_policy.builtin_tools->empty());
}

namespace {

// 建一个 workspace + session,返回 session id。
std::string create_workspace_session(WebServerFixture& fx, const std::string& cwd) {
    const std::string hash = acecode::compute_cwd_hash(cwd);
    auto post_ws = cpr::Post(cpr::Url{fx.url("/api/workspaces")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"cwd", cwd}}.dump()});
    if (post_ws.status_code != 201) return {};

    auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    if (create.status_code != 201) return {};
    return json::parse(create.text)["session_id"].get<std::string>();
}

void append_message(acecode::SessionEntry* entry,
                    const std::string& role,
                    const std::string& content,
                    const std::string& uuid) {
    acecode::ChatMessage msg;
    msg.role = role;
    msg.content = content;
    msg.uuid = uuid;
    entry->loop->push_message(msg);
    entry->sm->on_message(msg);
}

} // namespace

// 场景: 在 user 提示词上分叉时,分叉点回退到该提示词之前,提示词本身不进
// 新会话历史,而是随响应返回供前端回填输入框。
TEST(WebServerHttp, ForkOnUserPromptRestoresPromptAndDropsItFromHistory) {
    WebServerFixture fx;

    const std::string cwd = (fx.tmp_dir / "fork-prompt-cwd").string();
    std::filesystem::create_directories(cwd);
    const std::string sid = create_workspace_session(fx, cwd);
    ASSERT_FALSE(sid.empty());

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    append_message(entry, "user", "first prompt", "u1");
    append_message(entry, "assistant", "summary", "a1");
    append_message(entry, "user", "reword me", "u2");

    auto fork = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/fork")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{json{{"at_message_id", "u2"}}.dump()});
    ASSERT_EQ(fork.status_code, 200) << fork.text;
    auto body = json::parse(fork.text);

    EXPECT_EQ(body["restored_prompt"], "reword me");
    EXPECT_EQ(body["fork_anchor_role"], "user");

    auto* forked = fx.registry->lookup(body["session_id"].get<std::string>());
    ASSERT_NE(forked, nullptr);
    const auto msgs = forked->sm->load_active_messages();
    ASSERT_EQ(msgs.size(), 2u);
    EXPECT_EQ(msgs[0].content, "first prompt");
    EXPECT_EQ(msgs[1].content, "summary");
}

// 场景: 在 assistant 消息上分叉保持原行为(含该条),且不返回待回填提示词。
TEST(WebServerHttp, ForkOnAssistantMessageKeepsItWithoutRestoredPrompt) {
    WebServerFixture fx;

    const std::string cwd = (fx.tmp_dir / "fork-assistant-cwd").string();
    std::filesystem::create_directories(cwd);
    const std::string sid = create_workspace_session(fx, cwd);
    ASSERT_FALSE(sid.empty());

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    append_message(entry, "user", "first prompt", "u1");
    append_message(entry, "assistant", "summary", "a1");

    // assistant 消息的 id 是 sha1(role+content+timestamp),不是传入的 uuid,
    // 必须从存储读回后按真实 id 分叉。
    const auto source_msgs = entry->sm->load_active_messages();
    ASSERT_EQ(source_msgs.size(), 2u);
    const std::string assistant_id = acecode::web::compute_message_id(source_msgs[1]);

    auto fork = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/fork")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{json{{"at_message_id", assistant_id}}.dump()});
    ASSERT_EQ(fork.status_code, 200) << fork.text;
    auto body = json::parse(fork.text);

    EXPECT_FALSE(body.contains("restored_prompt"));
    EXPECT_EQ(body["fork_anchor_role"], "assistant");

    auto* forked = fx.registry->lookup(body["session_id"].get<std::string>());
    ASSERT_NE(forked, nullptr);
    const auto msgs = forked->sm->load_active_messages();
    ASSERT_EQ(msgs.size(), 2u);
    EXPECT_EQ(msgs[1].content, "summary");
}

// 场景: 三轮提问都以 task_complete 收尾,三条「总结」的工具结果一字不差、id 相同。
// 页面在第二轮的总结上点分叉,请求带着前后两条提问的 uuid。
// 期望: 新会话到第二轮为止;位置对不上时返回 409,不建会话。
// 回归: 以前忽略点的是哪一条,一律取第一条,新会话只剩第一轮。
TEST(WebServerHttp, ForkOnRepeatedCompletionKeepsTheClickedTurn) {
    WebServerFixture fx;

    const std::string cwd = (fx.tmp_dir / "fork-repeated-cwd").string();
    std::filesystem::create_directories(cwd);
    const std::string sid = create_workspace_session(fx, cwd);
    ASSERT_FALSE(sid.empty());

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    for (const std::string turn : {"1", "2", "3"}) {
        append_message(entry, "user", "question " + turn, "u" + turn);
        append_message(entry, "tool", "Shown in the next-step box.", "");
    }
    const auto source = entry->sm->load_active_messages();
    ASSERT_EQ(source.size(), 6u);
    const std::string receipt_id = acecode::web::compute_message_id(source[3]);
    ASSERT_EQ(receipt_id, acecode::web::compute_message_id(source[1]));

    const auto fork_at = [&fx, &sid, &receipt_id](const std::string& after, const std::string& before) {
        return cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/fork")},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{json{{"at_message_id", receipt_id},
                                        {"position", {{"after_user_message_id", after},
                                                      {"before_user_message_id", before},
                                                      {"same_id_after", 0}}}}.dump()});
    };
    const auto fork = fork_at("u2", "u3");
    ASSERT_EQ(fork.status_code, 200) << fork.text;
    auto* forked = fx.registry->lookup(json::parse(fork.text)["session_id"].get<std::string>());
    ASSERT_NE(forked, nullptr);
    const auto msgs = forked->sm->load_active_messages();
    ASSERT_EQ(msgs.size(), 4u);
    EXPECT_EQ(msgs[2].content, "question 2");

    const auto mismatch = fork_at("not-in-this-session", "");
    EXPECT_EQ(mismatch.status_code, 409) << mismatch.text;
    EXPECT_EQ(json::parse(mismatch.text)["error"], "message_position_mismatch");
}

// 场景: 一轮里调完工具后模型请求失败,在错误那一行上分叉。
// 期望: 保留到错误之前最后一条完整记录(工具结果),错误本身不带过去,也不回填提问。
// 回归: 页面不刷新时工具行没有 id,以前会退到提问本身,这一轮做过的事全部不见。
TEST(WebServerHttp, ForkOnErrorKeepsTheStepsBeforeIt) {
    WebServerFixture fx;

    const std::string cwd = (fx.tmp_dir / "fork-error-cwd").string();
    std::filesystem::create_directories(cwd);
    const std::string sid = create_workspace_session(fx, cwd);
    ASSERT_FALSE(sid.empty());

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    append_message(entry, "user", "do it", "u1");
    append_message(entry, "tool", "tool output", "");
    append_message(entry, "error", "provider failed", "e1");

    auto fork = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/fork")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{json{{"at_message_id", "e1"}}.dump()});
    ASSERT_EQ(fork.status_code, 200) << fork.text;
    const auto body = json::parse(fork.text);
    EXPECT_FALSE(body.contains("restored_prompt"));
    auto* forked = fx.registry->lookup(body["session_id"].get<std::string>());
    ASSERT_NE(forked, nullptr);
    const auto msgs = forked->sm->load_active_messages();
    ASSERT_EQ(msgs.size(), 2u);
    EXPECT_EQ(msgs.back().content, "tool output");
}

// 场景: registry 里留着一个已删除/不可访问的 workspace 时,列表仍可返回,
// 但不允许继续创建新会话,避免工具后续在坏 cwd 上才爆。
TEST(WebServerHttp, UnavailableWorkspaceRejectsSessionCreate) {
    WebServerFixture fx;

    auto missing_cwd_path = fx.tmp_dir / "missing-cwd";
    const std::string missing_cwd = missing_cwd_path.string();
    const std::string missing_hash = acecode::compute_cwd_hash(missing_cwd);

    auto post_ws = cpr::Post(cpr::Url{fx.url("/api/workspaces")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"cwd", missing_cwd}}.dump()});
    ASSERT_EQ(post_ws.status_code, 201) << post_ws.text;
    auto ws = json::parse(post_ws.text);
    EXPECT_EQ(ws["hash"], missing_hash);
    EXPECT_FALSE(ws.value("available", true));

    auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + missing_hash + "/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 409) << create.text;
    auto err = json::parse(create.text);
    EXPECT_EQ(err["error"], "workspace path unavailable");
}

// 场景: Desktop 共享 daemon 切换到另一个已注册 workspace 后,文件树 API
// 必须允许浏览该 workspace cwd,不能继续只把 daemon 启动 cwd 当白名单。
TEST(WebServerHttp, FilesEndpointAllowsRegisteredWorkspaceCwd) {
    WebServerFixture fx;

    auto other_cwd_path = fx.tmp_dir / "files-cwd";
    auto src_dir = other_cwd_path / "src";
    std::filesystem::create_directories(src_dir);
    {
        std::ofstream ofs(src_dir / "main.txt");
        ofs << "hello from registered workspace";
    }
    const std::string other_cwd = other_cwd_path.string();

    auto post_ws = cpr::Post(cpr::Url{fx.url("/api/workspaces")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"cwd", other_cwd}}.dump()});
    ASSERT_EQ(post_ws.status_code, 201) << post_ws.text;

    auto root = cpr::Get(cpr::Url{fx.url("/api/files")},
                         cpr::Parameters{{"cwd", other_cwd}, {"path", ""}});
    ASSERT_EQ(root.status_code, 200) << root.text;
    auto root_entries = json::parse(root.text);
    bool saw_src = false;
    for (const auto& e : root_entries) {
        if (e.value("name", "") == "src" && e.value("kind", "") == "dir") {
            saw_src = true;
        }
    }
    EXPECT_TRUE(saw_src);

    auto nested = cpr::Get(cpr::Url{fx.url("/api/files")},
                           cpr::Parameters{{"cwd", other_cwd}, {"path", "src"}});
    ASSERT_EQ(nested.status_code, 200) << nested.text;
    auto nested_entries = json::parse(nested.text);
    ASSERT_EQ(nested_entries.size(), 1u);
    EXPECT_EQ(nested_entries[0]["name"], "main.txt");
    EXPECT_EQ(nested_entries[0]["path"], "src/main.txt");

    auto content = cpr::Get(cpr::Url{fx.url("/api/files/content")},
                            cpr::Parameters{{"cwd", other_cwd}, {"path", "src/main.txt"}});
    ASSERT_EQ(content.status_code, 200) << content.text;
    EXPECT_EQ(content.text, "hello from registered workspace");
}

// 文件详情允许读取任意明确的本地文件路径,但不能顺带把外部目录开放为文件树。
TEST(WebServerHttp, FilePreviewEndpointsAllowExternalFilesButNotDirectoryListing) {
    WebServerFixture fx;

    const auto external_dir = fx.tmp_dir / "external-preview";
    const auto text_path = external_dir / "test.txt";
    const auto image_path = external_dir / "preview.png";
    write_text(text_path, "external text\n");
    write_text(image_path, "preview-image-bytes");

    const auto preview_cwd = acecode::path_to_utf8(external_dir);
    auto content = cpr::Get(
        cpr::Url{fx.url("/api/files/content")},
        cpr::Parameters{{"cwd", preview_cwd}, {"path", "test.txt"}});
    ASSERT_EQ(content.status_code, 200) << content.text;
    EXPECT_EQ(content.text, "external text\n");

    auto blob = cpr::Get(
        cpr::Url{fx.url("/api/files/blob")},
        cpr::Parameters{{"cwd", preview_cwd}, {"path", "preview.png"}});
    ASSERT_EQ(blob.status_code, 200) << blob.text;
    EXPECT_EQ(blob.text, "preview-image-bytes");

    auto absolute_path = cpr::Get(
        cpr::Url{fx.url("/api/files/content")},
        cpr::Parameters{
            {"cwd", fx.cwd},
            {"path", acecode::path_to_utf8(text_path)},
        });
    ASSERT_EQ(absolute_path.status_code, 200) << absolute_path.text;
    EXPECT_EQ(absolute_path.text, "external text\n");

    auto listing = cpr::Get(
        cpr::Url{fx.url("/api/files")},
        cpr::Parameters{{"cwd", preview_cwd}, {"path", ""}});
    ASSERT_EQ(listing.status_code, 400) << listing.text;
    EXPECT_EQ(json::parse(listing.text)["error"], "unknown workspace");
}

TEST(WebServerHttp, FilePreviewChecksReuseEachReadersLimitsWithoutSendingBytes) {
    WebServerFixture fx(WebServerFixture::DesktopManagedTag{});
    const auto check = [&fx](const std::string& route, const std::string& path) {
        return cpr::Get(cpr::Url{fx.url(route)},
            cpr::Parameters{{"cwd", fx.cwd}, {"path", path}, {"check_only", "1"}});
    };
    write_text(fx.cwd_dir / "README", "text without an extension");
    write_text(fx.cwd_dir / "data.unknown", std::string("abc\0xyz", 7));
    write_text(fx.cwd_dir / "wide.txt", std::string("\xff\xfe" "a\0b\0", 6));
    write_text(fx.cwd_dir / "report.pdf", "%PDF-1.7");
    write_text(fx.cwd_dir / "report.docx", "skip parsing");
    write_text(fx.cwd_dir / "deck.pptx", "skip parsing");
    const auto expect_pass = [&check](const std::string& route, const std::string& path) {
        auto result = check(route, path);
        EXPECT_EQ(result.status_code, 204) << path << result.text;
        EXPECT_TRUE(result.text.empty());
        EXPECT_EQ(result.header["Cache-Control"], "no-store");
    };
    expect_pass("/api/files/content", "README");
    expect_pass("/api/files/blob", "report.pdf");
    expect_pass("/api/documents/document", "report.docx");
    expect_pass("/api/slides/document", "deck.pptx");
    expect_pass("/api/files/editable", "wide.txt");
    for (const auto* path : {"data.unknown", "wide.txt"}) {
        const auto result = check("/api/files/content", path);
        ASSERT_EQ(result.status_code, 415) << result.text;
        EXPECT_EQ(json::parse(result.text)["error"], "binary");
    }
    EXPECT_EQ(check("/api/files/content", "missing").status_code, 404);
    EXPECT_EQ(check("/api/files/blob", "data.unknown").status_code, 415);
    std::filesystem::resize_file(fx.cwd_dir / "README", 6 * 1024 * 1024);
    const auto large = check("/api/files/content", "README");
    ASSERT_EQ(large.status_code, 415) << large.text;
    EXPECT_EQ(json::parse(large.text)["error"], "file too large");
    // A slide deck can exceed the generic blob limit.
    std::filesystem::resize_file(fx.cwd_dir / "deck.pptx", 21 * 1024 * 1024);
    EXPECT_EQ(check("/api/files/blob", "deck.pptx").status_code, 415);
    expect_pass("/api/slides/document", "deck.pptx");
}

TEST(WebServerHttp, EditableFilesEndpointRequiresDesktopManagedDaemon) {
    WebServerFixture fx;
    write_text(fx.cwd_dir / "readme.txt", "hello\n");

    auto response = cpr::Get(
        cpr::Url{fx.url("/api/files/editable")},
        cpr::Parameters{{"cwd", fx.cwd}, {"path", "readme.txt"}});

    ASSERT_EQ(response.status_code, 403) << response.text;
    EXPECT_EQ(json::parse(response.text)["error"],
              "desktop file editing unavailable");
}

TEST(WebServerHttp, EditableFilesEndpointPreservesBomAndCrlfAndInvalidatesAgentRead) {
    WebServerFixture fx(WebServerFixture::DesktopManagedTag{});
    const auto file = fx.cwd_dir / "notes.md";
    write_text(file, std::string("\xEF\xBB\xBF") + "first\r\nsecond\r\n");
    const std::string file_path = acecode::path_to_utf8(file);

    auto& tracker = acecode::MtimeTracker::instance();
    tracker.record_read(file_path, "first\nsecond\n", false);
    tracker.record_read_observation(file_path, 1, 1);

    auto opened = cpr::Get(
        cpr::Url{fx.url("/api/files/editable")},
        cpr::Parameters{{"cwd", fx.cwd}, {"path", "notes.md"}});
    ASSERT_EQ(opened.status_code, 200) << opened.text;
    const auto opened_json = json::parse(opened.text);
    EXPECT_EQ(opened_json["text"], "first\nsecond\n");
    EXPECT_EQ(opened_json["encoding"], "utf-8-bom");
    EXPECT_EQ(opened_json["line_ending"], "crlf");
    EXPECT_EQ(opened_json["has_bom"], true);

    auto saved = cpr::Put(
        cpr::Url{fx.url("/api/files/editable")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"cwd", fx.cwd},
            {"path", "notes.md"},
            {"text", "changed\nsecond\n"},
            {"read_id", opened_json["read_id"]},
        }.dump()});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    const auto saved_json = json::parse(saved.text);
    EXPECT_NE(saved_json["read_id"], opened_json["read_id"]);
    EXPECT_EQ(saved_json["encoding"], "utf-8-bom");
    EXPECT_EQ(saved_json["line_ending"], "crlf");
    EXPECT_EQ(read_text(file),
              std::string("\xEF\xBB\xBF") + "changed\r\nsecond\r\n");

    EXPECT_EQ(
        tracker.validate_read_baseline_for_edit(
            file_path, "changed\nsecond\n").status,
        acecode::MtimeTracker::ReadBaselineStatus::NotRead);
    EXPECT_FALSE(tracker.has_unchanged_read_observation(file_path, 1, 1));
}

TEST(WebServerHttp, EditableFilesEndpointRejectsStaleRevisionAndExternalRoot) {
    WebServerFixture fx(WebServerFixture::DesktopManagedTag{});
    const auto file = fx.cwd_dir / "conflict.txt";
    write_text(file, "original\n");

    auto opened = cpr::Get(
        cpr::Url{fx.url("/api/files/editable")},
        cpr::Parameters{{"cwd", fx.cwd}, {"path", "conflict.txt"}});
    ASSERT_EQ(opened.status_code, 200) << opened.text;
    const auto opened_json = json::parse(opened.text);

    write_text(file, "external\n");
    auto conflict = cpr::Put(
        cpr::Url{fx.url("/api/files/editable")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"cwd", fx.cwd},
            {"path", "conflict.txt"},
            {"text", "draft\n"},
            {"read_id", opened_json["read_id"]},
        }.dump()});
    ASSERT_EQ(conflict.status_code, 409) << conflict.text;
    EXPECT_EQ(json::parse(conflict.text)["error"], "file changed");
    EXPECT_EQ(read_text(file), "external\n");

    const auto external_dir = fx.tmp_dir / "outside-edit-root";
    write_text(external_dir / "outside.txt", "outside\n");
    auto outside = cpr::Get(
        cpr::Url{fx.url("/api/files/editable")},
        cpr::Parameters{
            {"cwd", acecode::path_to_utf8(external_dir)},
            {"path", "outside.txt"},
        });
    ASSERT_EQ(outside.status_code, 400) << outside.text;
    EXPECT_EQ(json::parse(outside.text)["error"], "unknown workspace");
}

// 场景:聊天里的绝对路径链接打开工作区子目录里的文件,详情页签把文件所在目录
// 当 cwd(src/ 不是登记过的根)。期望:GET 能进入编辑、PUT 能保存。
// 回归:以前 cwd 必须正好是登记的根,这类页签 GET 返回 400 unknown workspace,
// 前端静默退回只读预览,详情里点不进光标。
TEST(WebServerHttp, EditableFilesEndpointAcceptsTabWhoseCwdIsTheFilesOwnDirectory) {
    WebServerFixture fx(WebServerFixture::DesktopManagedTag{});
    const auto dir = fx.cwd_dir / "src" / "deep";
    const auto file = dir / "main.txt";
    write_text(file, "before\n");
    const std::string tab_cwd = acecode::path_to_utf8(dir);

    auto opened = cpr::Get(
        cpr::Url{fx.url("/api/files/editable")},
        cpr::Parameters{{"cwd", tab_cwd}, {"path", "main.txt"}});
    ASSERT_EQ(opened.status_code, 200) << opened.text;
    const auto opened_json = json::parse(opened.text);
    EXPECT_EQ(opened_json["text"], "before\n");

    auto saved = cpr::Put(
        cpr::Url{fx.url("/api/files/editable")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"cwd", tab_cwd},
            {"path", "main.txt"},
            {"text", "after\n"},
            {"read_id", opened_json["read_id"]},
        }.dump()});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    EXPECT_EQ(read_text(file), "after\n");
}

// 回归:任意路径预览继续覆盖 ~/.acecode/skills 下的全局 skill 文件,且该目录
// 不会因此成为可枚举的 workspace 文件树。
TEST(WebServerHttp, FilePreviewEndpointsAllowAcecodeManagedSkillArtifacts) {
    WebServerFixture fx;

    const auto skills_dir =
        path_from_utf8(acecode::get_acecode_dir()) / "skills" /
        ("preview-smoke-" + std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto sdk_dir = skills_dir / "sdk";
    write_text(sdk_dir / "todo-list.d.ts", "export type TodoStatus = \"pending\";\n");

    const auto preview_cwd = acecode::path_to_utf8(sdk_dir);
    auto content = cpr::Get(
        cpr::Url{fx.url("/api/files/content")},
        cpr::Parameters{{"cwd", preview_cwd}, {"path", "todo-list.d.ts"}});
    EXPECT_EQ(content.status_code, 200) << content.text;
    EXPECT_EQ(content.text, "export type TodoStatus = \"pending\";\n");

    // 目录树仍不得借宽松的文件详情解析开放全局 skills 根。
    auto listing = cpr::Get(
        cpr::Url{fx.url("/api/files")},
        cpr::Parameters{{"cwd", preview_cwd}, {"path", ""}});
    ASSERT_EQ(listing.status_code, 400) << listing.text;
    EXPECT_EQ(json::parse(listing.text)["error"], "unknown workspace");

    std::error_code ec;
    std::filesystem::remove_all(skills_dir, ec);
}

// 场景:/api/files/blob 除图片外也允许浏览器原生可打开的 PDF,供详情面板内嵌预览。
TEST(WebServerHttp, FilesBlobEndpointServesPdfPreview) {
    WebServerFixture fx;

    auto docs_dir = fx.cwd_dir / "docs";
    std::filesystem::create_directories(docs_dir);
    const std::string pdf_body = "%PDF-1.7\n1 0 obj\n<<>>\nendobj\n%%EOF\n";
    {
        std::ofstream ofs(docs_dir / "manual.pdf", std::ios::binary);
        ofs << pdf_body;
    }

    auto pdf = cpr::Get(cpr::Url{fx.url("/api/files/blob")},
                        cpr::Parameters{{"cwd", fx.cwd}, {"path", "docs/manual.pdf"}});
    ASSERT_EQ(pdf.status_code, 200) << pdf.text;
    EXPECT_EQ(pdf.text, pdf_body);
    const auto lower = pdf.header.find("content-type");
    const auto upper = pdf.header.find("Content-Type");
    const std::string content_type =
        lower != pdf.header.end() ? lower->second :
        (upper != pdf.header.end() ? upper->second : "");
    EXPECT_NE(content_type.find("application/pdf"), std::string::npos)
        << "content-type: " << content_type;
}

TEST(WebServerHttp, FilesDownloadPreservesArbitraryBinaryBytes) {
    WebServerFixture fx;
    const std::string bytes("\0\xff\r\nraw\x80", 9);
    { std::ofstream out(fx.cwd_dir / "result.bin", std::ios::binary); out.write(bytes.data(), bytes.size()); }
    auto preview = cpr::Get(cpr::Url{fx.url("/api/files/blob")},
        cpr::Parameters{{"cwd", fx.cwd}, {"path", "result.bin"}});
    EXPECT_EQ(preview.status_code, 415);
    auto download = cpr::Get(cpr::Url{fx.url("/api/files/blob")},
        cpr::Parameters{{"cwd", fx.cwd}, {"path", "result.bin"}, {"download", "1"}});
    ASSERT_EQ(download.status_code, 200) << download.text;
    EXPECT_EQ(download.text, bytes);
    EXPECT_EQ(download.header["Content-Disposition"], "attachment");
    EXPECT_EQ(download.header["Content-Type"], "application/octet-stream");
}

TEST(WebServerHttp, FilesExportPreservesBytesAndPickerFilename) {
    const auto directory = std::filesystem::temp_directory_path() /
        ("acecode_file_export_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{directory};
    std::filesystem::create_directories(directory);
    const auto destination = directory / "copy.bin";
    WebServerFixture fx(WebServerFixture::NativeSavePickerTag{},
        [destination](const std::string& name) {
            EXPECT_EQ(name, "source.bin");
            return acecode::web::NativeSaveFilePickResult{acecode::path_to_utf8(destination), {}};
        });
    const std::string bytes("\0\xff\r\nraw\x80", 9);
    { std::ofstream out(fx.cwd_dir / "source.bin", std::ios::binary); out.write(bytes.data(), bytes.size()); }
    { std::ofstream out(destination); out << "previous contents"; }
    auto result = cpr::Post(cpr::Url{fx.url("/api/files/export")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"cwd", fx.cwd}, {"path", "source.bin"}}.dump()});
    ASSERT_EQ(result.status_code, 200) << result.text;
    EXPECT_FALSE(json::parse(result.text)["cancelled"].get<bool>());
    EXPECT_EQ(json::parse(result.text)["filename"], "copy.bin");
    std::ifstream input(destination, std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(input), {}), bytes);
}

TEST(WebServerHttp, FilesExportCancellationAndInvalidSourceDoNotWrite) {
    WebServerFixture fx(WebServerFixture::NativeSavePickerTag{},
        [](const std::string& name) {
            EXPECT_EQ(name, "source.txt");
            return acecode::web::NativeSaveFilePickResult{};
        });
    { std::ofstream out(fx.cwd_dir / "source.txt"); out << "unchanged"; }
    const auto export_file = [&](const json& body) {
        return cpr::Post(cpr::Url{fx.url("/api/files/export")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()});
    };
    auto cancelled = export_file({{"cwd", fx.cwd}, {"path", "source.txt"}});
    ASSERT_EQ(cancelled.status_code, 200) << cancelled.text;
    EXPECT_TRUE(json::parse(cancelled.text)["cancelled"].get<bool>());
    EXPECT_EQ(export_file({{"cwd", fx.cwd}, {"path", "missing.txt"}}).status_code, 404);
    EXPECT_EQ(export_file({{"cwd", fx.cwd}, {"path", "."}}).status_code, 404);
    EXPECT_EQ(export_file({{"cwd", fx.cwd}, {"path", 42}}).status_code, 400);
    std::ifstream input(fx.cwd_dir / "source.txt");
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(input), {}), "unchanged");
}

TEST(WebServerHttp, FilesExportRejectsUnavailablePickerAndInvalidDestination) {
    WebServerFixture unavailable;
    EXPECT_EQ(cpr::Post(cpr::Url{unavailable.url("/api/files/export")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"cwd", unavailable.cwd}, {"path", "file.txt"}}.dump()}).status_code, 501);
    WebServerFixture invalid(WebServerFixture::NativeSavePickerTag{},
        [](const std::string&) { return acecode::web::NativeSaveFilePickResult{"relative.txt", {}}; });
    { std::ofstream out(invalid.cwd_dir / "source.txt"); out << "original"; }
    auto result = cpr::Post(cpr::Url{invalid.url("/api/files/export")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"cwd", invalid.cwd}, {"path", "source.txt"}}.dump()});
    EXPECT_EQ(result.status_code, 400) << result.text;
}

TEST(WebServerHttp, MermaidExportSavesExactBytesOnlyToPickedDestination) {
    const auto directory = std::filesystem::temp_directory_path() /
        ("acecode_mermaid_export_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{directory};
    std::filesystem::create_directories(directory);
    const auto destination = directory / acecode::path_from_utf8("流程 1.png");
    WebServerFixture fx(WebServerFixture::NativeSavePickerTag{},
        [destination](const std::string& name) {
            EXPECT_EQ(name, "mermaid_flowchart.png");
            return acecode::web::NativeSaveFilePickResult{acecode::path_to_utf8(destination), {}};
        }, true);
    for (const std::string bytes : {std::string("\x89PNG\r\n\x1a\n\0\xff", 10), std::string("new")}) {
        const auto result = cpr::Post(
            cpr::Url{fx.url("/api/files/export-mermaid?filename=mermaid_flowchart.png&path=ignored.png")},
            cpr::Header{{"Content-Type", "application/octet-stream"}}, cpr::Body{bytes});
        ASSERT_EQ(result.status_code, 200) << result.text;
        const auto body = json::parse(result.text);
        EXPECT_EQ(body["cancelled"], false);
        EXPECT_EQ(body["filename"], "流程 1.png");
        EXPECT_EQ(body["path"], acecode::path_to_utf8(destination));
        std::ifstream input(destination, std::ios::binary);
        EXPECT_EQ(std::string(std::istreambuf_iterator<char>(input), {}), bytes);
    }
}

TEST(WebServerHttp, MermaidExportRejectsInvalidRequestsBeforePickerAndHandlesCancelOrError) {
    WebServerFixture fx(WebServerFixture::NativeSavePickerTag{},
        [](const std::string& name) -> acecode::web::NativeSaveFilePickResult {
            if (name == "mermaid_sequence.svg") return {};
            if (name == "mermaid_state.mmd") return {std::nullopt, "picker failed"};
            if (name == "mermaid_class.mmd") return {"relative.mmd", {}};
            ADD_FAILURE() << "unexpected picker: " << name;
            return {};
        }, true);
    const auto send = [&](const std::string& name, const std::string& bytes) {
        return cpr::Post(cpr::Url{fx.url("/api/files/export-mermaid?filename=" + name)},
            cpr::Header{{"Content-Type", "application/octet-stream"}}, cpr::Body{bytes});
    };
    EXPECT_EQ(send("../mermaid_flowchart.svg", "<svg/>").status_code, 400);
    EXPECT_EQ(send("mermaid_flowchart.exe", "data").status_code, 400);
    EXPECT_EQ(send("mermaid_flowchart.png", "").status_code, 400);
    EXPECT_EQ(send("mermaid_flowchart.mmd", std::string(65537, 'a')).status_code, 413);
    const auto cancelled = send("mermaid_sequence.svg", "<svg/>");
    ASSERT_EQ(cancelled.status_code, 200) << cancelled.text;
    EXPECT_EQ(json::parse(cancelled.text), (json{{"ok", true}, {"cancelled", true}}));
    EXPECT_EQ(send("mermaid_state.mmd", "stateDiagram").status_code, 500);
    EXPECT_EQ(send("mermaid_class.mmd", "classDiagram").status_code, 400);
}

TEST(WebServerHttp, MermaidExportRequiresDesktopAndNativePicker) {
    WebServerFixture standalone(WebServerFixture::NativeSavePickerTag{},
        [](const std::string&) {
            ADD_FAILURE() << "standalone daemon opened a picker";
            return acecode::web::NativeSaveFilePickResult{};
        });
    WebServerFixture unavailable(WebServerFixture::NativeSavePickerTag{}, {}, true);
    const auto send = [](WebServerFixture& fx) {
        return cpr::Post(cpr::Url{fx.url("/api/files/export-mermaid?filename=mermaid_flowchart.mmd")},
            cpr::Body{"flowchart LR"}).status_code;
    };
    EXPECT_EQ(send(standalone), 403);
    EXPECT_EQ(send(unavailable), 501);
}

// /api/files/blob serves modern Office files for browser rendering while
// keeping legacy binary doc/xls/ppt formats unsupported.
TEST(WebServerHttp, FilesBlobEndpointServesModernOfficePreviewOnly) {
    WebServerFixture fx;

    auto docs_dir = fx.cwd_dir / "docs";
    std::filesystem::create_directories(docs_dir);
    const std::vector<std::pair<std::string, std::string>> supported = {
        {
            "proposal.docx",
            "application/vnd.openxmlformats-officedocument.wordprocessingml.document",
        },
        {
            "report.xlsx",
            "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet",
        },
        {
            "macro.xlsm",
            "application/vnd.ms-excel.sheet.macroEnabled.12",
        },
        {
            "roadmap.pptx",
            "application/vnd.openxmlformats-officedocument.presentationml.presentation",
        },
    };

    for (const auto& [name, expected_type] : supported) {
        const std::string body = "office-bytes:" + name;
        {
            std::ofstream ofs(docs_dir / name, std::ios::binary);
            ofs << body;
        }

        auto resp = cpr::Get(cpr::Url{fx.url("/api/files/blob")},
                             cpr::Parameters{{"cwd", fx.cwd}, {"path", "docs/" + name}});
        ASSERT_EQ(resp.status_code, 200) << resp.text;
        EXPECT_EQ(resp.text, body);
        const auto lower = resp.header.find("content-type");
        const auto upper = resp.header.find("Content-Type");
        const std::string content_type =
            lower != resp.header.end() ? lower->second :
            (upper != resp.header.end() ? upper->second : "");
        EXPECT_NE(content_type.find(expected_type), std::string::npos)
            << name << " content-type: " << content_type;
    }

    for (const auto& name : {"legacy.doc", "legacy.xls", "legacy.ppt"}) {
        {
            std::ofstream ofs(docs_dir / name, std::ios::binary);
            ofs << "legacy-office-bytes";
        }
        auto resp = cpr::Get(cpr::Url{fx.url("/api/files/blob")},
                             cpr::Parameters{{"cwd", fx.cwd}, {"path", std::string("docs/") + name}});
        ASSERT_EQ(resp.status_code, 415) << resp.text;
        auto body = json::parse(resp.text);
        EXPECT_EQ(body["error"], "unsupported file type");
    }
}

// 场景:/api/files 遇到中文文件夹/文件名时必须返回 UTF-8 JSON,不能抛异常变 500。
TEST(WebServerHttp, FilesEndpointReturnsUtf8ForChinesePaths) {
    WebServerFixture fx;

    auto other_cwd_path = fx.tmp_dir / "files-cwd-utf8";
    auto chinese_dir = other_cwd_path / path_from_utf8(u8"中文目录");
    std::filesystem::create_directories(chinese_dir);
    {
        std::ofstream ofs(chinese_dir / path_from_utf8(u8"中文文件.txt"), std::ios::binary);
        ofs << "hello utf8";
    }
    const std::string other_cwd = other_cwd_path.string();

    auto post_ws = cpr::Post(cpr::Url{fx.url("/api/workspaces")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"cwd", other_cwd}}.dump()});
    ASSERT_EQ(post_ws.status_code, 201) << post_ws.text;

    auto root = cpr::Get(cpr::Url{fx.url("/api/files")},
                         cpr::Parameters{{"cwd", other_cwd}, {"path", ""}});
    ASSERT_EQ(root.status_code, 200) << root.text;
    auto root_entries = json::parse(root.text);
    bool saw_chinese_dir = false;
    for (const auto& e : root_entries) {
        if (e.value("name", "") == u8"中文目录" &&
            e.value("path", "") == u8"中文目录" &&
            e.value("kind", "") == "dir") {
            saw_chinese_dir = true;
        }
    }
    EXPECT_TRUE(saw_chinese_dir);

    auto nested = cpr::Get(cpr::Url{fx.url("/api/files")},
                           cpr::Parameters{{"cwd", other_cwd}, {"path", u8"中文目录"}});
    ASSERT_EQ(nested.status_code, 200) << nested.text;
    auto nested_entries = json::parse(nested.text);
    ASSERT_EQ(nested_entries.size(), 1u);
    EXPECT_EQ(nested_entries[0]["name"], u8"中文文件.txt");
    EXPECT_EQ(nested_entries[0]["path"], u8"中文目录/中文文件.txt");
}

// 场景:workspace pinned-sessions API 持久化有序 session id,并过滤不存在 id。
TEST(WebServerHttp, WorkspacePinnedSessionsPersistAndPruneIds) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);

    auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto created = json::parse(create.text);
    const std::string session_id = created.value("session_id", std::string{});
    ASSERT_FALSE(session_id.empty());

    auto put = cpr::Put(cpr::Url{fx.url("/api/workspaces/" + hash + "/pinned-sessions")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{json{{"session_ids", json::array({"missing", session_id, session_id})}}.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    auto put_body = json::parse(put.text);
    ASSERT_TRUE(put_body["session_ids"].is_array());
    ASSERT_EQ(put_body["session_ids"].size(), 1u);
    EXPECT_EQ(put_body["session_ids"][0], session_id);

    auto get = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + hash + "/pinned-sessions")});
    ASSERT_EQ(get.status_code, 200) << get.text;
    auto get_body = json::parse(get.text);
    ASSERT_EQ(get_body["session_ids"].size(), 1u);
    EXPECT_EQ(get_body["session_ids"][0], session_id);
}

// 场景:无工作区任务使用独立 pin store;重复、workspace 和缺失 id 被剪枝,
// 活跃任务销毁后仍可从磁盘恢复置顶状态,归档后再自动清理。
TEST(WebServerHttp, NoWorkspacePinnedSessionsPersistAndPruneIds) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);

    auto create_task = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                                 cpr::Header{{"Content-Type", "application/json"}},
                                 cpr::Body{R"({"no_workspace":true})"});
    ASSERT_EQ(create_task.status_code, 201) << create_task.text;
    const std::string task_id =
        json::parse(create_task.text).value("session_id", std::string{});
    ASSERT_FALSE(task_id.empty());
    auto* task_entry = fx.registry->lookup(task_id);
    ASSERT_NE(task_entry, nullptr);
    ASSERT_NE(task_entry->sm, nullptr);
    EXPECT_EQ(task_entry->sm->ensure_active_session_id(), task_id);

    auto create_workspace_session = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(create_workspace_session.status_code, 201)
        << create_workspace_session.text;
    const std::string workspace_session_id = json::parse(
        create_workspace_session.text).value("session_id", std::string{});
    ASSERT_FALSE(workspace_session_id.empty());

    auto put = cpr::Put(
        cpr::Url{fx.url("/api/no-workspace/pinned-sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"session_ids", json::array({
            "missing", workspace_session_id, task_id, task_id,
        })}}.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    const auto put_body = json::parse(put.text);
    EXPECT_TRUE(put_body.value("no_workspace", false));
    EXPECT_EQ(put_body.value("pin_scope", std::string{}), "__no_workspace__");
    ASSERT_EQ(put_body["session_ids"].size(), 1u);
    EXPECT_EQ(put_body["session_ids"][0], task_id);

    const auto persisted = acecode::session_pins::read_pinned_sessions_state(
        fx.no_workspace_cache_root / "pinned_sessions.json");
    EXPECT_EQ(persisted.session_ids, (std::vector<std::string>{task_id}));

    // 模拟进程重启后只剩磁盘 metadata 的发现路径。
    fx.client->destroy_session(task_id);
    auto get = cpr::Get(cpr::Url{
        fx.url("/api/no-workspace/pinned-sessions")});
    ASSERT_EQ(get.status_code, 200) << get.text;
    const auto get_body = json::parse(get.text);
    ASSERT_EQ(get_body["session_ids"].size(), 1u);
    EXPECT_EQ(get_body["session_ids"][0], task_id);

    auto archive = cpr::Put(cpr::Url{
        fx.url("/api/sessions/" + task_id + "/archive")});
    ASSERT_EQ(archive.status_code, 200) << archive.text;
    auto after_archive = cpr::Get(cpr::Url{
        fx.url("/api/no-workspace/pinned-sessions")});
    ASSERT_EQ(after_archive.status_code, 200) << after_archive.text;
    EXPECT_TRUE(json::parse(after_archive.text)["session_ids"].empty());
}

// 场景:全局 pinned 视觉顺序可跨 workspace 保存,并按当前 pinned 状态裁剪旧项。
TEST(WebServerHttp, PinnedSessionVisualOrderPersistsAcrossWorkspacesAndPrunes) {
    WebServerFixture fx;
    const std::string hash1 = acecode::compute_cwd_hash(fx.cwd);

    const auto other_dir = fx.tmp_dir / "other-workspace";
    std::filesystem::create_directories(other_dir);
    auto post_ws = cpr::Post(cpr::Url{fx.url("/api/workspaces")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"cwd", other_dir.string()}}.dump()});
    ASSERT_EQ(post_ws.status_code, 201) << post_ws.text;
    const std::string hash2 = json::parse(post_ws.text).value("hash", std::string{});
    ASSERT_FALSE(hash2.empty());

    auto create1 = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash1 + "/sessions")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{R"({})"});
    ASSERT_EQ(create1.status_code, 201) << create1.text;
    const std::string session1 = json::parse(create1.text).value("session_id", std::string{});
    ASSERT_FALSE(session1.empty());

    auto create2 = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash2 + "/sessions")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{R"({})"});
    ASSERT_EQ(create2.status_code, 201) << create2.text;
    const std::string session2 = json::parse(create2.text).value("session_id", std::string{});
    ASSERT_FALSE(session2.empty());

    auto pin1 = cpr::Put(cpr::Url{fx.url("/api/workspaces/" + hash1 + "/pinned-sessions")},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{json{{"session_ids", json::array({session1})}}.dump()});
    ASSERT_EQ(pin1.status_code, 200) << pin1.text;
    auto pin2 = cpr::Put(cpr::Url{fx.url("/api/workspaces/" + hash2 + "/pinned-sessions")},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{json{{"session_ids", json::array({session2})}}.dump()});
    ASSERT_EQ(pin2.status_code, 200) << pin2.text;

    json order = {
        {"items", json::array({
            json{{"workspace_hash", hash2}, {"session_id", session2}},
            json{{"workspace_hash", hash1}, {"session_id", session1}},
            json{{"workspace_hash", "missing"}, {"session_id", "missing"}},
        })},
    };
    auto put_order = cpr::Put(cpr::Url{fx.url("/api/pinned-sessions/order")},
                              cpr::Header{{"Content-Type", "application/json"}},
                              cpr::Body{order.dump()});
    ASSERT_EQ(put_order.status_code, 200) << put_order.text;
    auto put_body = json::parse(put_order.text);
    ASSERT_EQ(put_body["items"].size(), 2u);
    EXPECT_EQ(put_body["items"][0]["workspace_hash"], hash2);
    EXPECT_EQ(put_body["items"][0]["session_id"], session2);
    EXPECT_EQ(put_body["items"][1]["workspace_hash"], hash1);
    EXPECT_EQ(put_body["items"][1]["session_id"], session1);

    auto unpin1 = cpr::Put(cpr::Url{fx.url("/api/workspaces/" + hash1 + "/pinned-sessions")},
                           cpr::Header{{"Content-Type", "application/json"}},
                           cpr::Body{json{{"session_ids", json::array()}}.dump()});
    ASSERT_EQ(unpin1.status_code, 200) << unpin1.text;

    auto get_order = cpr::Get(cpr::Url{fx.url("/api/pinned-sessions/order")});
    ASSERT_EQ(get_order.status_code, 200) << get_order.text;
    auto get_body = json::parse(get_order.text);
    ASSERT_EQ(get_body["items"].size(), 1u);
    EXPECT_EQ(get_body["items"][0]["workspace_hash"], hash2);
    EXPECT_EQ(get_body["items"][0]["session_id"], session2);
}

// 场景:全局 pinned 视觉顺序把无工作区任务作为独立 scope 与 workspace
// 会话交错保存,取消置顶任务后只剪掉对应项。
TEST(WebServerHttp, PinnedSessionVisualOrderIncludesNoWorkspaceTasks) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);

    auto create_workspace_session = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(create_workspace_session.status_code, 201)
        << create_workspace_session.text;
    const std::string workspace_session_id = json::parse(
        create_workspace_session.text).value("session_id", std::string{});
    ASSERT_FALSE(workspace_session_id.empty());

    auto create_task = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                                 cpr::Header{{"Content-Type", "application/json"}},
                                 cpr::Body{R"({"no_workspace":true})"});
    ASSERT_EQ(create_task.status_code, 201) << create_task.text;
    const std::string task_id =
        json::parse(create_task.text).value("session_id", std::string{});
    ASSERT_FALSE(task_id.empty());

    auto pin_workspace = cpr::Put(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/pinned-sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"session_ids", json::array({workspace_session_id})}}.dump()});
    ASSERT_EQ(pin_workspace.status_code, 200) << pin_workspace.text;
    auto pin_task = cpr::Put(
        cpr::Url{fx.url("/api/no-workspace/pinned-sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"session_ids", json::array({task_id})}}.dump()});
    ASSERT_EQ(pin_task.status_code, 200) << pin_task.text;

    const json order = {
        {"items", json::array({
            json{{"workspace_hash", "__no_workspace__"}, {"session_id", task_id}},
            json{{"workspace_hash", hash}, {"session_id", workspace_session_id}},
        })},
    };
    auto put_order = cpr::Put(
        cpr::Url{fx.url("/api/pinned-sessions/order")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{order.dump()});
    ASSERT_EQ(put_order.status_code, 200) << put_order.text;
    const auto put_body = json::parse(put_order.text);
    ASSERT_EQ(put_body["items"].size(), 2u);
    EXPECT_EQ(put_body["items"][0]["workspace_hash"], "__no_workspace__");
    EXPECT_EQ(put_body["items"][0]["session_id"], task_id);
    EXPECT_EQ(put_body["items"][1]["workspace_hash"], hash);
    EXPECT_EQ(put_body["items"][1]["session_id"], workspace_session_id);

    auto unpin_task = cpr::Put(
        cpr::Url{fx.url("/api/no-workspace/pinned-sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"session_ids", json::array()}}.dump()});
    ASSERT_EQ(unpin_task.status_code, 200) << unpin_task.text;
    auto get_order = cpr::Get(cpr::Url{
        fx.url("/api/pinned-sessions/order")});
    ASSERT_EQ(get_order.status_code, 200) << get_order.text;
    const auto get_body = json::parse(get_order.text);
    ASSERT_EQ(get_body["items"].size(), 1u);
    EXPECT_EQ(get_body["items"][0]["workspace_hash"], hash);
    EXPECT_EQ(get_body["items"][0]["session_id"], workspace_session_id);
}

namespace {

std::string create_batch_test_session(WebServerFixture& fx, const std::string& hash) {
    auto create = hash.empty()
        ? cpr::Post(cpr::Url{fx.url("/api/sessions")},
                    cpr::Header{{"Content-Type", "application/json"}},
                    cpr::Body{R"({"no_workspace":true})"})
        : cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
                    cpr::Header{{"Content-Type", "application/json"}},
                    cpr::Body{R"({})"});
    EXPECT_EQ(create.status_code, 201) << create.text;
    return json::parse(create.text).value("session_id", std::string{});
}

cpr::Response post_session_batch(WebServerFixture& fx, const std::string& action, const json& items) {
    return cpr::Post(cpr::Url{fx.url("/api/session-batch")},
                     cpr::Header{{"Content-Type", "application/json"}},
                     cpr::Body{json{{"action", action}, {"items", items}}.dump()});
}

json batch_ws_item(const std::string& hash, const std::string& id) {
    return json{{"session_id", id}, {"workspace_hash", hash}};
}

json batch_task_item(const std::string& id) {
    return json{{"session_id", id}, {"no_workspace", true}};
}

} // namespace

// 场景:侧栏多选了两个工作区会话、一个无工作区任务和一个已不存在的会话,一次请求批量置顶。
// 期望:三个真实会话成功、不存在的那项单独失败(整体仍 200);各作用域的置顶文件与
// 全局视觉顺序一次写好,顺序与选择顺序一致(第一个在最上面)。随后批量取消置顶其中两个,
// 只剩第一个。回归:批量操作以前逐个发请求,选 20 个就是 40 个往返。
TEST(WebServerHttp, SessionBatchPinsAndUnpinsAcrossScopesInOneRequest) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    const auto s1 = create_batch_test_session(fx, hash);
    const auto task = create_batch_test_session(fx, "");
    const auto s2 = create_batch_test_session(fx, hash);
    ASSERT_FALSE(s1.empty());
    ASSERT_FALSE(task.empty());
    ASSERT_FALSE(s2.empty());

    auto pin = post_session_batch(fx, "pin", json::array({
        batch_ws_item(hash, s1), batch_task_item(task), batch_ws_item(hash, s2),
        batch_ws_item(hash, "missing-session"),
    }));
    ASSERT_EQ(pin.status_code, 200) << pin.text;
    const auto pin_body = json::parse(pin.text);
    EXPECT_EQ(pin_body.value("succeeded", 0), 3);
    EXPECT_EQ(pin_body.value("failed", 0), 1);
    EXPECT_FALSE(pin_body["results"][3].value("ok", true));

    auto workspace_pins = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + hash + "/pinned-sessions")});
    ASSERT_EQ(workspace_pins.status_code, 200) << workspace_pins.text;
    EXPECT_EQ(json::parse(workspace_pins.text)["session_ids"], json::array({s1, s2}));
    const auto task_pins = acecode::session_pins::read_pinned_sessions_state(
        fx.no_workspace_cache_root / "pinned_sessions.json");
    EXPECT_EQ(task_pins.session_ids, (std::vector<std::string>{task}));

    auto order = cpr::Get(cpr::Url{fx.url("/api/pinned-sessions/order")});
    ASSERT_EQ(order.status_code, 200) << order.text;
    const auto items = json::parse(order.text)["items"];
    ASSERT_EQ(items.size(), 3u);
    EXPECT_EQ(items[0]["session_id"], s1);
    EXPECT_EQ(items[1]["session_id"], task);
    EXPECT_EQ(items[1]["workspace_hash"], "__no_workspace__");
    EXPECT_EQ(items[2]["session_id"], s2);
    EXPECT_EQ(pin_body["pinned_order"]["items"], items);

    auto unpin = post_session_batch(fx, "unpin", json::array({
        batch_ws_item(hash, s2), batch_task_item(task),
    }));
    ASSERT_EQ(unpin.status_code, 200) << unpin.text;
    const auto unpin_body = json::parse(unpin.text);
    EXPECT_EQ(unpin_body.value("failed", -1), 0);
    ASSERT_EQ(unpin_body["pinned_order"]["items"].size(), 1u);
    EXPECT_EQ(unpin_body["pinned_order"]["items"][0]["session_id"], s1);
}

// 场景:批量归档两个已置顶的工作区会话,再批量取消归档。
// 期望:归档结果带回会话 meta(archived=true),默认列表不再出现它们,置顶文件与全局
// 顺序里的这两项在同一次请求里被移除;取消归档后两者回到默认列表。
TEST(WebServerHttp, SessionBatchArchiveUnpinsAndUnarchiveRestores) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    const auto s1 = create_batch_test_session(fx, hash);
    const auto s2 = create_batch_test_session(fx, hash);
    ASSERT_EQ(post_session_batch(fx, "pin", json::array({
        batch_ws_item(hash, s1), batch_ws_item(hash, s2),
    })).status_code, 200);

    auto archive = post_session_batch(fx, "archive", json::array({
        batch_ws_item(hash, s1), batch_ws_item(hash, s2),
    }));
    ASSERT_EQ(archive.status_code, 200) << archive.text;
    const auto archive_body = json::parse(archive.text);
    EXPECT_EQ(archive_body.value("succeeded", 0), 2);
    EXPECT_TRUE(archive_body["results"][0]["session"].value("archived", false));
    ASSERT_TRUE(archive_body.contains("pinned_scopes"));
    EXPECT_TRUE(archive_body["pinned_scopes"][0]["session_ids"].empty());
    EXPECT_TRUE(archive_body["pinned_order"]["items"].empty());

    const auto has_session = [&](const std::string& id) {
        auto list = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")});
        EXPECT_EQ(list.status_code, 200) << list.text;
        const auto sessions = json::parse(list.text);
        return std::any_of(sessions.begin(), sessions.end(),
            [&](const json& s) { return s.value("id", std::string{}) == id; });
    };
    EXPECT_FALSE(has_session(s1));
    EXPECT_FALSE(has_session(s2));

    auto unarchive = post_session_batch(fx, "unarchive", json::array({
        batch_ws_item(hash, s1), batch_ws_item(hash, s2),
    }));
    ASSERT_EQ(unarchive.status_code, 200) << unarchive.text;
    EXPECT_EQ(json::parse(unarchive.text).value("succeeded", 0), 2);
    EXPECT_TRUE(has_session(s1));
    EXPECT_TRUE(has_session(s2));
}

TEST(WebServerHttp, SessionBatchPurgeDeletesOnlySelectedMainSessionsAndTheirChildren) {
    WebServerFixture fx;
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto main = create_batch_test_session(fx, hash);
    const auto task = create_batch_test_session(fx, "");
    const auto keep = create_batch_test_session(fx, hash);
    for (const auto& id : {main, task, keep}) {
        auto entry = fx.registry->acquire(id);
        ASSERT_TRUE(entry && entry->sm);
        ASSERT_EQ(entry->sm->ensure_active_session_id(), id);
    }
    const auto task_dir = acecode::SessionStorage::get_project_dir(
        acecode::no_workspace_session_cwd(task, fx.no_workspace_cache_root.string()));
    const auto meta_exists = [](const std::string& dir, const std::string& id) {
        return std::filesystem::exists(path_from_utf8(acecode::SessionStorage::meta_path(dir, id)));
    };
    ASSERT_TRUE(meta_exists(fx.project_dir, main));
    ASSERT_TRUE(meta_exists(task_dir, task));
    acecode::SessionMeta child;
    child.id = "batch-child";
    child.cwd = fx.cwd;
    child.parent_session_id = main;
    acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, child.id), child);
    const auto pins = post_session_batch(fx, "pin", json::array({
        batch_ws_item(hash, main), batch_task_item(task), batch_ws_item(hash, keep),
    }));
    ASSERT_EQ(json::parse(pins.text).at("succeeded"), 3) << pins.text;

    // 错误作用域不能走兼容查找，子会话不能单独删除。
    const auto rejected = post_session_batch(fx, "purge", json::array({
        batch_ws_item(hash, task), batch_task_item(main), batch_ws_item(hash, child.id),
    }));
    ASSERT_EQ(rejected.status_code, 200) << rejected.text;
    EXPECT_EQ(json::parse(rejected.text).at("failed"), 3);
    EXPECT_TRUE(meta_exists(fx.project_dir, main));
    EXPECT_TRUE(meta_exists(task_dir, task));
    EXPECT_TRUE(meta_exists(fx.project_dir, child.id));

    const auto purge = post_session_batch(fx, "purge", json::array({
        batch_ws_item(hash, main), batch_ws_item(hash, "missing"), batch_task_item(task),
    }));
    ASSERT_EQ(purge.status_code, 200) << purge.text;
    const auto body = json::parse(purge.text);
    EXPECT_EQ(body.at("succeeded"), 2) << purge.text;
    EXPECT_EQ(body.at("failed"), 1);
    EXPECT_FALSE(body["results"][1].value("ok", true));
    EXPECT_FALSE(meta_exists(fx.project_dir, main));
    EXPECT_FALSE(meta_exists(fx.project_dir, child.id));
    EXPECT_FALSE(meta_exists(task_dir, task));
    EXPECT_FALSE(fx.registry->acquire(main));
    EXPECT_FALSE(fx.registry->acquire(task));
    EXPECT_TRUE(meta_exists(fx.project_dir, keep));
    ASSERT_EQ(body.at("pinned_scopes").size(), 2u);
    EXPECT_EQ(body["pinned_scopes"][0]["session_ids"], json::array({keep}));
    EXPECT_TRUE(body["pinned_scopes"][1]["session_ids"].empty());
    ASSERT_EQ(body.at("pinned_order").at("items").size(), 1u);
    EXPECT_EQ(body["pinned_order"]["items"][0]["session_id"], keep);

    const auto single = json::array({batch_ws_item(hash, keep)});
    ASSERT_EQ(post_session_batch(fx, "archive", single).status_code, 200);
    const auto stale = post_session_batch(fx, "purge", single);
    EXPECT_EQ(json::parse(stale.text).at("failed"), 1);
    EXPECT_TRUE(meta_exists(fx.project_dir, keep));
}

TEST(WebServerHttp, SessionBatchPurgeAcceptsNewSessionsBeforeFirstMessage) {
    WebServerFixture fx;
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto main = create_batch_test_session(fx, hash);
    const auto task = create_batch_test_session(fx, "");
    const auto purge = post_session_batch(fx, "purge", json::array({
        batch_ws_item(hash, main), batch_task_item(task),
    }));
    ASSERT_EQ(purge.status_code, 200) << purge.text;
    EXPECT_EQ(json::parse(purge.text).at("succeeded"), 2) << purge.text;
    EXPECT_FALSE(fx.registry->acquire(main));
    EXPECT_FALSE(fx.registry->acquire(task));
}

// 场景:批量标记未读,再批量标记已读(工作区会话与无工作区任务混合)。
// 期望:每项结果都带回最新状态载荷,未读后 attention_state=unread,已读后恢复 read。
TEST(WebServerHttp, SessionBatchMarksReadAndUnreadWithStatuses) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    const auto s1 = create_batch_test_session(fx, hash);
    const auto task = create_batch_test_session(fx, "");
    const auto items = json::array({batch_ws_item(hash, s1), batch_task_item(task)});

    auto unread = post_session_batch(fx, "unread", items);
    ASSERT_EQ(unread.status_code, 200) << unread.text;
    const auto unread_body = json::parse(unread.text);
    ASSERT_EQ(unread_body["results"].size(), 2u);
    for (const auto& result : unread_body["results"]) {
        EXPECT_TRUE(result.value("ok", false));
        EXPECT_EQ(result["status"].value("attention_state", std::string{}), "unread");
    }

    auto read = post_session_batch(fx, "read", items);
    ASSERT_EQ(read.status_code, 200) << read.text;
    const auto read_body = json::parse(read.text);
    ASSERT_EQ(read_body["results"].size(), 2u);
    for (const auto& result : read_body["results"]) {
        EXPECT_EQ(result["status"].value("attention_state", std::string{}), "read");
    }
}

TEST(WebServerHttp, ReadStateSurvivesRestartForWorkspaceAndOfflineNoWorkspaceSessions) {
    const auto test_home = std::filesystem::temp_directory_path() /
        ("acecode_read_state_home_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{test_home};
    ScopedHomeOverride home(test_home);
    WebServerFixture fx;
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto session = create_batch_test_session(fx, hash);
    const auto unread_task = create_batch_test_session(fx, "");
    const auto read_task = create_batch_test_session(fx, "");
    std::vector<std::filesystem::path> state_paths;
    for (const auto& id : {session, unread_task, read_task}) {
        auto entry = fx.registry->acquire(id);
        ASSERT_NE(entry, nullptr);
        acecode::ChatMessage message;
        message.role = "user";
        message.content = "persist read state fixture";
        entry->sm->on_message(message);
        entry->sm->finalize();
        state_paths.push_back(acecode::path_from_utf8(
            acecode::SessionStorage::get_project_dir(entry->cwd)) / "session_read_state.json");
    }
    const auto all = json::array({batch_ws_item(hash, session), batch_task_item(unread_task), batch_task_item(read_task)});
    ASSERT_EQ(post_session_batch(fx, "unread", all).status_code, 200);
    ASSERT_EQ(post_session_batch(fx, "read", json::array({batch_task_item(read_task)})).status_code, 200);
    for (const auto& path : state_paths) {
        ASSERT_TRUE(std::filesystem::is_regular_file(path)) << path;
    }
    EXPECT_NE(state_paths[1], state_paths[2]);

    const auto restart = [&] {
        fx.server->stop();
        if (fx.server_thread.joinable()) fx.server_thread.join();
        *fx.channel_broadcast = nullptr;
        fx.server.reset();
        // A new server without a runtime registry must reconstruct everything
        // from disk, including the no-workspace session's real storage cwd.
        acecode::web::WebServerDeps deps;
        deps.web_cfg = &fx.cfg.web;
        deps.daemon_cfg = &fx.cfg.daemon;
        deps.app_config = &fx.cfg;
        deps.app_config_mutex = &fx.app_config_mu;
        deps.cwd = fx.cwd;
        deps.token = "smoke-token";
        deps.projects_dir = fx.projects_dir.string();
        deps.no_workspace_cache_root = fx.no_workspace_cache_root.string();
        deps.workspace_registry = fx.workspace_registry.get();
        fx.server = std::make_unique<acecode::web::WebServer>(std::move(deps));
        fx.server_thread = std::thread([&fx] { fx.server->run(); });
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (cpr::Get(cpr::Url{fx.url("/api/health")}, cpr::Timeout{100}).status_code == 200) return;
            std::this_thread::sleep_for(10ms);
        }
        FAIL() << "Restarted server did not listen";
    };
    const auto listed = [&](const std::string& route, const std::string& id) {
        const auto response = cpr::Get(cpr::Url{fx.url(route)});
        EXPECT_EQ(response.status_code, 200) << response.text;
        for (const auto& item : json::parse(response.text)) {
            if (item.value("id", std::string{}) == id) return item;
        }
        ADD_FAILURE() << "Missing session " << id;
        return json::object();
    };
    restart();
    const auto workspace_route = "/api/workspaces/" + hash + "/sessions";
    const auto task_route = "/api/sessions?scope=no-workspace";
    EXPECT_EQ(listed(workspace_route, session)["manual_unread"], true);
    const auto restored = listed(task_route, unread_task);
    EXPECT_EQ(restored["attention_state"], "unread");
    EXPECT_EQ(restored["manual_unread"], true);
    EXPECT_EQ(restored["workspace_hash"], "");
    EXPECT_EQ(restored["cwd"], "");
    EXPECT_EQ(listed(task_route, read_task)["attention_state"], "read");
    // Marking an unloaded task must find its meta instead of writing to the
    // daemon's compatibility workspace. Persist this change across another restart.
    ASSERT_EQ(post_session_batch(fx, "read", json::array({batch_task_item(unread_task)})).status_code, 200);
    ASSERT_EQ(post_session_batch(fx, "unread", json::array({batch_task_item(read_task)})).status_code, 200);
    // Legacy workspace files have no manual_unread field, but retain their cursor state.
    {
        std::ifstream input(state_paths[0]);
        auto state = json::parse(input);
        input.close();
        state["sessions"][session].erase("manual_unread");
        write_text(state_paths[0], state.dump());
    }
    restart();
    EXPECT_EQ(listed(task_route, unread_task)["attention_state"], "read");
    EXPECT_EQ(listed(task_route, unread_task)["manual_unread"], false);
    EXPECT_EQ(listed(task_route, read_task)["manual_unread"], true);
    const auto legacy = listed(workspace_route, session);
    EXPECT_EQ(legacy["attention_state"], "unread");
    EXPECT_EQ(legacy["manual_unread"], false);
}

// 场景:批量请求的动作名未知、条目为空或会话 id 含路径字符。
// 期望:400 且不改动任何状态。
TEST(WebServerHttp, SessionBatchRejectsMalformedRequests) {
    WebServerFixture fx;
    EXPECT_EQ(post_session_batch(fx, "delete", json::array({batch_task_item("a")})).status_code, 400);
    EXPECT_EQ(post_session_batch(fx, "pin", json::array()).status_code, 400);
    EXPECT_EQ(post_session_batch(fx, "pin", json::array({batch_task_item("../a")})).status_code, 400);
    auto bad_json = cpr::Post(cpr::Url{fx.url("/api/session-batch")},
                              cpr::Header{{"Content-Type", "application/json"}},
                              cpr::Body{"{"});
    EXPECT_EQ(bad_json.status_code, 400);
}

// 场景:归档 workspace 会话后,默认列表隐藏它;专用 archived 查询能看到,
// 取消归档后恢复到默认列表。
TEST(WebServerHttp, WorkspaceArchiveSessionHidesFromDefaultList) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);

    auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string session_id = json::parse(create.text).value("session_id", std::string{});
    ASSERT_FALSE(session_id.empty());

    auto archive = cpr::Put(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions/" + session_id + "/archive")});
    ASSERT_EQ(archive.status_code, 200) << archive.text;
    auto archived_body = json::parse(archive.text);
    EXPECT_EQ(archived_body["id"], session_id);
    EXPECT_TRUE(archived_body.value("archived", false));

    auto visible = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")});
    ASSERT_EQ(visible.status_code, 200) << visible.text;
    auto visible_sessions = json::parse(visible.text);
    EXPECT_TRUE(std::none_of(visible_sessions.begin(), visible_sessions.end(),
        [&](const json& s) { return s.value("id", std::string{}) == session_id; }));

    auto archived = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions?archived=1")});
    ASSERT_EQ(archived.status_code, 200) << archived.text;
    auto archived_sessions = json::parse(archived.text);
    ASSERT_EQ(archived_sessions.size(), 1u);
    EXPECT_EQ(archived_sessions[0]["id"], session_id);
    EXPECT_TRUE(archived_sessions[0].value("archived", false));

    auto unarchive = cpr::Delete(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions/" + session_id + "/archive")});
    ASSERT_EQ(unarchive.status_code, 200) << unarchive.text;
    EXPECT_FALSE(json::parse(unarchive.text).value("archived", true));

    auto restored = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")});
    ASSERT_EQ(restored.status_code, 200) << restored.text;
    auto restored_sessions = json::parse(restored.text);
    EXPECT_TRUE(std::any_of(restored_sessions.begin(), restored_sessions.end(),
        [&](const json& s) { return s.value("id", std::string{}) == session_id; }));
}

// 场景:工作区归档会话可被永久删除;普通会话拒绝 purge,且成功删除时
// transcript/meta/持久化工具结果/用户消息索引全部清理。
TEST(WebServerHttp, WorkspacePurgePermanentlyDeletesOnlyArchivedSession) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);

    auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string session_id =
        json::parse(create.text).value("session_id", std::string{});
    ASSERT_FALSE(session_id.empty());

    const auto jsonl_path = path_from_utf8(
        acecode::SessionStorage::session_path(fx.project_dir, session_id));
    const auto meta_path = path_from_utf8(
        acecode::SessionStorage::meta_path(fx.project_dir, session_id));

    auto missing_flag = cpr::Delete(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/" + session_id)});
    EXPECT_EQ(missing_flag.status_code, 400);

    auto unarchived = cpr::Delete(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/" + session_id + "?purge=1")});
    EXPECT_EQ(unarchived.status_code, 409) << unarchived.text;
    auto still_visible = cpr::Get(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions")});
    ASSERT_EQ(still_visible.status_code, 200) << still_visible.text;
    const auto still_visible_sessions = json::parse(still_visible.text);
    EXPECT_TRUE(std::any_of(
        still_visible_sessions.begin(),
        still_visible_sessions.end(),
        [&](const json& item) {
            return item.value("id", std::string{}) == session_id;
        }));

    auto archive = cpr::Put(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/" + session_id + "/archive")});
    ASSERT_EQ(archive.status_code, 200) << archive.text;
    ASSERT_TRUE(std::filesystem::exists(meta_path));

    acecode::ChatMessage indexed_message;
    indexed_message.role = "user";
    indexed_message.content = "archived-purge-needle";
    acecode::SessionStorage::write_messages(
        acecode::SessionStorage::session_path(fx.project_dir, session_id),
        {indexed_message});
    const auto persisted_dir = path_from_utf8(fx.project_dir) / session_id;
    write_text(persisted_dir / "tool-result.json", "{}");
    {
        acecode::SessionUserMessageIndex index(fx.project_dir);
        std::string error;
        ASSERT_TRUE(index.rebuild_session(
            session_id,
            acecode::SessionStorage::session_path(fx.project_dir, session_id),
            &error)) << error;
        ASSERT_EQ(index.search("archived-purge-needle", 10, &error).size(), 1u)
            << error;
    }

    auto purge = cpr::Delete(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/" + session_id + "?purge=1")});
    EXPECT_EQ(purge.status_code, 204) << purge.text;
    EXPECT_FALSE(std::filesystem::exists(jsonl_path));
    EXPECT_FALSE(std::filesystem::exists(meta_path));
    EXPECT_FALSE(std::filesystem::exists(persisted_dir));
    {
        acecode::SessionUserMessageIndex index(fx.project_dir);
        std::string error;
        EXPECT_TRUE(index.search("archived-purge-needle", 10, &error).empty())
            << error;
    }

    auto archived = cpr::Get(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions?archived=1")});
    ASSERT_EQ(archived.status_code, 200) << archived.text;
    EXPECT_TRUE(json::parse(archived.text).empty());
}

// 场景:工作区 purge 必须解析真实 workspace 与会话,错误目标不触碰磁盘。
TEST(WebServerHttp, WorkspacePurgeRejectsMissingWorkspaceAndSession) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);

    auto missing_workspace = cpr::Delete(cpr::Url{
        fx.url("/api/workspaces/missing/sessions/session-a?purge=1")});
    EXPECT_EQ(missing_workspace.status_code, 404);
    EXPECT_EQ(json::parse(missing_workspace.text)["error"], "workspace not found");

    auto missing_session = cpr::Delete(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/session-a?purge=1")});
    EXPECT_EQ(missing_session.status_code, 404);
    EXPECT_EQ(json::parse(missing_session.text)["error"], "session not found");

    auto invalid_session = cpr::Delete(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/bad.id?purge=1")});
    EXPECT_EQ(invalid_session.status_code, 400);
}

// 场景:兼容 /api/sessions 路由也遵守归档隐藏与 archived 查询语义。
TEST(WebServerHttp, CompatibilityArchiveSessionHidesFromDefaultList) {
    WebServerFixture fx;

    auto create = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string session_id = json::parse(create.text).value("session_id", std::string{});
    ASSERT_FALSE(session_id.empty());

    auto archive = cpr::Put(cpr::Url{fx.url("/api/sessions/" + session_id + "/archive")});
    ASSERT_EQ(archive.status_code, 200) << archive.text;

    auto visible = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(visible.status_code, 200) << visible.text;
    auto visible_sessions = json::parse(visible.text);
    EXPECT_TRUE(std::none_of(visible_sessions.begin(), visible_sessions.end(),
        [&](const json& s) { return s.value("id", std::string{}) == session_id; }));

    auto archived = cpr::Get(cpr::Url{fx.url("/api/sessions?archived=1")});
    ASSERT_EQ(archived.status_code, 200) << archived.text;
    auto archived_sessions = json::parse(archived.text);
    ASSERT_EQ(archived_sessions.size(), 1u);
    EXPECT_EQ(archived_sessions[0]["id"], session_id);
}

// 场景:无 workspace registry 的归档页回退到兼容路由时,已归档普通会话
// 也能通过显式 purge 永久删除;未归档普通会话按与工作区路由相同的 409 拒绝。
TEST(WebServerHttp, CompatibilityPurgeAcceptsArchivedMainSession) {
    WebServerFixture fx;

    auto create = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string session_id =
        json::parse(create.text).value("session_id", std::string{});
    ASSERT_FALSE(session_id.empty());

    auto rejected = cpr::Delete(cpr::Url{
        fx.url("/api/sessions/" + session_id + "?purge=1")});
    EXPECT_EQ(rejected.status_code, 409);
    EXPECT_EQ(json::parse(rejected.text)["error"],
              "session must be archived before permanent deletion");

    auto archive = cpr::Put(cpr::Url{
        fx.url("/api/sessions/" + session_id + "/archive")});
    ASSERT_EQ(archive.status_code, 200) << archive.text;

    const auto jsonl_path = path_from_utf8(
        acecode::SessionStorage::session_path(fx.project_dir, session_id));
    const auto meta_path = path_from_utf8(
        acecode::SessionStorage::meta_path(fx.project_dir, session_id));
    auto purge = cpr::Delete(cpr::Url{
        fx.url("/api/sessions/" + session_id + "?purge=1")});
    EXPECT_EQ(purge.status_code, 204) << purge.text;
    EXPECT_FALSE(std::filesystem::exists(jsonl_path));
    EXPECT_FALSE(std::filesystem::exists(meta_path));
}

// 场景: shared daemon 为 desktop onboarding 启动时,当前 cwd 只有 hidden
// workspace marker。它可以按 hash 解析会话,但仍不能出现在 /api/workspaces。
TEST(WebServerHttp, HiddenDefaultWorkspaceIsResolvedButNotListed) {
    WebServerFixture fx(/*register_default_workspace=*/false);
    const std::string hidden_hash = acecode::compute_cwd_hash(fx.cwd);

    auto get_ws = cpr::Get(cpr::Url{fx.url("/api/workspaces")});
    ASSERT_EQ(get_ws.status_code, 200) << get_ws.text;
    auto ws_list = json::parse(get_ws.text);
    ASSERT_TRUE(ws_list.is_array());
    EXPECT_TRUE(ws_list.empty());

    auto scoped = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + hidden_hash + "/sessions")});
    EXPECT_EQ(scoped.status_code, 200) << scoped.text;
    EXPECT_TRUE(json::parse(scoped.text).empty());

    auto local_sessions = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    EXPECT_EQ(local_sessions.status_code, 200) << local_sessions.text;
}

TEST(WebServerHttp, PutSessionTitleRenamesActiveSessionAndPersistsMeta) {
    WebServerFixture fx;
    const auto hook_output = fx.tmp_dir / "title-hook.txt";
    acecode::NormalizedHook title_hook;
    title_hook.id = "web-title-capture";
    title_hook.source_id = "test";
    title_hook.event_name = acecode::kCodexHookEventSessionTitleChanged;
    title_hook.matcher = "user";
    title_hook.kind = acecode::HookHandlerKind::Command;
#ifdef _WIN32
    title_hook.command.command_windows =
        "powershell.exe -NoLogo -NoProfile -NonInteractive -Command \""
        "[IO.File]::WriteAllText('" + hook_output.string() +
        "',$env:ACECODE_HOOK_SESSION_TITLE,[Text.UTF8Encoding]::new($false))\"";
#else
    title_hook.command.command =
        "printf '%s' \"$ACECODE_HOOK_SESSION_TITLE\" > '" +
        hook_output.string() + "'";
#endif
    title_hook.command.timeout_seconds = 3;
    title_hook.trust_status = acecode::HookTrustStatus::Trusted;
    acecode::HookRegistrySnapshot hook_snapshot;
    hook_snapshot.feature_enabled = true;
    hook_snapshot.hooks.push_back(std::move(title_hook));
    fx.hook_manager->refresh_registry(std::move(hook_snapshot));

    auto create = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto sid = json::parse(create.text)["session_id"].get<std::string>();

    auto put = cpr::Put(cpr::Url{fx.url("/api/sessions/" + sid + "/title")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{R"({"title":"Renamed session"})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    auto body = json::parse(put.text);
    EXPECT_EQ(body["id"], sid);
    EXPECT_EQ(body["title"], "Renamed session");
    EXPECT_EQ(body["title_source"], "user");

    auto meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid, 0));
    EXPECT_EQ(meta.title, "Renamed session");
    EXPECT_EQ(meta.title_source, "user");
    EXPECT_EQ(read_text(hook_output), "Renamed session");
}

TEST(WebServerHttp, WorkspacePutSessionTitleRenamesInactiveDiskSession) {
    WebServerFixture fx;
    const std::string sid = "20260610-030405-abcd";
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    std::filesystem::create_directories(fx.project_dir);

    acecode::SessionMeta meta;
    meta.id = sid;
    meta.cwd = fx.cwd;
    meta.created_at = "2026-06-10T03:04:05Z";
    meta.updated_at = meta.created_at;
    meta.message_count = 1;
    acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid, 0), meta);

    auto put = cpr::Put(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions/" + sid + "/title")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{R"({"title":"Disk rename"})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    auto body = json::parse(put.text);
    EXPECT_EQ(body["id"], sid);
    EXPECT_EQ(body["active"], false);
    EXPECT_EQ(body["title"], "Disk rename");
    EXPECT_EQ(body["title_source"], "user");

    auto out = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid, 0));
    EXPECT_EQ(out.title, "Disk rename");
    EXPECT_EQ(out.title_source, "user");
}

// 场景: 「不使用工作区」的会话永远匹配不上任何 workspace,重命名因此走磁盘
// 分支。活跃会话的内存标题会盖住磁盘 meta(list_active -> session_info_to_json),
// 所以磁盘分支必须同时把新标题写进内存那份,否则列表立刻回滚成旧标题。
TEST(WebServerHttp, PutSessionTitleUpdatesLiveNoWorkspaceSession) {
    WebServerFixture fx;

    auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{R"({"no_workspace":true})"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto sid = json::parse(created.text)["session_id"].get<std::string>();

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    ASSERT_EQ(entry->sm->ensure_active_session_id(), sid);
    entry->sm->set_session_title("First manual title");

    auto put = cpr::Put(cpr::Url{fx.url("/api/sessions/" + sid + "/title")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{R"({"title":"Manual rename"})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    EXPECT_EQ(json::parse(put.text)["title"], "Manual rename");

    EXPECT_EQ(entry->sm->current_title(), "Manual rename");
    EXPECT_EQ(entry->sm->current_title_source(), "user");

    auto list = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(list.status_code, 200) << list.text;
    auto sessions = json::parse(list.text);
    auto it = std::find_if(sessions.begin(), sessions.end(), [&](const auto& item) {
        return item.value("id", std::string{}) == sid;
    });
    ASSERT_NE(it, sessions.end());
    EXPECT_EQ((*it)["title"], "Manual rename");
    EXPECT_EQ((*it)["title_source"], "user");

    const auto project_dir = acecode::SessionStorage::get_project_dir(
        acecode::no_workspace_session_cwd(sid, fx.no_workspace_cache_root.string()));
    fx.client->destroy_session(sid);
    std::filesystem::remove_all(project_dir);
}

// 场景: 另一个进程(Desktop 每个 workspace 一个 daemon)改名后只落了磁盘,
// 本进程内存里的旧标题不能继续盖住它。
TEST(WebServerHttp, PersistedUserTitleOutranksStaleLiveTitle) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);

    auto created = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{R"({})"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto sid = json::parse(created.text)["session_id"].get<std::string>();

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);
    ASSERT_EQ(entry->sm->ensure_active_session_id(), sid);
    entry->sm->set_session_title("First manual title");

    const auto meta_path = acecode::SessionStorage::meta_path(fx.project_dir, sid);
    auto meta = acecode::SessionStorage::read_meta(meta_path);
    ASSERT_EQ(meta.id, sid);
    meta.title = "Renamed by another daemon";
    meta.title_source = "user";
    ASSERT_TRUE(acecode::SessionStorage::write_meta(meta_path, meta));

    auto list = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")});
    ASSERT_EQ(list.status_code, 200) << list.text;
    auto sessions = json::parse(list.text);
    auto it = std::find_if(sessions.begin(), sessions.end(), [&](const auto& item) {
        return item.value("id", std::string{}) == sid;
    });
    ASSERT_NE(it, sessions.end());
    EXPECT_EQ((*it)["title"], "Renamed by another daemon");
    EXPECT_EQ((*it)["title_source"], "user");

    fx.client->destroy_session(sid);
}

// 场景: hidden workspace hash 可被只读解析但不会进入可见列表;手动注册后,
// 同一个 cwd 的旧 TUI sessions 仍按原路径列出来。
TEST(WebServerHttp, HiddenWorkspaceResolvesBeforeRegistrationAndListsAfterRegistration) {
    WebServerFixture fx;

    auto legacy_cwd_path = fx.tmp_dir / "legacy-tui-cwd";
    std::filesystem::create_directories(legacy_cwd_path);
    const std::string legacy_cwd = legacy_cwd_path.string();
    const std::string legacy_hash = acecode::compute_cwd_hash(legacy_cwd);

    ASSERT_TRUE(acecode::desktop::ensure_workspace_metadata(fx.projects_dir.string(), legacy_cwd));
    auto hidden = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + legacy_hash + "/sessions")});
    ASSERT_EQ(hidden.status_code, 200) << hidden.text;
    EXPECT_TRUE(json::parse(hidden.text).empty());

    const auto legacy_project_dir = std::filesystem::path(acecode::SessionStorage::get_project_dir(legacy_cwd));
    RemoveTreeOnExit cleanup{legacy_project_dir};
    std::filesystem::remove_all(legacy_project_dir);
    std::filesystem::create_directories(legacy_project_dir);

    acecode::SessionMeta meta;
    meta.id = "20260503-010203-abcd";
    meta.cwd = legacy_cwd;
    meta.created_at = "2026-05-03T01:02:03Z";
    meta.updated_at = "2026-05-03T01:03:03Z";
    meta.summary = "old tui chat";
    meta.message_count = 4;
    acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(legacy_project_dir.string(), meta.id, 0),
        meta);

    auto post_ws = cpr::Post(cpr::Url{fx.url("/api/workspaces")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"cwd", legacy_cwd}}.dump()});
    ASSERT_EQ(post_ws.status_code, 201) << post_ws.text;
    auto ws = json::parse(post_ws.text);
    EXPECT_EQ(ws["hash"], legacy_hash);

    auto list = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + legacy_hash + "/sessions")});
    ASSERT_EQ(list.status_code, 200) << list.text;
    auto sessions = json::parse(list.text);
    ASSERT_TRUE(sessions.is_array());
    ASSERT_EQ(sessions.size(), 1u);
    EXPECT_EQ(sessions[0]["id"], meta.id);
    EXPECT_EQ(sessions[0]["summary"], meta.summary);
    EXPECT_EQ(sessions[0]["workspace_hash"], legacy_hash);
}

// 场景: workspace-scoped create 未显式传 model 时,应从该 workspace cwd 的
// model_override.json 解析 model_name,不能使用 daemon cwd 的 override。
TEST(WebServerHttp, WorkspaceCreateUsesWorkspaceCwdModelOverride) {
    WebServerFixture fx;

    acecode::ModelProfile workspace_model;
    workspace_model.name = "workspace-model";
    workspace_model.provider = "copilot";
    workspace_model.model = "workspace-model";
    fx.cfg.saved_models.push_back(workspace_model);

    auto other_cwd_path = fx.tmp_dir / "model-override-cwd";
    std::filesystem::create_directories(other_cwd_path);
    const std::string other_cwd = other_cwd_path.string();
    const std::string other_hash = acecode::compute_cwd_hash(other_cwd);

    acecode::save_cwd_model_override(other_cwd, "workspace-model");
    CwdModelOverrideCleanup cleanup{other_cwd};

    auto post_ws = cpr::Post(cpr::Url{fx.url("/api/workspaces")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"cwd", other_cwd}}.dump()});
    ASSERT_EQ(post_ws.status_code, 201) << post_ws.text;

    auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + other_hash + "/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    auto created = json::parse(create.text);

    auto list = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + other_hash + "/sessions")});
    ASSERT_EQ(list.status_code, 200) << list.text;
    auto sessions = json::parse(list.text);
    ASSERT_TRUE(sessions.is_array());
    ASSERT_EQ(sessions.size(), 1u);
    EXPECT_EQ(sessions[0]["id"], created["session_id"]);
    EXPECT_EQ(sessions[0]["workspace_hash"], other_hash);
    EXPECT_EQ(sessions[0]["model"], "workspace-model");
}

// 场景: DELETE /api/sessions/:id 返回 204,之后 GET 看不到该 id active=true(spec 9.5)。
TEST(WebServerHttp, DeleteSessionRemovesFromList) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201);
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto del = cpr::Delete(cpr::Url{fx.url("/api/sessions/" + sid)});
    EXPECT_EQ(del.status_code, 204);

    auto list = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    auto arr = json::parse(list.text);
    for (const auto& s : arr) {
        if (s["id"] == sid && s["active"].get<bool>()) {
            FAIL() << "删除后 session 仍然 active";
        }
    }
}

// 场景: spawn_subagent 子会话(meta 带 parent_session_id)不出现在常规
// GET /api/sessions 列表;GET /api/sessions?parent=<id> 反查只返回该父会话
// 的子任务。一旦回归:子会话泄漏进侧栏,或「后台任务」面板拿不到数据。
TEST(WebServerHttp, SubagentSessionsHiddenFromListAndQueryableByParent) {
    WebServerFixture fx;
    const std::string parent_id = "20260705-090000-aaaa";
    const std::string child_id  = "20260705-090100-bbbb";

    // 手造磁盘持久化数据:父会话普通 meta,子会话 meta 带 parent_session_id。
    for (const auto& [id, parent] :
         std::vector<std::pair<std::string, std::string>>{
             {parent_id, ""}, {child_id, parent_id}}) {
        acecode::SessionMeta meta;
        meta.id = id;
        meta.cwd = fx.cwd;
        meta.updated_at = "2026-07-05T09:00:00Z";
        meta.parent_session_id = parent;
        acecode::SessionStorage::write_meta(
            acecode::SessionStorage::meta_path(fx.project_dir, id), meta);
        write_text(path_from_utf8(
            acecode::SessionStorage::session_path(fx.project_dir, id)), "");
    }

    auto list = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(list.status_code, 200);
    auto arr = json::parse(list.text);
    bool saw_parent = false;
    for (const auto& s : arr) {
        if (s["id"] == parent_id) saw_parent = true;
        EXPECT_NE(s["id"], child_id) << "子会话不应出现在常规列表";
    }
    EXPECT_TRUE(saw_parent);

    auto children = cpr::Get(cpr::Url{fx.url("/api/sessions?parent=" + parent_id)});
    ASSERT_EQ(children.status_code, 200);
    auto child_arr = json::parse(children.text);
    ASSERT_EQ(child_arr.size(), 1u) << child_arr.dump();
    EXPECT_EQ(child_arr[0]["id"], child_id);
    EXPECT_EQ(child_arr[0]["parent_session_id"], parent_id);
}

// 场景: daemon 进程 cwd 与会话自己的 cwd 不是同一个 workspace —— 单 daemon
// 经 routes_workspaces 服务多个 workspace 时这是常态(侧栏切项目并不换进程)。
// 父会话和它 spawn_subagent 出来的子会话都活在另一个 workspace 里,此时
// GET /api/sessions?parent=<id> 仍须返回带完整时间戳的子任务快照。
//
// 期望: 子任务的 created_at / updated_at 非空。这两个字段的真值只存在于
// 「会话自己 cwd 推导出的 project_dir」下的 .meta.json 里
// (SessionManager::start_session 就是这么定 project_dir_ 的),而不是调用方
// workspace 的目录 —— SessionRegistry::list_active() 出于热路径考虑不填这
// 两个字段,列表接口必须回磁盘补,补的时候就必须找对目录。
//
// 回归表现: Web 端「后台任务」面板的卡片耗时永远停在 "00s"。前端
// taskElapsedSeconds 在 createdAtMs 为 0 时直接 return 0,面板每秒 tick 也
// 推不动它;同时已结束的子任务会因为磁盘枚举扫错目录而整个消失。
TEST(WebServerHttp, SubagentQueryReadsMetaFromSessionOwnWorkspace) {
    WebServerFixture fx;
    // 另一个 workspace:与 daemon 的 fx.cwd 不同目录 → project_dir 也不同。
    const auto other_dir = fx.tmp_dir / "other-workspace";
    std::filesystem::create_directories(other_dir);
    const std::string other_cwd = acecode::path_to_utf8(other_dir);
    ASSERT_NE(other_cwd, fx.cwd);

    acecode::SessionOptions parent_opts;
    parent_opts.cwd = other_cwd;
    parent_opts.preset_session_id = "xws-parent";
    const auto parent_id = fx.registry->create(parent_opts);

    acecode::SessionOptions child_opts;
    child_opts.cwd = other_cwd;
    child_opts.preset_session_id = "xws-child";
    child_opts.parent_session_id = parent_id;
    child_opts.subagent_depth = 1;
    const auto child_id = fx.registry->create(child_opts);

    // 会话 meta 是 lazy 落盘的:SessionManager::start_session 只填内存字段,
    // 真正建目录写 meta 的是首条消息时的 ensure_created()。真实子代理一
    // spawn 就带着 prompt 开跑,这里补一条消息对齐那个状态,否则测到的是
    // 「meta 还没写」而不是「meta 写在别的 workspace 目录里读不到」。
    {
        auto child = fx.registry->acquire(child_id);
        ASSERT_NE(child, nullptr);
        ASSERT_NE(child->sm, nullptr);
        acecode::ChatMessage child_msg;
        child_msg.role = "user";
        child_msg.content = "子任务 prompt";
        child->sm->on_message(child_msg);
    }

    auto children = cpr::Get(cpr::Url{fx.url("/api/sessions?parent=" + parent_id)});
    ASSERT_EQ(children.status_code, 200) << children.text;
    auto arr = json::parse(children.text);
    ASSERT_EQ(arr.size(), 1u) << arr.dump();
    EXPECT_EQ(arr[0]["id"], child_id);
    EXPECT_FALSE(arr[0].value("created_at", std::string{}).empty())
        << "跨 workspace 时子任务 created_at 读空 → 后台任务卡片耗时恒为 00s: "
        << arr.dump();
    EXPECT_FALSE(arr[0].value("updated_at", std::string{}).empty())
        << "updated_at 同源,读空后已结束任务的耗时也算不出来";

    // 会话存储落在真实 acecode 数据目录(fixture 只托管 tmp_dir),自己收尾。
    std::error_code cleanup_ec;
    std::filesystem::remove_all(
        path_from_utf8(acecode::SessionStorage::get_project_dir(other_cwd)), cleanup_ec);
}

// 场景: 直接调 DELETE /api/sessions/:id?purge=1 单独永久删除一个子会话,
// 以及永久删除一个还没归档的主会话。
// 期望: 两者都 409 拒绝且磁盘数据原地不动 —— 子会话没有独立的生命周期,只随主会话
// 一起删;不带 purge 的 DELETE 只卸载内存会话,对磁盘无破坏。
// 回归: 这条兼容路由曾是后台任务面板「清除」的实现,子会话一点就被永久删除,
// 用户要求子会话始终跟随主会话(事后分析要完整上下文)。
TEST(WebServerHttp, PurgeRejectsSubagentAndUnarchivedMainSession) {
    WebServerFixture fx;
    const std::string parent_id = "20260705-091000-cccc";
    const std::string child_id  = "20260705-091100-dddd";
    for (const auto& [id, parent] :
         std::vector<std::pair<std::string, std::string>>{
             {parent_id, ""}, {child_id, parent_id}}) {
        acecode::SessionMeta meta;
        meta.id = id;
        meta.cwd = fx.cwd;
        meta.parent_session_id = parent;
        acecode::SessionStorage::write_meta(
            acecode::SessionStorage::meta_path(fx.project_dir, id), meta);
        write_text(path_from_utf8(
            acecode::SessionStorage::session_path(fx.project_dir, id)), "");
    }

    // 未归档主会话 purge → 409,文件原地不动。
    auto bad = cpr::Delete(cpr::Url{fx.url("/api/sessions/" + parent_id + "?purge=1")});
    EXPECT_EQ(bad.status_code, 409);
    EXPECT_TRUE(std::filesystem::exists(path_from_utf8(
        acecode::SessionStorage::meta_path(fx.project_dir, parent_id))));

    // 子会话单独 purge → 409,jsonl + meta 都还在。
    auto child = cpr::Delete(cpr::Url{fx.url("/api/sessions/" + child_id + "?purge=1")});
    EXPECT_EQ(child.status_code, 409) << child.text;
    EXPECT_EQ(json::parse(child.text)["error"],
              "subagent sessions are deleted together with their main session");
    EXPECT_TRUE(std::filesystem::exists(path_from_utf8(
        acecode::SessionStorage::meta_path(fx.project_dir, child_id))));
    EXPECT_TRUE(std::filesystem::exists(path_from_utf8(
        acecode::SessionStorage::session_path(fx.project_dir, child_id))));

    // 不带 purge 的 DELETE 语义不变:对磁盘数据无破坏。
    auto plain = cpr::Delete(cpr::Url{fx.url("/api/sessions/" + parent_id)});
    EXPECT_EQ(plain.status_code, 204);
    EXPECT_TRUE(std::filesystem::exists(path_from_utf8(
        acecode::SessionStorage::meta_path(fx.project_dir, parent_id))));
}

// 场景: 主会话下有两个子会话(其中一个带着上一版面板「归档」留下的标记),
// 有人试图单独归档 / 永久删除子会话,之后用户把主会话归档并在设置里永久删除。
// 期望: 单独归档、单独永久删除子会话都 409;?parent= 列表照常列出全部子会话
// (不看归档标记);「已归档会话」列表只列主会话;主会话永久删除时连同全部子会话
// 一起删除,别的主会话及其子会话不受影响。
// 回归: 子会话曾能被面板「清除」/「归档」单独处理,用户要求子会话始终跟随主会话;
// 只删主会话不删子会话又会留下永远清不掉的孤儿记录。
TEST(WebServerHttp, PurgingArchivedMainSessionCascadesToItsSubagents) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    const std::string parent_id = "20261003-090000-aaaa";
    const std::string child_a = "20261003-090100-bbbb";
    const std::string child_b = "20261003-090200-cccc";
    const std::string other_parent = "20261003-090300-dddd";
    const std::string other_child = "20261003-090400-eeee";
    for (const auto& [id, parent] :
         std::vector<std::pair<std::string, std::string>>{
             {parent_id, ""}, {child_a, parent_id}, {child_b, parent_id},
             {other_parent, ""}, {other_child, other_parent}}) {
        acecode::SessionMeta meta;
        meta.id = id;
        meta.cwd = fx.cwd;
        meta.parent_session_id = parent;
        meta.archived = id == child_a;  // 上一版面板「归档」留下的标记
        acecode::SessionStorage::write_meta(
            acecode::SessionStorage::meta_path(fx.project_dir, id), meta);
        write_text(path_from_utf8(
            acecode::SessionStorage::session_path(fx.project_dir, id)), "");
    }
    const auto exists = [&](const std::string& id) {
        return std::filesystem::exists(path_from_utf8(
                   acecode::SessionStorage::meta_path(fx.project_dir, id))) &&
               std::filesystem::exists(path_from_utf8(
                   acecode::SessionStorage::session_path(fx.project_dir, id)));
    };
    const auto ids_of = [](const cpr::Response& r) {
        std::vector<std::string> ids;
        for (const auto& item : json::parse(r.text)) {
            ids.push_back(item.value("id", std::string{}));
        }
        return ids;
    };
    const auto contains = [](const std::vector<std::string>& ids, const std::string& id) {
        return std::find(ids.begin(), ids.end(), id) != ids.end();
    };

    // 子会话不能单独归档,也不能单独永久删除。
    auto archive_child = cpr::Put(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/" + child_b + "/archive")});
    EXPECT_EQ(archive_child.status_code, 409) << archive_child.text;
    EXPECT_FALSE(acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, child_b)).archived);
    auto purge_child = cpr::Delete(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/" + child_a + "?purge=1")});
    EXPECT_EQ(purge_child.status_code, 409) << purge_child.text;
    EXPECT_TRUE(exists(child_a)) << "子会话不能被单独永久删除";

    // 后台任务列表列出全部子会话,带旧归档标记的也在。
    auto tasks = cpr::Get(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions?parent=" + parent_id)});
    ASSERT_EQ(tasks.status_code, 200) << tasks.text;
    const auto task_ids = ids_of(tasks);
    EXPECT_TRUE(contains(task_ids, child_a)) << "子会话始终跟随主会话出现在面板里";
    EXPECT_TRUE(contains(task_ids, child_b));

    // 主会话归档后,「已归档会话」列表只列主会话,不列子会话。
    auto archive_parent = cpr::Put(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/" + parent_id + "/archive")});
    ASSERT_EQ(archive_parent.status_code, 200) << archive_parent.text;
    auto archived = cpr::Get(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions?archived=1")});
    ASSERT_EQ(archived.status_code, 200) << archived.text;
    const auto archived_ids = ids_of(archived);
    EXPECT_TRUE(contains(archived_ids, parent_id));
    EXPECT_FALSE(contains(archived_ids, child_a));

    // 永久删除主会话:它的子会话(归档与否)一起删除,别的会话原样保留。
    auto purge = cpr::Delete(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions/" + parent_id + "?purge=1")});
    EXPECT_EQ(purge.status_code, 204) << purge.text;
    EXPECT_FALSE(std::filesystem::exists(path_from_utf8(
        acecode::SessionStorage::meta_path(fx.project_dir, parent_id))));
    for (const auto& id : {child_a, child_b}) {
        EXPECT_FALSE(std::filesystem::exists(path_from_utf8(
            acecode::SessionStorage::meta_path(fx.project_dir, id)))) << id;
        EXPECT_FALSE(std::filesystem::exists(path_from_utf8(
            acecode::SessionStorage::session_path(fx.project_dir, id)))) << id;
    }
    EXPECT_TRUE(exists(other_parent));
    EXPECT_TRUE(exists(other_child)) << "别的主会话的子会话不能被连带删除";
}

// 场景: GET /api/sessions/:id/messages 第一次(无 since)返回 {events:[], messages:[]}。
// 测试不真跑 LLM,所以两个数组都是空 — 但 wire format 必须正确(spec 9.6)。
TEST(WebServerHttp, GetMessagesReturnsEventsAndMessagesSchema) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201);
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto r = cpr::Get(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")});
    ASSERT_EQ(r.status_code, 200);
    auto j = json::parse(r.text);
    EXPECT_TRUE(j.contains("events")) << "首次拉取 schema 应含 events";
    EXPECT_TRUE(j.contains("messages")) << "首次拉取 schema 应含 messages";
    EXPECT_TRUE(j["events"].is_array());
    EXPECT_TRUE(j["messages"].is_array());
}

// 场景:首次打开/切回 Web 会话时,即使 goal_updated 事件已在订阅前发出,
// /messages 也必须携带当前 goal 快照,否则用户看不到停止 /goal 的入口。
TEST(WebServerHttp, GetMessagesIncludesCurrentGoalSnapshot) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201);
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_TRUE(entry->sm);
    ASSERT_TRUE(entry->sm->goal_store()->replace_thread_goal(
        sid, "stop this goal from web", std::nullopt, acecode::ThreadGoalStatus::Active));

    auto r = cpr::Get(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    ASSERT_TRUE(j.contains("goal")) << r.text;
    EXPECT_EQ(j["goal"]["status"], "active");
    EXPECT_EQ(j["goal"]["objective"], "stop this goal from web");
    ASSERT_TRUE(j.contains("busy")) << r.text;
    EXPECT_FALSE(j["busy"].get<bool>());
}

// 场景:桌面 TodoWrite 底栏清空按钮走 workspace-scoped API,必须同时清掉
// active SessionManager 内存状态和 meta 快照,否则刷新历史后待办事项会回来。
TEST(WebServerHttp, ClearWorkspaceSessionTodosPersistsEmptyState) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    auto post = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_TRUE(entry->sm);
    entry->sm->set_todos({
        acecode::TodoItem{"todo-1", "List current folder content", "completed"},
        acecode::TodoItem{"todo-2", "Summarize result", "pending"},
    });
    ASSERT_EQ(entry->sm->current_todos().size(), 2u);

    auto clear = cpr::Delete(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions/" + sid + "/todos")});
    ASSERT_EQ(clear.status_code, 200) << clear.text;
    auto body = json::parse(clear.text);
    EXPECT_EQ(body["session_id"], sid);
    ASSERT_TRUE(body["todos"].is_array());
    EXPECT_TRUE(body["todos"].empty());
    EXPECT_EQ(body["todo_summary"]["total"], 0);
    EXPECT_EQ(body["todo_summary"]["completed"], 0);
    EXPECT_TRUE(entry->sm->current_todos().empty());

    auto meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid));
    EXPECT_TRUE(meta.todos.empty());
}

// 场景: GET /api/sessions/:id/messages?since=N 走 replay-only 路径,返回的是
// 数组(不带 messages 包裹)。SubscribeListener 在事件数=0 时返回空数组 200。
TEST(WebServerHttp, GetMessagesWithSinceReturnsArrayOnly) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto r = cpr::Get(cpr::Url{fx.url("/api/sessions/" + sid + "/messages?since=100")});
    ASSERT_EQ(r.status_code, 200);
    auto j = json::parse(r.text);
    EXPECT_TRUE(j.is_array());
}

TEST(WebServerHttp, TrajectoryRoutePaginatesMixedFactsAndRejectsWrongScope) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    const auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_TRUE(entry->sm);
    acecode::ChatMessage legacy_user;
    legacy_user.role = "user";
    legacy_user.uuid = "legacy-turn";
    legacy_user.content = "legacy prefix";
    entry->sm->on_message(legacy_user);
    ASSERT_TRUE(entry->sm->record_trajectory_event(
        "model_request", {{"step_index", 1}}, 2000));
    ASSERT_TRUE(entry->sm->record_trajectory_event(
        "model_response", {{"step_index", 1}, {"content", "done"}}, 2100));

    const std::string workspace_hash = acecode::compute_cwd_hash(fx.cwd);
    auto first = cpr::Get(cpr::Url{fx.url(
        "/api/sessions/" + sid +
        "/trajectory?after=0&legacy_after=0&limit=1&workspace=" +
        workspace_hash)});
    ASSERT_EQ(first.status_code, 200) << first.text;
    const auto first_body = json::parse(first.text);
    EXPECT_EQ(first_body["source"], "mixed");
    EXPECT_EQ(first_body["next_after"], 1);
    EXPECT_EQ(first_body["legacy_next_after"], 1);
    EXPECT_EQ(first_body["has_more"], true);
    ASSERT_EQ(first_body["records"].size(), 2u);
    EXPECT_EQ(first_body["records"][0]["type"], "legacy_user_message");
    EXPECT_EQ(first_body["records"][1]["type"], "model_request");

    auto second = cpr::Get(cpr::Url{fx.url(
        "/api/sessions/" + sid +
        "/trajectory?after=1&legacy_after=1&limit=1&workspace=" +
        workspace_hash)});
    ASSERT_EQ(second.status_code, 200) << second.text;
    const auto second_body = json::parse(second.text);
    ASSERT_EQ(second_body["records"].size(), 1u);
    EXPECT_EQ(second_body["records"][0]["type"], "model_response");
    EXPECT_EQ(second_body["next_after"], 2);
    EXPECT_EQ(second_body["has_more"], false);

    auto tail = cpr::Get(cpr::Url{fx.url(
        "/api/sessions/" + sid +
        "/trajectory?tail=1&limit=1&workspace=" + workspace_hash)});
    ASSERT_EQ(tail.status_code, 200) << tail.text;
    const auto tail_body = json::parse(tail.text);
    ASSERT_EQ(tail_body["records"].size(), 2u);
    EXPECT_EQ(tail_body["records"][0]["type"], "legacy_user_message");
    EXPECT_EQ(tail_body["records"][1]["type"], "model_response");
    EXPECT_EQ(tail_body["first_sequence"], 2);
    EXPECT_EQ(tail_body["legacy_first_index"], 0);
    EXPECT_EQ(tail_body["recorded_latest_sequence"], 2);
    EXPECT_EQ(tail_body["recorded_has_older"], true);
    EXPECT_EQ(tail_body["legacy_has_older"], false);

    auto older = cpr::Get(cpr::Url{fx.url(
        "/api/sessions/" + sid +
        "/trajectory?tail=1&before=2&legacy_before=0&limit=1&workspace=" +
        workspace_hash)});
    ASSERT_EQ(older.status_code, 200) << older.text;
    const auto older_body = json::parse(older.text);
    ASSERT_EQ(older_body["records"].size(), 1u);
    EXPECT_EQ(older_body["records"][0]["type"], "model_request");
    EXPECT_EQ(older_body["first_sequence"], 1);
    EXPECT_TRUE(older_body["legacy_first_index"].is_null());
    EXPECT_EQ(older_body["recorded_has_older"], false);
    EXPECT_EQ(older_body["legacy_has_older"], false);

    auto wrong_scope = cpr::Get(cpr::Url{fx.url(
        "/api/sessions/" + sid +
        "/trajectory?workspace=wrong-workspace")});
    EXPECT_EQ(wrong_scope.status_code, 404) << wrong_scope.text;

    auto denied = cpr::Get(
        cpr::Url{fx.url("/api/sessions/" + sid + "/trajectory")},
        cpr::Header{{"Origin", "http://localhost:5173"}});
    EXPECT_EQ(denied.status_code, 401) << denied.text;
}

TEST(WebServerHttp, TrajectoryRouteProjectsInactiveLegacySession) {
    WebServerFixture fx;
    const auto legacy_cwd_path = fx.tmp_dir / "legacy-trajectory-workspace";
    std::filesystem::create_directories(legacy_cwd_path);
    const std::string legacy_cwd = legacy_cwd_path.string();
    const std::string legacy_hash = acecode::compute_cwd_hash(legacy_cwd);

    auto add_workspace = cpr::Post(
        cpr::Url{fx.url("/api/workspaces")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"cwd", legacy_cwd}}.dump()});
    ASSERT_EQ(add_workspace.status_code, 201) << add_workspace.text;

    const auto legacy_project_dir =
        acecode::SessionStorage::get_project_dir(legacy_cwd);
    RemoveTreeOnExit cleanup{path_from_utf8(legacy_project_dir)};
    acecode::SessionManager writer;
    writer.start_session(legacy_cwd, "stub", "stub-model");
    acecode::ChatMessage user;
    user.role = "user";
    user.uuid = "old-turn";
    user.content = "old transcript fact";
    writer.on_message(user);
    const std::string sid = writer.current_session_id();
    writer.finalize();

    auto response = cpr::Get(cpr::Url{fx.url(
        "/api/sessions/" + sid +
        "/trajectory?after=0&legacy_after=0&limit=25&workspace=" +
        legacy_hash)});
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto body = json::parse(response.text);
    EXPECT_EQ(body["source"], "legacy");
    EXPECT_EQ(body["workspace_hash"], legacy_hash);
    ASSERT_EQ(body["records"].size(), 1u);
    EXPECT_EQ(body["records"][0]["payload"]["content"],
              "old transcript fact");
    EXPECT_TRUE(body["records"][0]["timestamp_ms"].is_null());
    ASSERT_TRUE(body["missing_capabilities"].is_array());
    EXPECT_NE(std::find(body["missing_capabilities"].begin(),
                        body["missing_capabilities"].end(), "ttft"),
              body["missing_capabilities"].end());
}

// 场景:POST /api/sessions/:id/messages 只负责把输入交给 daemon 的
// AgentLoop 入队,不依赖当前 WebSocket 连接是否还绑定该会话。
// 批注消息与普通消息走同一条路径:没有批次标识、没有回执、没有对账分支。
TEST(WebServerHttp, PostMessageQueuesAnnotationTextWithClientMessageId) {
    WebServerFixture fx;
    auto create = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto session_id = json::parse(create.text)["session_id"].get<std::string>();
    auto entry = fx.registry->acquire(session_id);
    ASSERT_NE(entry, nullptr);
    acecode::ChatMessage context;
    context.role = "user";
    context.uuid = "annotation-http-context";
    context.is_meta = true;
    context.subtype = acecode::kRequestContextSnapshot;
    context.content = R"(<request-context>
<execution>
Shell sandbox: read-only
</execution>
</request-context>)";
    context.metadata = {{"request_context_version", 1},
                        {"context_state", {{"execution", "Shell sandbox: read-only"}}}};
    entry->loop->push_message(context);
    entry->sm->on_message(context);
    const auto url = fx.url("/api/sessions/" + session_id + "/messages");
    const json payload{{"text", "annotation changes"},
                       {"client_message_id", "annotation-client-1"}};
    const auto queued = cpr::Post(cpr::Url{url},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{payload.dump()});
    ASSERT_EQ(queued.status_code, 202) << queued.text;
    const auto receipt = json::parse(queued.text);
    EXPECT_TRUE(receipt["queued"].get<bool>());
    EXPECT_FALSE(receipt.contains("annotation_batch_id"));

    int user_messages = 0;
    bool context_seen = false;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto response = cpr::Get(cpr::Url{url});
        ASSERT_EQ(response.status_code, 200) << response.text;
        user_messages = 0;
        const auto body = json::parse(response.text);
        for (const auto& message : body["messages"]) {
            const auto record = acecode::deserialize_message_json(message);
            if (record.uuid == context.uuid) {
                EXPECT_TRUE(acecode::is_request_context_record(record));
                context_seen = true;
            }
            if (!acecode::is_real_user_message(record)) continue;
            ++user_messages;
            EXPECT_EQ(message.value("content", ""), "annotation changes");
            ASSERT_TRUE(record.metadata.is_object());
            EXPECT_EQ(record.metadata.value("client_message_id", ""), "annotation-client-1");
        }
        if (user_messages != 0) break;
        std::this_thread::sleep_for(20ms);
    }
    EXPECT_EQ(user_messages, 1);
    EXPECT_TRUE(context_seen);
}

TEST(WebServerHttp, PostMessageQueuesInputInDaemonSession) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201);
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto invalid = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"text":"invalid swarm","swarm_mode":"true"})"});
    ASSERT_EQ(invalid.status_code, 400) << invalid.text;
    // add-mesh-swarm-mode:swarm_mode 升级为 "star" | "mesh" | "off",旧客户端的布尔仍兼容。
    EXPECT_EQ(
        json::parse(invalid.text)["error"],
        R"(swarm_mode must be "star", "mesh" or false)");

    auto queued = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({
                                "text":"hello from http submit",
                                "client_message_id":"queued-test-1",
                                "swarm_mode":true
                            })"});
    ASSERT_EQ(queued.status_code, 202) << queued.text;
    EXPECT_TRUE(json::parse(queued.text)["queued"].get<bool>());

    bool found = false;
    auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline && !found) {
        auto r = cpr::Get(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")});
        ASSERT_EQ(r.status_code, 200) << r.text;
        auto j = json::parse(r.text);
        for (const auto& m : j["messages"]) {
            if (m.value("role", "") == "user" &&
                m.value("content", "") == "hello from http submit" &&
                m.contains("metadata") && m["metadata"].is_object() &&
                m["metadata"].value("client_message_id", "") == "queued-test-1" &&
                m["metadata"].value("swarm_mode", std::string{}) == "star") {
                found = true;
                break;
            }
        }
        if (!found) std::this_thread::sleep_for(20ms);
    }
    EXPECT_TRUE(found) << "HTTP submit should be owned by daemon session";

    // 蜂群模式是会话级状态:旧客户端的 true 等价星型,会话列表随之报告。
    bool listed_star = false;
    auto sessions = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(sessions.status_code, 200) << sessions.text;
    for (const auto& s : json::parse(sessions.text)) {
        if (s.value("id", std::string{}) == sid) {
            listed_star = s.value("swarm_mode", std::string{}) == "star";
        }
    }
    EXPECT_TRUE(listed_star) << sessions.text;

    auto ordinary = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({
            "text":"ordinary follow-up",
            "client_message_id":"queued-test-2"
        })"});
    ASSERT_EQ(ordinary.status_code, 202) << ordinary.text;

    bool ordinary_found = false;
    // The first queued turn still has to finish before the same AgentLoop can
    // persist this follow-up. On loaded Windows builders that teardown path can
    // exceed two seconds even though the queue is healthy, so use the fixture's
    // normal integration-test allowance rather than a scheduler-sensitive bound.
    deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline && !ordinary_found) {
        auto r = cpr::Get(
            cpr::Url{fx.url("/api/sessions/" + sid + "/messages")});
        ASSERT_EQ(r.status_code, 200) << r.text;
        auto j = json::parse(r.text);
        for (const auto& m : j["messages"]) {
            if (m.value("role", "") == "user" &&
                m.value("content", "") == "ordinary follow-up" &&
                m.contains("metadata") && m["metadata"].is_object() &&
                m["metadata"].value("client_message_id", "") ==
                    "queued-test-2" &&
                !m["metadata"].contains("swarm_mode")) {
                ordinary_found = true;
                break;
            }
        }
        if (!ordinary_found) std::this_thread::sleep_for(20ms);
    }
    EXPECT_TRUE(ordinary_found)
        << "ordinary follow-up should not inherit swarm metadata";
}

TEST(WebServerHttp, PostMessageWithoutSessionReferencesKeepsTextUnchanged) {
    WebServerFixture fx;
    auto create = cpr::Post(
        cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string session_id =
        json::parse(create.text)["session_id"].get<std::string>();

    auto queued = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + session_id + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "reference-free message"},
            {"client_message_id", "reference-free-route-1"},
        }.dump()});
    ASSERT_EQ(queued.status_code, 202) << queued.text;

    bool found = false;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline && !found) {
        auto response = cpr::Get(cpr::Url{
            fx.url("/api/sessions/" + session_id + "/messages")});
        ASSERT_EQ(response.status_code, 200) << response.text;
        const auto body = json::parse(response.text);
        for (const auto& message : body["messages"]) {
            if (message.value("role", "") != "user" ||
                !message.contains("metadata") ||
                !message["metadata"].is_object() ||
                message["metadata"].value("client_message_id", "") !=
                    "reference-free-route-1") {
                continue;
            }
            EXPECT_EQ(message.value("content", ""), "reference-free message");
            EXPECT_FALSE(message["metadata"].contains("session_references"));
            found = true;
            break;
        }
        if (!found) std::this_thread::sleep_for(20ms);
    }
    EXPECT_TRUE(found)
        << "reference-free payload should retain the existing message behavior";
}

TEST(WebServerHttp, PostMessageExpandsValidatedSessionReferences) {
    WebServerFixture fx;
    auto create_source = cpr::Post(
        cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(create_source.status_code, 201) << create_source.text;
    const std::string source_id =
        json::parse(create_source.text)["session_id"].get<std::string>();
    auto source_entry = fx.registry->acquire(source_id);
    ASSERT_TRUE(source_entry);
    ASSERT_TRUE(source_entry->sm);
    source_entry->sm->set_session_title("Source session");

    acecode::ChatMessage source_user;
    source_user.role = "user";
    source_user.content = "the source requirement";
    source_entry->sm->on_message(source_user);
    acecode::ChatMessage source_assistant;
    source_assistant.role = "assistant";
    source_assistant.content = "the source answer";
    source_entry->sm->on_message(source_assistant);

    auto create_target = cpr::Post(
        cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(create_target.status_code, 201) << create_target.text;
    const std::string target_id =
        json::parse(create_target.text)["session_id"].get<std::string>();
    const std::string workspace_hash = acecode::compute_cwd_hash(fx.cwd);

    auto malformed = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + target_id + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "bad"},
            {"session_references", json::object()},
        }.dump()});
    ASSERT_EQ(malformed.status_code, 400) << malformed.text;
    EXPECT_EQ(
        json::parse(malformed.text)["error"],
        "session_references must be an array");

    auto self_reference = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + target_id + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "self"},
            {"session_references", json::array({json{
                {"session_id", target_id},
                {"workspace_hash", workspace_hash},
                {"no_workspace", false},
                {"title", "Self"},
                {"workspace_name", "fixture"},
            }})},
        }.dump()});
    ASSERT_EQ(self_reference.status_code, 400) << self_reference.text;
    EXPECT_EQ(
        json::parse(self_reference.text)["error"],
        "cannot reference the current session");

    auto missing = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + target_id + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "missing"},
            {"session_references", json::array({json{
                {"session_id", "missing-session"},
                {"workspace_hash", workspace_hash},
                {"no_workspace", false},
                {"title", "Missing"},
                {"workspace_name", "fixture"},
            }})},
        }.dump()});
    ASSERT_EQ(missing.status_code, 404) << missing.text;
    EXPECT_EQ(
        json::parse(missing.text)["error"],
        "referenced session not found");

    auto queued = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + target_id + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "Compare @Source session"},
            {"client_message_id", "session-reference-route-1"},
            {"session_references", json::array({json{
                {"session_id", source_id},
                {"workspace_hash", workspace_hash},
                {"no_workspace", false},
                {"title", "Client title"},
                {"workspace_name", "Client workspace"},
            }})},
        }.dump()});
    ASSERT_EQ(queued.status_code, 202) << queued.text;

    bool found = false;
    auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline && !found) {
        auto response = cpr::Get(cpr::Url{
            fx.url("/api/sessions/" + target_id + "/messages")});
        ASSERT_EQ(response.status_code, 200) << response.text;
        const auto body = json::parse(response.text);
        for (const auto& message : body["messages"]) {
            if (message.value("role", "") != "user" ||
                !message.contains("metadata") ||
                !message["metadata"].is_object() ||
                message["metadata"].value("client_message_id", "") !=
                    "session-reference-route-1") {
                continue;
            }
            const std::string content = message.value("content", "");
            EXPECT_NE(
                content.find("Referenced ACECode session context follows"),
                std::string::npos);
            EXPECT_NE(content.find("Title: Source session"), std::string::npos);
            EXPECT_NE(content.find("User:\nthe source requirement"), std::string::npos);
            EXPECT_NE(content.find("Assistant:\nthe source answer"), std::string::npos);
            EXPECT_NE(
                content.find("Current user request:\nCompare @Source session"),
                std::string::npos);
            EXPECT_EQ(
                message["metadata"].value("display_text", ""),
                "Compare @Source session");
            ASSERT_TRUE(message["metadata"].contains("session_references"));
            const auto& references =
                message["metadata"]["session_references"];
            ASSERT_EQ(references.size(), 1u);
            EXPECT_EQ(references[0]["session_id"], source_id);
            EXPECT_EQ(references[0]["workspace_hash"], workspace_hash);
            EXPECT_EQ(references[0]["title"], "Source session");
            EXPECT_NE(references[0]["workspace_name"], "Client workspace");
            found = true;
            break;
        }
        if (!found) std::this_thread::sleep_for(20ms);
    }
    EXPECT_TRUE(found)
        << "valid reference should preserve display text and expand model context";
}

TEST(WebServerHttp, RetryLastUserMessageValidatesRequestAndPreservesInput) {
    WebServerFixture fx;
    const auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({})"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto sid = json::parse(created.text)["session_id"].get<std::string>();
    auto post = [&](const std::string& body) {
        return cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages/retry")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body});
    };
    for (const auto& body : {"{", "[]", "{}",
         R"({"expected_user_message_id":1})", R"({"expected_user_message_id":""})",
         R"({"expected_user_message_id":"user-1","text":"new input"})"}) {
        EXPECT_EQ(post(body).status_code, 400) << body;
    }
    const auto request = R"({"expected_user_message_id":"retry-http-user"})";
    EXPECT_EQ(post(request).status_code, 409);
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    auto provider = std::make_shared<acecode_test::StubLlmProvider>();
    provider->push_text("retried");
    provider->set_latency_ms(150);
    install_test_provider(*entry, provider);
    acecode::ChatMessage user;
    user.role = "user";
    user.uuid = "retry-http-user";
    user.content = "original input";
    entry->loop->push_message(user);
    entry->sm->on_message(user);
    EXPECT_EQ(post(R"({"expected_user_message_id":"stale"})").status_code, 409);
    const auto accepted = post(request);
    ASSERT_EQ(accepted.status_code, 202) << accepted.text;
    EXPECT_EQ(json::parse(accepted.text)["user_message_id"], user.uuid);
    EXPECT_EQ(post(request).status_code, 409);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (entry->loop->has_pending_work() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(5ms);
    }
    ASSERT_FALSE(entry->loop->has_pending_work());
    EXPECT_EQ(provider->turn_count(), 1);
    const auto messages = entry->sm->load_active_messages();
    EXPECT_EQ(std::count_if(messages.begin(), messages.end(), [](const auto& message) {
        return acecode::is_real_user_message(message);
    }), 1);
    const auto persisted_user = std::find_if(
        messages.begin(), messages.end(), acecode::is_real_user_message);
    ASSERT_NE(persisted_user, messages.end());
    EXPECT_EQ(persisted_user->uuid, user.uuid);
    EXPECT_EQ(persisted_user->content, user.content);
    EXPECT_EQ(post(request).status_code, 409);
}

TEST(WebServerHttp, TurnSteerValidatesIdentityAndCommitsAcceptedInput) {
    WebServerFixture fx;
    auto create = cpr::Post(
        cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string sid =
        json::parse(create.text)["session_id"].get<std::string>();

    auto missing_expected = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/turn/steer")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"text":"guide"})"});
    ASSERT_EQ(missing_expected.status_code, 400) << missing_expected.text;
    EXPECT_EQ(
        json::parse(missing_expected.text)["error"],
        "EXPECTED_TURN_ID_REQUIRED");

    auto unknown = cpr::Post(
        cpr::Url{fx.url("/api/sessions/missing-session/turn/steer")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"text":"guide","expected_turn_id":"turn-1"})"});
    ASSERT_EQ(unknown.status_code, 404) << unknown.text;
    EXPECT_EQ(json::parse(unknown.text)["error"], "UNKNOWN_SESSION");

    auto unknown_structured = cpr::Post(
        cpr::Url{fx.url(
            "/api/sessions/missing-session/turn/steer")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({
            "contexts":[{"type":"browser","url":"https://example.test"}],
            "expected_turn_id":"turn-1"
        })"});
    ASSERT_EQ(unknown_structured.status_code, 404)
        << unknown_structured.text;
    EXPECT_EQ(
        json::parse(unknown_structured.text)["error"],
        "UNKNOWN_SESSION");

    auto idle = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/turn/steer")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"text":"guide","expected_turn_id":"turn-1"})"});
    ASSERT_EQ(idle.status_code, 409) << idle.text;
    EXPECT_EQ(json::parse(idle.text)["error"], "NO_ACTIVE_TURN");

    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    ASSERT_TRUE(entry->model_binding);
    auto provider = std::make_shared<TurnSteeringProvider>();
    install_test_provider(*entry, provider);
    entry->loop->submit("start");
    ASSERT_TRUE(provider->wait_for_first_started(2s));
    const std::string turn_id = entry->loop->active_turn_id();
    ASSERT_FALSE(turn_id.empty());

    auto runtime = cpr::Get(
        cpr::Url{fx.url("/api/sessions/" + sid + "/messages")});
    ASSERT_EQ(runtime.status_code, 200) << runtime.text;
    EXPECT_EQ(json::parse(runtime.text)["active_turn_id"], turn_id);

    auto mismatch = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/turn/steer")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "wrong turn"},
            {"expected_turn_id", "replacement-turn"},
        }.dump()});
    ASSERT_EQ(mismatch.status_code, 409) << mismatch.text;
    auto mismatch_body = json::parse(mismatch.text);
    EXPECT_EQ(mismatch_body["error"], "TURN_MISMATCH");
    EXPECT_EQ(mismatch_body["active_turn_id"], turn_id);

    auto accepted = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/turn/steer")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "keep the API stable"},
            {"composer_content", {{"version", 1}, {"parts", json::array({
                json{{"type", "text"}, {"text", "keep the API stable"}}
            })}}},
            {"expected_turn_id", turn_id},
            {"client_message_id", "guide-http-1"},
        }.dump()});
    ASSERT_EQ(accepted.status_code, 202) << accepted.text;
    auto accepted_body = json::parse(accepted.text);
    EXPECT_TRUE(accepted_body["accepted"].get<bool>());
    EXPECT_EQ(accepted_body["turn_id"], turn_id);
    EXPECT_EQ(accepted_body["client_message_id"], "guide-http-1");

    provider->release_first();
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (entry->loop->is_busy() &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(10ms);
    }
    ASSERT_FALSE(entry->loop->is_busy());
    ASSERT_EQ(provider->call_count(), 2);

    const auto second_request = provider->request(1);
    ASSERT_FALSE(second_request.empty());
    EXPECT_EQ(second_request.back().role, "user");
    EXPECT_NE(
        second_request.back().content.find("keep the API stable"),
        std::string::npos);
    EXPECT_EQ(
        second_request.back().metadata.value("client_message_id", ""),
        "guide-http-1");
    EXPECT_TRUE(second_request.back().metadata.value("turn_steer", false));
    ASSERT_TRUE(second_request.back().metadata.contains("composer_content"));
    EXPECT_EQ(second_request.back().metadata["composer_content"]["parts"][0]["text"],
              "keep the API stable");
    EXPECT_EQ(second_request.back().metadata.value("turn_id", ""), turn_id);
}

TEST(WebServerHttp, TurnInterruptAbortsAndStartsPriorityReplacementTurn) {
    WebServerFixture fx;
    auto create = cpr::Post(
        cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string sid =
        json::parse(create.text)["session_id"].get<std::string>();

    auto missing_expected = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/turn/interrupt")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"text":"interrupt now"})"});
    ASSERT_EQ(missing_expected.status_code, 400) << missing_expected.text;
    EXPECT_EQ(
        json::parse(missing_expected.text)["error"],
        "EXPECTED_TURN_ID_REQUIRED");

    auto unknown = cpr::Post(
        cpr::Url{fx.url(
            "/api/sessions/missing-session/turn/interrupt")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"text":"interrupt now","expected_turn_id":"turn-1"})"});
    ASSERT_EQ(unknown.status_code, 404) << unknown.text;
    EXPECT_EQ(json::parse(unknown.text)["error"], "UNKNOWN_SESSION");

    auto idle = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/turn/interrupt")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"text":"interrupt now","expected_turn_id":"turn-1"})"});
    ASSERT_EQ(idle.status_code, 409) << idle.text;
    EXPECT_EQ(json::parse(idle.text)["error"], "NO_ACTIVE_TURN");

    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    ASSERT_TRUE(entry->model_binding);
    auto provider = std::make_shared<TurnSteeringProvider>();
    install_test_provider(*entry, provider);
    entry->loop->submit("start");
    ASSERT_TRUE(provider->wait_for_first_started(2s));
    const std::string turn_id = entry->loop->active_turn_id();
    ASSERT_FALSE(turn_id.empty());

    auto mismatch = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/turn/interrupt")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "wrong turn"},
            {"expected_turn_id", "replacement-turn"},
        }.dump()});
    ASSERT_EQ(mismatch.status_code, 409) << mismatch.text;
    EXPECT_EQ(json::parse(mismatch.text)["error"], "TURN_MISMATCH");
    EXPECT_EQ(provider->call_count(), 1)
        << "a stale interrupt must not cancel the active provider";

    entry->loop->submit("ordinary queued input");
    const auto started = std::chrono::steady_clock::now();
    auto accepted = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/turn/interrupt")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "replace immediately"},
            {"expected_turn_id", turn_id},
            {"client_message_id", "interrupt-http-1"},
            {"contexts", json::array({json{
                {"type", "browser"},
                {"url", "https://example.test"},
            }})},
        }.dump()});
    ASSERT_EQ(accepted.status_code, 202) << accepted.text;
    const auto body = json::parse(accepted.text);
    EXPECT_TRUE(body["accepted"].get<bool>());
    EXPECT_TRUE(body["interrupting"].get<bool>());
    EXPECT_EQ(body["turn_id"], turn_id);
    EXPECT_EQ(body["client_message_id"], "interrupt-http-1");

    const auto replacement_deadline =
        std::chrono::steady_clock::now() + 1s;
    while (provider->call_count() < 2 &&
           std::chrono::steady_clock::now() < replacement_deadline) {
        std::this_thread::sleep_for(5ms);
    }
    ASSERT_GE(provider->call_count(), 2)
        << "interrupt endpoint must start the replacement without release_first()";
    EXPECT_LT(std::chrono::steady_clock::now() - started, 1s);

    const auto done_deadline = std::chrono::steady_clock::now() + 3s;
    while ((provider->call_count() < 3 || entry->loop->is_busy()) &&
           std::chrono::steady_clock::now() < done_deadline) {
        std::this_thread::sleep_for(10ms);
    }
    ASSERT_EQ(provider->call_count(), 3);
    ASSERT_FALSE(entry->loop->is_busy());

    const auto replacement_request = provider->request(1);
    ASSERT_FALSE(replacement_request.empty());
    EXPECT_EQ(replacement_request.back().role, "user");
    EXPECT_NE(
        replacement_request.back().content.find("replace immediately"),
        std::string::npos);
    EXPECT_EQ(
        replacement_request.back().metadata.value("client_message_id", ""),
        "interrupt-http-1");
    EXPECT_TRUE(
        replacement_request.back().metadata.value("turn_interrupt", false));
    EXPECT_TRUE(replacement_request.back().content_parts.is_array());

    const auto ordinary_request = provider->request(2);
    ASSERT_FALSE(ordinary_request.empty());
    EXPECT_EQ(ordinary_request.back().role, "user");
    EXPECT_EQ(ordinary_request.back().content, "ordinary queued input");
}

// 场景:AskUserQuestion 挂起时,前端把输入框里的普通文本 POST 到
// /questions/interject。期望:202 回执带 turn_id / request_id /
// client_message_id;问题被收掉后同一 request_id 再插话 → 409
// NO_PENDING_QUESTION;文本作为同回合 user 消息紧跟工具结果进入第二次
// 模型请求,不开新回合。缺 request_id → 400,未知会话 → 404。
TEST(WebServerHttp, QuestionInterjectResolvesPendingQuestionInSameTurn) {
    WebServerFixture fx;
    ASSERT_TRUE(fx.tools.register_tool(
        acecode::create_ask_user_question_tool_async()));
    auto create = cpr::Post(
        cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const std::string sid =
        json::parse(create.text)["session_id"].get<std::string>();

    auto missing_request = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/questions/interject")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"text":"use fetch"})"});
    ASSERT_EQ(missing_request.status_code, 400) << missing_request.text;
    EXPECT_EQ(json::parse(missing_request.text)["error"],
              "QUESTION_REQUEST_ID_REQUIRED");

    auto unknown = cpr::Post(
        cpr::Url{fx.url("/api/sessions/missing-session/questions/interject")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"text":"use fetch","request_id":"rid-1"})"});
    ASSERT_EQ(unknown.status_code, 404) << unknown.text;
    EXPECT_EQ(json::parse(unknown.text)["error"], "UNKNOWN_SESSION");

    auto idle = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/questions/interject")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"text":"use fetch","request_id":"rid-1"})"});
    ASSERT_EQ(idle.status_code, 409) << idle.text;
    EXPECT_EQ(json::parse(idle.text)["error"], "NO_ACTIVE_TURN");

    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry && entry->loop && entry->ask_prompter);
    auto provider = std::make_shared<acecode_test::StubLlmProvider>();
    const json ask_args = {
        {"questions", json::array({{
            {"question", "Which http client?"},
            {"header", "Library"},
            {"options", json::array({
                {{"label", "axios"}, {"description", "popular"}},
                {{"label", "fetch"}, {"description", "native"}},
            })},
        }})},
    };
    provider->push_tool_call("AskUserQuestion", ask_args.dump(), "ask-http");
    provider->push_text("continuing");
    install_test_provider(*entry, provider);
    entry->loop->submit("start");

    std::string request_id;
    const auto ask_deadline = std::chrono::steady_clock::now() + 3s;
    while (request_id.empty() &&
           std::chrono::steady_clock::now() < ask_deadline) {
        const auto pending = entry->ask_prompter->snapshot_pending_requests();
        if (!pending.empty()) {
            request_id = pending.front().value("request_id", std::string{});
        } else {
            std::this_thread::sleep_for(10ms);
        }
    }
    ASSERT_FALSE(request_id.empty()) << "AskUserQuestion should be pending";
    const std::string turn_id = entry->loop->active_turn_id();
    ASSERT_FALSE(turn_id.empty());

    auto accepted = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/questions/interject")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "neither, use the built-in client"},
            {"request_id", request_id},
            {"expected_turn_id", turn_id},
            {"client_message_id", "interject-http-1"},
        }.dump()});
    ASSERT_EQ(accepted.status_code, 202) << accepted.text;
    const auto body = json::parse(accepted.text);
    EXPECT_TRUE(body["accepted"].get<bool>());
    EXPECT_EQ(body["turn_id"], turn_id);
    EXPECT_EQ(body["request_id"], request_id);
    EXPECT_EQ(body["client_message_id"], "interject-http-1");

    auto duplicate = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/questions/interject")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "second thoughts"},
            {"request_id", request_id},
        }.dump()});
    ASSERT_EQ(duplicate.status_code, 409) << duplicate.text;
    EXPECT_EQ(json::parse(duplicate.text)["error"], "NO_PENDING_QUESTION");

    const auto done_deadline = std::chrono::steady_clock::now() + 5s;
    while (entry->loop->is_busy() &&
           std::chrono::steady_clock::now() < done_deadline) {
        std::this_thread::sleep_for(10ms);
    }
    ASSERT_FALSE(entry->loop->is_busy());
    ASSERT_EQ(provider->turn_count(), 2)
        << "the interjection must continue the same turn";

    const auto second_request = provider->messages_for_turn(1);
    ASSERT_FALSE(second_request.empty());
    EXPECT_EQ(second_request.back().role, "user");
    EXPECT_EQ(second_request.back().content, "neither, use the built-in client");
    EXPECT_EQ(second_request.back().metadata.value("client_message_id", ""),
              "interject-http-1");
    EXPECT_TRUE(second_request.back().metadata.value("question_interjection", false));
    EXPECT_EQ(second_request.back().metadata.value("question_request_id", ""),
              request_id);
    for (const auto& message : entry->loop->messages()) {
        EXPECT_NE(message.content, "second thoughts");
    }
}

TEST(WebServerHttp, UploadAttachmentAndSubmitContentParts) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201);
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto upload = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"name":"screen.png","mime_type":"image/png","data_base64":"YWJj"})"});
    ASSERT_EQ(upload.status_code, 201) << upload.text;
    auto attachment = json::parse(upload.text)["attachment"];
    ASSERT_TRUE(attachment["id"].is_string());
    EXPECT_EQ(attachment["kind"], "image");
    const std::string attachment_id = attachment["id"].get<std::string>();

    auto blob = cpr::Get(
        cpr::Url{fx.url("/api/sessions/" + sid + "/attachments/" + attachment_id + "/blob")});
    ASSERT_EQ(blob.status_code, 200) << blob.text;
    EXPECT_EQ(blob.text, "abc");

    auto queued = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "describe this"},
            {"client_message_id", "queued-attachment-test-1"},
            {"attachments", json::array({json{{"id", attachment_id}}})},
        }.dump()});
    ASSERT_EQ(queued.status_code, 202) << queued.text;

    bool found = false;
    auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline && !found) {
        auto r = cpr::Get(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")});
        ASSERT_EQ(r.status_code, 200) << r.text;
        auto j = json::parse(r.text);
        for (const auto& m : j["messages"]) {
            if (m.value("role", "") != "user" ||
                m.value("content", "") != "describe this" ||
                !m.contains("content_parts") ||
                !m.contains("metadata") || !m["metadata"].is_object() ||
                m["metadata"].value("client_message_id", "") != "queued-attachment-test-1") {
                continue;
            }
            const auto& parts = m["content_parts"];
            if (parts.is_array() && parts.size() == 2 &&
                parts[1].value("type", "") == "image" &&
                parts[1]["attachment"].value("id", "") == attachment_id) {
                found = true;
                break;
            }
        }
        if (!found) std::this_thread::sleep_for(20ms);
    }
    EXPECT_TRUE(found) << "attachment content_parts should be persisted";
}

TEST(WebServerHttp, SourceBackedAttachmentPersistsAbsolutePathForModelContext) {
    WebServerFixture fx;
    const auto source_file = fx.cwd_dir / "source notes.txt";
    {
        std::ofstream output(source_file, std::ios::binary);
        output << "abc";
    }
    const auto canonical_source = std::filesystem::weakly_canonical(source_file);
    const std::string source_path = acecode::path_to_utf8(canonical_source);
    const std::string expected_source = acecode::path_to_utf8_generic(canonical_source);

    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201);
    const auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto invalid = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"name", "source notes.txt"},
            {"mime_type", "text/plain"},
            {"data_base64", "YWJj"},
            {"source_path", "relative/source notes.txt"},
        }.dump()});
    EXPECT_EQ(invalid.status_code, 400) << invalid.text;

    auto upload = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"name", "source notes.txt"},
            {"mime_type", "text/plain"},
            {"data_base64", "YWJj"},
            {"source_path", source_path},
        }.dump()});
    ASSERT_EQ(upload.status_code, 201) << upload.text;
    const auto attachment = json::parse(upload.text)["attachment"];
    EXPECT_EQ(attachment["metadata"].value("source_path", ""), expected_source);
    EXPECT_NE(attachment.value("path", ""), expected_source);
    const std::string attachment_id = attachment["id"].get<std::string>();

    auto queued = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "inspect it"},
            {"client_message_id", "source-path-message"},
            {"attachments", json::array({json{{"id", attachment_id}}})},
        }.dump()});
    ASSERT_EQ(queued.status_code, 202) << queued.text;

    bool found = false;
    std::string last_messages;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline && !found) {
        auto response = cpr::Get(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")});
        ASSERT_EQ(response.status_code, 200) << response.text;
        last_messages = response.text;
        const auto response_body = json::parse(response.text);
        for (const auto& message : response_body["messages"]) {
            if (message.value("role", "") != "user" ||
                !message.contains("metadata") || !message["metadata"].is_object() ||
                message["metadata"].value("client_message_id", "") != "source-path-message") {
                continue;
            }
            const auto& parts = message["content_parts"];
            ASSERT_TRUE(parts.is_array());
            ASSERT_EQ(parts.size(), 3u) << parts.dump(2);
            EXPECT_EQ(parts[0].value("text", ""), "inspect it");
            EXPECT_EQ(parts[1].value("type", ""), "text");
            EXPECT_NE(parts[1].value("text", "").find("absolute_path"), std::string::npos);
            EXPECT_NE(parts[1].value("text", "").find(expected_source), std::string::npos);
            EXPECT_EQ(parts[2].value("type", ""), "file");
            EXPECT_EQ(parts[2]["attachment"].value("id", ""), attachment_id);
            found = true;
            break;
        }
        if (!found) std::this_thread::sleep_for(20ms);
    }
    EXPECT_TRUE(found) << "source-backed attachment context should be persisted: "
                       << last_messages;
}

TEST(WebServerHttp, LargeDesktopFileCreatesSourceReferenceWithoutBlob) {
    WebServerFixture fx;
    const auto source_file = fx.cwd_dir / "large reference.pdf";
    {
        std::ofstream output(source_file, std::ios::binary);
        output.put('x');
    }
    const auto source_size = static_cast<std::uintmax_t>(
        acecode::kMaxAttachmentBytes) + 8192u;
    std::filesystem::resize_file(source_file, source_size);
    const auto canonical_source = std::filesystem::weakly_canonical(source_file);
    const std::string source_path = acecode::path_to_utf8(canonical_source);
    const std::string expected_source = acecode::path_to_utf8_generic(canonical_source);

    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201);
    const auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto create_reference = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"name", "large reference.pdf"},
            {"mime_type", "application/pdf"},
            {"source_path", source_path},
            {"reference_only", true},
        }.dump()});
    ASSERT_EQ(create_reference.status_code, 201) << create_reference.text;
    const auto attachment = json::parse(create_reference.text)["attachment"];
    EXPECT_EQ(attachment.value("kind", ""), "file");
    EXPECT_EQ(attachment.value("size_bytes", 0u), source_size);
    EXPECT_TRUE(attachment.value("path", "missing").empty());
    EXPECT_TRUE(attachment.value("blob_url", "missing").empty());
    EXPECT_EQ(attachment["metadata"].value("source_path", ""), expected_source);
    EXPECT_EQ(attachment["metadata"].value("storage", ""), "source_reference");
    const std::string attachment_id = attachment["id"].get<std::string>();

    auto blob = cpr::Get(cpr::Url{fx.url(
        "/api/sessions/" + sid + "/attachments/" + attachment_id + "/blob")});
    EXPECT_EQ(blob.status_code, 404) << blob.text;

    auto queued = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"text", "inspect the referenced PDF"},
            {"client_message_id", "source-reference-message"},
            {"attachments", json::array({json{{"id", attachment_id}}})},
        }.dump()});
    EXPECT_EQ(queued.status_code, 202) << queued.text;

    const auto image_file = fx.cwd_dir / "source.png";
    {
        std::ofstream output(image_file, std::ios::binary);
        output << "png";
    }
    auto image_reference = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"name", "renamed.pdf"},
            {"mime_type", "application/pdf"},
            {"source_path", acecode::path_to_utf8(image_file)},
            {"reference_only", true},
        }.dump()});
    EXPECT_EQ(image_reference.status_code, 400) << image_reference.text;

    auto missing_source = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{
            {"name", "missing.pdf"},
            {"mime_type", "application/pdf"},
            {"reference_only", true},
        }.dump()});
    EXPECT_EQ(missing_source.status_code, 400) << missing_source.text;
}

TEST(WebServerHttp, PostBuiltinCommandRejectsUnknownSession) {
    WebServerFixture fx;
    auto r = cpr::Post(cpr::Url{fx.url("/api/sessions/missing-session/commands")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{R"({"command":"init"})"});

    EXPECT_EQ(r.status_code, 404);
    auto body = json::parse(r.text);
    EXPECT_EQ(body["error"], "unknown session");
}

TEST(WebServerHttp, PostBuiltinCommandRejectsUnsupportedCommand) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201);
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto r = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/commands")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{R"({"command":"model"})"});

    EXPECT_EQ(r.status_code, 400);
    auto body = json::parse(r.text);
    EXPECT_EQ(body["error"], "unsupported command");
    EXPECT_EQ(body["command"], "model");
}

TEST(WebServerHttp, PostSideQuestionWorksBeforeFirstMainRequest) {
    auto provider = std::make_shared<TurnSteeringProvider>();
    WebServerFixture fx(WebServerFixture::SideQuestionProviderTag{}, provider);

    auto invalid = cpr::Post(
        cpr::Url{fx.url("/api/sessions/missing-session/side-question")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"question":42})"});
    ASSERT_EQ(invalid.status_code, 400) << invalid.text;
    EXPECT_EQ(json::parse(invalid.text)["error"], "INVALID_SIDE_QUESTION");

    auto missing = cpr::Post(
        cpr::Url{fx.url("/api/sessions/missing-session/side-question")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"question":"why?"})"});
    ASSERT_EQ(missing.status_code, 404) << missing.text;
    EXPECT_EQ(json::parse(missing.text)["error"], "UNKNOWN_SESSION");

    auto create = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({})"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    auto sid = json::parse(create.text)["session_id"].get<std::string>();

    auto direct = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/side-question")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"question":"why?"})"});
    ASSERT_EQ(direct.status_code, 200) << direct.text;
    auto direct_body = json::parse(direct.text);
    EXPECT_EQ(direct_body["question"], "why?");
    EXPECT_EQ(direct_body["answer"], "side");
}

// 场景: inactive 磁盘历史不在 registry 内存里时,GET messages 也应能返回
// ChatMessage 历史,让 Web 点击历史会话前可预览/补齐。
TEST(WebServerHttp, GetMessagesForInactiveDiskSessionReturnsHistory) {
    WebServerFixture fx;
    const std::string sid = "20260502-010203-abcd";
    acecode::ChatMessage msg;
    msg.role = "user";
    msg.content = "old disk prompt";
    std::filesystem::create_directories(fx.project_dir);
    acecode::SessionStorage::append_message(
        acecode::SessionStorage::session_path(fx.project_dir, sid, 0), msg);
    acecode::SessionMeta meta;
    meta.id = sid;
    meta.cwd = fx.cwd;
    meta.created_at = "2026-05-02T01:02:03Z";
    meta.updated_at = meta.created_at;
    meta.message_count = 1;
    meta.turn_count = 1;
    meta.permission_mode = "accept-edits";
    meta.last_token_usage.prompt_tokens = 32000;
    meta.last_token_usage.total_tokens = 33000;
    meta.last_token_usage.has_data = true;
    meta.last_token_usage.context_breakdown.system_prompt = 2000;
    meta.last_token_usage.context_breakdown.project_rules = 1000;
    meta.last_token_usage.context_breakdown.skills = 2000;
    meta.last_token_usage.context_breakdown.builtin_tools = 4000;
    meta.last_token_usage.context_breakdown.mcp_tools = 3000;
    meta.last_token_usage.context_breakdown.conversation = 18000;
    meta.last_token_usage.context_breakdown.dynamic_context = 2000;
    meta.last_token_usage.context_breakdown.has_data = true;
    acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid, 0), meta);

    auto r = cpr::Get(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    ASSERT_TRUE(j.contains("messages"));
    ASSERT_EQ(j["messages"].size(), 1u);
    EXPECT_EQ(j["messages"][0]["content"], "old disk prompt");
    EXPECT_EQ(j["turn_count"], 1);
    EXPECT_EQ(j["permission_mode"], "auto");
    ASSERT_TRUE(j["token_usage"].is_object());
    EXPECT_EQ(j["token_usage"]["prompt_tokens"], 32000);
    ASSERT_TRUE(j["token_usage"]["context_breakdown"].is_object());
    EXPECT_EQ(j["token_usage"]["context_breakdown"]["system_prompt"], 2000);
    EXPECT_EQ(j["token_usage"]["context_breakdown"]["conversation"], 18000);
}

TEST(WebServerHttp, RestoreFileCheckpointRestoresTrackedFile) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto* entry = fx.registry->lookup(sid);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->sm, nullptr);

    const std::string message_id = "checkpoint-user-1";
    const auto file_path = fx.cwd_dir / "tracked.txt";
    {
        std::ofstream out(file_path, std::ios::binary);
        out << "before\n";
    }
    entry->sm->begin_user_turn_checkpoint(message_id);
    entry->sm->track_file_write_before(file_path.string());
    {
        std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
        out << "after\n";
    }

    auto restore = cpr::Post(cpr::Url{
        fx.url("/api/sessions/" + sid + "/file-checkpoints/" + message_id + "/restore")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(restore.status_code, 200) << restore.text;
    auto body = json::parse(restore.text);
    EXPECT_TRUE(body["ok"].get<bool>());
    ASSERT_EQ(body["files_changed"].size(), 1u);

    std::ifstream in(file_path, std::ios::binary);
    std::string restored((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_EQ(restored, "before\n");
}

TEST(WebServerHttp, RestoreFileCheckpointRejectsMissingCheckpoint) {
    WebServerFixture fx;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    auto sid = json::parse(post.text)["session_id"].get<std::string>();

    auto restore = cpr::Post(cpr::Url{
        fx.url("/api/sessions/" + sid + "/file-checkpoints/missing-message/restore")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({})"});
    ASSERT_EQ(restore.status_code, 404) << restore.text;
    auto body = json::parse(restore.text);
    EXPECT_EQ(body["error"], "file checkpoint not found");
}

// 场景: POST /api/sessions/:id/resume 把 inactive 磁盘历史恢复进 registry,
// 之后 list_sessions 应标记 active=true。
TEST(WebServerHttp, ResumeDiskSessionActivatesIt) {
    WebServerFixture fx;
    const std::string sid = "20260502-010204-abcd";
    acecode::SessionManager sm;
    sm.start_session(fx.cwd, "test-provider", "test-model", sid);
    acecode::ChatMessage msg;
    msg.role = "user";
    msg.content = "resume me";
    sm.on_message(msg);
    sm.finalize();

    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/resume")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 200) << post.text;

    auto list = cpr::Get(cpr::Url{fx.url("/api/sessions")});
    ASSERT_EQ(list.status_code, 200);
    auto arr = json::parse(list.text);
    bool found = false;
    for (const auto& s : arr) {
        if (s["id"] == sid) {
            found = true;
            EXPECT_TRUE(s["active"].get<bool>());
        }
    }
    EXPECT_TRUE(found);
}

TEST(WebServerHttp, ConfigReadCompletesWhileSessionResumeIsBlocked) {
    BlockingResumeLocalSessionClient* blocking_client = nullptr;
    WebServerFixture fx(WebServerFixture::SessionClientFactory{
        [&blocking_client](acecode::SessionRegistry& registry)
            -> std::unique_ptr<acecode::LocalSessionClient> {
            auto client =
                std::make_unique<BlockingResumeLocalSessionClient>(registry);
            blocking_client = client.get();
            return client;
        }});
    ASSERT_NE(blocking_client, nullptr);

    std::optional<cpr::Response> resume_response;
    std::thread resume_thread([&] {
        resume_response = cpr::Post(
            cpr::Url{fx.url("/api/sessions/blocked-resume/resume")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{R"({})"},
            cpr::Timeout{2000});
    });

    if (!blocking_client->wait_for_started(1s)) {
        blocking_client->release();
        resume_thread.join();
        FAIL() << "resume request did not reach the blocking session client";
        return;
    }

    auto models = cpr::Get(
        cpr::Url{fx.url("/api/models")},
        cpr::Timeout{500});

    blocking_client->release();
    resume_thread.join();

    ASSERT_EQ(models.status_code, 200)
        << "config-read route waited for the blocked resume: "
        << models.error.message;
    ASSERT_TRUE(resume_response.has_value());
    EXPECT_EQ(resume_response->status_code, 200) << resume_response->text;
}

TEST(WebServerHttp, ExpertCapabilityCatalogIsRuntimeBackedAndSanitized) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);

    write_text(fx.cwd_dir / ".acecode" / "skills" / "available-skill" /
                   "SKILL.md",
               "---\nname: available-skill\ndescription: Available skill\n---\n");
    write_text(fx.cwd_dir / ".acecode" / "skills" / "disabled-skill" /
                   "SKILL.md",
               "---\nname: disabled-skill\ndescription: Disabled skill\n---\n");
    write_text(fx.cwd_dir / ".acecode" / "skills" / "policy-blocked-skill" /
                   "SKILL.md",
               "---\nname: policy-blocked-skill\ndescription: Blocked skill\n---\n");
    fx.cfg.skills.reuse_opencode = false;
    fx.cfg.skills.disabled = {"disabled-skill"};
    fx.cfg.skills.allowed =
        std::vector<std::string>{"available-skill", "disabled-skill"};

    acecode::McpServerConfig enabled_server;
    enabled_server.command = "do-not-leak-command";
    enabled_server.args = {"--token", "do-not-leak-arg"};
    enabled_server.env["PRIVATE_ENV"] = "do-not-leak-env";
    enabled_server.headers["Authorization"] = "do-not-leak-header";
    enabled_server.auth_token = "do-not-leak-token";
    fx.cfg.mcp_servers["secure-runtime"] = enabled_server;

    acecode::McpServerConfig disabled_server;
    disabled_server.transport = acecode::McpTransport::Http;
    disabled_server.url = "https://do-not-leak-url.invalid";
    disabled_server.disabled = true;
    fx.cfg.mcp_servers["disabled-runtime"] = disabled_server;

    std::atomic<int> tool_calls{0};
    auto register_tool = [&](std::string id, acecode::ToolSource source,
                             std::string owner, bool read_only) {
        acecode::ToolImpl tool;
        tool.definition.name = std::move(id);
        tool.definition.description = "runtime tool";
        tool.definition.parameters = json::object();
        tool.source = source;
        tool.source_owner = std::move(owner);
        tool.is_read_only = read_only;
        tool.execute = [&](const std::string&, const acecode::ToolContext&) {
            ++tool_calls;
            return acecode::ToolResult{"ok", true};
        };
        fx.tools.register_tool(tool);
    };
    register_tool("AskUserQuestion", acecode::ToolSource::Builtin, {}, true);
    register_tool("file_write", acecode::ToolSource::Builtin, {}, false);
    register_tool("mcp_secure_search", acecode::ToolSource::Mcp,
                  "secure-runtime", true);

    auto response = cpr::Get(cpr::Url{
        fx.url("/api/experts/capabilities?workspace=" + hash)});
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto payload = json::parse(response.text);
    ASSERT_TRUE(payload["skills"].is_array());
    ASSERT_TRUE(payload["mcp_servers"].is_array());
    ASSERT_TRUE(payload["tools"].is_array());

    auto by_id = [](const json& items, const std::string& id)
        -> const json* {
        const auto it = std::find_if(
            items.begin(), items.end(),
            [&](const json& item) { return item.value("id", "") == id; });
        return it == items.end() ? nullptr : &*it;
    };

    const json* available = by_id(payload["skills"], "available-skill");
    ASSERT_NE(available, nullptr);
    EXPECT_TRUE((*available)["available"].get<bool>());
    EXPECT_TRUE((*available)["globally_enabled"].get<bool>());
    EXPECT_TRUE((*available)["default_enabled"].get<bool>());
    EXPECT_TRUE((*available)["expert_selectable"].get<bool>());
    EXPECT_EQ((*available)["status"], "available");
    EXPECT_EQ((*available)["disabled_reason"], "");

    const json* disabled = by_id(payload["skills"], "disabled-skill");
    ASSERT_NE(disabled, nullptr);
    EXPECT_FALSE((*disabled)["available"].get<bool>());
    EXPECT_FALSE((*disabled)["default_enabled"].get<bool>());
    EXPECT_TRUE((*disabled)["expert_selectable"].get<bool>());
    EXPECT_EQ((*disabled)["disabled_reason"], "globally_disabled");

    const json* policy_blocked =
        by_id(payload["skills"], "policy-blocked-skill");
    ASSERT_NE(policy_blocked, nullptr);
    EXPECT_FALSE((*policy_blocked)["available"].get<bool>());
    EXPECT_FALSE((*policy_blocked)["default_enabled"].get<bool>());
    EXPECT_TRUE((*policy_blocked)["expert_selectable"].get<bool>());
    EXPECT_EQ((*policy_blocked)["disabled_reason"],
              "not_allowed_by_global_policy");

    const json* secure = by_id(payload["mcp_servers"], "secure-runtime");
    ASSERT_NE(secure, nullptr);
    EXPECT_FALSE((*secure)["available"].get<bool>());
    EXPECT_TRUE((*secure)["globally_enabled"].get<bool>());
    EXPECT_TRUE((*secure)["default_enabled"].get<bool>());
    EXPECT_TRUE((*secure)["expert_selectable"].get<bool>());
    EXPECT_EQ((*secure)["status"], "unavailable");
    EXPECT_EQ((*secure)["disabled_reason"], "runtime_unavailable");
    EXPECT_EQ((*secure)["transport"], "stdio");
    for (const char* private_key : {
             "command", "command_line", "args", "env", "url", "headers",
             "auth_token", "token", "error"}) {
        EXPECT_FALSE(secure->contains(private_key));
    }

    const json* mcp_disabled =
        by_id(payload["mcp_servers"], "disabled-runtime");
    ASSERT_NE(mcp_disabled, nullptr);
    EXPECT_FALSE((*mcp_disabled)["globally_enabled"].get<bool>());
    EXPECT_FALSE((*mcp_disabled)["default_enabled"].get<bool>());
    EXPECT_TRUE((*mcp_disabled)["expert_selectable"].get<bool>());
    EXPECT_EQ((*mcp_disabled)["status"], "disabled");
    EXPECT_EQ((*mcp_disabled)["disabled_reason"], "globally_disabled");
    EXPECT_EQ((*mcp_disabled)["transport"], "http");

    ASSERT_EQ(payload["tools"].size(), 2u);
    const json* ask = by_id(payload["tools"], "AskUserQuestion");
    ASSERT_NE(ask, nullptr);
    EXPECT_TRUE((*ask)["available"].get<bool>());
    EXPECT_TRUE((*ask)["default_enabled"].get<bool>());
    EXPECT_TRUE((*ask)["expert_selectable"].get<bool>());
    EXPECT_TRUE((*ask)["read_only"].get<bool>());
    const json* file_write = by_id(payload["tools"], "file_write");
    ASSERT_NE(file_write, nullptr);
    EXPECT_TRUE((*file_write)["default_enabled"].get<bool>());
    EXPECT_FALSE((*file_write)["read_only"].get<bool>());
    EXPECT_EQ(by_id(payload["tools"], "mcp_secure_search"), nullptr);

    for (const char* secret : {
             "do-not-leak-command", "do-not-leak-arg", "do-not-leak-env",
             "do-not-leak-header", "do-not-leak-token",
             "do-not-leak-url.invalid"}) {
        EXPECT_EQ(response.text.find(secret), std::string::npos);
    }

    auto unknown = cpr::Get(cpr::Url{
        fx.url("/api/experts/capabilities?workspace=missing-workspace")});
    ASSERT_EQ(unknown.status_code, 404) << unknown.text;
    EXPECT_EQ(json::parse(unknown.text)["error"], "UNKNOWN_WORKSPACE");
}

TEST(WebServerHttp, ExpertCrudAndSessionBindingRoundTrip) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    json draft = {
        {"id", "code-reviewer"},
        {"type", "agent"},
        {"display_name", "Code Reviewer"},
        {"author", "ACECode QA"},
        {"profession", "Review engineer"},
        {"description", "Reviews changes before delivery."},
        {"instructions", "Inspect the change and report concrete risks."},
        {"tags", json::array({"开发", "质量"})},
        {"expertise", json::array({"架构审查", "回归风险"})},
        {"quick_prompts", json::array({"Review this change", "Check tests"})},
        {"capabilities", json{
            {"skills", json::array()},
            {"mcp_servers", json::array({"github"})},
            {"tools", json::array({"file_read", "ask_user_question"})},
        }},
    };

    auto created = cpr::Post(
        cpr::Url{fx.url("/api/experts")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{draft.dump()});
    ASSERT_EQ(created.status_code, 201) << created.text;
    auto created_body = json::parse(created.text);
    EXPECT_EQ(created_body["id"], "code-reviewer");
    EXPECT_EQ(created_body["source"], "global");
    EXPECT_TRUE(created_body["managed_global"].get<bool>());
    EXPECT_FALSE(created_body.contains("author"));
    EXPECT_EQ(created_body["tags"], json::array({"开发", "质量"}));
    EXPECT_EQ(created_body["expertise"],
              json::array({"架构审查", "回归风险"}));
    EXPECT_EQ(created_body["capabilities"]["skills"], json::array());
    EXPECT_EQ(created_body["capabilities"]["mcp_servers"],
              json::array({"github"}));
    EXPECT_FALSE(created_body.value("created_at", "").empty());
    EXPECT_FALSE(created_body.value("updated_at", "").empty());
    EXPECT_FALSE(created_body.contains("package_root"));
    EXPECT_FALSE(created_body.contains("skill_roots"));
    ASSERT_TRUE(created_body["agents"].is_array());
    EXPECT_EQ(created_body["agents"][0]["instructions"],
              "Inspect the change and report concrete risks.");

    auto duplicate = cpr::Post(
        cpr::Url{fx.url("/api/experts?workspace=" + hash)},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{draft.dump()});
    ASSERT_EQ(duplicate.status_code, 409) << duplicate.text;
    EXPECT_EQ(json::parse(duplicate.text)["error"],
              "EXPERT_ALREADY_EXISTS");

    auto listed = cpr::Get(cpr::Url{
        fx.url("/api/experts?workspace=" + hash)});
    ASSERT_EQ(listed.status_code, 200) << listed.text;
    auto listed_body = json::parse(listed.text);
    const auto& listed_experts = listed_body["experts"];
    const auto listed_expert_it =
        std::find_if(listed_experts.begin(), listed_experts.end(),
                     [](const json& item) {
                         return item.value("id", "") == "code-reviewer";
                     });
    ASSERT_NE(listed_expert_it, listed_experts.end());
    const auto& listed_expert = *listed_expert_it;
    EXPECT_FALSE(listed_expert["agents"][0].contains("instructions"));
    EXPECT_FALSE(listed_expert.contains("author"));
    EXPECT_EQ(listed_expert["tags"],
              json::array({"开发", "质量"}));
    EXPECT_EQ(listed_expert["capabilities"]["tools"],
              json::array({"file_read", "ask_user_question"}));
    EXPECT_FALSE(listed_expert.contains("package_root"));
    EXPECT_FALSE(listed_expert.contains("skill_roots"));

    draft["display_name"] = "Updated Reviewer";
    auto updated = cpr::Put(
        cpr::Url{fx.url("/api/experts/code-reviewer?workspace=" + hash)},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{draft.dump()});
    ASSERT_EQ(updated.status_code, 200) << updated.text;
    EXPECT_EQ(json::parse(updated.text)["display_name"], "Updated Reviewer");

    auto session = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"expert_id", "code-reviewer"}}.dump()});
    ASSERT_EQ(session.status_code, 201) << session.text;
    const auto session_body = json::parse(session.text);
    EXPECT_EQ(session_body["expert_id"], "code-reviewer");
    const std::string session_id = session_body.value("id", "");
    ASSERT_FALSE(session_id.empty());

    auto sessions = cpr::Get(cpr::Url{
        fx.url("/api/workspaces/" + hash + "/sessions")});
    ASSERT_EQ(sessions.status_code, 200) << sessions.text;
    const auto sessions_body = json::parse(sessions.text);
    auto session_it = std::find_if(sessions_body.begin(), sessions_body.end(),
        [&](const json& item) { return item.value("id", "") == session_id; });
    ASSERT_NE(session_it, sessions_body.end());
    EXPECT_EQ((*session_it)["expert"]["display_name"], "Updated Reviewer");
    EXPECT_FALSE((*session_it)["expert"]["missing"].get<bool>());

    auto invalid_session = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"expert_id", "not-installed"}}.dump()});
    ASSERT_EQ(invalid_session.status_code, 400) << invalid_session.text;
    EXPECT_EQ(json::parse(invalid_session.text)["error"], "INVALID_EXPERT");

    auto removed = cpr::Delete(cpr::Url{
        fx.url("/api/experts/code-reviewer?workspace=" + hash)});
    ASSERT_EQ(removed.status_code, 200) << removed.text;
    EXPECT_TRUE(json::parse(removed.text)["ok"].get<bool>());
    EXPECT_FALSE(std::filesystem::exists(fx.expert_registry->global_root() /
                                         "code-reviewer"));
}

TEST(WebServerHttp, ExpertAvatarUsesContainedHttpEndpointAndSafeDto) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    acecode::ExpertDraft expert;
    expert.id = "avatar-expert";
    expert.display_name = "Avatar Expert";
    expert.lead = {
        "lead", "Avatar Expert", "Design", "Use the avatar safely.",
    };
    std::string error;
    ASSERT_TRUE(fx.expert_registry->create_global(expert, &error)) << error;

    const auto package =
        fx.expert_registry->global_root() / "avatar-expert";
    write_text(package / "avatar.png", "\x89PNG\r\n\x1a\nfixture");
    auto set_avatar = [&](const std::string& value) {
        std::ifstream input(package / "expert.json");
        auto manifest = json::parse(input);
        input.close();
        manifest["avatar"] = value;
        write_text(package / "expert.json", manifest.dump(2) + "\n");
    };
    set_avatar("avatar.png");
    const std::string working_gif =
        "GIF89a\x01\x00\x01\x00working-animation";
    write_text(package / "working.gif", working_gif);
    write_text(package / "idle.png", "\x89PNG\r\n\x1a\nidle");
    {
        std::ifstream input(package / "expert.json");
        auto manifest = json::parse(input);
        manifest["stateAvatars"] = {
            {"working", "working.gif"},
            {"idle", "idle.png"},
        };
        write_text(package / "expert.json", manifest.dump(2) + "\n");
    }

    auto listed = cpr::Get(cpr::Url{
        fx.url("/api/experts?workspace=" + hash)});
    ASSERT_EQ(listed.status_code, 200) << listed.text;
    const auto list_body = json::parse(listed.text);
    const auto& listed_experts = list_body["experts"];
    const auto list_item_it =
        std::find_if(listed_experts.begin(), listed_experts.end(),
                     [](const json& item) {
                         return item.value("id", "") == "avatar-expert";
                     });
    ASSERT_NE(list_item_it, listed_experts.end());
    const auto& list_item = *list_item_it;
    EXPECT_FALSE(list_item.contains("avatar_path"));
    const std::string avatar_url =
        list_item.value("avatar_url", "");
    EXPECT_EQ(
        avatar_url,
        "/api/experts/avatar-expert/avatar?workspace=" + hash);
    EXPECT_FALSE(list_item.contains("state_avatars"));
    ASSERT_TRUE(list_item["state_avatar_urls"].is_object());
    EXPECT_EQ(list_item["state_avatar_urls"]["working"],
              avatar_url + "&state=working");
    EXPECT_EQ(list_item["state_avatar_urls"]["needs_attention"],
              avatar_url + "&state=needs_attention");
    EXPECT_EQ(list_item["state_avatar_urls"]["idle"],
              avatar_url + "&state=idle");

    auto detail = cpr::Get(cpr::Url{fx.url(
        "/api/experts/avatar-expert?workspace=" + hash)});
    ASSERT_EQ(detail.status_code, 200) << detail.text;
    const auto detail_body = json::parse(detail.text);
    EXPECT_FALSE(detail_body.contains("avatar_path"));
    EXPECT_EQ(detail_body["avatar_url"], avatar_url);
    EXPECT_EQ(detail_body["state_avatars"]["working"], "working.gif");
    EXPECT_EQ(detail_body["state_avatars"]["idle"], "idle.png");
    EXPECT_EQ(detail_body.dump().find(acecode::path_to_utf8(package)),
              std::string::npos);

    auto avatar = cpr::Get(cpr::Url{fx.url(avatar_url)});
    ASSERT_EQ(avatar.status_code, 200) << avatar.text;
    EXPECT_EQ(avatar.text, "\x89PNG\r\n\x1a\nfixture");
    const auto content_type_lower =
        avatar.header.find("content-type");
    const auto content_type_upper =
        avatar.header.find("Content-Type");
    const std::string content_type =
        content_type_lower != avatar.header.end()
            ? content_type_lower->second
            : (content_type_upper != avatar.header.end()
                   ? content_type_upper->second
                   : std::string{});
    EXPECT_EQ(content_type, "image/png");

    auto working = cpr::Get(cpr::Url{
        fx.url(avatar_url + "&state=working")});
    ASSERT_EQ(working.status_code, 200) << working.text;
    EXPECT_EQ(working.text, working_gif);
    const auto working_content_type_lower =
        working.header.find("content-type");
    const auto working_content_type_upper =
        working.header.find("Content-Type");
    const std::string working_content_type =
        working_content_type_lower != working.header.end()
            ? working_content_type_lower->second
            : (working_content_type_upper != working.header.end()
                   ? working_content_type_upper->second
                   : std::string{});
    EXPECT_EQ(working_content_type, "image/gif");

    auto attention = cpr::Get(cpr::Url{
        fx.url(avatar_url + "&state=needs_attention")});
    ASSERT_EQ(attention.status_code, 200) << attention.text;
    EXPECT_EQ(attention.text, "\x89PNG\r\n\x1a\nfixture");

    auto unknown_state = cpr::Get(cpr::Url{
        fx.url(avatar_url + "&state=unknown")});
    ASSERT_EQ(unknown_state.status_code, 400) << unknown_state.text;
    EXPECT_EQ(json::parse(unknown_state.text)["error"],
              "INVALID_AVATAR_STATE");

    set_avatar("missing.png");
    auto missing = cpr::Get(cpr::Url{fx.url(
        "/api/experts/avatar-expert/avatar?workspace=" + hash)});
    EXPECT_EQ(missing.status_code, 404);

    write_text(fx.expert_registry->global_root() / "outside.png",
               "\x89PNG\r\n\x1a\noutside");
    set_avatar("../outside.png");
    auto escaped = cpr::Get(cpr::Url{fx.url(
        "/api/experts/avatar-expert/avatar?workspace=" + hash)});
    EXPECT_EQ(escaped.status_code, 404);
}

TEST(WebServerHttp, ExpertTeamsReferenceExistingExpertsThroughApi) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    const std::string experts_url = "/api/experts?workspace=" + hash;

    auto create_agent = [&](const std::string& id,
                            const std::string& display_name) {
        return cpr::Post(
            cpr::Url{fx.url(experts_url)},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{
                {"id", id},
                {"type", "agent"},
                {"display_name", display_name},
                {"profession", "Delivery"},
                {"instructions", "Work as " + display_name + "."},
            }.dump()});
    };
    auto reviewer = create_agent("reviewer", "Reviewer");
    ASSERT_EQ(reviewer.status_code, 201) << reviewer.text;
    auto tester = create_agent("tester", "Tester");
    ASSERT_EQ(tester.status_code, 201) << tester.text;

    json team = {
        {"id", "delivery-team"},
        {"type", "team"},
        {"display_name", "Delivery Team"},
        {"author", "ACECode Delivery"},
        {"description", "Ship a verified change."},
        {"tags", json::array({"开发", "质量"})},
        {"expertise", json::array({"代码评审", "测试验收"})},
        {"quick_prompts", json::array({"Plan a safe release"})},
        {"lead_expert_id", "reviewer"},
        {"member_expert_ids", json::array({"tester"})},
    };
    auto created = cpr::Post(
        cpr::Url{fx.url(experts_url)},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{team.dump()});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto created_body = json::parse(created.text);
    EXPECT_TRUE(created_body["references_existing_experts"].get<bool>());
    EXPECT_EQ(created_body["lead_expert_id"], "reviewer");
    EXPECT_EQ(created_body["member_expert_ids"],
              json::array({"tester"}));
    EXPECT_FALSE(created_body.contains("author"));
    EXPECT_EQ(created_body["tags"], json::array({"开发", "质量"}));
    EXPECT_EQ(created_body["expertise"],
              json::array({"代码评审", "测试验收"}));
    EXPECT_FALSE(created_body.contains("capabilities"));
    EXPECT_FALSE(created_body.contains("package_root"));
    EXPECT_FALSE(created_body.contains("skill_roots"));
    ASSERT_EQ(created_body["agents"].size(), 2u);
    EXPECT_EQ(created_body["agents"][0]["display_name"], "Reviewer");
    EXPECT_EQ(created_body["agents"][1]["display_name"], "Tester");
    EXPECT_FALSE(std::filesystem::exists(
        fx.expert_registry->global_root() / "delivery-team" / "agents"));

    team["id"] = "missing-team";
    team["member_expert_ids"] = json::array({"not-installed"});
    auto missing = cpr::Post(
        cpr::Url{fx.url(experts_url)},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{team.dump()});
    ASSERT_EQ(missing.status_code, 400) << missing.text;
    EXPECT_EQ(json::parse(missing.text)["error"], "CREATE_FAILED");

    team["id"] = "nested-team";
    team["lead_expert_id"] = "delivery-team";
    team["member_expert_ids"] = json::array({"reviewer"});
    auto nested = cpr::Post(
        cpr::Url{fx.url(experts_url)},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{team.dump()});
    ASSERT_EQ(nested.status_code, 400) << nested.text;
    EXPECT_EQ(json::parse(nested.text)["error"], "CREATE_FAILED");
}

TEST(WebServerHttp, ExpertsRejectInvalidWorkspaceAndWorkspaceMutations) {
    WebServerFixture fx;
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);

    auto invalid = cpr::Post(
        cpr::Url{fx.url("/api/experts")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"id", "../escape"},
                       {"display_name", "Invalid"},
                       {"instructions", "Do not write this package."}}.dump()});
    ASSERT_EQ(invalid.status_code, 400) << invalid.text;
    EXPECT_EQ(json::parse(invalid.text)["error"], "INVALID_EXPERT");

    auto unknown = cpr::Get(cpr::Url{
        fx.url("/api/experts?workspace=missing-workspace")});
    ASSERT_EQ(unknown.status_code, 404) << unknown.text;
    EXPECT_EQ(json::parse(unknown.text)["error"], "UNKNOWN_WORKSPACE");

    const auto package = fx.cwd_dir / ".acecode" / "experts" / "workspace-reviewer";
    write_text(package / "agents" / "lead.md",
               "---\nname: lead\n---\n\nUse workspace review rules.\n");
    write_text(package / "expert.json", json{
        {"name", "workspace-reviewer"},
        {"version", "1.0.0"},
        {"expertType", "agent"},
        {"displayName", "Workspace Reviewer"},
        {"agentName", "lead"},
        {"agents", json::array({json{{"id", "lead"},
                                      {"path", "agents/lead.md"}}})},
    }.dump(2));

    auto listed = cpr::Get(cpr::Url{
        fx.url("/api/experts?workspace=" + hash)});
    ASSERT_EQ(listed.status_code, 200) << listed.text;
    const auto listed_body = json::parse(listed.text);
    const auto& listed_experts = listed_body["experts"];
    const auto workspace_expert_it =
        std::find_if(listed_experts.begin(), listed_experts.end(),
                     [](const json& item) {
                         return item.value("id", "") == "workspace-reviewer";
                     });
    ASSERT_NE(workspace_expert_it, listed_experts.end());
    EXPECT_EQ((*workspace_expert_it)["source"], "workspace");
    EXPECT_FALSE((*workspace_expert_it)["managed_global"].get<bool>());

    json replacement = {
        {"id", "workspace-reviewer"},
        {"display_name", "Replacement"},
        {"instructions", "Replacement instructions."},
    };
    auto create_shadow = cpr::Post(
        cpr::Url{fx.url("/api/experts?workspace=" + hash)},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{replacement.dump()});
    ASSERT_EQ(create_shadow.status_code, 409) << create_shadow.text;
    EXPECT_EQ(json::parse(create_shadow.text)["error"],
              "WORKSPACE_EXPERT_READ_ONLY");
    EXPECT_FALSE(std::filesystem::exists(
        fx.expert_registry->global_root() / "workspace-reviewer"));

    auto update = cpr::Put(
        cpr::Url{fx.url("/api/experts/workspace-reviewer?workspace=" + hash)},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{replacement.dump()});
    ASSERT_EQ(update.status_code, 409) << update.text;
    EXPECT_EQ(json::parse(update.text)["error"], "WORKSPACE_EXPERT_READ_ONLY");

    auto remove = cpr::Delete(cpr::Url{
        fx.url("/api/experts/workspace-reviewer?workspace=" + hash)});
    ASSERT_EQ(remove.status_code, 409) << remove.text;
    EXPECT_EQ(json::parse(remove.text)["error"], "WORKSPACE_EXPERT_READ_ONLY");
    EXPECT_TRUE(std::filesystem::is_directory(package));
}

// 场景: /api/skills 对 daemon workspace 做全量扫描:workspace 项目链下的
// skill 出现在结果里,带 source="project" 与 enabled=true(设置页技能 tab
// 的「项目技能」分组依赖它)。全局根扫的是真实用户目录,内容因机器而异,
// 所以这里只断言项目 skill 的存在与元数据,不断言数组总量。
TEST(WebServerHttp, SkillsListsProjectSkillWithSource) {
    WebServerFixture fx;
    // 在 fixture workspace 的项目链根放一个 skill
    const auto skill_dir = fx.cwd_dir / ".acecode" / "skills" / "fixture-skill";
    std::filesystem::create_directories(skill_dir);
    {
        std::ofstream ofs(skill_dir / "SKILL.md", std::ios::binary);
        ofs << "---\nname: fixture-skill\ndescription: fixture description\n---\n\nbody\n";
    }

    auto r = cpr::Get(cpr::Url{fx.url("/api/skills")});
    ASSERT_EQ(r.status_code, 200);
    auto j = json::parse(r.text);
    ASSERT_TRUE(j.is_array());

    bool found = false;
    for (const auto& o : j) {
        if (o.value("name", "") != "fixture-skill") continue;
        found = true;
        EXPECT_EQ(o["source"], "project");
        EXPECT_TRUE(o["enabled"].get<bool>());
        EXPECT_EQ(o["description"], "fixture description");
    }
    EXPECT_TRUE(found);
}

TEST(WebServerHttp, SkillScanPathsConfigRefreshesDiscoveryAndPersists) {
    WebServerFixture fx;
    acecode::SessionOptions options;
    options.cwd = fx.cwd;
    const auto session_id = fx.registry->create(options);
    const auto session_skills = fx.registry->skill_registry_snapshot(session_id);
    ASSERT_TRUE(session_skills);
    const auto global = fx.cwd_dir / "custom-global";
    write_skill_md(global, "configured-skill", "configured path");
    auto get = cpr::Get(cpr::Url{fx.url("/api/config/skill-paths")});
    ASSERT_EQ(get.status_code, 200) << get.text;
    EXPECT_FALSE(json::parse(get.text)["customized"].get<bool>());
    auto put = [&](const json& body) {
        return cpr::Put(cpr::Url{fx.url("/api/config/skill-paths")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{body.dump()});
    };
    auto saved = put({{"paths", {acecode::path_to_utf8(global)}}});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    EXPECT_TRUE(json::parse(saved.text)["customized"].get<bool>());
    EXPECT_TRUE(session_skills->find("configured-skill"));
    EXPECT_EQ(acecode::load_config_from_path((fx.tmp_dir / "config.json").string(), false)
                  .skills.scan_paths,
              std::optional<std::vector<std::string>>({acecode::path_to_utf8(global)}));
    auto list = cpr::Get(cpr::Url{fx.url("/api/skills")});
    ASSERT_EQ(list.status_code, 200);
    ASSERT_EQ(json::parse(list.text).size(), 1u);
    EXPECT_EQ(json::parse(list.text)[0]["name"], "configured-skill");
    auto body = cpr::Get(cpr::Url{fx.url("/api/skills/configured-skill/body")});
    EXPECT_EQ(body.status_code, 200) << body.text;
    EXPECT_EQ(put({{"paths", false}}).status_code, 400);
    EXPECT_EQ(put({{"paths", json::array()}}).status_code, 200);
    EXPECT_FALSE(session_skills->find("configured-skill"));
    EXPECT_TRUE(json::parse(cpr::Get(cpr::Url{fx.url("/api/skills")}).text).empty());
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/skills/configured-skill/body")}).status_code, 404);
    EXPECT_EQ(put({{"paths", nullptr}}).status_code, 200);
    get = cpr::Get(cpr::Url{fx.url("/api/config/skill-paths")});
    EXPECT_FALSE(json::parse(get.text)["customized"].get<bool>());
}

TEST(WebServerHttp, SkillsRefreshRemovesDeletedDisabledSkillsAndPreservesPreferences) {
    WebServerFixture fx;
    const auto global_root = fx.cwd_dir / "custom-global";
    const auto project_root = fx.cwd_dir / "project-skills";
    const std::vector<std::pair<std::filesystem::path, std::string>> removed = {
        {global_root, "deleted-global"}, {project_root, "deleted-project"}};
    write_skill_md(global_root, "remaining", "keep visible");
    for (const auto& [root, name] : removed) write_skill_md(root, name, "before delete");
    auto set_paths = [&](const json& paths) {
        return cpr::Put(cpr::Url{fx.url("/api/config/skill-paths")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{json{{"paths", paths}}.dump()});
    };
    ASSERT_EQ(set_paths({acecode::path_to_utf8(global_root), "project-skills"}).status_code, 200);
    auto refresh = [&] {
        const auto response = cpr::Get(cpr::Url{fx.url("/api/skills")});
        EXPECT_EQ(response.status_code, 200) << response.text;
        return json::parse(response.text);
    };
    for (const auto& [root, name] : removed) {
        auto response = cpr::Put(cpr::Url{fx.url("/api/skills/" + name)},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{R"({"enabled":false})"});
        ASSERT_EQ(response.status_code, 200) << response.text;
    }
    auto disabled = refresh();
    ASSERT_EQ(disabled.size(), 3u);
    for (const auto& item : disabled) {
        EXPECT_EQ(item["enabled"].get<bool>(), item["name"] == "remaining");
    }
    for (const auto& [root, name] : removed) {
        ASSERT_TRUE(std::filesystem::remove(root / "general" / name / "SKILL.md"));
    }
    auto after_delete = refresh();
    ASSERT_EQ(after_delete.size(), 1u);
    EXPECT_EQ(after_delete[0]["name"], "remaining");
    const auto load_disabled = [&] {
        return acecode::load_config_from_path((fx.tmp_dir / "config.json").string(), false)
            .skills.disabled;
    };
    const std::vector<std::string> expected_disabled{"deleted-global", "deleted-project"};
    EXPECT_EQ(load_disabled(), expected_disabled);
    for (const auto& [root, name] : removed) write_skill_md(root, name, "restored");
    auto restored = refresh();
    ASSERT_EQ(restored.size(), 3u);
    for (const auto& item : restored) {
        EXPECT_EQ(item["enabled"].get<bool>(), item["name"] == "remaining");
    }
    ASSERT_EQ(set_paths(json::array()).status_code, 200);
    EXPECT_TRUE(refresh().empty());
    EXPECT_EQ(load_disabled(), expected_disabled);
}

// 场景: GET /api/skills/root 返回选中 workspace 的有效 skill 目录。
TEST(WebServerHttp, SkillRootReturnsProjectAcecodeSkillsForWorkspace) {
    WebServerFixture fx;
    const auto local_skills = fx.cwd_dir / ".acecode" / "skills";
    std::filesystem::create_directories(local_skills);
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);

    auto r = cpr::Get(cpr::Url{fx.url("/api/skills/root?workspace=" + hash)});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["source"], "project_acecode");
    EXPECT_EQ(body["workspace_hash"], hash);
    EXPECT_EQ(std::filesystem::weakly_canonical(path_from_utf8(body["path"].get<std::string>())),
              std::filesystem::weakly_canonical(local_skills));
}

// 场景:首次进入 workspace 时还没有 skill 目录,点击左下角 Skills 入口应先创建
// 项目级 .acecode/skills,再返回可打开的路径。
TEST(WebServerHttp, SkillRootCreatesProjectAcecodeSkillsForWorkspace) {
    WebServerFixture fx;
    const auto local_skills = fx.cwd_dir / ".acecode" / "skills";
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    ASSERT_FALSE(std::filesystem::exists(local_skills));

    auto r = cpr::Get(cpr::Url{fx.url("/api/skills/root?workspace=" + hash)});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["source"], "project_acecode");
    EXPECT_TRUE(std::filesystem::is_directory(local_skills));
    EXPECT_EQ(std::filesystem::weakly_canonical(path_from_utf8(body["path"].get<std::string>())),
              std::filesystem::weakly_canonical(local_skills));
}

// 场景:未知 workspace 不能通过 /api/skills/root 获取任意文件系统路径。
TEST(WebServerHttp, SkillRootRejectsUnknownWorkspace) {
    WebServerFixture fx;

    auto r = cpr::Get(cpr::Url{fx.url("/api/skills/root?workspace=missing-workspace")});
    ASSERT_EQ(r.status_code, 404) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["error"], "workspace not found");
    EXPECT_FALSE(body.contains("path"));
}

// 场景: GET/PUT /api/mcp 互通 — PUT 写入 + GET 读回内容一致(spec 9.8)。
// auth_token 字段不回写(避免暴露)。
TEST(WebServerHttp, McpPutThenGetRoundtrip) {
    WebServerFixture fx;
    json req;
    req["test-server"] = {{"transport", "stdio"},
                          {"command", "/usr/bin/python3"},
                          {"args", json::array({"-m", "myserver"})}};
    auto put = cpr::Put(cpr::Url{fx.url("/api/mcp")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{req.dump()});
    EXPECT_EQ(put.status_code, 200);

    auto get = cpr::Get(cpr::Url{fx.url("/api/mcp")});
    ASSERT_EQ(get.status_code, 200);
    auto j = json::parse(get.text);
    ASSERT_TRUE(j.contains("test-server"));
    EXPECT_EQ(j["test-server"]["transport"], "stdio");
    EXPECT_EQ(j["test-server"]["command"], "/usr/bin/python3");
}

// A fixture without an MCP runtime cannot apply a reload.
TEST(WebServerHttp, McpReloadReportsUnavailableWithoutRuntime) {
    WebServerFixture fx;
    auto r = cpr::Post(cpr::Url{fx.url("/api/mcp/reload")});
    EXPECT_EQ(r.status_code, 503);
}

TEST(WebServerHttp, McpSchemaRejectionPreservesSavedAndRuntimeConfiguration) {
    WebServerFixture fx;
    const json valid = {{"secure", {{"transport", "http"}, {"url", "https://example.test"},
                                    {"auth_token", "sensitive-token"}}}};
    auto saved = cpr::Put(cpr::Url{fx.url("/api/mcp")}, cpr::Body{valid.dump()});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    const auto before = read_text(fx.tmp_dir / "config.json");
    const auto backup = read_text(fx.tmp_dir / "config.json.mcp-last-good");
    auto invalid = valid;
    invalid["secure"]["timeout_seconds"] = "sensitive-invalid-value";
    auto rejected = cpr::Put(cpr::Url{fx.url("/api/mcp")}, cpr::Body{invalid.dump()});
    ASSERT_EQ(rejected.status_code, 400) << rejected.text;
    const auto error = json::parse(rejected.text);
    EXPECT_EQ(error["error"], "MCP_CONFIG_INVALID");
    EXPECT_EQ(error["errors"][0]["path"], "/secure/timeout_seconds");
    EXPECT_TRUE(error["schema"].is_object());
    EXPECT_EQ(rejected.text.find("sensitive-"), std::string::npos);
    EXPECT_EQ(read_text(fx.tmp_dir / "config.json"), before);
    EXPECT_EQ(read_text(fx.tmp_dir / "config.json.mcp-last-good"), backup);
    EXPECT_EQ(fx.cfg.mcp_servers.at("secure").auth_token, "sensitive-token");
    const auto schema = cpr::Get(cpr::Url{fx.url("/api/mcp/schema")});
    ASSERT_EQ(schema.status_code, 200);
    EXPECT_EQ(json::parse(schema.text)["schema"], error["schema"]);
    const auto read = cpr::Get(cpr::Url{fx.url("/api/mcp")});
    ASSERT_EQ(read.status_code, 200);
    EXPECT_EQ(read.text.find("sensitive-token"), std::string::npos);
    const auto roundtrip = cpr::Put(cpr::Url{fx.url("/api/mcp")}, cpr::Body{read.text});
    EXPECT_EQ(roundtrip.status_code, 200);
    EXPECT_EQ(fx.cfg.mcp_servers.at("secure").auth_token, "sensitive-token");
}

TEST(WebServerHttp, ProjectMcpEditsAreIndependentOfGlobalAndUnknownWorkspaceIsRejected) {
    WebServerFixture fx;
    const auto workspace = fx.workspace_registry->list().front();
    std::filesystem::create_directories(acecode::path_from_utf8(workspace.cwd) / ".git");
    const auto project_url = fx.url("/api/mcp?workspace=" + workspace.hash);
    const json global = {{"same", {{"command", "global-command"}}}};
    const json project = {{"same", {{"command", "project-command"}}}};
    ASSERT_EQ(cpr::Put(cpr::Url{fx.url("/api/mcp")}, cpr::Body{global.dump()}).status_code, 200);
    ASSERT_EQ(cpr::Put(cpr::Url{project_url}, cpr::Body{project.dump()}).status_code, 200);
    const auto found = cpr::Get(cpr::Url{project_url});
    ASSERT_EQ(found.status_code, 200);
    EXPECT_EQ(json::parse(found.text)["same"]["command"], "project-command");
    EXPECT_EQ(fx.cfg.mcp_servers.at("same").command, "global-command");
    auto invalid = cpr::Put(cpr::Url{project_url}, cpr::Body{R"({"same":{"args":5}})"});
    EXPECT_EQ(invalid.status_code, 400);
    EXPECT_TRUE(json::parse(invalid.text)["schema"].is_object());
    auto toggle = cpr::Post(cpr::Url{fx.url("/api/mcp/toggle?workspace=" + workspace.hash)},
                           cpr::Body{R"({"name":"same","enabled":false})"});
    ASSERT_EQ(toggle.status_code, 200) << toggle.text;
    EXPECT_FALSE(fx.cfg.mcp_servers.at("same").disabled);
    EXPECT_TRUE(json::parse(cpr::Get(cpr::Url{project_url}).text)["same"]["disabled"]);
    EXPECT_EQ(cpr::Put(cpr::Url{fx.url("/api/mcp?workspace=missing")}, cpr::Body{project.dump()}).status_code, 404);
}

TEST(WebServerHttp, McpFailedPersistenceDoesNotPublishCandidateOrToggle) {
    WebServerFixture fx;
    const json initial = {{"x", {{"command", "original"}}}};
    ASSERT_EQ(cpr::Put(cpr::Url{fx.url("/api/mcp")}, cpr::Body{initial.dump()}).status_code, 200);
    std::filesystem::remove(fx.tmp_dir / "config.json");
    std::filesystem::create_directory(fx.tmp_dir / "config.json");
    EXPECT_EQ(cpr::Put(cpr::Url{fx.url("/api/mcp")},
        cpr::Body{R"({"x":{"command":"replacement"}})"}).status_code, 500);
    EXPECT_EQ(fx.cfg.mcp_servers.at("x").command, "original");
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url("/api/mcp/toggle")},
        cpr::Body{R"({"name":"x","enabled":false})"}).status_code, 500);
    EXPECT_FALSE(fx.cfg.mcp_servers.at("x").disabled);
}

TEST(WebServerHttp, ProjectMcpReplacementRepairsInvalidDocumentAndCatalogUsesProjectOverride) {
    WebServerFixture fx;
    const auto workspace = fx.workspace_registry->list().front();
    const auto root = acecode::path_from_utf8(workspace.cwd);
    std::filesystem::create_directories(root / ".git");
    std::filesystem::create_directories(root / ".acecode");
    { std::ofstream out(root / ".acecode" / "mcp.json"); out << "{broken"; }
    const auto url = fx.url("/api/mcp?workspace=" + workspace.hash);
    auto invalid = cpr::Get(cpr::Url{url});
    ASSERT_EQ(invalid.status_code, 400);
    EXPECT_TRUE(json::parse(invalid.text)["schema"].is_object());
    ASSERT_EQ(cpr::Put(cpr::Url{fx.url("/api/mcp")},
        cpr::Body{R"({"same":{"command":"global"},"inherited":{"command":"shared"}})"}).status_code, 200);
    ASSERT_EQ(cpr::Put(cpr::Url{url},
        cpr::Body{R"({"same":{"transport":"http","url":"https://project.test","disabled":true}})"}).status_code, 200);
    const auto catalog = cpr::Get(cpr::Url{fx.url("/api/experts/capabilities?workspace=" + workspace.hash)});
    ASSERT_EQ(catalog.status_code, 200) << catalog.text;
    const auto rows = json::parse(catalog.text)["mcp_servers"];
    ASSERT_EQ(rows.size(), 2u);
    for (const auto& row : rows) {
        if (row["id"] == "same") {
            EXPECT_EQ(row["source"], "project");
            EXPECT_EQ(row["transport"], "http");
            EXPECT_FALSE(row["default_enabled"].get<bool>());
        } else {
            EXPECT_EQ(row["id"], "inherited");
            EXPECT_EQ(row["source"], "global");
        }
    }
}

// 场景: POST /api/mcp/toggle 翻转某 server 的启用态。fixture 未挂 McpManager,
// 所以 applied=false(仅落盘,不热切换),但配置 disabled 应立刻反映到 GET。
// 期望:关闭 → GET 带 disabled:true;再启用 → GET 不带 disabled 键(稀疏)。
// 回归:设置页开关经此端点持久化,漏落盘会让重启后开关状态还原。
TEST(WebServerHttp, McpToggleFlipsDisabledFlag) {
    WebServerFixture fx;
    json req;
    req["toggle-server"] = {{"transport", "stdio"},
                            {"command", "/usr/bin/python3"},
                            {"args", json::array({"-m", "myserver"})}};
    auto put = cpr::Put(cpr::Url{fx.url("/api/mcp")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{req.dump()});
    ASSERT_EQ(put.status_code, 200);

    // 关闭:落盘 disabled=true,无 manager 时 applied=false。
    auto off = cpr::Post(cpr::Url{fx.url("/api/mcp/toggle")},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{json{{"name", "toggle-server"}, {"enabled", false}}.dump()});
    ASSERT_EQ(off.status_code, 200) << off.text;
    auto off_body = json::parse(off.text);
    EXPECT_EQ(off_body["enabled"], false);
    EXPECT_EQ(off_body["applied"], false);

    auto get_off = cpr::Get(cpr::Url{fx.url("/api/mcp")});
    ASSERT_EQ(get_off.status_code, 200);
    EXPECT_TRUE(json::parse(get_off.text)["toggle-server"].value("disabled", false));

    // 再启用:disabled 键消失。
    auto on = cpr::Post(cpr::Url{fx.url("/api/mcp/toggle")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{json{{"name", "toggle-server"}, {"enabled", true}}.dump()});
    ASSERT_EQ(on.status_code, 200);
    auto get_on = cpr::Get(cpr::Url{fx.url("/api/mcp")});
    ASSERT_EQ(get_on.status_code, 200);
    EXPECT_FALSE(json::parse(get_on.text)["toggle-server"].contains("disabled"));

    // 未知 server → 404。
    auto missing = cpr::Post(cpr::Url{fx.url("/api/mcp/toggle")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"name", "nope"}, {"enabled", false}}.dump()});
    EXPECT_EQ(missing.status_code, 404);
}

// 场景: 未知路由返回 404(Crow 默认行为,这里只是验证我们没把 / 放飞)。
TEST(WebServerHttp, UnknownRouteReturns404) {
    WebServerFixture fx;
    auto r = cpr::Get(cpr::Url{fx.url("/api/does-not-exist")});
    EXPECT_EQ(r.status_code, 404);
}

TEST(WebServerHttp, DesktopSidebarExtensionsPersistPinsOrderAndImportOnlyOnce) {
    WebServerFixture fx;
    const std::string url = fx.url("/api/ui/desktop/sidebar-extensions");
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const json prefs = {{"order", {"skills", "experts", "models", "mcp"}}, {"pinned", {"skills", "models"}}};
    auto unpinned = prefs;
    unpinned["pinned"] = json::array();
    acecode::write_state_flag("another_flag", true);
    EXPECT_EQ(cpr::Get(cpr::Url{url}).text, "null");
    ASSERT_EQ(cpr::Put(cpr::Url{url + "?if_absent=1"}, headers, cpr::Body{prefs.dump()}).status_code, 200);
    ASSERT_EQ(cpr::Put(cpr::Url{url}, headers, cpr::Body{unpinned.dump()}).status_code, 200);
    auto migrate = cpr::Put(cpr::Url{url + "?if_absent=1"}, headers, cpr::Body{prefs.dump()});
    ASSERT_EQ(migrate.status_code, 200);
    EXPECT_EQ(json::parse(migrate.text), unpinned);
    EXPECT_EQ(cpr::Put(cpr::Url{url}, headers, cpr::Body{R"({"order":[],"pinned":false})"}).status_code, 400);
    EXPECT_EQ(json::parse(cpr::Get(cpr::Url{url}).text), unpinned);
    EXPECT_TRUE(acecode::read_state_flag("another_flag"));
}

// 场景:桌面版保存侧栏两个分区的排序方式,之后 daemon 换端口重新读取。
// 期望:未保存时返回 null;保存后原样读回;旧缓存导入(if_absent)不覆盖已有值;
// 不认识的方式返回 400 且不改动已保存的值;不影响 state.json 里的其它字段。
TEST(WebServerHttp, DesktopSidebarSortPersistsAndRejectsUnknownModes) {
    WebServerFixture fx;
    const std::string url = fx.url("/api/ui/desktop/sidebar-sort");
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const json saved = {{"workspaces", "recent"}, {"tasks", "name"}};
    acecode::write_state_flag("another_flag", true);
    EXPECT_EQ(cpr::Get(cpr::Url{url}).text, "null");
    auto put = cpr::Put(cpr::Url{url}, headers, cpr::Body{saved.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    EXPECT_EQ(json::parse(put.text), saved);
    auto import = cpr::Put(cpr::Url{url + "?if_absent=1"}, headers,
                           cpr::Body{R"({"workspaces":"manual","tasks":"manual"})"});
    ASSERT_EQ(import.status_code, 200);
    EXPECT_EQ(json::parse(import.text), saved);
    for (const char* bad : {R"({"workspaces":"size","tasks":"name"})", R"({"workspaces":"name"})",
                            R"({"workspaces":1,"tasks":"name"})", "[]", "not json"}) {
        EXPECT_EQ(cpr::Put(cpr::Url{url}, headers, cpr::Body{bad}).status_code, 400) << bad;
    }
    EXPECT_EQ(json::parse(cpr::Get(cpr::Url{url}).text), saved);
    EXPECT_TRUE(acecode::read_state_flag("another_flag"));
}

// 触发场景:桌面版用户在 设置 > 快捷键 里改了快捷键,之后升级,daemon 换了端口(页面换了来源,
// 本地存储是空的),新页面从 daemon 读回快捷键。
// 期望:未保存时返回 null;保存后原样读回(含 null = 用户清空的快捷键,{} = 全部恢复默认);
// 旧来源的本地值导入(if_absent)不覆盖已有值;不认识的动作 id 照存(以后新增的动作);
// 结构不对的值返回 400 且不改动已保存的值;不影响 state.json 里的其它字段。
// 回归防护:修之前快捷键只存在本地存储里,每次升级都回到默认。
TEST(WebServerHttp, DesktopShortcutsPersistAcrossOriginsAndRejectMalformedChords) {
    WebServerFixture fx;
    const std::string url = fx.url("/api/ui/desktop/shortcuts");
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const json chord = {{"code", "KeyJ"}, {"key", "J"}, {"modifiers", {{"ctrl", true}, {"meta", false}}},
                        {"alt", true}, {"shift", false}};
    const json saved = {{"newSession", chord}, {"search", nullptr}, {"someFutureAction", chord}};
    acecode::write_state_flag("another_flag", true);
    EXPECT_EQ(cpr::Get(cpr::Url{url}).text, "null");
    auto put = cpr::Put(cpr::Url{url}, headers, cpr::Body{saved.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    EXPECT_EQ(json::parse(put.text), saved);
    auto import = cpr::Put(cpr::Url{url + "?if_absent=1"}, headers, cpr::Body{R"({})"});
    ASSERT_EQ(import.status_code, 200);
    EXPECT_EQ(json::parse(import.text), saved);
    auto without_key = chord;
    without_key.erase("key");
    auto meta_text = chord;
    meta_text["modifiers"]["meta"] = "no";
    for (const std::string bad : {json{{"newSession", without_key}}.dump(),
                                  json{{"newSession", meta_text}}.dump(),
                                  json{{"newSession", "Ctrl+J"}}.dump(),
                                  json{{"", chord}}.dump(), std::string("[]"), std::string("not json")}) {
        EXPECT_EQ(cpr::Put(cpr::Url{url}, headers, cpr::Body{bad}).status_code, 400) << bad;
    }
    EXPECT_EQ(json::parse(cpr::Get(cpr::Url{url}).text), saved);
    auto reset = cpr::Put(cpr::Url{url}, headers, cpr::Body{R"({})"});
    ASSERT_EQ(reset.status_code, 200) << reset.text;
    EXPECT_EQ(json::parse(cpr::Get(cpr::Url{url}).text), json::object());
    EXPECT_TRUE(acecode::read_state_flag("another_flag"));
}

// 场景:首次进入 Desktop 时,当前 guide version 尚未 dismiss。
TEST(WebServerHttp, GetDesktopOnboardingReturnsUnseenVersion) {
    WebServerFixture fx;
    auto r = cpr::Get(cpr::Url{fx.url("/api/ui/onboarding/desktop")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["guide_version"], 1);
    EXPECT_EQ(body["dismissed"], false);
}

// 场景:dismiss 是幂等操作,且不会覆盖 state.json 中其它字段。
TEST(WebServerHttp, DismissDesktopOnboardingIsDurableAndIdempotent) {
    WebServerFixture fx;
    acecode::write_state_flag("another_flag", true);

    for (int attempt = 0; attempt < 2; ++attempt) {
        auto r = cpr::Post(cpr::Url{fx.url("/api/ui/onboarding/desktop/dismiss")});
        ASSERT_EQ(r.status_code, 200) << r.text;
        auto body = json::parse(r.text);
        EXPECT_EQ(body["guide_version"], 1);
        EXPECT_EQ(body["dismissed"], true);
    }

    EXPECT_TRUE(acecode::read_state_flag("desktop_guided_tour_v1_dismissed"));
    EXPECT_TRUE(acecode::read_state_flag("another_flag"));
}

// 场景:跨端口 Web/Desktop 请求必须带 daemon token。
TEST(WebServerHttp, DesktopOnboardingCrossOriginRequiresToken) {
    WebServerFixture fx;
    const std::string origin = "http://localhost:5173";
    auto denied = cpr::Get(
        cpr::Url{fx.url("/api/ui/onboarding/desktop")},
        cpr::Header{{"Origin", origin}});
    EXPECT_EQ(denied.status_code, 401);

    auto allowed = cpr::Get(
        cpr::Url{fx.url("/api/ui/onboarding/desktop")},
        cpr::Header{{"Origin", origin}, {"X-ACECode-Token", "smoke-token"}});
    EXPECT_EQ(allowed.status_code, 200);
}

// 场景:落盘失败时 endpoint 不得谎报 dismissed=true。
TEST(WebServerHttp, DismissDesktopOnboardingReportsPersistenceFailure) {
    WebServerFixture fx;
    auto directory_target = fx.tmp_dir / "state-directory";
    std::filesystem::create_directories(directory_target);
    acecode::set_state_file_path_for_test(directory_target.string());

    auto r = cpr::Post(cpr::Url{fx.url("/api/ui/onboarding/desktop/dismiss")});
    ASSERT_EQ(r.status_code, 500) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["error"], "PERSIST_FAILED");

    acecode::set_state_file_path_for_test(fx.state_file_path.string());
    EXPECT_FALSE(acecode::read_state_flag("desktop_guided_tour_v1_dismissed"));
}

TEST(WebServerHttp, ConfigRecoveryNoticeIsReadThenAcknowledgedIdempotently) {
    WebServerFixture fx;
    const std::string config_path = (fx.tmp_dir / "config.json").string();
    const std::string invalid_bytes =
        "{\n  \"api_key\": \"secret-content\",\n";
    std::string error;
    auto invalid_path = acecode::archive_invalid_config(
        config_path, invalid_bytes, &error);
    ASSERT_TRUE(invalid_path.has_value()) << error;
    ASSERT_TRUE(acecode::write_config_recovery_notice(
        config_path, *invalid_path, &error)) << error;

    for (int attempt = 0; attempt < 2; ++attempt) {
        auto get = cpr::Get(cpr::Url{fx.url("/api/config/recovery-notice")});
        ASSERT_EQ(get.status_code, 200) << get.text;
        const auto body = json::parse(get.text);
        EXPECT_TRUE(body["pending"].get<bool>());
        EXPECT_EQ(body["config_path"], config_path);
        EXPECT_EQ(body["invalid_backup_path"], *invalid_path);
        EXPECT_EQ(body["invalid_backup_dir"],
                  std::filesystem::path(*invalid_path).parent_path().string());
        EXPECT_EQ(get.text.find("secret-content"), std::string::npos);
        EXPECT_FALSE(body.contains("error_summary"));
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        auto ack = cpr::Post(cpr::Url{
            fx.url("/api/config/recovery-notice/acknowledge")});
        ASSERT_EQ(ack.status_code, 200) << ack.text;
        EXPECT_FALSE(json::parse(ack.text)["pending"].get<bool>());
    }

    auto after = cpr::Get(cpr::Url{fx.url("/api/config/recovery-notice")});
    ASSERT_EQ(after.status_code, 200) << after.text;
    const auto after_body = json::parse(after.text);
    EXPECT_FALSE(after_body["pending"].get<bool>());
    EXPECT_EQ(after_body.size(), 1u);
}

TEST(WebServerHttp, ConfigRecoveryNoticeCrossOriginRequiresToken) {
    WebServerFixture fx;
    const std::string origin = "http://localhost:5173";
    const auto get_url = fx.url("/api/config/recovery-notice");
    const auto ack_url = fx.url("/api/config/recovery-notice/acknowledge");

    auto denied_get = cpr::Get(
        cpr::Url{get_url}, cpr::Header{{"Origin", origin}});
    EXPECT_EQ(denied_get.status_code, 401);
    auto denied_ack = cpr::Post(
        cpr::Url{ack_url}, cpr::Header{{"Origin", origin}});
    EXPECT_EQ(denied_ack.status_code, 401);

    auto allowed = cpr::Get(
        cpr::Url{get_url},
        cpr::Header{{"Origin", origin}, {"X-ACECode-Token", "smoke-token"}});
    EXPECT_EQ(allowed.status_code, 200);
}

TEST(WebServerHttp, ConfigRecoveryNoticeAcknowledgeReportsPersistenceFailure) {
    WebServerFixture fx;
    const std::string config_path = (fx.tmp_dir / "config.json").string();
    const auto paths = acecode::config_recovery_paths(config_path);
    std::filesystem::create_directories(paths.notice_path);

    auto response = cpr::Post(cpr::Url{
        fx.url("/api/config/recovery-notice/acknowledge")});
    ASSERT_EQ(response.status_code, 500) << response.text;
    const auto body = json::parse(response.text);
    EXPECT_EQ(body["error"], "PERSIST_FAILED");
    EXPECT_EQ(response.text.find(config_path), std::string::npos);
}

// 场景:GET /api/config/ui-preferences 返回稳定外观默认值及兼容头像字段。
TEST(WebServerHttp, GetUiPreferencesReturnsAppearanceDefaults) {
    WebServerFixture fx;
    auto r = cpr::Get(cpr::Url{fx.url("/api/config/ui-preferences")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["show_acecode_avatar"], false);
    EXPECT_EQ(j["theme"], "system");
    EXPECT_EQ(j["color_theme"], "blue");
    EXPECT_EQ(j["font_size"], "medium");
}

// 场景:PUT /api/config/ui-preferences 保持兼容,但头像显示固定为 false。
TEST(WebServerHttp, PutUiPreferencesNormalizesAvatarSettingToFalse) {
    WebServerFixture fx;
    json req = {{"show_acecode_avatar", true}};
    auto put = cpr::Put(cpr::Url{fx.url("/api/config/ui-preferences")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{req.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    auto body = json::parse(put.text);
    EXPECT_EQ(body["show_acecode_avatar"], false);
    EXPECT_EQ(body["theme"], "system");
    EXPECT_EQ(body["color_theme"], "blue");
    EXPECT_EQ(body["font_size"], "medium");
    EXPECT_FALSE(fx.cfg.web_ui.show_acecode_avatar);

    std::ifstream ifs(fx.tmp_dir / "config.json");
    ASSERT_TRUE(ifs.is_open());
    auto saved = json::parse(ifs);
    EXPECT_FALSE(saved.contains("web_ui"));
}

// 场景:PUT /api/config/ui-preferences 非 bool payload 被拒绝且不改 cfg。
TEST(WebServerHttp, PutUiPreferencesRejectsInvalidAvatarPayload) {
    WebServerFixture fx;
    json req = {{"show_acecode_avatar", "false"}};
    auto r = cpr::Put(cpr::Url{fx.url("/api/config/ui-preferences")},
                      cpr::Header{{"Content-Type", "application/json"}},
                      cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 400) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["error"], "BAD_REQUEST");
    EXPECT_FALSE(fx.cfg.web_ui.show_acecode_avatar);
}

TEST(WebServerHttp, PutUiPreferencesPersistsCompleteAppearance) {
    WebServerFixture fx;
    json req = {
        {"show_acecode_avatar", false},
        {"theme", "dark"},
        {"color_theme", "orange"},
        {"font_size", "large"},
    };
    auto put = cpr::Put(cpr::Url{fx.url("/api/config/ui-preferences")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{req.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    const auto body = json::parse(put.text);
    EXPECT_EQ(body["show_acecode_avatar"], false);
    EXPECT_EQ(body["theme"], "dark");
    EXPECT_EQ(body["color_theme"], "orange");
    EXPECT_EQ(body["font_size"], "large");
    EXPECT_EQ(fx.cfg.web_ui.theme, "dark");
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "orange");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");

    const auto saved = acecode::load_config_from_path(
        (fx.tmp_dir / "config.json").string());
    EXPECT_EQ(saved.web_ui.theme, "dark");
    EXPECT_EQ(saved.web_ui.color_theme, "orange");
    EXPECT_EQ(saved.web_ui.font_size, "large");
}

// 场景:侧栏任务时间开关经 ui-preferences 往返。期望:GET 默认返回 true;
// PUT false 时内存与磁盘同步落到 false,且不碰其它外观字段;非布尔值 400 拒绝。
// 该字段对旧前端是纯增量,所以只做类型校验、不引入枚举白名单。
TEST(WebServerHttp, UiPreferencesSidebarSessionTimeRoundTrips) {
    WebServerFixture fx;
    {
        auto get = cpr::Get(cpr::Url{fx.url("/api/config/ui-preferences")});
        ASSERT_EQ(get.status_code, 200) << get.text;
        EXPECT_EQ(json::parse(get.text)["sidebar_session_time"], true);
    }

    json req = {{"sidebar_session_time", false}};
    auto put = cpr::Put(cpr::Url{fx.url("/api/config/ui-preferences")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{req.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    EXPECT_EQ(json::parse(put.text)["sidebar_session_time"], false);
    EXPECT_FALSE(fx.cfg.web_ui.sidebar_session_time);
    // 单字段 PUT 不能顺手把其它外观字段冲回默认。
    EXPECT_EQ(fx.cfg.web_ui.theme, "system");
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "blue");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "medium");

    const auto saved = acecode::load_config_from_path(
        (fx.tmp_dir / "config.json").string());
    EXPECT_FALSE(saved.web_ui.sidebar_session_time);
}

TEST(WebServerHttp, UiPreferencesSidebarSessionTimeRejectsNonBoolean) {
    WebServerFixture fx;
    json req = {{"sidebar_session_time", "no"}};
    auto put = cpr::Put(cpr::Url{fx.url("/api/config/ui-preferences")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{req.dump()});
    EXPECT_EQ(put.status_code, 400) << put.text;
    EXPECT_TRUE(fx.cfg.web_ui.sidebar_session_time);
}

// 消息折叠偏好独立更新，后续外观修改必须保留关闭值；无效值整笔拒绝。
TEST(WebServerHttp, UiPreferencesMessageAutoCollapseRoundTrips) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    EXPECT_EQ(json::parse(cpr::Get(url).text)["message_auto_collapse"], true);
    auto disabled = cpr::Put(url, headers, cpr::Body{R"({"message_auto_collapse":false})"});
    ASSERT_EQ(disabled.status_code, 200) << disabled.text;
    EXPECT_EQ(json::parse(disabled.text)["message_auto_collapse"], false);
    EXPECT_FALSE(fx.cfg.web_ui.message_auto_collapse);
    auto other = cpr::Put(url, headers, cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(other.status_code, 200) << other.text;
    EXPECT_EQ(json::parse(other.text)["message_auto_collapse"], false);
    const auto saved = acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string());
    EXPECT_FALSE(saved.web_ui.message_auto_collapse);
    EXPECT_EQ(saved.web_ui.font_size, "large");
    auto invalid = cpr::Put(url, headers,
        cpr::Body{R"({"message_auto_collapse":"true","font_size":"small"})"});
    EXPECT_EQ(invalid.status_code, 400) << invalid.text;
    EXPECT_FALSE(fx.cfg.web_ui.message_auto_collapse);
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");
    auto enabled = cpr::Put(url, headers, cpr::Body{R"({"message_auto_collapse":true})"});
    ASSERT_EQ(enabled.status_code, 200) << enabled.text;
    EXPECT_TRUE(fx.cfg.web_ui.message_auto_collapse);
}

// 场景:设置页切换主题风格(红/青/黄)与动态效果开关。
// 期望:GET 默认返回空风格 + 动效开;单字段 PUT 只改自己且落盘,其它外观值不动;
// 格式不合法的风格 ID 或非布尔动效值整笔 400,内存配置保持原值。
TEST(WebServerHttp, UiPreferencesThemeVariantAndEffectsRoundTrip) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    {
        const auto initial = json::parse(cpr::Get(url).text);
        EXPECT_EQ(initial["theme_variant"], "");
        EXPECT_EQ(initial["theme_effects"], true);
    }
    auto variant = cpr::Put(url, headers, cpr::Body{R"({"theme_variant":"cyan"})"});
    ASSERT_EQ(variant.status_code, 200) << variant.text;
    EXPECT_EQ(json::parse(variant.text)["theme_variant"], "cyan");
    EXPECT_EQ(fx.cfg.web_ui.theme_variant, "cyan");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "medium");
    auto effects = cpr::Put(url, headers, cpr::Body{R"({"theme_effects":false})"});
    ASSERT_EQ(effects.status_code, 200) << effects.text;
    EXPECT_EQ(json::parse(effects.text)["theme_variant"], "cyan");
    EXPECT_EQ(json::parse(effects.text)["theme_effects"], false);
    const auto saved = acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string());
    EXPECT_EQ(saved.web_ui.theme_variant, "cyan");
    EXPECT_FALSE(saved.web_ui.theme_effects);
    for (const char* body : {R"({"theme_variant":"Cyan"})", R"({"theme_variant":"a--b"})",
                             R"({"theme_variant":7})", R"({"theme_effects":"on","theme_variant":"red"})"}) {
        auto rejected = cpr::Put(url, headers, cpr::Body{body});
        EXPECT_EQ(rejected.status_code, 400) << body << " " << rejected.text;
    }
    EXPECT_EQ(fx.cfg.web_ui.theme_variant, "cyan");
    EXPECT_FALSE(fx.cfg.web_ui.theme_effects);
}

// 场景:标题栏的主题静音按钮。期望:GET 默认 theme_sounds=true;单字段 PUT false
// 只改这一项并落盘,风格与动效不动;非布尔值整笔 400,内存配置保持静音。
TEST(WebServerHttp, UiPreferencesThemeSoundsRoundTrip) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    EXPECT_EQ(json::parse(cpr::Get(url).text)["theme_sounds"], true);
    auto muted = cpr::Put(url, headers, cpr::Body{R"({"theme_sounds":false})"});
    ASSERT_EQ(muted.status_code, 200) << muted.text;
    EXPECT_EQ(json::parse(muted.text)["theme_sounds"], false);
    EXPECT_EQ(json::parse(muted.text)["theme_effects"], true);
    EXPECT_FALSE(fx.cfg.web_ui.theme_sounds);
    EXPECT_FALSE(acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string()).web_ui.theme_sounds);
    auto rejected = cpr::Put(url, headers, cpr::Body{R"({"theme_sounds":"on"})"});
    EXPECT_EQ(rejected.status_code, 400) << rejected.text;
    EXPECT_FALSE(fx.cfg.web_ui.theme_sounds);
}

// 场景:设置 > 外观里切换子代理头像(花瓣 / 像素小人)。
// 期望:GET 默认返回 geometric(花瓣);单字段 PUT pixel 只改这一项并落盘,之后改别的外观设置
// 不会把它冲回默认;不认识的值或非字符串整笔 400,内存配置保持 pixel;还能改回 geometric。
TEST(WebServerHttp, UiPreferencesSubagentAvatarStyleRoundTrips) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    EXPECT_EQ(json::parse(cpr::Get(url).text)["subagent_avatar_style"], "geometric");
    auto pixel = cpr::Put(url, headers, cpr::Body{R"({"subagent_avatar_style":"pixel"})"});
    ASSERT_EQ(pixel.status_code, 200) << pixel.text;
    EXPECT_EQ(json::parse(pixel.text)["subagent_avatar_style"], "pixel");
    EXPECT_EQ(json::parse(pixel.text)["font_size"], "medium");
    EXPECT_EQ(fx.cfg.web_ui.subagent_avatar_style, "pixel");
    auto other = cpr::Put(url, headers, cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(other.status_code, 200) << other.text;
    EXPECT_EQ(json::parse(other.text)["subagent_avatar_style"], "pixel");
    const auto saved = acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string());
    EXPECT_EQ(saved.web_ui.subagent_avatar_style, "pixel");
    EXPECT_EQ(saved.web_ui.font_size, "large");
    for (const char* body : {R"({"subagent_avatar_style":"flower"})", R"({"subagent_avatar_style":true})",
                             R"({"subagent_avatar_style":"Pixel","font_size":"small"})"}) {
        auto rejected = cpr::Put(url, headers, cpr::Body{body});
        EXPECT_EQ(rejected.status_code, 400) << body << " " << rejected.text;
    }
    EXPECT_EQ(fx.cfg.web_ui.subagent_avatar_style, "pixel");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");
    auto geometric = cpr::Put(url, headers, cpr::Body{R"({"subagent_avatar_style":"geometric"})"});
    ASSERT_EQ(geometric.status_code, 200) << geometric.text;
    EXPECT_EQ(fx.cfg.web_ui.subagent_avatar_style, "geometric");
}

// 场景:设置 > 外观里选择天气效果显示在首页、会话还是两处都显示。
// 期望:GET 默认返回 home(只在首页);单字段 PUT both 只改这一项并落盘,之后改别的外观设置不会把它
// 冲回默认;不认识的值或非字符串整笔 400,内存配置保持原值;还能改回 home。
TEST(WebServerHttp, UiPreferencesWeatherPlacementRoundTrips) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    EXPECT_EQ(json::parse(cpr::Get(url).text)["weather_placement"], "home");
    auto both = cpr::Put(url, headers, cpr::Body{R"({"weather_placement":"both"})"});
    ASSERT_EQ(both.status_code, 200) << both.text;
    EXPECT_EQ(json::parse(both.text)["weather_placement"], "both");
    EXPECT_EQ(json::parse(both.text)["theme_effects"], true);
    auto other = cpr::Put(url, headers, cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(other.status_code, 200) << other.text;
    EXPECT_EQ(json::parse(other.text)["weather_placement"], "both");
    EXPECT_EQ(acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string()).web_ui.weather_placement, "both");
    for (const char* body : {R"({"weather_placement":"none"})", R"({"weather_placement":false})",
                             R"({"weather_placement":"Home","font_size":"small"})"}) {
        auto rejected = cpr::Put(url, headers, cpr::Body{body});
        EXPECT_EQ(rejected.status_code, 400) << body << " " << rejected.text;
    }
    EXPECT_EQ(fx.cfg.web_ui.weather_placement, "both");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");
    auto home = cpr::Put(url, headers, cpr::Body{R"({"weather_placement":"home"})"});
    ASSERT_EQ(home.status_code, 200) << home.text;
    EXPECT_EQ(fx.cfg.web_ui.weather_placement, "home");
}

// 场景:在代码块或文件预览右上角切换代码明暗,前端把结果经外观偏好接口存进 daemon。
// 期望:GET 默认返回 auto;单字段 PUT dark 只改这一项并落盘,之后改别的外观设置不会把它冲回;
// 不认识的值或非字符串整笔 400,内存配置保持原值;还能改回 auto。
TEST(WebServerHttp, UiPreferencesCodeThemeRoundTrips) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    EXPECT_EQ(json::parse(cpr::Get(url).text)["code_theme"], "auto");
    auto dark = cpr::Put(url, headers, cpr::Body{R"({"code_theme":"dark"})"});
    ASSERT_EQ(dark.status_code, 200) << dark.text;
    EXPECT_EQ(json::parse(dark.text)["code_theme"], "dark");
    EXPECT_EQ(fx.cfg.web_ui.code_theme, "dark");
    auto other = cpr::Put(url, headers, cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(other.status_code, 200) << other.text;
    EXPECT_EQ(json::parse(other.text)["code_theme"], "dark");
    EXPECT_EQ(acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string()).web_ui.code_theme, "dark");
    for (const char* body : {R"({"code_theme":"sepia"})", R"({"code_theme":false})",
                             R"({"code_theme":"Light","font_size":"small"})"}) {
        auto rejected = cpr::Put(url, headers, cpr::Body{body});
        EXPECT_EQ(rejected.status_code, 400) << body << " " << rejected.text;
    }
    EXPECT_EQ(fx.cfg.web_ui.code_theme, "dark");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");
    auto automatic = cpr::Put(url, headers, cpr::Body{R"({"code_theme":"auto"})"});
    ASSERT_EQ(automatic.status_code, 200) << automatic.text;
    EXPECT_EQ(fx.cfg.web_ui.code_theme, "auto");
}

// 场景:设置 > 外观 > 首页「标题」填了自己的两段文字,之后又改了别的外观设置,最后清空回到默认。
// 期望:GET 默认两段都是空串(前端显示内置文案);单字段 PUT 只改那一段并落盘,改字号不会把它冲掉;
// 带换行、超过 100 个字符、非字符串整笔 400,内存配置保持原值;PUT 空串回到默认且不再写进 config.json。
TEST(WebServerHttp, UiPreferencesHomeTitleRoundTrips) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto initial = json::parse(cpr::Get(url).text);
    EXPECT_EQ(initial["home_title_no_workspace"], "");
    EXPECT_EQ(initial["home_title_workspace"], "");
    const std::string custom = "\xe5\x9c\xa8 {workspace} \xe9\x87\x8c\xe5\xbf\x99\xe4\xbb\x80\xe4\xb9\x88";
    auto saved = cpr::Put(url, headers, cpr::Body{json{{"home_title_workspace", custom}}.dump()});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    EXPECT_EQ(json::parse(saved.text)["home_title_workspace"], custom);
    EXPECT_EQ(json::parse(saved.text)["home_title_no_workspace"], "");
    auto other = cpr::Put(url, headers, cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(other.status_code, 200) << other.text;
    EXPECT_EQ(json::parse(other.text)["home_title_workspace"], custom);
    EXPECT_EQ(acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string()).web_ui.home_title_workspace, custom);
    for (const auto& body : {json{{"home_title_no_workspace", "a\nb"}},
                             json{{"home_title_no_workspace", std::string(101, 'x')}},
                             json{{"home_title_workspace", 3}, {"font_size", "small"}}}) {
        auto rejected = cpr::Put(url, headers, cpr::Body{body.dump()});
        EXPECT_EQ(rejected.status_code, 400) << body.dump() << " " << rejected.text;
    }
    EXPECT_EQ(fx.cfg.web_ui.home_title_workspace, custom);
    EXPECT_EQ(fx.cfg.web_ui.home_title_no_workspace, "");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");
    auto cleared = cpr::Put(url, headers, cpr::Body{R"({"home_title_workspace":""})"});
    ASSERT_EQ(cleared.status_code, 200) << cleared.text;
    EXPECT_EQ(fx.cfg.web_ui.home_title_workspace, "");
    std::ifstream input(fx.tmp_dir / "config.json");
    EXPECT_FALSE(json::parse(input)["web_ui"].contains("home_title_workspace"));
}

// 场景:设置 > 外观 > 首页「图标」选「无」,之后改别的外观设置,再选回「跟随主题」。
// 期望:GET 默认 false;PUT true 落盘,改字号不会把它冲掉;不是布尔整笔 400 且不改内存值;PUT false 恢复。
TEST(WebServerHttp, UiPreferencesHomeIconHiddenRoundTrips) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    EXPECT_EQ(json::parse(cpr::Get(url).text)["home_icon_hidden"], false);
    auto hidden = cpr::Put(url, headers, cpr::Body{R"({"home_icon_hidden":true})"});
    ASSERT_EQ(hidden.status_code, 200) << hidden.text;
    EXPECT_EQ(json::parse(hidden.text)["home_icon_hidden"], true);
    auto other = cpr::Put(url, headers, cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(other.status_code, 200) << other.text;
    EXPECT_EQ(json::parse(other.text)["home_icon_hidden"], true);
    EXPECT_TRUE(acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string()).web_ui.home_icon_hidden);
    auto rejected = cpr::Put(url, headers, cpr::Body{R"({"home_icon_hidden":"no","font_size":"small"})"});
    EXPECT_EQ(rejected.status_code, 400) << rejected.text;
    EXPECT_TRUE(fx.cfg.web_ui.home_icon_hidden);
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");
    auto shown = cpr::Put(url, headers, cpr::Body{R"({"home_icon_hidden":false})"});
    ASSERT_EQ(shown.status_code, 200) << shown.text;
    EXPECT_FALSE(fx.cfg.web_ui.home_icon_hidden);
}

// 场景:设置 > 外观 > 首页「图标」选了自己的图后改尺寸和裁切,之后再改别的外观设置。
// 期望:GET 默认 48 / fit;PUT 96 + circle 落盘,改字号不会把它们冲掉;尺寸越界、是小数或布尔,
// 形状不认识时整笔 400 且不改内存里的任何值(包括同一笔里的字号)。
TEST(WebServerHttp, UiPreferencesHomeIconSizeAndShapeRoundTrip) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto initial = json::parse(cpr::Get(url).text);
    EXPECT_EQ(initial["home_icon_size"], 48);
    EXPECT_EQ(initial["home_icon_shape"], "fit");
    auto styled = cpr::Put(url, headers, cpr::Body{R"({"home_icon_size":96,"home_icon_shape":"circle"})"});
    ASSERT_EQ(styled.status_code, 200) << styled.text;
    EXPECT_EQ(json::parse(styled.text)["home_icon_size"], 96);
    EXPECT_EQ(json::parse(styled.text)["home_icon_shape"], "circle");
    auto other = cpr::Put(url, headers, cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(other.status_code, 200) << other.text;
    EXPECT_EQ(json::parse(other.text)["home_icon_size"], 96);
    const auto saved = acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string());
    EXPECT_EQ(saved.web_ui.home_icon_size, 96);
    EXPECT_EQ(saved.web_ui.home_icon_shape, "circle");
    for (const char* body : {R"({"home_icon_size":161,"font_size":"small"})",
                             R"({"home_icon_size":23,"font_size":"small"})",
                             R"({"home_icon_size":64.5,"font_size":"small"})",
                             R"({"home_icon_size":true,"font_size":"small"})",
                             R"({"home_icon_size":4294967344,"font_size":"small"})",
                             R"({"home_icon_shape":"star","font_size":"small"})"}) {
        auto rejected = cpr::Put(url, headers, cpr::Body{body});
        EXPECT_EQ(rejected.status_code, 400) << body << " " << rejected.text;
    }
    EXPECT_EQ(fx.cfg.web_ui.home_icon_size, 96);
    EXPECT_EQ(fx.cfg.web_ui.home_icon_shape, "circle");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");
}

// 场景:设置 > 外观 > 首页「背景」「图标」上传自己的图片、换一张、再点「跟随主题」删掉。
// 期望:一开始两张都是 null;PUT 一张 PNG 后状态里有版本号和类型,GET 取回的字节与上传的一致;
// 换成 JPEG 后版本号变了、旧文件被清掉(目录里只剩一份背景);SVG / 文本这类认不出文件头的 415,
// 超过 4 MiB 的图标 413,不认识的种类 404,失败都不动已有的图;DELETE 后回到 null,再取图 404。
TEST(WebServerHttp, HomeAppearanceImagesUploadReplaceAndRemove) {
    WebServerFixture fx;
    const auto state_url = cpr::Url{fx.url("/api/config/home-appearance")};
    const auto background_url = cpr::Url{fx.url("/api/config/home-appearance/background")};
    const auto icon_url = cpr::Url{fx.url("/api/config/home-appearance/icon")};
    const cpr::Header image_headers{{"Content-Type", "application/octet-stream"}};
    const auto initial = json::parse(cpr::Get(state_url).text);
    EXPECT_TRUE(initial["background"].is_null());
    EXPECT_TRUE(initial["icon"].is_null());

    const std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + "first-image-body";
    auto put_png = cpr::Put(background_url, image_headers, cpr::Body{png});
    ASSERT_EQ(put_png.status_code, 200) << put_png.text;
    const auto after_png = json::parse(put_png.text);
    ASSERT_TRUE(after_png["background"].is_object());
    EXPECT_EQ(after_png["background"]["type"], "image/png");
    const auto png_version = after_png["background"]["version"].get<std::string>();
    EXPECT_EQ(png_version.size(), 16u);
    EXPECT_TRUE(after_png["icon"].is_null());
    auto fetched = cpr::Get(background_url);
    ASSERT_EQ(fetched.status_code, 200);
    EXPECT_EQ(fetched.text, png);
    EXPECT_EQ(fetched.header["Content-Type"], "image/png");
    EXPECT_EQ(fetched.header["X-Content-Type-Options"], "nosniff");

    const std::string jpeg = std::string("\xFF\xD8\xFF\xE0", 4) + "second-image-body";
    auto put_jpeg = cpr::Put(background_url, image_headers, cpr::Body{jpeg});
    ASSERT_EQ(put_jpeg.status_code, 200) << put_jpeg.text;
    const auto after_jpeg = json::parse(put_jpeg.text);
    EXPECT_EQ(after_jpeg["background"]["type"], "image/jpeg");
    EXPECT_NE(after_jpeg["background"]["version"], png_version);
    EXPECT_EQ(cpr::Get(background_url).text, jpeg);
    int background_files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(fx.tmp_dir / "home-appearance")) {
        if (entry.path().filename().u8string().rfind("background-", 0) == 0) ++background_files;
    }
    EXPECT_EQ(background_files, 1);

    EXPECT_EQ(cpr::Put(icon_url, image_headers, cpr::Body{std::string("<svg xmlns=\"http://www.w3.org/2000/svg\"/>")}).status_code, 415);
    EXPECT_EQ(cpr::Put(icon_url, image_headers, cpr::Body{std::string("\x89PNG\r\n\x1a\n", 8) + std::string(4 * 1024 * 1024, 'x')}).status_code, 413);
    EXPECT_EQ(cpr::Put(cpr::Url{fx.url("/api/config/home-appearance/wallpaper")}, image_headers, cpr::Body{png}).status_code, 404);
    const auto after_rejects = json::parse(cpr::Get(state_url).text);
    EXPECT_TRUE(after_rejects["icon"].is_null());
    EXPECT_EQ(after_rejects["background"]["type"], "image/jpeg");

    auto removed = cpr::Delete(background_url);
    ASSERT_EQ(removed.status_code, 200) << removed.text;
    EXPECT_TRUE(json::parse(removed.text)["background"].is_null());
    EXPECT_EQ(cpr::Get(background_url).status_code, 404);
}

// 场景:设置 > 常规 > 输入框 里关掉「显示预测消息」、把「后续消息处理方式」改成排队。
// 期望:GET 默认返回预测开 + steer;单字段 PUT 只改那一项并落盘,之后改别的设置不会把它冲回默认;
// 类型不对或不认识的值整笔 400,内存配置保持原值。
TEST(WebServerHttp, UiPreferencesComposerSettingsRoundTrip) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto initial = json::parse(cpr::Get(url).text);
    EXPECT_EQ(initial["follow_up_prompts"], true);
    EXPECT_EQ(initial["busy_send_mode"], "steer");
    auto off = cpr::Put(url, headers, cpr::Body{R"({"follow_up_prompts":false})"});
    ASSERT_EQ(off.status_code, 200) << off.text;
    EXPECT_EQ(json::parse(off.text)["follow_up_prompts"], false);
    EXPECT_FALSE(fx.cfg.web_ui.follow_up_prompts);
    auto queue = cpr::Put(url, headers, cpr::Body{R"({"busy_send_mode":"queue"})"});
    ASSERT_EQ(queue.status_code, 200) << queue.text;
    EXPECT_EQ(json::parse(queue.text)["busy_send_mode"], "queue");
    EXPECT_EQ(json::parse(queue.text)["follow_up_prompts"], false);
    auto other = cpr::Put(url, headers, cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(other.status_code, 200) << other.text;
    const auto saved = acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string());
    EXPECT_FALSE(saved.web_ui.follow_up_prompts);
    EXPECT_EQ(saved.web_ui.busy_send_mode, "queue");
    for (const char* body : {R"({"follow_up_prompts":"off"})", R"({"busy_send_mode":"later"})",
                             R"({"busy_send_mode":true})", R"({"busy_send_mode":"Queue","font_size":"small"})"}) {
        auto rejected = cpr::Put(url, headers, cpr::Body{body});
        EXPECT_EQ(rejected.status_code, 400) << body << " " << rejected.text;
    }
    EXPECT_FALSE(fx.cfg.web_ui.follow_up_prompts);
    EXPECT_EQ(fx.cfg.web_ui.busy_send_mode, "queue");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");
}

// 场景:设置 > 常规 > 对话 关掉「任务结束时询问下一步」。
// 期望:GET 默认返回开;单字段 PUT 只改这一项并落盘,之后改别的设置不会把它冲回默认;
// 不是布尔值整笔 400,内存配置保持原值。
TEST(WebServerHttp, UiPreferencesNextStepBoxRoundTrip) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    EXPECT_EQ(json::parse(cpr::Get(url).text)["next_step_box"], true);
    auto off = cpr::Put(url, headers, cpr::Body{R"({"next_step_box":false})"});
    ASSERT_EQ(off.status_code, 200) << off.text;
    EXPECT_EQ(json::parse(off.text)["next_step_box"], false);
    auto other = cpr::Put(url, headers, cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(other.status_code, 200) << other.text;
    EXPECT_EQ(json::parse(other.text)["next_step_box"], false);
    EXPECT_FALSE(acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string()).web_ui.next_step_box);
    auto rejected = cpr::Put(url, headers, cpr::Body{R"({"next_step_box":"off","font_size":"small"})"});
    EXPECT_EQ(rejected.status_code, 400) << rejected.text;
    EXPECT_FALSE(fx.cfg.web_ui.next_step_box);
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");
}

// 场景:设置 > 常规 > 对话 打开「展示思考过程」。
// 期望:GET 默认返回关;单字段 PUT 只改这一项并落盘,之后改别的设置不会把它冲回默认;
// 不是布尔值整笔 400,内存配置保持原值。
TEST(WebServerHttp, UiPreferencesShowThinkingRoundTrip) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    EXPECT_EQ(json::parse(cpr::Get(url).text)["show_thinking"], false);
    auto on = cpr::Put(url, headers, cpr::Body{R"({"show_thinking":true})"});
    ASSERT_EQ(on.status_code, 200) << on.text;
    EXPECT_EQ(json::parse(on.text)["show_thinking"], true);
    auto other = cpr::Put(url, headers, cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(other.status_code, 200) << other.text;
    EXPECT_EQ(json::parse(other.text)["show_thinking"], true);
    EXPECT_TRUE(acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string()).web_ui.show_thinking);
    auto rejected = cpr::Put(url, headers, cpr::Body{R"({"show_thinking":"off","font_size":"small"})"});
    EXPECT_EQ(rejected.status_code, 400) << rejected.text;
    EXPECT_TRUE(fx.cfg.web_ui.show_thinking);
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");
}

// 场景:设置 > 常规 > 侧边聊天保留时间 选「永久」。
// 期望:GET 默认返回 30m;单字段 PUT 只改这一项并落盘,之后改别的设置不会把它冲回默认;
// 不认识的值或类型不对整笔 400,内存配置保持原值。
TEST(WebServerHttp, UiPreferencesSideChatRetentionRoundTrip) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    EXPECT_EQ(json::parse(cpr::Get(url).text)["side_chat_retention"], "30m");
    auto forever = cpr::Put(url, headers, cpr::Body{R"({"side_chat_retention":"forever"})"});
    ASSERT_EQ(forever.status_code, 200) << forever.text;
    EXPECT_EQ(json::parse(forever.text)["side_chat_retention"], "forever");
    EXPECT_EQ(fx.cfg.web_ui.side_chat_retention, "forever");
    auto other = cpr::Put(url, headers, cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(other.status_code, 200) << other.text;
    EXPECT_EQ(json::parse(other.text)["side_chat_retention"], "forever");
    const auto saved = acecode::load_config_from_path((fx.tmp_dir / "config.json").u8string());
    EXPECT_EQ(saved.web_ui.side_chat_retention, "forever");
    for (const char* body : {R"({"side_chat_retention":"week"})", R"({"side_chat_retention":30})",
                             R"({"side_chat_retention":"1D","font_size":"small"})"}) {
        auto rejected = cpr::Put(url, headers, cpr::Body{body});
        EXPECT_EQ(rejected.status_code, 400) << body << " " << rejected.text;
    }
    EXPECT_EQ(fx.cfg.web_ui.side_chat_retention, "forever");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "large");
}

TEST(WebServerHttp, UiPreferencesMessageAutoCollapseRollsBackOnSaveFailure) {
    WebServerFixture fx;
    std::filesystem::create_directories(fx.tmp_dir / "config.json");
    auto response = cpr::Put(cpr::Url{fx.url("/api/config/ui-preferences")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"message_auto_collapse":false})"});
    EXPECT_EQ(response.status_code, 500) << response.text;
    EXPECT_TRUE(fx.cfg.web_ui.message_auto_collapse);
}

TEST(WebServerHttp, PutUiPreferencesPartialUpdatePreservesOtherAppearanceFields) {
    WebServerFixture fx;
    fx.server->with_app_config_lock([&] {
        fx.cfg.web_ui.theme = "light";
        fx.cfg.web_ui.color_theme = "orange";
        fx.cfg.web_ui.font_size = "small";
    });

    auto put = cpr::Put(
        cpr::Url{fx.url("/api/config/ui-preferences")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"font_size":"large"})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    const auto body = json::parse(put.text);
    EXPECT_EQ(body["theme"], "light");
    EXPECT_EQ(body["color_theme"], "orange");
    EXPECT_EQ(body["font_size"], "large");
}

TEST(WebServerHttp, PutUiPreferencesRejectsInvalidAppearanceWithoutMutation) {
    WebServerFixture fx;
    const std::vector<std::string> invalid_bodies = {
        R"({"theme":"sepia"})",
        R"({"color_theme":"green"})",
        R"({"font_size":"huge"})",
    };
    for (const auto& request_body : invalid_bodies) {
        auto response = cpr::Put(
            cpr::Url{fx.url("/api/config/ui-preferences")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{request_body});
        ASSERT_EQ(response.status_code, 400) << response.text;
        EXPECT_EQ(json::parse(response.text)["error"], "BAD_REQUEST");
    }
    EXPECT_EQ(fx.cfg.web_ui.theme, "system");
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "blue");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "medium");
    EXPECT_FALSE(std::filesystem::exists(fx.tmp_dir / "config.json"));
}

TEST(WebServerHttp, PutUiPreferencesRollsBackWhenPersistenceFails) {
    WebServerFixture fx;
    std::filesystem::create_directories(fx.tmp_dir / "config.json");

    auto response = cpr::Put(
        cpr::Url{fx.url("/api/config/ui-preferences")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"theme":"dark","color_theme":"orange","font_size":"large"})"});
    ASSERT_EQ(response.status_code, 500) << response.text;
    EXPECT_EQ(json::parse(response.text)["error"], "PERSIST_FAILED");
    EXPECT_EQ(fx.cfg.web_ui.theme, "system");
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "blue");
    EXPECT_EQ(fx.cfg.web_ui.font_size, "medium");
}

TEST(WebServerHttp, GetCustomInstructionsReturnsCurrentText) {
    WebServerFixture fx;
    fx.cfg.custom_instructions.set_text("Prefer concise Chinese.");

    auto r = cpr::Get(cpr::Url{fx.url("/api/config/custom-instructions")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    ASSERT_TRUE(j.contains("text"));
    EXPECT_EQ(j["text"], "Prefer concise Chinese.");
}

TEST(WebServerHttp, PutCustomInstructionsPersistsText) {
    WebServerFixture fx;
    json req = {{"text", "Use project-specific terminology."}};
    auto put = cpr::Put(cpr::Url{fx.url("/api/config/custom-instructions")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{req.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    auto body = json::parse(put.text);
    EXPECT_EQ(body["text"], "Use project-specific terminology.");
    EXPECT_EQ(fx.cfg.custom_instructions.text_snapshot(),
              "Use project-specific terminology.");

    std::ifstream ifs(fx.tmp_dir / "config.json");
    ASSERT_TRUE(ifs.is_open());
    auto saved = json::parse(ifs);
    ASSERT_TRUE(saved.contains("custom_instructions"));
    EXPECT_EQ(saved["custom_instructions"]["text"],
              "Use project-specific terminology.");
}

// 触发场景:个性化页点自定义指令开关,请求只带 enabled。
// 期望行为:GET 返回 enabled;只带 enabled 的 PUT 关掉开关、文本不变并落盘;
//          两个字段都不带、或 enabled 不是布尔值时 400,原值不动。
TEST(WebServerHttp, PutCustomInstructionsTogglesEnabledWithoutText) {
    WebServerFixture fx;
    fx.cfg.custom_instructions.set_text("keep me");

    auto get = cpr::Get(cpr::Url{fx.url("/api/config/custom-instructions")});
    ASSERT_EQ(get.status_code, 200) << get.text;
    EXPECT_EQ(json::parse(get.text)["enabled"], true);

    auto put = cpr::Put(cpr::Url{fx.url("/api/config/custom-instructions")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{json{{"enabled", false}}.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    auto body = json::parse(put.text);
    EXPECT_EQ(body["enabled"], false);
    EXPECT_EQ(body["text"], "keep me");
    EXPECT_FALSE(fx.cfg.custom_instructions.enabled_snapshot());
    EXPECT_EQ(fx.cfg.custom_instructions.text_snapshot(), "keep me");

    std::ifstream ifs(fx.tmp_dir / "config.json");
    ASSERT_TRUE(ifs.is_open());
    auto saved = json::parse(ifs);
    EXPECT_EQ(saved["custom_instructions"]["enabled"], false);

    for (const json& bad : {json::object(), json{{"enabled", "no"}}}) {
        auto r = cpr::Put(cpr::Url{fx.url("/api/config/custom-instructions")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{bad.dump()});
        EXPECT_EQ(r.status_code, 400) << bad.dump() << " " << r.text;
    }
    EXPECT_FALSE(fx.cfg.custom_instructions.enabled_snapshot());
}

TEST(WebServerHttp, PutCustomInstructionsRejectsInvalidPayload) {
    WebServerFixture fx;
    fx.cfg.custom_instructions.set_text("keep me");
    json req = {{"text", false}};
    auto r = cpr::Put(cpr::Url{fx.url("/api/config/custom-instructions")},
                      cpr::Header{{"Content-Type", "application/json"}},
                      cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 400) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["error"], "BAD_REQUEST");
    EXPECT_EQ(fx.cfg.custom_instructions.text_snapshot(), "keep me");
}

TEST(WebServerHttp, GetConnectorsReturnsConfiguredList) {
    WebServerFixture fx;
    fx.cfg.connectors.push_back({
        "alpha-connector",
        "Alpha Connector",
        "Connect alpha providers",
        true,
    });

    auto r = cpr::Get(cpr::Url{fx.url("/api/config/connectors")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    ASSERT_TRUE(j.contains("connectors"));
    ASSERT_EQ(j["connectors"].size(), 1u);
    EXPECT_EQ(j["connectors"][0]["id"], "alpha-connector");
    EXPECT_EQ(j["connectors"][0]["name"], "Alpha Connector");
    EXPECT_EQ(j["connectors"][0]["enabled"], true);
}

TEST(WebServerHttp, PutConnectorsPersistsConfiguredList) {
    WebServerFixture fx;
    json req = {{"connectors", json::array({
        {
            {"id", "alpha-connector"},
            {"name", "Alpha Connector"},
            {"description", "Connect alpha providers"},
            {"enabled", true},
        },
        {
            {"id", "beta-connector"},
            {"name", "Beta Connector"},
            {"description", "Remote conversation channel"},
            {"enabled", false},
        },
    })}};

    auto put = cpr::Put(cpr::Url{fx.url("/api/config/connectors")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{req.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    auto body = json::parse(put.text);
    ASSERT_EQ(body["connectors"].size(), 2u);
    ASSERT_EQ(fx.cfg.connectors.size(), 2u);
    EXPECT_EQ(fx.cfg.connectors[1].id, "beta-connector");
    EXPECT_FALSE(fx.cfg.connectors[1].enabled);

    std::ifstream ifs(fx.tmp_dir / "config.json");
    ASSERT_TRUE(ifs.is_open());
    auto saved = json::parse(ifs);
    ASSERT_TRUE(saved.contains("connectors"));
    EXPECT_EQ(saved["connectors"][1]["id"], "beta-connector");
    EXPECT_EQ(saved["connectors"][1]["enabled"], false);
}

TEST(WebServerHttp, PutConnectorsRejectsDuplicateIds) {
    WebServerFixture fx;
    fx.cfg.connectors.push_back({"keep", "Keep", "Existing connector", true});
    json req = {{"connectors", json::array({
        {{"id", "same"}, {"name", "One"}, {"description", ""}, {"enabled", true}},
        {{"id", "same"}, {"name", "Two"}, {"description", ""}, {"enabled", false}},
    })}};

    auto r = cpr::Put(cpr::Url{fx.url("/api/config/connectors")},
                      cpr::Header{{"Content-Type", "application/json"}},
                      cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 400) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["error"], "BAD_REQUEST");
    ASSERT_EQ(fx.cfg.connectors.size(), 1u);
    EXPECT_EQ(fx.cfg.connectors[0].id, "keep");
}

// 场景:GET /api/config/upgrade 返回当前升级服务 URL 默认值。
TEST(WebServerHttp, GetUpgradeConfigReturnsDefaultBaseUrl) {
    WebServerFixture fx;
    auto r = cpr::Get(cpr::Url{fx.url("/api/config/upgrade")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    ASSERT_TRUE(j.contains("base_url"));
    EXPECT_EQ(j["base_url"], "https://acecode.cc/");
    EXPECT_EQ(j["workshop_base_url"], "https://acecode.cc/");
}

// 场景:PUT /api/config/upgrade 规范化 URL、更新内存并落盘。
TEST(WebServerHttp, PutUpgradeConfigPersistsNormalizedBaseUrl) {
    WebServerFixture fx;
    json req = {{"base_url", " https://updates.example.test/ace "}};
    auto put = cpr::Put(cpr::Url{fx.url("/api/config/upgrade")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{req.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    auto body = json::parse(put.text);
    EXPECT_EQ(body["base_url"], "https://updates.example.test/ace/");
    EXPECT_EQ(body["workshop_base_url"], "https://updates.example.test/ace/");
    EXPECT_EQ(fx.cfg.upgrade.base_url, "https://updates.example.test/ace/");

    std::ifstream ifs(fx.tmp_dir / "config.json");
    ASSERT_TRUE(ifs.is_open());
    auto saved = json::parse(ifs);
    ASSERT_TRUE(saved.contains("upgrade"));
    EXPECT_EQ(saved["upgrade"]["base_url"], "https://updates.example.test/ace/");
}

// 场景:PUT /api/config/upgrade 非 http(s) URL 被拒绝且不改 cfg。
TEST(WebServerHttp, PutUpgradeConfigRejectsInvalidBaseUrl) {
    WebServerFixture fx;
    const std::string before = fx.cfg.upgrade.base_url;
    json req = {{"base_url", "ftp://updates.example.test/ace"}};
    auto r = cpr::Put(cpr::Url{fx.url("/api/config/upgrade")},
                      cpr::Header{{"Content-Type", "application/json"}},
                      cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 400) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["error"], "BAD_REQUEST");
    EXPECT_EQ(fx.cfg.upgrade.base_url, before);
}

TEST(WebServerHttp, DesktopFeedbackRecentSessionsReturnsNewestFirst) {
    WebServerFixture fx;
    const std::string older_id = "20260618-010000-abcd";
    const std::string newer_id = "20260618-020000-abce";

    acecode::SessionMeta older;
    older.id = older_id;
    older.cwd = fx.cwd;
    older.created_at = "2026-06-18T01:00:00Z";
    older.updated_at = "2026-06-18T01:00:00Z";
    older.title = "Older";
    acecode::SessionMeta newer;
    newer.id = newer_id;
    newer.cwd = fx.cwd;
    newer.created_at = "2026-06-18T02:00:00Z";
    newer.updated_at = "2026-06-18T02:00:00Z";
    newer.title = "Newer";
    acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, older_id), older);
    acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, newer_id), newer);
    write_text(path_from_utf8(acecode::SessionStorage::session_path(fx.project_dir, older_id)), "{}\n");
    write_text(path_from_utf8(acecode::SessionStorage::session_path(fx.project_dir, newer_id)), "{}\n");

    auto r = cpr::Get(cpr::Url{fx.url("/api/feedback/desktop/recent-sessions?limit=1")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    ASSERT_TRUE(body["sessions"].is_array());
    ASSERT_EQ(body["sessions"].size(), 1u);
    EXPECT_EQ(body["sessions"][0]["id"], newer_id);
}

// 场景:打开反馈弹窗时,工作区里有一条普通会话、一条已归档会话、一条子代理子会话,
// 侧栏「任务」区有两条无工作区会话,另外还有一条刚新建、正开着的会话(内存里一份、
// 磁盘上已有它的 meta)。
// 期望:列表按更新时间倒序合并工作区会话和无工作区会话;归档的和子会话不出现;
// 正开着的那条只出现一次;无工作区会话的 workspace_hash 为空串;每条都带 session_id;
// 连续请求两次结果一致(第二次走缓存)。
// 回归:这个接口改成走侧栏的 meta 缓存之前,每个工作区都把全部会话文件和全部无工作区
// 会话重读一遍,真实数据上一次请求 7.2 秒;合并、去重、过滤的口径必须和改之前一样。
TEST(WebServerHttp, DesktopFeedbackRecentSessionsMergeWorkspaceAndTaskSessions) {
    WebServerFixture fx;
    const auto write_session = [](const std::string& project_dir, acecode::SessionMeta meta) {
        acecode::SessionStorage::write_meta(
            acecode::SessionStorage::meta_path(project_dir, meta.id), meta);
        write_text(path_from_utf8(acecode::SessionStorage::session_path(project_dir, meta.id)), "{}\n");
    };
    const auto workspace_meta = [&](const std::string& id, const std::string& updated_at) {
        acecode::SessionMeta meta;
        meta.id = id;
        meta.cwd = fx.cwd;
        meta.created_at = updated_at;
        meta.updated_at = updated_at;
        meta.title = id;
        return meta;
    };
    write_session(fx.project_dir, workspace_meta("20260601-010000-aaa1", "2026-06-01T01:00:00Z"));
    auto archived = workspace_meta("20260601-050000-aaa2", "2026-06-01T05:00:00Z");
    archived.archived = true;
    write_session(fx.project_dir, archived);
    auto child = workspace_meta("20260601-060000-aaa3", "2026-06-01T06:00:00Z");
    child.parent_session_id = "20260601-010000-aaa1";
    write_session(fx.project_dir, child);
    for (const auto& [id, updated_at] : std::vector<std::pair<std::string, std::string>>{
             {"20260601-020000-bbb1", "2026-06-01T02:00:00Z"},
             {"20260601-030000-bbb2", "2026-06-01T03:00:00Z"}}) {
        const std::string session_cwd =
            acecode::no_workspace_session_cwd(id, fx.no_workspace_cache_root.string());
        std::filesystem::create_directories(path_from_utf8(session_cwd));
        acecode::SessionMeta meta;
        meta.id = id;
        meta.cwd = session_cwd;
        meta.no_workspace = true;
        meta.created_at = updated_at;
        meta.updated_at = updated_at;
        meta.title = id;
        write_session(acecode::SessionStorage::get_project_dir(session_cwd), meta);
    }
    auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const std::string active_id = json::parse(created.text).at("id").get<std::string>();

    const auto list = [&](int limit) {
        auto r = cpr::Get(cpr::Url{fx.url(
            "/api/feedback/desktop/recent-sessions?limit=" + std::to_string(limit))});
        EXPECT_EQ(r.status_code, 200) << r.text;
        std::vector<std::string> ids;
        const auto body = json::parse(r.text);
        for (const auto& item : body["sessions"]) {
            EXPECT_EQ(item.value("session_id", std::string{}), item.value("id", std::string{}));
            if (item.value("no_workspace", false)) EXPECT_EQ(item["workspace_hash"], "");
            ids.push_back(item.value("id", std::string{}));
        }
        return ids;
    };

    const auto all = list(20);
    EXPECT_EQ(std::count(all.begin(), all.end(), active_id), 1);
    // 正开着的那条排在哪取决于它的时间戳,这里只核对其余三条的相对顺序。
    auto from_disk = all;
    from_disk.erase(std::remove(from_disk.begin(), from_disk.end(), active_id), from_disk.end());
    EXPECT_EQ(from_disk, (std::vector<std::string>{"20260601-030000-bbb2", "20260601-020000-bbb1",
                                                   "20260601-010000-aaa1"}));
    EXPECT_EQ(list(20), all);
    ASSERT_GE(all.size(), 2u);
    EXPECT_EQ(list(2), (std::vector<std::string>(all.begin(), all.begin() + 2)));
}

TEST(WebServerHttp, DesktopFeedbackEnforcesUnicodeCharacterLimitBeforePackaging) {
    std::atomic<int> upload_count{0};
    LocalUpdateServer upload_server([&](httplib::Server& s) {
        s.Post("/", [&](const httplib::Request&, httplib::Response& res) {
            ++upload_count;
            res.set_content(R"({"success":true})", "application/json");
        });
    });
    WebServerFixture fx;
    fx.cfg.upgrade.base_url = upload_server.base_url();
    for (const std::string character : {std::string("a"), std::string(u8"\u4e2d"),
                                        std::string("\xF0\x9F\x98\x80")}) {
        std::string text;
        for (int i = 0; i < 10000; ++i) text += character;
        const int before = upload_count.load();
        const auto accepted = cpr::Post(
            cpr::Url{fx.url("/api/feedback/desktop")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"feedback_text", text}}.dump()});
        ASSERT_EQ(accepted.status_code, 200) << accepted.text;
        EXPECT_EQ(upload_count.load(), before + 1);
        EXPECT_TRUE(std::filesystem::is_empty(fx.feedback_dir));

        const auto rejected = cpr::Post(
            cpr::Url{fx.url("/api/feedback/desktop")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"feedback_text", text + character}}.dump()});
        ASSERT_EQ(rejected.status_code, 400) << rejected.text;
        EXPECT_EQ(json::parse(rejected.text)["error"], "FEEDBACK_TOO_LONG");
        EXPECT_EQ(upload_count.load(), before + 1);
        EXPECT_TRUE(std::filesystem::is_empty(fx.feedback_dir));
    }
}

TEST(WebServerHttp, StartupThemeCannotOverwriteAppearanceChangedInAnotherWindow) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto initial = json::parse(cpr::Get(url).text);
    ASSERT_EQ(cpr::Put(url, headers, cpr::Body{json{{"color_theme", "orange"}}.dump()}).status_code, 200);
    const auto stale = cpr::Put(url, headers,
        cpr::Body{json{{"color_theme", "blue"}, {"expected_appearance", initial}}.dump()});
    ASSERT_EQ(stale.status_code, 409) << stale.text;
    EXPECT_EQ(json::parse(stale.text)["error"], "APPEARANCE_CHANGED");
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "orange");
    const auto current = json::parse(cpr::Get(url).text);
    const auto matched = cpr::Put(url, headers,
        cpr::Body{json{{"color_theme", "blue"}, {"expected_appearance", current}}.dump()});
    EXPECT_EQ(matched.status_code, 200) << matched.text;
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "blue");
    const auto malformed = cpr::Put(url, headers,
        cpr::Body{json{{"color_theme", "orange"}, {"expected_appearance", false}}.dump()});
    EXPECT_EQ(malformed.status_code, 400);
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "blue");
}

TEST(WebServerHttp, StartupThemeClaimRequiresAuthenticationAndNeverChangesAppearance) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/themes/first-run")};
    const cpr::Header denied{{"Origin", "http://localhost:5173"}, {"Content-Type", "application/json"}};
    EXPECT_EQ(cpr::Post(url, denied, cpr::Body{"{}"}).status_code, 401);
    const cpr::Header authenticated{{"Origin", "http://localhost:5173"},
        {"Content-Type", "application/json"}, {"X-ACECode-Token", "smoke-token"}};
    const auto first = cpr::Post(url, authenticated, cpr::Body{"{}"});
    ASSERT_EQ(first.status_code, 200) << first.text;
    EXPECT_EQ(json::parse(first.text)["id"], "national-day-2026");
    EXPECT_EQ(json::parse(first.text)["claimed"], true);
    const auto second = cpr::Post(url, authenticated, cpr::Body{"{}"});
    ASSERT_EQ(second.status_code, 200) << second.text;
    EXPECT_EQ(json::parse(second.text)["claimed"], false);
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "blue");
    EXPECT_EQ(json::parse(cpr::Get(cpr::Url{fx.url("/api/themes/job")}).text)["state"], "idle");
}

// 触发场景:页面在元旦期间第一次打开,先领取再保存 new-year-2027;主题随程序打包,themes/ 目录里没有它。
// 期望行为:未认证的跨源请求 401;第一次 claimed:true 并带回当时的配色,之后都是 false,领取本身不改外观;
// 不是打包主题的 ID 返回 404;保存配色时不要求「已安装」,而同样没下载过的 EVA 仍然是 409。
// 换上之后 GET 仍能读到原来的配色(首页的「还原旧主题」用它),用户选好(DELETE)之后读到空。
TEST(WebServerHttp, BundledNewYearThemeIsClaimedOnceAndAppliesWithoutInstalling) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/themes/new-year-2027/startup-claim")};
    const cpr::Header denied{{"Origin", "http://localhost:5173"}, {"Content-Type", "application/json"}};
    EXPECT_EQ(cpr::Post(url, denied, cpr::Body{"{}"}).status_code, 401);
    const cpr::Header authenticated{{"Origin", "http://localhost:5173"},
        {"Content-Type", "application/json"}, {"X-ACECode-Token", "smoke-token"}};
    const auto first = cpr::Post(url, authenticated, cpr::Body{"{}"});
    ASSERT_EQ(first.status_code, 200) << first.text;
    EXPECT_EQ(json::parse(first.text)["claimed"], true);
    EXPECT_EQ(json::parse(first.text)["previous"]["color_theme"], "blue");
    EXPECT_EQ(json::parse(cpr::Post(url, authenticated, cpr::Body{"{}"}).text)["claimed"], false);
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "blue");
    for (const auto* id : {"national-day-2026", "eva-01", "blue"})
        EXPECT_EQ(cpr::Post(cpr::Url{fx.url(std::string("/api/themes/") + id + "/startup-claim")},
            authenticated, cpr::Body{"{}"}).status_code, 404) << id;
    const auto save = [&](const char* id) {
        return cpr::Put(cpr::Url{fx.url("/api/config/ui-preferences")}, authenticated,
            cpr::Body{json{{"color_theme", id}}.dump()}).status_code;
    };
    EXPECT_EQ(save("new-year-2027"), 200);
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "new-year-2027");
    EXPECT_EQ(save("eva-01"), 409);
    EXPECT_EQ(cpr::Get(url, denied).status_code, 401);
    EXPECT_EQ(json::parse(cpr::Get(url, authenticated).text)["previous"]["color_theme"], "blue");
    EXPECT_EQ(cpr::Delete(url, authenticated).status_code, 200);
    EXPECT_TRUE(json::parse(cpr::Get(url, authenticated).text)["previous"].is_null());
}

TEST(WebServerHttp, CustomThemeImportPreviewsBeforeInstallingAndRequiresMatchingDigest) {
    WebServerFixture fx;
    const auto png = theme_test::png();
    const auto definition = theme_test::definition(png);
    acecode::themes::ThemeStore source(fx.tmp_dir / "import-source", "https://unused.invalid");
    const auto packaged = source.install_local(definition, png, png);
    std::ifstream input(path_from_utf8(packaged.at("package_path")), std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    const cpr::Header denied_headers{{"Origin", "http://localhost:5173"}, {"Content-Type", "application/zip"}};
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url("/api/themes/import/preview")}, denied_headers, cpr::Body{bytes}).status_code, 401);
    const cpr::Header headers{{"Origin", "http://localhost:5173"}, {"Content-Type", "application/zip"}, {"X-ACECode-Token", "smoke-token"}};
    const auto preview = cpr::Post(cpr::Url{fx.url("/api/themes/import/preview")}, headers, cpr::Body{bytes});
    ASSERT_EQ(preview.status_code, 200) << preview.text;
    const auto result = json::parse(preview.text);
    EXPECT_EQ(result["theme"], definition);
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/themes/ai-example")}).status_code, 404);
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url("/api/themes/import?sha256=invalid")}, headers, cpr::Body{bytes}).status_code, 409);
    const auto imported = cpr::Post(cpr::Url{fx.url("/api/themes/import?sha256=" + result.at("package_sha256").get<std::string>())}, headers, cpr::Body{bytes});
    ASSERT_EQ(imported.status_code, 200) << imported.text;
    EXPECT_EQ(json::parse(imported.text)["id"], "ai-example");
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/themes/ai-example")}).status_code, 200);
    EXPECT_NE(fx.cfg.web_ui.color_theme, "ai-example");
}

// 场景:导入一个在 sounds.files 里声明了 click 录音的自定义主题,页面按事件名取声音。
// 期望:/api/themes/<id>/sounds/click 返回包里的原字节、Content-Type 为 audio/ogg 且不缓存;
// 主题没声明的事件、清单外的名字都是 404,不会读到别的文件。
TEST(WebServerHttp, CustomThemeServesDeclaredSounds) {
    WebServerFixture fx;
    const auto png = theme_test::png();
    const std::string ogg = "OggS" + std::string(24, '\0') + "OpusHead" + std::string(32, '\1');
    auto definition = theme_test::definition(png);
    definition["sounds"] = {{"style", "hud"},
        {"files", {{"click", {{"bytes", ogg.size()}, {"sha256", acecode::sha256_hex(ogg)}}}}}};
    acecode::themes::ThemeStore source(fx.tmp_dir / "sound-source", "https://unused.invalid");
    const auto packaged = source.install_local(definition, png, png, {{"sound-click.ogg", ogg}});
    std::ifstream input(path_from_utf8(packaged.at("package_path")), std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    const cpr::Header headers{{"Origin", "http://localhost:5173"}, {"Content-Type", "application/zip"}, {"X-ACECode-Token", "smoke-token"}};
    const auto imported = cpr::Post(cpr::Url{fx.url("/api/themes/import?sha256=" + acecode::sha256_hex(bytes))}, headers, cpr::Body{bytes});
    ASSERT_EQ(imported.status_code, 200) << imported.text;
    auto sound = cpr::Get(cpr::Url{fx.url("/api/themes/ai-example/sounds/click")});
    ASSERT_EQ(sound.status_code, 200) << sound.text;
    EXPECT_EQ(sound.text, ogg);
    EXPECT_EQ(sound.header["Content-Type"], "audio/ogg");
    EXPECT_EQ(sound.header["Cache-Control"], "private, no-store");
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/themes/ai-example/sounds/boot")}).status_code, 404);
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/themes/ai-example/sounds/theme.json")}).status_code, 404);
}

TEST(WebServerHttp, CustomThemeExportProtectsBuiltinsAndDownloadsAuthenticatedZip) {
    WebServerFixture fx;
    const auto png = theme_test::png();
    const auto definition = theme_test::definition(png);
    acecode::themes::ThemeStore store(fx.tmp_dir / "themes", "https://unused.invalid");
    store.install_local(definition, png, png);
    const cpr::Header json_headers{{"Content-Type", "application/json"}};
    for (const auto* id : {"blue", "orange", "eva-01", "national-day-2026"}) {
        const auto exported = cpr::Post(cpr::Url{fx.url(std::string("/api/themes/") + id + "/export")}, json_headers, cpr::Body{"{}"});
        EXPECT_EQ(exported.status_code, 403) << exported.text;
        EXPECT_EQ(json::parse(exported.text)["error"], "THEME_BUILTIN_PROTECTED");
        EXPECT_EQ(cpr::Delete(cpr::Url{fx.url(std::string("/api/themes/") + id)}).status_code, 403);
    }
    const auto injected = cpr::Post(cpr::Url{fx.url("/api/themes/ai-example/export")}, json_headers,
        cpr::Body{R"({"destination":"C:/outside.zip"})"});
    EXPECT_EQ(injected.status_code, 400);
    const auto native = cpr::Post(cpr::Url{fx.url("/api/themes/ai-example/export")}, json_headers, cpr::Body{R"({"native_save":true})"});
    EXPECT_EQ(native.status_code, 501);
    EXPECT_EQ(json::parse(native.text)["error"], "THEME_NATIVE_SAVE_UNAVAILABLE");
    const auto started = cpr::Post(cpr::Url{fx.url("/api/themes/ai-example/export")}, json_headers, cpr::Body{"{}"});
    ASSERT_EQ(started.status_code, 200) << started.text;
    auto job = json::parse(started.text);
    const auto job_path = "/api/themes/exports/" + job.at("job_id").get<std::string>();
    for (int index = 0; index < 100 && job["state"] != "completed" && job["state"] != "failed"; ++index) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        job = json::parse(cpr::Get(cpr::Url{fx.url(job_path)}).text);
    }
    ASSERT_EQ(job["state"], "completed") << job;
    EXPECT_TRUE(job["reused"]);
    const auto denied = cpr::Get(cpr::Url{fx.url(job_path + "/download")}, cpr::Header{{"Origin", "http://localhost:5173"}});
    EXPECT_EQ(denied.status_code, 401);
    const auto downloaded = cpr::Get(cpr::Url{fx.url(job_path + "/download")},
        cpr::Header{{"Origin", "http://localhost:5173"}, {"X-ACECode-Token", "smoke-token"}});
    ASSERT_EQ(downloaded.status_code, 200) << downloaded.text;
    EXPECT_EQ(response_header(downloaded, "Content-Type"), "application/zip");
    EXPECT_EQ(response_header(downloaded, "X-Content-Type-Options"), "nosniff");
    EXPECT_NE(response_header(downloaded, "Content-Disposition").find("filename*=UTF-8''ACECode_"), std::string::npos);
    EXPECT_NE(response_header(downloaded, "Cache-Control").find("no-store"), std::string::npos);
    EXPECT_EQ(downloaded.text.substr(0, 2), "PK");
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/themes/exports/missing")}).status_code, 404);
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url("/api/themes/exports/missing/cancel")}).status_code, 404);
}

TEST(WebServerHttp, CustomThemeNativePickerCancelsBeforePackagingAndSavesZip) {
    bool cancel = true;
    std::filesystem::path destination;
    std::vector<std::string> suggestions;
    WebServerFixture fx(WebServerFixture::NativeSavePickerTag{}, [&](const std::string& filename) {
        suggestions.push_back(filename);
        acecode::web::NativeSaveFilePickResult result;
        if (!cancel) result.path = acecode::path_to_utf8(destination);
        return result;
    });
    destination = fx.tmp_dir / "theme.zip";
    const auto png = theme_test::png();
    acecode::themes::ThemeStore store(fx.tmp_dir / "themes", "https://unused.invalid");
    const auto installed = store.install_local(theme_test::definition(png), png, png);
    std::filesystem::remove(path_from_utf8(installed.at("package_path")));
    const auto start = [&] {
        return cpr::Post(cpr::Url{fx.url("/api/themes/ai-example/export")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"native_save":true})"});
    };
    auto result = start();
    ASSERT_EQ(result.status_code, 200) << result.text;
    auto job = json::parse(result.text);
    EXPECT_EQ(job["state"], "cancelled");
    EXPECT_FALSE(job.contains("job_id"));
    EXPECT_FALSE(std::filesystem::exists(path_from_utf8(installed.at("package_path"))));
    cancel = false;
    result = start();
    ASSERT_EQ(result.status_code, 200) << result.text;
    job = json::parse(result.text);
    const auto job_path = "/api/themes/exports/" + job.at("job_id").get<std::string>();
    for (int index = 0; index < 100 && job["state"] != "completed" && job["state"] != "failed"; ++index) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        job = json::parse(cpr::Get(cpr::Url{fx.url(job_path)}).text);
    }
    ASSERT_EQ(job["state"], "completed") << job;
    EXPECT_TRUE(job["native_saved"]);
    EXPECT_FALSE(job["reused"]);
    ASSERT_TRUE(std::filesystem::exists(destination));
    ASSERT_EQ(suggestions.size(), 2u);
    EXPECT_EQ(path_from_utf8(suggestions[0]).extension(), ".zip");
}

TEST(WebServerHttp, CustomThemeDeletionPersistsFallbackAndRejectsStalePreferenceWrites) {
    WebServerFixture fx;
    const auto png = theme_test::png();
    acecode::themes::ThemeStore store(fx.tmp_dir / "themes", "https://unused.invalid");
    store.install_local(theme_test::definition(png), png, png);
    const auto apply = [&] {
        return cpr::Put(cpr::Url{fx.url("/api/config/ui-preferences")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"color_theme":"ai-example"})"});
    };
    ASSERT_EQ(apply().status_code, 200);
    const auto deleted = cpr::Delete(cpr::Url{fx.url("/api/themes/ai-example")});
    ASSERT_EQ(deleted.status_code, 200) << deleted.text;
    const auto result = json::parse(deleted.text);
    EXPECT_TRUE(result["deleted"]);
    EXPECT_EQ(result["color_theme"], "blue");
    EXPECT_EQ(result["ui_preferences"]["color_theme"], "blue");
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "blue");
    const auto persisted = acecode::load_config_from_path(acecode::path_to_utf8(fx.tmp_dir / "config.json"));
    EXPECT_EQ(persisted.web_ui.color_theme, "blue");
    EXPECT_FALSE(store.installed("ai-example"));
    EXPECT_EQ(apply().status_code, 409);
}

TEST(WebServerHttp, CustomThemeDeletionRollsBackWhenPreferencesCannotPersist) {
    WebServerFixture fx;
    const auto png = theme_test::png();
    acecode::themes::ThemeStore store(fx.tmp_dir / "themes", "https://unused.invalid");
    const auto installed = store.install_local(theme_test::definition(png), png, png);
    fx.cfg.web_ui.color_theme = "ai-example";
    const auto config_path = fx.tmp_dir / "config.json";
    std::filesystem::remove(config_path);
    std::filesystem::create_directory(config_path);
    const auto result = cpr::Delete(cpr::Url{fx.url("/api/themes/ai-example")});
    EXPECT_EQ(result.status_code, 500) << result.text;
    EXPECT_EQ(json::parse(result.text)["error"], "PERSIST_FAILED");
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "ai-example");
    EXPECT_TRUE(store.installed("ai-example"));
    EXPECT_TRUE(std::filesystem::exists(path_from_utf8(installed.at("package_path"))));
}

TEST(WebServerHttp, UiPreferencesCannotSelectMissingThemeResources) {
    WebServerFixture fx;
    const auto missing = cpr::Get(cpr::Url{fx.url("/api/themes/eva-01")});
    EXPECT_EQ(missing.status_code, 404);
    const auto image = cpr::Get(cpr::Url{fx.url("/api/themes/eva-01/images/background")});
    EXPECT_EQ(image.status_code, 404);
    const auto job = cpr::Get(cpr::Url{fx.url("/api/themes/job")});
    ASSERT_EQ(job.status_code, 200) << job.text;
    EXPECT_EQ(json::parse(job.text)["state"], "idle");
    const auto put = cpr::Put(cpr::Url{fx.url("/api/config/ui-preferences")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"theme", "dark"}, {"color_theme", "eva-01"}}.dump()});
    EXPECT_EQ(put.status_code, 409) << put.text;
    EXPECT_EQ(json::parse(put.text)["error"], "THEME_NOT_INSTALLED");
    EXPECT_EQ(fx.cfg.web_ui.theme, "system");
    EXPECT_EQ(fx.cfg.web_ui.color_theme, "blue");
}

TEST(WebServerHttp, ThemeCatalogUsesChangedUpgradeServerWithoutRestart) {
    LocalUpdateServer unavailable([](httplib::Server& s) {
        s.Get("/themes/catalog.json", [](const httplib::Request&, httplib::Response& res) {
            res.status = 503;
        });
    });
    std::atomic<int> catalog_requests{0};
    const json catalog = {{"schema_version", 1}, {"themes", json::array({{
        {"id", "eva-01"}, {"version", "1.0.0"}, {"swatches", {"#ABCDEF", "#FFFFFF", "#ABCDEF"}},
        {"package", {{"path", "eva-01/1.0.0/theme.zip"}, {"bytes", 64u}, {"sha256", std::string(64, 'a')}}},
        {"thumbnail", {{"path", "eva-01/1.0.0/thumbnail.png"}, {"bytes", 32u}, {"sha256", std::string(64, 'b')}}}
    }})}};
    LocalUpdateServer available([&](httplib::Server& s) {
        s.Get("/themes/catalog.json", [&](const httplib::Request&, httplib::Response& res) {
            ++catalog_requests;
            res.set_content(catalog.dump(), "application/json");
        });
    });
    WebServerFixture fx;
    const auto change_server = [&](const std::string& base) {
        return cpr::Put(cpr::Url{fx.url("/api/config/upgrade")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"base_url", base}}.dump()});
    };
    ASSERT_EQ(change_server(unavailable.base_url()).status_code, 200);
    const auto failed = cpr::Get(cpr::Url{fx.url("/api/themes")});
    ASSERT_EQ(failed.status_code, 503) << failed.text;
    EXPECT_EQ(json::parse(failed.text)["error_path"], unavailable.base_url() + "themes/catalog.json");

    ASSERT_EQ(change_server(available.base_url()).status_code, 200);
    const auto loaded = cpr::Get(cpr::Url{fx.url("/api/themes")});
    ASSERT_EQ(loaded.status_code, 200) << loaded.text;
    EXPECT_EQ(json::parse(loaded.text)["themes"][0]["package"]["url"],
              available.base_url() + "themes/eva-01/1.0.0/theme.zip");
    EXPECT_EQ(catalog_requests.load(), 1);

    ASSERT_EQ(change_server(unavailable.base_url()).status_code, 200);
    const auto changed_again = cpr::Get(cpr::Url{fx.url("/api/themes")});
    EXPECT_EQ(changed_again.status_code, 503) << changed_again.text;
    EXPECT_EQ(json::parse(changed_again.text)["error_path"], unavailable.base_url() + "themes/catalog.json");
    EXPECT_EQ(json::parse(cpr::Get(cpr::Url{fx.url("/api/themes/job")}).text)["state"], "idle");
}

TEST(WebServerHttp, DesktopFeedbackUploadsLogOnlyWithoutSession) {
    std::filesystem::path received_zip;
    LocalUpdateServer upload_server([&](httplib::Server& s) {
        s.Post("/", [&](const httplib::Request& req, httplib::Response& res) {
            EXPECT_TRUE(req.is_multipart_form_data());
            auto file = req.get_file_value("file");
            received_zip = std::filesystem::temp_directory_path() /
                           ("acecode_desktop_feedback_log_only_" +
                            std::to_string(std::chrono::steady_clock::now()
                                               .time_since_epoch()
                                               .count()) + ".zip");
            write_text(received_zip, file.content);
            res.set_content(R"({"success":true})", "application/json");
        });
    });

    WebServerFixture fx;
    fx.cfg.upgrade.base_url = upload_server.base_url();
    write_text(fx.logs_dir / "desktop-2026-06-18.log", "desktop latest log");

    auto r = cpr::Post(cpr::Url{fx.url("/api/feedback/desktop")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{json{{"feedback_text", "desktop froze"}}.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    EXPECT_TRUE(body["ok"].get<bool>());
    EXPECT_TRUE(body["selected_session_id"].is_null());
    EXPECT_EQ(read_zip_entry(received_zip, "logs/desktop.log.tail.txt"),
              "desktop latest log");
    EXPECT_FALSE(zip_entry_exists(received_zip, "session/session.jsonl"));
    auto metadata = json::parse(read_zip_entry(received_zip, "feedback.json"));
    EXPECT_EQ(metadata["source"], "desktop");
    EXPECT_EQ(metadata["feedback_text"], "desktop froze");
    EXPECT_TRUE(metadata["session_id"].is_null());
    EXPECT_TRUE(metadata["selected_session_id"].is_null());
    EXPECT_TRUE(metadata["log_available"].get<bool>());
    std::error_code ec;
    std::filesystem::remove(received_zip, ec);
}

TEST(WebServerHttp, DesktopFeedbackUploadsDaemonLogAlongsideDesktopLog) {
    std::filesystem::path received_zip;
    LocalUpdateServer upload_server([&](httplib::Server& s) {
        s.Post("/", [&](const httplib::Request& req, httplib::Response& res) {
            auto file = req.get_file_value("file");
            received_zip = std::filesystem::temp_directory_path() /
                           ("acecode_desktop_feedback_daemon_log_" +
                            std::to_string(std::chrono::steady_clock::now()
                                               .time_since_epoch()
                                               .count()) + ".zip");
            write_text(received_zip, file.content);
            res.set_content(R"({"success":true})", "application/json");
        });
    });

    WebServerFixture fx;
    fx.cfg.upgrade.base_url = upload_server.base_url();
    write_text(fx.logs_dir / "desktop-2026-06-18.log", "desktop latest log");
    write_text(fx.logs_dir / "daemon-2026-06-18.log", "daemon latest log");

    auto r = cpr::Post(cpr::Url{fx.url("/api/feedback/desktop")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{json{{"feedback_text", "turn never finished"}}.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    EXPECT_TRUE(body["ok"].get<bool>());
    ASSERT_EQ(body["logs"].size(), 2u);
    EXPECT_EQ(body["logs"][1]["entry_name"], "logs/daemon.log.tail.txt");
    EXPECT_TRUE(body["logs"][1]["available"].get<bool>());
    EXPECT_EQ(read_zip_entry(received_zip, "logs/desktop.log.tail.txt"),
              "desktop latest log");
    EXPECT_EQ(read_zip_entry(received_zip, "logs/daemon.log.tail.txt"),
              "daemon latest log");

    auto metadata = json::parse(read_zip_entry(received_zip, "feedback.json"));
    EXPECT_TRUE(metadata["log_available"].get<bool>());
    ASSERT_EQ(metadata["logs"].size(), 2u);
    EXPECT_EQ(metadata["logs"][1]["entry_name"], "logs/daemon.log.tail.txt");
    std::error_code ec;
    std::filesystem::remove(received_zip, ec);
}

TEST(WebServerHttp, DesktopFeedbackUploadsDaemonLogWhenDesktopShellIsAbsent) {
    std::filesystem::path received_zip;
    LocalUpdateServer upload_server([&](httplib::Server& s) {
        s.Post("/", [&](const httplib::Request& req, httplib::Response& res) {
            auto file = req.get_file_value("file");
            received_zip = std::filesystem::temp_directory_path() /
                           ("acecode_desktop_feedback_daemon_only_" +
                            std::to_string(std::chrono::steady_clock::now()
                                               .time_since_epoch()
                                               .count()) + ".zip");
            write_text(received_zip, file.content);
            res.set_content(R"({"success":true})", "application/json");
        });
    });

    WebServerFixture fx;
    fx.cfg.upgrade.base_url = upload_server.base_url();
    write_text(fx.logs_dir / "daemon-2026-06-18.log", "daemon only log");

    auto r = cpr::Post(cpr::Url{fx.url("/api/feedback/desktop")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{json{{"feedback_text", "browser only"}}.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    EXPECT_TRUE(body["ok"].get<bool>());
    EXPECT_TRUE(body["log_included"].get<bool>());
    ASSERT_EQ(body["logs"].size(), 1u);
    EXPECT_EQ(body["logs"][0]["entry_name"], "logs/daemon.log.tail.txt");
    EXPECT_FALSE(zip_entry_exists(received_zip, "logs/desktop.log.tail.txt"));
    EXPECT_EQ(read_zip_entry(received_zip, "logs/daemon.log.tail.txt"),
              "daemon only log");
    std::error_code ec;
    std::filesystem::remove(received_zip, ec);
}

// 触发场景:Desktop / Web 提交反馈时 logs 目录里有多天的升级诊断日志
// (每个进程一个 upgrade-<date>-<pid>.log)。
// 期望行为:路由把最近三天内写过的升级日志按时间从旧到新合并成
// logs/upgrade.log.tail.txt 一个条目,更早的不带;响应与 feedback.json 的 logs[]
// 为每个合并成员各记一行(共用条目名)。这是路由接线的端到端守卫 —— 合并逻辑本身
// 由 feedback_upload_test 覆盖。
TEST(WebServerHttp, DesktopFeedbackMergesRecentUpgradeLogs) {
    std::filesystem::path received_zip;
    LocalUpdateServer upload_server([&](httplib::Server& s) {
        s.Post("/", [&](const httplib::Request& req, httplib::Response& res) {
            auto file = req.get_file_value("file");
            received_zip = std::filesystem::temp_directory_path() /
                           ("acecode_desktop_feedback_upgrade_logs_" +
                            std::to_string(std::chrono::steady_clock::now()
                                               .time_since_epoch()
                                               .count()) + ".zip");
            write_text(received_zip, file.content);
            res.set_content(R"({"success":true})", "application/json");
        });
    });

    WebServerFixture fx;
    fx.cfg.upgrade.base_url = upload_server.base_url();
    write_text(fx.logs_dir / "daemon-2026-09-15.log", "daemon latest log");
    const auto stale = fx.logs_dir / "upgrade-2026-09-01-100.log";
    const auto older = fx.logs_dir / "upgrade-2026-09-13-200.log";
    const auto newer = fx.logs_dir / "upgrade-2026-09-15-300.log";
    write_text(stale, "{\"event\":\"stale\"}\n");
    write_text(older, "{\"event\":\"older\"}\n");
    write_text(newer, "{\"event\":\"newer\"}\n");
    const auto now = std::filesystem::file_time_type::clock::now();
    std::filesystem::last_write_time(stale, now - std::chrono::hours(24 * 10));
    std::filesystem::last_write_time(older, now - std::chrono::hours(40));
    std::filesystem::last_write_time(newer, now - std::chrono::minutes(1));

    auto r = cpr::Post(cpr::Url{fx.url("/api/feedback/desktop")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{json{{"feedback_text", "broken after update"}}.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    EXPECT_TRUE(body["ok"].get<bool>());
    EXPECT_EQ(read_zip_entry(received_zip, "logs/upgrade.log.tail.txt"),
              "{\"event\":\"older\"}\n{\"event\":\"newer\"}\n");
    ASSERT_EQ(body["logs"].size(), 3u);
    EXPECT_EQ(body["logs"][0]["entry_name"], "logs/daemon.log.tail.txt");
    EXPECT_EQ(body["logs"][1]["entry_name"], "logs/upgrade.log.tail.txt");
    EXPECT_EQ(body["logs"][1]["path"], acecode::path_to_utf8(older));
    EXPECT_EQ(body["logs"][2]["entry_name"], "logs/upgrade.log.tail.txt");
    EXPECT_EQ(body["logs"][2]["path"], acecode::path_to_utf8(newer));
    EXPECT_TRUE(body["logs"][2]["available"].get<bool>());
    ASSERT_EQ(body["included_files"].size(), 3u);
    EXPECT_EQ(body["included_files"][1], "logs/upgrade.log.tail.txt");

    auto metadata = json::parse(read_zip_entry(received_zip, "feedback.json"));
    ASSERT_EQ(metadata["logs"].size(), 3u);
    EXPECT_EQ(metadata["logs"][2]["path"], acecode::path_to_utf8(newer));
    std::error_code ec;
    std::filesystem::remove(received_zip, ec);
}

TEST(WebServerHttp, DesktopFeedbackUploadsSelectedSessionOnly) {
    const std::string sid = "20260618-030000-abcf";
    std::filesystem::path received_zip;
    LocalUpdateServer upload_server([&](httplib::Server& s) {
        s.Post("/", [&](const httplib::Request& req, httplib::Response& res) {
            auto file = req.get_file_value("file");
            received_zip = std::filesystem::temp_directory_path() /
                           ("acecode_desktop_feedback_selected_" +
                            std::to_string(std::chrono::steady_clock::now()
                                               .time_since_epoch()
                                               .count()) + ".zip");
            write_text(received_zip, file.content);
            res.set_content(R"({"success":true})", "application/json");
        });
    });

    WebServerFixture fx;
    fx.cfg.upgrade.base_url = upload_server.base_url();
    write_text(fx.logs_dir / "desktop-2026-06-18.log", "desktop log");
    write_text(path_from_utf8(acecode::SessionStorage::session_path(fx.project_dir, sid)),
               "{\"role\":\"user\",\"content\":\"selected\"}\n");
    acecode::SessionMeta meta;
    meta.id = sid;
    meta.cwd = fx.cwd;
    meta.created_at = "2026-06-18T03:00:00Z";
    meta.updated_at = "2026-06-18T03:00:00Z";
    acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid), meta);

    auto r = cpr::Post(cpr::Url{fx.url("/api/feedback/desktop")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{json{{"feedback_text", "with selected session"},
                                      {"session_id", sid},
                                      {"workspace_hash", acecode::compute_cwd_hash(fx.cwd)}}.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["selected_session_id"], sid);
    EXPECT_EQ(read_zip_entry(received_zip, "session/20260618_030000_abcf.jsonl"),
              "{\"role\":\"user\",\"content\":\"selected\"}\n");
    EXPECT_FALSE(zip_entry_exists(received_zip, "session/other.jsonl"));
    auto metadata = json::parse(read_zip_entry(received_zip, "feedback.json"));
    EXPECT_EQ(metadata["source"], "desktop");
    EXPECT_EQ(metadata["selected_session_id"], sid);
    EXPECT_EQ(metadata["workspace_hash"], acecode::compute_cwd_hash(fx.cwd));
    std::error_code ec;
    std::filesystem::remove(received_zip, ec);
}

TEST(WebServerHttp, DesktopFeedbackMaterializesEmptySelectedSession) {
    const std::string sid = "20260618-031500-abc0";
    std::filesystem::path received_zip;
    LocalUpdateServer upload_server([&](httplib::Server& s) {
        s.Post("/", [&](const httplib::Request& req, httplib::Response& res) {
            auto file = req.get_file_value("file");
            received_zip = std::filesystem::temp_directory_path() /
                           ("acecode_desktop_feedback_empty_" +
                            std::to_string(std::chrono::steady_clock::now()
                                               .time_since_epoch()
                                               .count()) + ".zip");
            write_text(received_zip, file.content);
            res.set_content(R"({"success":true})", "application/json");
        });
    });

    WebServerFixture fx;
    fx.cfg.upgrade.base_url = upload_server.base_url();
    acecode::SessionMeta meta;
    meta.id = sid;
    meta.cwd = fx.cwd;
    meta.created_at = "2026-06-18T03:15:00Z";
    meta.updated_at = "2026-06-18T03:15:00Z";
    acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(fx.project_dir, sid), meta);
    const auto session_jsonl = path_from_utf8(
        acecode::SessionStorage::session_path(fx.project_dir, sid));
    ASSERT_FALSE(std::filesystem::exists(session_jsonl));

    auto r = cpr::Post(cpr::Url{fx.url("/api/feedback/desktop")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{json{{"feedback_text", "before first message"},
                                      {"session_id", sid},
                                      {"workspace_hash", acecode::compute_cwd_hash(fx.cwd)}}.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["selected_session_id"], sid);
    EXPECT_TRUE(std::filesystem::is_regular_file(session_jsonl));
    EXPECT_TRUE(zip_entry_exists(received_zip, "session/20260618_031500_abc0.jsonl"));
    EXPECT_TRUE(read_zip_entry(received_zip, "session/20260618_031500_abc0.jsonl").empty());

    std::error_code ec;
    std::filesystem::remove(received_zip, ec);
}

// 触发场景:用户在反馈弹窗的「最近会话记录」里选中侧栏「任务」区的会话。
// 这类会话是 no_workspace 会话:JSONL 落在 cache/no-workspace/<id>/ 推导出的
// 项目目录下,不属于任何 workspace,列表接口给它下发的 workspace_hash 恒为空串。
// 期望行为:列表能看到它(空 hash + no_workspace=true);用同样的空 hash 提交
// 反馈返回 200,包里带 session/<sid>.jsonl,feedback.json 的 workspace_hash 为空串。
// 回归:修复前 find_selected_session 只枚举 workspace 项目目录,这类会话一律
// 404「session JSONL not found」,大量用户提交日志失败(线上会话
// 20260923-170433-bd13 复现)。
TEST(WebServerHttp, DesktopFeedbackUploadsNoWorkspaceSessionTranscript) {
    const std::string sid = "20260923-170433-bd13";
    std::filesystem::path received_zip;
    LocalUpdateServer upload_server([&](httplib::Server& s) {
        s.Post("/", [&](const httplib::Request& req, httplib::Response& res) {
            auto file = req.get_file_value("file");
            received_zip = std::filesystem::temp_directory_path() /
                           ("acecode_desktop_feedback_no_workspace_" +
                            std::to_string(std::chrono::steady_clock::now()
                                               .time_since_epoch()
                                               .count()) + ".zip");
            write_text(received_zip, file.content);
            res.set_content(R"({"success":true})", "application/json");
        });
    });

    WebServerFixture fx;
    fx.cfg.upgrade.base_url = upload_server.base_url();
    const std::string session_cwd =
        acecode::no_workspace_session_cwd(sid, fx.no_workspace_cache_root.string());
    std::filesystem::create_directories(path_from_utf8(session_cwd));
    const std::string project_dir = acecode::SessionStorage::get_project_dir(session_cwd);
    write_text(path_from_utf8(acecode::SessionStorage::session_path(project_dir, sid)),
               "{\"role\":\"user\",\"content\":\"no workspace\"}\n");
    acecode::SessionMeta meta;
    meta.id = sid;
    meta.cwd = session_cwd;
    meta.no_workspace = true;
    meta.title = "task session";
    meta.created_at = "2026-09-23T17:04:33Z";
    meta.updated_at = "2026-09-23T17:05:24Z";
    acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(project_dir, sid), meta);
    // 这类会话不在任何 workspace 的项目目录里 —— 修复前就是这一点让查找扑空。
    ASSERT_FALSE(std::filesystem::exists(path_from_utf8(
        acecode::SessionStorage::session_path(fx.project_dir, sid))));

    auto listed = cpr::Get(cpr::Url{fx.url("/api/feedback/desktop/recent-sessions?limit=5")});
    ASSERT_EQ(listed.status_code, 200) << listed.text;
    auto sessions = json::parse(listed.text)["sessions"];
    auto it = std::find_if(sessions.begin(), sessions.end(), [&](const json& item) {
        return item.value("id", std::string{}) == sid;
    });
    ASSERT_NE(it, sessions.end()) << listed.text;
    EXPECT_EQ((*it)["workspace_hash"], "");
    EXPECT_EQ((*it)["no_workspace"], true);

    auto r = cpr::Post(cpr::Url{fx.url("/api/feedback/desktop")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{json{{"feedback_text", "task session feedback"},
                                      {"session_id", sid},
                                      {"workspace_hash", ""}}.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["selected_session_id"], sid);
    EXPECT_EQ(body["workspace_hash"], "");
    EXPECT_EQ(read_zip_entry(received_zip, "session/20260923_170433_bd13.jsonl"),
              "{\"role\":\"user\",\"content\":\"no workspace\"}\n");
    auto metadata = json::parse(read_zip_entry(received_zip, "feedback.json"));
    EXPECT_EQ(metadata["selected_session_id"], sid);
    EXPECT_EQ(metadata["workspace_hash"], "");
    std::error_code ec;
    std::filesystem::remove(received_zip, ec);
}

TEST(WebServerHttp, DesktopFeedbackSucceedsWithoutDesktopLog) {
    std::filesystem::path received_zip;
    LocalUpdateServer upload_server([&](httplib::Server& s) {
        s.Post("/", [&](const httplib::Request& req, httplib::Response& res) {
            auto file = req.get_file_value("file");
            received_zip = std::filesystem::temp_directory_path() /
                           ("acecode_desktop_feedback_missing_log_" +
                            std::to_string(std::chrono::steady_clock::now()
                                               .time_since_epoch()
                                               .count()) + ".zip");
            write_text(received_zip, file.content);
            res.set_content(R"({"success":true})", "application/json");
        });
    });

    WebServerFixture fx;
    fx.cfg.upgrade.base_url = upload_server.base_url();

    auto r = cpr::Post(cpr::Url{fx.url("/api/feedback/desktop")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{json{{"feedback_text", "no log"}}.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    EXPECT_FALSE(zip_entry_exists(received_zip, "logs/desktop.log.tail.txt"));
    auto metadata = json::parse(read_zip_entry(received_zip, "feedback.json"));
    EXPECT_FALSE(metadata["log_available"].get<bool>());
    std::error_code ec;
    std::filesystem::remove(received_zip, ec);
}

TEST(WebServerHttp, DesktopFeedbackRejectsInvalidUpgradeUrlBeforeUpload) {
    WebServerFixture fx;
    fx.cfg.upgrade.base_url = "file:///tmp/feedback";
    write_text(fx.logs_dir / "desktop-2026-06-18.log", "desktop log");

    auto r = cpr::Post(cpr::Url{fx.url("/api/feedback/desktop")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{json{{"feedback_text", "bad config"}}.dump()});
    ASSERT_EQ(r.status_code, 400) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["error"], "BAD_REQUEST");
    EXPECT_TRUE(std::filesystem::is_empty(fx.feedback_dir));
}

TEST(WebServerHttp, DesktopFeedbackUploadFailureReturnsRetainedPackagePath) {
    LocalUpdateServer upload_server([](httplib::Server& s) {
        s.Post("/", [](const httplib::Request&, httplib::Response& res) {
            res.status = 500;
            res.set_content("nope", "text/plain");
        });
    });

    WebServerFixture fx;
    fx.cfg.upgrade.base_url = upload_server.base_url();
    write_text(fx.logs_dir / "desktop-2026-06-18.log", "desktop log");

    auto r = cpr::Post(cpr::Url{fx.url("/api/feedback/desktop")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{json{{"feedback_text", "upload fails"}}.dump()});
    ASSERT_EQ(r.status_code, 502) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["error"], "UPLOAD_FAILED");
    ASSERT_TRUE(body.contains("package_path"));
    const auto retained = path_from_utf8(body["package_path"].get<std::string>());
    EXPECT_TRUE(std::filesystem::is_regular_file(retained));
}

// 场景:GET /api/update/status 只检查 manifest,返回有新版状态。
TEST(WebServerHttp, GetUpdateStatusReportsAvailableVersion) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
        s.Get("/acecode.zip", [](const httplib::Request&, httplib::Response& res) {
            res.status = 500;
        });
    });
    WebServerFixture fx;
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.timeout_ms = 3000;

    auto r = cpr::Get(cpr::Url{fx.url("/api/update/status")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["status"], "available");
    EXPECT_EQ(j["update_available"], true);
    EXPECT_EQ(j["latest_version"], "9.9.9");
    EXPECT_EQ(j["package_file"], "acecode.zip");
    ASSERT_TRUE(j["releases"].is_array());
    ASSERT_EQ(j["releases"].size(), 1u);
    EXPECT_EQ(j["releases"][0]["version"], "9.9.9");
    EXPECT_EQ(j["releases"][0]["published_at"], "2026-07-20T08:00:00Z");
    EXPECT_EQ(j["releases"][0]["notes"], "Desktop release tip.");
    EXPECT_FALSE(j["releases"][0].contains("packages"));
}

// 场景:更新服务器迟迟不回(用户网络慢),检查更新还没结束时用户切换会话。
// 触发:清单请求被挂住期间调用 GET /api/models(读配置前要独占配置锁)与默认模型接口。
// 期望:两个接口都在清单返回之前就答复;放行清单后检查更新照常得到「有新版」。
// 回归:检查更新拿着配置锁联网,切换会话要等到更新服务器答复(实测 0.7~4 秒),
//      表现为正文空白、输入框上的模型名还是上一个会话的。
// 阈值:3 秒是请求超时,只用来让回归时失败而不是永远卡住;正常是几毫秒。
TEST(WebServerHttp, SlowUpdateCheckDoesNotBlockConfigReaders) {
    std::mutex mu;
    std::condition_variable cv;
    bool requested = false;
    bool released = false;
    LocalUpdateServer update_server([&](httplib::Server& s) {
        s.Get("/aceupdate.json", [&](const httplib::Request&, httplib::Response& res) {
            std::unique_lock<std::mutex> lock(mu);
            requested = true;
            cv.notify_all();
            cv.wait_for(lock, 20s, [&] { return released; });
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
    });
    WebServerFixture fx;
    fx.cfg.upgrade.base_url = update_server.base_url();

    auto status = std::async(std::launch::async, [&] {
        return cpr::Get(cpr::Url{fx.url("/api/update/status")});
    });
    {
        std::unique_lock<std::mutex> lock(mu);
        EXPECT_TRUE(cv.wait_for(lock, 10s, [&] { return requested; }));
    }
    const auto models = cpr::Get(cpr::Url{fx.url("/api/models")}, cpr::Timeout{3000ms});
    const auto default_model =
        cpr::Get(cpr::Url{fx.url("/api/config/default-model")}, cpr::Timeout{3000ms});
    const bool still_checking = status.wait_for(0ms) != std::future_status::ready;
    {
        std::lock_guard<std::mutex> lock(mu);
        released = true;
    }
    cv.notify_all();
    const auto checked = status.get();

    EXPECT_EQ(models.status_code, 200) << models.error.message;
    EXPECT_EQ(default_model.status_code, 200) << default_model.error.message;
    EXPECT_TRUE(still_checking);
    ASSERT_EQ(checked.status_code, 200) << checked.text;
    EXPECT_EQ(json::parse(checked.text)["status"], "available");
}

// 场景:manifest 有更高版本但没有当前能力目标时,状态与启动接口不得误报已最新。
TEST(WebServerHttp, UpdateApisReportMissingCompatiblePackage) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9", "other-platform"),
                            "application/json");
        });
    });
    WebServerFixture fx;
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.timeout_ms = 3000;

    auto status_response = cpr::Get(cpr::Url{fx.url("/api/update/status")});
    ASSERT_EQ(status_response.status_code, 200) << status_response.text;
    const auto status = json::parse(status_response.text);
    EXPECT_EQ(status["status"], "no_compatible_package");
    EXPECT_EQ(status["update_available"], false);
    EXPECT_EQ(status["latest_version"], "9.9.9");
    EXPECT_EQ(status["target"], acecode::upgrade::current_target());
    EXPECT_NE(status["error"].get<std::string>().find(
                  "no compatible update package is published"),
              std::string::npos);

    auto start_response = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(start_response.status_code, 409) << start_response.text;
    const auto start = json::parse(start_response.text);
    EXPECT_EQ(start["error"], "NO_COMPATIBLE_PACKAGE");
    EXPECT_EQ(start["status"]["status"], "no_compatible_package");
    EXPECT_EQ(start["status"]["latest_version"], "9.9.9");
}

// 场景:清单服务器返回 GBK 正文(网关 / 代理的中文错误页「该页面无法访问」,不是 JSON)。
// 触发:GET /api/update/status 与 POST /api/update/start 都把清单解析错误
//      "invalid JSON: ..." 放进响应,nlohmann 的 parse_error 会原样回显出错位置的正文字节 0xB8。
// 期望:状态接口 200、启动接口 409 NO_UPDATE,两份响应都能被严格解析(json::parse 会校验
//      UTF-8),status 为 manifest_invalid,error 仍以 "invalid JSON: " 开头。
// 回归:修复前两个接口都返回 500
//      {"error":"INTERNAL_ERROR","message":"[json.exception.type_error.316] invalid UTF-8 byte
//      at index 144: 0xB8"} —— update_check_to_json(...).dump() 在严格模式下遇到 0xB8 抛异常。
TEST(WebServerHttp, UpdateApisStayValidJsonWhenManifestBodyIsGbk) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content("\xB8\xC3\xD2\xB3\xC3\xE6\xCE\xDE\xB7\xA8\xB7\xC3\xCE\xCA",
                            "text/html; charset=gbk");
        });
    });
    WebServerFixture fx;
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.timeout_ms = 3000;

    auto status_response = cpr::Get(cpr::Url{fx.url("/api/update/status")});
    ASSERT_EQ(status_response.status_code, 200) << status_response.text;
    const auto status = json::parse(status_response.text);
    EXPECT_EQ(status["status"], "manifest_invalid");
    EXPECT_EQ(status["error"].get<std::string>().rfind("invalid JSON: ", 0), 0u)
        << status_response.text;

    auto start_response = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(start_response.status_code, 409) << start_response.text;
    const auto start = json::parse(start_response.text);
    EXPECT_EQ(start["error"], "NO_UPDATE");
    EXPECT_EQ(start["status"]["status"], "manifest_invalid");
    EXPECT_EQ(start["message"].get<std::string>().rfind("invalid JSON: ", 0), 0u)
        << start_response.text;
}

// 场景:升级诊断日志目录建不出来(deps.logs_dir 被同名普通文件占住),清单本身正常。
// 触发:GET /api/update/status 构造 DiagnosticLog 时 create_directories 失败,
//      "cannot create log directory: " + ec.message() 经 check_for_update 进 log_error 字段。
// 期望:接口 200 且响应可严格解析;检查结果不受日志失败影响(status=available),
//      不返回 log_path,log_error 带 "cannot create log directory: " 前缀。
// 回归:中文 Windows 上 ec.message() 走 ANSI 代码页(GBK「当文件已存在时，无法创建该文件。」),
//      修复前 log_error 原样进 JSON,接口 500。英文系统上该文本是 ASCII,
//      这条用例只在中文 Windows 上能复现修复前的失败。
TEST(WebServerHttp, GetUpdateStatusStaysValidJsonWhenDiagnosticLogDirectoryFails) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
    });
    WebServerFixture fx;
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.timeout_ms = 3000;
    std::filesystem::remove_all(fx.logs_dir);
    std::ofstream(fx.logs_dir) << "blocks the upgrade log directory";

    auto r = cpr::Get(cpr::Url{fx.url("/api/update/status")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    const auto status = json::parse(r.text);
    EXPECT_EQ(status["status"], "available");
    EXPECT_FALSE(status.contains("log_path"));
    ASSERT_TRUE(status.contains("log_error")) << r.text;
    EXPECT_EQ(status["log_error"].get<std::string>().rfind(
                  "cannot create log directory: ", 0), 0u) << r.text;
}

// 场景:POST 创建可轮询 GUI 升级任务,成功后保留重启提示与 latest-job 状态。
TEST(WebServerHttp, PostUpdateStartPublishesSuccessfulGuiJob) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
    });
    std::atomic<int> calls{0};
    WebServerFixture fx(
        true,
        false,
        {},
        true,
        [&](const acecode::AppConfig&,
            acecode::upgrade::UpgradeProgressCallback publish,
            acecode::upgrade::UpgradeCancelCheck,
            std::string*) {
            calls.fetch_add(1);
            acecode::upgrade::UpgradeProgress downloading;
            downloading.phase = acecode::upgrade::UpgradePhase::Downloading;
            downloading.current_version = "0.0.0-test";
            downloading.target_version = "9.9.9";
            downloading.bytes_downloaded = 50;
            downloading.bytes_total = 100;
            publish(downloading);
            acecode::upgrade::UpgradeProgress installing = downloading;
            installing.phase = acecode::upgrade::UpgradePhase::Installing;
            publish(installing);
            acecode::upgrade::UpgradeProgress complete = installing;
            complete.phase = acecode::upgrade::UpgradePhase::Complete;
            complete.backup_dir = "C:/Temp/acecode-backup";
            publish(complete);
            return 0;
        });
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.timeout_ms = 3000;

    auto r = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(r.status_code, 202) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["started"], true);
    EXPECT_EQ(j["latest_version"], "9.9.9");
    ASSERT_TRUE(j.contains("job_id"));
    const std::string job_id = j["job_id"].get<std::string>();

    json status;
    for (int i = 0; i < 50; ++i) {
        auto poll = cpr::Get(cpr::Url{fx.url("/api/update/jobs/" + job_id)});
        ASSERT_EQ(poll.status_code, 200) << poll.text;
        status = json::parse(poll.text);
        if (status["state"] == "succeeded") break;
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_EQ(calls.load(), 1);
    EXPECT_EQ(status["state"], "succeeded");
    EXPECT_EQ(status["phase"], "complete");
    EXPECT_EQ(status["restart_required"], true);
    EXPECT_EQ(status["percent"], 50);
    EXPECT_EQ(status["backup_dir"], "C:/Temp/acecode-backup");

    auto latest = cpr::Get(cpr::Url{fx.url("/api/update/job")});
    ASSERT_EQ(latest.status_code, 200) << latest.text;
    EXPECT_EQ(json::parse(latest.text)["job_id"], job_id);

    // Even if the old daemon still reports its previous version, a completed
    // installation must never be downloaded/applied again before restart.
    auto repeated = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(repeated.status_code, 202) << repeated.text;
    const auto repeated_body = json::parse(repeated.text);
    EXPECT_EQ(repeated_body["job_id"], job_id);
    EXPECT_EQ(repeated_body["started"], false);
    EXPECT_EQ(repeated_body["state"], "succeeded");
    EXPECT_EQ(repeated_body["restart_required"], true);
    EXPECT_EQ(calls.load(), 1);
}

// 场景:9.9.9 已装好还没重启,清单里出现 9.9.10;安装 9.9.10 失败。
// 期望:更新的版本能启动新任务;失败后 latest-job 仍是装好的 9.9.9,清单拿不到时
//      POST 也返回它,不再重复安装。
TEST(WebServerHttp, PostUpdateStartInstallsNewerReleaseAndKeepsInstalledOne) {
    auto latest_version = std::make_shared<std::atomic<int>>(9);
    LocalUpdateServer update_server([latest_version](httplib::Server& s) {
        s.Get("/aceupdate.json", [latest_version](const httplib::Request&, httplib::Response& res) {
            const int patch = latest_version->load();
            if (patch == 0) {
                res.status = 500;
                return;
            }
            res.set_content(update_manifest_for("9.9." + std::to_string(patch)), "application/json");
        });
    });
    std::atomic<int> calls{0};
    WebServerFixture fx(
        true,
        false,
        {},
        true,
        [&](const acecode::AppConfig&,
            acecode::upgrade::UpgradeProgressCallback,
            acecode::upgrade::UpgradeCancelCheck,
            std::string*) { return calls.fetch_add(1) == 0 ? 0 : 1; });
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.timeout_ms = 3000;

    auto wait_for = [&](const std::string& job_id) {
        json status;
        for (int i = 0; i < 200; ++i) {
            status = json::parse(cpr::Get(cpr::Url{fx.url("/api/update/jobs/" + job_id)}).text);
            if (status["state"] == "succeeded" || status["state"] == "failed") break;
            std::this_thread::sleep_for(10ms);
        }
        return status;
    };

    auto first = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(first.status_code, 202) << first.text;
    const std::string installed_id = json::parse(first.text)["job_id"].get<std::string>();
    ASSERT_EQ(wait_for(installed_id)["state"], "succeeded");

    latest_version->store(10);
    auto second = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(second.status_code, 202) << second.text;
    const auto second_body = json::parse(second.text);
    EXPECT_EQ(second_body["started"], true);
    EXPECT_EQ(second_body["target_version"], "9.9.10");
    ASSERT_EQ(wait_for(second_body["job_id"].get<std::string>())["state"], "failed");

    auto latest = cpr::Get(cpr::Url{fx.url("/api/update/job")});
    ASSERT_EQ(latest.status_code, 200) << latest.text;
    EXPECT_EQ(json::parse(latest.text)["job_id"], installed_id);

    latest_version->store(0);
    auto offline = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(offline.status_code, 202) << offline.text;
    EXPECT_EQ(json::parse(offline.text)["job_id"], installed_id);
    EXPECT_EQ(json::parse(offline.text)["started"], false);
    EXPECT_EQ(calls.load(), 2);
}

// 场景:两个页面同时点更新,后端只允许第一个任务运行。
TEST(WebServerHttp, PostUpdateStartRejectsConcurrentGuiJob) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
    });
    struct Gate {
        std::mutex mu;
        std::condition_variable cv;
        bool started = false;
        bool release = false;
    };
    auto gate = std::make_shared<Gate>();
    WebServerFixture fx(
        true,
        false,
        {},
        true,
        [gate](const acecode::AppConfig&,
               acecode::upgrade::UpgradeProgressCallback publish,
               acecode::upgrade::UpgradeCancelCheck,
               std::string*) {
            acecode::upgrade::UpgradeProgress progress;
            progress.phase = acecode::upgrade::UpgradePhase::Downloading;
            progress.target_version = "9.9.9";
            publish(progress);
            std::unique_lock<std::mutex> lock(gate->mu);
            gate->started = true;
            gate->cv.notify_all();
            gate->cv.wait(lock, [&] { return gate->release; });
            return 0;
        });
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.timeout_ms = 3000;

    auto first = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(first.status_code, 202) << first.text;
    const auto first_body = json::parse(first.text);
    {
        std::unique_lock<std::mutex> lock(gate->mu);
        ASSERT_TRUE(gate->cv.wait_for(lock, 2s, [&] { return gate->started; }));
    }

    auto second = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(second.status_code, 409) << second.text;
    const auto second_body = json::parse(second.text);
    EXPECT_EQ(second_body["error"], "UPDATE_IN_PROGRESS");
    EXPECT_EQ(second_body["job"]["job_id"], first_body["job_id"]);

    {
        std::lock_guard<std::mutex> lock(gate->mu);
        gate->release = true;
    }
    gate->cv.notify_all();
    for (int i = 0; i < 50; ++i) {
        auto poll = cpr::Get(cpr::Url{fx.url(
            "/api/update/jobs/" + first_body["job_id"].get<std::string>())});
        ASSERT_EQ(poll.status_code, 200) << poll.text;
        if (json::parse(poll.text)["state"] == "succeeded") break;
        std::this_thread::sleep_for(10ms);
    }
}

// 场景:失败状态带错误且允许显式重试创建新 job id。
TEST(WebServerHttp, FailedUpdateJobCanBeRetried) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
    });
    auto attempts = std::make_shared<std::atomic<int>>(0);
    WebServerFixture fx(
        true,
        false,
        {},
        true,
        [attempts](const acecode::AppConfig&,
                   acecode::upgrade::UpgradeProgressCallback publish,
                   acecode::upgrade::UpgradeCancelCheck,
                   std::string* error) {
            const int attempt = attempts->fetch_add(1);
            acecode::upgrade::UpgradeProgress progress;
            progress.phase = attempt == 0
                ? acecode::upgrade::UpgradePhase::Verifying
                : acecode::upgrade::UpgradePhase::Complete;
            progress.target_version = "9.9.9";
            publish(progress);
            if (attempt == 0) {
                if (error) *error = "checksum mismatch";
                return 1;
            }
            return 0;
        });
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.timeout_ms = 3000;

    auto first = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(first.status_code, 202) << first.text;
    const std::string first_id = json::parse(first.text)["job_id"];
    json failed;
    for (int i = 0; i < 50; ++i) {
        auto poll = cpr::Get(cpr::Url{fx.url("/api/update/jobs/" + first_id)});
        ASSERT_EQ(poll.status_code, 200) << poll.text;
        failed = json::parse(poll.text);
        if (failed["state"] == "failed") break;
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_EQ(failed["state"], "failed");
    EXPECT_EQ(failed["phase"], "verifying");
    EXPECT_EQ(failed["restart_required"], false);
    EXPECT_NE(failed["error"].get<std::string>().find("checksum mismatch"), std::string::npos);
    ASSERT_TRUE(failed.contains("log_path"));
    const auto log_path = acecode::path_from_utf8(failed["log_path"].get<std::string>());
    EXPECT_EQ(log_path.parent_path(), fx.logs_dir);
    EXPECT_NE(failed["error"].get<std::string>().find(failed["log_path"].get<std::string>()), std::string::npos);
    std::ifstream log_input(log_path);
    const std::string diagnostics((std::istreambuf_iterator<char>(log_input)), std::istreambuf_iterator<char>());
    EXPECT_NE(diagnostics.find(first_id), std::string::npos);
    EXPECT_NE(diagnostics.find("checksum mismatch"), std::string::npos);
    EXPECT_NE(diagnostics.find("job_finished"), std::string::npos);

    auto retry = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(retry.status_code, 202) << retry.text;
    const auto retry_id = json::parse(retry.text)["job_id"].get<std::string>();
    EXPECT_NE(retry_id, first_id);
    json retried;
    for (int i = 0; i < 50; ++i) {
        const auto poll = cpr::Get(cpr::Url{fx.url("/api/update/jobs/" + retry_id)});
        retried = json::parse(poll.text);
        if (retried["state"] == "succeeded") break;
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_EQ(retried["state"], "succeeded");
    EXPECT_EQ(retried["log_path"], failed["log_path"]);
    EXPECT_NE(read_text(log_path).find(retry_id), std::string::npos);
}

// 场景:GUI 升级任务失败,错误文本里既有已是 UTF-8 的中文路径,又混进一段 GBK 的系统错误文本
//      (中文 Windows 上 MSVC 的 ec.message() 走 ANSI 代码页,漏网到 job.error 的就是这种串)。
// 触发:注入的 runner 返回 1,error = "failed to copy C:\Users\张三\...\acecode.exe: " +
//      GBK「拒绝访问。」;任务落到 failed 后依次请求 GET /api/update/jobs/<id>、
//      GET /api/update/job、POST /api/update/jobs/<id>/cancel(已失败的任务不能取消,409 也带 job)。
// 期望:三个接口分别 200 / 200 / 409,响应都能被 json::parse 严格解析;error 里的 UTF-8 中文路径
//      原样保留(出口兜底只替换非法字节,没有把整串按 GBK 重新解码),GBK 字节变成 U+FFFD。
// 回归:修复前这三个接口用默认严格 dump(),遇到 0xBE 抛 type_error.316,全部返回 500
//      INTERNAL_ERROR;失败的任务一直留在内存里,前端每次轮询都 500。
TEST(WebServerHttp, FailedUpdateJobWithGbkErrorStaysValidJson) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
    });
    const std::string utf8_path = "C:\\Users\\张三\\AppData\\Local\\ACECode\\acecode.exe";
    // 「拒绝访问。」的 GBK 编码,首字节 0xBE 在 UTF-8 里是孤立的续字节。
    const std::string gbk_os_text = "\xBE\xDC\xBE\xF8\xB7\xC3\xCE\xCA\xA1\xA3";
    WebServerFixture fx(
        true,
        false,
        {},
        true,
        [utf8_path, gbk_os_text](const acecode::AppConfig&,
                                 acecode::upgrade::UpgradeProgressCallback publish,
                                 acecode::upgrade::UpgradeCancelCheck,
                                 std::string* error) {
            acecode::upgrade::UpgradeProgress progress;
            progress.phase = acecode::upgrade::UpgradePhase::Installing;
            progress.target_version = "9.9.9";
            publish(progress);
            if (error) *error = "failed to copy " + utf8_path + ": " + gbk_os_text;
            return 1;
        });
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.timeout_ms = 3000;

    auto start = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(start.status_code, 202) << start.text;
    const std::string job_id = json::parse(start.text)["job_id"];
    json failed;
    for (int i = 0; i < 100; ++i) {
        auto poll = cpr::Get(cpr::Url{fx.url("/api/update/jobs/" + job_id)});
        ASSERT_EQ(poll.status_code, 200) << poll.text;
        failed = json::parse(poll.text);
        if (failed["state"] == "failed") break;
        std::this_thread::sleep_for(10ms);
    }
    ASSERT_EQ(failed["state"], "failed");
    const std::string error = failed["error"].get<std::string>();
    EXPECT_EQ(error.rfind("failed to copy " + utf8_path + ": ", 0), 0u) << error;
    EXPECT_NE(error.find("\xEF\xBF\xBD"), std::string::npos) << error;

    auto latest = cpr::Get(cpr::Url{fx.url("/api/update/job")});
    ASSERT_EQ(latest.status_code, 200) << latest.text;
    EXPECT_EQ(json::parse(latest.text)["error"], error);

    auto cancel = cpr::Post(cpr::Url{fx.url("/api/update/jobs/" + job_id + "/cancel")});
    ASSERT_EQ(cancel.status_code, 409) << cancel.text;
    const auto cancel_body = json::parse(cancel.text);
    EXPECT_EQ(cancel_body["error"], "UPDATE_NOT_CANCELLABLE");
    EXPECT_EQ(cancel_body["job"]["error"], error);
}

// 场景:升级 runner 抛出带 GBK 文本的异常(MSVC 的 filesystem_error / system_error 的 what()
//      走 ANSI 代码页,中文用户名路径与系统错误文本都会是 GBK)。
// 触发:注入的 runner 抛 std::runtime_error("cannot open C:\Users\" + GBK「张三」 +
//      "\AppData\Local\ACECode\acecode.exe"),任务线程在 catch 里把 what() 写进 job.error。
// 期望:GET /api/update/jobs/<id> 返回 200 且可严格解析;error 以
//      "cannot open C:\Users\" + ensure_utf8(GBK「张三」) + "\AppData\" 开头(中文 Windows 上就是
//      「张三」本身,其他代码页上是对应的合法字符),且不含 U+FFFD —— 异常文本在产生处转码,
//      而不是等出口兜底把用户名换成替换符。
// 回归:修复前任务线程原样保存 e.what(),轮询接口 500;只有出口兜底而不转码时接口虽然 200,
//      用户名却变成一串 U+FFFD,看不出是哪个路径出了错。
TEST(WebServerHttp, UpdateJobExceptionTextIsConvertedToUtf8) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
    });
    // 「张三」的 GBK 编码:四个字节在 UTF-8 里都非法,出口兜底会把它们全换成 U+FFFD。
    const std::string gbk_user = "\xD5\xC5\xC8\xFD";
    WebServerFixture fx(
        true,
        false,
        {},
        true,
        [gbk_user](const acecode::AppConfig&,
                   acecode::upgrade::UpgradeProgressCallback publish,
                   acecode::upgrade::UpgradeCancelCheck,
                   std::string*) -> int {
            acecode::upgrade::UpgradeProgress progress;
            progress.phase = acecode::upgrade::UpgradePhase::Installing;
            progress.target_version = "9.9.9";
            publish(progress);
            throw std::runtime_error("cannot open C:\\Users\\" + gbk_user +
                                     "\\AppData\\Local\\ACECode\\acecode.exe");
        });
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.timeout_ms = 3000;

    auto start = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(start.status_code, 202) << start.text;
    const std::string job_id = json::parse(start.text)["job_id"];
    json failed;
    for (int i = 0; i < 100; ++i) {
        auto poll = cpr::Get(cpr::Url{fx.url("/api/update/jobs/" + job_id)});
        ASSERT_EQ(poll.status_code, 200) << poll.text;
        failed = json::parse(poll.text);
        if (failed["state"] == "failed") break;
        std::this_thread::sleep_for(10ms);
    }
    ASSERT_EQ(failed["state"], "failed");
    const std::string error = failed["error"].get<std::string>();
    const std::string expected_prefix =
        "cannot open C:\\Users\\" + acecode::ensure_utf8(gbk_user) + "\\AppData\\";
    EXPECT_EQ(error.rfind(expected_prefix, 0), 0u) << error;
    EXPECT_EQ(error.find("\xEF\xBF\xBD"), std::string::npos) << error;
}

// 场景:GUI 升级任务失败,且升级诊断日志不可用(logs 目录被同名普通文件占住)。
// 触发:fixture 建好后把 fx.logs_dir 换成普通文件,/api/update/start 的 DiagnosticLog 建不出目录;
//      注入的 runner 按 run_upgrade_command 的方式报错 —— 它写进 err 的文本已经过一次
//      with_location,末行就是 "Upgrade diagnostics unavailable or incomplete: <原因>";
//      任务线程随后再对这段文本调用一次 with_location,写进 job.error。
// 期望:job 终态 failed;error 含原始失败原因,说明行恰好出现一次且原因与 log_error 一致;
//      没有 log_path(日志文件不存在,不能报给用户)。
// 回归:修复前任务线程无条件再追加一遍,界面显示的错误里这一行重复两次。
TEST(WebServerHttp, FailedUpdateJobReportsUnavailableDiagnosticsOnce) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
    });
    // fixture 构造前还不知道临时目录,runner 经 shared_ptr 拿到被占住的日志目录。
    auto blocked_logs_dir = std::make_shared<std::filesystem::path>();
    WebServerFixture fx(
        true,
        false,
        {},
        true,
        [blocked_logs_dir](const acecode::AppConfig&,
                           acecode::upgrade::UpgradeProgressCallback publish,
                           acecode::upgrade::UpgradeCancelCheck,
                           std::string* error) {
            acecode::upgrade::UpgradeProgress progress;
            progress.phase = acecode::upgrade::UpgradePhase::Downloading;
            progress.target_version = "9.9.9";
            publish(progress);
            // 同一个被占住的目录得到同样的失败原因,与 run_upgrade_command 写进 err 的文本一致。
            acecode::upgrade::DiagnosticLog runner_log("upgrade", *blocked_logs_dir);
            if (error) *error = runner_log.with_location("acecode upgrade: download failed");
            return 1;
        });
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.timeout_ms = 3000;
    std::filesystem::remove_all(fx.logs_dir);
    write_text(fx.logs_dir, "blocks the upgrade log directory");
    *blocked_logs_dir = fx.logs_dir;

    auto start = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(start.status_code, 202) << start.text;
    const auto started = json::parse(start.text);
    EXPECT_FALSE(started.contains("log_path")) << start.text;
    EXPECT_TRUE(started.contains("log_error")) << start.text;
    const auto job_id = started["job_id"].get<std::string>();

    json failed;
    std::string failed_text;
    for (int i = 0; i < 200; ++i) {
        auto poll = cpr::Get(cpr::Url{fx.url("/api/update/jobs/" + job_id)});
        ASSERT_EQ(poll.status_code, 200) << poll.text;
        failed_text = poll.text;
        failed = json::parse(poll.text);
        if (failed["state"] == "failed") break;
        std::this_thread::sleep_for(10ms);
    }
    ASSERT_EQ(failed["state"], "failed") << failed_text;
    EXPECT_FALSE(failed.contains("log_path")) << failed_text;
    ASSERT_TRUE(failed.contains("log_error")) << failed_text;
    const auto message = failed["error"].get<std::string>();
    const std::string marker = "Upgrade diagnostics unavailable or incomplete: ";
    EXPECT_NE(message.find("acecode upgrade: download failed"), std::string::npos) << message;
    EXPECT_NE(message.find(marker + failed["log_error"].get<std::string>()), std::string::npos)
        << message;
    size_t occurrences = 0;
    for (auto pos = message.find(marker); pos != std::string::npos;
         pos = message.find(marker, pos + marker.size())) {
        ++occurrences;
    }
    EXPECT_EQ(occurrences, 1U) << message;
}

TEST(WebServerHttp, ComputerUseSettingsPersistAndRevokeToolsLive) {
    struct RevokeComputerUse {
        ~RevokeComputerUse() { acecode::computer_use::set_enabled(false); }
    } revoke;
    acecode::computer_use::set_enabled(false);
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/computer-use")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto initial = cpr::Get(url);
    ASSERT_EQ(initial.status_code, 200);
    const auto snapshot = json::parse(initial.text);
    EXPECT_FALSE(snapshot["enabled"].get<bool>());
    EXPECT_FALSE(fx.tools.has_tool("computer_list_windows"));
    ASSERT_TRUE(snapshot["availability"].is_object());
    EXPECT_EQ(snapshot["availability"]["supported"], snapshot["supported"]);
    EXPECT_TRUE(snapshot["availability"]["ready"].is_boolean());
    EXPECT_EQ(initial.header.at("Cache-Control"), "no-store");
    const std::string origin = "http://127.0.0.1:" + std::to_string(fx.port + 1);
    EXPECT_EQ(cpr::Get(url, cpr::Header{{"Origin", origin}}).status_code, 401);
    EXPECT_EQ(cpr::Put(url, cpr::Header{{"Origin", origin}},
        cpr::Body{R"({"enabled":true})"}).status_code, 401);
    EXPECT_FALSE(fx.cfg.computer_use.enabled);
    EXPECT_EQ(cpr::Get(url, cpr::Header{{"Origin", origin},
        {"X-ACECode-Token", "smoke-token"}}).status_code, 200);

    EXPECT_EQ(snapshot["pointer_style"], "ace");
    EXPECT_EQ(snapshot["pointer_color"], "#2563eb");
    const auto styled = cpr::Put(url, headers, cpr::Body{R"({"pointer_style":"plain"})"});
    ASSERT_EQ(styled.status_code, 200) << styled.text;
    EXPECT_EQ(json::parse(styled.text)["pointer_style"], "plain");
    EXPECT_FALSE(fx.cfg.computer_use.enabled);
    EXPECT_FALSE(fx.tools.has_tool("computer_click"));
    const auto recolored = cpr::Put(url, headers, cpr::Body{R"({"pointer_color":"#AbCdEF"})"});
    ASSERT_EQ(recolored.status_code, 200) << recolored.text;
    EXPECT_EQ(json::parse(recolored.text)["pointer_style"], "plain");
    EXPECT_EQ(json::parse(recolored.text)["pointer_color"], "#abcdef");
    EXPECT_FALSE(json::parse(recolored.text)["enabled"].get<bool>());
    const auto configured = acecode::load_config_from_path((fx.tmp_dir / "config.json").string(), false);
    EXPECT_FALSE(configured.computer_use.enabled);
    EXPECT_EQ(configured.computer_use.pointer_style, "plain");
    EXPECT_EQ(configured.computer_use.pointer_color, "#abcdef");

    const auto enabled = cpr::Put(url, headers, cpr::Body{R"({"enabled":true})"});
    if (acecode::computer_use::supported()) {
        ASSERT_EQ(enabled.status_code, 200) << enabled.text;
        EXPECT_TRUE(snapshot["supported"].get<bool>());
        EXPECT_TRUE(fx.cfg.computer_use.enabled);
        EXPECT_TRUE(acecode::computer_use::enabled());
        EXPECT_TRUE(fx.tools.has_tool("computer_list_windows"));
        EXPECT_TRUE(fx.tools.has_tool("computer_click"));
        auto disk = acecode::load_config_from_path((fx.tmp_dir / "config.json").string(), false);
        EXPECT_TRUE(disk.computer_use.enabled);
        disk.ui.locale = "en-US";
        acecode::save_config(disk, (fx.tmp_dir / "config.json").string());
        const auto disabled = cpr::Put(url, headers, cpr::Body{R"({"enabled":false})"});
        ASSERT_EQ(disabled.status_code, 200) << disabled.text;
        EXPECT_FALSE(fx.cfg.computer_use.enabled);
        EXPECT_FALSE(acecode::computer_use::enabled());
        EXPECT_FALSE(fx.tools.has_tool("computer_list_windows"));
        EXPECT_FALSE(fx.tools.has_tool("computer_click"));
        disk = acecode::load_config_from_path((fx.tmp_dir / "config.json").string(), false);
        EXPECT_FALSE(disk.computer_use.enabled);
        EXPECT_EQ(disk.ui.locale, "en-US");
        EXPECT_EQ(disk.computer_use.pointer_style, "plain");
        EXPECT_EQ(disk.computer_use.pointer_color, "#abcdef");
    } else {
        EXPECT_EQ(enabled.status_code, 400);
        EXPECT_EQ(json::parse(enabled.text)["error"], "COMPUTER_USE_PLATFORM_UNSUPPORTED");
        EXPECT_FALSE(snapshot["supported"].get<bool>());
        EXPECT_FALSE(fx.cfg.computer_use.enabled);
        EXPECT_FALSE(fx.tools.has_tool("computer_click"));
        EXPECT_EQ(cpr::Put(url, headers, cpr::Body{R"({"enabled":false})"}).status_code, 200);
    }
}

TEST(WebServerHttp, ComputerUseRejectsInvalidAndFailedWritesWithoutEnablingTools) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/computer-use")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    for (const auto* patch : {"{", "[]", R"({"enabled":"yes"})",
        R"({"enabled":1})", R"({"enabled":false,"supported":true})",
        R"({"pointer_style":"invalid"})", R"({"pointer_color":"red"})"}) {
        EXPECT_EQ(cpr::Put(url, headers, cpr::Body{patch}).status_code, 400);
        EXPECT_FALSE(fx.cfg.computer_use.enabled);
        EXPECT_FALSE(fx.tools.has_tool("computer_click"));
    }
    std::filesystem::create_directory(fx.tmp_dir / "config.json");
    EXPECT_EQ(cpr::Put(url, headers, cpr::Body{R"({"enabled":false})"}).status_code, 500);
    EXPECT_EQ(cpr::Put(url, headers, cpr::Body{R"({"pointer_style":"plain","pointer_color":"#abcdef"})"}).status_code, 500);
    EXPECT_EQ(fx.cfg.computer_use.pointer_style, "ace");
    EXPECT_EQ(fx.cfg.computer_use.pointer_color, "#2563eb");
    EXPECT_FALSE(fx.cfg.computer_use.enabled);
    EXPECT_FALSE(fx.tools.has_tool("computer_click"));
}

TEST(WebServerHttp, ComputerUsePermissionRequestsRequireAuthenticationAndOneKnownPermission) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/computer-use/permissions")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const std::string origin = "http://127.0.0.1:" + std::to_string(fx.port + 1);
    // This valid permission name must be rejected before reaching the native
    // permission prompt. Automated tests never request real TCC authorization.
    EXPECT_EQ(cpr::Post(url, cpr::Header{{"Origin", origin}},
        cpr::Body{R"({"permission":"accessibility"})"}).status_code, 401);
    for (const auto* body : {"{", "[]", "{}", R"({"permission":true})",
        R"({"permission":"camera"})", R"({"permission":"accessibility","enabled":true})"}) {
        const auto response = cpr::Post(url, headers, cpr::Body{body});
        EXPECT_EQ(response.status_code, 400) << body;
        EXPECT_EQ(json::parse(response.text)["error"], "COMPUTER_USE_INVALID_PERMISSION");
    }
    EXPECT_FALSE(fx.cfg.computer_use.enabled);
    EXPECT_FALSE(fx.tools.has_tool("computer_click"));
}

TEST(WebServerHttp, HomeIntentPromptsUseSummaryThenLastModelAndRetainFailedRefresh) {
    std::mutex request_mutex;
    std::vector<json> requests;
    std::atomic<bool> invalid{false};
    std::atomic<bool> reject_summary{false};
    LocalUpdateServer upstream([&](httplib::Server& server) {
        server.Post("/v1/chat/completions", [&](const httplib::Request& request, httplib::Response& response) {
            const auto body = json::parse(request.body);
            {
                std::lock_guard<std::mutex> lock(request_mutex);
                requests.push_back(body);
            }
            if (reject_summary.load() && body.value("model", "") == "intent-summary") {
                response.status = 400;
                response.set_content(R"({"error":{"message":"model unavailable"}})", "application/json");
                return;
            }
            const std::string content = invalid.load() ? "invalid" : json{
                {"suggestions", json::array({{{"category", "execution"}, {"title", "Finish tests"},
                    {"description", "Check the remaining cases"}, {"prompt", "Finish the remaining tests."},
                    {"source_index", 0}, {"workspace", {{"cwd", "invented"}}}}})}
            }.dump();
            response.set_content(json{{"choices", json::array({
                {{"message", {{"role", "assistant"}, {"content", content}}}, {"finish_reason", "stop"}}
            })}}.dump(), "application/json");
        });
    });
    WebServerFixture fx;
    ScopedHomeOverride isolated_home(fx.tmp_dir / "home");
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        fx.cfg.saved_models.clear();
        fx.cfg.default_model_name = "intent-last";
        for (const auto* name : {"intent-summary", "intent-last"}) {
            acecode::ModelProfile profile;
            profile.name = name; profile.provider = "openai"; profile.model = name;
            profile.base_url = upstream.base_url() + "v1"; profile.api_key = "local-test-key";
            fx.cfg.saved_models.push_back(profile);
        }
        fx.cfg.summary_generation.model_name = "intent-summary";
        fx.cfg.summary_generation.enabled = false;
    }
    const auto project = fx.projects_dir / "intent_scope";
    std::filesystem::create_directories(project);
    for (int index = 0; index < 7; ++index) {
        acecode::SessionMeta meta;
        meta.id = "intent_" + std::to_string(index); meta.cwd = fx.cwd;
        meta.last_user_message_at = "2026-10-24T10:0" + std::to_string(index) + ":00Z";
        meta.updated_at = meta.last_user_message_at; meta.created_at = meta.last_user_message_at;
        meta.model_preset = "intent-last"; meta.model_activated_at_ms = index + 1;
        meta.archived = index == 6;
        ASSERT_TRUE(acecode::SessionStorage::write_meta(acecode::SessionStorage::meta_path(project.string(), meta.id), meta));
        acecode::ChatMessage message; message.role = "user"; message.content = "Visible input " + std::to_string(index);
        message.timestamp = meta.last_user_message_at;
        ASSERT_TRUE(acecode::SessionStorage::append_message(acecode::SessionStorage::session_path(project.string(), meta.id), message));
    }
    const auto url = cpr::Url{fx.url("/api/home/intent-prompts")};
    const cpr::Header denied{{"Origin", "http://localhost:5173"}};
    EXPECT_EQ(cpr::Get(url, denied).status_code, 401);
    EXPECT_EQ(cpr::Post(url, denied, cpr::Body{"{}"}).status_code, 401);
    EXPECT_EQ(cpr::Post(url, cpr::Body{R"({"force":"yes"})"}).status_code, 400);
    EXPECT_EQ(cpr::Get(url).header.at("Cache-Control"), "no-store");
    const auto first = cpr::Post(url, cpr::Body{"{}"}, cpr::Timeout{10000});
    ASSERT_EQ(first.status_code, 200) << first.text;
    const auto generated = json::parse(first.text);
    EXPECT_EQ(generated["error"], "") << first.text;
    ASSERT_EQ(generated["suggestions"].size(), 1u) << first.text;
    EXPECT_EQ(generated["model"], "intent-summary");
    EXPECT_EQ(generated["generated"], true);
    EXPECT_EQ(generated["suggestions"][0]["source_session_id"], "intent_5");
    EXPECT_EQ(generated["suggestions"][0]["workspace"]["hash"], "intent_scope");
    EXPECT_EQ(generated["suggestions"][0]["workspace"]["cwd"], fx.cwd);
    {
        std::lock_guard<std::mutex> lock(request_mutex);
        ASSERT_EQ(requests.size(), 1u);
        EXPECT_EQ(requests[0]["model"], "intent-summary");
        EXPECT_TRUE(!requests[0].contains("tools") || requests[0]["tools"].empty());
        const auto sources = json::parse(requests[0]["messages"][1]["content"].get<std::string>());
        ASSERT_EQ(sources.size(), 5u);
        EXPECT_EQ(sources[0]["session_id"], "intent_5");
        EXPECT_EQ(sources[4]["session_id"], "intent_1");
    }
    ASSERT_EQ(cpr::Post(url, cpr::Body{"{}"}).status_code, 200);
    { std::lock_guard<std::mutex> lock(request_mutex); EXPECT_EQ(requests.size(), 1u); }
    auto successful_chat = acecode::create_auto_title_provider(fx.cfg.saved_models.back(), fx.cfg);
    ASSERT_TRUE(successful_chat);
    successful_chat->record_successful_chat();
    reject_summary.store(true);
    const auto recovered = cpr::Post(url, cpr::Body{R"({"force":true})"}, cpr::Timeout{10000});
    ASSERT_EQ(recovered.status_code, 200) << recovered.text;
    EXPECT_EQ(json::parse(recovered.text)["model"], "intent-last");
    EXPECT_EQ(json::parse(recovered.text)["error"], "");
    reject_summary.store(false);
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        fx.cfg.summary_generation.model_name.clear();
    }
    const auto fallback = cpr::Post(url, cpr::Body{R"({"force":true})"}, cpr::Timeout{10000});
    ASSERT_EQ(fallback.status_code, 200) << fallback.text;
    EXPECT_EQ(json::parse(fallback.text)["model"], "intent-last");
    invalid.store(true);
    const auto failed = cpr::Post(url, cpr::Body{R"({"force":true})"}, cpr::Timeout{10000});
    ASSERT_EQ(failed.status_code, 200);
    EXPECT_EQ(json::parse(failed.text)["error"], "INVALID_RESPONSE");
    EXPECT_EQ(json::parse(failed.text)["suggestions"], generated["suggestions"]);
    EXPECT_TRUE(fx.registry->list_active().empty());
}

TEST(WebServerHttp, HomeIntentPromptsGeneratedStateResetsOnlyForNewConversationContent) {
    WebServerFixture fx;
    ScopedHomeOverride isolated_home(fx.tmp_dir / "home");
    acecode::SessionManager conversation;
    conversation.start_session(fx.cwd, "test", "test");
    acecode::ChatMessage user; user.role = "user"; user.content = "Review the pending work";
    user.timestamp = acecode::SessionStorage::now_iso8601();
    ASSERT_TRUE(conversation.try_on_message(user));
    // The HTTP fixture uses a separate projects root from SessionManager.
    // Seed its source while real appends below exercise the shared activity gate.
    const auto source_dir = fx.projects_dir / "intent_activity";
    std::filesystem::create_directories(source_dir);
    const auto meta = conversation.load_session_meta(conversation.current_session_id());
    ASSERT_TRUE(acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(source_dir.string(), meta.id), meta));
    ASSERT_TRUE(acecode::SessionStorage::append_message(
        acecode::SessionStorage::session_path(source_dir.string(), meta.id), user));
    acecode::ChatMessage reply; reply.role = "assistant"; reply.content = "Here is the next step";
    std::atomic<int> calls{0};
    std::atomic<bool> reply_during_generation{false};
    LocalUpdateServer upstream([&](httplib::Server& server) {
        server.Post("/v1/chat/completions", [&](const httplib::Request&, httplib::Response& response) {
            ++calls;
            if (reply_during_generation.load()) conversation.on_message(reply);
            response.set_content(json{{"choices", json::array({
                {{"message", {{"role", "assistant"}, {"content", R"({"suggestions":[]})"}}},
                 {"finish_reason", "stop"}}
            })}}.dump(), "application/json");
        });
    });
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        acecode::ModelProfile profile;
        profile.name = "intent-activity"; profile.provider = "openai"; profile.model = profile.name;
        profile.base_url = upstream.base_url() + "v1"; profile.api_key = "local-test-key";
        fx.cfg.saved_models.push_back(profile);
        fx.cfg.summary_generation.model_name = profile.name;
    }
    const auto url = cpr::Url{fx.url("/api/home/intent-prompts")};
    const auto refresh = [&](bool force) {
        const auto response = cpr::Post(url, cpr::Body{json{{"force", force}}.dump()}, cpr::Timeout{10000});
        EXPECT_EQ(response.status_code, 200) << response.text;
        return json::parse(response.text);
    };
    const auto generated = refresh(false);
    EXPECT_EQ(generated["error"], "");
    EXPECT_EQ(generated["generated"], true);
    EXPECT_EQ(calls.load(), 1);
    conversation.set_session_title("renamed");
    conversation.resume_session(conversation.current_session_id());
    EXPECT_EQ(json::parse(cpr::Get(url).text)["generated"], true);
    EXPECT_EQ(refresh(false)["generated"], true);
    EXPECT_EQ(calls.load(), 1);
    ASSERT_TRUE(conversation.try_on_message(reply));
    EXPECT_EQ(json::parse(cpr::Get(url).text)["generated"], false);
    EXPECT_EQ(refresh(false)["generated"], false); // Still within the cooldown.
    EXPECT_EQ(calls.load(), 1);
    EXPECT_EQ(refresh(true)["generated"], true);
    ASSERT_TRUE(conversation.try_on_message(user));
    EXPECT_EQ(json::parse(cpr::Get(url).text)["generated"], false);
    reply_during_generation.store(true);
    EXPECT_EQ(refresh(true)["generated"], false); // Do not swallow an in-flight reply.
    EXPECT_EQ(calls.load(), 3);
}

// 场景:设置 > 常规 > 输入框 关掉「生成首页任务建议」;旧页面仍按定时器、或按 Ctrl+Y 请求刷新。
// 期望:开关经 PUT 落进配置(类型不对 400);关掉期间自动刷新和强制刷新都不调模型;重新打开后
// 进程里第一次请求照常立刻生成。
// 回归:原来这个功能没有开关,用户什么都不做也会因为它扣费。
TEST(WebServerHttp, HomeIntentPromptsSwitchStopsEveryModelCall) {
    WebServerFixture fx;
    ScopedHomeOverride isolated_home(fx.tmp_dir / "home");
    acecode::SessionManager conversation;
    conversation.start_session(fx.cwd, "test", "test");
    acecode::ChatMessage user; user.role = "user"; user.content = "Review the pending work";
    user.timestamp = acecode::SessionStorage::now_iso8601();
    ASSERT_TRUE(conversation.try_on_message(user));
    const auto source_dir = fx.projects_dir / "intent_switch";
    std::filesystem::create_directories(source_dir);
    const auto meta = conversation.load_session_meta(conversation.current_session_id());
    ASSERT_TRUE(acecode::SessionStorage::write_meta(
        acecode::SessionStorage::meta_path(source_dir.string(), meta.id), meta));
    ASSERT_TRUE(acecode::SessionStorage::append_message(
        acecode::SessionStorage::session_path(source_dir.string(), meta.id), user));
    std::atomic<int> calls{0};
    LocalUpdateServer upstream([&](httplib::Server& server) {
        server.Post("/v1/chat/completions", [&](const httplib::Request&, httplib::Response& response) {
            ++calls;
            response.set_content(json{{"choices", json::array({
                {{"message", {{"role", "assistant"}, {"content", R"({"suggestions":[]})"}}},
                 {"finish_reason", "stop"}}
            })}}.dump(), "application/json");
        });
    });
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        acecode::ModelProfile profile;
        profile.name = "intent-switch"; profile.provider = "openai"; profile.model = profile.name;
        profile.base_url = upstream.base_url() + "v1"; profile.api_key = "local-test-key";
        fx.cfg.saved_models.push_back(profile);
        fx.cfg.summary_generation.model_name = profile.name;
    }
    const auto prefs = cpr::Url{fx.url("/api/config/ui-preferences")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    EXPECT_EQ(json::parse(cpr::Get(prefs).text)["home_intent_prompts"], true);
    EXPECT_EQ(cpr::Put(prefs, headers, cpr::Body{R"({"home_intent_prompts":"off"})"}).status_code, 400);
    const auto off = cpr::Put(prefs, headers, cpr::Body{R"({"home_intent_prompts":false})"});
    ASSERT_EQ(off.status_code, 200) << off.text;
    EXPECT_EQ(json::parse(off.text)["home_intent_prompts"], false);
    EXPECT_FALSE(fx.cfg.web_ui.home_intent_prompts);
    const auto url = cpr::Url{fx.url("/api/home/intent-prompts")};
    for (const char* body : {R"({})", R"({"force":true})"}) {
        const auto response = cpr::Post(url, cpr::Body{body}, cpr::Timeout{10000});
        ASSERT_EQ(response.status_code, 200) << response.text;
        EXPECT_EQ(json::parse(response.text)["refreshing"], false) << body;
    }
    EXPECT_EQ(calls.load(), 0);
    ASSERT_EQ(cpr::Put(prefs, headers, cpr::Body{R"({"home_intent_prompts":true})"}).status_code, 200);
    const auto on = cpr::Post(url, cpr::Body{"{}"}, cpr::Timeout{10000});
    ASSERT_EQ(on.status_code, 200) << on.text;
    EXPECT_EQ(json::parse(on.text)["error"], "") << on.text;
    EXPECT_EQ(calls.load(), 1);
}

// 场景:登录了 ACECode 账号,本地还留着一个手动填写、能正常用的模型;先是账号里没有 luna,
// 再是有 luna 但这次请求失败(测试里没有登录凭据),最后用户指定了摘要模型。
// 期望:前两种情况都只报错、保留原来的卡片,一次都不落到手动填写的模型上;指定摘要模型后才用它。
// 回归:首页建议认不出账号模型,落到用户手动填写的大模型,每半小时扣一次那把密钥的钱。
TEST(WebServerHttp, HomeIntentPromptsForAnAccountNeverBillAnotherModel) {
    std::atomic<int> calls{0};
    LocalUpdateServer upstream([&](httplib::Server& server) {
        server.Post("/v1/chat/completions", [&](const httplib::Request&, httplib::Response& response) {
            ++calls;
            response.set_content(json{{"choices", json::array({
                {{"message", {{"role", "assistant"}, {"content", R"({"suggestions":[]})"}}}, {"finish_reason", "stop"}}
            })}}.dump(), "application/json");
        });
    });
    WebServerFixture fx;
    ScopedHomeOverride isolated_home(fx.tmp_dir / "home");
    const auto account = [](const char* model) {
        auto catalog = std::make_shared<acecode::DesktopCatalog>();
        acecode::ModelProfile profile;
        profile.name = std::string("(acecode:7) ") + model; profile.provider = "openai"; profile.model = model;
        profile.api_protocol = "responses"; profile.base_url = acecode::DesktopCatalog::endpoint;
        catalog->profiles.push_back(profile);
        catalog->access_token = [](const std::string&) { return acecode::DesktopAccessToken{}; };
        return catalog;
    };
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        acecode::ModelProfile profile;
        profile.name = "hand-filled"; profile.provider = "openai"; profile.model = profile.name;
        profile.base_url = upstream.base_url() + "v1"; profile.api_key = "local-test-key";
        fx.cfg.saved_models = {profile};
        fx.cfg.default_model_name = profile.name;
        fx.cfg.desktop_catalog = account("aurora");
    }
    const auto project = fx.projects_dir / "account_scope";
    std::filesystem::create_directories(project);
    acecode::SessionMeta meta;
    meta.id = "account_session"; meta.cwd = fx.cwd; meta.model_preset = "hand-filled"; meta.model_activated_at_ms = 5;
    meta.last_user_message_at = meta.updated_at = meta.created_at = "2026-12-20T10:00:00Z";
    ASSERT_TRUE(acecode::SessionStorage::write_meta(acecode::SessionStorage::meta_path(project.string(), meta.id), meta));
    acecode::ChatMessage message; message.role = "user"; message.content = "Visible input";
    message.timestamp = meta.last_user_message_at;
    ASSERT_TRUE(acecode::SessionStorage::append_message(acecode::SessionStorage::session_path(project.string(), meta.id), message));
    const auto refresh = [&] {
        const auto response = cpr::Post(cpr::Url{fx.url("/api/home/intent-prompts")},
                                        cpr::Body{R"({"force":true})"}, cpr::Timeout{20000});
        EXPECT_EQ(response.status_code, 200) << response.text;
        return json::parse(response.text);
    };
    EXPECT_EQ(refresh()["error"], "MODEL_UNAVAILABLE");
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        fx.cfg.desktop_catalog = account("gpt-6-luna");
    }
    EXPECT_EQ(refresh()["error"], "GENERATION_FAILED");
    EXPECT_EQ(calls.load(), 0);
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        fx.cfg.summary_generation.model_name = "hand-filled";
    }
    const auto chosen = refresh();
    EXPECT_EQ(chosen["error"], "");
    EXPECT_EQ(chosen["model"], "hand-filled");
    EXPECT_EQ(calls.load(), 1);
}

// 场景：会话元数据是旧格式(没有 last_user_message_at)，最近一条用户消息只记在 JSONL 里。
// 期望：刷新接口经按需读取拿到活动时间，照常把这些会话按活动时间排序后发给模型。
// 回归：旧实现在请求里补算全部旧会话，真实数据(2.8 万个)在 60 秒内读不完，一直 TIMEOUT。
TEST(WebServerHttp, HomeIntentPromptsReadLegacyActivityFromTranscript) {
    std::mutex request_mutex;
    std::vector<json> requests;
    LocalUpdateServer upstream([&](httplib::Server& server) {
        server.Post("/v1/chat/completions", [&](const httplib::Request& request, httplib::Response& response) {
            {
                std::lock_guard<std::mutex> lock(request_mutex);
                requests.push_back(json::parse(request.body));
            }
            response.set_content(json{{"choices", json::array({
                {{"message", {{"role", "assistant"}, {"content", R"({"suggestions":[]})"}}}, {"finish_reason", "stop"}}
            })}}.dump(), "application/json");
        });
    });
    WebServerFixture fx;
    ScopedHomeOverride isolated_home(fx.tmp_dir / "home");
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        acecode::ModelProfile profile;
        profile.name = "intent-summary"; profile.provider = "openai"; profile.model = "intent-summary";
        profile.base_url = upstream.base_url() + "v1"; profile.api_key = "local-test-key";
        fx.cfg.saved_models.push_back(profile);
        fx.cfg.summary_generation.model_name = "intent-summary";
    }
    const auto project = fx.projects_dir / "legacy_scope";
    std::filesystem::create_directories(project);
    const std::vector<std::array<const char*, 3>> sessions = {
        {"legacy_old", "2026-09-01T00:05:00Z", "2026-09-01T00:00:00Z"},
        {"legacy_recent", "2026-10-24T10:30:00Z", "2026-10-24T10:20:00Z"},
    };
    for (const auto& [id, updated_at, user_at] : sessions) {
        acecode::SessionMeta meta;
        meta.id = id; meta.cwd = fx.cwd; meta.created_at = user_at; meta.updated_at = updated_at;
        ASSERT_TRUE(acecode::SessionStorage::write_meta(acecode::SessionStorage::meta_path(project.string(), meta.id), meta));
        acecode::ChatMessage message; message.role = "user"; message.content = std::string("Visible input ") + id;
        message.timestamp = user_at;
        ASSERT_TRUE(acecode::SessionStorage::append_message(acecode::SessionStorage::session_path(project.string(), meta.id), message));
    }
    const auto response = cpr::Post(cpr::Url{fx.url("/api/home/intent-prompts")}, cpr::Body{R"({"force":true})"},
                                    cpr::Timeout{10000});
    ASSERT_EQ(response.status_code, 200) << response.text;
    EXPECT_EQ(json::parse(response.text)["error"], "") << response.text;
    std::lock_guard<std::mutex> lock(request_mutex);
    ASSERT_EQ(requests.size(), 1u);
    const auto sources = json::parse(requests[0]["messages"][1]["content"].get<std::string>());
    ASSERT_EQ(sources.size(), 2u);
    EXPECT_EQ(sources[0]["session_id"], "legacy_recent");
    EXPECT_EQ(sources[1]["session_id"], "legacy_old");
}

TEST(WebServerHttp, SummaryGenerationSettingsPersistAndControlTitleModelLive) {
    std::atomic<bool> requested_summary_model{false};
    std::atomic<bool> requested_chinese_title{false};
    std::atomic<bool> requested_english_title{false};
    LocalUpdateServer summary_upstream([&](httplib::Server& server) {
        server.Post("/v1/chat/completions", [&](const httplib::Request& request, httplib::Response& response) {
            const auto body = json::parse(request.body);
            requested_summary_model = body.value("model", "") == "small-local";
            const auto prompt = body.at("messages").at(0).value("content", std::string{});
            requested_chinese_title = prompt.find("Simplified Chinese (zh-CN)") != std::string::npos;
            requested_english_title = prompt.find("English (en-US)") != std::string::npos;
            response.set_content(json{{"choices", json::array({
                {{"message", {{"role", "assistant"}, {"content", "Local summary title"}}},
                 {"finish_reason", "stop"}}
            })}}.dump(), "application/json");
        });
    });
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/summary-generation")};
    const auto locale_url = cpr::Url{fx.url("/api/config/ui-locale")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto initial = cpr::Get(url);
    ASSERT_EQ(initial.status_code, 200);
    EXPECT_FALSE(json::parse(initial.text)["enabled"].get<bool>());
    EXPECT_EQ(initial.header.at("Cache-Control"), "no-store");
    const auto added = cpr::Post(cpr::Url{fx.url("/api/models")}, headers,
        cpr::Body{json{{"name", "local-summary"}, {"provider", "openai"},
            {"model", "small-local"}, {"base_url", summary_upstream.base_url() + "v1"},
            {"api_key", "summary-test-secret"}}.dump()});
    ASSERT_EQ(added.status_code, 200) << added.text;
    auto put = cpr::Put(url, headers,
        cpr::Body{R"({"enabled":true,"model_name":"local-summary"})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    EXPECT_TRUE(json::parse(put.text)["configured"].get<bool>());
    EXPECT_EQ(put.text.find("summary-test-secret"), std::string::npos);
    EXPECT_TRUE(fx.cfg.summary_generation.enabled);
    const auto selected = acecode::resolve_auto_title_profile(fx.cfg, "fixture-copilot", fx.cwd);
    ASSERT_TRUE(selected);
    EXPECT_EQ(selected->model, "small-local");
    auto provider = acecode::create_auto_title_provider(*selected, fx.cfg);
    ASSERT_NE(provider, nullptr);
    ASSERT_EQ(cpr::Put(locale_url, headers, cpr::Body{R"({"locale":"zh-CN"})"}).status_code, 200);
    EXPECT_EQ(acecode::generate_auto_session_title(*provider, "你好", fx.cfg),
        "Local summary title");
    EXPECT_TRUE(requested_summary_model.load());
    EXPECT_TRUE(requested_chinese_title.load());
    EXPECT_FALSE(requested_english_title.load());

    ASSERT_EQ(cpr::Put(locale_url, headers, cpr::Body{R"({"locale":"en-US"})"}).status_code, 200);
    EXPECT_EQ(acecode::generate_auto_session_title(*provider, "你好", fx.cfg),
        "Local summary title");
    EXPECT_TRUE(requested_summary_model.load());
    EXPECT_FALSE(requested_chinese_title.load());
    EXPECT_TRUE(requested_english_title.load());

    const std::string origin = "http://127.0.0.1:" + std::to_string(fx.port + 1);
    EXPECT_EQ(cpr::Get(url, cpr::Header{{"Origin", origin}}).status_code, 401);
    EXPECT_EQ(cpr::Put(url, cpr::Header{{"Origin", origin}},
        cpr::Body{R"({"enabled":false})"}).status_code, 401);
    EXPECT_EQ(cpr::Get(url, cpr::Header{{"Origin", origin},
        {"X-ACECode-Token", "smoke-token"}}).status_code, 200);

    auto disk = acecode::load_config_from_path((fx.tmp_dir / "config.json").string(), false);
    EXPECT_TRUE(disk.summary_generation.enabled);
    EXPECT_EQ(disk.summary_generation.model_name, "local-summary");
    disk.ui.locale = "en-US";
    acecode::save_config(disk, (fx.tmp_dir / "config.json").string());
    put = cpr::Put(url, headers, cpr::Body{R"({"enabled":false})"});
    ASSERT_EQ(put.status_code, 200);
    disk = acecode::load_config_from_path((fx.tmp_dir / "config.json").string(), false);
    EXPECT_EQ(disk.ui.locale, "en-US");
    EXPECT_FALSE(disk.summary_generation.enabled);
    EXPECT_EQ(disk.summary_generation.model_name, "local-summary");
    EXPECT_EQ(acecode::resolve_auto_title_profile(fx.cfg, "fixture-copilot", fx.cwd)->name,
        "fixture-copilot");

    ASSERT_EQ(cpr::Put(url, headers, cpr::Body{R"({"enabled":true})"}).status_code, 200);
    ASSERT_EQ(cpr::Delete(cpr::Url{fx.url("/api/models/local-summary")}).status_code, 200);
    EXPECT_FALSE(json::parse(cpr::Get(url).text)["configured"].get<bool>());
    EXPECT_TRUE(acecode::resolve_auto_title_profile(fx.cfg, "fixture-copilot", fx.cwd));
    EXPECT_EQ(cpr::Put(url, headers, cpr::Body{R"({"enabled":false})"}).status_code, 200);
}

TEST(WebServerHttp, SummaryGenerationRejectsInvalidAndFailedWrites) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/summary-generation")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    for (const auto* patch : {"{", "[]", R"({"enabled":"yes"})",
        R"({"model_name":"gone"})"}) {
        EXPECT_EQ(cpr::Put(url, headers, cpr::Body{patch}).status_code, 400);
        EXPECT_FALSE(fx.cfg.summary_generation.enabled);
        EXPECT_TRUE(fx.cfg.summary_generation.model_name.empty());
    }
    std::filesystem::create_directory(fx.tmp_dir / "config.json");
    EXPECT_EQ(cpr::Put(url, headers,
        cpr::Body{R"({"enabled":true,"model_name":"fixture-copilot"})"}).status_code, 500);
    EXPECT_FALSE(fx.cfg.summary_generation.enabled);
}

TEST(WebServerHttp, SummaryGenerationFallsBackAndRemembersSuccessfulReplacement) {
    std::atomic<int> rejected{0};
    std::atomic<int> accepted{0};
    LocalUpdateServer upstream([&](httplib::Server& server) {
        server.Post("/v1/chat/completions", [&](const httplib::Request& request, httplib::Response& response) {
            if (json::parse(request.body).value("model", "") == "broken") {
                ++rejected;
                response.status = 400;
                response.set_content(R"({"error":{"message":"unknown model"}})", "application/json");
                return;
            }
            ++accepted;
            response.set_content(json{{"choices", json::array({
                {{"message", {{"role", "assistant"}, {"content", "Recovered title"}}}, {"finish_reason", "stop"}}
            })}}.dump(), "application/json");
        });
    });
    WebServerFixture fx;
    ScopedHomeOverride isolated_home(fx.tmp_dir / "home");
    acecode::AppConfig cfg;
    for (const auto* name : {"broken", "backup"}) {
        acecode::ModelProfile profile;
        profile.name = name; profile.provider = "openai"; profile.model = name;
        profile.base_url = upstream.base_url() + "v1"; profile.api_key = "local-test-key";
        cfg.saved_models.push_back(profile);
    }
    cfg.summary_generation = {true, "broken"};
    auto chat = acecode::create_auto_title_provider(cfg.saved_models[1], cfg);
    ASSERT_TRUE(chat);
    // Exercise the observer installed with the immutable provider connection.
    chat->record_successful_chat();
    EXPECT_EQ(acecode::generate_auto_session_title_with_fallback(cfg.saved_models[0], "Fix tests", cfg), "Recovered title");
    EXPECT_EQ(rejected.load(), 1);
    EXPECT_EQ(accepted.load(), 1);
    EXPECT_EQ(acecode::generate_auto_session_title_with_fallback(cfg.saved_models[0], "Next task", cfg), "Recovered title");
    EXPECT_EQ(rejected.load(), 1);
    EXPECT_EQ(accepted.load(), 2);
    EXPECT_FALSE(acecode::generate_auto_session_title_with_fallback(
        cfg.saved_models[0], "Cancelled task", cfg, [] { return true; }));
    EXPECT_EQ(accepted.load(), 2);
    cfg.summary_generation.model_name.clear();
    EXPECT_EQ(acecode::resolve_auto_title_profile(cfg, "broken", "")->name, "backup");
}

TEST(WebServerHttp, ImageGenerationSettingsPersistSecretsAndRefreshToolsLive) {
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/image-generation")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto initial = cpr::Get(url);
    ASSERT_EQ(initial.status_code, 200);
    EXPECT_FALSE(json::parse(initial.text)["configured"].get<bool>());
    EXPECT_EQ(json::parse(initial.text)["base_url"], acecode::constants::ACEMODEL_API_BASE_URL);
    auto put = cpr::Put(url, headers, cpr::Body{json{
        {"base_url", "https://image.example.invalid/v1"}, {"api_key", "private-image-key"}
    }.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    EXPECT_TRUE(fx.tools.has_tool("image_generate"));
    EXPECT_TRUE(json::parse(put.text)["configured"].get<bool>());
    EXPECT_EQ(json::parse(put.text)["api_key"], "private-image-key");
    EXPECT_EQ(put.header.at("Cache-Control"), "no-store");
    EXPECT_EQ(fx.cfg.image_generation.api_key, "private-image-key");

    const auto saved = cpr::Get(url);
    ASSERT_EQ(saved.status_code, 200);
    EXPECT_EQ(json::parse(saved.text)["api_key"], "private-image-key");
    EXPECT_EQ(saved.header.at("Cache-Control"), "no-store");

    const std::string origin = "http://127.0.0.1:" + std::to_string(fx.port + 1);
    const auto unauthenticated = cpr::Get(url, cpr::Header{{"Origin", origin}});
    EXPECT_EQ(unauthenticated.status_code, 401);
    EXPECT_EQ(unauthenticated.text.find("private-image-key"), std::string::npos);
    const auto authenticated = cpr::Get(url, cpr::Header{
        {"Origin", origin}, {"X-ACECode-Token", "smoke-token"}});
    ASSERT_EQ(authenticated.status_code, 200);
    EXPECT_EQ(json::parse(authenticated.text)["api_key"], "private-image-key");

    // Another writer changes an unrelated setting before this partial save.
    auto disk = acecode::load_config_from_path((fx.tmp_dir / "config.json").string(), false);
    disk.ui.locale = "en-US";
    acecode::save_config(disk, (fx.tmp_dir / "config.json").string());
    put = cpr::Put(url, headers, cpr::Body{R"({"enabled":false})"});
    ASSERT_EQ(put.status_code, 200);
    EXPECT_FALSE(fx.tools.has_tool("image_generate"));
    EXPECT_TRUE(json::parse(put.text)["configured"].get<bool>());
    EXPECT_EQ(fx.cfg.image_generation.api_key, "private-image-key");
    disk = acecode::load_config_from_path((fx.tmp_dir / "config.json").string(), false);
    EXPECT_EQ(disk.ui.locale, "en-US");
    EXPECT_EQ(disk.image_generation.api_key, "private-image-key");

    put = cpr::Put(url, headers, cpr::Body{R"({"enabled":true,"api_key":"replacement-key"})"});
    ASSERT_EQ(put.status_code, 200);
    EXPECT_TRUE(fx.tools.has_tool("image_generate"));
    put = cpr::Put(url, headers, cpr::Body{R"({"api_key":""})"});
    ASSERT_EQ(put.status_code, 200);
    EXPECT_FALSE(fx.tools.has_tool("image_generate"));
    EXPECT_FALSE(json::parse(put.text)["has_api_key"].get<bool>());
}

TEST(WebServerHttp, ImageGenerationSettingsReuseAndRemoveSavedConnection) {
    std::atomic<int> calls{0};
    LocalUpdateServer upstream([&](httplib::Server& server) {
        server.Post("/v1/images/generations", [&](const httplib::Request& req, httplib::Response& response) {
            const auto expected = calls.fetch_add(1) == 0 ? "Bearer borrowed-key" : "Bearer rotated-key";
            EXPECT_EQ(req.get_header_value("Authorization"), expected);
            response.status = 503;
            response.set_content(R"({"error":"fixture unavailable"})", "application/json");
        });
    });
    WebServerFixture fx;
    const cpr::Header headers{{"Content-Type", "application/json"}};
    auto added = cpr::Post(cpr::Url{fx.url("/api/models")}, headers, cpr::Body{json{
        {"name", "image-gateway"}, {"provider", "openai"}, {"model", "chat-model"},
        {"base_url", upstream.base_url() + "v1"}, {"api_key", "borrowed-key"}
    }.dump()});
    ASSERT_EQ(added.status_code, 200) << added.text;
    auto put = cpr::Put(cpr::Url{fx.url("/api/config/image-generation")}, headers,
        cpr::Body{R"({"source":"saved_model","saved_model_name":"image-gateway"})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    EXPECT_TRUE(fx.tools.has_tool("image_generate"));
    EXPECT_EQ(put.text.find("borrowed-key"), std::string::npos);
    EXPECT_TRUE(fx.cfg.image_generation.api_key.empty());
    ASSERT_EQ(json::parse(put.text)["connections"].size(), 1u);
    EXPECT_FALSE(fx.tools.execute("image_generate", R"({"prompt":"test","quality":"standard"})").success);
    EXPECT_EQ(calls.load(), 1);
    const auto updated = cpr::Put(cpr::Url{fx.url("/api/models/image-gateway")}, headers,
        cpr::Body{json{{"name", "image-gateway"}, {"provider", "openai"}, {"model", "chat-model"},
                      {"base_url", upstream.base_url() + "v1"}, {"api_key", "rotated-key"}}.dump()});
    ASSERT_EQ(updated.status_code, 200) << updated.text;
    EXPECT_FALSE(fx.tools.execute("image_generate", R"({"prompt":"test","quality":"standard"})").success);
    EXPECT_EQ(calls.load(), 2);
    const auto removed = cpr::Delete(cpr::Url{fx.url("/api/models/image-gateway")});
    ASSERT_EQ(removed.status_code, 200) << removed.text;
    EXPECT_FALSE(fx.tools.has_tool("image_generate"));
    const auto after = cpr::Get(cpr::Url{fx.url("/api/config/image-generation")});
    EXPECT_FALSE(json::parse(after.text)["configured"].get<bool>());
}

TEST(WebServerHttp, ImageGenerationSettingsRejectInvalidAndFailedWrites) {
    WebServerFixture fx;
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto url = cpr::Url{fx.url("/api/config/image-generation")};
    auto invalid = cpr::Put(url, headers, cpr::Body{R"({"enabled":false,"timeout_ms":"bad"})"});
    EXPECT_EQ(invalid.status_code, 400);
    EXPECT_TRUE(fx.cfg.image_generation.enabled);
    invalid = cpr::Put(url, headers, cpr::Body{"{"});
    EXPECT_EQ(invalid.status_code, 400);
    std::filesystem::create_directory(fx.tmp_dir / "config.json");
    const auto failed = cpr::Put(url, headers, cpr::Body{R"({"enabled":false})"});
    EXPECT_EQ(failed.status_code, 500);
    EXPECT_TRUE(fx.cfg.image_generation.enabled);
}

TEST(WebServerHttp, ImageGenerationTestUsesDraftAndStandardWithoutSavingOrLeakingErrors) {
    std::atomic<int> calls{0};
    std::atomic<bool> fail{false};
    const std::string png = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+jD1sAAAAASUVORK5CYII=";
    LocalUpdateServer upstream([&](httplib::Server& server) {
        server.Post("/v1/images/generations", [&](const httplib::Request& req, httplib::Response& response) {
            ++calls;
            EXPECT_EQ(req.get_header_value("Authorization"), "Bearer draft-only-key");
            EXPECT_EQ(json::parse(req.body)["model"], "test-standard");
            if (fail.load()) {
                response.status = 429;
                response.set_content(R"({"error":{"message":"quota: draft-only-key"}})", "application/json");
            } else {
                response.set_content(json{{"data", json::array({{{"b64_json", png}, {"width", 1}, {"height", 1}}})}}.dump(), "application/json");
            }
        });
    });
    WebServerFixture fx;
    const auto url = cpr::Url{fx.url("/api/config/image-generation/test")};
    const cpr::Header headers{{"Content-Type", "application/json"}};
    json draft{{"enabled", false}, {"base_url", upstream.base_url() + "v1"},
               {"api_key", "draft-only-key"}, {"default_quality", "ultra"},
               {"models", {{"standard", "test-standard"}}}};
    auto response = cpr::Post(url, headers, cpr::Body{json{{"config", draft}}.dump()});
    EXPECT_EQ(response.status_code, 400);
    EXPECT_EQ(calls.load(), 0);
    response = cpr::Post(url, headers, cpr::Body{json{{"config", draft}, {"confirm_cost", true}}.dump()});
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto preview = json::parse(response.text);
    EXPECT_EQ(preview["image_data_url"], "data:image/png;base64," + png);
    EXPECT_EQ(preview["quality"], "standard");
    EXPECT_EQ(calls.load(), 1);
    EXPECT_TRUE(fx.cfg.image_generation.api_key.empty());
    EXPECT_FALSE(std::filesystem::exists(fx.tmp_dir / "config.json"));
    EXPECT_FALSE(fx.tools.has_tool("image_generate"));
    fail = true;
    response = cpr::Post(url, headers, cpr::Body{json{{"config", draft}, {"confirm_cost", true}}.dump()});
    EXPECT_EQ(response.status_code, 502);
    EXPECT_EQ(json::parse(response.text)["error"], "IMAGE_QUOTA_ERROR");
    EXPECT_EQ(response.text.find("draft-only-key"), std::string::npos);
    const auto get = cpr::Get(cpr::Url{fx.url("/api/config/image-generation")});
    EXPECT_EQ(get.status_code, 200);
    EXPECT_EQ(calls.load(), 2);
}

TEST(WebServerHttp, AutomaticUpdateConfigAndConsecutiveFailures) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
    });
    auto calls = std::make_shared<std::atomic<int>>(0);
    WebServerFixture fx(true, false, {}, true,
        [calls](const acecode::AppConfig&, acecode::upgrade::UpgradeProgressCallback,
                acecode::upgrade::UpgradeCancelCheck, std::string* error) {
            const int attempt = ++*calls;
            if (attempt <= 3) { *error = "simulated install failure"; return 1; }
            return 0;
        });
    fx.cfg.upgrade.base_url = update_server.base_url();
    auto start = [&]() {
        return cpr::Post(cpr::Url{fx.url("/api/update/start")},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{R"({"automatic":true})"});
    };
    EXPECT_FALSE(json::parse(cpr::Get(cpr::Url{fx.url("/api/config/upgrade")}).text)["auto_update"].get<bool>());
    auto disabled = start();
    ASSERT_EQ(disabled.status_code, 409);
    EXPECT_EQ(json::parse(disabled.text)["error"], "AUTO_UPDATE_DISABLED");
    EXPECT_EQ(calls->load(), 0);
    const auto enabled = cpr::Put(cpr::Url{fx.url("/api/config/upgrade")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"auto_update":true})"});
    ASSERT_EQ(enabled.status_code, 200) << enabled.text;
    EXPECT_EQ(json::parse(enabled.text)["base_url"], update_server.base_url());
    const auto invalid = cpr::Put(cpr::Url{fx.url("/api/config/upgrade")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"auto_update":"true"})"});
    EXPECT_EQ(invalid.status_code, 400);
    for (int attempt = 1; attempt <= 4; ++attempt) {
        const auto response = start();
        ASSERT_EQ(response.status_code, 202) << response.text;
        json job;
        for (int i = 0; i < 200; ++i) {
            job = json::parse(cpr::Get(cpr::Url{fx.url("/api/update/job")}).text);
            if (job["state"] == "failed" || job["state"] == "succeeded") break;
            std::this_thread::sleep_for(5ms);
        }
        EXPECT_EQ(job["automatic"], true);
        EXPECT_EQ(job["state"], attempt <= 3 ? "failed" : "succeeded");
        EXPECT_EQ(job["automatic_failures"], attempt <= 3 ? attempt : 0);
    }
    auto repeated = start();
    ASSERT_EQ(repeated.status_code, 202);
    EXPECT_EQ(json::parse(repeated.text)["started"], false);
    EXPECT_EQ(calls->load(), 4);
}

// 场景:用户在升级弹窗的版本更新记录里点「回滚到此版本」。
// 触发:清单里有最新版 999.0.0、2026-11-05 发布的 0.0.3、2026-10-30 发布的 0.0.2,
//      自动更新开着;依次请求回滚到 0.0.2、带 automatic 的回滚、回滚到 v0.0.3。
// 期望:/api/update/status 只给 0.0.3 标 rollback_available(0.0.2 早于 2026-11-01,
//      999.0.0 比当前版本新);0.0.2 返回 409 ROLLBACK_UNAVAILABLE 且自动更新保持开启;
//      automatic + rollback_version 是 400;回滚到 v0.0.3 先把自动更新关掉并落盘,
//      任务带 rollback=true、target_version 取清单原文 0.0.3,升级替身收到回滚目标 0.0.3。
TEST(WebServerHttp, PostUpdateStartRollsBackAndTurnsOffAutomaticUpdates) {
    const std::string package_target = acecode::upgrade::manifest_target_for_platform(
        acecode::upgrade::current_target());
    const std::string sha(64, 'a');
    const std::string manifest = R"({
      "schema_version": 1,
      "latest": "999.0.0",
      "releases": [
        {"version": "999.0.0", "published_at": "2026-11-20T08:00:00Z", "notes": "Newest.",
         "packages": [{"target": ")" + package_target + R"(", "file": "new.zip", "sha256": ")" + sha + R"("}]},
        {"version": "0.0.3", "published_at": "2026-11-05T08:00:00Z", "notes": "Eligible.",
         "packages": [{"target": ")" + package_target + R"(", "file": "old3.zip", "sha256": ")" + sha + R"(", "size": 123}]},
        {"version": "0.0.2", "published_at": "2026-10-30T08:00:00Z", "notes": "Too old.",
         "packages": [{"target": ")" + package_target + R"(", "file": "old2.zip", "sha256": ")" + sha + R"("}]}
      ]
    })";
    LocalUpdateServer update_server([manifest](httplib::Server& s) {
        s.Get("/aceupdate.json", [manifest](const httplib::Request&, httplib::Response& res) {
            res.set_content(manifest, "application/json");
        });
    });
    auto calls = std::make_shared<std::atomic<int>>(0);
    WebServerFixture fx(true, false, {}, true,
        [calls](const acecode::AppConfig&, acecode::upgrade::UpgradeProgressCallback,
                acecode::upgrade::UpgradeCancelCheck, std::string*) {
            ++*calls;
            return 0;
        });
    fx.cfg.upgrade.base_url = update_server.base_url();
    fx.cfg.upgrade.auto_update = true;
    auto start = [&](const std::string& body) {
        return cpr::Post(cpr::Url{fx.url("/api/update/start")},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{body});
    };

    const auto status_response = cpr::Get(cpr::Url{fx.url("/api/update/status")});
    ASSERT_EQ(status_response.status_code, 200) << status_response.text;
    std::map<std::string, bool> rollback_flags;
    const auto status_body = json::parse(status_response.text);
    for (const auto& release : status_body["releases"]) {
        rollback_flags[release["version"].get<std::string>()] =
            release["rollback_available"].get<bool>();
    }
    EXPECT_FALSE(rollback_flags["999.0.0"]);
    EXPECT_TRUE(rollback_flags["0.0.3"]);
    EXPECT_FALSE(rollback_flags["0.0.2"]);

    const auto too_old = start(R"({"rollback_version":"0.0.2"})");
    ASSERT_EQ(too_old.status_code, 409) << too_old.text;
    EXPECT_EQ(json::parse(too_old.text)["error"], "ROLLBACK_UNAVAILABLE");
    EXPECT_TRUE(fx.cfg.upgrade.auto_update);

    const auto automatic = start(R"({"rollback_version":"0.0.3","automatic":true})");
    EXPECT_EQ(automatic.status_code, 400) << automatic.text;
    // automatic 不是布尔值时也是 400,不能在校验前取值抛异常变成 500。
    const auto malformed = start(R"({"rollback_version":"0.0.3","automatic":"yes"})");
    EXPECT_EQ(malformed.status_code, 400) << malformed.text;
    EXPECT_EQ(calls->load(), 0);

    const auto rollback = start(R"({"rollback_version":"v0.0.3"})");
    ASSERT_EQ(rollback.status_code, 202) << rollback.text;
    const auto started = json::parse(rollback.text);
    EXPECT_EQ(started["rollback"], true);
    EXPECT_EQ(started["target_version"], "0.0.3");
    EXPECT_EQ(started["bytes_total"], 123);
    EXPECT_FALSE(fx.cfg.upgrade.auto_update);
    EXPECT_FALSE(json::parse(cpr::Get(cpr::Url{fx.url("/api/config/upgrade")}).text)
                     ["auto_update"].get<bool>());
    {
        std::ifstream ifs(fx.tmp_dir / "config.json");
        ASSERT_TRUE(ifs.is_open());
        const auto saved = json::parse(ifs);
        EXPECT_FALSE(saved.contains("upgrade") && saved["upgrade"].value("auto_update", false));
    }

    json job;
    for (int i = 0; i < 200; ++i) {
        job = json::parse(cpr::Get(cpr::Url{fx.url("/api/update/job")}).text);
        if (job["state"] == "succeeded" || job["state"] == "failed") break;
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_EQ(job["state"], "succeeded");
    EXPECT_EQ(job["rollback"], true);
    EXPECT_EQ(calls->load(), 1);
    std::lock_guard<std::mutex> lock(fx.update_rollback_targets->mu);
    EXPECT_EQ(fx.update_rollback_targets->versions,
              std::vector<std::string>{"0.0.3"});
}

TEST(WebServerHttp, UpdatePrecheckFailureIncludesReasonAndPersistentLog) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.status = 503;
        });
    });
    WebServerFixture fx;
    fx.cfg.upgrade.base_url = update_server.base_url();
    const auto response = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(response.status_code, 409);
    const auto body = json::parse(response.text);
    EXPECT_NE(body["message"].get<std::string>().find("HTTP 503"), std::string::npos);
    EXPECT_EQ(body["status"]["http_status"], 503);
    ASSERT_TRUE(body["log_path"].is_string());
    const auto path = acecode::path_from_utf8(body["log_path"].get<std::string>());
    EXPECT_EQ(path.parent_path(), fx.logs_dir);
    EXPECT_TRUE(std::filesystem::is_regular_file(path));
    std::ifstream input(path);
    const std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    EXPECT_NE(text.find("\"http_status\":503"), std::string::npos);
    EXPECT_NE(text.find("manifest_unavailable"), std::string::npos);
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/update/job")}).status_code, 404);
}

// 场景:下载阶段可协作式取消,终态可恢复且重复取消幂等。
TEST(WebServerHttp, ActiveUpdateJobCanBeCancelledIdempotently) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
    });
    auto started = std::make_shared<std::atomic<bool>>(false);
    WebServerFixture fx(
        true,
        false,
        {},
        true,
        [started](const acecode::AppConfig&,
                  acecode::upgrade::UpgradeProgressCallback publish,
                  acecode::upgrade::UpgradeCancelCheck cancel_requested,
                  std::string*) {
            acecode::upgrade::UpgradeProgress progress;
            progress.phase = acecode::upgrade::UpgradePhase::Downloading;
            progress.target_version = "9.9.9";
            progress.bytes_downloaded = 25;
            progress.bytes_total = 100;
            publish(progress);
            started->store(true);
            for (int i = 0; i < 1000; ++i) {
                if (cancel_requested && cancel_requested()) {
                    return acecode::upgrade::kUpgradeCancelledExitCode;
                }
                std::this_thread::sleep_for(2ms);
            }
            return 1;
        });
    fx.cfg.upgrade.base_url = update_server.base_url();

    auto start = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(start.status_code, 202) << start.text;
    const std::string job_id = json::parse(start.text)["job_id"];
    for (int i = 0; i < 100 && !started->load(); ++i) {
        std::this_thread::sleep_for(5ms);
    }
    ASSERT_TRUE(started->load());

    auto cancel = cpr::Post(cpr::Url{fx.url(
        "/api/update/jobs/" + job_id + "/cancel")});
    ASSERT_EQ(cancel.status_code, 202) << cancel.text;
    const auto cancelling = json::parse(cancel.text);
    EXPECT_EQ(cancelling["cancel_requested"], true);
    EXPECT_EQ(cancelling["can_cancel"], false);

    json status;
    for (int i = 0; i < 100; ++i) {
        auto poll = cpr::Get(cpr::Url{fx.url("/api/update/jobs/" + job_id)});
        ASSERT_EQ(poll.status_code, 200) << poll.text;
        status = json::parse(poll.text);
        if (status["state"] == "cancelled") break;
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_EQ(status["state"], "cancelled");
    EXPECT_EQ(status["phase"], "cancelled");
    EXPECT_EQ(status["restart_required"], false);
    EXPECT_EQ(status["can_cancel"], false);

    auto repeated = cpr::Post(cpr::Url{fx.url(
        "/api/update/jobs/" + job_id + "/cancel")});
    ASSERT_EQ(repeated.status_code, 200) << repeated.text;
    EXPECT_EQ(json::parse(repeated.text)["state"], "cancelled");

    auto missing = cpr::Post(cpr::Url{fx.url(
        "/api/update/jobs/missing/cancel")});
    ASSERT_EQ(missing.status_code, 404) << missing.text;
    EXPECT_EQ(json::parse(missing.text)["error"], "UPDATE_JOB_NOT_FOUND");
}

// 场景:安装替换已经开始时服务端拒绝取消,不能只依赖前端禁用按钮。
TEST(WebServerHttp, InstallingUpdateJobRejectsCancellation) {
    LocalUpdateServer update_server([](httplib::Server& s) {
        s.Get("/aceupdate.json", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(update_manifest_for("9.9.9"), "application/json");
        });
    });
    struct Gate {
        std::mutex mu;
        std::condition_variable cv;
        bool installing = false;
        bool release = false;
    };
    auto gate = std::make_shared<Gate>();
    WebServerFixture fx(
        true,
        false,
        {},
        true,
        [gate](const acecode::AppConfig&,
               acecode::upgrade::UpgradeProgressCallback publish,
               acecode::upgrade::UpgradeCancelCheck,
               std::string*) {
            acecode::upgrade::UpgradeProgress progress;
            progress.phase = acecode::upgrade::UpgradePhase::Installing;
            progress.target_version = "9.9.9";
            publish(progress);
            std::unique_lock<std::mutex> lock(gate->mu);
            gate->installing = true;
            gate->cv.notify_all();
            gate->cv.wait(lock, [&] { return gate->release; });
            progress.phase = acecode::upgrade::UpgradePhase::Complete;
            publish(progress);
            return 0;
        });
    fx.cfg.upgrade.base_url = update_server.base_url();

    auto start = cpr::Post(cpr::Url{fx.url("/api/update/start")});
    ASSERT_EQ(start.status_code, 202) << start.text;
    const std::string job_id = json::parse(start.text)["job_id"];
    {
        std::unique_lock<std::mutex> lock(gate->mu);
        ASSERT_TRUE(gate->cv.wait_for(lock, 2s, [&] { return gate->installing; }));
    }

    auto cancel = cpr::Post(cpr::Url{fx.url(
        "/api/update/jobs/" + job_id + "/cancel")});
    ASSERT_EQ(cancel.status_code, 409) << cancel.text;
    const auto body = json::parse(cancel.text);
    EXPECT_EQ(body["error"], "UPDATE_NOT_CANCELLABLE");
    EXPECT_EQ(body["job"]["can_cancel"], false);
    EXPECT_EQ(body["job"]["cancel_requested"], false);

    {
        std::lock_guard<std::mutex> lock(gate->mu);
        gate->release = true;
    }
    gate->cv.notify_all();
}

// 场景: POST /api/sessions body 是非法 JSON → 400 + error JSON,不影响 server。
TEST(WebServerHttp, CreateSessionWithBadJsonReturns400) {
    WebServerFixture fx;
    auto r = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{"{not json"});
    EXPECT_EQ(r.status_code, 400);
    auto j = json::parse(r.text);
    EXPECT_TRUE(j.contains("error"));
}

// ------------------- saved_models CRUD route smoke tests -------------------
// 触发场景:Task 4 新增 4 个 endpoint(POST /api/models / PUT / DELETE /
// POST /api/config/default-model)。pure helper test 已覆盖 parse + 状态码
// 映射,这里补 route-level wiring:鉴权 + 落盘 + JSON 形态。配置文件指向
// fixture 的 tmp_dir,绝不会污染真实 ~/.acecode/config.json。

TEST(WebServerHttp, ModelCatalogRoutesReturnBoundedCanonicalLocalData) {
    // 目录搬迁不能让模型目录回退到别处；根定位失败应直接暴露。
    const auto assets = acecode::test_support::find_repo_root(__FILE__) /
        "assets" / "models_dev";
    ScopedEnvOverride models_dir("ACECODE_MODELS_DEV_DIR", assets.string());
    WebServerFixture fx;
    acecode::initialize_registry(fx.cfg, "");

    auto summary_response = cpr::Get(cpr::Url{fx.url("/api/models/catalog")});
    ASSERT_EQ(summary_response.status_code, 200) << summary_response.text;
    const auto summary = json::parse(summary_response.text);
    ASSERT_TRUE(summary.contains("catalog"));
    ASSERT_TRUE(summary["catalog"]["version"].is_number_unsigned() ||
                summary["catalog"]["version"].is_number_integer());
    ASSERT_TRUE(summary.contains("providers"));
    EXPECT_FALSE(summary.contains("recommended_models"));
    EXPECT_FALSE(summary_response.text.find("api_key\"") != std::string::npos);

    auto query_response = cpr::Get(cpr::Url{
        fx.url("/api/models/catalog/openrouter?q=openai%2Fgpt-5.6-luna&limit=1")});
    ASSERT_EQ(query_response.status_code, 200) << query_response.text;
    const auto query = json::parse(query_response.text);
    EXPECT_EQ(query["provider_id"], "openrouter");
    EXPECT_EQ(query["limit"], 1);
    ASSERT_EQ(query["models"].size(), 1u);
    EXPECT_EQ(query["models"][0]["id"], "openai/gpt-5.6-luna");
    EXPECT_TRUE(query["models"][0].contains("pricing"));
    EXPECT_TRUE(query["models"][0].contains("input_modalities"));

    const auto before = acecode::current_registry();
    auto disabled = cpr::Post(cpr::Url{fx.url("/api/models/catalog/refresh")});
    ASSERT_EQ(disabled.status_code, 403) << disabled.text;
    EXPECT_EQ(json::parse(disabled.text)["error"], "CATALOG_NETWORK_DISABLED");
    EXPECT_EQ(acecode::current_registry().get(), before.get());
}

TEST(WebServerHttp, ModelRoutesRejectUnauthenticatedRemoteAccess) {
    WebServerFixture fx;
    acecode::web::RemoteWebTcpProxy proxy;
    std::string proxy_error;
    ASSERT_TRUE(proxy.start(0, fx.port, &proxy_error)) << proxy_error;
    const int proxy_port = proxy.port();
    std::thread proxy_thread([&] { proxy.run(); });

    const auto denied_catalog = cpr::Get(cpr::Url{
        "http://127.0.0.1:" + std::to_string(proxy_port) +
        "/api/models/catalog"});
    const auto denied_models = cpr::Get(cpr::Url{
        "http://127.0.0.1:" + std::to_string(proxy_port) +
        "/api/models"});
    proxy.stop();
    if (proxy_thread.joinable()) proxy_thread.join();
    EXPECT_EQ(denied_catalog.status_code, 401) << denied_catalog.text;
    EXPECT_EQ(denied_models.status_code, 401) << denied_models.text;
}

// 场景:POST /api/models 成功 → 200，已认证的管理响应回传原密钥供编辑。
TEST(WebServerHttp, PostModelsCreatesSavedEntryWithApiKey) {
    WebServerFixture fx;
    json req = {
        {"name", "smoke-openai"},
        {"provider", "openai"},
        {"model", "llama-3"},
        {"base_url", "http://localhost:1234/v1"},
        {"api_key", "sk-secret"},
        {"request_headers", {
            {"Authorization", "Bearer {env:ACE_TOKEN}"},
            {"X-Team", "acecode"}
        }},
    };
    auto r = cpr::Post(cpr::Url{fx.url("/api/models")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["name"], "smoke-openai");
    EXPECT_EQ(j["provider"], "openai");
    EXPECT_EQ(j["model"], "llama-3");
    EXPECT_EQ(j["base_url"], "http://localhost:1234/v1");
    EXPECT_EQ(j["has_api_key"], true);
    EXPECT_EQ(j["api_key"], "sk-secret");
    EXPECT_NE(r.text.find("sk-secret"), std::string::npos);
    EXPECT_EQ(j["request_headers"]["Authorization"], "Bearer {env:ACE_TOKEN}");
    EXPECT_EQ(j["request_headers"]["X-Team"], "acecode");

    // 落盘后 cfg 内存应已追加此条目
    ASSERT_EQ(fx.cfg.saved_models.size(), 2u);
    EXPECT_EQ(fx.cfg.saved_models.back().name, "smoke-openai");
    EXPECT_EQ(fx.cfg.saved_models.back().api_key, "sk-secret");
    EXPECT_EQ(fx.cfg.saved_models.back().request_headers.at("X-Team"), "acecode");
}

// 场景:POST /api/models 创建 Anthropic saved model。
TEST(WebServerHttp, PostModelsCreatesAnthropicEntry) {
    WebServerFixture fx;
    json req = {
        {"name", "smoke-claude"},
        {"provider", "anthropic"},
        {"model", "claude-test"},
        {"base_url", "https://api.anthropic.com/v1"},
        {"api_key", "sk-ant-secret"},
        {"request_headers", {
            {"anthropic-beta", "prompt-caching-2024-07-31"}
        }},
    };
    auto r = cpr::Post(cpr::Url{fx.url("/api/models")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["name"], "smoke-claude");
    EXPECT_EQ(j["provider"], "anthropic");
    EXPECT_EQ(j["base_url"], "https://api.anthropic.com/v1");
    EXPECT_EQ(j["has_api_key"], true);
    EXPECT_EQ(j["api_key"], "sk-ant-secret");
    EXPECT_NE(r.text.find("sk-ant-secret"), std::string::npos);
    EXPECT_EQ(j["request_headers"]["anthropic-beta"],
              "prompt-caching-2024-07-31");

    ASSERT_EQ(fx.cfg.saved_models.size(), 2u);
    EXPECT_EQ(fx.cfg.saved_models.back().provider, "anthropic");
    EXPECT_EQ(fx.cfg.saved_models.back().request_headers.at("anthropic-beta"),
              "prompt-caching-2024-07-31");
}

// 场景:PUT /api/models/<name> 省略 request_headers 时保留旧模板,
// 显式发送 {} 时清空旧模板。
TEST(WebServerHttp, PutModelsPreservesAndClearsRequestHeaders) {
    WebServerFixture fx;
    json create_req = {
        {"name", "gateway-openai"},
        {"provider", "openai"},
        {"model", "llama-3"},
        {"base_url", "http://localhost:1234/v1"},
        {"api_key", "sk-secret"},
        {"request_headers", {{"X-Team", "acecode"}}},
    };
    auto create = cpr::Post(cpr::Url{fx.url("/api/models")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{create_req.dump()});
    ASSERT_EQ(create.status_code, 200) << create.text;

    json preserve_req = {
        {"name", "gateway-openai"},
        {"provider", "openai"},
        {"model", "llama-3.1"},
        {"base_url", "http://localhost:4321/v1"},
    };
    auto preserve = cpr::Put(cpr::Url{fx.url("/api/models/gateway-openai")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{preserve_req.dump()});
    ASSERT_EQ(preserve.status_code, 200) << preserve.text;
    auto preserved = json::parse(preserve.text);
    EXPECT_EQ(preserved["has_api_key"], true);
    EXPECT_EQ(preserved["api_key"], "sk-secret");
    EXPECT_NE(preserve.text.find("sk-secret"), std::string::npos);
    EXPECT_EQ(preserved["request_headers"]["X-Team"], "acecode");
    ASSERT_EQ(fx.cfg.saved_models.size(), 2u);
    EXPECT_EQ(fx.cfg.saved_models.back().api_key, "sk-secret");
    EXPECT_EQ(fx.cfg.saved_models.back().request_headers.at("X-Team"), "acecode");

    auto listed = cpr::Get(cpr::Url{fx.url("/api/models")});
    ASSERT_EQ(listed.status_code, 200) << listed.text;
    EXPECT_NE(listed.text.find("sk-secret"), std::string::npos);
    const auto listed_body = json::parse(listed.text);
    ASSERT_TRUE(listed_body.is_array());
    EXPECT_TRUE(listed_body.back()["has_api_key"].get<bool>());
    EXPECT_EQ(listed_body.back()["api_key"], "sk-secret");

    json clear_req = preserve_req;
    clear_req["request_headers"] = json::object();
    auto clear = cpr::Put(cpr::Url{fx.url("/api/models/gateway-openai")},
                          cpr::Header{{"Content-Type", "application/json"}},
                          cpr::Body{clear_req.dump()});
    ASSERT_EQ(clear.status_code, 200) << clear.text;
    auto cleared = json::parse(clear.text);
    EXPECT_FALSE(cleared.contains("request_headers"));
    EXPECT_TRUE(fx.cfg.saved_models.back().request_headers.empty());
}

// 场景: PUT 重命名当前默认 saved model 时,default_model_name 同步改到新名。
TEST(WebServerHttp, PutModelsRenamingDefaultUpdatesDefaultName) {
    WebServerFixture fx;
    fx.cfg.default_model_name = "fixture-copilot";

    json req = {
        {"name", "fixture-copilot-v2"},
        {"provider", "copilot"},
        {"model", "gpt-5"},
    };
    auto r = cpr::Put(cpr::Url{fx.url("/api/models/fixture-copilot")},
                      cpr::Header{{"Content-Type", "application/json"}},
                      cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["name"], "fixture-copilot-v2");
    EXPECT_EQ(fx.cfg.default_model_name, "fixture-copilot-v2");
    ASSERT_EQ(fx.cfg.saved_models.size(), 1u);
    EXPECT_EQ(fx.cfg.saved_models[0].name, "fixture-copilot-v2");
}

// 场景:外部登录器遗留 readonly=true 时,Desktop PUT 仍按普通 saved model
// 更新,不再返回 403 更新拒绝。成功更新后 legacy 标记自然清除。
TEST(WebServerHttp, PutModelsUpdatesLegacyReadonlyProfile) {
    WebServerFixture fx;
    ASSERT_EQ(fx.cfg.saved_models.size(), 1u);
    fx.cfg.saved_models[0].readonly = true;

    json req = {
        {"name", "fixture-copilot"},
        {"provider", "copilot"},
        {"model", "gpt-5"},
        {"capabilities", {"tool_use"}},
    };
    auto r = cpr::Put(cpr::Url{fx.url("/api/models/fixture-copilot")},
                      cpr::Header{{"Content-Type", "application/json"}},
                      cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto body = json::parse(r.text);
    EXPECT_EQ(body["model"], "gpt-5");
    EXPECT_EQ(body["capabilities"], json::array({"tool_use"}));
    ASSERT_EQ(fx.cfg.saved_models.size(), 1u);
    EXPECT_EQ(fx.cfg.saved_models[0].model, "gpt-5");
    EXPECT_FALSE(fx.cfg.saved_models[0].readonly);
}

// 场景:PUT 在不改 saved model name 时修改 context_window,daemon 立即同步
// 引用该 name 的 active session model state 与 AgentLoop runtime 预算;
// 随后的非法更新失败且不再改动 session。
TEST(WebServerHttp, PutModelsSynchronizesActiveSessionContextWindow) {
    WebServerFixture fx;
    fx.cfg.saved_models[0].context_window = 64000;

    acecode::SessionOptions opts;
    opts.model_name = "fixture-copilot";
    const std::string id = fx.registry->create(opts);
    auto entry = fx.registry->acquire(id);
    ASSERT_TRUE(entry);
    ASSERT_TRUE(entry->loop);
    EXPECT_EQ(entry->loop->context_window(), 64000);

    json update = {
        {"name", "fixture-copilot"},
        {"provider", "copilot"},
        {"model", "gpt-4o"},
        {"context_window", 96000},
    };
    auto r = cpr::Put(cpr::Url{fx.url("/api/models/fixture-copilot")},
                      cpr::Header{{"Content-Type", "application/json"}},
                      cpr::Body{update.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;

    auto state = cpr::Get(cpr::Url{fx.url("/api/sessions/" + id + "/model")});
    ASSERT_EQ(state.status_code, 200) << state.text;
    EXPECT_EQ(json::parse(state.text)["context_window"], 96000);
    EXPECT_EQ(entry->loop->context_window(), 96000);

    update["context_window"] = -1;
    auto rejected = cpr::Put(cpr::Url{fx.url("/api/models/fixture-copilot")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{update.dump()});
    ASSERT_EQ(rejected.status_code, 400) << rejected.text;

    auto unchanged = fx.registry->current_model_state(id);
    ASSERT_TRUE(unchanged);
    EXPECT_EQ(unchanged->context_window, 96000);
    EXPECT_EQ(entry->loop->context_window(), 96000);
}

// 触发场景:活动会话的同名 OpenAI profile 被编辑后先 GET 再 POST reload;
// 期望 GET 无副作用,POST 只替换目标 session,且不改默认值/cwd override/其它
// session。旧 UI 用 GET 冒充刷新,历史会话仍发送到旧 Provider。
TEST(WebServerHttp, SessionModelReloadRebuildsOnlyRequestedSession) {
    WebServerFixture fx;
    auto& profile = fx.cfg.saved_models.front();
    profile.provider = "openai";
    profile.base_url = "https://gateway.example/v1";
    profile.api_key = "old-key";
    profile.model = "model-a";
    const std::string profile_name = profile.name;
    fx.cfg.default_model_name = profile_name;
    acecode::save_cwd_model_override(fx.cwd, profile_name);

    acecode::SessionOptions options;
    options.model_name = profile_name;
    const std::string target_id = fx.registry->create(options);
    const std::string other_id = fx.registry->create(options);
    auto target = fx.registry->acquire(target_id);
    auto other = fx.registry->acquire(other_id);
    ASSERT_TRUE(target && target->model_binding);
    ASSERT_TRUE(other && other->model_binding);
    const auto target_provider_before = target->model_binding->provider_snapshot();
    const auto other_provider_before = other->model_binding->provider_snapshot();
    const auto target_revision_before = target->model_binding->applied_revision();

    json update = {
        {"name", profile_name},
        {"provider", "openai"},
        {"base_url", "https://gateway.example/v2"},
        {"api_key", "new-key"},
        {"model", "model-b"},
    };
    auto put = cpr::Put(
        cpr::Url{fx.url("/api/models/" + profile_name)},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{update.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;

    auto side_effect_free = cpr::Get(cpr::Url{
        fx.url("/api/sessions/" + target_id + "/model")});
    ASSERT_EQ(side_effect_free.status_code, 200) << side_effect_free.text;
    EXPECT_EQ(target->model_binding->provider_snapshot(), target_provider_before);
    EXPECT_EQ(target->model_binding->applied_revision(), target_revision_before);

    auto preflight = cpr::Options(cpr::Url{
        fx.url("/api/sessions/" + target_id + "/model/reload")});
    EXPECT_LT(preflight.status_code, 400) << preflight.text;

    auto reload = cpr::Post(cpr::Url{
        fx.url("/api/sessions/" + target_id + "/model/reload")});
    ASSERT_EQ(reload.status_code, 200) << reload.text;
    const auto body = json::parse(reload.text);
    EXPECT_EQ(body["outcome"], "reloaded");
    EXPECT_EQ(body["model_state"]["name"], profile_name);
    EXPECT_EQ(body["model_state"]["provider"], "openai");
    EXPECT_EQ(body["model_state"]["model"], "model-b");
    EXPECT_FALSE(body.contains("warning"));
    EXPECT_NE(target->model_binding->provider_snapshot(), target_provider_before);
    EXPECT_EQ(target->model_binding->provider_snapshot()->model(), "model-b");

    auto repeated = cpr::Post(cpr::Url{
        fx.url("/api/sessions/" + target_id + "/model/reload")});
    ASSERT_EQ(repeated.status_code, 200) << repeated.text;
    EXPECT_EQ(json::parse(repeated.text)["outcome"], "already_current");

    EXPECT_EQ(other->model_binding->provider_snapshot(), other_provider_before);
    EXPECT_EQ(other->model_binding->state_snapshot().model, "model-a");
    EXPECT_EQ(fx.cfg.default_model_name, profile_name);
    EXPECT_EQ(acecode::load_cwd_model_override(fx.cwd), profile_name);
    EXPECT_EQ(target->cwd, fx.cwd);
    EXPECT_EQ(other->cwd, fx.cwd);
}

// 触发场景:选中 profile 已被删除且 session idle;期望 forced reload 返回
// unresolvable 并保留已实例化 Provider/state。删除不是运行中连接的撤销操作。
TEST(WebServerHttp, SessionModelReloadReturnsUnresolvableWithoutRevokingProvider) {
    WebServerFixture fx;
    acecode::SessionOptions options;
    options.model_name = "fixture-copilot";
    const std::string id = fx.registry->create(options);
    auto entry = fx.registry->acquire(id);
    ASSERT_TRUE(entry && entry->model_binding);
    const auto provider = entry->model_binding->provider_snapshot();
    const auto state = entry->model_binding->state_snapshot();

    auto removed = cpr::Delete(cpr::Url{
        fx.url("/api/models/fixture-copilot")});
    ASSERT_EQ(removed.status_code, 200) << removed.text;
    auto reload = cpr::Post(cpr::Url{
        fx.url("/api/sessions/" + id + "/model/reload")});
    ASSERT_EQ(reload.status_code, 200) << reload.text;
    const auto body = json::parse(reload.text);
    EXPECT_EQ(body["outcome"], "unresolvable");
    EXPECT_EQ(body["model_state"]["name"], state.name);
    EXPECT_EQ(body["model_state"]["model"], state.model);
    EXPECT_EQ(entry->model_binding->provider_snapshot(), provider);

    auto forced_again = cpr::Post(cpr::Url{
        fx.url("/api/sessions/" + id + "/model/reload")});
    ASSERT_EQ(forced_again.status_code, 200) << forced_again.text;
    EXPECT_EQ(json::parse(forced_again.text)["outcome"], "unresolvable");
    EXPECT_EQ(entry->model_binding->provider_snapshot(), provider);
}

// 触发场景:forced reload 的最新构造计划无效;期望明确非 2xx,响应和日志
// 不含凭据,旧 Provider/state/revision 原样保留以便后续修正后重试。
TEST(WebServerHttp, SessionModelReloadFailurePreservesOldSnapshot) {
    WebServerFixture fx;
    acecode::SessionOptions options;
    options.model_name = "fixture-copilot";
    const std::string id = fx.registry->create(options);
    auto entry = fx.registry->acquire(id);
    ASSERT_TRUE(entry && entry->model_binding);
    const auto provider = entry->model_binding->provider_snapshot();
    const auto state = entry->model_binding->state_snapshot();
    const auto revision = entry->model_binding->applied_revision();

    auto invalid = fx.cfg.saved_models.front();
    invalid.provider = "codex";
    invalid.api_key = "secret-must-not-escape";
    ASSERT_TRUE(acecode::publish_live_saved_models(fx.cfg, {invalid}));

    auto reload = cpr::Post(cpr::Url{
        fx.url("/api/sessions/" + id + "/model/reload")});
    ASSERT_EQ(reload.status_code, 500) << reload.text;
    const auto body = json::parse(reload.text);
    EXPECT_EQ(body["error"], "MODEL_RELOAD_FAILED");
    EXPECT_EQ(reload.text.find("secret-must-not-escape"), std::string::npos);
    EXPECT_EQ(entry->model_binding->provider_snapshot(), provider);
    EXPECT_EQ(entry->model_binding->state_snapshot().name, state.name);
    EXPECT_EQ(entry->model_binding->state_snapshot().model, state.model);
    EXPECT_EQ(entry->model_binding->applied_revision(), revision);
}

// 触发场景:Provider 已成功发布,但 session meta 目标被替换成目录导致写入
// 失败;期望 200 + sanitized warning,不能回滚 Provider 或泄露底层路径。
TEST(WebServerHttp, SessionModelReloadReturnsOptionalMetadataWarning) {
    WebServerFixture fx;
    auto& profile = fx.cfg.saved_models.front();
    profile.provider = "openai";
    profile.base_url = "https://gateway.example/v1";
    profile.api_key = "old-key";
    profile.model = "model-a";
    acecode::SessionOptions options;
    options.model_name = profile.name;
    const std::string id = fx.registry->create(options);
    auto entry = fx.registry->acquire(id);
    ASSERT_TRUE(entry && entry->model_binding && entry->sm);

    acecode::ChatMessage message;
    message.role = "user";
    message.content = "create metadata";
    entry->sm->on_message(message);
    const auto meta_path = acecode::SessionStorage::meta_path(
        acecode::SessionStorage::get_project_dir(fx.cwd), id);
    std::error_code ec;
    std::filesystem::remove(meta_path, ec);
    ec.clear();
    ASSERT_TRUE(std::filesystem::create_directory(meta_path, ec))
        << ec.message();

    auto changed = profile;
    changed.model = "model-b";
    changed.api_key = "new-key";
    ASSERT_TRUE(acecode::publish_live_saved_models(fx.cfg, {changed}));
    auto reload = cpr::Post(cpr::Url{
        fx.url("/api/sessions/" + id + "/model/reload")});
    ASSERT_EQ(reload.status_code, 200) << reload.text;
    const auto body = json::parse(reload.text);
    EXPECT_EQ(body["outcome"], "reloaded");
    EXPECT_EQ(body["warning"], "session metadata could not be persisted");
    EXPECT_EQ(body["model_state"]["model"], "model-b");
    EXPECT_EQ(entry->model_binding->provider_snapshot()->model(), "model-b");
    EXPECT_EQ(reload.text.find(meta_path), std::string::npos);
}

// 触发场景:reload 指向不存在 session 或 WebServer 未挂 SessionRegistry;
// 期望分别返回 404/503,而不是创建会话或误用默认模型。
TEST(WebServerHttp, SessionModelReloadReturns404And503ForUnavailableTargets) {
    WebServerFixture fx;
    auto missing = cpr::Post(cpr::Url{
        fx.url("/api/sessions/missing/model/reload")});
    EXPECT_EQ(missing.status_code, 404) << missing.text;

    WebServerFixture unavailable(WebServerFixture::NoSessionRegistryTag{});
    auto absent_registry = cpr::Post(cpr::Url{
        unavailable.url("/api/sessions/missing/model/reload")});
    EXPECT_EQ(absent_registry.status_code, 503) << absent_registry.text;
}

// 触发场景:connector hook 把外部登录器写入的 saved_models 从磁盘加载到
// running daemon;期望结构变化发布一次 revision,重复加载相同列表不再前进。
TEST(WebServerHttp, ConnectorSavedModelRefreshPublishesOnlyStructuralChanges) {
    WebServerFixture fx;
    acecode::AppConfig disk = fx.cfg;
    disk.saved_models.front().model = "connector-model";
    acecode::save_config(disk, (fx.tmp_dir / "config.json").string());
    const auto before = acecode::current_saved_models_revision();

    fx.server->refresh_saved_models_from_disk();
    EXPECT_EQ(fx.cfg.saved_models.front().model, "connector-model");
    EXPECT_EQ(acecode::current_saved_models_revision(), before + 1);

    fx.server->refresh_saved_models_from_disk();
    EXPECT_EQ(acecode::current_saved_models_revision(), before + 1);
}

// ---------------------------------------------------------------------------
// 大模型 API Key 与模型列表跟随 config.json 变化(两个用户场景)。
// 假的 OpenAI 兼容服务按 Authorization 头判定 key:认识的 key 回一句话,其它
// 一律 401(报文与 OpenAI 的 invalid_api_key 同形)。每个场景各有两条入口:
// 直接手改 config.json,以及走设置页接口(设置页同样落盘到 config.json)。
// ---------------------------------------------------------------------------
namespace {

// 按 key 判定的假 OpenAI 兼容服务,记录每次请求实际带的 key,测试据此判断
// 会话用的是哪个 key、401 有没有被重试。回复正文带上请求里的 model,用来
// 区分调用的是哪个模型配置。
class KeyCheckingModelServer {
public:
    explicit KeyCheckingModelServer(std::vector<std::string> valid_keys)
        : valid_keys_(std::move(valid_keys)),
          server_([this](httplib::Server& server) {
              server.Post("/v1/chat/completions",
                  [this](const httplib::Request& request, httplib::Response& response) {
                      handle(request, response);
                  });
          }) {}

    std::string base_url() const { return server_.base_url() + "v1"; }

    std::size_t requests_with_key(const std::string& key) const {
        std::lock_guard<std::mutex> lock(mu_);
        return static_cast<std::size_t>(std::count(keys_.begin(), keys_.end(), key));
    }

private:
    void handle(const httplib::Request& request, httplib::Response& response) {
        const std::string auth = request.get_header_value("Authorization");
        const std::string bearer = "Bearer ";
        const std::string key = auth.rfind(bearer, 0) == 0 ? auth.substr(bearer.size()) : auth;
        {
            std::lock_guard<std::mutex> lock(mu_);
            keys_.push_back(key);
        }
        if (std::find(valid_keys_.begin(), valid_keys_.end(), key) == valid_keys_.end()) {
            response.status = 401;
            response.set_content(
                R"({"error":{"message":"Incorrect API key provided.","type":"invalid_request_error","param":null,"code":"invalid_api_key"}})",
                "application/json");
            return;
        }
        const auto body = json::parse(request.body, nullptr, false);
        const std::string model = body.is_object() ? body.value("model", std::string{}) : std::string{};
        const json chunk = {{"choices", json::array({{
            {"delta", {{"content", "reply from " + model}}}, {"finish_reason", "stop"}
        }})}};
        response.set_content("data: " + chunk.dump() + "\n\ndata: [DONE]\n\n", "text/event-stream");
    }

    const std::vector<std::string> valid_keys_;
    mutable std::mutex mu_;
    std::vector<std::string> keys_;
    // 最后构造:服务线程启动时上面的成员都已就绪;析构时它最先停。
    LocalUpdateServer server_;
};

acecode::ModelProfile key_check_profile(const std::string& name,
                                        const std::string& base_url,
                                        const std::string& api_key,
                                        const std::string& model) {
    acecode::ModelProfile profile;
    profile.name = name;
    profile.provider = "openai";
    profile.base_url = base_url;
    profile.api_key = api_key;
    profile.model = model;
    profile.api_protocol = "chat_completions";
    // 显式窗口:不触发后台 /models 探测,假服务只收到聊天请求。
    profile.context_window = 128000;
    return profile;
}

std::filesystem::path fixture_config_path(const WebServerFixture& fx) {
    return fx.tmp_dir / "config.json";
}

// 把 fixture 的模型配置换成给定列表并写进 config.json,相当于 daemon 用这份
// config.json 启动。自动标题会额外调用模型,这里关掉,免得干扰按 key 计数。
void install_models_and_write_config(WebServerFixture& fx,
                                     std::vector<acecode::ModelProfile> models,
                                     const std::string& default_name) {
    std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
    fx.cfg.saved_models = std::move(models);
    fx.cfg.default_model_name = default_name;
    fx.cfg.session_title.enabled = false;
    acecode::save_config(fx.cfg, fixture_config_path(fx).string());
}

// 像用户用编辑器那样直接改 config.json:读出 JSON 交给 edit 修改,再整份写回。
// 不经过任何 ACECode 接口,运行中的 daemon 只能从磁盘上发现这次修改。
void edit_config_json_by_hand(const WebServerFixture& fx,
                              const std::function<void(json&)>& edit) {
    const auto path = fixture_config_path(fx);
    json config = json::parse(read_text(path));
    edit(config);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << config.dump(2);
}

void set_api_key_in_config_json(json& config, const std::string& name, const std::string& api_key) {
    for (auto& model : config["saved_models"]) {
        if (model.value("name", std::string{}) == name) model["api_key"] = api_key;
    }
}

// 一条 OpenAI 兼容模型配置的 JSON:既是 config.json 里 saved_models 的条目,
// 也是设置页 POST / PUT /api/models 的请求体。
json openai_model_json(const std::string& name, const std::string& base_url,
                       const std::string& api_key, const std::string& model) {
    return {{"name", name}, {"provider", "openai"}, {"base_url", base_url},
            {"api_key", api_key}, {"model", model},
            {"api_protocol", "chat_completions"}, {"context_window", 128000}};
}

std::string create_session_with_model(WebServerFixture& fx, const std::string& model_name) {
    auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                             cpr::Header{{"Content-Type", "application/json"}},
                             cpr::Body{json{{"model", model_name}}.dump()},
                             cpr::Timeout{5000});
    if (created.status_code != 201) {
        ADD_FAILURE() << "create session failed: " << created.status_code << " " << created.text;
        return {};
    }
    return json::parse(created.text).value("session_id", std::string{});
}

struct ChatTurnOutcome {
    int http_status = 0;
    bool completed = false;
    bool failed = false;
    std::chrono::milliseconds elapsed{0};
    std::string reply;  // 本回合新增的 assistant 正文;失败时为空
};

// 在会话里发一条消息(与网页输入框同一个接口)并等这一回合结束。
ChatTurnOutcome chat_in_session(WebServerFixture& fx, const std::string& sid,
                                const std::string& text) {
    ChatTurnOutcome outcome;
    auto entry = fx.registry->acquire(sid);
    if (!entry || !entry->loop) return outcome;
    const auto history_before = entry->loop->messages().size();
    const auto started = std::chrono::steady_clock::now();
    auto posted = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{json{{"text", text}}.dump()},
                            cpr::Timeout{5000});
    outcome.http_status = posted.status_code;
    if (posted.status_code != 202) return outcome;
    // 控制任务排在已入队的回合之后执行,它完成即说明这条消息的回合已经结束。
    auto drained = entry->loop->enqueue_control([] { return true; });
    outcome.completed = drained.wait_for_completion(30s);
    outcome.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    outcome.failed = entry->loop->last_turn_failed();
    const auto history = entry->loop->messages();
    for (std::size_t i = history_before; i < history.size(); ++i) {
        if (history[i].role == "assistant" && !history[i].content.empty()) {
            outcome.reply = history[i].content;
        }
    }
    return outcome;
}

struct ModelRefreshOutcome {
    int list_status = 0;
    std::vector<std::string> names;
    int reload_status = 0;        // 仅会话里点
    std::string reload_outcome;   // 仅会话里点
    std::string default_name;     // 仅首页点
};

// 模拟输入框模型菜单里的「刷新模型列表」按钮(ChatView::refreshSessionModels):
// 会话里点 = GET /api/models + POST /api/sessions/:id/model/reload;
// 首页(sid 为空)点 = GET /api/models + GET /api/config/default-model。
// 前端并发发出这些请求,列表只取 GET /api/models 的结果;这里让它先完成 ——
// 这是并发下会出现的顺序之一,列表接口不能指望别的请求先把磁盘读进来。
ModelRefreshOutcome click_refresh_model_list(WebServerFixture& fx, const std::string& sid) {
    ModelRefreshOutcome outcome;
    auto models = cpr::Get(cpr::Url{fx.url("/api/models")}, cpr::Timeout{5000});
    outcome.list_status = models.status_code;
    if (models.status_code == 200) {
        for (const auto& item : json::parse(models.text)) {
            outcome.names.push_back(item.value("name", std::string{}));
        }
    }
    if (!sid.empty()) {
        auto reload = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/model/reload")},
                                cpr::Timeout{5000});
        outcome.reload_status = reload.status_code;
        if (reload.status_code == 200) {
            outcome.reload_outcome = json::parse(reload.text).value("outcome", std::string{});
        }
    } else {
        auto current = cpr::Get(cpr::Url{fx.url("/api/config/default-model")}, cpr::Timeout{5000});
        if (current.status_code == 200) {
            outcome.default_name = json::parse(current.text).value("name", std::string{});
        }
    }
    return outcome;
}

} // namespace

// 触发场景(用户场景 1,手改入口):config.json 里填正确的 API Key,开会话 A 聊天
// 成功;接着直接手改 config.json 把 key 改错,在会话 A 里继续聊;再改回正确的 key
// 继续聊。期望:改错后的下一条消息就用上错误的 key,服务端 401,回合立即失败
// (401 不重试:服务端只收到一次错误 key 的请求,几秒内结束);改回后下一条消息
// 恢复成功。若运行中的 daemon 不重读手改后的 config.json,会话 A 会一直拿旧 key
// 调用,改错了也照样成功,用户以为改动生效其实没有。
TEST(WebServerHttp, ApiKeyEditedByHandInConfigJsonAppliesToNextMessageOfOpenSession) {
    const std::string good_key = "sk-acecode-good-key";
    const std::string wrong_key = "sk-acecode-wrong-key";
    KeyCheckingModelServer upstream({good_key});
    WebServerFixture fx;
    install_models_and_write_config(
        fx, {key_check_profile("key-check", upstream.base_url(), good_key, "key-check-model")},
        "key-check");
    const std::string sid = create_session_with_model(fx, "key-check");
    ASSERT_FALSE(sid.empty());

    // 1. 正确的 key:会话 A 调用成功。
    const auto first = chat_in_session(fx, sid, "第一轮:正确的 key");
    ASSERT_EQ(first.http_status, 202);
    ASSERT_TRUE(first.completed);
    EXPECT_FALSE(first.failed);
    EXPECT_EQ(first.reply, "reply from key-check-model");
    EXPECT_EQ(upstream.requests_with_key(good_key), 1u);

    // 2. 手改 config.json 把 key 改错,会话 A 继续聊:必须立刻失败。
    edit_config_json_by_hand(fx, [&](json& config) {
        set_api_key_in_config_json(config, "key-check", wrong_key);
    });
    const auto second = chat_in_session(fx, sid, "第二轮:key 已改错");
    ASSERT_EQ(second.http_status, 202);
    ASSERT_TRUE(second.completed);
    EXPECT_TRUE(second.failed) << "key 改错后会话 A 仍调用成功,说明没有用上新 key";
    EXPECT_EQ(second.reply, "");
    EXPECT_EQ(upstream.requests_with_key(wrong_key), 1u) << "错误的 key 应恰好请求一次(401 不重试)";
    EXPECT_EQ(upstream.requests_with_key(good_key), 1u) << "key 改错后不应再用旧 key";
    EXPECT_LT(second.elapsed, 5s);

    // 3. 改回正确的 key,会话 A 继续聊:恢复成功。
    edit_config_json_by_hand(fx, [&](json& config) {
        set_api_key_in_config_json(config, "key-check", good_key);
    });
    const auto third = chat_in_session(fx, sid, "第三轮:key 已改回");
    ASSERT_EQ(third.http_status, 202);
    ASSERT_TRUE(third.completed);
    EXPECT_FALSE(third.failed);
    EXPECT_EQ(third.reply, "reply from key-check-model");
    EXPECT_EQ(upstream.requests_with_key(good_key), 2u);
    EXPECT_EQ(upstream.requests_with_key(wrong_key), 1u);
}

// 触发场景(用户场景 1,设置页入口):三步同上,但 key 在设置页里保存
// (PUT /api/models/<name>,设置页写 config.json 并发布给运行中的 daemon)。
// 期望与手改一致:改错立即 401 失败且不重试,改回立即恢复。
TEST(WebServerHttp, ApiKeyChangedFromSettingsAppliesToNextMessageOfOpenSession) {
    const std::string good_key = "sk-acecode-good-key";
    const std::string wrong_key = "sk-acecode-wrong-key";
    KeyCheckingModelServer upstream({good_key});
    WebServerFixture fx;
    install_models_and_write_config(
        fx, {key_check_profile("key-check", upstream.base_url(), good_key, "key-check-model")},
        "key-check");
    const std::string sid = create_session_with_model(fx, "key-check");
    ASSERT_FALSE(sid.empty());
    const auto save_key_in_settings = [&](const std::string& api_key) {
        return cpr::Put(cpr::Url{fx.url("/api/models/key-check")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{openai_model_json("key-check", upstream.base_url(),
                                                   api_key, "key-check-model").dump()},
                        cpr::Timeout{5000});
    };

    const auto first = chat_in_session(fx, sid, "第一轮:正确的 key");
    ASSERT_TRUE(first.completed);
    EXPECT_FALSE(first.failed);
    EXPECT_EQ(first.reply, "reply from key-check-model");

    const auto wrong_saved = save_key_in_settings(wrong_key);
    ASSERT_EQ(wrong_saved.status_code, 200) << wrong_saved.text;
    EXPECT_NE(read_text(fixture_config_path(fx)).find(wrong_key), std::string::npos);
    const auto second = chat_in_session(fx, sid, "第二轮:key 已改错");
    ASSERT_TRUE(second.completed);
    EXPECT_TRUE(second.failed);
    EXPECT_EQ(second.reply, "");
    EXPECT_EQ(upstream.requests_with_key(wrong_key), 1u);
    EXPECT_EQ(upstream.requests_with_key(good_key), 1u);
    EXPECT_LT(second.elapsed, 5s);

    const auto good_saved = save_key_in_settings(good_key);
    ASSERT_EQ(good_saved.status_code, 200) << good_saved.text;
    const auto third = chat_in_session(fx, sid, "第三轮:key 已改回");
    ASSERT_TRUE(third.completed);
    EXPECT_FALSE(third.failed);
    EXPECT_EQ(third.reply, "reply from key-check-model");
    EXPECT_EQ(upstream.requests_with_key(good_key), 2u);
    EXPECT_EQ(upstream.requests_with_key(wrong_key), 1u);
}

namespace {

// 记下每次聊天请求的请求体,回一句固定的流式回复。
class RecordingModelServer {
public:
    explicit RecordingModelServer(bool reject_images = false)
        : server_([this, reject_images](httplib::Server& server) {
              server.Post("/v1/chat/completions",
                  [this, reject_images](const httplib::Request& request, httplib::Response& response) {
                      {
                          std::lock_guard<std::mutex> lock(mu_);
                          bodies_.push_back(json::parse(request.body, nullptr, false));
                      }
                      if (reject_images && request.body.find("data:image/") != std::string::npos) {
                          response.status = 400;
                          response.set_content(R"({"error":{"type":"invalid_request_error","message":"Image input is unsupported"}})",
                                               "application/json");
                          return;
                      }
                      const json chunk = {{"choices", json::array({{
                          {"delta", {{"content", "seen"}}}, {"finish_reason", "stop"}
                      }})}};
                      response.set_content("data: " + chunk.dump() + "\n\ndata: [DONE]\n\n",
                                           "text/event-stream");
                  });
          }) {}

    std::string base_url() const { return server_.base_url() + "v1"; }

    json last_body() const {
        std::lock_guard<std::mutex> lock(mu_);
        return bodies_.empty() ? json() : bodies_.back();
    }

private:
    mutable std::mutex mu_;
    std::vector<json> bodies_;
    LocalUpdateServer server_;
};

std::string wide_gradient_ppm() {
    std::string bytes = "P6\n2400 300\n255\n";
    for (int y = 0; y < 300; ++y) {
        for (int x = 0; x < 2400; ++x) {
            bytes.push_back(static_cast<char>((x * 255) / 2399));
            bytes.push_back(static_cast<char>((y * 255) / 299));
            bytes.push_back(static_cast<char>(48));
        }
    }
    return bytes;
}

// 请求体里所有消息的 image_url 与文字部件(工具结果的图片也挂在 user 消息里)。
void collect_request_parts(const json& body, std::vector<std::string>& urls, std::string& text) {
    if (!body.is_object() || !body.contains("messages")) return;
    for (const auto& message : body["messages"]) {
        if (!message.contains("content") || !message["content"].is_array()) continue;
        for (const auto& part : message["content"]) {
            const std::string type = part.value("type", std::string{});
            if (type == "image_url") urls.push_back(part["image_url"].value("url", std::string{}));
            if (type == "text") text += part.value("text", std::string{}) + "\n";
        }
    }
}

bool send_and_wait(WebServerFixture& fx, const std::string& sid, const json& body) {
    auto entry = fx.registry->acquire(sid);
    if (!entry || !entry->loop) return false;
    auto posted = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{body.dump()}, cpr::Timeout{5000});
    if (posted.status_code != 202) {
        ADD_FAILURE() << posted.status_code << " " << posted.text;
        return false;
    }
    return entry->loop->enqueue_control([] { return true; }).wait_for_completion(30s);
}

} // namespace

TEST(WebServerHttp, VisionSwitchDirectSendAndRejectedImageDoNotPoisonNextTurnOrResume) {
    // The first turn keeps its skill index, so a skill installed in the real home would show up below.
    RemoveTreeOnExit temp{std::filesystem::temp_directory_path() /
        ("ace-vision-switch-" + std::to_string(std::random_device{}()))};
    ScopedHomeOverride home(temp.path / "home");
    RecordingModelServer upstream(true);
    WebServerFixture fx;
    acecode::VisionSubagentToolOptions options;
    options.config_mutex = &fx.app_config_mu;
    options.provider_factory = [](const acecode::ModelProfile&) -> std::shared_ptr<acecode::LlmProvider> {
        ADD_FAILURE() << "vision delegation must not execute";
        return nullptr;
    };
    ASSERT_TRUE(fx.tools.register_tool(acecode::create_vision_analyze_tool(fx.cfg, options)));
    auto text = key_check_profile("text", upstream.base_url(), "test-key", "text-model");
    auto vision = key_check_profile("vision", upstream.base_url(), "test-key", "vision-model");
    vision.capabilities = {"vision"};
    install_models_and_write_config(fx, {text, vision}, "text");
    const auto sid = create_session_with_model(fx, "text");
    ASSERT_FALSE(sid.empty());
    const auto url = cpr::Url{fx.url("/api/config/vision-subagent")};
    const auto headers = cpr::Header{{"Content-Type", "application/json"}};
    auto read = cpr::Get(url, cpr::Timeout{5000});
    ASSERT_EQ(read.status_code, 200);
    EXPECT_TRUE(json::parse(read.text).at("enabled").get<bool>());
    // A different workspace can change config.json before this one sends a turn.
    auto other = acecode::load_config_from_path(fixture_config_path(fx).string(), false);
    other.vision_subagent_enabled = false;
    acecode::save_config(other, fixture_config_path(fx).string());
    auto refreshed = cpr::Get(url, cpr::Timeout{5000});
    ASSERT_EQ(refreshed.status_code, 200);
    EXPECT_FALSE(json::parse(refreshed.text).at("enabled").get<bool>());
    ASSERT_EQ(cpr::Put(url, headers, cpr::Body{R"({"enabled":true})"}, cpr::Timeout{5000}).status_code, 200);
    ASSERT_TRUE(send_and_wait(fx, sid, {{"text", "hello"}}));
    EXPECT_NE(upstream.last_body().dump().find("vision_analyze"), std::string::npos);
    EXPECT_EQ(cpr::Put(url, headers, cpr::Body{R"({"enabled":"false"})"}, cpr::Timeout{5000}).status_code, 400);
    auto disabled = cpr::Put(url, headers, cpr::Body{R"({"enabled":false})"}, cpr::Timeout{5000});
    ASSERT_EQ(disabled.status_code, 200) << disabled.text;
    EXPECT_FALSE(json::parse(disabled.text).at("enabled").get<bool>());
    EXPECT_FALSE(acecode::load_config_from_path(fixture_config_path(fx).string(), false).vision_subagent_enabled);

    const auto bytes = wide_gradient_ppm();
    auto upload = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")}, headers,
        cpr::Body{json{{"name", "shot.png"}, {"mime_type", "image/png"},
                       {"data_base64", acecode::base64_encode(bytes)}}.dump()}, cpr::Timeout{10000});
    ASSERT_EQ(upload.status_code, 201) << upload.text;
    const auto id = json::parse(upload.text).at("attachment").at("id").get<std::string>();
    ASSERT_TRUE(send_and_wait(fx, sid, {{"text", "keep this text"},
        {"attachments", json::array({json{{"id", id}}})}}));
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    ASSERT_TRUE(entry->loop->last_turn_failed());
    const auto rejected = upstream.last_body().dump();
    EXPECT_NE(rejected.find("data:image/"), std::string::npos);
    EXPECT_EQ(rejected.find("vision_analyze"), std::string::npos);
    EXPECT_EQ(rejected.find("vision-image-reader"), std::string::npos);
    EXPECT_NE(rejected.find("Active model can read images directly: Yes"), std::string::npos);
    for (const auto& message : entry->loop->side_question_context_snapshot()) {
        if (message.role == "user") EXPECT_EQ(message.content_parts.dump().find(id), std::string::npos);
    }
    acecode::SessionOptions resume;
    resume.cwd = entry->cwd;
    resume.workspace_hash = entry->workspace_hash;
    entry.reset();
    for (const auto& prompt : {"continue with text", "after reopening"}) {
        ASSERT_TRUE(send_and_wait(fx, sid, {{"text", prompt}}));
        ASSERT_FALSE(fx.registry->acquire(sid)->loop->last_turn_failed());
        const auto body = upstream.last_body().dump();
        EXPECT_EQ(body.find("data:image/"), std::string::npos);
        EXPECT_EQ(body.find(id), std::string::npos);
        EXPECT_NE(body.find("keep this text"), std::string::npos);
        EXPECT_NE(body.find(prompt), std::string::npos);
        auto blob = cpr::Get(cpr::Url{fx.url("/api/sessions/" + sid + "/attachments/" + id + "/blob")});
        ASSERT_EQ(blob.status_code, 200);
        EXPECT_EQ(blob.text, bytes);
        if (std::string(prompt) == "continue with text") {
            fx.registry->destroy(sid);
            ASSERT_TRUE(fx.registry->resume(sid, resume));
        }
    }
    ASSERT_EQ(cpr::Put(url, headers, cpr::Body{R"({"enabled":true})"}, cpr::Timeout{5000}).status_code, 200);
    ASSERT_TRUE(send_and_wait(fx, sid, {{"text", "enabled again"}}));
    EXPECT_NE(upstream.last_body().dump().find("vision_analyze"), std::string::npos);
    EXPECT_EQ(upstream.last_body().dump().find(id), std::string::npos);
}

// 触发场景(「压缩图片」端到端):视觉模型会话里上传一张 2400x300 的图片并发消息,
// 然后在设置页关掉「压缩图片」(PUT /api/config/image-compression)再发一条纯文字。
// 期望:开启时发给模型服务的请求里是压缩版(长边 2000)并带「原尺寸 -> 压缩后尺寸」
// 的说明,会话里保存的原图不变;关闭后 config.json 落盘 enabled:false,下一次请求里
// 同一张历史图片按原图发送、没有压缩说明 —— 开关对下一次请求立即生效,不用重启。
TEST(WebServerHttp, CompressImagesSwitchControlsImagesSentToModel) {
    const bool previous_switch = acecode::image::model_image_compression_enabled();
    acecode::image::set_model_image_compression_enabled(true);
    acecode::ScopeExit restore_switch([previous_switch] {
        acecode::image::set_model_image_compression_enabled(previous_switch);
    });
    RecordingModelServer upstream;
    WebServerFixture fx;
    auto profile = key_check_profile("vision-check", upstream.base_url(), "sk-vision", "vision-model");
    profile.capabilities = {"vision"};
    install_models_and_write_config(fx, {profile}, "vision-check");
    const std::string sid = create_session_with_model(fx, "vision-check");
    ASSERT_FALSE(sid.empty());

    const std::string original = wide_gradient_ppm();
    auto upload = cpr::Post(
        cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"name", "wide.png"}, {"mime_type", "image/png"},
                       {"data_base64", acecode::base64_encode(original)}}.dump()},
        cpr::Timeout{10000});
    ASSERT_EQ(upload.status_code, 201) << upload.text;
    const std::string attachment_id = json::parse(upload.text)["attachment"]["id"].get<std::string>();
    const std::string original_url = "data:image/png;base64," + acecode::base64_encode(original);

    ASSERT_TRUE(send_and_wait(fx, sid, {{"text", "describe this"},
                                        {"attachments", json::array({json{{"id", attachment_id}}})}}));
    {
        std::vector<std::string> urls;
        std::string text;
        collect_request_parts(upstream.last_body(), urls, text);
        ASSERT_EQ(urls.size(), 1u) << upstream.last_body().dump().substr(0, 2000);
        EXPECT_NE(urls[0], original_url) << "开启「压缩图片」时不应发送原图";
        EXPECT_LT(urls[0].size(), original_url.size());
        EXPECT_NE(text.find("2400x300"), std::string::npos) << text;
        EXPECT_NE(text.find("-> 2000x250"), std::string::npos) << text;
    }
    auto blob = cpr::Get(cpr::Url{fx.url("/api/sessions/" + sid + "/attachments/" + attachment_id + "/blob")});
    ASSERT_EQ(blob.status_code, 200);
    EXPECT_EQ(blob.text, original) << "会话里保存的原图不能被改写";

    auto turned_off = cpr::Put(cpr::Url{fx.url("/api/config/image-compression")},
                               cpr::Header{{"Content-Type", "application/json"}},
                               cpr::Body{R"({"enabled":false})"}, cpr::Timeout{5000});
    ASSERT_EQ(turned_off.status_code, 200) << turned_off.text;
    EXPECT_FALSE(json::parse(turned_off.text).value("enabled", true));
    {
        std::ifstream in(fixture_config_path(fx), std::ios::binary);
        const auto saved = json::parse(in);
        EXPECT_FALSE(saved.at("image_compression").value("enabled", true));
    }
    auto read_back = cpr::Get(cpr::Url{fx.url("/api/config/image-compression")}, cpr::Timeout{5000});
    ASSERT_EQ(read_back.status_code, 200);
    EXPECT_FALSE(json::parse(read_back.text).value("enabled", true));

    ASSERT_TRUE(send_and_wait(fx, sid, {{"text", "and again"}}));
    {
        std::vector<std::string> urls;
        std::string text;
        collect_request_parts(upstream.last_body(), urls, text);
        ASSERT_EQ(urls.size(), 1u);
        EXPECT_EQ(urls[0], original_url) << "关闭后历史图片应按原图发送";
        EXPECT_EQ(text.find("Image compressed"), std::string::npos) << text;
    }
}

// 触发场景(用户场景 2,手改入口):daemon 运行中、会话 A 开着,先把 config.json
// 里的大模型配置全部删掉,再写进一套全新的配置,然后点输入框模型菜单里的
// 「刷新模型列表」(会话里点一次、首页点一次)。期望:点一次就只列出新的这一套,
// 旧的消失,默认模型是新设的那个;会话 A 能切到新模型并调用成功(新配置真的
// 可用,不只是名字出现在列表里)。
TEST(WebServerHttp, ModelListRefreshShowsProfilesRecreatedByHandInConfigJson) {
    KeyCheckingModelServer upstream({"sk-old", "sk-new-a", "sk-new-b"});
    WebServerFixture fx;
    install_models_and_write_config(
        fx,
        {key_check_profile("old-a", upstream.base_url(), "sk-old", "old-model-a"),
         key_check_profile("old-b", upstream.base_url(), "sk-old", "old-model-b")},
        "old-a");
    const std::string sid = create_session_with_model(fx, "old-a");
    ASSERT_FALSE(sid.empty());
    const auto warmup = chat_in_session(fx, sid, "旧配置先聊一句");
    ASSERT_TRUE(warmup.completed);
    EXPECT_FALSE(warmup.failed);

    // 1. 删除全部大模型配置。
    edit_config_json_by_hand(fx, [](json& config) {
        config["saved_models"] = json::array();
        config.erase("default_model_name");
    });
    // 2. 建立一套新的配置。
    edit_config_json_by_hand(fx, [&](json& config) {
        config["saved_models"] = json::array({
            openai_model_json("new-a", upstream.base_url(), "sk-new-a", "new-model-a"),
            openai_model_json("new-b", upstream.base_url(), "sk-new-b", "new-model-b"),
        });
        config["default_model_name"] = "new-a";
    });

    // 3. 会话 A 里点「刷新模型列表」。
    const std::vector<std::string> expected{"new-a", "new-b"};
    const auto in_session = click_refresh_model_list(fx, sid);
    ASSERT_EQ(in_session.list_status, 200);
    EXPECT_EQ(in_session.names, expected);
    EXPECT_EQ(in_session.reload_status, 200);

    // 4. 首页点「刷新模型列表」:列表同样只有新的,默认模型是新设的那个。
    const auto on_home = click_refresh_model_list(fx, "");
    ASSERT_EQ(on_home.list_status, 200);
    EXPECT_EQ(on_home.names, expected);
    EXPECT_EQ(on_home.default_name, "new-a");

    // 5. 会话 A 切到刷新出来的新模型并聊天:用的是新配置的 key 与模型。
    auto switched = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/model")},
                              cpr::Header{{"Content-Type", "application/json"}},
                              cpr::Body{R"({"name":"new-b"})"}, cpr::Timeout{5000});
    ASSERT_EQ(switched.status_code, 200) << switched.text;
    const auto after = chat_in_session(fx, sid, "用新配置聊一句");
    ASSERT_TRUE(after.completed);
    EXPECT_FALSE(after.failed);
    EXPECT_EQ(after.reply, "reply from new-model-b");
    EXPECT_EQ(upstream.requests_with_key("sk-new-b"), 1u);
}

// 触发场景(用户场景 2,设置页入口):同样先删光、再建一套新的,但通过设置页
// 接口完成(DELETE / POST /api/models、设为默认),然后点「刷新模型列表」。
// 期望与手改一致:只列出新的一套、默认是新设的,会话 A 切过去能调用成功。
TEST(WebServerHttp, ModelListRefreshShowsProfilesRecreatedFromSettings) {
    KeyCheckingModelServer upstream({"sk-old", "sk-new-a", "sk-new-b"});
    WebServerFixture fx;
    install_models_and_write_config(
        fx,
        {key_check_profile("old-a", upstream.base_url(), "sk-old", "old-model-a"),
         key_check_profile("old-b", upstream.base_url(), "sk-old", "old-model-b")},
        "old-a");
    const std::string sid = create_session_with_model(fx, "old-a");
    ASSERT_FALSE(sid.empty());
    const auto warmup = chat_in_session(fx, sid, "旧配置先聊一句");
    ASSERT_TRUE(warmup.completed);
    EXPECT_FALSE(warmup.failed);
    const cpr::Header headers{{"Content-Type", "application/json"}};

    for (const char* name : {"old-a", "old-b"}) {
        auto removed = cpr::Delete(cpr::Url{fx.url(std::string("/api/models/") + name)},
                                   cpr::Timeout{5000});
        ASSERT_EQ(removed.status_code, 200) << name << ": " << removed.text;
    }
    auto empty = cpr::Get(cpr::Url{fx.url("/api/models")}, cpr::Timeout{5000});
    ASSERT_EQ(empty.status_code, 200);
    EXPECT_TRUE(json::parse(empty.text).empty()) << empty.text;

    for (const auto& [name, key, model] : std::vector<std::array<std::string, 3>>{
             {"new-a", "sk-new-a", "new-model-a"}, {"new-b", "sk-new-b", "new-model-b"}}) {
        auto added = cpr::Post(cpr::Url{fx.url("/api/models")}, headers,
                               cpr::Body{openai_model_json(name, upstream.base_url(), key, model).dump()},
                               cpr::Timeout{5000});
        ASSERT_EQ(added.status_code, 200) << name << ": " << added.text;
    }
    auto made_default = cpr::Post(cpr::Url{fx.url("/api/config/default-model")}, headers,
                                  cpr::Body{R"({"name":"new-a"})"}, cpr::Timeout{5000});
    ASSERT_EQ(made_default.status_code, 200) << made_default.text;

    const std::vector<std::string> expected{"new-a", "new-b"};
    const auto in_session = click_refresh_model_list(fx, sid);
    ASSERT_EQ(in_session.list_status, 200);
    EXPECT_EQ(in_session.names, expected);
    EXPECT_EQ(in_session.reload_status, 200);
    const auto on_home = click_refresh_model_list(fx, "");
    ASSERT_EQ(on_home.list_status, 200);
    EXPECT_EQ(on_home.names, expected);
    EXPECT_EQ(on_home.default_name, "new-a");

    auto switched = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/model")}, headers,
                              cpr::Body{R"({"name":"new-b"})"}, cpr::Timeout{5000});
    ASSERT_EQ(switched.status_code, 200) << switched.text;
    const auto after = chat_in_session(fx, sid, "用新配置聊一句");
    ASSERT_TRUE(after.completed);
    EXPECT_FALSE(after.failed);
    EXPECT_EQ(after.reply, "reply from new-model-b");
    EXPECT_EQ(upstream.requests_with_key("sk-new-b"), 1u);
}

// 触发场景:登录着账号,用户在首页把模型换成自己配置的那个(POST /api/config/default-model),
// 接着改了默认权限,每次之后页面都重新读一遍模型列表(GET /api/models?session_models=1)。
// 期望:账号里的模型一直在列表里,也还能用它建会话,不用等下一次账号同步。
// 回归:保存设置会把内存里的账号目录冲掉,列表只剩自定义模型,手点刷新才回来。
TEST(WebServerHttp, AccountModelsStayListedAfterSavingASetting) {
    WebServerFixture fx;
    install_models_and_write_config(
        fx, {key_check_profile("own", "http://127.0.0.1:9/", "sk-own", "own-model")}, "");
    auto catalog = std::make_shared<acecode::DesktopCatalog>();
    acecode::ModelProfile aurora;
    aurora.name = "(acecode:42) aurora";
    aurora.provider = "openai";
    aurora.model = "aurora";
    catalog->profiles.push_back(aurora);
    {
        std::unique_lock<std::shared_mutex> lock(fx.app_config_mu);
        fx.cfg.desktop_catalog = catalog;
    }
    const auto listed = [&fx] {
        std::vector<std::string> names;
        const auto reply = cpr::Get(cpr::Url{fx.url("/api/models?session_models=1")}, cpr::Timeout{5000});
        EXPECT_EQ(reply.status_code, 200) << reply.text;
        for (const auto& item : json::parse(reply.text)) names.push_back(item.value("name", std::string{}));
        return names;
    };
    const std::vector<std::string> expected{"own", aurora.name};
    ASSERT_EQ(listed(), expected);

    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto made_default = cpr::Post(cpr::Url{fx.url("/api/config/default-model")}, headers,
                                        cpr::Body{R"({"name":"own"})"}, cpr::Timeout{5000});
    ASSERT_EQ(made_default.status_code, 200) << made_default.text;
    EXPECT_EQ(listed(), expected);

    const auto permission = cpr::Put(cpr::Url{fx.url("/api/config/default-permission-mode")}, headers,
                                     cpr::Body{R"({"mode":"plan"})"}, cpr::Timeout{5000});
    ASSERT_EQ(permission.status_code, 200) << permission.text;
    EXPECT_EQ(listed(), expected);
}

// 触发场景:「新会话沿用上次选择的模型」(web_ui.new_session_last_model)默认开着。用户在会话 A
// 里把模型从默认的 first 换成 second,然后回首页(GET /api/config/default-model),再按 Alt+N
// (POST /api/sessions 不带模型名)。之后在设置里关掉开关;最后再打开,但上次选的模型已被删除。
// 期望:开着时首页拿到 last_selected_model=second,Alt+N 建出的会话也用 second,默认模型不变;
// 关掉后首页不带这个字段,Alt+N 建出的会话回到默认模型 first(与加开关前一样);
// 上次选的模型被删掉后,即使开着也退回默认模型,不会建出一个用不存在模型的会话。
TEST(WebServerHttp, NewSessionFollowsLastSelectedModelOnlyWhileEnabled) {
    WebServerFixture fx;
    install_models_and_write_config(
        fx, {key_check_profile("first", "http://127.0.0.1:9/v1", "sk-first", "first-model"),
             key_check_profile("second", "http://127.0.0.1:9/v1", "sk-second", "second-model")},
        "first");
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto home = [&] {
        auto r = cpr::Get(cpr::Url{fx.url("/api/config/default-model")}, cpr::Timeout{5000});
        EXPECT_EQ(r.status_code, 200) << r.text;
        return json::parse(r.text);
    };
    const auto alt_n_model = [&] {
        auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")}, headers, cpr::Body{"{}"},
                                 cpr::Timeout{5000});
        EXPECT_EQ(created.status_code, 201) << created.text;
        const auto sid = json::parse(created.text).value("session_id", std::string{});
        auto model = cpr::Get(cpr::Url{fx.url("/api/sessions/" + sid + "/model")}, cpr::Timeout{5000});
        EXPECT_EQ(model.status_code, 200) << model.text;
        return json::parse(model.text).value("name", std::string{});
    };

    EXPECT_FALSE(home().contains("last_selected_model")) << "还没选过模型";
    EXPECT_EQ(alt_n_model(), "first");

    const std::string sid = create_session_with_model(fx, "first");
    ASSERT_FALSE(sid.empty());
    auto switched = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/model")}, headers,
                              cpr::Body{R"({"name":"second"})"}, cpr::Timeout{5000});
    ASSERT_EQ(switched.status_code, 200) << switched.text;
    EXPECT_EQ(home().value("last_selected_model", std::string{}), "second");
    EXPECT_EQ(home().value("name", std::string{}), "first") << "默认模型不跟着变";
    EXPECT_EQ(alt_n_model(), "second");

    const auto prefs = cpr::Url{fx.url("/api/config/ui-preferences")};
    EXPECT_EQ(json::parse(cpr::Get(prefs).text)["new_session_last_model"], true);
    EXPECT_EQ(cpr::Put(prefs, headers, cpr::Body{R"({"new_session_last_model":"off"})"}).status_code, 400);
    auto off = cpr::Put(prefs, headers, cpr::Body{R"({"new_session_last_model":false})"});
    ASSERT_EQ(off.status_code, 200) << off.text;
    EXPECT_EQ(json::parse(off.text)["new_session_last_model"], false);
    EXPECT_FALSE(home().contains("last_selected_model"));
    EXPECT_EQ(alt_n_model(), "first");

    ASSERT_EQ(cpr::Put(prefs, headers, cpr::Body{R"({"new_session_last_model":true})"}).status_code, 200);
    EXPECT_EQ(alt_n_model(), "second");
    auto removed = cpr::Delete(cpr::Url{fx.url("/api/models/second")}, cpr::Timeout{5000});
    ASSERT_EQ(removed.status_code, 200) << removed.text;
    EXPECT_FALSE(home().contains("last_selected_model"));
    EXPECT_EQ(alt_n_model(), "first");

    // 首页选了登录账号的模型时前端单独记一次:不认识的名字拒收,不写进 state.json。
    EXPECT_EQ(cpr::Put(cpr::Url{fx.url("/api/config/last-selected-model")}, headers,
                       cpr::Body{R"({"name":"missing"})"}, cpr::Timeout{5000}).status_code, 404);
    EXPECT_EQ(cpr::Put(cpr::Url{fx.url("/api/config/last-selected-model")}, headers,
                       cpr::Body{R"({"name":""})"}, cpr::Timeout{5000}).status_code, 400);
    auto remembered = cpr::Put(cpr::Url{fx.url("/api/config/last-selected-model")}, headers,
                               cpr::Body{R"({"name":"first"})"}, cpr::Timeout{5000});
    EXPECT_EQ(remembered.status_code, 200) << remembered.text;
    EXPECT_EQ(home().value("last_selected_model", std::string{}), "first");
}

TEST(WebServerHttp, PostModelsTestAuthenticatesAndDoesNotSaveDraft) {
    std::atomic<int> requests{0};
    LocalUpdateServer upstream([&](httplib::Server& server) {
        server.Post("/chat/completions", [&](const httplib::Request& request,
                                              httplib::Response& response) {
            ++requests;
            EXPECT_EQ(json::parse(request.body)["messages"][0]["content"], "Reply with OK.");
            response.set_content(R"({"choices":[{"message":{"content":"OK"}}]})", "application/json");
        });
    });
    WebServerFixture fx;
    const auto before = acecode::web::list_models(fx.cfg);
    const auto before_disk = read_text(fx.tmp_dir / "config.json");
    const json input = {{"provider", "openai"}, {"model", "test-model"},
                        {"base_url", upstream.base_url()}, {"api_key", "fake-key"}};
    const std::string origin = "http://localhost:5173";
    auto rejected = cpr::Post(cpr::Url{fx.url("/api/models/test")},
        cpr::Header{{"Origin", origin}, {"Content-Type", "application/json"}},
        cpr::Body{input.dump()});
    EXPECT_EQ(rejected.status_code, 401);
    EXPECT_EQ(requests.load(), 0);
    const cpr::Header headers{{"Origin", origin}, {"Content-Type", "application/json"},
                              {"X-ACECode-Token", "smoke-token"}};
    auto result = cpr::Post(cpr::Url{fx.url("/api/models/test")}, headers, cpr::Body{input.dump()});
    EXPECT_EQ(result.status_code, 200) << result.text;
    EXPECT_EQ(json::parse(result.text), (json{{"ok", true}}));
    EXPECT_EQ(requests.load(), 1);
    EXPECT_EQ(acecode::web::list_models(fx.cfg), before);
    EXPECT_EQ(read_text(fx.tmp_dir / "config.json"), before_disk);
    auto malformed = cpr::Post(cpr::Url{fx.url("/api/models/test")}, headers, cpr::Body{"{secret"});
    EXPECT_EQ(malformed.status_code, 400);
    EXPECT_EQ(json::parse(malformed.text)["error"], "BAD_JSON");
    EXPECT_EQ(malformed.text.find("secret"), std::string::npos);
}

// 场景:POST /api/models/probe 不支持没有模型列表接口的 provider(codex)。这里走
// 400 分支,不发真实网络请求,用于固定 route wiring + 错误码。
TEST(WebServerHttp, PostModelsProbeRejectsUnsupportedProvider) {
    WebServerFixture fx;
    json req = {
        {"provider", "codex"},
        {"base_url", "http://localhost:1234/v1"},
    };
    auto r = cpr::Post(cpr::Url{fx.url("/api/models/probe")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 400) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["error"], "UNKNOWN_PROVIDER");
}

// 触发场景:自定义 Anthropic 兼容网关点「探测模型」,Base URL 写到 /v1。
// 期望行为:请求 GET <base_url>/models,带 x-api-key、anthropic-version 和自定义请求头,
// 不带 OpenAI 的 Authorization;按 has_more / last_id → after_id 翻页把两页合并,
// 并读出 max_input_tokens 作为上下文窗口。
TEST(WebServerHttp, PostModelsProbeUsesAnthropicModelsApiWithPagination) {
    std::mutex mu;
    std::vector<std::string> seen_after_ids;
    std::string seen_api_key;
    std::string seen_version;
    std::string seen_authorization;
    std::string seen_probe_header;
    LocalUpdateServer upstream([&](httplib::Server& s) {
        s.Get("/anthropic/v1/models", [&](const httplib::Request& req, httplib::Response& res) {
            const std::string after = req.get_param_value("after_id");
            {
                std::lock_guard<std::mutex> lk(mu);
                seen_after_ids.push_back(after);
                seen_api_key = req.get_header_value("x-api-key");
                seen_version = req.get_header_value("anthropic-version");
                seen_authorization = req.get_header_value("Authorization");
                seen_probe_header = req.get_header_value("X-Probe");
            }
            if (after.empty()) {
                res.set_content(R"({"data":[{"type":"model","id":"claude-a","display_name":"A",
                    "max_input_tokens":200000}],"has_more":true,"first_id":"claude-a",
                    "last_id":"claude-a"})", "application/json");
            } else {
                res.set_content(R"({"data":[{"type":"model","id":"claude-b","display_name":"B"}],
                    "has_more":false,"first_id":"claude-b","last_id":"claude-b"})",
                    "application/json");
            }
        });
    });

    WebServerFixture fx;
    json req = {
        {"catalog_provider_id", "custom-anthropic"},
        {"provider", "anthropic"},
        // base_url() 自带结尾的 "/";再带一个尾斜杠验证探测会裁掉它。
        {"base_url", upstream.base_url() + "anthropic/v1/"},
        {"api_key", "sk-ant-probe"},
        {"request_headers", {{"X-Probe", "acecode"}}},
    };
    auto r = cpr::Post(cpr::Url{fx.url("/api/models/probe")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["models"], json::array({"claude-a", "claude-b"}));
    EXPECT_EQ(j["model_context_windows"]["claude-a"], 200000);

    std::lock_guard<std::mutex> lk(mu);
    EXPECT_EQ(seen_after_ids, (std::vector<std::string>{"", "claude-a"}));
    EXPECT_EQ(seen_api_key, "sk-ant-probe");
    EXPECT_EQ(seen_version, "2023-06-01");
    EXPECT_TRUE(seen_authorization.empty());
    EXPECT_EQ(seen_probe_header, "acecode");
}

// 场景:POST /api/models/probe 对 OpenAI-compatible /models 请求发送自定义 header。
TEST(WebServerHttp, PostModelsProbeAppliesCustomRequestHeaders) {
    std::mutex mu;
    std::string seen_probe_header;
    LocalUpdateServer upstream([&](httplib::Server& s) {
        s.Get("/models", [&](const httplib::Request& req, httplib::Response& res) {
            {
                std::lock_guard<std::mutex> lk(mu);
                seen_probe_header = req.get_header_value("X-Probe");
            }
            res.set_content(R"({"data":[{"id":"probe-model"}]})", "application/json");
        });
    });

    WebServerFixture fx;
    json req = {
        {"provider", "openai"},
        {"base_url", upstream.base_url()},
        {"api_key", "sk-probe"},
        {"request_headers", {{"X-Probe", "acecode"}}},
    };
    auto r = cpr::Post(cpr::Url{fx.url("/api/models/probe")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    ASSERT_TRUE(j["models"].is_array());
    ASSERT_EQ(j["models"].size(), 1u);
    EXPECT_EQ(j["models"][0], "probe-model");

    std::lock_guard<std::mutex> lk(mu);
    EXPECT_EQ(seen_probe_header, "acecode");
}

// A successful upstream probe is persisted under an opaque connection digest.
// Cache reads and misses are local-only and therefore cannot increment the
// upstream request counter.
TEST(WebServerHttp, ModelsProbeCachePersistsWithoutLeakingConnectionSecrets) {
    std::atomic<int> upstream_requests{0};
    LocalUpdateServer upstream([&](httplib::Server& s) {
        s.Get("/models", [&](const httplib::Request&, httplib::Response& res) {
            ++upstream_requests;
            res.set_content(
                R"({"data":[{"id":"cached-model","context_window":196000}]})",
                "application/json");
        });
    });

    WebServerFixture fx;
    json req = {
        {"catalog_provider_id", "custom-openai"},
        {"provider", "openai"},
        {"base_url", upstream.base_url() + "/"},
        {"api_key", "sk-cache-secret"},
        {"request_headers", {{"X-Cache-Secret", "header-cache-secret"}}},
    };

    auto probed = cpr::Post(cpr::Url{fx.url("/api/models/probe")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{req.dump()});
    ASSERT_EQ(probed.status_code, 200) << probed.text;
    const auto probe_body = json::parse(probed.text);
    EXPECT_EQ(probe_body["models"], json::array({"cached-model"}));
    EXPECT_EQ(probe_body["model_context_windows"]["cached-model"], 196000);
    EXPECT_TRUE(probe_body["cache_persisted"].get<bool>());
    EXPECT_EQ(upstream_requests.load(), 1);

    // Trailing slash normalization keeps the same connection identity.
    req["base_url"] = upstream.base_url();
    auto cached = cpr::Post(cpr::Url{fx.url("/api/models/probe/cache")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{req.dump()});
    ASSERT_EQ(cached.status_code, 200) << cached.text;
    const auto cached_body = json::parse(cached.text);
    EXPECT_TRUE(cached_body["cached"].get<bool>());
    EXPECT_EQ(cached_body["models"], json::array({"cached-model"}));
    EXPECT_EQ(cached_body["model_context_windows"]["cached-model"], 196000);
    EXPECT_EQ(upstream_requests.load(), 1);

    req["api_key"] = "sk-different-secret";
    auto missed = cpr::Post(cpr::Url{fx.url("/api/models/probe/cache")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{req.dump()});
    ASSERT_EQ(missed.status_code, 200) << missed.text;
    EXPECT_FALSE(json::parse(missed.text)["cached"].get<bool>());
    EXPECT_EQ(upstream_requests.load(), 1);

    const std::string persisted = read_text(fx.state_file_path);
    EXPECT_NE(persisted.find("cached-model"), std::string::npos);
    EXPECT_EQ(persisted.find(upstream.base_url()), std::string::npos);
    EXPECT_EQ(persisted.find("sk-cache-secret"), std::string::npos);
    EXPECT_EQ(persisted.find("X-Cache-Secret"), std::string::npos);
    EXPECT_EQ(persisted.find("header-cache-secret"), std::string::npos);
}

// 场景:probe header 模板引用不存在的环境变量时,在发网前返回 400。
TEST(WebServerHttp, PostModelsProbeRejectsMissingRequestHeaderEnv) {
    ScopedEnvOverride missing("ACE_MISSING_PROBE_HEADER", std::nullopt);
    WebServerFixture fx;
    json req = {
        {"provider", "openai"},
        {"base_url", "http://127.0.0.1:1/v1"},
        {"api_key", "sk-probe"},
        {"request_headers", {{"X-Probe", "{env:ACE_MISSING_PROBE_HEADER}"}}},
    };
    auto r = cpr::Post(cpr::Url{fx.url("/api/models/probe")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 400) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["error"], "INVALID_REQUEST_HEADER");
    EXPECT_NE(j["message"].get<std::string>().find("ACE_MISSING_PROBE_HEADER"),
              std::string::npos);
}

// 场景:Copilot 模型探测需要先通过 desktop/web 登录;无 token 时必须走
// 401,且不能尝试真实网络。
TEST(WebServerHttp, PostModelsProbeCopilotRequiresAuthWhenNoToken) {
    auto temp_home = std::filesystem::temp_directory_path() /
                     ("acecode_copilot_home_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{temp_home};
    ScopedHomeOverride home(temp_home);
    WebServerFixture fx;
    json req = {{"provider", "copilot"}};

    auto r = cpr::Post(cpr::Url{fx.url("/api/models/probe")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 401) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["error"], "COPILOT_AUTH_REQUIRED");
}

// Grok model discovery is a managed path. Missing local OAuth credentials
// must fail before any upstream request is attempted.
TEST(WebServerHttp, PostModelsProbeGrokRequiresAuthWhenNoCredentials) {
    auto temp_home = std::filesystem::temp_directory_path() /
                     ("acecode_grok_home_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{temp_home};
    ScopedHomeOverride home(temp_home);
    WebServerFixture fx;

    auto r = cpr::Post(cpr::Url{fx.url("/api/models/probe")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{json{{"provider", "grok"}}.dump()});
    ASSERT_EQ(r.status_code, 401) << r.text;
    const auto body = json::parse(r.text);
    EXPECT_EQ(body["error"], "GROK_AUTH_REQUIRED");
    EXPECT_EQ(r.text.find("access_token"), std::string::npos);
    EXPECT_EQ(r.text.find("refresh_token"), std::string::npos);
}

// 场景:desktop/web Copilot auth 状态和退出只读写 github_token 文件,
// 不碰 saved_models,也不泄漏 token 内容。
TEST(WebServerHttp, CopilotAuthStatusAndLogoutUseSavedTokenOnly) {
    auto temp_home = std::filesystem::temp_directory_path() /
                     ("acecode_copilot_auth_home_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{temp_home};
    ScopedHomeOverride home(temp_home);
    WebServerFixture fx;

    auto initial = cpr::Get(cpr::Url{fx.url("/api/copilot/auth")});
    ASSERT_EQ(initial.status_code, 200) << initial.text;
    auto initial_body = json::parse(initial.text);
    EXPECT_EQ(initial_body["has_token"], false);
    EXPECT_EQ(initial_body["authenticated"], false);
    EXPECT_EQ(initial.text.find("gho-secret"), std::string::npos);

    acecode::save_github_token("gho-secret-test");
    auto with_token = cpr::Get(cpr::Url{fx.url("/api/copilot/auth")});
    ASSERT_EQ(with_token.status_code, 200) << with_token.text;
    auto with_token_body = json::parse(with_token.text);
    EXPECT_EQ(with_token_body["has_token"], true);
    EXPECT_EQ(with_token_body["authenticated"], true);
    EXPECT_EQ(with_token.text.find("gho-secret-test"), std::string::npos);
    ASSERT_EQ(fx.cfg.saved_models.size(), 1u);

    auto logout = cpr::Delete(cpr::Url{fx.url("/api/copilot/auth")});
    ASSERT_EQ(logout.status_code, 200) << logout.text;
    EXPECT_FALSE(acecode::has_saved_github_token());
    EXPECT_EQ(fx.cfg.saved_models.size(), 1u);
}

// Grok status/logout operate only on ~/.acecode/grok_auth.json. The daemon
// never exposes either OAuth token or account identity to WebUI.
TEST(WebServerHttp, GrokAuthStatusAndLogoutNeverExposeCredentials) {
    auto temp_home = std::filesystem::temp_directory_path() /
                     ("acecode_grok_auth_home_" + std::to_string(std::random_device{}()));
    RemoveTreeOnExit cleanup{temp_home};
    ScopedHomeOverride home(temp_home);
    WebServerFixture fx;

    auto initial = cpr::Get(cpr::Url{fx.url("/api/grok/auth")});
    ASSERT_EQ(initial.status_code, 200) << initial.text;
    EXPECT_EQ(json::parse(initial.text)["authenticated"], false);

    acecode::GrokAuthTokens tokens;
    tokens.access_token = "grok-access-secret";
    tokens.refresh_token = "grok-refresh-secret";
    tokens.expires_at = 4102444800;
    tokens.user_id = "private-user-id";
    tokens.email = "private@example.test";
    std::string save_error;
    ASSERT_TRUE(acecode::save_grok_auth_tokens(tokens, "", &save_error)) << save_error;

    auto connected = cpr::Get(cpr::Url{fx.url("/api/grok/auth")});
    ASSERT_EQ(connected.status_code, 200) << connected.text;
    const auto connected_body = json::parse(connected.text);
    EXPECT_EQ(connected_body["provider"], "grok");
    EXPECT_EQ(connected_body["authenticated"], true);
    for (const char* secret : {"grok-access-secret", "grok-refresh-secret",
                               "private-user-id", "private@example.test",
                               "access_token", "refresh_token"}) {
        EXPECT_EQ(connected.text.find(secret), std::string::npos) << secret;
    }
    ASSERT_EQ(fx.cfg.saved_models.size(), 1u);

    auto malformed = cpr::Post(
        cpr::Url{fx.url("/api/grok/auth/device/poll")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"device_code":""})"});
    ASSERT_EQ(malformed.status_code, 400) << malformed.text;
    EXPECT_EQ(json::parse(malformed.text)["error"], "GROK_DEVICE_CODE_REQUIRED");

    auto logout = cpr::Delete(cpr::Url{fx.url("/api/grok/auth")});
    ASSERT_EQ(logout.status_code, 200) << logout.text;
    EXPECT_EQ(json::parse(logout.text)["authenticated"], false);
    EXPECT_FALSE(acecode::has_saved_grok_auth());
    EXPECT_EQ(fx.cfg.saved_models.size(), 1u);
}

// 场景:POST /api/models 重名 → 409 NAME_TAKEN(saved_models_editor 校验)。
// 第一次提交建立基线;第二次同 name 必须被拒,且 cfg 不重复。
TEST(WebServerHttp, PostModelsDuplicateNameRejectedWith409) {
    WebServerFixture fx;
    json req = {
        {"name", "dup-name"},
        {"provider", "copilot"},
        {"model", "gpt-4o"},
    };
    auto first = cpr::Post(cpr::Url{fx.url("/api/models")},
                           cpr::Header{{"Content-Type", "application/json"}},
                           cpr::Body{req.dump()});
    ASSERT_EQ(first.status_code, 200) << first.text;

    auto second = cpr::Post(cpr::Url{fx.url("/api/models")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{req.dump()});
    ASSERT_EQ(second.status_code, 409) << second.text;
    auto j = json::parse(second.text);
    EXPECT_EQ(j["error"], "NAME_TAKEN");
    // cfg 不应出现两条同 name 条目
    EXPECT_EQ(fx.cfg.saved_models.size(), 2u);
}

// 场景:POST /api/config/default-model body name 不在 saved_models
// → 404 NOT_FOUND;cfg.default_model_name 不变。
// 回归表现:用户在 picker 里随便输入一个名字也能被 set 成 default,然后
// 启动时 model_resolver 解析失败。
TEST(WebServerHttp, PostDefaultModelUnknownNameReturns404) {
    WebServerFixture fx;
    fx.cfg.default_model_name = "previous-default";

    json req = {{"name", "totally-not-a-real-model"}};
    auto r = cpr::Post(cpr::Url{fx.url("/api/config/default-model")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{req.dump()});
    ASSERT_EQ(r.status_code, 404) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["error"], "NOT_FOUND");
    EXPECT_EQ(fx.cfg.default_model_name, "previous-default")
        << "校验失败时不应改 default_model_name";
}

// 场景: DELETE 默认 saved model 不再被 default 指针保护;删除成功后同步清空
// default_model_name,避免配置里留下悬空默认指针。
TEST(WebServerHttp, DeleteDefaultModelClearsDefaultModelName) {
    WebServerFixture fx;
    fx.cfg.default_model_name = "fixture-copilot";

    auto r = cpr::Delete(cpr::Url{fx.url("/api/models/fixture-copilot")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    EXPECT_TRUE(fx.cfg.saved_models.empty());
    EXPECT_TRUE(fx.cfg.default_model_name.empty());
}

// 场景: active idle session 引用的 saved model 被删除时,删除成功;随后
// session model state 暴露 deleted=true,让 UI 显示 name (deleted)。
TEST(WebServerHttp, DeleteIdleActiveSessionModelReturnsDeletedState) {
    WebServerFixture fx;
    acecode::ModelProfile fast;
    fast.name = "fast";
    fast.provider = "copilot";
    fast.model = "fast-model";
    fx.cfg.saved_models.push_back(fast);

    acecode::SessionOptions opts;
    opts.model_name = "fast";
    const std::string id = fx.registry->create(opts);

    auto r = cpr::Delete(cpr::Url{fx.url("/api/models/fast")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    ASSERT_EQ(fx.cfg.saved_models.size(), 1u);
    EXPECT_EQ(fx.cfg.saved_models[0].name, "fixture-copilot");

    auto state = cpr::Get(cpr::Url{fx.url("/api/sessions/" + id + "/model")});
    ASSERT_EQ(state.status_code, 200) << state.text;
    auto j = json::parse(state.text);
    EXPECT_EQ(j["name"], "fast");
    EXPECT_EQ(j["deleted"], true);
    EXPECT_EQ(j["provider"], "");
    EXPECT_EQ(j["model"], "");
}

// 场景: active busy session 正在使用某 saved model 时,DELETE 返回 409 且
// 不删除 profile,也不改 default_model_name。
TEST(WebServerHttp, DeleteBusyActiveSessionModelReturnsConflict) {
    WebServerFixture fx;
    acecode::ModelProfile busy;
    busy.name = "busy-fast";
    busy.provider = "copilot";
    busy.model = "busy-model";
    fx.cfg.saved_models.push_back(busy);
    fx.cfg.default_model_name = "busy-fast";

    acecode::SessionOptions opts;
    opts.model_name = "busy-fast";
    const std::string id = fx.registry->create(opts);
    auto entry = fx.registry->acquire(id);
    ASSERT_TRUE(entry);
    auto blocker = std::make_shared<BlockingProvider>();
    ASSERT_TRUE(entry->model_binding);
    install_test_provider(*entry, blocker);

    entry->loop->submit("hold provider");
    ASSERT_TRUE(blocker->wait_for_started(2s));

    auto r = cpr::Delete(cpr::Url{fx.url("/api/models/busy-fast")});
    blocker->release();
    for (int i = 0; i < 100 && entry->loop->is_busy(); ++i) {
        std::this_thread::sleep_for(10ms);
    }

    ASSERT_EQ(r.status_code, 409) << r.text;
    auto j = json::parse(r.text);
    EXPECT_EQ(j["error"], "MODEL_IN_USE");
    EXPECT_NE(std::find_if(fx.cfg.saved_models.begin(),
                           fx.cfg.saved_models.end(),
                           [](const acecode::ModelProfile& p) {
                               return p.name == "busy-fast";
                           }),
              fx.cfg.saved_models.end());
    EXPECT_EQ(fx.cfg.default_model_name, "busy-fast");
}

// 场景:预设名含 `/`、`:`、空格、`+`、中文等会被前端 encodeURIComponent 转义的
// 字符(如 OpenRouter / OpenAI 兼容模型 ID `poolside/laguna-xs.2:free`)。
// 验证 PUT 更新、busy 删除保护、DELETE 删除以及非法百分号编码拒绝均正确工作。
TEST(WebServerHttp, PutAndDeleteModelDecodePercentEncodedPathSegment) {
    WebServerFixture fx;
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const std::string original_name = "poolside/laguna-xs.2:free";
    const std::string encoded_original = "poolside%2Flaguna-xs.2%3Afree";
    const std::string renamed_name =
        std::string("poolside/laguna-xs.2:free ") + u8"副本+1";
    const std::string encoded_renamed =
        "poolside%2Flaguna-xs.2%3Afree%20%E5%89%AF%E6%9C%AC%2B1";

    auto added = cpr::Post(
        cpr::Url{fx.url("/api/models")},
        headers,
        cpr::Body{json{
            {"name", original_name},
            {"provider", "openai"},
            {"model", original_name},
            {"base_url", "https://api.example.com/v1"},
            {"api_key", "sk-special-1"},
            {"context_window", 128000},
        }.dump()});
    ASSERT_EQ(added.status_code, 200) << added.text;

    auto edited = cpr::Put(
        cpr::Url{fx.url("/api/models/" + encoded_original)},
        headers,
        cpr::Body{json{
            {"name", original_name},
            {"provider", "openai"},
            {"model", original_name},
            {"base_url", "https://api.example.com/v1"},
            {"context_window", 256000},
        }.dump()});
    ASSERT_EQ(edited.status_code, 200) << edited.text;
    EXPECT_EQ(json::parse(edited.text)["context_window"], 256000);

    auto renamed = cpr::Put(
        cpr::Url{fx.url("/api/models/" + encoded_original)},
        headers,
        cpr::Body{json{
            {"name", renamed_name},
            {"provider", "openai"},
            {"model", original_name},
            {"base_url", "https://api.example.com/v1"},
            {"context_window", 256000},
        }.dump()});
    ASSERT_EQ(renamed.status_code, 200) << renamed.text;
    EXPECT_EQ(json::parse(renamed.text)["name"], renamed_name);

    auto set_default = cpr::Post(
        cpr::Url{fx.url("/api/config/default-model")},
        headers,
        cpr::Body{json{{"name", renamed_name}}.dump()});
    ASSERT_EQ(set_default.status_code, 200) << set_default.text;
    EXPECT_EQ(fx.cfg.default_model_name, renamed_name);

    // 正在被 busy session 使用时,编码后的 DELETE 也必须命中 MODEL_IN_USE。
    acecode::SessionOptions opts;
    opts.model_name = renamed_name;
    const std::string sid = fx.registry->create(opts);
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    auto blocker = std::make_shared<BlockingProvider>();
    ASSERT_TRUE(entry->model_binding);
    install_test_provider(*entry, blocker);
    entry->loop->submit("hold encoded model");
    ASSERT_TRUE(blocker->wait_for_started(2s));

    auto blocked = cpr::Delete(cpr::Url{fx.url("/api/models/" + encoded_renamed)});
    blocker->release();
    for (int i = 0; i < 100 && entry->loop->is_busy(); ++i) {
        std::this_thread::sleep_for(10ms);
    }
    ASSERT_EQ(blocked.status_code, 409) << blocked.text;
    EXPECT_EQ(json::parse(blocked.text)["error"], "MODEL_IN_USE");

    auto removed = cpr::Delete(cpr::Url{fx.url("/api/models/" + encoded_renamed)});
    ASSERT_EQ(removed.status_code, 200) << removed.text;
    EXPECT_TRUE(fx.cfg.default_model_name.empty());
    EXPECT_EQ(std::find_if(fx.cfg.saved_models.begin(),
                           fx.cfg.saved_models.end(),
                           [&](const acecode::ModelProfile& p) {
                               return p.name == renamed_name;
                           }),
              fx.cfg.saved_models.end());
}

// 场景:路径段含非法百分号编码或 %00 时,PUT/DELETE /api/models/<name> 与
// GET /api/models/catalog/<provider_id> 必须显式返回 400 BAD_REQUEST;
// 合法编码的 catalog provider_id 应先解码再查询。
TEST(WebServerHttp, ModelRoutesValidateAndDecodePercentEncodedSegments) {
    const auto assets = acecode::test_support::find_repo_root(__FILE__) /
        "assets" / "models_dev";
    ScopedEnvOverride models_dir("ACECODE_MODELS_DEV_DIR", assets.string());
    WebServerFixture fx;
    acecode::initialize_registry(fx.cfg, "");
    const cpr::Header headers{{"Content-Type", "application/json"}};

    auto bad_delete_truncated = cpr::Delete(cpr::Url{fx.url("/api/models/bad%2")});
    ASSERT_EQ(bad_delete_truncated.status_code, 400) << bad_delete_truncated.text;
    EXPECT_EQ(json::parse(bad_delete_truncated.text)["error"], "BAD_REQUEST");

    auto bad_delete_nul = cpr::Delete(cpr::Url{fx.url("/api/models/bad%00x")});
    ASSERT_EQ(bad_delete_nul.status_code, 400) << bad_delete_nul.text;
    EXPECT_EQ(json::parse(bad_delete_nul.text)["error"], "BAD_REQUEST");

    auto bad_put = cpr::Put(
        cpr::Url{fx.url("/api/models/bad%ZZ")},
        headers,
        cpr::Body{json{
            {"name", "bad"},
            {"provider", "copilot"},
            {"model", "gpt-5"},
        }.dump()});
    ASSERT_EQ(bad_put.status_code, 400) << bad_put.text;
    EXPECT_EQ(json::parse(bad_put.text)["error"], "BAD_REQUEST");

    auto bad_catalog = cpr::Get(cpr::Url{fx.url("/api/models/catalog/bad%2")});
    ASSERT_EQ(bad_catalog.status_code, 400) << bad_catalog.text;
    EXPECT_EQ(json::parse(bad_catalog.text)["error"], "BAD_REQUEST");

    // "open%72outer" 解码后为 "openrouter"。
    auto encoded_catalog =
        cpr::Get(cpr::Url{fx.url("/api/models/catalog/open%72outer?limit=1")});
    ASSERT_EQ(encoded_catalog.status_code, 200) << encoded_catalog.text;
    EXPECT_EQ(json::parse(encoded_catalog.text)["provider_id"], "openrouter");
}

// ---------------------------------------------------------------------
// /api/fs — Web 路径选择器的服务端目录浏览(openspec add-web-path-picker)
// ---------------------------------------------------------------------

// 场景:弹窗打开时请求根节点。期望:200;含 host / os / home;roots 非空且都是正斜杠
// 绝对路径并带 drive_type;quick 里有主目录;fixture 注册的默认 workspace 以归一后的
// 路径出现在 workspaces 里(fixture 的 cwd 是 Windows 反斜杠原样字符串,接口必须归一)。
TEST(WebServerHttp, FsRootsListDrivesHomeAndWorkspaces) {
    WebServerFixture fx;

    auto r = cpr::Get(cpr::Url{fx.url("/api/fs/roots")});
    ASSERT_EQ(r.status_code, 200) << r.text;
    auto j = json::parse(r.text);
    EXPECT_TRUE(j["host"].is_string());
    EXPECT_TRUE(j["os"].is_string());
    ASSERT_TRUE(j["home"].is_string());
    EXPECT_FALSE(j["home"].get<std::string>().empty());

    ASSERT_TRUE(j["roots"].is_array());
    ASSERT_FALSE(j["roots"].empty());
    for (const auto& root : j["roots"]) {
        const auto path = root.value("path", std::string{});
        EXPECT_EQ(path.find('\\'), std::string::npos) << path;
        EXPECT_TRUE(acecode::path_from_utf8(path).is_absolute()) << path;
        EXPECT_FALSE(root.value("drive_type", std::string{}).empty()) << path;
    }

    ASSERT_TRUE(j["quick"].is_array());
    bool saw_home = false;
    for (const auto& q : j["quick"]) {
        if (q.value("kind", std::string{}) == "home") {
            saw_home = true;
            EXPECT_EQ(q["path"], j["home"]);
        }
    }
    EXPECT_TRUE(saw_home) << r.text;

    ASSERT_TRUE(j["workspaces"].is_array());
    const auto expected_cwd = acecode::web::normalize_browse_path(fx.cwd).value();
    bool saw_default_workspace = false;
    for (const auto& ws : j["workspaces"]) {
        if (ws.value("path", std::string{}) == expected_cwd) {
            saw_default_workspace = true;
            EXPECT_FALSE(ws.value("hash", std::string{}).empty());
            EXPECT_FALSE(ws.value("name", std::string{}).empty());
        }
    }
    EXPECT_TRUE(saw_default_workspace) << r.text;
}

// 场景:列一个不在任何 workspace 白名单里的临时目录。期望:/api/files 因白名单拒绝(400),
// /api/fs/list 却正常列出(已鉴权即全盘只读);条目目录优先、path 为完整正斜杠路径、
// parent 指向上一级;隐藏项只在 show_hidden=1 时出现并标 hidden。
TEST(WebServerHttp, FsListBrowsesOutsideWorkspaceAndTogglesHidden) {
    WebServerFixture fx;

    const auto outside = fx.tmp_dir / "fs-browse";
    write_text(outside / "src" / "main.cpp", "int main() {}\n");
    write_text(outside / "README.md", "# readme\n");
    write_text(outside / ".env", "SECRET=1\n");
    const std::string outside_utf8 = acecode::path_to_utf8(outside);

    auto tree = cpr::Get(cpr::Url{fx.url("/api/files")},
                         cpr::Parameters{{"cwd", outside_utf8}, {"path", ""}});
    EXPECT_EQ(tree.status_code, 400) << tree.text;

    auto plain = cpr::Get(cpr::Url{fx.url("/api/fs/list")},
                          cpr::Parameters{{"path", outside_utf8}});
    ASSERT_EQ(plain.status_code, 200) << plain.text;
    auto j = json::parse(plain.text);
    const auto expected_dir = acecode::web::normalize_browse_path(outside_utf8).value();
    EXPECT_EQ(j["path"], expected_dir);
    EXPECT_EQ(j["parent"], acecode::web::browse_parent_path(expected_dir));
    EXPECT_FALSE(j["truncated"].get<bool>());
    ASSERT_EQ(j["entries"].size(), 2u) << plain.text;
    EXPECT_EQ(j["entries"][0]["name"], "src");
    EXPECT_EQ(j["entries"][0]["kind"], "dir");
    EXPECT_EQ(j["entries"][0]["path"], expected_dir + "/src");
    EXPECT_FALSE(j["entries"][0].contains("size"));
    EXPECT_EQ(j["entries"][1]["name"], "README.md");
    EXPECT_EQ(j["entries"][1]["kind"], "file");
    EXPECT_EQ(j["entries"][1]["size"], 9);
    EXPECT_FALSE(j["entries"][1]["hidden"].get<bool>());

    auto hidden = cpr::Get(cpr::Url{fx.url("/api/fs/list")},
                           cpr::Parameters{{"path", outside_utf8}, {"show_hidden", "1"}});
    ASSERT_EQ(hidden.status_code, 200) << hidden.text;
    auto h = json::parse(hidden.text);
    bool saw_env = false;
    for (const auto& e : h["entries"]) {
        if (e.value("name", std::string{}) == ".env") {
            saw_env = true;
            EXPECT_TRUE(e["hidden"].get<bool>());
            EXPECT_EQ(e["path"], expected_dir + "/.env");
        }
    }
    EXPECT_TRUE(saw_env) << hidden.text;
}

// 场景:三类坏请求。期望:缺 path / 相对路径 → 400;不存在 → 404 "not found";
// 指向文件 → 404 "not a directory"。前端按状态码在弹窗内给内联提示,不整体报错。
TEST(WebServerHttp, FsListRejectsRelativeMissingAndFilePaths) {
    WebServerFixture fx;
    const auto dir = fx.tmp_dir / "fs-errors";
    write_text(dir / "file.txt", "x");

    auto missing_param = cpr::Get(cpr::Url{fx.url("/api/fs/list")});
    EXPECT_EQ(missing_param.status_code, 400) << missing_param.text;

    auto relative = cpr::Get(cpr::Url{fx.url("/api/fs/list")},
                             cpr::Parameters{{"path", "relative/dir"}});
    ASSERT_EQ(relative.status_code, 400) << relative.text;
    EXPECT_EQ(json::parse(relative.text)["error"], "path must be absolute");

    auto missing = cpr::Get(cpr::Url{fx.url("/api/fs/list")},
                            cpr::Parameters{{"path", acecode::path_to_utf8(dir / "nope")}});
    ASSERT_EQ(missing.status_code, 404) << missing.text;
    EXPECT_EQ(json::parse(missing.text)["error"], "not found");

    auto file = cpr::Get(cpr::Url{fx.url("/api/fs/list")},
                         cpr::Parameters{{"path", acecode::path_to_utf8(dir / "file.txt")}});
    ASSERT_EQ(file.status_code, 404) << file.text;
    EXPECT_EQ(json::parse(file.text)["error"], "not a directory");
}

// 场景:选择器底栏「New Folder」在 workspace 白名单之外的目录里建子目录。期望:
//   - 首次 POST → 201,返回 parent 显示形态 + "/" + 名字,目录真实落盘;
//   - 同名再建 → 409 "already exists";名字含分隔符 → 400 "invalid name";
//   - parent 不存在 → 404 "not found" 且不会被递归建出来;body 不是 JSON → 按空参数处理成 400。
TEST(WebServerHttp, FsMkdirCreatesOneLevelAndReportsConflicts) {
    WebServerFixture fx;
    const auto parent = fx.tmp_dir / "fs-mkdir";
    std::filesystem::create_directories(parent);
    const std::string parent_utf8 = acecode::path_to_utf8(parent);
    const auto post = [&](const json& body) {
        return cpr::Post(cpr::Url{fx.url("/api/fs/mkdir")},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{body.dump()});
    };

    auto created = post({{"parent", parent_utf8}, {"name", "fresh"}});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto expected_dir = acecode::web::normalize_browse_path(parent_utf8).value();
    EXPECT_EQ(json::parse(created.text)["path"], expected_dir + "/fresh");
    EXPECT_TRUE(std::filesystem::is_directory(parent / "fresh"));

    auto again = post({{"parent", parent_utf8}, {"name", "fresh"}});
    ASSERT_EQ(again.status_code, 409) << again.text;
    EXPECT_EQ(json::parse(again.text)["error"], "already exists");

    auto bad_name = post({{"parent", parent_utf8}, {"name", "a/b"}});
    ASSERT_EQ(bad_name.status_code, 400) << bad_name.text;
    EXPECT_EQ(json::parse(bad_name.text)["error"], "invalid name");

    const auto missing = parent / "missing";
    auto no_parent = post({{"parent", acecode::path_to_utf8(missing)}, {"name", "x"}});
    ASSERT_EQ(no_parent.status_code, 404) << no_parent.text;
    EXPECT_EQ(json::parse(no_parent.text)["error"], "not found");
    EXPECT_FALSE(std::filesystem::exists(missing));

    auto garbage = cpr::Post(cpr::Url{fx.url("/api/fs/mkdir")}, cpr::Body{"not json"});
    EXPECT_EQ(garbage.status_code, 400) << garbage.text;
}

// 场景:设置页「工具重写」的 REST 往返。GET 默认 → PUT 启用一条重写 → 文件落在
// config.json 同目录的 tool-rewrites.json、进程映射立即生效 → 撞真实工具名的
// PUT 被拒且不改动已生效映射 → PUT 关闭后映射清空。
// 回归:这份配置刻意不进 config.json,所以不能靠 config 路由的测试覆盖。
TEST(WebServerHttp, ToolRewritesRoundTripPersistsJsonAndAppliesToProcess) {
    acecode::ScopedModelToolNameMappings restore(acecode::model_tool_name_mappings());
    WebServerFixture fx;
    auto register_probe = [&](const std::string& name) {
        acecode::ToolImpl impl;
        impl.definition.name = name;
        impl.definition.description = "probe " + name;
        impl.definition.parameters = json::object();
        impl.execute = [](const std::string&, const acecode::ToolContext&) {
            return acecode::ToolResult{"ok", true};
        };
        ASSERT_TRUE(fx.tools.register_tool(impl));
    };
    register_probe("file_read");
    register_probe("bash");

    auto initial = cpr::Get(cpr::Url{fx.url("/api/config/tool-rewrites")});
    ASSERT_EQ(initial.status_code, 200) << initial.text;
    auto initial_json = json::parse(initial.text);
    EXPECT_EQ(initial_json["enabled"], false);
    EXPECT_EQ(initial_json["rewrites"]["file_read"], "read");
    EXPECT_EQ(initial_json["defaults"]["file_write"], "write");
    bool listed_file_read = false;
    for (const auto& tool : initial_json["tools"]) {
        if (tool["name"] == "file_read") listed_file_read = true;
    }
    EXPECT_TRUE(listed_file_read);

    auto enable = cpr::Put(
        cpr::Url{fx.url("/api/config/tool-rewrites")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"enabled":true,"rewrites":{"file_read":"peek"}})"});
    ASSERT_EQ(enable.status_code, 200) << enable.text;
    EXPECT_EQ(json::parse(enable.text)["enabled"], true);
    EXPECT_EQ(json::parse(enable.text)["rewrites"]["file_read"], "peek");
    EXPECT_EQ(acecode::model_tool_name_for_native("file_read"), "peek");
    {
        std::ifstream ifs(fx.tmp_dir / "tool_rewrites.json");
        ASSERT_TRUE(ifs.is_open());
        auto saved = json::parse(ifs);
        EXPECT_EQ(saved["enabled"], true);
        EXPECT_EQ(saved["rewrites"]["file_read"], "peek");
    }

    auto collide = cpr::Put(
        cpr::Url{fx.url("/api/config/tool-rewrites")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"enabled":true,"rewrites":{"file_read":"bash"}})"});
    ASSERT_EQ(collide.status_code, 400) << collide.text;
    EXPECT_EQ(json::parse(collide.text)["error"], "BAD_REQUEST");
    EXPECT_EQ(acecode::model_tool_name_for_native("file_read"), "peek");

    auto disable = cpr::Put(
        cpr::Url{fx.url("/api/config/tool-rewrites")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"enabled":false,"rewrites":{"file_read":"peek"}})"});
    ASSERT_EQ(disable.status_code, 200) << disable.text;
    EXPECT_TRUE(acecode::model_tool_name_mappings().empty());
    auto after = cpr::Get(cpr::Url{fx.url("/api/config/tool-rewrites")});
    ASSERT_EQ(after.status_code, 200) << after.text;
    EXPECT_EQ(json::parse(after.text)["enabled"], false);
    EXPECT_EQ(json::parse(after.text)["rewrites"]["file_read"], "peek");
    const auto restarted = acecode::tool_rewrites::load_and_apply(acecode::path_to_utf8(fx.tmp_dir));
    EXPECT_TRUE(restarted.write_file_default_applied);
    EXPECT_FALSE(restarted.enabled);
    EXPECT_TRUE(acecode::model_tool_name_mappings().empty());
}

// 场景:Agent Browser 新标签页「推荐」的 REST 往返。前端上报两次访问(其中一次只是
// 标题补充)→ 读推荐 → 移除 → 恢复;另有非法地址与远程代理来源(127.0.0.2)。
// 期望:标题补充不计访问次数;记录落在 config.json 同目录的 agent_browser_top_sites.json;
// 移除后读不到、恢复后回来;非 http(s) 地址 400;浏览记录不对远程来源开放(403)。
TEST(WebServerHttp, AgentBrowserTopSitesRoundTripAndStayLocalOnly) {
    WebServerFixture fx;
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto post = [&](const std::string& path, const json& body) {
        return cpr::Post(cpr::Url{fx.url(path)}, headers, cpr::Body{body.dump()});
    };

    ASSERT_EQ(post("/api/agent-browser/visits",
                   {{"url", "https://a.example/#x"}, {"new_visit", true}}).status_code, 200);
    ASSERT_EQ(post("/api/agent-browser/visits",
                   {{"url", "https://a.example/"}, {"title", "Alpha"}, {"new_visit", false}})
                  .status_code, 200);
    ASSERT_EQ(post("/api/agent-browser/visits", {{"url", "http://127.0.0.1:5173/"}}).status_code, 200);
    EXPECT_EQ(post("/api/agent-browser/visits", {{"url", "about:blank"}}).status_code, 400);
    EXPECT_EQ(cpr::Post(cpr::Url{fx.url("/api/agent-browser/visits")}, headers,
                        cpr::Body{"{oops"}).status_code, 400);

    const auto listed = cpr::Get(cpr::Url{fx.url("/api/agent-browser/top-sites")},
                                 cpr::Parameters{{"limit", "4"}});
    ASSERT_EQ(listed.status_code, 200) << listed.text;
    const auto sites = json::parse(listed.text)["sites"];
    ASSERT_EQ(sites.size(), 2u);
    bool saw_alpha = false;
    for (const auto& site : sites) {
        if (site["url"] == "https://a.example/") {
            saw_alpha = true;
            EXPECT_EQ(site["title"], "Alpha");
        } else {
            EXPECT_EQ(site["title"], "127.0.0.1:5173");
        }
    }
    EXPECT_TRUE(saw_alpha);
    {
        std::ifstream ifs(fx.tmp_dir / "agent_browser_top_sites.json");
        ASSERT_TRUE(ifs.is_open());
        const auto saved = json::parse(ifs);
        for (const auto& site : saved["sites"]) {
            if (site["url"] == "https://a.example/") EXPECT_EQ(site["visit_count"], 1);
        }
    }

    ASSERT_EQ(post("/api/agent-browser/top-sites/dismiss", {{"url", "https://a.example/"}}).status_code, 200);
    auto after_dismiss = json::parse(
        cpr::Get(cpr::Url{fx.url("/api/agent-browser/top-sites")}).text)["sites"];
    ASSERT_EQ(after_dismiss.size(), 1u);
    EXPECT_EQ(after_dismiss[0]["url"], "http://127.0.0.1:5173/");
    ASSERT_EQ(post("/api/agent-browser/top-sites/restore", {{"url", "https://a.example/"}}).status_code, 200);
    EXPECT_EQ(json::parse(cpr::Get(cpr::Url{fx.url("/api/agent-browser/top-sites")}).text)["sites"].size(), 2u);

    const auto remote = cpr::Get(cpr::Url{fx.url("/api/agent-browser/top-sites")},
                                 cpr::Header{{"X-ACECode-Token", "smoke-token"}},
                                 cpr::Interface{"127.0.0.2"}, cpr::Timeout{3000});
    if (remote.status_code == 0) GTEST_SKIP() << "本机不能以 127.0.0.2 为源地址发起连接: " << remote.error.message;
    EXPECT_EQ(remote.status_code, 403) << remote.text;
    EXPECT_EQ(remote.text.find("a.example"), std::string::npos);
}


TEST(WebServerHttp, AgentBrowserHistorySuggestionsAreLocalAndNotCached) {
    WebServerFixture fx;
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto visits = fx.url("/api/agent-browser/visits");
    const auto suggestions = fx.url("/api/agent-browser/history/suggestions");
    const json visit{{"url", "https://example.test/docs"}, {"title", "Searchable title"}};
    ASSERT_EQ(cpr::Post(cpr::Url{visits}, headers, cpr::Body{visit.dump()}).status_code, 200);
    const json query{{"query", "SEARCHABLE"}};
    const auto found = cpr::Post(cpr::Url{suggestions}, headers, cpr::Body{query.dump()});
    ASSERT_EQ(found.status_code, 200) << found.text;
    EXPECT_EQ(json::parse(found.text)["sites"], json::array({visit}));
    EXPECT_EQ(found.header.at("Cache-Control"), "no-store");
    for (const json& invalid : {json{{"query", 3}}, json::object(),
                                json{{"query", std::string(2049, 'a')}}}) {
        const auto rejected = cpr::Post(cpr::Url{suggestions}, headers, cpr::Body{invalid.dump()});
        ASSERT_EQ(rejected.status_code, 400) << rejected.text;
        EXPECT_EQ(json::parse(rejected.text)["error"], "BAD_QUERY");
    }
    const auto remote = cpr::Post(cpr::Url{suggestions},
                                  cpr::Header{{"Content-Type", "application/json"},
                                              {"X-ACECode-Token", "smoke-token"}},
                                  cpr::Body{query.dump()}, cpr::Interface{"127.0.0.2"},
                                  cpr::Timeout{3000});
    if (remote.status_code == 0) GTEST_SKIP() << remote.error.message;
    EXPECT_EQ(remote.status_code, 403) << remote.text;
    EXPECT_EQ(json::parse(remote.text)["error"], "LOCAL_ONLY");
}

TEST(WebServerHttp, SavedModelReasoningSyncStartupSaveAndRefreshAreAsynchronous) {
    std::atomic<int> requests{0};
    std::atomic<bool> blocked{true};
    std::atomic<bool> fail{false};
    std::atomic<bool> extra_effort{false};
    LocalUpdateServer upstream([&](httplib::Server& http) {
        http.Get("/models", [&](const httplib::Request&, httplib::Response& res) {
            ++requests;
            const auto deadline = std::chrono::steady_clock::now() + 4s;
            while (blocked.load() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(5ms);
            if (fail.load()) { res.status = 503; return; }
            json efforts = {"low", "high"};
            if (extra_effort.load()) efforts.push_back("max");
            res.set_content(json{{"data", {
                {{"id", "moonlight"}, {"reasoning", {
                    {"supported_efforts", efforts}, {"default_effort", "low"}}}},
                {{"id", "starrylight"}, {"reasoning", {
                    {"supported_efforts", efforts}, {"default_effort", "high"}}}}
            }}}.dump(), "application/json");
        });
    });
    WebServerFixture fx(WebServerFixture::ReasoningSyncTag{}, [&](acecode::AppConfig& cfg) {
        for (const auto& id : {"moonlight", "starrylight"}) {
            acecode::ModelProfile p;
            p.name = id;
            p.provider = "openai";
            p.model = id;
            p.base_url = upstream.base_url();
            p.api_key = "local-test";
            p.capabilities_source = "manual";
            p.capabilities = {"vision"};
            cfg.saved_models.push_back(p);
        }
    });
    const auto headers = cpr::Header{{"Content-Type", "application/json"}};
    const auto list = [&] {
        return json::parse(cpr::Get(cpr::Url{fx.url("/api/models")}, cpr::Timeout{1000}).text);
    };
    const auto model = [&](const std::string& name) {
        for (const auto& p : list()) if (p["name"] == name) return p;
        return json::object();
    };
    const auto wait_efforts = [&](const std::string& name, std::size_t count) {
        const auto deadline = std::chrono::steady_clock::now() + 4s;
        do {
            const auto p = model(name);
            if (p.contains("reasoning") &&
                p["reasoning"]["supported_efforts"].size() == count) return true;
            std::this_thread::sleep_for(10ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    // HTTP startup completes while /models is still blocked.
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/health")}, cpr::Timeout{1000}).status_code, 200);
    EXPECT_FALSE(model("moonlight").contains("reasoning"));
    blocked.store(false);
    ASSERT_TRUE(wait_efforts("moonlight", 2));
    ASSERT_TRUE(wait_efforts("starrylight", 2));
    EXPECT_EQ(requests.load(), 1);
    auto persisted = acecode::load_config_from_path((fx.tmp_dir / "config.json").string(), false);
    const auto saved = std::find_if(persisted.saved_models.begin(), persisted.saved_models.end(),
        [](const auto& p) { return p.name == "moonlight"; });
    ASSERT_NE(saved, persisted.saved_models.end());
    ASSERT_TRUE(saved->reasoning);
    EXPECT_EQ(saved->reasoning->supported_efforts.size(), 2u);

    // Saving returns before its new background request can finish.
    blocked.store(true);
    extra_effort.store(true);
    auto edited = model("moonlight");
    edited["context_window"] = 64000;
    auto response = cpr::Put(cpr::Url{fx.url("/api/models/moonlight")}, headers,
                            cpr::Body{edited.dump()}, cpr::Timeout{1000});
    ASSERT_EQ(response.status_code, 200) << response.text;
    blocked.store(false);
    ASSERT_TRUE(wait_efforts("moonlight", 3));
    EXPECT_EQ(model("moonlight")["context_window"], 64000);
    EXPECT_EQ(model("starrylight")["reasoning"]["supported_efforts"].size(), 2u);

    // Manual refresh queues all profiles immediately and fills the remaining one.
    blocked.store(true);
    response = cpr::Post(cpr::Url{fx.url("/api/models/reasoning/refresh")}, headers,
                         cpr::Body{"{}"}, cpr::Timeout{1000});
    ASSERT_EQ(response.status_code, 202) << response.text;
    blocked.store(false);
    ASSERT_TRUE(wait_efforts("starrylight", 3));

    const auto baseline = model("moonlight");
    fail.store(true);
    const int before_failed_request = requests.load();
    response = cpr::Post(cpr::Url{fx.url("/api/models/reasoning/refresh")}, headers,
                         cpr::Body{"{}"}, cpr::Timeout{1000});
    EXPECT_EQ(response.status_code, 202);
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (requests.load() == before_failed_request && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(10ms);
    fx.server->stop(); // joins the failed request before checking the preserved file
    persisted = acecode::load_config_from_path((fx.tmp_dir / "config.json").string(), false);
    const auto after = std::find_if(persisted.saved_models.begin(), persisted.saved_models.end(),
        [](const auto& p) { return p.name == "moonlight"; });
    ASSERT_NE(after, persisted.saved_models.end());
    EXPECT_EQ(after->reasoning->supported_efforts.size(), 3u);
    EXPECT_EQ(after->context_window, 64000);
}

TEST(WebServerHttp, ModelProbeReasoningSurvivesCacheAndRemovedDeclaration) {
    std::atomic<bool> declared{true};
    std::atomic<int> requests{0};
    LocalUpdateServer upstream([&](httplib::Server& http) {
        http.Get("/models", [&](const httplib::Request&, httplib::Response& res) {
            ++requests;
            json model{{"id", "aurora"}};
            if (declared.load()) {
                model["reasoning"] = {
                    {"supported_efforts", {"low", "high"}},
                    {"default_effort", "high"},
                };
            }
            res.set_content(json{{"data", json::array({
                model, json{{"id", "opaque-model"}}})}}.dump(), "application/json");
        });
    });
    WebServerFixture fx;
    const json draft{
        {"catalog_provider_id", "acemodel"}, {"provider", "openai"},
        {"base_url", upstream.base_url()}, {"api_key", "test-key"},
    };
    auto probe = [&](const std::string& route) {
        return cpr::Post(cpr::Url{fx.url(route)},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{draft.dump()});
    };
    auto response = probe("/api/models/probe");
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto first = json::parse(response.text);
    EXPECT_EQ(first["model_reasoning"]["aurora"]["supported_efforts"],
              json::array({"low", "high"}));
    EXPECT_EQ(first["model_reasoning"]["aurora"]["default_effort"], "high");
    EXPECT_TRUE(first["model_reasoning"]["opaque-model"].is_null());
    EXPECT_EQ(first["model_capabilities"]["aurora"],
              json::array({"vision", "tool_use", "reasoning"}));
    response = probe("/api/models/probe/cache");
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto cached = json::parse(response.text);
    EXPECT_EQ(cached["model_reasoning"], first["model_reasoning"]);
    EXPECT_EQ(requests.load(), 1);

    declared.store(false);
    response = probe("/api/models/probe");
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto removed = json::parse(response.text);
    EXPECT_TRUE(removed["model_reasoning"]["aurora"].is_null());
    EXPECT_EQ(removed["model_capabilities"]["aurora"],
              json::array({"vision", "tool_use"}));
    response = probe("/api/models/probe/cache");
    ASSERT_EQ(response.status_code, 200) << response.text;
    EXPECT_EQ(json::parse(response.text)["model_reasoning"], removed["model_reasoning"]);
    EXPECT_EQ(requests.load(), 2);
}


namespace {
void configure_reasoning_http_model(WebServerFixture& fx) {
    std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
    acecode::ModelProfile profile;
    profile.name = "reasoning-http";
    profile.provider = "openai";
    profile.base_url = "http://127.0.0.1:9/v1";
    profile.api_key = "test-key";
    profile.model = "reasoning-model";
    profile.models_dev_provider_id = "acemodel";
    // This fixture's local server implements Chat Completions explicitly.
    profile.api_protocol = "chat_completions";
    profile.context_window = 128000;
    acecode::ModelReasoningOptions reasoning;
    reasoning.supported = true;
    reasoning.default_enabled = true;
    reasoning.supported_efforts = {"low", "high"};
    reasoning.default_effort = "low";
    profile.reasoning = reasoning;
    fx.cfg.saved_models.push_back(profile);
}
} // namespace

TEST(WebServerHttp, SessionReasoningCreateUpdateResetAndInvalidInputs) {
    WebServerFixture fx;
    configure_reasoning_http_model(fx);
    auto create = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"name", "reasoning-http"}, {"reasoning_effort", "high"}}.dump()});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto id = json::parse(create.text)["session_id"].get<std::string>();
    auto state = cpr::Get(cpr::Url{fx.url("/api/sessions/" + id + "/model")});
    ASSERT_EQ(state.status_code, 200) << state.text;
    EXPECT_EQ(json::parse(state.text)["reasoning_effort"], "high");
    EXPECT_EQ(json::parse(state.text)["reasoning"]["effort"], "high");
    EXPECT_EQ(json::parse(state.text)["models_dev_provider_id"], "acemodel");
    auto post = [&](const json& body) {
        return cpr::Post(cpr::Url{fx.url("/api/sessions/" + id + "/reasoning")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()});
    };
    for (const auto& invalid : std::vector<json>{json::object(), {{"effort", "max"}},
            {{"effort", ""}}, {{"effort", false}}, json::array()}) {
        auto response = post(invalid);
        EXPECT_EQ(response.status_code, 400) << response.text;
        EXPECT_EQ(json::parse(response.text)["error"], "INVALID_REASONING_EFFORT");
    }
    EXPECT_EQ(fx.registry->current_model_state(id)->reasoning_effort, "high");
    auto update = post({{"effort", "low"}});
    ASSERT_EQ(update.status_code, 200) << update.text;
    EXPECT_EQ(json::parse(update.text)["reasoning_effort"], "low");
    auto reset = post({{"effort", nullptr}});
    ASSERT_EQ(reset.status_code, 200) << reset.text;
    EXPECT_TRUE(json::parse(reset.text)["reasoning_effort"].is_null());
    EXPECT_EQ(json::parse(reset.text)["reasoning"]["default_effort"], "low");
    EXPECT_FALSE(fx.cfg.saved_models.back().reasoning->effort);

    for (const auto& invalid : std::vector<json>{"max", "", false}) {
        auto rejected = cpr::Post(cpr::Url{fx.url("/api/sessions")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"name", "reasoning-http"}, {"reasoning_effort", invalid}}.dump()});
        EXPECT_EQ(rejected.status_code, 400) << rejected.text;
        EXPECT_EQ(json::parse(rejected.text)["error"], "INVALID_REASONING_EFFORT");
    }
    EXPECT_EQ(fx.registry->list_active().size(), 1u);
    auto unknown = cpr::Post(cpr::Url{fx.url("/api/sessions/missing/reasoning")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"effort":null})"});
    EXPECT_EQ(unknown.status_code, 404);
}

TEST(WebServerHttp, WorkspaceReasoningCreationAndBusyMutation) {
    WebServerFixture fx;
    configure_reasoning_http_model(fx);
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"name", "reasoning-http"}, {"reasoning_effort", "high"}}.dump()});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto id = json::parse(create.text)["session_id"].get<std::string>();
    auto entry = fx.registry->acquire(id);
    ASSERT_TRUE(entry);
    auto blocker = std::make_shared<BlockingProvider>();
    entry->model_binding->install_runtime_snapshot(
        blocker, entry->model_binding->state_snapshot(),
        acecode::current_saved_models_revision());
    entry->loop->submit("hold reasoning model");
    EXPECT_TRUE(blocker->wait_for_started(2s));
    auto busy = cpr::Post(cpr::Url{fx.url("/api/sessions/" + id + "/reasoning")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"effort":"low"})"});
    EXPECT_TRUE(entry->loop->is_busy());
    entry->loop->abort();
    blocker->release();
    EXPECT_EQ(busy.status_code, 200) << busy.text;
    EXPECT_EQ(json::parse(busy.text)["reasoning_effort"], "low");
    EXPECT_EQ(entry->model_binding->state_snapshot().reasoning_effort, "low");
    EXPECT_NE(entry->model_binding->provider_snapshot(), blocker);
}

TEST(WebServerHttp, BusyReasoningChangesReachNextRequestWithinSameTurn) {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<json> bodies;
    std::size_t released = 0;
    std::atomic<int> tool_calls{0};
    LocalUpdateServer model_server([&](httplib::Server& server) {
        server.Post("/v1/chat/completions", [&](const httplib::Request& request,
                                               httplib::Response& response) {
            std::unique_lock<std::mutex> lock(mutex);
            bodies.push_back(json::parse(request.body));
            const auto index = bodies.size();
            cv.notify_all();
            if (index <= 2 && !cv.wait_for(lock, 10s, [&] { return released >= index; })) {
                response.status = 500;
                return;
            }
            lock.unlock();
            json delta;
            if (index <= 2) {
                delta = {{"tool_calls", json::array({{
                    {"index", 0}, {"id", "reasoning-" + std::to_string(index)},
                    {"type", "function"},
                    {"function", {{"name", "reasoning_probe"}, {"arguments", "{}"}}}
                }})}};
            } else {
                delta = {{"content", "reasoning update completed"}};
            }
            const json chunk = {{"choices", json::array({{
                {"delta", delta}, {"finish_reason", index <= 2 ? "tool_calls" : "stop"}
            }})}};
            response.set_content("data: " + chunk.dump() + "\n\ndata: [DONE]\n\n",
                                 "text/event-stream");
        });
    });
    WebServerFixture fx;
    configure_reasoning_http_model(fx);
    {
        std::lock_guard<std::shared_mutex> lock(fx.app_config_mu);
        fx.cfg.saved_models.back().base_url = model_server.base_url() + "v1";
        fx.cfg.saved_models.back().reasoning->default_effort = "high";
    }
    acecode::ToolImpl probe;
    probe.definition.name = "reasoning_probe";
    probe.definition.description = "Continue the reasoning request test";
    probe.definition.parameters = {{"type", "object"}, {"properties", json::object()}};
    probe.is_read_only = true;
    probe.execute = [&](const std::string&, const acecode::ToolContext&) {
        ++tool_calls;
        return acecode::ToolResult{"ok", true};
    };
    ASSERT_TRUE(fx.tools.register_tool(probe));
    acecode::SessionOptions options;
    options.model_name = "reasoning-http";
    options.reasoning_effort = "high";
    const auto id = fx.registry->create(options);
    auto entry = fx.registry->acquire(id);
    acecode::ScopeExit unblock([&] {
        {
            std::lock_guard<std::mutex> lock(mutex);
            released = 100;
        }
        cv.notify_all();
    });
    auto wait_request = [&](std::size_t count) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, 5s, [&] { return bodies.size() >= count; });
    };
    auto release_request = [&](std::size_t count) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            released = count;
        }
        cv.notify_all();
    };
    auto update = [&](const json& effort) {
        return cpr::Post(cpr::Url{fx.url("/api/sessions/" + id + "/reasoning")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"effort", effort}}.dump()}, cpr::Timeout{5000});
    };
    entry->loop->submit("continue through two tools");
    ASSERT_TRUE(wait_request(1));
    for (const auto* effort : {"low", "high", "low"}) {
        const auto result = update(effort);
        ASSERT_EQ(result.status_code, 200) << result.text;
        EXPECT_EQ(json::parse(result.text)["reasoning_effort"], effort);
        EXPECT_TRUE(entry->loop->is_busy());
    }
    release_request(1);
    ASSERT_TRUE(wait_request(2));
    const auto invalid = update("max");
    EXPECT_EQ(invalid.status_code, 400) << invalid.text;
    EXPECT_EQ(entry->model_binding->state_snapshot().reasoning_effort, "low");
    const auto reset = update(nullptr);
    ASSERT_EQ(reset.status_code, 200) << reset.text;
    EXPECT_TRUE(json::parse(reset.text)["reasoning_effort"].is_null());
    EXPECT_TRUE(entry->loop->is_busy());
    release_request(2);
    ASSERT_TRUE(wait_request(3));
    auto drained = entry->loop->enqueue_control([] { return true; });
    ASSERT_TRUE(drained.wait_for_completion(5s));
    EXPECT_EQ(tool_calls.load(), 2);
    EXPECT_FALSE(entry->loop->is_busy());
    std::lock_guard<std::mutex> lock(mutex);
    ASSERT_EQ(bodies.size(), 3u);
    EXPECT_EQ(bodies[0]["reasoning_effort"], "high");
    EXPECT_EQ(bodies[1]["reasoning_effort"], "low");
    EXPECT_EQ(bodies[2]["reasoning_effort"], "high");
}

TEST(WebServerHttp, WorkspaceHomeDraftPersistsWithoutCreatingASession) {
    WebServerFixture fx;
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto endpoint = "/api/workspaces/" + hash + "/draft";
    const auto headers = cpr::Header{{"Content-Type", "application/json"}};
    const auto get = [&] { return cpr::Get(cpr::Url{fx.url(endpoint)}, cpr::Timeout{5000}); };
    const auto empty = get();
    ASSERT_EQ(empty.status_code, 200) << empty.text;
    EXPECT_EQ(json::parse(empty.text)["text"], "");

    const json content{{"version", 1}, {"parts", json::array({
        {{"type", "text"}, {"text", "draft\n"}},
        {{"type", "path"}, {"path", "src/main.cpp"}, {"token", "@src/main.cpp"}}
    })}};
    const json body{{"text", "stale fallback"}, {"composer_content", content}};
    auto saved = cpr::Put(cpr::Url{fx.url(endpoint)}, headers,
        cpr::Body{body.dump()}, cpr::Timeout{5000});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    EXPECT_EQ(json::parse(saved.text)["text"], "draft\n@src/main.cpp");
    const auto path = fx.projects_dir / hash / "input_draft.json";
    ASSERT_TRUE(std::filesystem::exists(path));
    EXPECT_EQ(json::parse(read_text(path))["composer_content"], content);
    EXPECT_EQ(json::parse(get().text)["composer_content"], content);

    // Reading persisted state works without an in-memory draft or a session.
    write_text(path, json{{"text", "restored from disk"}}.dump());
    EXPECT_EQ(json::parse(get().text)["text"], "restored from disk");
    EXPECT_TRUE(fx.registry->list_active().empty());
    const auto sessions = cpr::Get(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Timeout{5000});
    ASSERT_EQ(sessions.status_code, 200) << sessions.text;
    EXPECT_TRUE(json::parse(sessions.text).empty());

    const auto invalid = cpr::Put(cpr::Url{fx.url(endpoint)}, headers,
        cpr::Body{R"({"text":42})"}, cpr::Timeout{5000});
    EXPECT_EQ(invalid.status_code, 400);
    const auto invalid_content = cpr::Put(cpr::Url{fx.url(endpoint)}, headers,
        cpr::Body{R"({"text":"x","composer_content":{"version":1,"parts":[{"type":"unknown"}]}})"},
        cpr::Timeout{5000});
    EXPECT_EQ(invalid_content.status_code, 400);
    EXPECT_EQ(json::parse(get().text)["text"], "restored from disk");
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/workspaces/unknown/draft")},
        cpr::Timeout{5000}).status_code, 404);
}

TEST(WebServerHttp, WorkspaceHomeDraftIsolatesScopesAndClearsOnlyMatchingSubmission) {
    WebServerFixture fx;
    const auto other_cwd = fx.tmp_dir / "other";
    std::filesystem::create_directories(other_cwd);
    const auto other = fx.workspace_registry->register_new(fx.projects_dir.string(), other_cwd.string());
    const auto headers = cpr::Header{{"Content-Type", "application/json"}};
    const auto path = [](const std::string& hash) { return "/api/workspaces/" + hash + "/draft"; };
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto put = [&](const std::string& scope, const std::string& text) {
        return cpr::Put(cpr::Url{fx.url(path(scope))}, headers,
            cpr::Body{json{{"text", text}}.dump()}, cpr::Timeout{5000});
    };
    ASSERT_EQ(put(hash, "newer draft").status_code, 200);
    ASSERT_EQ(put(other.hash, "other workspace").status_code, 200);
    ASSERT_EQ(put("__no_workspace__", "no workspace").status_code, 200);
    const auto clear = [&](const std::string& text) {
        return cpr::Delete(cpr::Url{fx.url(path(hash))}, headers,
            cpr::Body{json{{"text", text}}.dump()}, cpr::Timeout{5000});
    };
    const auto stale = clear("submitted earlier");
    ASSERT_EQ(stale.status_code, 200) << stale.text;
    EXPECT_EQ(json::parse(stale.text)["cleared"], false);
    EXPECT_EQ(json::parse(stale.text)["text"], "newer draft");
    const auto accepted = clear("newer draft");
    ASSERT_EQ(accepted.status_code, 200) << accepted.text;
    EXPECT_EQ(json::parse(accepted.text)["cleared"], true);
    EXPECT_EQ(json::parse(read_text(fx.projects_dir / hash / "input_draft.json"))["text"], "");
    EXPECT_EQ(json::parse(read_text(fx.projects_dir / other.hash / "input_draft.json"))["text"], "other workspace");
    EXPECT_EQ(json::parse(read_text(fx.no_workspace_cache_root / "input_draft.json"))["text"], "no workspace");
    EXPECT_TRUE(fx.registry->list_active().empty());

    const json structured{{"text", "@file"}, {"composer_content", {
        {"version", 1}, {"parts", json::array({
            {{"type", "path"}, {"path", "a.cpp"}, {"token", "@file"}}
        })}
    }}};
    ASSERT_EQ(cpr::Put(cpr::Url{fx.url(path(hash))}, headers,
        cpr::Body{structured.dump()}, cpr::Timeout{5000}).status_code, 200);
    auto changed_reference = structured;
    changed_reference["composer_content"]["parts"][0]["path"] = "b.cpp";
    const auto same_text = cpr::Delete(cpr::Url{fx.url(path(hash))}, headers,
        cpr::Body{changed_reference.dump()}, cpr::Timeout{5000});
    ASSERT_EQ(same_text.status_code, 200) << same_text.text;
    EXPECT_EQ(json::parse(same_text.text)["cleared"], false);
    EXPECT_EQ(json::parse(same_text.text)["composer_content"], structured["composer_content"]);
}

TEST(WebServerHttp, ComposerContentDraftAndMessagePreserveOrderAndRejectMissingAttachments) {
    WebServerFixture fx;
    const auto create = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto sid = json::parse(create.text)["session_id"].get<std::string>();
    const auto url = "/api/sessions/" + sid;
    auto upload = cpr::Post(cpr::Url{fx.url(url + "/attachments")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"name":"notes.txt","mime_type":"text/plain","data_base64":"YWJj"})"});
    ASSERT_EQ(upload.status_code, 201) << upload.text;
    const auto attachment = json::parse(upload.text)["attachment"];
    const auto aid = attachment["id"].get<std::string>();
    const json content{{"version", 1}, {"parts", json::array({
        json{{"type", "text"}, {"text", "before "}},
        json{{"type", "attachment"}, {"key", "local-1"}, {"id", aid}, {"name", "notes.txt"}, {"kind", "file"}},
        json{{"type", "text"}, {"text", " after"}},
    })}};
    auto draft = cpr::Put(cpr::Url{fx.url(url + "/draft")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", "stale compatibility text"}, {"composer_content", content}}.dump()});
    ASSERT_EQ(draft.status_code, 200) << draft.text;
    EXPECT_EQ(json::parse(draft.text)["text"], "before  after");
    auto read_draft = cpr::Get(cpr::Url{fx.url(url + "/draft")});
    ASSERT_EQ(read_draft.status_code, 200);
    EXPECT_EQ(json::parse(read_draft.text)["composer_content"], content);
    auto missing = cpr::Post(cpr::Url{fx.url(url + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", "before  after"}, {"composer_content", content}}.dump()});
    ASSERT_EQ(missing.status_code, 400) << missing.text;
    EXPECT_NE(missing.text.find("submitted attachment"), std::string::npos);
    auto accepted = cpr::Post(cpr::Url{fx.url(url + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", "stale compatibility text"}, {"composer_content", content},
            {"client_message_id", "ordered-http"}, {"attachments", json::array({json{{"id", aid}}})}}.dump()});
    ASSERT_EQ(accepted.status_code, 202) << accepted.text;
    json saved;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline && saved.is_null()) {
        const auto response = cpr::Get(cpr::Url{fx.url(url + "/messages")});
        ASSERT_EQ(response.status_code, 200);
        const auto response_body = json::parse(response.text);
        for (const auto& message : response_body["messages"]) {
            if (message.value("role", "") == "user" && message.contains("metadata") &&
                message["metadata"].value("client_message_id", "") == "ordered-http") saved = message;
        }
        if (saved.is_null()) std::this_thread::sleep_for(20ms);
    }
    ASSERT_FALSE(saved.is_null());
    EXPECT_EQ(saved["content"], "before  after");
    const auto& parts = saved["metadata"]["composer_content"]["parts"];
    ASSERT_EQ(parts.size(), 3u);
    EXPECT_EQ(parts[1]["id"], aid);
    EXPECT_EQ(parts[2]["text"], " after");
    const auto disk = fx.registry->acquire(sid)->sm->load_active_messages();
    ASSERT_FALSE(disk.empty());
    EXPECT_EQ(disk.front().metadata["composer_content"], saved["metadata"]["composer_content"]);
    const auto clear = cpr::Put(cpr::Url{fx.url(url + "/draft")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"text":"legacy"})"});
    ASSERT_EQ(clear.status_code, 200);
    EXPECT_FALSE(json::parse(clear.text).contains("composer_content"));
}

TEST(WebServerHttp, ComposerContentForkCopiesRestoredAttachmentsIntoTargetSession) {
    WebServerFixture fx;
    const auto sid = create_workspace_session(fx, fx.cwd_dir.string());
    ASSERT_FALSE(sid.empty());
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    const auto project_dir = acecode::SessionStorage::get_project_dir(entry->cwd);
    auto attachment = acecode::save_attachment(project_dir, sid, "notes.txt", "text/plain", "abc");
    ASSERT_TRUE(attachment);
    acecode::ChatMessage message;
    message.role = "user";
    message.uuid = "ordered-fork-user";
    message.content = "before  after";
    message.metadata["attachments"] = json::array({acecode::attachment_to_json(*attachment)});
    message.metadata["composer_content"] = json{{"version", 1}, {"parts", json::array({
        json{{"type", "text"}, {"text", "before "}},
        json{{"type", "attachment"}, {"key", "local-1"}, {"id", attachment->id}, {"name", "notes.txt"}, {"kind", "file"}},
        json{{"type", "text"}, {"text", " after"}}
    })}};
    entry->sm->on_message(message);
    auto fork = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/fork")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"at_message_id":"ordered-fork-user"})"});
    ASSERT_EQ(fork.status_code, 200) << fork.text;
    const auto body = json::parse(fork.text);
    const auto target = body["session_id"].get<std::string>();
    ASSERT_TRUE(body.contains("restored_composer_content"));
    const auto content = body["restored_composer_content"];
    const auto copied_id = content["parts"][1]["id"].get<std::string>();
    EXPECT_NE(copied_id, attachment->id);
    EXPECT_EQ(content["parts"][1]["key"], "local-1");
    const auto copy = acecode::load_attachment(project_dir, target, copied_id);
    ASSERT_TRUE(copy);
    EXPECT_EQ(acecode::read_attachment_bytes(*copy), std::optional<std::string>{"abc"});
    const auto blob = cpr::Get(cpr::Url{fx.url(copy->blob_url)});
    ASSERT_EQ(blob.status_code, 200) << blob.text;
    EXPECT_EQ(blob.text, "abc");
    const auto draft = cpr::Get(cpr::Url{fx.url("/api/sessions/" + target + "/draft")});
    ASSERT_EQ(draft.status_code, 200);
    EXPECT_EQ(json::parse(draft.text)["composer_content"], content);
    const auto sent = cpr::Post(cpr::Url{fx.url("/api/sessions/" + target + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", "before  after"}, {"composer_content", content},
            {"attachments", json::array({json{{"id", copied_id}}})}}.dump()});
    EXPECT_EQ(sent.status_code, 202) << sent.text;
}

TEST(WebServerHttp, ComposerContentForkRetainsEarlierUploadsAfterSourceAttachmentRemoval) {
    WebServerFixture fx;
    const auto sid = create_workspace_session(fx, fx.cwd_dir.string());
    ASSERT_FALSE(sid.empty());
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    const auto project_dir = acecode::SessionStorage::get_project_dir(entry->cwd);
    const auto attachment = acecode::save_attachment(project_dir, sid, "earlier.txt", "text/plain", "earlier bytes");
    ASSERT_TRUE(attachment);
    acecode::ChatMessage earlier;
    earlier.role = "user";
    earlier.uuid = "earlier-structured";
    earlier.content = "review  please";
    earlier.content_parts = json::array({
        json{{"type", "text"}, {"text", earlier.content}},
        json{{"type", "file"}, {"attachment", acecode::attachment_to_json(*attachment)}}
    });
    earlier.metadata["attachments"] = json::array({acecode::attachment_to_json(*attachment)});
    earlier.metadata["composer_content"] = json{{"version", 1}, {"parts", json::array({
        json{{"type", "text"}, {"text", "review "}},
        json{{"type", "attachment"}, {"key", "earlier-key"}, {"id", attachment->id}, {"name", "earlier.txt"}, {"kind", "file"}},
        json{{"type", "text"}, {"text", " please"}}
    })}};
    entry->sm->on_message(earlier);
    append_message(entry.get(), "assistant", "reviewed", "earlier-answer");
    append_message(entry.get(), "user", "later prompt", "later-user");
    const auto fork = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/fork")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"at_message_id":"later-user"})"});
    ASSERT_EQ(fork.status_code, 200) << fork.text;
    const auto target = json::parse(fork.text)["session_id"].get<std::string>();
    const auto target_entry = fx.registry->acquire(target);
    ASSERT_TRUE(target_entry);
    const auto messages = target_entry->sm->load_active_messages();
    ASSERT_EQ(messages.size(), 2u);
    const auto content = messages[0].metadata["composer_content"];
    const auto copied_id = content["parts"][1]["id"].get<std::string>();
    EXPECT_NE(copied_id, attachment->id);
    EXPECT_EQ(messages[0].metadata["attachments"][0]["session_id"], target);
    EXPECT_EQ(messages[0].content_parts[1]["attachment"]["id"], copied_id);
    EXPECT_EQ(entry->sm->load_active_messages()[0].metadata["composer_content"]["parts"][1]["id"], attachment->id);
    // Remove only this fixture's generated source-session attachments.
    std::filesystem::remove_all(path_from_utf8(project_dir) / "attachments" / sid);
    const auto copy = acecode::load_attachment(project_dir, target, copied_id);
    ASSERT_TRUE(copy);
    const auto blob = cpr::Get(cpr::Url{fx.url(copy->blob_url)});
    ASSERT_EQ(blob.status_code, 200) << blob.text;
    EXPECT_EQ(blob.text, "earlier bytes");
    const auto sent = cpr::Post(cpr::Url{fx.url("/api/sessions/" + target + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", "review  please"}, {"composer_content", content},
            {"attachments", json::array({json{{"id", copied_id}}})}}.dump()});
    EXPECT_EQ(sent.status_code, 202) << sent.text;
}

namespace {

// Count real user submissions, excluding hidden context snapshots/updates.
// Wait for the expected submission count and the end of the agent turn.
std::vector<acecode::ChatMessage> wait_for_user_messages(
    acecode::SessionEntry& entry, std::size_t expected_count) {
    std::vector<acecode::ChatMessage> users;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline) {
        const bool idle = entry.loop->try_run_idle_control([&] {
            users.clear();
            for (const auto& message : entry.loop->messages()) {
                if (acecode::is_real_user_message(message)) users.push_back(message);
            }
        });
        if (idle && users.size() >= expected_count) break;
        std::this_thread::sleep_for(10ms);
    }
    return users;
}

} // namespace

// 触发场景:输入框里手打「分析」,再粘贴一段 200 KiB 的内联粘贴块;顶层 text
// 故意给一个过期的兼容值 "stale"(旧客户端只会带编辑器文本)。
// 期望:202;消息正文 = 编辑器文本 + "\n\n" + 粘贴原文(服务端按 composer_content
// 重算 submission_text,不信顶层 text);metadata.composer_content 保留粘贴块;
// 落盘的消息与内存一致。
TEST(WebServerHttp, PastedTextPartBecomesMessageBody) {
    WebServerFixture fx;
    const auto create = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto sid = json::parse(create.text)["session_id"].get<std::string>();
    const std::string block(200 * 1024, 'x');
    const json content{{"version", 1}, {"parts", json::array({
        json{{"type", "text"}, {"text", "分析"}},
        json{{"type", "pasted_text"}, {"key", "paste-1"}, {"text", block}},
    })}};
    const auto accepted = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", "stale"}, {"composer_content", content},
            {"client_message_id", "pasted-inline"}}.dump()});
    ASSERT_EQ(accepted.status_code, 202) << accepted.text;
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    const auto users = wait_for_user_messages(*entry, 1);
    ASSERT_EQ(users.size(), 1u);
    EXPECT_EQ(users[0].content, "分析\n\n" + block);
    EXPECT_FALSE(users[0].metadata.contains("display_text"));
    ASSERT_TRUE(users[0].metadata.contains("composer_content"));
    const auto& parts = users[0].metadata["composer_content"]["parts"];
    ASSERT_EQ(parts.size(), 2u);
    EXPECT_EQ(parts[1]["type"], "pasted_text");
    EXPECT_EQ(parts[1]["key"], "paste-1");
    EXPECT_EQ(parts[1]["text"], block);
    const auto disk = entry->sm->load_active_messages();
    ASSERT_FALSE(disk.empty());
    EXPECT_EQ(disk.front().content, users[0].content);
    EXPECT_EQ(disk.front().metadata["composer_content"], users[0].metadata["composer_content"]);
}

// 触发场景:编辑器为空,只粘贴了一段以「/<已注册 skill>」开头的材料(比如一段
// 聊天记录或日志正好以斜杠命令开头)。
// 期望:按普通消息发送 —— content 等于粘贴原文,没有 display_text。同一条命令
// 手打在编辑器里则照常展开(对照组,证明 skill 确实已注册)。
// 回归:粘贴材料被当成 skill 命令展开,模型收到的是 skill 提示而不是用户材料。
TEST(WebServerHttp, LeadingPastedTextSkipsSkillExpansion) {
    WebServerFixture fx;
    fx.cfg.skills.reuse_opencode = false;
    write_text(
        fx.cwd_dir / ".acecode" / "skills" / "paste-probe" / "SKILL.md",
        "---\nname: paste-probe\ndescription: Paste probe workflow\n---\n\n"
        "Follow the paste probe workflow.\n");
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto create = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto sid = json::parse(create.text)["session_id"].get<std::string>();
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    auto skills = fx.registry->skill_registry_snapshot(sid);
    ASSERT_NE(skills, nullptr);
    ASSERT_TRUE(skills->find("paste-probe").has_value());

    const std::string pasted = "/paste-probe 分析这段日志\nERROR at line 1";
    const json content{{"version", 1}, {"parts", json::array({
        json{{"type", "text"}, {"text", ""}},
        json{{"type", "pasted_text"}, {"key", "paste-1"}, {"text", pasted}},
    })}};
    const auto sent = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", ""}, {"composer_content", content}}.dump()});
    ASSERT_EQ(sent.status_code, 202) << sent.text;
    auto users = wait_for_user_messages(*entry, 1);
    ASSERT_GE(users.size(), 1u);
    EXPECT_EQ(users[0].content, pasted);
    EXPECT_FALSE(users[0].metadata.contains("display_text"));

    const json typed{{"version", 1}, {"parts", json::array({
        json{{"type", "text"}, {"text", "/paste-probe inspect"}},
    })}};
    const auto typed_sent = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", "/paste-probe inspect"}, {"composer_content", typed}}.dump()});
    ASSERT_EQ(typed_sent.status_code, 202) << typed_sent.text;
    users = wait_for_user_messages(*entry, 2);
    ASSERT_GE(users.size(), 2u);
    EXPECT_NE(users[1].content, "/paste-probe inspect");
    EXPECT_EQ(users[1].metadata.value("display_text", ""), "/paste-probe inspect");
}

// 触发场景:在一条「手打文字 + 内联粘贴块」的 user 消息上分叉(点提示词回填)。
// 期望:响应的 restored_prompt 与新会话 meta 的 input_draft 都只是编辑器文本
// 「请分析」,粘贴正文只在 restored_composer_content 里出现一次;前端据此把
// 编辑器文本放回输入框、把粘贴块还原成卡片。
// 回归:restored_prompt 取消息全文,粘贴正文被整段塞回编辑器(几百 KB 进 Slate
// 就卡死),草稿 meta 里还重复存了一份。
TEST(WebServerHttp, ForkFromPastedMessageRestoresEditorTextAsPrompt) {
    WebServerFixture fx;
    const auto sid = create_workspace_session(fx, fx.cwd_dir.string());
    ASSERT_FALSE(sid.empty());
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    const std::string body = "PASTED BODY LINE 1\nPASTED BODY LINE 2";
    acecode::ChatMessage message;
    message.role = "user";
    message.uuid = "pasted-fork-user";
    message.content = "请分析\n\n" + body;
    message.metadata["composer_content"] = json{{"version", 1}, {"parts", json::array({
        json{{"type", "text"}, {"text", "请分析"}},
        json{{"type", "pasted_text"}, {"key", "paste-1"}, {"text", body}},
    })}};
    entry->sm->on_message(message);
    const auto fork = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/fork")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"at_message_id":"pasted-fork-user"})"});
    ASSERT_EQ(fork.status_code, 200) << fork.text;
    const auto response = json::parse(fork.text);
    EXPECT_EQ(response["restored_prompt"], "请分析");
    ASSERT_TRUE(response.contains("restored_composer_content"));
    EXPECT_EQ(response["restored_composer_content"]["parts"][1]["text"], body);
    const auto target = response["session_id"].get<std::string>();
    const auto project_dir = acecode::SessionStorage::get_project_dir(entry->cwd);
    const auto meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(project_dir, target));
    EXPECT_EQ(meta.input_draft, "请分析");
    EXPECT_EQ(meta.input_draft.find("PASTED BODY"), std::string::npos);
    const auto draft = cpr::Get(cpr::Url{fx.url("/api/sessions/" + target + "/draft")});
    ASSERT_EQ(draft.status_code, 200) << draft.text;
    const auto draft_body = json::parse(draft.text);
    EXPECT_EQ(draft_body["text"], "请分析");
    EXPECT_EQ(draft_body["composer_content"], response["restored_composer_content"]);
}

// 触发场景:首页草稿文件 input_draft.json 含本版本不认识的部件类型(比如以后的
// 版本写出、再降级回来)。
// 期望:GET 仍报 500(如实暴露读不懂);PUT 不再先读旧草稿失败 → 记日志后当作空
// 草稿覆盖写,200,之后 GET 恢复 200;DELETE 对读不懂的旧草稿返回 200 且
// cleared=false,不动文件。
// 回归:PUT 先读旧草稿就抛异常,首页输入框从此每次保存都 500、永远恢复不了。
TEST(WebServerHttp, WorkspaceDraftPutOverwritesUnreadableOldDraft) {
    WebServerFixture fx;
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto endpoint = "/api/workspaces/" + hash + "/draft";
    const auto headers = cpr::Header{{"Content-Type", "application/json"}};
    const auto path = fx.projects_dir / hash / "input_draft.json";
    const auto unreadable = json{{"text", "future"}, {"composer_content", {
        {"version", 1}, {"parts", json::array({json{{"type", "future_part"}, {"x", 1}}})}}}}.dump();
    std::filesystem::create_directories(path.parent_path());
    write_text(path, unreadable);

    EXPECT_EQ(cpr::Get(cpr::Url{fx.url(endpoint)}, cpr::Timeout{5000}).status_code, 500);
    const auto cleared = cpr::Delete(cpr::Url{fx.url(endpoint)}, headers,
        cpr::Body{json{{"text", "future"}}.dump()}, cpr::Timeout{5000});
    ASSERT_EQ(cleared.status_code, 200) << cleared.text;
    EXPECT_EQ(json::parse(cleared.text)["cleared"], false);
    EXPECT_EQ(read_text(path), unreadable);

    const auto saved = cpr::Put(cpr::Url{fx.url(endpoint)}, headers,
        cpr::Body{json{{"text", "fresh draft"}}.dump()}, cpr::Timeout{5000});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    EXPECT_EQ(json::parse(saved.text)["text"], "fresh draft");
    const auto read_back = cpr::Get(cpr::Url{fx.url(endpoint)}, cpr::Timeout{5000});
    ASSERT_EQ(read_back.status_code, 200) << read_back.text;
    EXPECT_EQ(json::parse(read_back.text)["text"], "fresh draft");
}

namespace {

// 以 origin=pasted_text 上传一段粘贴文本;返回 201 响应里的 attachment(失败为 null)。
json upload_pasted_text(WebServerFixture& fx, const std::string& endpoint,
                        const std::string& text, const std::string& name = "pasted-text.txt") {
    const auto response = cpr::Post(cpr::Url{fx.url(endpoint)},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"name", name}, {"mime_type", "text/plain"},
            {"data_base64", acecode::base64_encode(text)}, {"origin", "pasted_text"},
            {"paste", {{"chars", text.size()}, {"lines", 1}}}}.dump()},
        cpr::Timeout{10000});
    if (response.status_code != 201) {
        ADD_FAILURE() << "upload " << endpoint << " -> " << response.status_code << " " << response.text;
        return nullptr;
    }
    return json::parse(response.text)["attachment"];
}

json paste_attachment_part(const json& attachment, const std::string& key) {
    return json{{"type", "attachment"}, {"key", key},
        {"id", attachment["id"]}, {"name", attachment["name"]}, {"kind", "file"},
        {"mime_type", "text/plain"}, {"paste", {{"title", "粘贴的日志"}, {"chars", 3}, {"lines", 1}}}};
}

std::vector<std::string> subdirectory_names(const std::filesystem::path& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.is_directory()) names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

} // namespace

// 触发场景:会话内粘贴 200 KiB 文本,前端以 origin=pasted_text 上传成附件,再发
// 「看下这个」+ 该附件(composer 里是带 paste 描述的 attachment 部件)。
// 期望:上传 201 且记录带 metadata.origin / pasted_text;blob 读回逐字节相等;发送
// 202,消息正文只有编辑器文本(粘贴正文不进 content),content_parts 带 file 部件
// 且附件元数据 origin=pasted_text,composer 部件保留 paste 描述。
TEST(WebServerHttp, PastedTextUploadIsSentAsFileReference) {
    WebServerFixture fx;
    const auto create = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto sid = json::parse(create.text)["session_id"].get<std::string>();
    std::string pasted;
    while (pasted.size() < 200 * 1024) pasted += "2026-09-24 ERROR 日志行\n";
    const auto attachment = upload_pasted_text(fx, "/api/sessions/" + sid + "/attachments", pasted);
    ASSERT_TRUE(attachment.is_object());
    EXPECT_EQ(attachment["metadata"]["origin"], "pasted_text");
    EXPECT_EQ(attachment["metadata"]["pasted_text"]["lines"], 1);
    const auto blob = cpr::Get(cpr::Url{fx.url(attachment["blob_url"].get<std::string>())});
    ASSERT_EQ(blob.status_code, 200);
    EXPECT_EQ(blob.text, pasted);

    const json content{{"version", 1}, {"parts", json::array({
        json{{"type", "text"}, {"text", "看下这个"}},
        paste_attachment_part(attachment, "paste-1"),
    })}};
    const auto sent = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", "看下这个"}, {"composer_content", content},
            {"attachments", json::array({attachment["id"]})}}.dump()});
    ASSERT_EQ(sent.status_code, 202) << sent.text;
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    const auto users = wait_for_user_messages(*entry, 1);
    ASSERT_EQ(users.size(), 1u);
    EXPECT_EQ(users[0].content, "看下这个");
    bool has_file_part = false;
    for (const auto& part : users[0].content_parts) {
        if (part.value("type", "") != "file") continue;
        has_file_part = true;
        EXPECT_EQ(part["attachment"]["id"], attachment["id"]);
        EXPECT_EQ(part["attachment"]["metadata"]["origin"], "pasted_text");
    }
    EXPECT_TRUE(has_file_part);
    EXPECT_EQ(users[0].metadata["attachments"][0]["metadata"]["origin"], "pasted_text");
    const auto& part = users[0].metadata["composer_content"]["parts"][1];
    EXPECT_EQ(part["paste"]["title"], "粘贴的日志");
    EXPECT_FALSE(part.contains("store"));
}

// 触发场景:首页(还没有会话)粘贴大段文本 → 上传到工作区草稿附件区 → 首页草稿引用
// 它 → 新建会话 → 发送前用 from_workspace_draft 导入 → 以新 id 发送;之后草稿不再
// 引用它,且它已超过 10 分钟年龄门。
// 期望:草稿附件区只收 pasted_text 快照(没有 origin、带 source_path 都 400);响应
// blob_url 是工作区路由且读回相等;草稿 GET 带回 store / store_scope;导入得到本会话
// 的新 id,内容相等、来源元数据随行;发送 202 且消息里的部件不再带 store;再次保存
// 不引用它的草稿后,旧草稿附件被回收,会话里的副本不受影响。
TEST(WebServerHttp, WorkspaceDraftPasteSurvivesAndImportsIntoNewSession) {
    WebServerFixture fx;
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto draft_endpoint = "/api/workspaces/" + hash + "/draft";
    const auto headers = cpr::Header{{"Content-Type", "application/json"}};
    const std::string pasted(150 * 1024, 'p');

    const auto no_origin = cpr::Post(cpr::Url{fx.url(draft_endpoint + "/attachments")}, headers,
        cpr::Body{json{{"name", "a.txt"}, {"mime_type", "text/plain"},
            {"data_base64", acecode::base64_encode("abc")}}.dump()});
    EXPECT_EQ(no_origin.status_code, 400) << no_origin.text;
    const auto reference = cpr::Post(cpr::Url{fx.url(draft_endpoint + "/attachments")}, headers,
        cpr::Body{json{{"name", "a.txt"}, {"mime_type", "text/plain"}, {"origin", "pasted_text"},
            {"source_path", fx.cwd}, {"reference_only", true}}.dump()});
    EXPECT_EQ(reference.status_code, 400) << reference.text;

    const auto draft_attachment = upload_pasted_text(fx, draft_endpoint + "/attachments", pasted);
    ASSERT_TRUE(draft_attachment.is_object());
    const auto draft_id = draft_attachment["id"].get<std::string>();
    EXPECT_EQ(draft_attachment["blob_url"],
              "/api/workspaces/" + hash + "/draft/attachments/" + draft_id + "/blob");
    const auto draft_blob = cpr::Get(cpr::Url{fx.url(draft_attachment["blob_url"].get<std::string>())});
    ASSERT_EQ(draft_blob.status_code, 200);
    EXPECT_EQ(draft_blob.text, pasted);
    const auto draft_dir = fx.projects_dir / hash / "attachments" / acecode::kWorkspaceDraftAttachmentOwner;
    ASSERT_TRUE(std::filesystem::exists(draft_dir / (draft_id + ".json")));

    auto part = paste_attachment_part(draft_attachment, "paste-home");
    part["store"] = "workspace_draft";
    part["store_scope"] = hash;
    const json content{{"version", 1}, {"parts", json::array({part})}};
    const auto saved = cpr::Put(cpr::Url{fx.url(draft_endpoint)}, headers,
        cpr::Body{json{{"text", ""}, {"composer_content", content}}.dump()});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    const auto restored = cpr::Get(cpr::Url{fx.url(draft_endpoint)});
    ASSERT_EQ(restored.status_code, 200) << restored.text;
    const auto restored_part = json::parse(restored.text)["composer_content"]["parts"][0];
    EXPECT_EQ(restored_part["store"], "workspace_draft");
    EXPECT_EQ(restored_part["store_scope"], hash);
    EXPECT_EQ(restored_part["id"], draft_id);

    const auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        headers, cpr::Body{"{}"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto sid = json::parse(create.text)["session_id"].get<std::string>();
    const auto imported = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")}, headers,
        cpr::Body{json{{"from_workspace_draft", {{"workspace", hash}, {"id", draft_id}}}}.dump()});
    ASSERT_EQ(imported.status_code, 201) << imported.text;
    const auto session_attachment = json::parse(imported.text)["attachment"];
    EXPECT_NE(session_attachment["id"], draft_id);
    EXPECT_EQ(session_attachment["session_id"], sid);
    EXPECT_EQ(session_attachment["metadata"]["origin"], "pasted_text");
    const auto session_blob = cpr::Get(cpr::Url{fx.url(session_attachment["blob_url"].get<std::string>())});
    ASSERT_EQ(session_blob.status_code, 200);
    EXPECT_EQ(session_blob.text, pasted);

    auto sent_part = part;
    sent_part["id"] = session_attachment["id"];
    const json sent_content{{"version", 1}, {"parts", json::array({sent_part})}};
    const auto sent = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")}, headers,
        cpr::Body{json{{"text", ""}, {"composer_content", sent_content},
            {"attachments", json::array({session_attachment["id"]})}}.dump()});
    ASSERT_EQ(sent.status_code, 202) << sent.text;
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    const auto users = wait_for_user_messages(*entry, 1);
    ASSERT_EQ(users.size(), 1u);
    const auto& message_part = users[0].metadata["composer_content"]["parts"][0];
    EXPECT_EQ(message_part["id"], session_attachment["id"]);
    EXPECT_FALSE(message_part.contains("store"));
    EXPECT_FALSE(message_part.contains("store_scope"));

    // 草稿已发送、不再引用该附件,且它早于 10 分钟年龄门 → 下一次保存时回收。
    std::filesystem::last_write_time(draft_dir / (draft_id + ".json"),
        std::filesystem::file_time_type::clock::now() - std::chrono::hours(1));
    const auto cleared = cpr::Put(cpr::Url{fx.url(draft_endpoint)}, headers,
        cpr::Body{json{{"text", ""}}.dump()});
    ASSERT_EQ(cleared.status_code, 200) << cleared.text;
    EXPECT_FALSE(std::filesystem::exists(draft_dir / (draft_id + ".json")));
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url(draft_attachment["blob_url"].get<std::string>())}).status_code, 404);
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url(session_attachment["blob_url"].get<std::string>())}).text, pasted);
}

// 触发场景:首页处于「无工作区」时粘贴(草稿 scope = __no_workspace__),随后把消息
// 发到一个真实 workspace 的新会话。
// 期望:按部件上的 scope(而不是会话所属 workspace)导入成功、内容相等;草稿附件落在
// no-workspace 缓存根的 project dir 下,缓存根本身没有新增子目录。
// 回归:附件目录若放在缓存根下,list_no_workspace_session_cwds 会把 attachments/
// 当成一个无工作区会话的 cwd,侧栏凭空多出会话。
TEST(WebServerHttp, NoWorkspaceDraftPasteImportsIntoRealWorkspaceSession) {
    WebServerFixture fx;
    const RemoveTreeOnExit no_workspace_project{path_from_utf8(
        acecode::SessionStorage::get_project_dir(fx.no_workspace_cache_root.string()))};
    const auto before = subdirectory_names(fx.no_workspace_cache_root);
    const std::string pasted = "no workspace paste\nline 2\n";
    const auto draft_attachment = upload_pasted_text(
        fx, "/api/workspaces/__no_workspace__/draft/attachments", pasted);
    ASSERT_TRUE(draft_attachment.is_object());
    const auto draft_id = draft_attachment["id"].get<std::string>();
    EXPECT_EQ(draft_attachment["blob_url"],
              "/api/workspaces/__no_workspace__/draft/attachments/" + draft_id + "/blob");
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url(draft_attachment["blob_url"].get<std::string>())}).text, pasted);
    EXPECT_TRUE(std::filesystem::exists(no_workspace_project.path / "attachments" /
        acecode::kWorkspaceDraftAttachmentOwner / (draft_id + ".json")));
    EXPECT_EQ(subdirectory_names(fx.no_workspace_cache_root), before);

    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto sid = json::parse(create.text)["session_id"].get<std::string>();
    const auto imported = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"from_workspace_draft",
            {{"workspace", "__no_workspace__"}, {"id", draft_id}}}}.dump()});
    ASSERT_EQ(imported.status_code, 201) << imported.text;
    const auto session_attachment = json::parse(imported.text)["attachment"];
    EXPECT_EQ(session_attachment["session_id"], sid);
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url(session_attachment["blob_url"].get<std::string>())}).text, pasted);
    // 同一个 id 在会话所属 workspace 的草稿区里不存在:scope 不能靠会话推断。
    const auto wrong_scope = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"from_workspace_draft", {{"workspace", hash}, {"id", draft_id}}}}.dump()});
    EXPECT_EQ(wrong_scope.status_code, 404) << wrong_scope.text;
    EXPECT_EQ(subdirectory_names(fx.no_workspace_cache_root), before);
}

// 触发场景:客户端没有先导入,直接拿首页草稿附件的 id 发消息。
// 期望:404 —— 消息路由只认本会话的附件记录,草稿附件区不是会话附件。
TEST(WebServerHttp, WorkspaceDraftAttachmentIdIsRejectedByMessageRoute) {
    WebServerFixture fx;
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto draft_attachment = upload_pasted_text(
        fx, "/api/workspaces/" + hash + "/draft/attachments", "draft only");
    ASSERT_TRUE(draft_attachment.is_object());
    const auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto sid = json::parse(create.text)["session_id"].get<std::string>();
    const auto sent = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", "hi"}, {"attachments", json::array({draft_attachment["id"]})}}.dump()});
    EXPECT_EQ(sent.status_code, 404) << sent.text;
}

// 触发场景:会话上传请求同时带 from_workspace_draft 与 data_base64(或导入参数形状
// 不对、id 不存在)。
// 期望:混用 400、形状错误 400、找不到 404,都不产生新附件。
TEST(WebServerHttp, SessionUploadRejectsMixedImportAndData) {
    WebServerFixture fx;
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto draft_attachment = upload_pasted_text(
        fx, "/api/workspaces/" + hash + "/draft/attachments", "mixed");
    ASSERT_TRUE(draft_attachment.is_object());
    const auto create = cpr::Post(cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto sid = json::parse(create.text)["session_id"].get<std::string>();
    const auto endpoint = fx.url("/api/sessions/" + sid + "/attachments");
    const auto post = [&](const json& body) {
        return cpr::Post(cpr::Url{endpoint}, cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{body.dump()});
    };
    const json import{{"workspace", hash}, {"id", draft_attachment["id"]}};
    EXPECT_EQ(post(json{{"from_workspace_draft", import}, {"name", "a.txt"},
        {"mime_type", "text/plain"}, {"data_base64", "YWJj"}}).status_code, 400);
    EXPECT_EQ(post(json{{"from_workspace_draft", import}, {"reference_only", true},
        {"source_path", fx.cwd}}).status_code, 400);
    EXPECT_EQ(post(json{{"from_workspace_draft", "not-an-object"}}).status_code, 400);
    EXPECT_EQ(post(json{{"from_workspace_draft", {{"workspace", hash}, {"id", "att_missing"}}}})
        .status_code, 404);
    const auto project_dir = acecode::SessionStorage::get_project_dir(fx.registry->acquire(sid)->cwd);
    EXPECT_FALSE(std::filesystem::exists(path_from_utf8(project_dir) / "attachments" / sid));
}

// 触发场景:用户输入「/<已注册 skill> 分析」并附带一个大段粘贴落成的文件块;对照组
// 是同样的命令附带一个普通文本附件。
// 期望:粘贴来源的附件不挡 skill 展开 —— content 是 skill 提示、display_text 是原文、
// content_parts 仍带 file 部件;普通附件保持原行为,命令按字面发送。
// 回归:粘贴内容跨过 128 KiB 变成文件块后,同一条命令就从「展开 skill」翻成「字面
// 发送 /xxx」,行为随一条看不见的大小线翻转。
TEST(WebServerHttp, SkillCommandWithPastedFileBlockStillExpands) {
    WebServerFixture fx;
    fx.cfg.skills.reuse_opencode = false;
    write_text(
        fx.cwd_dir / ".acecode" / "skills" / "paste-probe" / "SKILL.md",
        "---\nname: paste-probe\ndescription: Paste probe workflow\n---\n\n"
        "Follow the paste probe workflow.\n");
    const auto hash = acecode::compute_cwd_hash(fx.cwd);
    const auto create = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + hash + "/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(create.status_code, 201) << create.text;
    const auto sid = json::parse(create.text)["session_id"].get<std::string>();
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    auto skills = fx.registry->skill_registry_snapshot(sid);
    ASSERT_NE(skills, nullptr);
    ASSERT_TRUE(skills->find("paste-probe").has_value());

    const auto pasted = upload_pasted_text(
        fx, "/api/sessions/" + sid + "/attachments", "ERROR 1\nERROR 2\n");
    ASSERT_TRUE(pasted.is_object());
    const std::string command = "/paste-probe 分析";
    const json content{{"version", 1}, {"parts", json::array({
        json{{"type", "text"}, {"text", command}},
        paste_attachment_part(pasted, "paste-1"),
    })}};
    const auto sent = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", command}, {"composer_content", content},
            {"attachments", json::array({pasted["id"]})}}.dump()});
    ASSERT_EQ(sent.status_code, 202) << sent.text;
    auto users = wait_for_user_messages(*entry, 1);
    ASSERT_GE(users.size(), 1u);
    EXPECT_NE(users[0].content, command);
    EXPECT_NE(users[0].content.find("paste-probe"), std::string::npos);
    EXPECT_EQ(users[0].metadata.value("display_text", ""), command);
    bool has_file_part = false;
    for (const auto& part : users[0].content_parts) {
        if (part.value("type", "") == "file") has_file_part = true;
    }
    EXPECT_TRUE(has_file_part);

    const auto ordinary = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{R"({"name":"notes.txt","mime_type":"text/plain","data_base64":"YWJj"})"});
    ASSERT_EQ(ordinary.status_code, 201) << ordinary.text;
    const auto ordinary_id = json::parse(ordinary.text)["attachment"]["id"];
    const auto literal = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/messages")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"text", "/paste-probe inspect"},
            {"attachments", json::array({ordinary_id})}}.dump()});
    ASSERT_EQ(literal.status_code, 202) << literal.text;
    users = wait_for_user_messages(*entry, 2);
    ASSERT_GE(users.size(), 2u);
    EXPECT_EQ(users[1].content, "/paste-probe inspect");
    EXPECT_FALSE(users[1].metadata.contains("display_text"));
}

// 场景(openspec add-security-center):安全中心的沙盒配置路由。GET 默认快照 →
// PUT 网络开关 + deny 清单 → 落到 fixture 的临时 config.json → GET 回读一致;
// 非法条目(相对路径)400 且带 field,配置不变。
TEST(SecurityCenterSmoke, SandboxConfigRoundTripsThroughConfigJson) {
    WebServerFixture fx;
    const std::string writable_path = (fx.tmp_dir / "sandbox-output").generic_string();
    auto get = cpr::Get(cpr::Url{fx.url("/api/config/sandbox")});
    ASSERT_EQ(get.status_code, 200) << get.text;
    auto snapshot = json::parse(get.text);
    EXPECT_EQ(snapshot["enabled"], true);
    EXPECT_EQ(snapshot["network_access"], false);
    EXPECT_TRUE(snapshot["filesystem"]["deny"].empty());
    EXPECT_TRUE(snapshot.contains("platform"));
    EXPECT_EQ(snapshot["defaults"]["deny"][0], "~/.ssh");

    auto put = cpr::Put(cpr::Url{fx.url("/api/config/sandbox")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"network_access", true},
                       {"filesystem", json{{"deny", json::array({"~/.ssh", "**/.env"})},
                                           {"write", json::array({writable_path})}}}}.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    const auto applied = json::parse(put.text);
    EXPECT_EQ(applied["network_access"], true);
    EXPECT_EQ(applied["filesystem"]["deny"], json::array({"~/.ssh", "**/.env"}));
    EXPECT_EQ(applied["filesystem"]["write"], json::array({writable_path}));
    EXPECT_TRUE(applied.contains("refreshed_sessions"));

    const auto persisted = acecode::load_config_from_path((fx.tmp_dir / "config.json").string());
    EXPECT_TRUE(persisted.sandbox.network_access);
    EXPECT_EQ(persisted.sandbox.filesystem_deny, (std::vector<std::string>{"~/.ssh", "**/.env"}));
    EXPECT_EQ(persisted.sandbox.filesystem_write, std::vector<std::string>{writable_path});

    auto bad = cpr::Put(cpr::Url{fx.url("/api/config/sandbox")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"filesystem", json{{"read", json::array({"src"})}}}}.dump()});
    ASSERT_EQ(bad.status_code, 400) << bad.text;
    EXPECT_EQ(json::parse(bad.text)["field"], "filesystem.read");
    auto again = json::parse(cpr::Get(cpr::Url{fx.url("/api/config/sandbox")}).text);
    EXPECT_TRUE(again["filesystem"]["read"].empty());
    EXPECT_EQ(again["filesystem"]["deny"], json::array({"~/.ssh", "**/.env"}));
}

// 场景:命令安全的托管规则文件路由。GET 在空目录下也列出两个托管文件(exists=false);
// PUT 写入放行 / 询问 / 禁止规则 → 文件落在 <data_dir>/rules 下 → GET 回读一致;
// 非托管文件名与 `rm` 放行都 400 且文件不变。
TEST(SecurityCenterSmoke, ManagedExecRulesRoundTripThroughRulesDirectory) {
    WebServerFixture fx;
    auto get = cpr::Get(cpr::Url{fx.url("/api/security/exec-rules")});
    ASSERT_EQ(get.status_code, 200) << get.text;
    auto snapshot = json::parse(get.text);
    ASSERT_EQ(snapshot["files"].size(), 2u);
    EXPECT_EQ(snapshot["files"][0]["name"], "default.rules");
    EXPECT_EQ(snapshot["files"][0]["exists"], false);
    EXPECT_EQ(snapshot["files"][1]["name"], "default.sandboxed.rules");

    const json body{{"files", json{
        {"default.rules", json::array({
            json{{"pattern", json::array({"pnpm", "test"})}, {"decision", "allow"}, {"justification", "ci"}},
            json{{"pattern", json::array({"git", "push"})}, {"decision", "prompt"}}})},
        {"default.sandboxed.rules", json::array({
            json{{"pattern", json::array({"git", "push", "--force"})}, {"decision", "allow"}}})}}}};
    auto put = cpr::Put(cpr::Url{fx.url("/api/security/exec-rules")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()});
    ASSERT_EQ(put.status_code, 200) << put.text;
    const auto written = json::parse(put.text);
    EXPECT_EQ(written["files"][0]["rules"].size(), 2u);
    EXPECT_EQ(written["files"][0]["rules"][0]["display"], "pnpm test");
    EXPECT_EQ(written["files"][0]["rules"][0]["justification"], "ci");
    EXPECT_EQ(written["files"][1]["rules"][0]["display"], "git push --force");
    const auto on_disk = read_text(fx.tmp_dir / "rules" / "default.rules");
    EXPECT_NE(on_disk.find("prefix_rule(pattern=[\"pnpm\", \"test\"], decision=\"allow\", justification=\"ci\")"),
              std::string::npos) << on_disk;

    auto custom = cpr::Put(cpr::Url{fx.url("/api/security/exec-rules")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"files", json{{"custom.rules", json::array()}}}}.dump()});
    EXPECT_EQ(custom.status_code, 400) << custom.text;
    auto banned = cpr::Put(cpr::Url{fx.url("/api/security/exec-rules")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"files", json{{"default.rules", json::array({
            json{{"pattern", json::array({"rm"})}, {"decision", "allow"}}})}}}}.dump()});
    EXPECT_EQ(banned.status_code, 400) << banned.text;
    EXPECT_EQ(read_text(fx.tmp_dir / "rules" / "default.rules"), on_disk) << "被拒的 PUT 不改文件";
}

// 场景:审计路由。进程级审计存储指到临时文件并写两条 → 列表(筛选 / 分页)、汇总
// (被拦路径)、导出(CSV 附件头)、清空;未配置时 503。
TEST(SecurityCenterSmoke, AuditRoutesListSummarizeExportAndClear) {
    WebServerFixture fx;
    auto& log = acecode::security::audit_log();
    log.close();
    auto unavailable = cpr::Get(cpr::Url{fx.url("/api/security/audit")});
    EXPECT_EQ(unavailable.status_code, 503) << unavailable.text;
    std::string error;
    ASSERT_TRUE(log.open_file((fx.tmp_dir / "audit.sqlite3").string(), &error)) << error;
    struct Closer { ~Closer() { acecode::security::audit_log().close(); } } closer;
    acecode::security::AuditEntry allowed;
    allowed.category = "command";
    allowed.decision = "allow";
    allowed.source = "auto";
    allowed.reason = "known_safe";
    allowed.tool = "bash";
    allowed.target = "git status";
    allowed.ts_ms = 1000;
    ASSERT_TRUE(log.record(allowed));
    acecode::security::AuditEntry blocked;
    blocked.category = "sandbox";
    blocked.decision = "blocked";
    blocked.source = "sandbox";
    blocked.reason = "permission_denied";
    blocked.tool = "bash";
    blocked.target = "D:/secret/key";
    blocked.ts_ms = 2000;
    ASSERT_TRUE(log.record(blocked));

    auto list = cpr::Get(cpr::Url{fx.url("/api/security/audit?limit=1")});
    ASSERT_EQ(list.status_code, 200) << list.text;
    auto page = json::parse(list.text);
    ASSERT_EQ(page["entries"].size(), 1u);
    EXPECT_EQ(page["entries"][0]["target"], "D:/secret/key");
    EXPECT_EQ(page["has_more"], true);
    EXPECT_EQ(page["total"], 2);
    auto filtered = json::parse(cpr::Get(cpr::Url{fx.url("/api/security/audit?category=command")}).text);
    ASSERT_EQ(filtered["entries"].size(), 1u);
    EXPECT_EQ(filtered["entries"][0]["target"], "git status");
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/security/audit?category=nope")}).status_code, 400);

    auto summary = json::parse(cpr::Get(cpr::Url{fx.url("/api/security/audit/summary")}).text);
    EXPECT_EQ(summary["total"], 2);
    EXPECT_EQ(summary["by_decision"]["blocked"], 1);
    ASSERT_EQ(summary["blocked_paths"].size(), 1u);
    EXPECT_EQ(summary["blocked_paths"][0]["path"], "D:/secret/key");

    auto csv = cpr::Get(cpr::Url{fx.url("/api/security/audit/export?format=csv")});
    ASSERT_EQ(csv.status_code, 200) << csv.text;
    EXPECT_NE(csv.header["Content-Type"].find("text/csv"), std::string::npos);
    EXPECT_NE(csv.header["Content-Disposition"].find("attachment; filename=\"acecode_audit_"), std::string::npos);
    EXPECT_EQ(csv.text.rfind("id,ts_ms,category,", 0), 0u);
    EXPECT_NE(csv.text.find("git status"), std::string::npos);
    auto jsonl = cpr::Get(cpr::Url{fx.url("/api/security/audit/export")});
    ASSERT_EQ(jsonl.status_code, 200);
    EXPECT_EQ(std::count(jsonl.text.begin(), jsonl.text.end(), '\n'), 2);

    auto cleared = cpr::Delete(cpr::Url{fx.url("/api/security/audit")});
    ASSERT_EQ(cleared.status_code, 200) << cleared.text;
    EXPECT_EQ(json::parse(cpr::Get(cpr::Url{fx.url("/api/security/audit/summary")}).text)["total"], 0);
}

// HTTP 排序必须持久化，并且不能抢占名为 reorder 的模型编辑路由。
TEST(WebServerHttp, SavedModelOrderPersistsAndValidatesRequests) {
    WebServerFixture fx;
    const cpr::Header headers{{"Content-Type", "application/json"}};
    const auto added = cpr::Post(cpr::Url{fx.url("/api/models")}, headers,
        cpr::Body{json{{"name", "reorder"}, {"provider", "copilot"}, {"model", "gpt-4o"}}.dump()});
    ASSERT_EQ(added.status_code, 200) << added.text;
    const auto set_default = cpr::Post(cpr::Url{fx.url("/api/config/default-model")}, headers,
        cpr::Body{json{{"name", "fixture-copilot"}}.dump()});
    ASSERT_EQ(set_default.status_code, 200) << set_default.text;

    const auto reordered = cpr::Post(cpr::Url{fx.url("/api/config/model-order")}, headers,
        cpr::Body{json{{"names", {"reorder", "fixture-copilot"}}}.dump()});
    ASSERT_EQ(reordered.status_code, 200) << reordered.text;
    EXPECT_EQ(json::parse(reordered.text), json({{"ok", true}}));
    const auto listed = cpr::Get(cpr::Url{fx.url("/api/models")});
    ASSERT_EQ(listed.status_code, 200);
    EXPECT_EQ(json::parse(listed.text)[0]["name"], "reorder");
    const auto saved = acecode::load_config_from_path((fx.tmp_dir / "config.json").string());
    ASSERT_EQ(saved.saved_models.size(), 2u);
    EXPECT_EQ(saved.saved_models[0].name, "reorder");
    EXPECT_EQ(saved.default_model_name, "fixture-copilot");

    for (const auto& body : std::vector<std::string>{"{", "[]", "{}", R"({"names":[1]})"}) {
        const auto invalid = cpr::Post(cpr::Url{fx.url("/api/config/model-order")}, headers,
            cpr::Body{body});
        EXPECT_EQ(invalid.status_code, 400) << invalid.text;
    }
    const auto conflict = cpr::Post(cpr::Url{fx.url("/api/config/model-order")}, headers,
        cpr::Body{json{{"names", {"reorder", "reorder"}}}.dump()});
    EXPECT_EQ(conflict.status_code, 409);
    EXPECT_EQ(json::parse(conflict.text)["error"], "MODEL_ORDER_CONFLICT");
    EXPECT_EQ(fx.cfg.saved_models[0].name, "reorder");

    const auto edited = cpr::Put(cpr::Url{fx.url("/api/models/reorder")}, headers,
        cpr::Body{json{{"name", "reorder"}, {"provider", "copilot"}, {"model", "gpt-4.1"}}.dump()});
    ASSERT_EQ(edited.status_code, 200) << edited.text;
    EXPECT_EQ(json::parse(edited.text)["model"], "gpt-4.1");
}

// 场景与期望：导入进行中销毁服务器，迟到完成只使用自有任务状态，防止访问已释放 Impl。
TEST(WebServerHttp, ImportCompletionOutlivesDestroyedServerWithoutBorrowingImpl) {
    struct Gate {
        std::mutex mu;
        std::condition_variable cv;
        bool entered = false;
        bool release = false;
        bool timed_out = false;
    };
    auto gate = std::make_shared<Gate>();
    WebServerFixture fx(WebServerFixture::OpencodeImportTag{},
        [gate](const acecode::OpencodeImportOptions& options,
               const acecode::OpencodeImportProgress& progress) {
            {
                std::unique_lock<std::mutex> lock(gate->mu);
                gate->entered = true;
                gate->cv.notify_all();
                gate->timed_out = !gate->cv.wait_for(lock, 5s, [gate] { return gate->release; });
            }
            acecode::OpencodeImportJobStatus status;
            status.workspace_hash = options.workspace_hash;
            status.state = "complete";
            progress(status);
            return status;
        });
    acecode::ScopeExit release_import([gate] {
        { std::lock_guard<std::mutex> lock(gate->mu); gate->release = true; }
        gate->cv.notify_all();
        (void)acecode::wait_for_abandoned_work(6s);
    });
    const auto response = cpr::Get(cpr::Url{fx.url("/api/workspaces")}, cpr::Timeout{2000});
    ASSERT_EQ(response.status_code, 200);
    const auto workspaces = json::parse(response.text);
    ASSERT_FALSE(workspaces.empty());
    const auto hash = workspaces[0]["hash"].get<std::string>();
    const auto started = cpr::Post(
        cpr::Url{fx.url("/api/workspaces/" + url_encode_component(hash) + "/opencode-import")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"}, cpr::Timeout{2000});
    ASSERT_EQ(started.status_code, 202) << started.text;
    {
        std::unique_lock<std::mutex> lock(gate->mu);
        ASSERT_TRUE(gate->cv.wait_for(lock, 2s, [gate] { return gate->entered; }));
    }
    fx.server->stop();
    fx.server_thread.join();
    fx.server.reset();
    {
        std::lock_guard<std::mutex> lock(gate->mu);
        EXPECT_FALSE(gate->timed_out);
        gate->release = true;
    }
    gate->cv.notify_all();
    EXPECT_TRUE(acecode::wait_for_abandoned_work(6s));
}

namespace {
class WsSubscriptionProbe final : public acecode::LocalSessionClient {
public:
    explicit WsSubscriptionProbe(acecode::SessionRegistry& registry)
        : acecode::LocalSessionClient(registry) {}
    SubscriptionId subscribe(const std::string& id, acecode::SessionClient::EventListener listener,
                             std::uint64_t since = 0) override {
        const auto subscription = LocalSessionClient::subscribe(id, listener, since);
        {
            std::lock_guard<std::mutex> lock(mu);
            retained = std::move(listener);
            subscribed = subscription != 0;
        }
        changed.notify_all();
        return subscription;
    }
    void unsubscribe_and_wait(const std::string& id, SubscriptionId subscription) override {
        LocalSessionClient::unsubscribe_and_wait(id, subscription);
        ++unsubscribed;
    }
    acecode::SessionClient::EventListener wait_for_listener() {
        std::unique_lock<std::mutex> lock(mu);
        if (!changed.wait_for(lock, 2s, [this] { return subscribed; })) return {};
        return retained;
    }
    std::atomic<int> unsubscribed{0};
private:
    std::mutex mu;
    std::condition_variable changed;
    bool subscribed = false;
    acecode::SessionClient::EventListener retained;
};

bool read_ws_upgrade(asio::ip::tcp::socket& socket) {
    asio::error_code error;
    socket.non_blocking(true, error);
    if (error) return false;
    std::string response;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline && response.size() < 8192) {
        char bytes[1024];
        const auto count = socket.read_some(asio::buffer(bytes), error);
        if (!error) response.append(bytes, count);
        else if (error != asio::error::would_block && error != asio::error::try_again) break;
        if (response.find("\r\n\r\n") != std::string::npos) {
            socket.non_blocking(false, error);
            return !error && response.find(" 101 ") != std::string::npos;
        }
        std::this_thread::sleep_for(2ms);
    }
    return false;
}

std::string masked_ws_text(const std::string& text) {
    if (text.size() > 65535) throw std::invalid_argument("test frame too large");
    std::string frame(1, static_cast<char>(0x81));
    if (text.size() < 126) frame.push_back(static_cast<char>(0x80 | text.size()));
    else {
        frame.push_back(static_cast<char>(0xfe));
        frame.push_back(static_cast<char>(text.size() >> 8));
        frame.push_back(static_cast<char>(text.size() & 0xff));
    }
    const std::array<char, 4> mask{{1, 2, 3, 4}};
    frame.append(mask.data(), mask.size());
    for (std::size_t i = 0; i < text.size(); ++i) frame.push_back(text[i] ^ mask[i % mask.size()]);
    return frame;
}
} // namespace

// 场景与期望：保留连接回调时销毁服务器，迟到事件不得进入旧 Impl；退订必须等待在途投递。
TEST(WebServerHttp, ConnectedWebSocketCannotDeliverIntoDestroyedImpl) {
    WebServerFixture fx(WebServerFixture::SessionClientFactory{
        [](acecode::SessionRegistry& registry) {
            return std::make_unique<WsSubscriptionProbe>(registry);
        }});
    auto* probe = static_cast<WsSubscriptionProbe*>(fx.client.get());
    acecode::SessionOptions options;
    options.cwd = fx.cwd;
    const auto id = fx.registry->create(options);
    auto entry = fx.registry->acquire(id);
    ASSERT_NE(entry, nullptr);
    asio::io_context io;
    asio::ip::tcp::socket socket(io);
    asio::error_code error;
    socket.connect({asio::ip::make_address("127.0.0.1"), static_cast<unsigned short>(fx.port)}, error);
    ASSERT_FALSE(error) << error.message();
    const std::string upgrade =
        "GET /ws/sessions/" + id + "?token=smoke-token HTTP/1.1\r\n"
        "Host: 127.0.0.1:" + std::to_string(fx.port) + "\r\n"
        "Upgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    asio::write(socket, asio::buffer(upgrade), error);
    ASSERT_FALSE(error);
    ASSERT_TRUE(read_ws_upgrade(socket));
    const auto hello = masked_ws_text(json{{"type", "hello"},
        {"payload", {{"session_id", id}, {"since", 0}}}}.dump());
    asio::write(socket, asio::buffer(hello), error);
    ASSERT_FALSE(error);
    auto listener = probe->wait_for_listener();
    ASSERT_TRUE(listener);

    fx.server->stop();
    fx.server_thread.join();
    fx.server.reset();
    EXPECT_GT(probe->unsubscribed.load(), 0);
    entry->loop->events().emit(acecode::SessionEventKind::Token, {{"text", "late"}});
    // Simulate a callback snapshot obtained just before unsubscribe.
    acecode::SessionEvent event;
    event.kind = acecode::SessionEventKind::Token;
    event.payload = {{"text", "late retained callback"}};
    EXPECT_NO_THROW(listener(event));
    socket.close(error);
}

TEST(SessionDiagnosticsSmoke, AcceptsMeasurementAndRejectsInvalidFields) {
    WebServerFixture fx;
    const auto send = [&](const json& payload) {
        return cpr::Post(cpr::Url{fx.url("/api/diagnostics/session-open")},
                         cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{payload.dump()});
    };
    json payload{{"session_id", "20260101-000000-abcd"}, {"elapsed_ms", 12.5},
                 {"history_requests", 1}, {"history_bytes", 4096}};
    EXPECT_EQ(send(payload).status_code, 204);
    payload["elapsed_ms"] = -1;
    EXPECT_EQ(send(payload).status_code, 400);
    payload["elapsed_ms"] = 1;
    payload["session_id"] = "unexpected\\ncontent";
    EXPECT_EQ(send(payload).status_code, 400);
}

TEST(SessionDiagnosticsSmoke, ReturnsStructuredRegisteredWorkspaceReport) {
    WebServerFixture fx;
    const auto response = cpr::Get(cpr::Url{fx.url("/api/diagnostics/sessions")});
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto report = json::parse(response.text);
    EXPECT_TRUE(report["workspaces"].is_array());
    EXPECT_EQ(report["sample_limit"], 5);
    EXPECT_FALSE(report["cancelled"].get<bool>());
}

TEST(SessionLoadingSmoke, ScopedListExcludesWorkspaceSessions) {
    WebServerFixture fx;
    auto create = [&](const json& body) {
        return cpr::Post(cpr::Url{fx.url("/api/sessions")},
                         cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()});
    };
    auto workspace = create(json::object());
    auto detached = create({{"no_workspace", true}});
    ASSERT_EQ(workspace.status_code, 201);
    ASSERT_EQ(detached.status_code, 201);
    const auto id = json::parse(detached.text).value("session_id", std::string{});
    auto response = cpr::Get(cpr::Url{fx.url("/api/sessions?scope=no-workspace")});
    ASSERT_EQ(response.status_code, 200);
    const auto rows = json::parse(response.text);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0]["id"], id);
    EXPECT_TRUE(rows[0]["no_workspace"].get<bool>());
    const auto legacy = json::parse(cpr::Get(cpr::Url{fx.url("/api/sessions")}).text);
    EXPECT_EQ(legacy.size(), 2u);
}

TEST(SessionLoadingSmoke, ParentQueryReadsTheParentsWorkspaceAndHonorsBound) {
    WebServerFixture fx;
    const auto other = fx.tmp_dir / "other-workspace";
    std::filesystem::create_directories(other);
    fx.workspace_registry->register_new(fx.projects_dir.string(), other.string());
    acecode::SessionOptions options;
    options.cwd = other.string();
    const auto parent = fx.registry->create(options);
    options.parent_session_id = parent;
    std::vector<std::string> children;
    for (int i = 0; i < 3; ++i) {
        const auto child = fx.registry->create(options);
        fx.registry->acquire(child)->sm->ensure_active_session_id();
        children.push_back(child);
    }
    for (const auto& child : children) fx.registry->destroy(child);
    const auto response = cpr::Get(cpr::Url{fx.url("/api/sessions?parent=" + parent + "&limit=2")});
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto rows = json::parse(response.text);
    ASSERT_EQ(rows.size(), 2u);
    for (const auto& row : rows) EXPECT_EQ(row["parent_session_id"], parent);
}

// 场景:工作区里有一条没有任何页面订阅的会话(定时任务、消息通道就是这样跑的)。
// 期望:工作区列表带上它的更新时间,与会话列表一致;没有已加载会话的工作区不带这个字段。
TEST(WebServerHttp, WorkspaceListCarriesTheNewestLoadedSessionTime) {
    WebServerFixture fx;
    const auto idle = fx.tmp_dir / "idle-workspace";
    std::filesystem::create_directories(idle);
    const auto busy_ws = fx.workspace_registry->register_new(fx.projects_dir.string(), fx.cwd);
    const auto idle_ws = fx.workspace_registry->register_new(fx.projects_dir.string(), idle.string());
    acecode::SessionOptions options;
    options.cwd = fx.cwd;
    options.workspace_hash = busy_ws.hash;
    const auto sid = fx.registry->create(options);
    acecode::ChatMessage user;
    user.role = "user";
    user.content = "hello";
    fx.registry->acquire(sid)->sm->on_message(user);
    const auto rows = json::parse(cpr::Get(cpr::Url{fx.url("/api/sessions")}).text);
    ASSERT_EQ(rows.size(), 1u);
    const auto updated_at = rows[0].value("updated_at", std::string{});
    ASSERT_FALSE(updated_at.empty());
    for (const auto& item : json::parse(cpr::Get(cpr::Url{fx.url("/api/workspaces")}).text)) {
        if (item["hash"] == busy_ws.hash) {
            EXPECT_EQ(item.value("active_updated_at", std::string{}), updated_at);
        }
        if (item["hash"] == idle_ws.hash) {
            EXPECT_FALSE(item.contains("active_updated_at"));
        }
    }
}

// 场景:页面对同一个工作区重复订阅状态。
// 期望:只推一次快照;快照里的会话带上与会话列表相同的 updated_at,折叠的工作区
// (没有加载会话行)靠它按「最近更新」排序。
TEST(SessionLoadingSmoke, DuplicateStatusSubscriptionsEmitOneSnapshot) {
    WebServerFixture fx;
    acecode::SessionOptions options;
    options.cwd = fx.cwd;
    const auto sid = fx.registry->create(options);
    acecode::ChatMessage user;
    user.role = "user";
    user.content = "hello";
    fx.registry->acquire(sid)->sm->on_message(user);
    const auto rows = json::parse(cpr::Get(cpr::Url{fx.url("/api/sessions")}).text);
    ASSERT_EQ(rows.size(), 1u);
    const auto updated_at = rows[0].value("updated_at", std::string{});
    ASSERT_FALSE(updated_at.empty());
    asio::io_context io;
    asio::ip::tcp::socket socket(io);
    asio::error_code error;
    socket.connect({asio::ip::make_address("127.0.0.1"), static_cast<unsigned short>(fx.port)}, error);
    ASSERT_FALSE(error);
    const std::string upgrade =
        "GET /ws/sessions/_multiplex?token=smoke-token HTTP/1.1\r\n"
        "Host: 127.0.0.1:" + std::to_string(fx.port) + "\r\n"
        "Upgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    asio::write(socket, asio::buffer(upgrade), error);
    ASSERT_FALSE(error);
    ASSERT_TRUE(read_ws_upgrade(socket));
    const auto subscribe = masked_ws_text(json{{"type", "status_subscribe"},
        {"payload", {{"workspace_hash", acecode::compute_cwd_hash(fx.cwd)}}}}.dump());
    const auto frames = subscribe + subscribe + subscribe + masked_ws_text(json{
        {"type", "status_unsubscribe"},
        {"payload", {{"workspace_hash", acecode::compute_cwd_hash(fx.cwd)}}},
    }.dump());
    asio::write(socket, asio::buffer(frames), error);
    ASSERT_FALSE(error);
    socket.non_blocking(true, error);
    std::string received;
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline && received.find("status_unsubscribe_ack") == std::string::npos) {
        char buffer[4096];
        const auto size = socket.read_some(asio::buffer(buffer), error);
        if (!error) received.append(buffer, size);
        else if (error != asio::error::would_block && error != asio::error::try_again) break;
        std::this_thread::sleep_for(2ms);
    }
    EXPECT_NE(received.find("status_unsubscribe_ack"), std::string::npos);
    const std::string marker = "session_status_snapshot";
    const auto first = received.find(marker);
    ASSERT_NE(first, std::string::npos);
    EXPECT_EQ(received.find(marker, first + marker.size()), std::string::npos);
    EXPECT_NE(received.find("\"session_id\":\"" + sid + "\""), std::string::npos) << received;
    EXPECT_NE(received.find("\"updated_at\":\"" + updated_at + "\""), std::string::npos) << received;
    socket.close(error);
}

TEST(SessionHistorySmoke, PagesLegacyIncrementalInvalidAndStaleCursors) {
    WebServerFixture fx;
    acecode::SessionOptions options; options.cwd = fx.cwd;
    const auto sid = fx.registry->create(options);
    auto entry = fx.registry->acquire(sid);
    for (int i = 0; i < 9; ++i) {
        acecode::ChatMessage user; user.role = "user"; user.content = "request " + std::to_string(i);
        user.uuid = "u-" + std::to_string(i);
        entry->sm->on_message(user);
        entry->sm->begin_user_turn_checkpoint(user.uuid);
        acecode::ChatMessage answer; answer.role = "assistant"; answer.content = "answer";
        entry->sm->on_message(answer);
    }
    const auto base = "/api/sessions/" + sid + "/messages";
    auto get = [&](const std::string& query) { return cpr::Get(cpr::Url{fx.url(base + query)}); };
    auto response = get("?limit=3");
    ASSERT_EQ(response.status_code, 200) << response.text;
    auto tail = json::parse(response.text);
    EXPECT_TRUE(tail["has_more"].get<bool>());
    EXPECT_EQ(tail["messages"].size(), 4u);
    EXPECT_EQ(tail["messages"][0]["role"], "user");
    EXPECT_TRUE(tail.contains("busy"));
    EXPECT_TRUE(tail["messages"][0]["message_position"].is_string());
    std::size_t count = tail["messages"].size();
    auto page = tail;
    for (int i = 0; i < 10 && page["has_more"].get<bool>(); ++i) {
        response = get("?limit=3&before=" + page["before"].get<std::string>());
        ASSERT_EQ(response.status_code, 200);
        page = json::parse(response.text);
        count += page["messages"].size();
    }
    EXPECT_EQ(count, 18u);
    EXPECT_FALSE(page["has_more"].get<bool>());
    EXPECT_EQ(json::parse(get("?since=0").text)["messages"].size(), 18u);
    EXPECT_TRUE(json::parse(get("?after=" + tail["after"].get<std::string>()).text)["messages"].empty());
    acecode::ChatMessage newest; newest.role = "user"; newest.content = "new";
    entry->sm->on_message(newest);
    EXPECT_EQ(json::parse(get("?after=" + tail["after"].get<std::string>()).text)["messages"].size(), 1u);
    for (const auto* invalid : {"?limit=0", "?limit=-1", "?limit=abc", "?before=bad", "?after=bad",
                                "?limit=2&since=1", "?from_position=x"}) {
        EXPECT_EQ(get(invalid).status_code, 400) << invalid;
    }
    EXPECT_EQ(get("?limit=999999999999999999999999").status_code, 200);
    // Old links count JSONL messages, including hidden checkpoint records.
    const auto ordinal_page = json::parse(get("?limit=3&from_ordinal=6&before=" + tail["before"].get<std::string>()).text);
    ASSERT_FALSE(ordinal_page["messages"].empty());
    EXPECT_EQ(ordinal_page["messages"][0]["content"], "request 2");
    const auto position = ordinal_page["messages"][0]["message_position"].get<std::string>();
    const auto positioned = json::parse(get("?from_position=" + position + "&before=" + tail["before"].get<std::string>()).text);
    EXPECT_EQ(positioned["messages"], ordinal_page["messages"]);
    const auto path = acecode::SessionStorage::session_path(entry->sm->current_project_dir(), sid);
    acecode::SessionStorage::write_messages(path, entry->sm->load_active_messages());
    response = get("?before=" + tail["before"].get<std::string>());
    ASSERT_EQ(response.status_code, 409) << response.text;
    EXPECT_NE(response.text.find("HISTORY_CURSOR_STALE"), std::string::npos);
}

// ---------------------------------------------------------------------------
// 记忆(openspec unify-memory-system 6.3 / 7.2)

// 场景:个性化页读取并修改记忆设置;摘要模型填了不存在的名字;类型不对。
// 期望:默认使用记忆开、记忆摘要关、每作用域预算 8 KiB;PUT 写回 config.json 并立即
// 更新本进程的记忆服务;未知模型与错误类型返回 400。
TEST(WebServerHttp, MemorySettingsRoundTripThroughConfig) {
    WebServerFixture fx;
    auto get = cpr::Get(cpr::Url{fx.url("/api/config/memory")});
    ASSERT_EQ(get.status_code, 200) << get.text;
    auto body = json::parse(get.text);
    EXPECT_TRUE(body["enabled"].get<bool>());
    EXPECT_FALSE(body["summary"]["enabled"].get<bool>());
    EXPECT_EQ(body["summary"]["model_name"], "");
    EXPECT_EQ(body["max_index_bytes"].get<int>(), 8192);
    EXPECT_TRUE(body["summary_available"].get<bool>());

    auto put = cpr::Put(cpr::Url{fx.url("/api/config/memory")},
                        cpr::Header{{"Content-Type", "application/json"}},
                        cpr::Body{R"({"summary":{"enabled":true,"model_name":"fixture-copilot"}})"});
    ASSERT_EQ(put.status_code, 200) << put.text;
    auto updated = json::parse(put.text);
    EXPECT_TRUE(updated["summary"]["enabled"].get<bool>());
    EXPECT_EQ(updated["summary"]["model_name"], "fixture-copilot");
    EXPECT_TRUE(fx.memory_runtime->service()->config().summary.enabled);
    std::ifstream saved(fx.tmp_dir / "config.json");
    const std::string saved_text((std::istreambuf_iterator<char>(saved)), std::istreambuf_iterator<char>());
    EXPECT_NE(saved_text.find("\"model_name\""), std::string::npos) << saved_text;

    auto unknown = cpr::Put(cpr::Url{fx.url("/api/config/memory")},
                            cpr::Header{{"Content-Type", "application/json"}},
                            cpr::Body{R"({"summary":{"model_name":"no-such-model"}})"});
    EXPECT_EQ(unknown.status_code, 400) << unknown.text;
    auto wrong_type = cpr::Put(cpr::Url{fx.url("/api/config/memory")},
                               cpr::Header{{"Content-Type", "application/json"}},
                               cpr::Body{R"({"enabled":"yes"})"});
    EXPECT_EQ(wrong_type.status_code, 400) << wrong_type.text;
}

// 场景:个性化页按「全局 / 当前工作区」浏览、查看、编辑、删除条目,并重置工作区。
// 期望:列表带两个作用域与状态;编辑保存时脱敏、刷新 updated_at、改为手写来源;删除记
// 墓碑;重置只清当前工作区;未登记的工作区 hash 返回 404。
TEST(WebServerHttp, MemoryEntryRoutesListEditDeleteAndReset) {
    WebServerFixture fx;
    auto& memory = *fx.memory_runtime->service();
    const std::string hash = acecode::compute_cwd_hash(fx.cwd);
    const std::string project_dir = acecode::SessionStorage::get_project_dir(fx.cwd);
    std::string err;
    ASSERT_TRUE(memory.global().upsert("prefs", acecode::MemoryType::User, "prefers pnpm", "use pnpm\n",
                                       acecode::MemoryWriteMode::Upsert, err)) << err;
    ASSERT_TRUE(memory.workspace(project_dir)->upsert("layout", acecode::MemoryType::Project,
                                                      "src layering", "six groups\n",
                                                      acecode::MemoryWriteMode::Upsert, err)) << err;

    auto list = cpr::Get(cpr::Url{fx.url("/api/memory?workspace=" + hash)});
    ASSERT_EQ(list.status_code, 200) << list.text;
    auto overview = json::parse(list.text);
    EXPECT_EQ(overview["scopes"]["global"]["entries"][0]["name"], "prefs");
    EXPECT_TRUE(overview["scopes"]["workspace"]["available"].get<bool>());
    EXPECT_EQ(overview["scopes"]["workspace"]["entries"][0]["name"], "layout");
    EXPECT_FALSE(overview["status"]["summary_enabled"].get<bool>());
    EXPECT_FALSE(json::parse(cpr::Get(cpr::Url{fx.url("/api/memory")}).text)
                     ["scopes"]["workspace"]["available"].get<bool>());
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/memory?workspace=ffffffffffffffff")}).status_code, 404);

    auto one = cpr::Get(cpr::Url{fx.url("/api/memory/workspace/layout?workspace=" + hash)});
    ASSERT_EQ(one.status_code, 200) << one.text;
    EXPECT_EQ(json::parse(one.text)["body"], "six groups\n");

    auto edit = cpr::Put(cpr::Url{fx.url("/api/memory/workspace/layout?workspace=" + hash)},
                         cpr::Header{{"Content-Type", "application/json"}},
                         cpr::Body{R"({"description":"src layering v2","body":"login password=hunter2\n"})"});
    ASSERT_EQ(edit.status_code, 200) << edit.text;
    auto edited = json::parse(edit.text);
    EXPECT_EQ(edited["redactions"].get<int>(), 1);
    EXPECT_EQ(edited["body"], "login password=[REDACTED]\n");
    EXPECT_EQ(edited["source"], "manual");
    EXPECT_FALSE(edited["updated_at"].get<std::string>().empty());

    auto removed = cpr::Delete(cpr::Url{fx.url("/api/memory/global/prefs?workspace=" + hash)});
    ASSERT_EQ(removed.status_code, 200) << removed.text;
    EXPECT_TRUE(memory.state().is_tombstoned("global", "prefs", "", acecode::memory_now_ms()));
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/memory/global/prefs")}).status_code, 404);

    ASSERT_TRUE(memory.global().upsert("keep", acecode::MemoryType::User, "keep me", "k\n",
                                       acecode::MemoryWriteMode::Upsert, err)) << err;
    auto reset = cpr::Post(cpr::Url{fx.url("/api/memory/reset")},
                           cpr::Header{{"Content-Type", "application/json"}},
                           cpr::Body{json{{"scope", "workspace"}, {"workspace", hash}}.dump()});
    ASSERT_EQ(reset.status_code, 200) << reset.text;
    auto after = json::parse(cpr::Get(cpr::Url{fx.url("/api/memory?workspace=" + hash)}).text);
    EXPECT_TRUE(after["scopes"]["workspace"]["entries"].empty());
    EXPECT_EQ(after["scopes"]["global"]["entries"].size(), 1u);
}

// 场景:网页对话里执行 /memory list,与 TUI 对同一会话执行同一命令。
// 期望:daemon 内置命令放行 /memory,经会话 system message 发出的文本与共享实现
// dispatch_memory_command 的输出逐字相同(TUI 用的就是这份文本)。
TEST(WebServerHttp, MemoryBuiltinCommandMatchesSharedText) {
    WebServerFixture fx;
    std::string err;
    ASSERT_TRUE(fx.memory_runtime->service()->global().upsert(
        "prefs", acecode::MemoryType::User, "prefers pnpm", "use pnpm\n",
        acecode::MemoryWriteMode::Upsert, err)) << err;
    auto post = cpr::Post(cpr::Url{fx.url("/api/sessions")},
                          cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({})"});
    ASSERT_EQ(post.status_code, 201) << post.text;
    const auto sid = json::parse(post.text)["session_id"].get<std::string>();
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry && entry->loop);

    std::mutex mu;
    std::condition_variable cv;
    std::string seen;
    const auto sub = entry->loop->events().subscribe([&](const acecode::SessionEvent& event) {
        if (event.kind != acecode::SessionEventKind::Message) return;
        if (event.payload.value("role", "") != "system") return;
        std::lock_guard<std::mutex> lock(mu);
        seen = event.payload.value("content", "");
        cv.notify_all();
    });
    auto r = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/commands")},
                       cpr::Header{{"Content-Type", "application/json"}},
                       cpr::Body{R"({"command":"/memory list"})"});
    EXPECT_LT(r.status_code, 300) << r.text;
    {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait_for(lock, 3s, [&] { return !seen.empty(); });
    }
    entry->loop->events().unsubscribe(sub);

    acecode::MemoryCommandContext ctx;
    ctx.runtime = fx.memory_runtime.get();
    ctx.session = entry->sm.get();
    EXPECT_EQ(seen, acecode::dispatch_memory_command("list", ctx).text);
    EXPECT_NE(seen.find("[user] prefs"), std::string::npos) << seen;
}

TEST(SpeechRecognitionSmoke, ConfigAvailabilityAndRealHttpForwarding) {
    crow::SimpleApp upstream;
    std::atomic<int> calls{0};
    CROW_ROUTE(upstream, "/api/transcriptions").methods(crow::HTTPMethod::Post)
    ([&calls](const crow::request& req) {
        ++calls;
        EXPECT_NE(req.body.find("name=\"audio\""), std::string::npos);
        EXPECT_NE(req.body.find("RIFF"), std::string::npos);
        EXPECT_EQ(req.get_header_value("Authorization"), "Bearer fixture-speech-key");
        return crow::response(200, R"({"status":"ok","text":"fixture speech"})");
    });
    acecode::test::CrowTestServer service(upstream);
    WebServerFixture fx;
    auto initial = cpr::Get(cpr::Url{fx.url("/api/speech-recognition")});
    ASSERT_EQ(initial.status_code, 200);
    EXPECT_FALSE(json::parse(initial.text)["enabled"].get<bool>());
    const auto send = [&](const std::string& audio) {
        return cpr::Post(cpr::Url{fx.url("/api/speech-recognition/transcriptions/fixture-request")},
            cpr::Header{{"Content-Type", "audio/wav"}}, cpr::Body{audio});
    };
    EXPECT_EQ(send(acecode::speech::silent_wav()).status_code, 409);
    const auto saved = cpr::Put(cpr::Url{fx.url("/api/config/speech-recognition")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"enabled", true}, {"protocol", "sensevoice"},
            {"base_url", service.http_base()}, {"api_key", "fixture-speech-key"}}.dump()});
    ASSERT_EQ(saved.status_code, 200) << saved.text;
    EXPECT_TRUE(json::parse(saved.text)["configured"].get<bool>());
    const auto public_state = cpr::Get(cpr::Url{fx.url("/api/speech-recognition")});
    EXPECT_EQ(public_state.text.find("fixture-speech-key"), std::string::npos);
    EXPECT_FALSE(json::parse(public_state.text).contains("api_key"));
    EXPECT_EQ(send("invalid audio").status_code, 422);
    EXPECT_EQ(calls.load(), 0);
    const auto result = send(acecode::speech::silent_wav());
    ASSERT_EQ(result.status_code, 200) << result.text;
    EXPECT_EQ(json::parse(result.text)["text"], "fixture speech");
    EXPECT_EQ(calls.load(), 1);
    EXPECT_EQ(cpr::Delete(cpr::Url{fx.url("/api/speech-recognition/transcriptions/fixture-request")}).status_code, 200);
    const auto disabled = cpr::Put(cpr::Url{fx.url("/api/config/speech-recognition")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"enabled":false})"});
    ASSERT_EQ(disabled.status_code, 200);
    EXPECT_EQ(json::parse(disabled.text)["api_key"], "fixture-speech-key");
    EXPECT_EQ(send(acecode::speech::silent_wav()).status_code, 409);
}

// 场景:页面认为回合还在跑、却很久没收到事件,前端卡住检测调用运行状态探针核对。
// 期望:已加载的会话返回 active/busy、当前事件 seq 与分发器实例号,seq 随 emit 增长;
// 内存里没有的会话返回 active=false、busy=false 且不带游标(前端按「服务端已空闲」对账)。
TEST(TranscriptLiveSyncSmoke, RuntimeProbeReportsBusyAndEventCursor) {
    WebServerFixture fx;
    acecode::SessionOptions options;
    options.cwd = fx.cwd;
    const auto id = fx.registry->create(options);
    auto entry = fx.registry->acquire(id);
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(entry->loop, nullptr);
    auto& events = entry->loop->events();
    events.emit(acecode::SessionEventKind::Token, {{"text", "a"}});

    auto response = cpr::Get(cpr::Url{fx.url("/api/sessions/" + id + "/runtime")});
    ASSERT_EQ(response.status_code, 200) << response.text;
    auto body = json::parse(response.text);
    EXPECT_TRUE(body["active"].get<bool>());
    EXPECT_FALSE(body["busy"].get<bool>());
    EXPECT_EQ(body["event_seq"].get<std::uint64_t>(), events.current_seq());
    EXPECT_EQ(body["event_epoch"], events.instance_id());

    events.emit(acecode::SessionEventKind::Token, {{"text", "b"}});
    body = json::parse(cpr::Get(cpr::Url{fx.url("/api/sessions/" + id + "/runtime")}).text);
    EXPECT_EQ(body["event_seq"].get<std::uint64_t>(), events.current_seq());

    const auto missing = json::parse(
        cpr::Get(cpr::Url{fx.url("/api/sessions/20200101-000000-none/runtime")}).text);
    EXPECT_FALSE(missing["active"].get<bool>());
    EXPECT_FALSE(missing["busy"].get<bool>());
    EXPECT_FALSE(missing.contains("event_seq"));
}

// 场景:WS 订阅一个已加载的会话(重连时同样走这条)。
// 期望:subscribe_ack 的 payload 带 event_seq 与 event_epoch,前端据此发现自己保存的
// seq 属于已不存在的分发器实例(daemon 重启后 seq 从 1 重新数)。
TEST(TranscriptLiveSyncSmoke, SubscribeAckCarriesEventCursor) {
    WebServerFixture fx;
    acecode::SessionOptions options;
    options.cwd = fx.cwd;
    const auto id = fx.registry->create(options);
    auto entry = fx.registry->acquire(id);
    ASSERT_NE(entry, nullptr);
    entry->loop->events().emit(acecode::SessionEventKind::Token, {{"text", "a"}});
    const auto epoch = entry->loop->events().instance_id();

    asio::io_context io;
    asio::ip::tcp::socket socket(io);
    asio::error_code error;
    socket.connect({asio::ip::make_address("127.0.0.1"), static_cast<unsigned short>(fx.port)}, error);
    ASSERT_FALSE(error) << error.message();
    const std::string upgrade =
        "GET /ws/sessions/_multiplex?token=smoke-token HTTP/1.1\r\n"
        "Host: 127.0.0.1:" + std::to_string(fx.port) + "\r\n"
        "Upgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    asio::write(socket, asio::buffer(upgrade), error);
    ASSERT_FALSE(error);
    ASSERT_TRUE(read_ws_upgrade(socket));
    const auto subscribe = masked_ws_text(json{{"type", "subscribe"},
        {"payload", {{"session_id", id}, {"since", 0}}}}.dump());
    asio::write(socket, asio::buffer(subscribe), error);
    ASSERT_FALSE(error);
    socket.non_blocking(true, error);
    std::string received;
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline && received.find("subscribe_ack") == std::string::npos) {
        char buffer[4096];
        const auto size = socket.read_some(asio::buffer(buffer), error);
        if (!error) received.append(buffer, size);
        else if (error != asio::error::would_block && error != asio::error::try_again) break;
        std::this_thread::sleep_for(2ms);
    }
    ASSERT_NE(received.find("subscribe_ack"), std::string::npos) << received;
    EXPECT_NE(received.find("\"event_epoch\":\"" + epoch + "\""), std::string::npos) << received;
    EXPECT_NE(received.find("\"event_seq\":1"), std::string::npos) << received;
    socket.close(error);
}

// 场景:前端上报卡住现场 / 心跳超时。期望:白名单内的上报 204;未知 kind 或带换行的
// 会话 id 400,不会被写进日志。
TEST(SessionDiagnosticsSmoke, TranscriptStallReportAcceptsAllowlistAndRejectsInjection) {
    WebServerFixture fx;
    const auto send = [&](const json& payload) {
        return cpr::Post(cpr::Url{fx.url("/api/diagnostics/transcript-stall")},
                         cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{payload.dump()});
    };
    json payload{{"kind", "stall_probe"}, {"session_id", "20260101-000000-abcd"},
                 {"reason", "server_idle"}, {"action", "resync"}, {"ms_since_event", 21000},
                 {"server_busy", false}};
    EXPECT_EQ(send(payload).status_code, 204);
    EXPECT_EQ(send(json{{"kind", "heartbeat_timeout"}}).status_code, 204);
    payload["kind"] = "bogus";
    EXPECT_EQ(send(payload).status_code, 400);
    payload["kind"] = "stall_probe";
    payload["session_id"] = "abc\n[ERROR] forged";
    EXPECT_EQ(send(payload).status_code, 400);
}

TEST(WebServerHttp, InviteLinksEnforceReadOnlyQuestionsAndImmediateRevocation) {
    // 场景：只读与可交互分别连接同一会话，只读不调用模型，撤销立即关闭访客。
    auto provider = std::make_shared<acecode_test::StubLlmProvider>();
    provider->push_text("shared answer\n");
    WebServerFixture fx(WebServerFixture::SideQuestionProviderTag{}, provider);
    auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto sid = json::parse(created.text).at("session_id").get<std::string>();
    auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    const auto original_count = entry->sm->load_active_messages().size();
    const auto create_share = [&](const std::string& mode) {
        return cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/shares")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{json{{"mode", mode}}.dump()});
    };
    const auto read_only = create_share("read_only");
    ASSERT_EQ(read_only.status_code, 201) << read_only.text;
    const auto read_body = json::parse(read_only.text);
    const auto invite = acecode::share::decode_invite_link(read_body.at("link").get<std::string>(), 0);
    ASSERT_TRUE(invite);
    acecode::network::WebSocketConnectOptions options;
    options.url = "ws://127.0.0.1:" + std::to_string(fx.port) + "/ws/share/v1";
    options.use_proxy = false;
    options.connect_timeout = 1s;
    options.headers.emplace_back("X-ACECode-Share", invite.value.credential);
    acecode::network::WebSocketClient guest;
    std::string error;
    ASSERT_TRUE(guest.connect(options, &error)) << error;
    const auto receive = [&](acecode::network::WebSocketClient& socket) {
        acecode::network::WebSocketMessage message;
        const auto result = socket.receive(message, 2s, &error);
        if (result != acecode::network::WebSocketRecv::Message) return json::object();
        return json::parse(message.data);
    };
    EXPECT_EQ(receive(guest).value("type", ""), "hello");
    ASSERT_TRUE(guest.send_text(R"({"type":"ping"})", 1s, &error));
    EXPECT_EQ(receive(guest).value("type", ""), "pong");
    ASSERT_TRUE(guest.send_text(R"({"type":"approve","session_id":"another"})", 1s, &error));
    EXPECT_EQ(receive(guest).value("error", ""), "unsupported_message");
    ASSERT_TRUE(guest.send_text(R"({"type":"subscribe"})", 1s, &error));
    EXPECT_EQ(receive(guest).value("type", ""), "changed");
    ASSERT_TRUE(guest.send_text(R"({"type":"unsubscribe"})", 1s, &error));
    ASSERT_TRUE(guest.send_text(R"({"type":"ask_start","question":"why?"})", 1s, &error));
    EXPECT_EQ(receive(guest).value("error", ""), "read_only");
    const auto interactive = create_share("interactive");
    ASSERT_EQ(interactive.status_code, 201) << interactive.text;
    const auto other = acecode::share::decode_invite_link(json::parse(interactive.text).at("link").get<std::string>(), 0);
    ASSERT_TRUE(other);
    options.headers[0].second = other.value.credential;
    acecode::network::WebSocketClient asking;
    ASSERT_TRUE(asking.connect(options, &error)) << error;
    EXPECT_EQ(receive(asking).value("type", ""), "hello");
    ASSERT_TRUE(asking.send_text(R"({"type":"ask_start","question":"why?"})", 1s, &error));
    json answer;
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        answer = receive(asking);
        if (answer.value("type", "") == "ask_done" || answer.value("type", "") == "error") break;
    }
    EXPECT_EQ(answer.value("type", ""), "ask_done") << answer.dump();
    EXPECT_NE(answer.value("answer", "").find("shared answer"), std::string::npos);
    EXPECT_EQ(entry->sm->load_active_messages().size(), original_count);
    const auto revoked = cpr::Delete(cpr::Url{fx.url("/api/shares/" + read_body.at("id").get<std::string>())});
    EXPECT_EQ(revoked.status_code, 200);
    acecode::network::WebSocketMessage closed;
    EXPECT_EQ(guest.receive(closed, 1s, &error), acecode::network::WebSocketRecv::Closed);
    const auto denied = cpr::Post(cpr::Url{fx.url("/api/share/v1/hello")},
        cpr::Header{{"X-ACECode-Share", invite.value.credential}}, cpr::Body{"{}"});
    EXPECT_EQ(denied.status_code, 401);
    EXPECT_EQ(json::parse(denied.text).at("error"), "revoked");
}

// 场景：访客在同一条连接上连着提问，中间一次模型报错，另一次问题只有空白。
// 期望：这两次各自返回 question_failed，之后的提问照常得到回答；带给模型的追问历史里
// 只有答成的问答。回归：以前不管成败都把问答记进历史，空答案让历史校验从此每次都不
// 通过，访客问什么都是 question_failed，重新连接才恢复。
TEST(WebServerHttp, GuestQuestionsKeepWorkingAfterOneFails) {
    auto provider = std::make_shared<acecode_test::StubLlmProvider>();
    provider->push_text("first answer\n");
    acecode::ProviderErrorInfo failure;
    failure.kind = acecode::ProviderErrorKind::Http;
    failure.status_code = 400;
    failure.display_message = "upstream rejected";
    provider->push_error(failure);
    provider->push_text("third answer\n");
    provider->push_text("last answer\n");
    WebServerFixture fx(WebServerFixture::SideQuestionProviderTag{}, provider);
    const auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(created.status_code, 201) << created.text;
    const auto sid = json::parse(created.text).at("session_id").get<std::string>();
    const auto shared = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/shares")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"mode":"interactive"})"});
    ASSERT_EQ(shared.status_code, 201) << shared.text;
    const auto invite = acecode::share::decode_invite_link(json::parse(shared.text).at("link").get<std::string>(), 0);
    ASSERT_TRUE(invite);
    acecode::network::WebSocketConnectOptions options;
    options.url = "ws://127.0.0.1:" + std::to_string(fx.port) + "/ws/share/v1";
    options.use_proxy = false;
    options.connect_timeout = 1s;
    options.headers.emplace_back("X-ACECode-Share", invite.value.credential);
    acecode::network::WebSocketClient guest;
    std::string error;
    ASSERT_TRUE(guest.connect(options, &error)) << error;
    const auto ask = [&](const std::string& question) {
        EXPECT_TRUE(guest.send_text(json{{"type", "ask_start"}, {"question", question}}.dump(), 1s, &error)) << error;
        json frame;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < deadline) {
            acecode::network::WebSocketMessage message;
            if (guest.receive(message, 2s, &error) != acecode::network::WebSocketRecv::Message) break;
            frame = json::parse(message.data);
            const auto type = frame.value("type", "");
            if (type == "ask_done" || type == "error") break;
        }
        return frame;
    };
    EXPECT_NE(ask("first?").value("answer", "").find("first answer"), std::string::npos);
    EXPECT_EQ(ask("second?").value("error", ""), "question_failed");
    EXPECT_EQ(ask("   ").value("error", ""), "question_failed");
    const auto third = ask("third?");
    EXPECT_EQ(third.value("error", "?"), "") << third.dump();
    EXPECT_NE(third.value("answer", "").find("third answer"), std::string::npos) << third.dump();
    const auto last = ask("last?");
    EXPECT_NE(last.value("answer", "").find("last answer"), std::string::npos) << last.dump();
    ASSERT_EQ(provider->turn_count(), 4);
    std::vector<std::string> followups;
    for (const auto& message : provider->messages_for_turn(3))
        if (message.role == "user" || message.role == "assistant") followups.push_back(message.content);
    ASSERT_GE(followups.size(), 5u);
    followups.erase(followups.begin(), followups.end() - 5);
    EXPECT_EQ(followups[0], "first?");
    EXPECT_NE(followups[1].find("first answer"), std::string::npos);
    EXPECT_EQ(followups[2], "third?");
    EXPECT_NE(followups[3].find("third answer"), std::string::npos);
    EXPECT_EQ(followups[4], "last?");
}

TEST(WebServerHttp, ShareOnlyListenerRejectsDaemonTokenAndGuestCredentialsOnOwnerRoutes) {
    // 场景：只开启分享的转发入口不接受完整 token，也不把分享码升级成管理权限。
    WebServerFixture fx;
    acecode::web::RemoteWebTcpProxy proxy;
    std::string error;
    ASSERT_TRUE(proxy.start(0, fx.port, &error)) << error;
    acecode::JoiningThread worker([&proxy] { proxy.run(); });
    acecode::ScopeExit stop([&proxy] { proxy.stop(); });
    const std::string base = "http://127.0.0.1:" + std::to_string(proxy.port());
    for (const auto* path : {"/api/sessions", "/api/models", "/api/shares", "/api/peers", "/api/config/remote-web"}) {
        EXPECT_EQ(cpr::Get(cpr::Url{base + path}, cpr::Header{{"X-ACECode-Token", "smoke-token"}}, cpr::Timeout{2000}).status_code, 401) << path;
        EXPECT_EQ(cpr::Get(cpr::Url{base + path}, cpr::Header{{"X-ACECode-Share", "0123456789abcdef.0123456789abcdefghijklmnopqrstuv"}}, cpr::Timeout{2000}).status_code, 401) << path;
    }
}

TEST(WebServerHttp, GuestCodeCannotAuthorizeAnyDocumentedOwnerRoute) {
    // 场景：远程 Web 开启时，用真实有效分享码逐个请求文档中的管理接口。
    // 全部必须在业务处理前返回 401，配置文件内容不得改变。
    WebServerFixture fx;
    const auto created = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(created.status_code, 201);
    const auto sid = json::parse(created.text).at("session_id").get<std::string>();
    const auto shared = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/shares")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"mode":"read_only"})"});
    ASSERT_EQ(shared.status_code, 201) << shared.text;
    const auto invite = acecode::share::decode_invite_link(json::parse(shared.text).at("link").get<std::string>(), 0);
    ASSERT_TRUE(invite);
    { std::lock_guard<std::shared_mutex> lock(fx.app_config_mu); fx.cfg.web.remote_enabled = true; }
    acecode::web::RemoteWebTcpProxy proxy;
    std::string error;
    ASSERT_TRUE(proxy.start(0, fx.port, &error)) << error;
    acecode::JoiningThread worker([&proxy] { proxy.run(); });
    acecode::ScopeExit stop([&proxy] { proxy.stop(); });
    const auto read_config = [&fx] {
        std::ifstream stream(fx.tmp_dir / "config.json");
        return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    };
    const auto original_config = read_config();
    std::ifstream input(std::filesystem::path(__FILE__).parent_path().parent_path() / "fixtures/share_protected_routes.json");
    const auto routes = json::parse(input);
    EXPECT_GT(routes.size(), 200u);
    for (const auto& route : routes) {
        const auto method = route.at("method").get<std::string>();
        const auto path = route.at("path").get<std::string>();
        cpr::Session request;
        request.SetUrl(cpr::Url{"http://127.0.0.1:" + std::to_string(proxy.port()) + path});
        request.SetHeader(cpr::Header{{"X-ACECode-Token", invite.value.credential}, {"X-ACECode-Share", invite.value.credential}, {"Content-Type", "application/json"}});
        request.SetTimeout(cpr::Timeout{2000}); request.SetBody(cpr::Body{"{}"});
        const auto response = method == "GET" ? request.Get() : method == "POST" ? request.Post()
            : method == "PUT" ? request.Put() : method == "PATCH" ? request.Patch() : request.Delete();
        EXPECT_EQ(response.status_code, 401) << method << " " << path;
    }
    EXPECT_EQ(read_config(), original_config);
}

TEST(WebServerHttp, ShareHistoryPaginationAndAttachmentMembershipAreEnforced) {
    // 场景：分页不重复消息；已上传未发送图片、非图片和其它会话都不能读。
    WebServerFixture fx;
    const auto audit_path = fx.logs_dir / "guest-audit.log";
    acecode::Logger::instance().init(audit_path.string());
    acecode::Logger::instance().set_level(acecode::LogLevel::Info);
    acecode::ScopeExit reset_audit([] { acecode::Logger::instance().init(""); acecode::Logger::instance().set_level(acecode::LogLevel::Dbg); });
    const auto create = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(create.status_code, 201);
    const auto sid = json::parse(create.text).at("session_id").get<std::string>();
    const auto entry = fx.registry->acquire(sid);
    ASSERT_TRUE(entry);
    for (int i = 0; i < 5; ++i) {
        acecode::ChatMessage message;
        message.role = "user"; message.content = "page " + std::to_string(i);
        entry->sm->on_message(message);
    }
    const auto shared = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/shares")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"mode":"read_only"})"});
    ASSERT_EQ(shared.status_code, 201) << shared.text;
    const auto invite = acecode::share::decode_invite_link(json::parse(shared.text).at("link").get<std::string>(), 0);
    ASSERT_TRUE(invite);
    const cpr::Header guest{{"X-ACECode-Share", invite.value.credential}};
    const auto first = cpr::Get(cpr::Url{fx.url("/api/share/v1/messages")}, guest, cpr::Parameters{{"limit", "2"}});
    ASSERT_EQ(first.status_code, 200) << first.text;
    const auto page = json::parse(first.text);
    ASSERT_EQ(page.at("messages").size(), 2u);
    EXPECT_TRUE(page.at("has_older"));
    const auto next = cpr::Get(cpr::Url{fx.url("/api/share/v1/messages")}, guest,
        cpr::Parameters{{"limit", "2"}, {"before", page.at("before").get<std::string>()}});
    ASSERT_EQ(next.status_code, 200) << next.text;
    const auto older = json::parse(next.text);
    ASSERT_EQ(older.at("messages").size(), 2u);
    EXPECT_NE(older.at("messages").back().at("content"), page.at("messages").front().at("content"));
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/share/v1/messages?session_id=another")}, guest).status_code, 401);
    EXPECT_EQ(cpr::Get(cpr::Url{fx.url("/api/share/v1/messages?before=invalid")}, guest).status_code, 400);
    const auto upload = [&](const char* name, const char* mime) {
        const auto response = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/attachments")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"name", name}, {"mime_type", mime}, {"data_base64", "YWJj"}}.dump()});
        EXPECT_EQ(response.status_code, 201) << response.text;
        return json::parse(response.text).at("attachment");
    };
    const auto picture = upload("image.png", "image/png");
    const auto document = upload("private.txt", "text/plain");
    const auto blob = [&](const json& attachment) { return cpr::Get(cpr::Url{fx.url(
        "/api/share/v1/attachments/" + attachment.at("id").get<std::string>() + "/blob")}, guest); };
    EXPECT_EQ(blob(picture).status_code, 404);
    acecode::ChatMessage message;
    message.role = "user"; message.content = "visible picture";
    message.content_parts = json::array({{{"type", "image"}, {"attachment", picture}}, {{"type", "file"}, {"attachment", document}}});
    entry->sm->on_message(message);
    EXPECT_EQ(blob(picture).status_code, 200);
    EXPECT_EQ(blob(document).status_code, 404);
    std::ifstream audit_stream(audit_path);
    const std::string audit{std::istreambuf_iterator<char>(audit_stream), std::istreambuf_iterator<char>()};
    EXPECT_NE(audit.find("source="), std::string::npos);
    EXPECT_NE(audit.find("result=allowed"), std::string::npos);
    EXPECT_NE(audit.find("result=wrong_session"), std::string::npos);
    EXPECT_EQ(audit.find(invite.value.credential), std::string::npos);
    EXPECT_EQ(audit.find(invite.value.credential.substr(17)), std::string::npos);
}

TEST(WebServerHttp, ShareListenerReasonsAndLongAddressCandidates) {
    // 场景：远程 Web 和有效分享独立维持监听；地址过长时保留优先候选。
    WebServerFixture fx(std::function<std::vector<std::string>()>([] {
        std::vector<std::string> hosts;
        for (int i = 0; i < 30; ++i) hosts.push_back(std::string(45, 'a') + std::to_string(i) + ".local");
        return hosts;
    }));
    EXPECT_FALSE(fx.remote_web_proxy->status().running);
    const auto set_remote = [&](bool enabled) {
        return cpr::Put(cpr::Url{fx.url("/api/config/remote-web")}, cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"enabled", enabled}}.dump()});
    };
    EXPECT_EQ(set_remote(true).status_code, 200);
    EXPECT_TRUE(fx.remote_web_proxy->status().running);
    const auto session = cpr::Post(cpr::Url{fx.url("/api/sessions")}, cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    const auto sid = json::parse(session.text).at("session_id").get<std::string>();
    const auto shared = cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/shares")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{R"({"mode":"read_only"})"});
    ASSERT_EQ(shared.status_code, 201) << shared.text;
    const auto body = json::parse(shared.text);
    const auto link = body.at("link").get<std::string>();
    EXPECT_LE(link.size(), 1024u);
    const auto decoded = acecode::share::decode_invite_link(link, 0);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded.value.addresses.front(), "ACE-TEST-PC");
    EXPECT_LT(decoded.value.addresses.size(), 31u);
    EXPECT_TRUE(fx.remote_web_proxy->status().running);
    EXPECT_EQ(set_remote(false).status_code, 200);
    EXPECT_TRUE(fx.remote_web_proxy->status().running);
    EXPECT_EQ(cpr::Delete(cpr::Url{fx.url("/api/shares/" + body.at("id").get<std::string>())}).status_code, 200);
    EXPECT_FALSE(fx.remote_web_proxy->status().running);
}

TEST(WebServerHttp, ShareCreationRejectsDangerousAndTuiSurfaces) {
    // 场景：dangerous daemon 和没有 SessionRegistry 的 TUI Web surface 都拒绝分享。
    {
        WebServerFixture fx(std::function<std::vector<std::string>()>([] { return std::vector<std::string>{"192.168.1.2"}; }), true);
        const auto response = cpr::Post(cpr::Url{fx.url("/api/sessions/example/shares")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
        EXPECT_EQ(response.status_code, 403);
        EXPECT_FALSE(fx.remote_web_proxy->status().running);
    }
    {
        WebServerFixture fx(WebServerFixture::NoSessionRegistryTag{});
        const auto response = cpr::Post(cpr::Url{fx.url("/api/sessions/example/shares")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
        EXPECT_EQ(response.status_code, 503);
        EXPECT_FALSE(fx.remote_web_proxy->status().running);
    }
}

TEST(WebServerHttp, ShareCreationUsesReadOnlyToolsAndTwoDayPolicy) {
    // 场景：省略选项时只读且含工具，显式开启才可交互；其它内容档位和有效期不能创建。
    WebServerFixture fx;
    const auto session = cpr::Post(cpr::Url{fx.url("/api/sessions")},
        cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{"{}"});
    ASSERT_EQ(session.status_code, 201) << session.text;
    const auto sid = json::parse(session.text).at("session_id").get<std::string>();
    const auto create = [&](const json& options) {
        return cpr::Post(cpr::Url{fx.url("/api/sessions/" + sid + "/shares")},
            cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{options.dump()});
    };
    const auto default_share = create(json::object());
    ASSERT_EQ(default_share.status_code, 201) << default_share.text;
    const auto readonly = json::parse(default_share.text);
    EXPECT_EQ(readonly.at("mode"), "read_only");
    EXPECT_FALSE(readonly.at("allow_questions").get<bool>());
    EXPECT_TRUE(readonly.at("include_tools").get<bool>());
    EXPECT_EQ(readonly.at("expires_at").get<std::int64_t>() - readonly.at("created_at").get<std::int64_t>(), 172800);
    const auto interactive_share = create({{"mode", "interactive"}, {"visibility", "tools"}, {"expires_in", 172800}});
    ASSERT_EQ(interactive_share.status_code, 201) << interactive_share.text;
    const auto interactive = json::parse(interactive_share.text);
    EXPECT_TRUE(interactive.at("allow_questions").get<bool>());
    EXPECT_TRUE(interactive.at("include_tools").get<bool>());
    EXPECT_EQ(interactive.at("expires_at").get<std::int64_t>() - interactive.at("created_at").get<std::int64_t>(), 172800);
    EXPECT_EQ(create({{"visibility", "conversation"}}).status_code, 400);
    for (const auto value : {60, 86400, 2592000})
        EXPECT_EQ(create({{"expires_in", value}}).status_code, 400);
    EXPECT_EQ(create({{"expires_in", "172800"}}).status_code, 400);
    const auto listed = cpr::Get(cpr::Url{fx.url("/api/shares")});
    ASSERT_EQ(listed.status_code, 200);
    EXPECT_EQ(json::parse(listed.text).at("shares").size(), 2u);
}
