#pragma once

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>

namespace acecode::ooxml {

enum class DocumentFileMode { Replace, Create };

// Stage a complete document on the destination filesystem. Create fails with
// file_exists if another writer acquired the name first. A replacement can be
// cancelled after staging, immediately before each install attempt.
std::error_code write_document_file(const std::string& path, const std::string& bytes, DocumentFileMode mode,
                                    const std::function<bool()>& can_replace = {});

struct DocumentFileCloser {
    void operator()(std::FILE* file) const noexcept { std::fclose(file); }
};
using DocumentFileHandle = std::unique_ptr<std::FILE, DocumentFileCloser>;

// 打开一份随时可能被整份替换的文件来读,打不开返回空。读 Office 文件都从这里打开,不要用 std::ifstream:
// 它在 Windows 上不允许别人改名和删除,替换进行的那几毫秒里必定打不开,自己开着时存盘的一方也换不上去。
// 打开之后文件被换掉也没关系,读到的仍是打开时那完整的一份。
DocumentFileHandle open_document_file(const std::filesystem::path& path);

// 整份内容。读不了返回 nullopt。
std::optional<std::string> read_document_bytes(const std::filesystem::path& path);
// 整份内容的 SHA-256,边读边算。读不了返回 nullopt。
std::optional<std::string> hash_document_bytes(const std::filesystem::path& path);

// 替换分两步,旧文件改名之后、新文件就位之前有一瞬间找不到或打不开(通常不到 1 毫秒)。
// attempt 的结果没通过 done 时等一下再试,最多多试 4 次,返回最后一次的结果。
template <typename Attempt, typename Done>
auto settled(const Attempt& attempt, const Done& done) {
    auto result = attempt();
    for (int left = 4; !done(result) && left > 0; --left) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        result = attempt();
    }
    return result;
}

template <typename Attempt>
auto settled(const Attempt& attempt) {
    return settled(attempt, [](const auto& result) { return static_cast<bool>(result); });
}

} // namespace acecode::ooxml
