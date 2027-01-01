#include "phones_cli.hpp"
#include "qr_code.hpp"
#include "terminal_account.hpp"
#include "config/config.hpp"
#include "ipc/runtime_files.hpp"
#include "platform/locale.hpp"
#include "platform/termination_signal.hpp"
#include "utils/generated_file_names.hpp"
#include "utils/paths.hpp"
#include "utils/scope_exit.hpp"
#include "utils/text.hpp"
#include "utils/utf8_path.hpp"
#include "workspace/workspace_registry.hpp"
#include <ace_host/local_pairing.hpp>
#include <cpr/cpr.h>
#include <algorithm>
#include <cstdint>
#include <ctime>
#include <iostream>
#include <thread>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace acecode::daemon {
namespace {
using namespace std::chrono_literals;
using namespace ace::mobile;
constexpr auto scope = Database::Scope::LocalNetwork;

struct Words {
    bool english;
    const char* operator()(const char* zh, const char* en) const { return english ? en : zh; }
};

std::string moment(int64_t seconds);

// Why there is no code to show, by the state the pairing reports.
std::string trouble(const Json& status, const Words& say) {
    const auto state = text(status,"state");
    if (state == "unavailable")
        return say(u8"连不上手机中继，请检查网络。日志在 ", "The phone relay cannot be reached. Check the network. Logs are in ") + get_logs_dir();
    if (state == "account")
        return say(u8"请先登录 ACECode 账号。桌面版开着时在桌面版里登录，没开就再运行一次 acecode daemon pair。",
                   "Sign in to ACECode first: in the desktop app while it is open, otherwise by running acecode daemon pair again.");
    if (state == "blocked") {
        const auto until = status.value("until",int64_t(0));
        return until ? say(u8"此账号的手机连接已被停用，恢复时间：", "Phone access of this account is suspended until ") + moment(until)
                     : std::string(say(u8"此账号的手机连接已被停用。", "Phone access of this account is suspended."));
    }
    if (state == "full") return say(u8"此账号连接的电脑已达上限。", "This account has reached its limit of connected computers.");
    if (state == "disabled") return say(u8"手机连接刚被关掉。", "Phone access was just switched off.");
    return say(u8"二维码已失效，别处打开了新的二维码。", "This code is void, a newer one was opened elsewhere.");
}

struct Phone { std::string ref; int64_t since; };
// In the order they were paired, which is how the list numbers them.
std::vector<Phone> paired(const LocalPairing& local) {
    std::vector<Phone> phones;
    for (const auto& row : local.devices()) phones.push_back({text(row,"ref"),row.at("since").get<int64_t>()});
    std::stable_sort(phones.begin(),phones.end(),[](const Phone& a, const Phone& b) { return a.since < b.since; });
    return phones;
}

std::string moment(int64_t seconds) {
    const auto time = static_cast<std::time_t>(seconds);
    std::tm local{};
#ifdef _WIN32
    ::localtime_s(&local,&time);
#else
    ::localtime_r(&time,&local);
#endif
    char buffer[32] = {};
    std::strftime(buffer,sizeof buffer,"%Y-%m-%d %H:%M",&local);
    return buffer;
}

std::string add_project(const std::string& home, const std::string& folder) {
    desktop::WorkspaceRegistry registry;
    return registry.register_new(path_to_utf8(path_from_utf8(home) / "projects"),folder).name;
}

enum class Host { None, Answers, Refuses, Unaware };
// What the daemon that keeps its runtime files in run_dir does with phones.
Host host_at(const std::string& run_dir) {
    const auto snapshot = read_runtime_snapshot(run_dir);
    if (!validate_runtime_snapshot_for_reuse(snapshot).reusable) return Host::None;
    const auto reply = cpr::Get(cpr::Url{"http://127.0.0.1:" + std::to_string(*snapshot.port) + "/api/health"},
                                cpr::Header{{"X-ACECode-Token",*snapshot.token}},
                                cpr::Proxies{{"http",""},{"https",""}},cpr::Timeout{3000});
    const auto health = Json::parse(reply.text,nullptr,false);
    const auto phones = health.is_object() ? text(health,"phones") : std::string();
    return phones == "on" ? Host::Answers : phones == "off" ? Host::Refuses : Host::Unaware;
}

// A Windows service has an account and a data directory of its own.
bool runs_as_service() {
#ifdef _WIN32
    RuntimeValidationOptions options;
    options.require_token = options.require_process_identity = false;
    return validate_runtime_files_for_reuse(path_to_utf8(path_from_utf8(resolve_data_dir(RunMode::Service)) / "run"),options).reusable;
#else
    return false;
#endif
}

bool on_screen() {
#ifdef _WIN32
    return ::_isatty(::_fileno(stdout)) != 0;
#else
    return ::isatty(STDOUT_FILENO) != 0;
#endif
}

std::pair<int, int> screen_size() {
#ifdef _WIN32
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!::GetConsoleScreenBufferInfo(::GetStdHandle(STD_OUTPUT_HANDLE),&info)) return {};
    return {info.srWindow.Right - info.srWindow.Left + 1,info.srWindow.Bottom - info.srWindow.Top + 1};
#else
    winsize size{};
    if (::ioctl(STDOUT_FILENO,TIOCGWINSZ,&size) != 0) return {};
    return {size.ws_col,size.ws_row};
#endif
}

PhoneTerminal terminal_here() {
    return {std::cout,get_acecode_dir(),
            desktop::resolve_ui_locale(load_config().ui.locale,desktop::detect_system_locale_tag()) == desktop::kLocaleEnUs,{},screen_size};
}

// Most likely mobile/ belongs to the account the daemon runs as.
int failed(const std::exception& error) {
    std::cerr << "acecode daemon: " << error.what() << " (" << get_acecode_dir() << ")\n";
    return 1;
}

// An exit code, or 0 when a daemon answers phones. desktop: it is the one of the window.
int find_host(const PhoneTerminal& terminal, const std::function<int()>& start, bool& desktop) {
    const Words say{terminal.english};
    const auto run = path_from_utf8(terminal.home) / "run";
    if (host_at(path_to_utf8(compatible_generated_path(run,"desktop-shared"))) == Host::Answers) {
        desktop = true;
        return 0;
    }
    switch (host_at(get_run_dir())) {
    case Host::Answers: return 0;
    case Host::Refuses:
        terminal.out << say(u8"后台是用 --yolo 启动的，不接手机。先运行 acecode daemon stop，再重试。",
                            "The daemon runs with --yolo and does not answer phones. Run acecode daemon stop, then try again.") << '\n';
        return 1;
    case Host::Unaware:
        terminal.out << say(u8"正在运行的后台不支持手机连接。先运行 acecode daemon stop，再重试。",
                            "The running daemon knows no phones. Run acecode daemon stop, then try again.") << '\n';
        return 1;
    case Host::None: break;
    }
    if (runs_as_service()) {
        terminal.out << say(u8"后台是以 Windows 服务运行的，还不支持手机连接。",
                            "The daemon runs as a Windows service, which does not support phones yet.") << '\n';
        return 1;
    }
    if (const int code = start()) return code;
    for (int i = 0; i < 100; ++i) {
        if (host_at(get_run_dir()) == Host::Answers) return 0;
        std::this_thread::sleep_for(200ms);
    }
    terminal.out << say(u8"后台没有就绪。日志在 ", "The daemon did not get ready. Logs are in ") << get_logs_dir() << '\n';
    return 1;
}
} // namespace

int sign_in(const PhoneTerminal& terminal, TerminalAccount& account, const std::function<std::optional<std::string>()>& ask) {
    const Words say{terminal.english};
    auto& out = terminal.out;
    out << say(u8"先登录 ACECode 账号。在任意一台设备的浏览器里打开这个网址，登录后把页面上的授权码粘贴回来：",
               "Sign in to ACECode first. Open this address in a browser on any device, then paste the code it shows:") << "\n\n";
    for (;;) {
        out << account.page() << "\n\n" << say(u8"授权码：", "Code: ") << std::flush;
        const auto line = ask();
        if (!line) return 1;
        if (account.redeem(utils::trim_ascii_copy(*line))) break;
        out << say(u8"授权码不对或已过期。请重新打开网址：", "This code is wrong or too old. Open the address again:") << "\n\n";
    }
    out << say(u8"已登录 ", "Signed in as ") << account.name() << std::endl;
    return 0;
}

int show_invitation(const PhoneTerminal& terminal) {
    const Words say{terminal.english};
    auto& out = terminal.out;
    Database db(terminal.home,scope);
    LocalPairing local(db);
    out << say(u8"正在连接手机中继…", "Connecting to the phone relay...") << std::endl;
    size_t drawn = 1; // Lines the next code replaces.
    for (;;) {
        const auto id = randomId();
        local.begin(id,true,now());
        auto expires = INT64_MAX;
        std::string state;
        Json status;
        for (;;) {
            status = local.status(id,{},now());
            state = text(status,"state");
            if (state == "paired") {
                out << say(u8"已配对。后台会继续运行，可以关掉这个终端。",
                           "Paired. The daemon keeps running, you can close this terminal.") << std::endl;
                return 0;
            }
            if (state == "qr") {
                const auto& invitation = status.at("invitation");
                expires = invitation.at("expires").get<int64_t>();
                const auto code = text(invitation,"code");
                const auto [columns, rows] = terminal.size ? terminal.size() : std::pair<int, int>();
                const auto lines = QrCode(code.empty() ? invitation.dump() : code).lines(columns,rows);
                std::string frame = "\x1b[" + std::to_string(drawn) + "A\x1b[J";
                for (const auto& line : lines) frame += line + "\n";
                out << frame << say(u8"用手机上的 ACECode 扫码配对，按 Ctrl+C 取消。",
                                    "Scan with ACECode on your phone, or press Ctrl+C to cancel.") << std::endl;
                drawn = lines.size() + 1;
            }
            if (state != "opening" && state != "qr" && state != "waiting") break;
            if (!terminal.pause(state == "opening" ? 200ms : 500ms)) {
                local.cancel(id);
                return 130;
            }
        }
        // Out of time: the next one. Void before that, another window shows a
        // newer code, and the two would go on replacing each other's.
        if (state == "expired" && now() >= expires) continue;
        local.cancel(id);
        out << trouble(status,say) << std::endl;
        return 1;
    }
}

int manage_phones(const PhoneTerminal& terminal, const std::vector<std::string>& arguments, const std::string& folder,
                  TerminalAccount& account) {
    const Words say{terminal.english};
    auto& out = terminal.out;
    const auto action = arguments.empty() ? std::string() : arguments.front();
    if (action == "add") {
        out << say(u8"手机上会出现项目 ", "The phone now shows the project ") << add_project(terminal.home,folder) << '\n';
        return 0;
    }
    if (!std::filesystem::is_regular_file(Database::file(terminal.home,scope))) {
        out << say(u8"还没有配对过手机。运行 acecode daemon pair 扫码配对。",
                   "No phone was paired yet. Run acecode daemon pair to scan a code.") << '\n';
        return action.empty() ? 0 : 1;
    }
    Database db(terminal.home,scope);
    LocalPairing local(db);
    if (action == "logout") {
        account.leave();
        out << say(u8"已退出登录，手机连不上了。", "Signed out, phones are cut.") << '\n';
        return 0;
    }
    if (action == "off") Grants(db).disable();
    if (action == "on") {
        // Opening a code is what switches it on. Nobody gets to see this one.
        const auto id = randomId();
        local.begin(id,true,now());
        local.cancel(id);
    }
    auto phones = paired(local);
    if (action == "remove") {
        const auto& wanted = arguments.at(1);
        const auto number = wanted.size() < 4 && wanted.find_first_not_of("0123456789") == std::string::npos ? std::stoul(wanted) : 0;
        if (!number || number > phones.size() || !local.revoke(phones[number - 1].ref)) {
            out << say(u8"没有这个编号的手机。", "There is no phone with this number.") << '\n';
            return 1;
        }
        phones = paired(local);
    }
    out << (flag(db.get("config"),"enabled") ? say(u8"手机连接已打开", "Phone access is on")
                                             : say(u8"手机连接已关闭", "Phone access is off")) << '\n';
    if (const auto name = account.name(); !name.empty()) out << say(u8"账号 ", "Account ") << name << '\n';
    for (size_t i = 0; i < phones.size(); ++i)
        out << "  " << i + 1 << "  " << say(u8"配对于 ", "paired ") << moment(phones[i].since) << '\n';
    if (phones.empty()) out << say(u8"  没有已配对的手机", "  No paired phones") << '\n';
    return 0;
}

int run_pair(const std::string& folder, const std::function<int()>& start) try {
    auto terminal = terminal_here();
    const Words say{terminal.english};
    // Whoever reads the code may control this computer. It belongs on a screen,
    // not in a file or the log of a script.
    if (!on_screen()) {
        std::cerr << say(u8"二维码只能显示在终端里。", "The code can only be shown in a terminal.") << '\n';
        return 1;
    }
#ifdef _WIN32
    const auto console = ::GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD before = 0;
    const bool known = ::GetConsoleMode(console,&before) != 0;
    if (known) ::SetConsoleMode(console,before | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    const ScopeExit restore([console,before,known] { if (known) ::SetConsoleMode(console,before); });
#endif
    bool desktop = false;
    if (const int code = find_host(terminal,start,desktop)) return code;
    add_project(terminal.home,folder);
    // The window signs in for itself.
    if (TerminalAccount account(terminal.home); !desktop && account.name().empty()) {
        const auto ask = [] {
            std::string line;
            return std::getline(std::cin,line) ? std::optional<std::string>(line) : std::nullopt;
        };
        if (const int code = sign_in(terminal,account,ask)) return code;
    }
    platform::TerminationSignal stop;
    stop.install_process_handlers();
    terminal.pause = [&stop](std::chrono::milliseconds time) { return !stop.wait_for(time); };
    return show_invitation(terminal);
} catch (const std::exception& error) {
    return failed(error);
}

int run_phones(const std::vector<std::string>& arguments, const std::string& folder) try {
    auto terminal = terminal_here();
    TerminalAccount account(terminal.home);
    return manage_phones(terminal,arguments,folder,account);
} catch (const std::exception& error) {
    return failed(error);
}
} // namespace acecode::daemon
