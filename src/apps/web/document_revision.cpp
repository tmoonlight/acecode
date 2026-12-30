#include "document_revision.hpp"

#include "ooxml/document_file.hpp"
#include "utils/utf8_path.hpp"

#include <chrono>
#include <map>
#include <mutex>
#include <system_error>

namespace acecode::web {
namespace {

std::optional<std::string> current_revision(const std::filesystem::path& path) {
    struct Entry {
        std::uintmax_t size = 0;
        std::filesystem::file_time_type modified;
        std::string revision;
    };
    static std::mutex mu;
    static std::map<std::string, Entry> cache;
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) return std::nullopt;
    const auto modified = std::filesystem::last_write_time(path, ec);
    if (ec) return std::nullopt;
    const auto key = path_to_utf8(path);
    {
        std::lock_guard<std::mutex> lock(mu);
        const auto found = cache.find(key);
        if (found != cache.end() && found->second.size == size && found->second.modified == modified) {
            return found->second.revision;
        }
    }
    auto revision = ooxml::hash_document_bytes(path);
    if (!revision) return std::nullopt;
    // 刚写过的文件可能在同一个时间刻度里再被写一次,两秒内的结果不缓存。
    if (std::filesystem::file_time_type::clock::now() - modified > std::chrono::seconds(2)) {
        std::lock_guard<std::mutex> lock(mu);
        if (cache.size() > 64) cache.clear();
        cache[key] = {size, modified, *revision};
    }
    return revision;
}

} // namespace

std::optional<std::string> document_revision(const std::filesystem::path& path) {
    return ooxml::settled([&path] { return current_revision(path); });
}

} // namespace acecode::web
