#include "environment/bootstrap.hpp"
#include "cli.hpp"

#include "platform/process/os_process.hpp"
#include "ipc/runtime_files.hpp"
#include "startup_diagnostics.hpp"
#include "worker.hpp"
#ifdef ACECODE_ENABLE_MOBILE_REMOTE
#include "daemon/mobile/phones_cli.hpp"
#endif
#include "tool/question_policy.hpp"
#include "config/config.hpp"
#include "hooks/hook_manager.hpp"
#include "plugin_install/bundled_plugins.hpp"
#include "skills/default_skill_seeder.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"
#include "web/http_address.hpp"
#include "web/auth.hpp"
#include "web/remote_web.hpp"

#include <asio/ip/address.hpp>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <system_error>
#include <thread>

namespace fs = std::filesystem;

namespace acecode::daemon::cli {

namespace {

void print_help(std::ostream& os) {
    os << "Usage: acecode daemon [subcommand] [options]\n"
       << "\n"
       << "Subcommands:\n"
       << "  (none)                 start detached daemon (default)\n"
       << "  start                  explicit alias for the default detached start\n"
       << "  stop                   terminate running worker, clean runtime files\n"
       << "  status                 print {pid, bind, port, guid, uptime}\n"
#ifdef ACECODE_ENABLE_MOBILE_REMOTE
       << "  pair                   show a QR code that connects a phone, start the daemon if needed\n"
       << "  phones                 list paired phones\n"
       << "  phones on | off        let paired phones in, or cut them all\n"
       << "  phones add [folder]    show a folder as a project on the phone (default: current directory)\n"
       << "  phones remove <N>      forget the phone with this number\n"
#endif
       << "  --foreground           run worker in current console (debug mode)\n"
       << "\n"
       << "Options (advanced):\n"
       << "  --cwd=<PATH>           worker directory (default: current directory)\n"
       << "  --bind=<IP>            standalone Web listener for start, --foreground or pair\n"
       << "                         IPv4/IPv6, default 127.0.0.1. Overrides the Web proxy.\n"
       << "                         0.0.0.0 listens on all IPv4 interfaces. Remote access needs a token.\n"
       << "  --port=<N>             override web.port (unconfigured default: 12399)\n"
       << "  --static-dir=<PATH>    serve front-end assets from PATH\n"
       << "  --run-dir=<PATH>       isolate runtime files (heartbeat/pid/port/token) to PATH\n"
       << "  --native-folder-picker enable Desktop native folder picker API\n"
       << "  --require-local-token  require the token from loopback clients too (Android app)\n"
       << "  --supervised --guid=G  launcher-internal: launched by Service supervisor\n"
       << "  --desktop-managed      Desktop-internal managed lifecycle metadata\n"
       << "  --yolo, --dangerous    skip permission checks (loopback bind only)\n"
       << "  --question-policy=<P>  AskUserQuestion policy: ask | deny | timeout[:seconds]\n";
}

bool valid_phone_arguments(const std::vector<std::string>& given) {
    if (given.empty()) return true;
    const auto& action = given.front();
    if (action == "on" || action == "off") return given.size() == 1;
    return action == "add" ? given.size() <= 2 : action == "remove" && given.size() == 2;
}

// 简单 starts_with(C++17 没有 string::starts_with)
bool starts_with(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

std::string executable_dir_from_path(const std::string& exe_path) {
    if (exe_path.empty()) return "";
    std::error_code ec;
    fs::path native_exe = path_from_utf8(exe_path);
    fs::path abs = fs::weakly_canonical(native_exe, ec);
    if (!ec) return path_to_utf8(abs.parent_path());
    return path_to_utf8(native_exe.parent_path());
}

void reconcile_default_skills_on_startup(const std::string& exe_path) {
    auto result = acecode::reconcile_default_global_skills_on_startup(
        path_from_utf8(acecode::get_acecode_dir()),
        executable_dir_from_path(exe_path));
    if (!result.attempted) return;
    if (!result.error.empty()) {
        LOG_WARN("[seed] Default resource reconciliation issue: " + result.error);
    }
}

} // namespace

Args parse(const std::vector<std::string>& tokens) {
    Args a;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const auto& t = tokens[i];
        if (a.sub == "phones" && !starts_with(t, "-")) {
            a.phones.push_back(t);
        } else if (t == "start" || t == "stop" || t == "status" || t == "pair" || t == "phones") {
            if (!a.sub.empty()) {
                a.error = "multiple subcommands specified: " + a.sub + " and " + t;
                return a;
            }
            a.sub = t;
        } else if (t == "--foreground" || t == "-foreground") {
            if (!a.sub.empty() && a.sub != "foreground") {
                a.error = "--foreground cannot combine with " + a.sub;
                return a;
            }
            a.sub = "foreground";
        } else if (t == "--supervised") {
            a.supervised = true;
        } else if (starts_with(t, "--guid=")) {
            a.guid = t.substr(7);
        } else if (t == "--bind" || starts_with(t, "--bind=")) {
            if (!a.bind_override.empty()) {
                a.error = "--bind may only be specified once";
                return a;
            }
            const auto value = t == "--bind"
                ? (i + 1 < tokens.size() ? tokens[++i] : std::string{})
                : t.substr(7);
            asio::error_code ec;
            const auto address = asio::ip::make_address(value, ec);
            // On Windows Asio can accept IPv4:port and silently drop the
            // port. Require dotted decimal IPv4 exactly as it will be bound.
            if (ec || value.find_first_not_of("0123456789abcdefABCDEF:.") != std::string::npos ||
                (address.is_v4() && value != address.to_string()) ||
                address.is_multicast() || (address.is_v6() && address.to_v6().is_v4_mapped())) {
                a.error = "--bind requires a numeric IPv4 or IPv6 address without a port";
                return a;
            }
            a.bind_override = address.to_string();
        } else if (starts_with(t, "--port=")) {
            // desktop 父进程预选空闲端口后通过 --port=N 注入。0 视为非法(直接走配置文件)。
            std::string v = t.substr(7);
            try {
                int p = std::stoi(v);
                if (p <= 0 || p > 65535) {
                    a.error = "--port=<N> out of range (1..65535): " + v;
                    return a;
                }
                a.port_override = p;
            } catch (...) {
                a.error = "--port=<N> not an integer: " + v;
                return a;
            }
        } else if (starts_with(t, "--token=")) {
            // desktop 父进程预生成 token,父子两端不必跨进程读 token 文件。
            a.token_override = t.substr(8);
            if (a.token_override.empty()) {
                a.error = "--token=<T> empty value";
                return a;
            }
        } else if (starts_with(t, "--static-dir=")) {
            // dev 模式: desktop 探测到仓库 web/ 后通过这个 flag 让 daemon 走
            // FileSystemAssetSource(每次请求重读),改 web/ 文件 + F5 即生效。
            a.static_dir_override = t.substr(13);
            if (a.static_dir_override.empty()) {
                a.error = "--static-dir=<path> empty value";
                return a;
            }
        } else if (starts_with(t, "--cwd=")) {
            a.cwd_override = t.substr(6);
            if (a.cwd_override.empty()) {
                a.error = "--cwd=<path> empty value";
                return a;
            }
        } else if (t == "--cwd") {
            if (i + 1 >= tokens.size() || tokens[i + 1].empty()) {
                a.error = "--cwd requires a path";
                return a;
            }
            a.cwd_override = tokens[++i];
        } else if (starts_with(t, "--run-dir=")) {
            a.run_dir_override = t.substr(10);
            if (a.run_dir_override.empty()) {
                a.error = "--run-dir=<path> empty value";
                return a;
            }
        } else if (t == "--run-dir") {
            if (i + 1 >= tokens.size() || tokens[i + 1].empty()) {
                a.error = "--run-dir requires a path";
                return a;
            }
            a.run_dir_override = tokens[++i];
        } else if (t == "--native-folder-picker") {
            a.native_folder_picker_enabled = true;
        } else if (t == "--require-local-token") {
            a.require_local_token = true;
        } else if (t == "--desktop-managed") {
            a.desktop_managed = true;
        } else if (starts_with(t, "--desktop-protocol=")) {
            try {
                a.desktop_protocol_version = std::stoi(t.substr(19));
            } catch (...) {
                a.error = "--desktop-protocol=<N> not an integer";
                return a;
            }
            if (a.desktop_protocol_version <= 0) {
                a.error = "--desktop-protocol=<N> must be positive";
                return a;
            }
        } else if (starts_with(t, "--desktop-owner-pid=")) {
            try {
                a.desktop_owner_pid = std::stoll(t.substr(20));
            } catch (...) {
                a.error = "--desktop-owner-pid=<PID> not an integer";
                return a;
            }
            if (a.desktop_owner_pid <= 0) {
                a.error = "--desktop-owner-pid=<PID> must be positive";
                return a;
            }
        } else if (starts_with(t, "--desktop-owner-instance=")) {
            a.desktop_owner_instance = t.substr(25);
            if (a.desktop_owner_instance.empty()) {
                a.error = "--desktop-owner-instance=<ID> empty value";
                return a;
            }
        } else if (starts_with(t, "--question-policy=")) {
            std::string err;
            if (!parse_question_policy_value(
                    t.substr(18), a.question_policy_override,
                    a.question_timeout_seconds_override, err)) {
                a.error = err;
                return a;
            }
        } else if (t == "--question-policy") {
            if (i + 1 >= tokens.size() || tokens[i + 1].empty()) {
                a.error = "--question-policy requires a value: ask | deny | timeout[:seconds]";
                return a;
            }
            std::string err;
            if (!parse_question_policy_value(
                    tokens[++i], a.question_policy_override,
                    a.question_timeout_seconds_override, err)) {
                a.error = err;
                return a;
            }
        } else if (t == "-dangerous" || t == "--dangerous" ||
                   t == "-yolo" || t == "--yolo") {
            a.dangerous = true;
        } else if (t == "--help" || t == "-h") {
            a.sub = "help";
        } else {
            a.error = "unknown daemon argument: " + t;
            return a;
        }
    }
    if (a.sub.empty()) {
        a.sub = "start";
    }
    if (!a.bind_override.empty()) {
        if (a.supervised || a.desktop_managed ||
            (a.sub != "start" && a.sub != "foreground" && a.sub != "pair" && a.sub != "help")) {
            a.error = "--bind is only available for standalone start, --foreground and pair";
        } else if (a.dangerous && !web::is_loopback_address(a.bind_override)) {
            a.error = "--dangerous/--yolo requires a loopback --bind address";
        }
    }
    if (a.sub == "pair" && a.dangerous) {
        a.error = "a daemon with --yolo does not answer phones; pair without it";
    }
    if (!valid_phone_arguments(a.phones)) {
        a.error = "usage: acecode daemon phones [on | off | add [folder] | remove <N>]";
    }
    if (a.supervised && a.guid.empty()) {
        a.error = "--supervised requires --guid=<G>";
    }
    const bool has_desktop_lifecycle_fields =
        a.desktop_protocol_version > 0 || a.desktop_owner_pid > 0 ||
        !a.desktop_owner_instance.empty();
    if (!a.desktop_managed && has_desktop_lifecycle_fields) {
        a.error = "desktop lifecycle fields require --desktop-managed";
    } else if (a.desktop_managed &&
               (a.sub != "foreground" || !a.supervised || a.guid.empty() ||
                a.desktop_protocol_version <= 0 ||
                a.desktop_owner_pid <= 0 ||
                a.desktop_owner_instance.empty())) {
        a.error = "--desktop-managed requires --supervised, --guid, "
                  "--foreground, --desktop-protocol, --desktop-owner-pid, "
                  "and --desktop-owner-instance";
    }
    return a;
}

std::string resolve_startup_cwd(const Args& args,
                                const std::string& caller_cwd) {
    return args.cwd_override.empty() ? caller_cwd : args.cwd_override;
}

static int do_foreground(const Args& a, const std::string& exe_path) {
    // run_dir override 必须在 load_config / validate_can_start / runtime_files
    // 任何路径解析之前 set,否则 daemon 仍会读写默认 ~/.acecode/run/。config 的
    // 路径仍走默认 — 我们只隔离 run/,sessions / memory / config 仍共享。
    if (!a.run_dir_override.empty()) {
        acecode::set_run_dir_override(a.run_dir_override);
    }
    append_startup_diagnostic(
        "[daemon] stage=process_entry mode=foreground");

    std::string hook_config_error;
    append_startup_diagnostic(
        "[daemon] stage=startup_hooks_begin "
        "startup.before_model_load dispatch begin cwd=" +
        acecode::current_path_utf8());
    acecode::dispatch_startup_before_model_load_hooks(
        acecode::current_path_utf8(), &hook_config_error);
    if (!hook_config_error.empty()) {
        append_startup_diagnostic("[hooks] WARNING: " + hook_config_error);
    }
    append_startup_diagnostic(
        "[daemon] stage=startup_hooks_end "
        "startup.before_model_load dispatch end" +
        std::string(hook_config_error.empty() ? "" : " with warnings"));
    if (!hook_config_error.empty()) {
        std::cerr << "[hooks] WARNING: " << hook_config_error << "\n";
    }

    append_startup_diagnostic("[daemon] stage=config_load_begin");
    AppConfig cfg = load_config();
    acecode::environment::bootstrap(cfg, {});
    append_startup_diagnostic("[daemon] stage=config_load_end");
    append_startup_diagnostic("[daemon] stage=default_skills_sync_begin");
    reconcile_default_skills_on_startup(exe_path);
    acecode::plugins::initialize_process_plugins({executable_dir_from_path(exe_path)});
    append_startup_diagnostic("[daemon] stage=default_skills_sync_end");
    auto errs = validate_config(cfg);
    if (!errs.empty()) {
        for (const auto& e : errs) std::cerr << "config error: " << e << "\n";
        return 5;
    }
    // --question-policy 覆盖:只写运行时 CLI 字段(不落盘),SessionRegistry
    // 经 deps_.config->agent_loop 对该 daemon 全部会话生效。
    if (!a.question_policy_override.empty()) {
        cfg.agent_loop.question_policy_cli = a.question_policy_override;
        cfg.agent_loop.question_timeout_seconds_cli =
            a.question_timeout_seconds_override;
    }
    WorkerOptions opts;
    opts.foreground          = true;
    opts.supervised          = a.supervised;
    opts.guid                = a.guid;
    opts.dangerous           = a.dangerous;
    opts.port_override       = a.port_override;
    opts.bind_override       = a.bind_override;
    opts.token_override      = a.token_override;
    opts.require_local_token = a.require_local_token;
    opts.static_dir_override = a.static_dir_override;
    opts.cwd_override        = a.cwd_override;
    opts.native_folder_picker_enabled = a.native_folder_picker_enabled;
    opts.desktop_managed     = a.desktop_managed;
    opts.desktop_protocol_version = a.desktop_protocol_version;
    opts.desktop_owner_pid   = a.desktop_owner_pid;
    opts.desktop_owner_instance = a.desktop_owner_instance;
    append_startup_diagnostic("[daemon] stage=worker_handoff");
    return run_worker(opts, cfg);
}

static int do_start(const Args& a, const std::string& exe_path) {
    if (!a.run_dir_override.empty()) {
        acecode::set_run_dir_override(a.run_dir_override);
    }

    // 检查是否已有 daemon 在跑
    auto snapshot = read_runtime_snapshot();
    auto reuse = validate_runtime_snapshot_for_reuse(snapshot);
    if (reuse.reusable && snapshot.pid.has_value()) {
        std::cerr << "daemon already running (pid=" << *snapshot.pid
                  << "); stop it first or check `acecode daemon status`\n";
        return 6;
    }
    if (snapshot.pid.has_value() || snapshot.heartbeat.has_value()) {
        std::cerr << "ignoring stale daemon runtime files: " << reuse.reason << "\n";
    }

    // 派生自身的 detached 副本: <exe> daemon --foreground
    std::vector<std::string> argv = {path_to_utf8(fs::path(exe_path)), "daemon", "--foreground"};
    if (!a.bind_override.empty()) argv.push_back("--bind=" + a.bind_override);
    if (a.port_override > 0) {
        argv.push_back("--port=" + std::to_string(a.port_override));
    }
    if (!a.token_override.empty()) {
        argv.push_back("--token=" + a.token_override);
    }
    if (a.require_local_token) {
        argv.push_back("--require-local-token");
    }
    if (!a.static_dir_override.empty()) {
        argv.push_back("--static-dir=" + a.static_dir_override);
    }
    if (!a.cwd_override.empty()) {
        argv.push_back("--cwd=" + a.cwd_override);
    }
    if (!a.run_dir_override.empty()) {
        argv.push_back("--run-dir=" + a.run_dir_override);
    }
    if (a.native_folder_picker_enabled) {
        argv.push_back("--native-folder-picker");
    }
    if (!a.question_policy_override.empty()) {
        std::string v = a.question_policy_override;
        if (v == "timeout" && a.question_timeout_seconds_override > 0) {
            v += ":" + std::to_string(a.question_timeout_seconds_override);
        }
        argv.push_back("--question-policy=" + v);
    }
    if (a.dangerous) argv.push_back("-dangerous");

    // The spawned worker redirects its stdio to /dev/null before exec, so an
    // exec failure there is invisible. Reject an unusable path up front, while
    // stderr still reaches the user.
    std::error_code exe_ec;
    if (!fs::is_regular_file(fs::path(exe_path), exe_ec)) {
        std::cerr << "cannot locate the acecode executable to spawn: "
                  << exe_path << "\n";
        return 7;
    }

    auto child = spawn_detached(argv);
    if (child == 0) {
        std::cerr << "spawn_detached failed; check log\n";
        return 7;
    }
    // POSIX double-fork 时返回 -1 哨兵(中间进程已 reap),真正 worker pid 由
    // worker 自己写到 daemon.pid。指定 IP 时还需等待监听成功后发布的端口。
    const auto timeout = std::chrono::seconds(a.bind_override.empty() ? 5 : 30);
    auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        if (!a.bind_override.empty()) {
            const auto current = read_runtime_snapshot();
            if (child > 0 && !is_pid_alive(child)) break;
            if (!current.pid || (child > 0 && *current.pid != child) ||
                !current.guid || current.guid == snapshot.guid ||
                !current.heartbeat || current.heartbeat->guid != *current.guid ||
                current.listener_bind() != a.bind_override ||
                !validate_runtime_snapshot_for_reuse(current).reusable) continue;
            std::cout << "daemon started pid=" << *current.pid << " bind=" << current.listener_bind()
                      << "\nWeb UI: " << current.local_http_origin() << "/\n";
            return 0;
        }
        auto p = read_pid_file();
        auto port = read_port_file();
        if (p.has_value() && port.has_value() && is_pid_alive(*p)) {
            std::cout << "daemon started pid=" << *p << "\n";
            std::cout << "Web UI: "
                      << acecode::web::format_http_address(
                             acecode::web::kRemoteWebLoopbackBind, *port)
                      << "\n";
            return 0;
        }
    }
    std::cerr << "daemon failed to start";
    if (!a.bind_override.empty()) std::cerr << " with --bind=" << a.bind_override;
    std::cerr << "; check " << get_logs_dir() << "\n";
    return 8;
}

static int do_stop() {
    auto pid = read_pid_file();
    if (!pid.has_value()) {
        std::cerr << "no daemon running (no pid file)\n";
        return 1;
    }
    if (!is_pid_alive(*pid)) {
        std::cerr << "stale pid file (pid=" << *pid << " not alive); cleaning up\n";
        cleanup_runtime_files();
        return 0;
    }
    if (!terminate_pid(*pid, /*wait_ms=*/10000)) {
        std::cerr << "failed to terminate pid=" << *pid << " within 10s\n";
        return 9;
    }
    cleanup_runtime_files();
    std::cout << "daemon stopped (pid=" << *pid << ")\n";
    return 0;
}

static int do_status() {
    auto snapshot = read_runtime_snapshot();
    auto reuse = validate_runtime_snapshot_for_reuse(snapshot);

    if (!reuse.reusable || !snapshot.pid.has_value()) {
        std::cout << "no daemon running\n";
        if (!reuse.reason.empty()) {
            std::cout << "  reason: " << reuse.reason << "\n";
        }
        return 1;
    }

    std::cout << "daemon running\n"
              << "  pid:  " << *snapshot.pid << "\n";
    std::cout << "  bind: " << snapshot.listener_bind() << "\n";
    if (snapshot.port.has_value()) std::cout << "  port: " << *snapshot.port << "\n";
    if (snapshot.guid.has_value()) std::cout << "  guid: " << *snapshot.guid << "\n";
    if (snapshot.heartbeat.has_value()) {
        auto age_ms = now_unix_ms() - snapshot.heartbeat->timestamp_ms;
        std::cout << "  last_heartbeat_age_ms: " << age_ms << "\n";
    }
    return 0;
}

int run(const std::vector<std::string>& tokens, const std::string& exe_path) {
    Args a = parse(tokens);
    if (!a.error.empty()) {
        std::cerr << a.error << "\n\n";
        print_help(std::cerr);
        return 10;
    }
    if (a.sub == "help") {
        print_help(std::cout);
        return 0;
    }
    if (a.sub == "start" || a.sub == "foreground" || a.sub == "pair") {
        a.cwd_override = resolve_startup_cwd(a, acecode::current_path_utf8());
    }
    if ((a.sub == "stop" || a.sub == "status" || a.sub == "pair") && !a.run_dir_override.empty()) {
        acecode::set_run_dir_override(a.run_dir_override);
    }

    // argv[0] is only ever a hint: a POSIX shell passes the bare word the user
    // typed ("acecode" when it was found on PATH), and spawn_detached execv()s
    // argv[0] verbatim — execv never searches PATH, so a bare name resolves
    // against the current directory and the worker dies before it can log.
    // Ask the OS for our own image first (/proc/self/exe on Linux,
    // _NSGetExecutablePath on macOS, GetModuleFileName on Windows) and keep
    // argv[0] only as a last resort.
    std::string exe = current_executable_path();
    if (!exe.empty()) {
        std::error_code ec;
        const fs::path canonical = fs::weakly_canonical(fs::path(exe), ec);
        if (!ec) exe = canonical.string();
    }
    if (exe.empty()) exe = exe_path;
    if (a.sub != "stop" && a.sub != "status" && exe.empty()) {
        std::cerr << "cannot resolve current executable path\n";
        return 12;
    }

    if (a.sub == "foreground") return do_foreground(a, exe);
    if (a.sub == "start")      return do_start(a, exe);
    if (a.sub == "stop")       return do_stop();
    if (a.sub == "status")     return do_status();
    if (a.sub == "pair" || a.sub == "phones") {
#ifdef ACECODE_ENABLE_MOBILE_REMOTE
        if (a.sub == "pair") {
            return run_pair(a.cwd_override, [&a, &exe] { return do_start(a, exe); },
                            a.bind_override);
        }
        std::error_code ec;
        const auto folder = a.phones.size() < 2 || a.phones.front() != "add"
            ? path_from_utf8(acecode::current_path_utf8()) : fs::absolute(path_from_utf8(a.phones[1]), ec);
        if (!fs::is_directory(folder, ec)) {
            std::cerr << "not a folder: " << path_to_utf8(folder) << "\n";
            return 1;
        }
        return run_phones(a.phones, path_to_utf8(folder));
#else
        std::cerr << "this build has no phone connection\n";
        return 13;
#endif
    }

    std::cerr << "unknown subcommand: " << a.sub << "\n";
    return 10;
}

} // namespace acecode::daemon::cli
