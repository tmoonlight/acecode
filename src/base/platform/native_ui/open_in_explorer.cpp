#include "open_in_explorer.hpp"

#include "open_in_explorer_platform.hpp"
#include "utils/abandonable_call.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"
#include "utils/url_encoding.hpp"
#include "utils/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <system_error>
#include <utility>

#ifndef _WIN32
#  include <algorithm>
#  include <array>
#  include <cctype>
#  include <cerrno>
#  include <sys/types.h>
#  include <sys/wait.h>
#  include <thread>
#  include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace acecode::desktop {
namespace {

// 连不上的网络位置一次访问能卡 27 秒(实测),期间界面什么都不会发生。
constexpr auto kOpenDeadline = std::chrono::seconds(15);

bool is_digit(char ch) { return ch >= '0' && ch <= '9'; }

#ifdef _WIN32
bool is_drive_letter(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}
#endif

std::string trim_request(const std::string& text) {
    constexpr const char* spaces = " \t\r\n";
    const auto first = text.find_first_not_of(spaces);
    if (first == std::string::npos) return {};
    std::string out = text.substr(first, text.find_last_not_of(spaces) - first + 1);
    if (out.size() >= 2 && out.front() == out.back() &&
        (out.front() == '"' || out.front() == '\'' || out.front() == '`')) {
        out = out.substr(1, out.size() - 2);
    }
    return out;
}

// file:///C:/a%20b、file://server/share/x、file:///home/a。
std::string from_file_url(const std::string& text) {
    constexpr std::size_t kSchemeLength = 5;  // "file:"
    if (text.size() <= kSchemeLength) return text;
    for (std::size_t i = 0; i < kSchemeLength; ++i) {
        const char ch = text[i];
        const char lower = ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
        if (lower != "file:"[i]) return text;
    }
    std::string rest = text.substr(kSchemeLength);
    if (auto decoded = acecode::utils::percent_decode_path_segment(rest)) {
        rest = std::move(*decoded);
    }
    if (rest.rfind("//localhost/", 0) == 0) rest = "//" + rest.substr(11);
    if (rest.rfind("///", 0) == 0) rest = rest.substr(2);
#ifdef _WIN32
    if (rest.size() >= 3 && rest[0] == '/' && is_drive_letter(rest[1]) && rest[2] == ':') {
        rest = rest.substr(1);
    }
#endif
    return rest;
}

std::string expand_home(const std::string& text) {
    if (text.empty() || text[0] != '~') return text;
    if (text.size() > 1 && text[1] != '/' && text[1] != '\\') return text;
#ifdef _WIN32
    const std::string home = getenv_utf8("USERPROFILE");
#else
    const std::string home = getenv_utf8("HOME");
#endif
    return home.empty() ? text : home + text.substr(1);
}

#ifdef _WIN32
// 模型常把 Git Bash / WSL 里看到的写法原样写进回复:/c/Users/…、/mnt/c/Users/…、
// /cygdrive/c/…。单独的「C:」补成盘符根目录,否则指的是该盘的当前目录。
std::string from_posix_drive(const std::string& text) {
    for (const char* prefix : {"/mnt/", "/cygdrive/", "/"}) {
        const std::size_t length = std::strlen(prefix);
        if (text.size() <= length || text.compare(0, length, prefix) != 0) continue;
        if (!is_drive_letter(text[length])) continue;
        if (text.size() > length + 1 && text[length + 1] != '/') continue;
        const std::string tail = text.substr(length + 1);
        return std::string(1, text[length]) + ":" + (tail.empty() ? "/" : tail);
    }
    if (text.size() == 2 && is_drive_letter(text[0]) && text[1] == ':') return text + "/";
    return text;
}
#endif

// 去掉末尾的位置后缀:foo.cpp:12、foo.cpp:12:3、foo.md#L10、foo.md#L10-L20。
std::string strip_location_suffix(const std::string& text) {
    std::string out = text;
    if (const auto hash = out.rfind("#L"); hash != std::string::npos && hash > 0 &&
        hash + 2 < out.size() && is_digit(out[hash + 2]) &&
        out.find_first_not_of("0123456789-L", hash + 2) == std::string::npos) {
        out.erase(hash);
        return out;
    }
    for (int i = 0; i < 2; ++i) {
        const auto colon = out.rfind(':');
        if (colon == std::string::npos || colon < 2 || colon + 1 >= out.size() ||
            out.find_first_not_of("0123456789", colon + 1) != std::string::npos) {
            break;
        }
        out.erase(colon);
    }
    return out;
}

std::string normalize_request(const std::string& path_utf8) {
    std::string text = expand_home(from_file_url(trim_request(path_utf8)));
#ifdef _WIN32
    text = from_posix_drive(text);
#endif
    return text;
}

enum class PathState {
    Directory,
    Item,         // 普通文件、失效的链接、其它特殊文件:在所在文件夹里选中它
    Locked,       // 目录在,但没有权限看里面:直接打开只会弹「拒绝访问」,也改为选中它
    Missing,
    Denied,
    Unavailable,  // 网络位置或磁盘没有响应,再往上找只会每层各等一遍
};

PathState inspect(const fs::path& path) {
    const fs::path io_path = acecode::long_path_for_io(path);
    std::error_code ec;
    const auto status = fs::status(io_path, ec);
    if (fs::is_directory(status)) {
        std::error_code list_ec;
        const fs::directory_iterator probe(io_path, list_ec);
        return list_ec == std::errc::permission_denied ? PathState::Locked : PathState::Directory;
    }
    if (fs::exists(status)) return PathState::Item;
#ifdef _WIN32
    switch (ec.value()) {
        case 53:    // ERROR_BAD_NETPATH
        case 64:    // ERROR_NETNAME_DELETED
        case 67:    // ERROR_BAD_NET_NAME
        case 121:   // ERROR_SEM_TIMEOUT
        case 1231:  // ERROR_NETWORK_UNREACHABLE
        case 1232:  // ERROR_HOST_UNREACHABLE
            return PathState::Unavailable;
        default:
            break;
    }
#endif
    // 目标没了的符号链接 / 联接本身还在。
    std::error_code link_ec;
    if (fs::exists(fs::symlink_status(io_path, link_ec))) return PathState::Item;
    return ec == std::errc::permission_denied ? PathState::Denied : PathState::Missing;
}

bool is_root(const fs::path& path) { return path == path.root_path(); }

// 交给系统文件管理器的形态。规范化只为消掉 junction / 大小写差异,失败不致命:
// 没有列目录权限、虚拟盘等情况下 weakly_canonical 会报错,但位置本身能打开。
fs::path presentable(const fs::path& path, PathState state) {
    fs::path plain = path.lexically_normal();
    plain.make_preferred();
    if (plain.has_relative_path() && !plain.has_filename()) plain = plain.parent_path();
    if (!detail::file_manager_accepts_length(plain)) return plain;
    std::error_code ec;
    auto canonical = fs::weakly_canonical(plain, ec);
    if (ec || canonical.empty() || !detail::file_manager_accepts_length(canonical)) return plain;
    std::error_code exists_ec;
    const bool exists = state != PathState::Item
        ? fs::is_directory(canonical, exists_ec)
        : fs::exists(canonical, exists_ec);
    return exists ? canonical : plain;
}

OpenInExplorerTarget target_error(const char* code, const char* error) {
    OpenInExplorerTarget target;
    target.code = code;
    target.error = error;
    return target;
}

// 能直接打开就返回目标;太长又没有短名时返回空,由调用方往上找。
std::optional<OpenInExplorerTarget> showable_target(const fs::path& path, PathState state) {
    if (state == PathState::Missing || state == PathState::Denied ||
        state == PathState::Unavailable) {
        return std::nullopt;
    }
    fs::path shown = presentable(path, state);
    if (!detail::file_manager_accepts_length(shown)) {
        auto short_form = detail::short_form_for_file_manager(shown);
        if (!short_form) return std::nullopt;
        shown = std::move(*short_form);
    }
    OpenInExplorerTarget target;
    target.ok = true;
    target.path = std::move(shown);
    target.kind = state == PathState::Directory
        ? OpenInExplorerTargetKind::Directory
        : OpenInExplorerTargetKind::File;
    if (state == PathState::Locked) target.fallback = OpenInExplorerFallback::Unsupported;
    return target;
}

OpenInExplorerTarget nearest_existing_folder(const fs::path& path, PathState state) {
    auto fallback = state == PathState::Missing
        ? OpenInExplorerFallback::Missing
        : OpenInExplorerFallback::Unsupported;
    fs::path current = path;
    for (bool direct_parent = true;; direct_parent = false) {
        const fs::path parent = current.parent_path();
        if (parent.empty() || parent == current) break;
        current = parent;
        // 目标早就没了时跳到盘符根目录帮不上忙,不如说清楚找不到。
        if (is_root(current) && !direct_parent) break;
        const PathState parent_state = inspect(current);
        if (parent_state == PathState::Unavailable) {
            return target_error("unavailable", "location is not responding");
        }
        if (auto target = showable_target(current, parent_state)) {
            if (parent_state != PathState::Locked) target->fallback = fallback;
            return std::move(*target);
        }
        if (parent_state != PathState::Missing) fallback = OpenInExplorerFallback::Unsupported;
    }
    return target_error("not_found", "path and its parent folders do not exist");
}

OpenInExplorerResult open_resolved(const std::string& path_utf8,
                                   const OpenInExplorerLauncher& launch) {
    auto target = resolve_open_in_explorer_target(path_utf8);
    if (!target.ok) return {false, target.error, target.code, {}, {}};

    std::string error;
    bool launched = launch(target.path, target.kind, error);
    if (!launched && error != detail::kNoFileManagerWindow &&
        !is_root(target.path) && target.path.has_parent_path()) {
        const fs::path parent = target.path.parent_path();
        std::string parent_error;
        launched = launch(parent, OpenInExplorerTargetKind::Directory, parent_error);
        if (launched) {
            target.path = parent;
            if (target.fallback == OpenInExplorerFallback::None) {
                target.fallback = OpenInExplorerFallback::Unsupported;
            }
        }
    }
    if (!launched) {
        if (error.empty()) error = "failed to open path in file manager";
        const char* code = error == detail::kNoFileManagerWindow ? "no_window" : "launch_failed";
        return {false, error, code, {}, {}};
    }
    return {true, {}, {}, acecode::path_to_utf8(target.path), target.fallback};
}

// 整个过程放到自己的线程上限时等待。超时后线程照旧跑完,窗口晚到也会出现。
OpenInExplorerResult open_with_deadline(const std::string& path_utf8) {
    struct Pending {
        std::mutex mu;
        std::condition_variable cv;
        std::optional<OpenInExplorerResult> result;
    };
    auto pending = std::make_shared<Pending>();
    acecode::spawn_owned_detached("open_in_file_manager", [pending, path_utf8] {
        OpenInExplorerResult result;
        try {
            result = open_resolved(path_utf8, detail::launch_file_manager);
        } catch (const std::exception& e) {
            result = {false, e.what(), "launch_failed", {}, {}};
        } catch (...) {
            result = {false, "failed to open path in file manager", "launch_failed", {}, {}};
        }
        {
            std::lock_guard<std::mutex> lock(pending->mu);
            pending->result = std::move(result);
        }
        pending->cv.notify_all();
    });
    std::unique_lock<std::mutex> lock(pending->mu);
    if (!pending->cv.wait_for(lock, kOpenDeadline,
                              [&pending] { return pending->result.has_value(); })) {
        return {false, "file manager or location did not respond in time", "timeout", {}, {}};
    }
    return *pending->result;
}

const char* fallback_name(OpenInExplorerFallback fallback) {
    switch (fallback) {
        case OpenInExplorerFallback::Missing: return "missing";
        case OpenInExplorerFallback::Unsupported: return "unsupported";
        case OpenInExplorerFallback::None: break;
    }
    return "";
}

} // namespace

#ifndef _WIN32
namespace detail {
namespace {

#  ifdef __APPLE__
// `open <目录>` 会运行 .app 这类包,或把工程目录交给别的程序;这些只在上级文件夹里选中。
bool is_bundle_directory(const fs::path& path) {
    std::string extension = acecode::path_to_utf8(path.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    static constexpr std::array<const char*, 20> bundles{
        ".app", ".appex", ".action", ".bundle", ".component", ".framework", ".kext",
        ".mpkg", ".pkg", ".playground", ".plugin", ".prefpane", ".rtfd", ".saver",
        ".scptd", ".service", ".workflow", ".xcodeproj", ".xcworkspace", ".xpc"};
    return std::find(bundles.begin(), bundles.end(), extension) != bundles.end();
}
#  endif

// 打开器马上失败(没装、没有关联的程序)时能知道;超过这段时间还在跑就当已经接手。
constexpr auto kOpenerWait = std::chrono::milliseconds(1500);

} // namespace

bool launch_file_manager(const fs::path& path,
                         OpenInExplorerTargetKind kind,
                         std::string& error) {
#  ifdef __APPLE__
    const char* opener = "open";
    const bool reveal = kind == OpenInExplorerTargetKind::File || is_bundle_directory(path);
    const std::string native_path = acecode::path_to_utf8(path);
#  else
    const char* opener = "xdg-open";
    const std::string native_path = acecode::path_to_utf8(
        kind == OpenInExplorerTargetKind::File ? path.parent_path() : path);
#  endif
    const pid_t pid = ::fork();
    if (pid < 0) {
        error = "fork failed";
        return false;
    }
    if (pid == 0) {
#  ifdef __APPLE__
        if (reveal) {
            ::execlp(opener, opener, "-R", native_path.c_str(), static_cast<char*>(nullptr));
            ::_exit(127);
        }
#  endif
        ::execlp(opener, opener, native_path.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    const auto deadline = std::chrono::steady_clock::now() + kOpenerWait;
    for (;;) {
        int status = 0;
        const pid_t done = ::waitpid(pid, &status, WNOHANG);
        if (done == pid) {
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
            error = std::string(opener) + " failed: " +
                std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1);
            return false;
        }
        if (done < 0 && errno != EINTR) return true;
        if (std::chrono::steady_clock::now() >= deadline) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

bool file_manager_accepts_length(const fs::path&) { return true; }

std::optional<fs::path> short_form_for_file_manager(const fs::path&) { return std::nullopt; }

} // namespace detail
#endif

FileManagerWindowAction decide_file_manager_window_action(
    std::uintptr_t foreground_before,
    std::uintptr_t foreground_now,
    std::uintptr_t opened_window) {
    if (opened_window == 0 || foreground_now == opened_window) {
        return FileManagerWindowAction::None;
    }
    // 切换前台的瞬间 GetForegroundWindow 可能是 0,按「还没人接手」处理。
    if (foreground_now == 0 || foreground_now == foreground_before) {
        return FileManagerWindowAction::Raise;
    }
    return FileManagerWindowAction::None;
}

OpenInExplorerTarget resolve_open_in_explorer_target(const std::string& path_utf8) {
    const std::string text = normalize_request(path_utf8);
    if (text.empty()) return target_error("invalid_path", "path required");
    fs::path path = acecode::path_from_utf8(text);
    if (!path.is_absolute()) return target_error("invalid_path", "path must be absolute");

    PathState state = inspect(path);
    if (state == PathState::Missing) {
        // 名字里本来就可以有 #、:(非 Windows),所以原样找不到才去掉行号再找。
        const std::string stripped = strip_location_suffix(text);
        if (stripped != text) {
            path = acecode::path_from_utf8(stripped);
            state = inspect(path);
        }
    }
    if (state == PathState::Unavailable) {
        return target_error("unavailable", "location is not responding");
    }
    if (auto target = showable_target(path, state)) return std::move(*target);
    path = path.lexically_normal();
    if (path.has_relative_path() && !path.has_filename()) path = path.parent_path();
    return nearest_existing_folder(path, state);
}

OpenInExplorerResult open_path_in_file_manager(
    const std::string& path_utf8,
    OpenInExplorerLauncher launcher) {
    // 注入的 launcher 可能引用调用方的局部变量,只能就地执行。
    const auto result = launcher ? open_resolved(path_utf8, launcher)
                                 : open_with_deadline(path_utf8);
    if (!result.ok) {
        LOG_WARN("[open-folder] failed code=" + result.code + " error=" + result.error +
                 " path=" + acecode::ensure_utf8(path_utf8));
    } else if (result.fallback != OpenInExplorerFallback::None) {
        LOG_INFO(std::string("[open-folder] opened parent, reason=") +
                 fallback_name(result.fallback) + " path=" + acecode::ensure_utf8(path_utf8) +
                 " opened=" + result.opened_path);
    }
    return result;
}

std::string open_in_explorer_response_json(const OpenInExplorerResult& result) {
    nlohmann::json body;
    body["ok"] = result.ok;
    if (result.ok) {
        body["path"] = result.opened_path;
        if (result.fallback != OpenInExplorerFallback::None) {
            body["fallback"] = fallback_name(result.fallback);
        }
    } else {
        body["code"] = result.code;
        body["error"] = result.error;
    }
    return body.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

} // namespace acecode::desktop
