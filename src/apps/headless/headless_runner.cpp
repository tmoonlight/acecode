#include "utils/abandonable_call.hpp"
#include "config/mcp_config.hpp"
#include "environment/bootstrap.hpp"
#include "headless_runner.hpp"
#include "peers/peer_tools.hpp"
#include "headless_session_scope.hpp"
#include "session/scoped_subscription.hpp"

#include "headless_capability_catalog.hpp"
#include "headless_final_text.hpp"
#include "headless_jsonl.hpp"
#include "permissions/interaction_mode.hpp"
#include "headless_name_selection.hpp"

#include "config/config.hpp"
#include "config/account_models.hpp"
#include "provider/auth/desktop_account.hpp"
#include "tool/mcp_runtime.hpp"
#include "workspace/workspace_registry.hpp"
#include "hooks/hook_config.hpp"
#include "hooks/hook_manager.hpp"
#include "lsp/lsp_service.hpp"
#include "image/image_processor.hpp"
#include "network/proxy_resolver.hpp"
#include "permissions/permissions.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "session_host/thread_service.hpp"
#include "session_host/memory_runtime.hpp"
#include "memory/memory_paths.hpp"
#include "tool/memory_read_tool.hpp"
#include "tool/memory_write_tool.hpp"
#include "skills/skill_init.hpp"
#include "skills/skill_registry.hpp"
#include "tool/ask_user_question_tool.hpp"
#include "tool/builtin_tool_registry.hpp"
#include "tool/tool_rewrites.hpp"
#include "security/audit_log.hpp"
#include "session_host/tools/spawn_subagent_tool.hpp"
#include "tool/skill_view_tool.hpp"
#include "tool/skills_tool.hpp"
#include "tool/tool_executor.hpp"
#include "session_host/tools/thread_tools.hpp"
#include "session_host/tools/mesh_agent_tools.hpp"
#include "session_host/mesh/mesh_agent_service.hpp"
#include "utils/scope_exit.hpp"
#include "plugin_install/bundled_plugins.hpp"
#include "plugin_install/plugin_install_tool.hpp"
#include "tool/workspace_tools.hpp"
#include "tool/web_search/backend_router.hpp"
#include "tool/web_search/region_detector.hpp"
#include "tool/web_search/runtime.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "platform/power_inhibitor.hpp"
#include "utils/utf8_path.hpp"
#include "utils/text_file_buffer.hpp"
#include "skills/skill_command_expander.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <algorithm>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <io.h>
#else
#  include <poll.h>
#  include <unistd.h>
#endif

namespace acecode::headless {

namespace {

// ---- Ctrl+C ----
// signal handler 里只允许碰 atomic;等待循环轮询它并把 abort 转发给会话。
std::atomic<bool> g_interrupt_requested{false};
std::atomic<int>  g_interrupt_count{0};

void sigint_handler(int) {
    g_interrupt_requested.store(true);
    g_interrupt_count.fetch_add(1);
}

std::int64_t now_epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

bool stdin_is_tty() {
#ifdef _WIN32
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

// 等待 stdin 出现首个可读字节,最多 timeout_ms。true = 有数据(或已 EOF /
// 非管道句柄,可安全阻塞读);false = 超时,一个字节都没来。
//
// 为什么需要它:父进程若把 stdin 接成"打开但从不写也从不关"的继承管道
// (CI runner、后台 spawn 的子进程都常见),`stdin 非 TTY → 阻塞读到 EOF`
// 会让 acecode -p 无限挂死。对齐 claude -p 的做法(main.tsx
// peekForStdinData,3s):超时后警告并放弃 stdin,只用位置参数 prompt。
bool wait_for_stdin_first_byte(int timeout_ms) {
#ifdef _WIN32
    HANDLE h = ::GetStdHandle(STD_INPUT_HANDLE);
    if (h == INVALID_HANDLE_VALUE || h == nullptr) return false;
    // 只有匿名/命名管道才有"挂起不写"的问题;磁盘文件重定向读到 EOF 立即
    // 返回,直接放行阻塞读。
    if (::GetFileType(h) != FILE_TYPE_PIPE) return true;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    for (;;) {
        DWORD avail = 0;
        if (!::PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) {
            return true; // 管道已断(写端关闭)= EOF,读会立即返回
        }
        if (avail > 0) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        ::Sleep(50);
    }
#else
    struct pollfd pfd{STDIN_FILENO, POLLIN, 0};
    int rc = ::poll(&pfd, 1, timeout_ms);
    return rc > 0; // POLLIN 或 POLLHUP(EOF)都能立即读;0 = 超时
#endif
}

// 管道输入:读完 stdin 全部字节(按 UTF-8 处理)。
std::string read_all_stdin() {
    std::ostringstream oss;
    oss << std::cin.rdbuf();
    return oss.str();
}

std::string trim_copy(std::string s) {
    auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && is_space(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && is_space(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

// prompt 组装:stdin(管道)与位置参数可同时给,拼成
// "<stdin>\n\n<arg>" —— 支持 `git diff | acecode -p "review this diff"`
// 的经典管道用法(与 claude -p 语义一致)。stdin 首字节等待上限 3s,
// 超时警告并放弃(防父进程继承的死管道把进程挂死),3s 覆盖 curl / 大文件
// jq 这类慢生产者的启动延迟。
std::string build_effective_prompt(const std::string& arg_prompt) {
    std::string piped;
    if (!stdin_is_tty()) {
        if (wait_for_stdin_first_byte(3000)) {
            piped = trim_copy(read_all_stdin());
        } else {
            std::cerr << "acecode -p: warning: no stdin data received in 3s, "
                         "proceeding without it (redirect stdin explicitly with "
                         "< /dev/null or NUL to skip this wait)\n";
        }
    }
    std::string arg = trim_copy(arg_prompt);
    if (piped.empty()) return arg;
    if (arg.empty()) return piped;
    return piped + "\n\n" + arg;
}

// 从最终消息列表里取 baseline 之后的最终 assistant 回复(规则见
// headless_final_text.hpp:跳过纯空白,回合以文本工具调用被拒告终时返回空)。
std::string last_assistant_text_after(SessionManager& sm, std::size_t baseline) {
    return acecode::headless::headless_final_assistant_text(
        sm.load_active_messages(), baseline);
}

// 配置字符串 → PermissionMode(与 daemon worker.cpp 的 permission_mode_from_config
// 同语义;那个是 worker.cpp 匿名命名空间函数,这里保留一份本地映射)。
acecode::PermissionMode permission_mode_from_config(const std::string& mode) {
    return acecode::PermissionManager::parse_mode_name(mode)
        .value_or(acecode::PermissionMode::Default);
}

// prompt 以 '/' 开头时用本次 headless 已过滤的 registry 做 skill 命令展开。
// spawn_subagent 的同名路径会从本地 cfg 重建 registry,也会继承 runtime-only
// allowlist。
void expand_skill_prompt(const SkillRegistry& skill_registry,
                         std::string& prompt,
                         std::string& display_text) {
    if (prompt.empty() || prompt[0] != '/') return;
    auto expansion = web::try_expand_skill_command(prompt, skill_registry);
    if (expansion.expanded) {
        display_text = prompt;
        prompt = std::move(expansion.text);
    }
}

std::shared_ptr<peers::PeerStore> register_headless_tools(
    ToolExecutor& tools,
    const AppConfig& cfg,
    SkillRegistry* skill_registry,
    const std::shared_ptr<SubagentToolDeps>& subagent_deps,
    const std::shared_ptr<ThreadToolDeps>& thread_deps,
    const std::shared_ptr<WorkspaceToolDeps>& workspace_deps,
    const std::shared_ptr<MemoryService>& memory) {
    // 网状蜂群工具先以空服务注册(--list-tools / --disable-tools 能看到),
    // registry 建好后再 rebind_mesh_agent_tools 绑定真实服务。
    register_session_builtin_tools(tools, cfg);
    // 记忆工具与 TUI / daemon 同一份;可被 --disable-tools 移除(openspec unify-memory-system)。
    if (memory) {
        tools.register_tool(create_memory_read_tool(memory));
        tools.register_tool(create_memory_write_tool(memory));
    }
    tools.register_tool(create_ask_user_question_tool_async(
        cfg.ask.max_questions, cfg.ask.max_options));
    if (skill_registry && cfg.skills.allowed &&
        !cfg.skills.allowed->empty()) {
        tools.register_tool(create_skills_list_tool(*skill_registry, &cfg));
        tools.register_tool(create_skill_view_tool(*skill_registry, &cfg));
        tools.register_tool(acecode::plugins::create_inspect_plugin_tool());
        tools.register_tool(acecode::plugins::create_install_plugin_tool());
    }
    tools.register_tool(create_spawn_subagent_tool(subagent_deps));
    tools.register_tool(create_wait_subagent_tool(subagent_deps));
    register_codex_thread_tools(tools, thread_deps);
    register_workspace_tools(tools, workspace_deps);
    register_mesh_agent_tools(tools, {}, cfg);
    auto peer_store = std::make_shared<peers::PeerStore>(resolve_data_dir(get_run_mode()));
    peers::register_peer_tools(tools, peer_store);
    return peer_store;
}

int print_available_capabilities(const HeadlessCliOptions& opts) {
    AppConfig cfg = load_config();
    cfg.mcp_servers = effective_mcp_config(
        cfg.mcp_servers, load_project_mcp_config(acecode::current_path_utf8()));
    const auto config_errors = validate_config(cfg);
    if (!config_errors.empty()) {
        for (const auto& error : config_errors) {
            std::cerr << "acecode -p: config error: " << error << "\n";
        }
        return 1;
    }

    bool wrote_catalog = false;
    auto write_catalog = [&wrote_catalog](
                             const std::string& heading,
                             const std::vector<CapabilityCatalogEntry>& entries) {
        if (wrote_catalog) std::cout << "\n";
        std::cout << format_capability_catalog(heading, entries);
        wrote_catalog = true;
    };

    if (opts.list_tools) {
        tool_rewrites::load_and_apply(acecode::get_acecode_dir());
        const bool initialized_web_search =
            cfg.web_search.enabled && !web_search::is_initialized();
        if (initialized_web_search) {
            web_search::init(cfg.web_search);
        }

        std::vector<CapabilityCatalogEntry> entries;
        {
            ToolExecutor tools;
            auto subagent_deps = std::make_shared<SubagentToolDeps>();
            auto thread_deps = std::make_shared<ThreadToolDeps>();
            auto workspace_deps = std::make_shared<WorkspaceToolDeps>();
            // 只为列出名字构造记忆服务:不建目录、不打开状态库,发现分支保持无副作用。
            const auto peer_tools_owner = register_headless_tools(
                tools, cfg, nullptr, subagent_deps, thread_deps,
                workspace_deps, std::make_shared<MemoryService>(
                    get_memory_dir(), get_memory_state_db_path(), cfg.memory));
            for (const auto& def :
                 tools.get_tool_definitions_by_source(ToolSource::Builtin)) {
                entries.push_back({def.name, {}});
            }
        }

        if (initialized_web_search) {
            web_search::shutdown();
        }
        write_catalog("Available built-in tools", entries);
    }

    if (opts.list_skills) {
        SkillRegistry registry;
        initialize_skill_registry(registry, cfg, acecode::current_path_utf8());

        std::vector<CapabilityCatalogEntry> entries;
        for (const auto& skill : registry.list()) {
            entries.push_back({skill.name, skill.description});
        }
        write_catalog("Available Skills", entries);
    }

    if (opts.list_mcp_servers) {
        std::vector<CapabilityCatalogEntry> entries;
        for (const auto& [name, server] : cfg.mcp_servers) {
            if (!server.disabled) entries.push_back({name, {}});
        }
        write_catalog("Available MCP servers", entries);
    }

    return 0;
}

} // namespace

int run_print_mode(const HeadlessCliOptions& opts) {
    ScopeExit wait_background([] {
        web_search::shutdown();
        wait_for_abandoned_work(std::chrono::seconds(2));
    });
    // Discovery is a terminal local-config action. Keep it before prompt
    // assembly so redirected stdin is neither awaited nor consumed, and before
    // hooks/model/session/MCP initialization so listing has no runtime effects.
    // 插件:不同步预装插件(headless 不改数据目录);MCP 只放行 --enable-mcp 点名的服务器,
    // 查清单(--list-mcp)时全部列出。
    const bool discovery = opts.list_tools || opts.list_skills || opts.list_mcp_servers;
    acecode::plugins::initialize_process_plugins({"", false, opts.plugin_dirs,
        discovery ? std::nullopt : std::optional<std::set<std::string>>(std::set<std::string>(
            opts.enabled_mcp_servers.begin(), opts.enabled_mcp_servers.end())),
        acecode::current_path_utf8()});
    if (discovery) {
        return print_available_capabilities(opts);
    }

    g_interrupt_requested.store(false);
    g_interrupt_count.store(0);

    // ---- prompt 先行:参数错误要在任何重初始化之前廉价失败 ----
    std::optional<std::string> replacement_prompt;
    if (!opts.system_prompt_file.empty()) {
        std::ifstream input(path_from_utf8(opts.system_prompt_file), std::ios::binary);
        std::ostringstream contents;
        if (input) contents << input.rdbuf();
        auto value = contents.str();
        if (!input || input.bad() || value.find_first_not_of(" \r\n\t") == std::string::npos ||
            value.find('\0') != std::string::npos || !text_bytes_are_valid_utf8(value)) {
            std::cerr << "acecode -p: cannot load a nonempty text system prompt\n";
            return 64;
        }
        replacement_prompt = std::move(value);
    }
    const std::string prompt = build_effective_prompt(opts.prompt);
    if (prompt.empty()) {
        std::cerr << "acecode -p: input must be provided either through stdin or "
                     "as a prompt argument\n"
                  << print_mode_usage_line();
        return 64;
    }

    // 日志进文件,不镜像 stderr —— stdout/stderr 必须保持干净给管道消费。
    Logger::instance().init_with_rotation(get_logs_dir(), "headless", /*mirror_stderr=*/false);
    // 数据目录重定向的解析告警发生在日志初始化之前(被 Logger 丢掉),这里补记。
    acecode::log_deferred_data_dir_resolution_warning();
    Logger::instance().set_level(LogLevel::Dbg);

    headless::set_active(true);

    const std::string cwd = acecode::current_path_utf8();

    std::string hook_config_error;
    acecode::dispatch_startup_before_model_load_hooks(cwd, &hook_config_error);
    if (!hook_config_error.empty()) {
        LOG_WARN("[headless][hooks] " + hook_config_error);
    }

    AppConfig cfg = load_config();
    // Auto-title uses a second provider request with its own system instructions.
    if (replacement_prompt) cfg.session_title.enabled = false;
    cfg.mcp_servers = effective_mcp_config(
        cfg.mcp_servers, load_project_mcp_config(acecode::current_path_utf8()));
    acecode::environment::bootstrap(cfg, {false, true});
    {
        auto errs = validate_config(cfg);
        if (!errs.empty()) {
            for (const auto& e : errs) std::cerr << "acecode -p: config error: " << e << "\n";
            return 1;
        }
    }

    // 登录着的账号:模型列表用存下来的那份,令牌到发请求时才取。
    const auto account = DesktopAccount::open();
    account->restore();
    cfg.desktop_catalog = account->catalog();

    // --model:显式校验命名 profile 存在。registry 内部对未知名是"警告 +
    // 回退默认"的宽松语义,脚本场景下静默换模型是坑,这里收紧成硬错误。
    if (!opts.model_name.empty()) {
        bool found = false;
        std::string names;
        for (const auto& m : available_models(cfg)) {
            if (m.name == opts.model_name) { found = true; break; }
            if (!names.empty()) names += ", ";
            names += m.name;
        }
        if (!found) {
            std::cerr << "acecode -p: unknown model '" << opts.model_name
                      << "'; available: " << (names.empty() ? "(none)" : names)
                      << "\n";
            return 64;
        }
    }

    // Skill / MCP 先按"当前配置真实可用"做精确名称预检。两者都在本地
    // cfg 副本上编译成 allowlist,因此未知/全局 disabled 名称能在启动网络
    // 子系统和 provider 之前以 usage error 失败。
    {
        acecode::SkillRegistry available_skill_registry;
        acecode::initialize_skill_registry(available_skill_registry, cfg, cwd);
        std::vector<std::string> available_skill_names;
        for (const auto& skill : available_skill_registry.list()) {
            available_skill_names.push_back(skill.name);
        }
        auto selection = select_exact_names(
            opts.enabled_skills, available_skill_names);
        if (!selection.valid()) {
            std::cerr << "acecode -p: --enable-skills contains unknown or "
                         "unavailable skill name(s): "
                      << format_name_list(selection.unknown)
                      << "; available: "
                      << format_name_list(selection.available) << "\n";
            return 64;
        }
        // Engaged empty vector is intentional:headless defaults to no skills.
        cfg.skills.allowed = std::move(selection.selected);
    }

    {
        std::vector<std::string> available_mcp_names;
        for (const auto& [name, server] : cfg.mcp_servers) {
            if (!server.disabled) available_mcp_names.push_back(name);
        }
        auto selection = select_exact_names(
            opts.enabled_mcp_servers, available_mcp_names);
        if (!selection.valid()) {
            std::cerr << "acecode -p: --enable-mcp contains unknown or "
                         "unavailable MCP server name(s): "
                      << format_name_list(selection.unknown)
                      << "; available: "
                      << format_name_list(selection.available) << "\n";
            return 64;
        }

        std::map<std::string, acecode::McpServerConfig> selected_servers;
        for (const auto& name : selection.selected) {
            selected_servers.emplace(name, cfg.mcp_servers.at(name));
        }
        cfg.mcp_servers = std::move(selected_servers);
    }

    // -p 的调用级默认不继承全局 turn cap:HeadlessCliOptions::max_turns=0
    // 与 AgentLoopConfig 的 0=无限语义一致。显式正数则成为本次硬上限。
    // cfg 是本地副本,不会写回磁盘。
    cfg.agent_loop.max_iterations = opts.max_turns;
    const std::string effective_permission_mode =
        opts.permission_mode.empty() ? std::string{"default"}
                                     : PermissionManager::canonical_mode_name(opts.permission_mode);

    // ---- 网络 / 惰性子系统(与 daemon worker.cpp 同序) ----
    image::set_model_image_compression_enabled(cfg.image_compression.enabled);
    network::proxy_resolver().init(cfg.network);

    // 「工具重写」先于 register_headless_tools 发布(与 daemon / TUI 同一份文件)。
    tool_rewrites::load_and_apply(acecode::get_acecode_dir());
    // 安全审计与 daemon / TUI 同一份数据库;headless 的自动拒绝 / yolo 放行同样入账。
    security::audit_log().configure(acecode::get_acecode_dir());
    network::proxy_resolver().probe_and_maybe_fallback();

    acecode::lsp::init(cfg.lsp, cwd);

    acecode::web_search::init(cfg.web_search);
    acecode::web_search::register_default_backends(
        acecode::web_search::runtime().router(), cfg.web_search);
    {
        auto cached = acecode::web_search::runtime().detector().cached_region();
        acecode::web_search::runtime().router().resolve_active(cached);
        if (cfg.web_search.enabled && cached == acecode::web_search::Region::Unknown) {
            acecode::web_search::runtime().detect_region_async();
        }
    }

    // workspace 元数据:让 -p 创建的会话在 Web/桌面端的 workspace 列表可见,
    // 同时给 create_workspace 复用同一份进程内注册表。
    const std::string projects_dir = acecode::path_to_utf8(
        acecode::path_from_utf8(acecode::get_acecode_dir()) / "projects");
    acecode::desktop::ensure_workspace_metadata(projects_dir, cwd);
    acecode::desktop::WorkspaceRegistry workspace_registry;
    workspace_registry.scan(projects_dir);

    // ---- hooks ----
    std::string hook_load_error;
    acecode::HookConfig hook_config = acecode::load_hook_config(&hook_load_error);
    if (!hook_load_error.empty()) {
        LOG_WARN("[headless][hooks] " + hook_load_error);
    }
    acecode::HookManager hook_manager(std::move(hook_config));
    {
        std::string trust_error;
        acecode::HookTrustStore trust_store =
            acecode::load_hook_trust_store_from_path(
                acecode::default_hook_trust_state_path(), &trust_error);
        if (!trust_error.empty()) {
            LOG_WARN("[headless][hooks] " + trust_error);
        }
        acecode::HookLoadOptions hook_load;
        hook_load.feature_enabled = cfg.features.hooks;
        hook_load.cwd = cwd;
        hook_load.project_trusted = true;
        hook_manager.refresh_registry(
            acecode::load_hook_registry(hook_load, &trust_store));
    }

    // ---- skills / tools / MCP ----
    acecode::SkillRegistry skill_registry;
    acecode::initialize_skill_registry(skill_registry, cfg, cwd);

    // 记忆:注入与工具和 TUI / daemon 一致,但 headless 不跑记忆摘要调度器。
    auto memory_runtime = acecode::create_memory_runtime(
        cfg, acecode::get_acecode_dir(), acecode::MemorySurface::Headless);
    std::optional<std::unordered_set<std::string>> registration_allowlist;
    if (opts.deny_tools_by_default)
        registration_allowlist.emplace(opts.allowed_tools.begin(), opts.allowed_tools.end());
    acecode::ToolExecutor tools(registration_allowlist);
    auto subagent_deps = std::make_shared<acecode::SubagentToolDeps>();
    auto thread_deps = std::make_shared<acecode::ThreadToolDeps>();
    auto workspace_deps = std::make_shared<acecode::WorkspaceToolDeps>();
    workspace_deps->registry = &workspace_registry;
    workspace_deps->projects_dir = projects_dir;
    // async 版 AskUserQuestion:headless::active() 分支在工具内部自动应答,
    // 不会真的走到 prompter。仍注册它是为了让模型看到与 daemon 一致的工具面。
    const auto peer_tools_owner = register_headless_tools(
        tools, cfg, &skill_registry, subagent_deps, thread_deps,
        workspace_deps, memory_runtime->service());

    acecode::daemon::DaemonMcpRuntime mcp_runtime;

    // 会话流程收进 lambda:它内部的所有早退(参数/会话错误 return)都必须
    // 落回下方的 mcp/lsp shutdown —— 直接 return 跳过收尾会让 MCP 子进程 /
    // LSP reader 线程在 static 析构期触发 fail-fast(实测 0xC0000409),
    // 退出码被吃掉。registry 在 lambda 内构造,先于 shutdown 析构。
    const int exit_code = [&]() -> int {
        // 系统工具集合以当前配置实际注册成功的 Builtin definitions 为准。
        // 先严格校验再注销,且必须发生在 MCP 后台启动之前。
        std::vector<std::string> available_system_tools;
        for (const auto& def :
             tools.get_tool_definitions_by_source(acecode::ToolSource::Builtin)) {
            available_system_tools.push_back(def.name);
        }
        auto disabled_tools = select_exact_names(
            opts.disabled_system_tools, available_system_tools);
        if (!disabled_tools.valid()) {
            std::cerr << "acecode -p: --disable-tools contains unknown or "
                         "unavailable system tool name(s): "
                      << format_name_list(disabled_tools.unknown)
                      << "; available: "
                      << format_name_list(disabled_tools.available) << "\n";
            return 64;
        }
        for (const auto& name : disabled_tools.selected) {
            tools.unregister_tool(name);
        }

        // cfg.mcp_servers 此时已经是本次 invocation 的 allowlist 副本;
        // 空 map 会直接跳过,非空只启动点名 server。
        mcp_runtime.start(cfg, tools);
        if (registration_allowlist && !registration_allowlist->empty()) {
            // Discovery is asynchronous. A requested but missing tool must fail before the first model call.
            for (;;) {
                const auto servers = mcp_runtime.manager().list_servers();
                if (std::none_of(servers.begin(), servers.end(), [](const auto& server) {
                        return server.state == McpServerState::Starting;
                    })) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            if (tools.get_registered_tools().size() != registration_allowlist->size()) {
                std::cerr << "acecode -p: one or more allowed tools are unavailable\n";
                return 64;
            }
        }

        // ---- 权限模板:-p 未显式传参固定从 default 起步,不继承可能更宽
        // 的全局/历史模式;--yolo = dangerous(全放行)。 ----
        acecode::PermissionManager template_perm;
        template_perm.set_mode(
            permission_mode_from_config(effective_permission_mode));
        if (opts.dangerous_mode) template_perm.set_dangerous(true);

        acecode::SessionRegistryDeps reg_deps;
        reg_deps.provider_accessor = []() -> std::shared_ptr<acecode::LlmProvider> {
            return nullptr; // config 路径下 registry 按 profile 自建 provider
        };
        if (replacement_prompt) {
            reg_deps.prompt_config = [prompt = *replacement_prompt, vision = cfg.vision_subagent_enabled] {
                SessionPromptConfig config;
                config.system_prompt_override = prompt;
                config.vision_subagent_enabled = vision;
                return config;
            };
        }
        reg_deps.tools                    = &tools;
        reg_deps.cwd                      = cwd;
        reg_deps.config                   = &cfg;
        reg_deps.mcp_manager              = &mcp_runtime.manager();
        reg_deps.load_project_mcp         = false;
        reg_deps.skill_registry           = &skill_registry;
        reg_deps.memory                   = memory_runtime;
        reg_deps.session_surface          = "headless";
        reg_deps.project_instructions_cfg = &cfg.project_instructions;
        reg_deps.custom_instructions_cfg  = &cfg.custom_instructions;
        reg_deps.hook_manager             = &hook_manager;
        reg_deps.template_permissions     = &template_perm;
        reg_deps.power_guard              = &acecode::process_power_guard();

        acecode::SessionRegistry registry(std::move(reg_deps));
        acecode::LocalSessionClient client(registry);
        auto session_cleanup = make_session_cleanup(registry, subagent_deps, thread_deps);
        subagent_deps->registry = &registry;
        subagent_deps->client   = &client;
        subagent_deps->config   = &cfg;
        thread_deps->service = std::make_shared<acecode::ThreadService>(
            acecode::ThreadService::Deps{&registry, &client});
        auto mesh_service = std::make_shared<acecode::mesh::MeshAgentService>(
            acecode::mesh::MeshAgentService::Deps{&registry, nullptr, &cfg, nullptr, {}, {}});
        mesh_service->attach();
        acecode::rebind_mesh_agent_tools(tools, mesh_service, cfg);
        // 声明在 session_cleanup 之后 → 先于 registry.shutdown_all 退订子 agent 事件。
        acecode::ScopeExit mesh_cleanup([mesh_service] { mesh_service->shutdown(); });

        SessionOptions session_opts;
        session_opts.cwd             = cwd;
        session_opts.model_name      = opts.model_name;
        session_opts.permission_mode = effective_permission_mode;
        session_opts.auto_start      = false;
        session_opts.swarm_mode      = opts.swarm_mode;

        // meta 探针:--continue 找最近会话 / --session-id 查碰撞都只读磁盘,
        // 复用 registry resume 的同款惰性 SessionManager 用法(不落任何文件)。
        SessionManager meta_probe;
        meta_probe.start_session(cwd, "", "", "", "", "headless");

        std::string session_id;
        const bool resuming = opts.continue_latest || !opts.resume_session_id.empty();
        if (resuming) {
            std::string target = opts.resume_session_id;
            if (target.empty()) {
                // --continue:当前 cwd 项目目录里最近的普通会话(list 最近在前;
                // 跳过 spawn_subagent 子会话 —— 它们不是用户可续接的对话)。
                for (const auto& meta : meta_probe.list_sessions()) {
                    if (meta.parent_session_id.empty()) {
                        target = meta.id;
                        break;
                    }
                }
                if (target.empty()) {
                    std::cerr << "acecode -p: no previous session to continue in "
                                 "this directory (start one without -c first)\n";
                    return 1;
                }
            }
            if (!client.resume_session(target, session_opts)) {
                std::cerr << "acecode -p: cannot resume session '" << target
                          << "': not found in this directory's session store\n";
                return 1;
            }
            session_id = target;
        } else {
            if (!opts.session_id.empty()) {
                // 碰撞即报错而不是静默续写:--session-id 的契约是"创建新会话",
                // 撞上已有 id 十有八九是脚本想 --resume 却写错了 flag。
                if (meta_probe.has_session_file(opts.session_id) ||
                    !meta_probe.load_session_meta(opts.session_id).id.empty()) {
                    std::cerr << "acecode -p: session id '" << opts.session_id
                              << "' already exists; use --resume " << opts.session_id
                              << " to continue it\n";
                    return 1;
                }
                session_opts.preset_session_id = opts.session_id;
            }
            try {
                session_id = client.create_session(session_opts);
            } catch (const std::exception& e) {
                std::cerr << "acecode -p: failed to create session: " << e.what() << "\n";
                return 1;
            }
        }

        const bool stream_json = opts.output_format == "stream-json";
        std::unique_ptr<HeadlessJsonlProjector> jsonl_projector;
        std::unique_ptr<JsonlStreamWriter> jsonl_writer;
        if (stream_json) {
#ifndef _WIN32
            // A closed downstream pipe must become a checked write failure so
            // the session can abort/persist; the default SIGPIPE would kill us.
            std::signal(SIGPIPE, SIG_IGN);
#endif
            jsonl_projector = std::make_unique<HeadlessJsonlProjector>(
                session_id, opts.include_thinking);
            jsonl_writer = std::make_unique<JsonlStreamWriter>(stdout);
        }
        auto write_stream_error = [&](const std::string& name,
                                      const std::string& message,
                                      nlohmann::json details = nlohmann::json::object()) {
            if (!jsonl_projector || !jsonl_writer || jsonl_writer->failed()) return;
            jsonl_writer->write_record(jsonl_projector->make_error_record(
                name, message, std::move(details), now_epoch_ms()));
        };

        // provider 兜底检查:没有可用模型配置时 fail fast,而不是让回合
        // 跑起来再报一条模型错误消息。
        {
            auto entry = registry.acquire(session_id);
            if (!entry || !entry->model_binding) {
                write_stream_error("SessionInitializationError",
                                   "session initialization failed");
                std::cerr << "acecode -p: session initialization failed\n";
                return 1;
            }
            if (registration_allowlist && effective_permission_mode == "auto") {
                // The operator explicitly approved these exact MCP tools for unattended calls.
                // Normal rule denials and checks for builtin tools still apply.
                for (const auto& tool : tools.get_registered_tools()) {
                    if (tool.source == ToolSource::Mcp)
                        entry->perm->add_session_allow(tool.definition.name);
                }
            }
            auto p = entry->model_binding->provider_snapshot();
            if (!p) {
                write_stream_error("ModelConfigurationError",
                                   "no usable model configured");
                std::cerr << "acecode -p: no usable model configured; run "
                             "`acecode configure` first\n";
                return 1;
            }
        }

        // ---- 事件订阅:必须在 send_input 之前,否则可能错过 Done ----
        std::mutex wait_mu;
        std::condition_variable wait_cv;
        bool turn_done = false;
        std::string last_error_reason;

        ScopedSubscription subscription(client, session_id, client.subscribe(
            session_id,
            [&](const SessionEvent& ev) {
                if (jsonl_projector && jsonl_writer && !jsonl_writer->failed()) {
                    auto records = jsonl_projector->consume(ev);
                    for (const auto& record : records) {
                        if (!jsonl_writer->write_record(record)) break;
                    }
                    if (jsonl_writer->failed()) wait_cv.notify_all();
                }
                if (ev.kind == SessionEventKind::Done) {
                    std::lock_guard<std::mutex> lk(wait_mu);
                    turn_done = true;
                    wait_cv.notify_all();
                } else if (ev.kind == SessionEventKind::Error) {
                    std::lock_guard<std::mutex> lk(wait_mu);
                    if (ev.payload.contains("reason") && ev.payload["reason"].is_string()) {
                        last_error_reason = ev.payload["reason"].get<std::string>();
                    }
                } else if (ev.kind == SessionEventKind::Message &&
                           ev.payload.value("role", std::string{}) == "error") {
                    std::lock_guard<std::mutex> lk(wait_mu);
                    last_error_reason = ev.payload.value("content", std::string{});
                }
            }));

        std::size_t baseline = 0;
        if (auto entry = registry.acquire(session_id); entry && entry->sm) {
            baseline = entry->sm->load_active_messages().size();
        }

        std::string send_text = prompt;
        std::string display_text;
        if (!replacement_prompt) expand_skill_prompt(skill_registry, send_text, display_text);

        std::signal(SIGINT, sigint_handler);

        if (!client.send_input(session_id, send_text, display_text)) {
            write_stream_error("SubmissionError", "failed to submit prompt");
            std::cerr << "acecode -p: failed to submit prompt\n";
            return 1;
        }

        // ---- 等回合结束。Ctrl+C 一次 = abort 会话(等它收尾落盘);两次 =
        // 立即退出。 ----
        bool aborted = false;
        bool output_failed = false;
        {
            std::unique_lock<std::mutex> lk(wait_mu);
            while (!turn_done) {
                wait_cv.wait_for(lk, std::chrono::milliseconds(200));
                if (jsonl_writer && jsonl_writer->failed() && !output_failed) {
                    output_failed = true;
                    lk.unlock();
                    client.abort(session_id);
                    std::cerr << "acecode -p: " << jsonl_writer->error_message()
                              << "; cancelling the turn\n";
                    lk.lock();
                }
                if (g_interrupt_requested.load() && !aborted) {
                    aborted = true;
                    lk.unlock();
                    client.abort(session_id);
                    std::cerr << "\nacecode -p: interrupted; waiting for the "
                                 "session to persist (Ctrl+C again to force quit)\n";
                    lk.lock();
                }
                if (g_interrupt_count.load() >= 2) {
                    // 第二次 Ctrl+C:用户要的是立刻死。_Exit 跳过静态析构,
                    // 避免卡在 AgentLoop 线程 join / MCP 子进程收尾上。
                    std::cerr << "acecode -p: force quit\n";
                    std::_Exit(130);
                }
            }
        }
        // ---- 后台任务:回合结束后还有后台命令 / 子代理在跑,或它们的完成通知又唤醒了
        // 新回合时,等全部结束再收尾(进程退出会杀掉它们,结果也收不到)。连续两次
        // 确认空闲才退出,避开「任务结束」与「通知进邮箱、唤醒回合」之间的空隙。 ----
        if (!aborted && !output_failed) {
            auto entry = registry.acquire(session_id);
            int idle_checks = 0;
            while (entry && entry->loop) {
                if (entry->loop->has_background_activity()) idle_checks = 0;
                else if (++idle_checks >= 2) break;
                if (jsonl_writer && jsonl_writer->failed()) {
                    output_failed = true;
                    client.abort(session_id);
                    break;
                }
                if (g_interrupt_requested.load()) {
                    aborted = true;
                    client.abort(session_id);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
        }
        subscription.reset();

        // ---- 结果输出 ----
        std::string final_text;
        if (auto entry = registry.acquire(session_id); entry && entry->sm) {
            final_text = last_assistant_text_after(*entry->sm, baseline);
        }

        int exit_code = 1;
        if (output_failed) {
            exit_code = 1;
        } else if (aborted) {
            exit_code = 130;
        } else if (final_text.empty() ||
                   (stream_json && !last_error_reason.empty())) {
            std::cerr << "acecode -p: turn finished without an assistant reply"
                      << (last_error_reason.empty()
                              ? std::string{}
                              : " (last error: " + last_error_reason + ")")
                      << "\n";
            exit_code = 1;
        } else {
            exit_code = 0;
        }

        if (aborted && !output_failed) {
            write_stream_error("Interrupted", "interrupted by Ctrl+C",
                               {{"exit_code", 130}});
        }

        if (stream_json) {
            // All completed-part records were emitted from the pre-submit
            // subscription. There is intentionally no terminal result object.
        } else if (opts.output_format == "json") {
            // 脚本消费面:成功失败都输出单个 result 对象(含 session_id 供
            // 下一轮 --resume 链式调用),诊断细节仍走上面的 stderr。
            nlohmann::json out{
                {"type", "result"},
                {"session_id", session_id},
                {"is_error", exit_code != 0},
                {"result", final_text},
            };
            if (aborted) {
                out["error"] = "interrupted";
            } else if (exit_code != 0) {
                out["error"] = last_error_reason.empty() ? "no assistant reply"
                                                         : last_error_reason;
            }
            const std::string dumped = out.dump();
            std::fwrite(dumped.data(), 1, dumped.size(), stdout);
            std::fputc('\n', stdout);
            std::fflush(stdout);
        } else if (exit_code == 0) {
            std::fwrite(final_text.data(), 1, final_text.size(), stdout);
            if (final_text.empty() || final_text.back() != '\n') {
                std::fputc('\n', stdout);
            }
            std::fflush(stdout);
        }
        return exit_code;
    }(); // registry 析构:abort + join 所有 AgentLoop worker 线程,释放 writer lease

    mcp_runtime.shutdown();
    acecode::lsp::shutdown();
    return exit_code;
}

} // namespace acecode::headless
