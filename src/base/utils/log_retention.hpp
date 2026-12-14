#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <system_error>
#include <utility>
#include <vector>

// 纯头文件实现:logger.hpp 会包含它,而有些目标只包含日志头、不链接基础库。
namespace acecode {

// 日志目录的清理规则。日志按天滚动,但以前从不删除,几个月下来能攒出几个 GB。
struct LogRetentionPolicy {
    // 最后修改时间早于这么久的日志删掉。排查问题用不到一个月以前的日志。
    std::chrono::hours max_age{24 * 30};
    // 剩下的日志总量超过这个数时,从最旧的开始删,直到降到上限以内。
    std::uint64_t max_total_bytes = 1024ull * 1024 * 1024;
    // 这段时间内写过的日志不因总量超限而删(可能正有进程在写)。
    std::chrono::hours keep_recent{24};
};

struct LogRetentionResult {
    std::size_t removed_files = 0;
    std::uint64_t removed_bytes = 0;
};

// 清理 directory 下(不递归)的 *.log 文件。出错的文件跳过,从不抛异常。
// 调用方可能正持有 Logger 的锁,所以这里不写日志。
inline LogRetentionResult prune_log_directory(
    const std::filesystem::path& directory,
    const LogRetentionPolicy& policy = {}) noexcept {
    namespace fs = std::filesystem;
    struct LogFile {
        fs::path path;
        fs::file_time_type modified;
        std::uint64_t bytes = 0;
    };
    LogRetentionResult result;
    try {
        const auto remove_log = [&result](const LogFile& file) {
            std::error_code remove_error;
            if (!fs::remove(file.path, remove_error) || remove_error) return false;
            ++result.removed_files;
            result.removed_bytes += file.bytes;
            return true;
        };
        std::vector<LogFile> kept;
        std::uint64_t total = 0;
        const auto now = fs::file_time_type::clock::now();

        std::error_code ec;
        for (fs::directory_iterator entry(directory, ec), end; !ec && entry != end;
             entry.increment(ec)) {
            std::error_code entry_ec;
            if (!entry->is_regular_file(entry_ec) || entry_ec) continue;
            if (entry->path().extension() != ".log") continue;
            LogFile file;
            file.path = entry->path();
            file.modified = entry->last_write_time(entry_ec);
            if (entry_ec) continue;
            const auto size = entry->file_size(entry_ec);
            if (entry_ec) continue;
            file.bytes = static_cast<std::uint64_t>(size);
            if (now - file.modified > policy.max_age && remove_log(file)) continue;
            total += file.bytes;
            kept.push_back(std::move(file));
        }

        if (total <= policy.max_total_bytes) return result;
        std::sort(kept.begin(), kept.end(),
                  [](const LogFile& a, const LogFile& b) {
                      return a.modified < b.modified;
                  });
        for (const auto& file : kept) {
            if (total <= policy.max_total_bytes) break;
            if (now - file.modified < policy.keep_recent) break;
            if (remove_log(file)) total -= file.bytes;
        }
    } catch (...) {
        // 清理是顺手做的事,任何失败都不能影响日志本身。
    }
    return result;
}

} // namespace acecode
