#include "terminal_sign_in.hpp"
#include "desktop_account.hpp"
#include "ipc/runtime_files.hpp"
#include "platform/locale.hpp"
#include "platform/open_url.hpp"
#include "utils/generated_file_names.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/text.hpp"
#include "utils/utf8_path.hpp"

#include <cpr/cpr.h>

#include <cstdlib>
#include <exception>
#include <iostream>

namespace acecode {
namespace {
struct Words {
    bool english;
    const char* operator()(const char* zh, const char* en) const { return english ? en : zh; }
};

// A browser started over SSH would open in front of nobody.
bool has_screen() {
    if (std::getenv("SSH_CONNECTION") || std::getenv("SSH_TTY")) return false;
#if defined(_WIN32) || defined(__APPLE__)
    return true;
#else
    return std::getenv("DISPLAY") || std::getenv("WAYLAND_DISPLAY");
#endif
}

std::string name_of(const nlohmann::json& state) {
    const auto& account = state.at("account");
    return account.is_object() ? account.value("username", std::string()) : std::string();
}

void greet(const DesktopAccount& account, const nlohmann::json& state, const SignInTerminal& terminal) {
    const Words say{terminal.english};
    const auto catalog = account.catalog();
    const auto count = catalog ? catalog->profiles.size() : 0;
    terminal.out << say(u8"已登录 ", "Signed in as ") << name_of(state);
    if (count) terminal.out << say(u8"，可用模型 ", ", models available: ") << count;
    else terminal.out << say(u8"，暂时取不到模型，稍后会再试", ". The models cannot be loaded yet, this will be tried again");
    terminal.out << std::endl;
}
} // namespace

SignInTerminal standard_terminal(const std::string& locale) {
    SignInTerminal terminal{std::cout,
        desktop::resolve_ui_locale(locale, desktop::detect_system_locale_tag()) == desktop::kLocaleEnUs,
        []() -> std::optional<std::string> {
            std::string line;
            if (std::getline(std::cin, line)) return line;
            std::cin.clear();
            return std::nullopt;
        }};
    if (has_screen()) terminal.open = [](const std::string& url) { open_url_in_browser(url); };
    return terminal;
}

bool sign_in(DesktopAccount& account, const SignInTerminal& terminal) {
    const Words say{terminal.english};
    auto& out = terminal.out;
    auto state = account.command("refresh");
    if (!account.signed_in()) {
        const auto page = account.terminal_page();
        out << say(u8"在浏览器里打开这个网址，登录后把页面上的授权码粘贴到这里。用别的设备打开也可以。",
                   "Open this address in a browser, sign in, then paste the code it shows here. Any device will do.")
            << "\n\n" << page << "\n\n";
        if (terminal.open) terminal.open(page);
        do {
            out << say(u8"授权码（直接回车取消）：", "Code (Enter alone cancels): ") << std::flush;
            const auto line = terminal.ask();
            const auto code = line ? utils::trim_ascii_copy(*line) : std::string();
            if (code.empty()) return false;
            try {
                if (!account.redeem(code))
                    out << say(u8"授权码不对或已过期。重新打开上面的网址，取一个新的。",
                               "This code is wrong or too old. Open the address again for a new one.") << std::endl;
            } catch (const std::exception& error) {
                LOG_WARN(std::string("[desktop-account] terminal sign-in failed: ") + error.what());
                out << say(u8"连不上账号服务。检查网络后再粘贴一次。",
                           "The account service cannot be reached. Check the network, then paste the code again.") << std::endl;
            }
        } while (!account.signed_in());
        state = account.command("status");
    }
    greet(account, state, terminal);
    return true;
}

bool sign_out(DesktopAccount& account, const SignInTerminal& terminal) {
    const Words say{terminal.english};
    const auto state = account.command("refresh");
    if (!account.signed_in()) {
        terminal.out << say(u8"没有登录。", "Nobody is signed in.") << std::endl;
        return true;
    }
    // A login that nobody confirmed so far is not ended, only forgotten.
    const bool done = !name_of(state).empty() && (account.command("logout"), !account.signed_in());
    terminal.out << (done ? say(u8"已退出登录。", "Signed out.")
                          : say(u8"连不上账号服务，没有退出登录。", "The account service cannot be reached. Still signed in.")) << std::endl;
    return done;
}

void announce_login() {
    const auto run = path_from_utf8(get_acecode_dir()) / "run";
    for (const auto& folder : {run, compatible_generated_path(run, "desktop-shared")}) {
        const auto snapshot = daemon::read_runtime_snapshot(path_to_utf8(folder));
        if (!daemon::validate_runtime_snapshot_for_reuse(snapshot).reusable) continue;
        // Account sync is loopback-only. A specific LAN listener refreshes
        // credentials itself. Never send its token to another local listener.
        const auto host = snapshot.connection_host();
        if (host != "::1" && host.rfind("127.", 0) != 0) continue;
        cpr::Post(cpr::Url{snapshot.local_http_origin() + "/api/desktop/account/sync"},
                  cpr::Redirect{false},
                  cpr::Header{{"X-ACECode-Token", *snapshot.token}, {"Content-Type", "application/json"}},
                  cpr::Body{"{}"}, cpr::Proxies{{"http", ""}, {"https", ""}}, cpr::Timeout{15000});
    }
}
} // namespace acecode
