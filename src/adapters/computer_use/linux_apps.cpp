#include "linux_native.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <spawn.h>
#include <sys/stat.h>
#include <unistd.h>

extern char** environ;

namespace acecode::computer_use::linux_x11 {
namespace fs = std::filesystem;
namespace {
std::string trim(std::string value) {
    const auto not_space = [](unsigned char c) { return c != ' ' && c != '\t' && c != '\r' && c != '\n'; };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(), value.end());
    return value;
}

bool ends_with(std::string_view value, std::string_view suffix) {
    return value.size() >= suffix.size() && value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string resolve_executable(const std::string& name) {
    if (name.empty() || name.find('\0') != std::string::npos) return {};
    std::error_code error;
    if (name.find('/') != std::string::npos) {
        if (name.front() != '/') return {};
        const auto canonical = fs::canonical(name, error);
        if (error || !fs::is_regular_file(canonical, error) || access(canonical.c_str(), X_OK) != 0) return {};
        return canonical.string();
    }
    const char* path_env = std::getenv("PATH");
    if (!path_env || !*path_env) return {};
    std::istringstream paths(path_env);
    std::string directory;
    while (std::getline(paths, directory, ':')) {
        if (directory.empty()) continue;
        const auto candidate = fs::path(directory) / name;
        const auto canonical = fs::canonical(candidate, error);
        if (!error && fs::is_regular_file(canonical, error) && access(canonical.c_str(), X_OK) == 0)
            return canonical.string();
        error.clear();
    }
    return {};
}

std::vector<std::string> split_exec(const std::string& value) {
    std::vector<std::string> tokens;
    std::string current;
    bool active = false;
    char quote = 0;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (quote) {
            if (c == quote) { quote = 0; continue; }
            if (c == '\\' && quote == '"' && i + 1 < value.size()) { current.push_back(value[++i]); continue; }
            current.push_back(c);
            active = true;
            continue;
        }
        if (c == '"' || c == '\'') { quote = c; active = true; continue; }
        if (c == '\\' && i + 1 < value.size()) { current.push_back(value[++i]); active = true; continue; }
        if (c == ' ' || c == '\t') {
            if (active) { tokens.push_back(current); current.clear(); active = false; }
            continue;
        }
        current.push_back(c);
        active = true;
    }
    if (active) tokens.push_back(current);
    std::vector<std::string> filtered;
    for (auto& token : tokens) {
        std::string out;
        for (std::size_t i = 0; i < token.size(); ++i) {
            if (token[i] != '%') { out.push_back(token[i]); continue; }
            if (i + 1 >= token.size()) { out.push_back('%'); break; }
            const char code = token[++i];
            if (code == '%') out.push_back('%');
            // Desktop field codes (%f/%F/%u/%U/%d/%D/%n/%N/%i/%c/%k/%v/%m) are
            // intentionally omitted: model input never supplies URLs/files.
        }
        if (!out.empty()) filtered.push_back(std::move(out));
    }
    return filtered;
}

struct DesktopEntry {
    std::string id;
    std::string name;
    std::string executable;
};

std::vector<DesktopEntry> discover_desktop_entries(Clock::time_point deadline) {
    std::vector<fs::path> roots;
    const char* home = std::getenv("HOME");
    const auto add_path = [&](const std::string& dir) {
        if (!dir.empty()) roots.emplace_back(dir);
    };
    if (const char* data_home = std::getenv("XDG_DATA_HOME"); data_home && *data_home)
        add_path(std::string(data_home) + "/applications");
    else if (home && *home)
        add_path(std::string(home) + "/.local/share/applications");
    const char* data_dirs = std::getenv("XDG_DATA_DIRS");
    const std::string defaults = data_dirs && *data_dirs ? data_dirs : "/usr/local/share:/usr/share";
    std::istringstream directories(defaults);
    std::string directory;
    while (std::getline(directories, directory, ':'))
        if (!directory.empty()) add_path(directory + "/applications");
    if (home && *home) add_path(std::string(home) + "/.local/share/flatpak/exports/share/applications");
    add_path("/var/lib/flatpak/exports/share/applications");

    std::vector<fs::path> files;
    for (const auto& root : roots) {
        std::error_code error;
        if (!fs::is_directory(root, error)) continue;
        fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, error), end;
        for (; !error && it != end; it.increment(error)) {
            if (Clock::now() >= deadline || files.size() >= 2048) break;
            if (!it->is_regular_file(error) || it->path().extension() != ".desktop") continue;
            files.push_back(it->path());
            if (it.depth() >= 5) it.disable_recursion_pending();
        }
    }
    std::sort(files.begin(), files.end());
    std::map<std::string, DesktopEntry> entries;
    for (const auto& file : files) {
        if (Clock::now() >= deadline || entries.size() >= 2048) break;
        std::error_code error;
        const auto size = fs::file_size(file, error);
        if (error || size == 0 || size > 256 * 1024) continue;
        std::ifstream input(file);
        if (!input) continue;
        std::string line, section;
        std::map<std::string, std::string> values;
        while (std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && line.front() == '[' && line.back() == ']') {
                section = line.substr(1, line.size() - 2);
                continue;
            }
            if (section != "Desktop Entry") continue;
            if (line.empty() || line.front() == '#') continue;
            const auto equals = line.find('=');
            if (equals == std::string::npos) continue;
            values[trim(line.substr(0, equals))] = trim(line.substr(equals + 1));
        }
        if (values["Type"] != "Application") continue;
        if (values["NoDisplay"] == "true" || values["Hidden"] == "true" || values["Terminal"] == "true") continue;
        if (values["Exec"].empty() || values["Name"].empty()) continue;
        if (!values["TryExec"].empty() && resolve_executable(values["TryExec"]).empty()) continue;
        const auto tokens = split_exec(values["Exec"]);
        if (tokens.empty()) continue;
        auto executable = resolve_executable(tokens.front());
        if (executable.empty()) continue;
        auto generic = file.generic_string();
        std::string id = file.filename().string();
        const auto marker = generic.rfind("/applications/");
        if (marker != std::string::npos) id = generic.substr(marker + std::strlen("/applications/"));
        entries.emplace(executable, DesktopEntry{std::move(id), clean_utf8(values["Name"]), executable});
    }
    std::vector<DesktopEntry> result;
    result.reserve(entries.size());
    for (auto& item : entries) result.push_back(std::move(item.second));
    return result;
}
} // namespace

std::string process_executable(pid_t pid) {
    if (pid <= 0) return {};
    char buffer[4096];
    const auto path = "/proc/" + std::to_string(pid) + "/exe";
    const auto count = ::readlink(path.c_str(), buffer, sizeof(buffer) - 1);
    if (count <= 0) return {};
    std::string executable(buffer, static_cast<std::size_t>(count));
    constexpr std::string_view deleted = " (deleted)";
    if (ends_with(executable, deleted)) executable.erase(executable.size() - deleted.size());
    return clean_utf8(executable);
}

std::uint64_t process_start(pid_t pid) {
    if (pid <= 0) return 0;
    std::ifstream input("/proc/" + std::to_string(pid) + "/stat", std::ios::binary);
    if (!input) return 0;
    std::string stat;
    std::getline(input, stat);
    const auto close = stat.rfind(')');
    if (close == std::string::npos || close + 2 >= stat.size()) return 0;
    std::istringstream fields(stat.substr(close + 2));
    std::string token;
    for (int index = 0; index <= 19; ++index) {
        if (!(fields >> token)) return 0;
        if (index == 19) {
            try { return std::stoull(token); }
            catch (...) { return 0; }
        }
    }
    return 0;
}

json list_apps_from_windows(const std::vector<WindowInfo>& windows) {
    const auto discovered = discover_desktop_entries(Clock::now() + std::chrono::seconds(2));
    struct App {
        std::string name;
        std::string desktop_id;
        bool running = false;
        json windows = json::array();
    };
    std::map<std::string, App> apps;
    for (const auto& entry : discovered)
        apps.emplace(entry.executable, App{entry.name, entry.id, false, json::array()});
    for (const auto& window : windows) {
        if (window.executable.empty()) continue;
        auto it = apps.find(window.executable);
        if (it == apps.end()) {
            std::error_code error;
            auto name = fs::path(window.executable).filename().string();
            if (name.empty()) name = window.executable;
            it = apps.emplace(window.executable, App{name, {}, false, json::array()}).first;
        }
        it->second.running = true;
        it->second.windows.push_back(describe_json(window));
    }
    json output = json::array();
    for (auto& item : apps) {
        json entry{{"id", item.first}, {"executable_path", item.first},
            {"displayName", item.second.name}, {"isRunning", item.second.running},
            {"windows", std::move(item.second.windows)}};
        if (!item.second.desktop_id.empty()) entry["desktop_id"] = item.second.desktop_id;
        output.push_back(std::move(entry));
    }
    return {{"apps", std::move(output)}, {"installed_apps_available", true}};
}

json list_apps(X11State& state) {
    state.ensure_ok();
    return list_apps_from_windows(list_managed_windows(state));
}

json launch_app_desktop(const std::string& application, bool force_x11) {
    if (application.empty() || application.size() > 32768 ||
        application.find('\0') != std::string::npos)
        throw Error("invalid_application", "Specify an app id returned by computer_list_apps or an absolute executable path.");
    if (application.front() != '/' || application.find_first_of("\r\n") != std::string::npos)
        throw Error("invalid_application", "Use an exact app id from list_apps or an existing absolute executable path. Arguments and URL schemes are not accepted.");
    std::error_code error;
    const auto canonical = fs::canonical(application, error);
    if (error || !fs::is_regular_file(canonical, error) || access(canonical.c_str(), X_OK) != 0)
        throw Error("invalid_application", "Use an exact app id from list_apps or an existing absolute executable path.");
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    if (posix_spawn_file_actions_init(&actions) != 0) throw Error("launch_failed", "Could not prepare application launch.");
    struct CleanupActions {
        posix_spawn_file_actions_t* actions;
        ~CleanupActions() { posix_spawn_file_actions_destroy(actions); }
    } cleanup_actions{&actions};
    if (posix_spawnattr_init(&attributes) != 0) throw Error("launch_failed", "Could not prepare application launch.");
    struct CleanupAttributes {
        posix_spawnattr_t* attributes;
        ~CleanupAttributes() { posix_spawnattr_destroy(attributes); }
    } cleanup_attributes{&attributes};
    int result = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    if (!result) result = posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    if (!result) result = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    sigset_t defaults;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    sigaddset(&defaults, SIGCHLD);
    sigaddset(&defaults, SIGTERM);
    sigaddset(&defaults, SIGINT);
    short flags = POSIX_SPAWN_SETSIGDEF;
    if (!result) result = posix_spawnattr_setsigdefault(&attributes, &defaults);
#ifdef POSIX_SPAWN_SETSID
    flags |= POSIX_SPAWN_SETSID;
#endif
    if (!result) result = posix_spawnattr_setflags(&attributes, flags);
    std::string executable = canonical.string();
    char* const argv[] = {executable.data(), nullptr};
    std::map<std::string, std::string> environment;
    for (char** entry = environ; entry && *entry; ++entry) {
        const auto* equals = std::strchr(*entry, '=');
        if (!equals) continue;
        environment[std::string(*entry, static_cast<std::size_t>(equals - *entry))] = equals + 1;
    }
    // Encourage GTK/Firefox to expose their AT-SPI tree to Computer Use.
    environment["GNOME_ACCESSIBILITY"] = "1";
    environment.erase("NO_AT_BRIDGE");
    if (force_x11) {
        // The X11 backend only sees X11/XWayland windows. Force common toolkit
        // toolkits onto X11 so launched apps remain controllable there.
        const std::pair<const char*, const char*> x11_overrides[] = {
            {"QT_QPA_PLATFORM", "xcb"},
            {"GDK_BACKEND", "x11"},
            {"MOZ_ENABLE_WAYLAND", "0"},
            {"ELECTRON_OZONE_PLATFORM_HINT", "x11"},
            {"SDL_VIDEODRIVER", "x11"},
        };
        for (const auto& [key, value] : x11_overrides) environment[key] = value;
    }
    std::vector<std::string> environment_storage;
    environment_storage.reserve(environment.size());
    for (const auto& [key, value] : environment)
        environment_storage.push_back(key + "=" + value);
    std::vector<char*> envp;
    envp.reserve(environment_storage.size() + 1);
    for (auto& entry : environment_storage) envp.push_back(entry.data());
    envp.push_back(nullptr);
    pid_t pid = -1;
    if (!result) result = posix_spawn(&pid, executable.c_str(), &actions, &attributes, argv, envp.data());
    if (result != 0)
        throw Error("launch_failed", "Linux could not launch this application (" + std::string(std::strerror(result)) + ").");
    return {{"app", application}, {"pid", pid}, {"requires_observation", true}};
}

json launch_app(X11State& state, const std::string& application) {
    state.ensure_ok();
    return launch_app_desktop(application, true);
}
} // namespace acecode::computer_use::linux_x11
