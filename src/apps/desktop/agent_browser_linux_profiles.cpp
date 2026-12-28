#include "agent_browser_linux_profiles.hpp"

#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <utility>
#include <vector>

namespace acecode::desktop {
namespace {

constexpr const char kSharedPrefix[] = "acecode-browser-shared-";
constexpr const char kUntilQuitPrefix[] = "acecode-browser-until-quit-";
constexpr const char kRemovedPrefix[] = "acecode-browser-removed-";

// 关掉会盖在网页上的提示(翻译、保存密码、自动填写),开发者工具用单独的窗口,不查网站
// 信誉(与另外两个平台一致,docs/agent-browser.md)。命令行没有对应的可靠开关。
constexpr const char kPreferences[] = R"({
"translate":{"enabled":false},
"credentials_enable_service":false,
"credentials_enable_autosignin":false,
"profile":{"password_manager_enabled":false},
"autofill":{"profile_enabled":false,"credit_card_enabled":false},
"safebrowsing":{"enabled":false},
"devtools":{"preferences":{"currentDockState":"\"undocked\""}}
})";

std::string prefix_of(const AgentBrowserCookieStoreKey& key) {
    switch (key.kind) {
    case AgentBrowserCookieStoreKind::UntilQuit: return kUntilQuitPrefix;
    case AgentBrowserCookieStoreKind::Session:
        return "acecode-browser-" + agent_browser_session_profile_name(key.session_id) + "-";
    case AgentBrowserCookieStoreKind::Shared: break;
    }
    return kSharedPrefix;
}

struct ProfileDirectory {
    std::filesystem::path path;
    std::string prefix;
    int number = 0;
};

// 只认「acecode-browser-…-<序号>」,别的目录(界面自己的 Default 等)一律不碰。
std::vector<ProfileDirectory> list_directories(const std::filesystem::path& root) {
    std::vector<ProfileDirectory> found;
    std::error_code error;
    for (std::filesystem::directory_iterator it(root, error), end; !error && it != end;
         it.increment(error)) {
        std::error_code ignored;
        if (!it->is_directory(ignored) || it->is_symlink(ignored)) continue;
        const std::string name = path_to_utf8(it->path().filename());
        if (name.rfind("acecode-browser-", 0) != 0) continue;
        const auto digits = name.find_last_not_of("0123456789") + 1;
        if (digits == name.size() || name.size() - digits > 9 || name[digits - 1] != '-') continue;
        found.push_back({it->path(), name.substr(0, digits), std::stoi(name.substr(digits))});
    }
    return found;
}

} // namespace

AgentBrowserLinuxProfiles::AgentBrowserLinuxProfiles(std::filesystem::path user_data_dir)
    : root_(std::move(user_data_dir)) {}

std::string AgentBrowserLinuxProfiles::directory(const AgentBrowserCookieStoreKey& key) {
    const std::string prefix = prefix_of(key);
    int current = 0;
    for (const auto& item : list_directories(root_)) {
        if (item.prefix == prefix) current = std::max(current, item.number);
    }
    const int first_usable = std::max(first_usable_[prefix], 1);
    if (current >= first_usable) return prefix + std::to_string(current);
    const std::string name = prefix + std::to_string(first_usable);
    std::error_code error;
    std::filesystem::create_directories(root_ / name, error);
    std::ofstream file(root_ / name / "Preferences", std::ios::binary);
    file << kPreferences;
    if (error || !file.flush()) {
        LOG_ERROR("[agent-browser] failed to create " + path_to_utf8(root_ / name));
        return {};
    }
    return name;
}

bool AgentBrowserLinuxProfiles::exists(const AgentBrowserCookieStoreKey& key) const {
    const auto directories = list_directories(root_);
    return std::any_of(directories.begin(), directories.end(),
                       [prefix = prefix_of(key)](const ProfileDirectory& item) {
                           return item.prefix == prefix;
                       });
}

void AgentBrowserLinuxProfiles::clear(const AgentBrowserCookieStoreKey& key) {
    const std::string prefix = prefix_of(key);
    for (const auto& item : list_directories(root_)) {
        if (item.prefix != prefix) continue;
        auto& first_usable = first_usable_[prefix];
        first_usable = std::max(first_usable, item.number + 1);
    }
    remove_stale();
}

void AgentBrowserLinuxProfiles::remove_stale() {
    for (const auto& item : list_directories(root_)) {
        const auto first_usable = first_usable_.find(item.prefix);
        if (first_usable != first_usable_.end() && item.number < first_usable->second) {
            remove(item.path);
        }
    }
}

void AgentBrowserLinuxProfiles::remove_leftovers() {
    const auto directories = list_directories(root_);
    for (const auto& item : directories) {
        const bool replaced = std::any_of(directories.begin(), directories.end(),
            [&item](const ProfileDirectory& other) {
                return other.prefix == item.prefix && other.number > item.number;
            });
        if (replaced || item.prefix == kUntilQuitPrefix || item.prefix == kRemovedPrefix) {
            remove(item.path);
        }
    }
}

void AgentBrowserLinuxProfiles::remove(const std::filesystem::path& directory) {
    // 浏览器可能正往里面写,一边写一边删会删不净。先改名,让它按原路径找不到。
    std::error_code error;
    auto target = directory;
    for (int number = 1; number < 1000; ++number) {
        const auto renamed = root_ / (kRemovedPrefix + std::to_string(number));
        std::error_code ignored;
        if (std::filesystem::exists(renamed, ignored)) continue;
        std::filesystem::rename(directory, renamed, error);
        if (!error) target = renamed;
        break;
    }
    std::filesystem::remove_all(target, error);
    if (error) {
        LOG_WARN("[agent-browser] failed to remove " + path_to_utf8(target) + ": " + error.message());
    }
}

} // namespace acecode::desktop
