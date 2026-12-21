#include "session_directory_changes.hpp"

#include <mutex>
#include <string_view>
#include <unordered_map>

namespace acecode {

namespace {

struct ChangeLog {
    std::mutex mu;
    std::uint64_t next = 0;
    std::unordered_map<std::string, std::uint64_t> stamps;
};

ChangeLog& change_log() {
    static ChangeLog log;
    return log;
}

// 路径的最后一段,不管分隔符是哪一种、末尾有没有多余的分隔符。
std::string directory_name(std::string_view path) {
    while (!path.empty() && (path.back() == '/' || path.back() == '\\')) path.remove_suffix(1);
    const auto separator = path.find_last_of("/\\");
    if (separator != std::string_view::npos) path.remove_prefix(separator + 1);
    return std::string(path);
}

} // namespace

void note_session_directory_changed(const std::string& project_dir) {
    auto name = directory_name(project_dir);
    if (name.empty()) return;
    auto& log = change_log();
    std::lock_guard<std::mutex> lock(log.mu);
    log.stamps[std::move(name)] = ++log.next;
}

std::uint64_t session_directory_change_stamp(const std::string& project_dir) {
    const auto name = directory_name(project_dir);
    auto& log = change_log();
    std::lock_guard<std::mutex> lock(log.mu);
    const auto found = log.stamps.find(name);
    return found == log.stamps.end() ? 0 : found->second;
}

} // namespace acecode
