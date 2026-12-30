#include "document_file.hpp"

#include "utils/scope_exit.hpp"
#include "utils/sha256.hpp"
#include "utils/uuid.hpp"
#include "utils/utf8_path.hpp"

#include <array>
#include <cerrno>
#include <cstdint>

#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#endif

namespace acecode::ooxml {

namespace {
namespace fs = std::filesystem;

std::error_code io_error() {
    return {errno ? errno : EIO, std::generic_category()};
}

std::FILE* open_staging_file(const fs::path& path) {
#ifdef _WIN32
    std::FILE* file = nullptr;
    _wfopen_s(&file, path.c_str(), L"wbx");
    return file;
#else
    const int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) return nullptr;
    if (auto* file = ::fdopen(fd, "wb")) return file;
    const int error = errno;
    ::close(fd);
    ::unlink(path.c_str());
    errno = error;
    return nullptr;
#endif
}

// 依次把每一段交给 take;打不开或读到一半出错返回 false。
template <typename Take>
bool read_chunks(const fs::path& path, const Take& take) {
    const auto file = open_document_file(path);
    if (!file) return false;
    std::array<char, 64 * 1024> chunk;
    while (const auto size = std::fread(chunk.data(), 1, chunk.size(), file.get())) take(chunk.data(), size);
    return std::ferror(file.get()) == 0;
}
} // namespace

DocumentFileHandle open_document_file(const fs::path& path) {
#ifdef _WIN32
    const HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return nullptr;
    const int fd = ::_open_osfhandle(reinterpret_cast<std::intptr_t>(handle), _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        ::CloseHandle(handle);
        return nullptr;
    }
    auto* const file = ::_fdopen(fd, "rb");
    if (!file) ::_close(fd);
#else
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return nullptr;
    auto* const file = ::fdopen(fd, "rb");
    if (!file) ::close(fd);
#endif
    return DocumentFileHandle(file);
}

std::optional<std::string> read_document_bytes(const fs::path& path) {
    std::string bytes;
    if (!read_chunks(path, [&bytes](const char* data, std::size_t size) { bytes.append(data, size); })) return std::nullopt;
    return bytes;
}

std::optional<std::string> hash_document_bytes(const fs::path& path) {
    Sha256 sha;
    const auto add = [&sha](const char* data, std::size_t size) { sha.update(reinterpret_cast<const unsigned char*>(data), size); };
    if (!read_chunks(path, add)) return std::nullopt;
    return sha.final_hex();
}

std::error_code write_document_file(const std::string& path, const std::string& bytes, DocumentFileMode mode,
                                    const std::function<bool()>& can_replace) {
    const auto target = path_from_utf8(path);
    const auto tmp = target.parent_path() / (".acecode-office-" + generate_uuid() + ".tmp");
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file(open_staging_file(tmp), &std::fclose);
    if (!file) return io_error();
    ScopeExit cleanup([&tmp, &file] {
        file.reset();
        std::error_code ignored;
        fs::remove(tmp, ignored);
    });
    if (std::fwrite(bytes.data(), 1, bytes.size(), file.get()) != bytes.size()) return io_error();
#ifndef _WIN32
    if (mode == DocumentFileMode::Replace) {
        struct stat original{};
        if (::stat(target.c_str(), &original) != 0 ||
            ::fchmod(::fileno(file.get()), original.st_mode & 0777) != 0) return io_error();
    }
#endif
    if (std::fclose(file.release()) != 0) return io_error();
#ifdef _WIN32
    // 页面定时查版本号、杀毒软件扫描都会占住文件几毫秒,等一下再换;一直占着的才算被别的程序打开。
    for (int left = 8;; --left) {
        if (mode == DocumentFileMode::Replace && can_replace && !can_replace()) {
            return std::make_error_code(std::errc::operation_canceled);
        }
        const bool installed = mode == DocumentFileMode::Create
            ? ::MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)
            : ::ReplaceFileW(target.c_str(), tmp.c_str(), nullptr, 0, nullptr, nullptr);
        if (installed) break;
        const auto error = ::GetLastError();
        const bool held = error == ERROR_SHARING_VIOLATION || error == ERROR_UNABLE_TO_REMOVE_REPLACED;
        if (!held || left == 0) return {static_cast<int>(error), std::system_category()};
        ::Sleep(25);
    }
#else
    if (mode == DocumentFileMode::Replace) {
        if (can_replace && !can_replace()) return std::make_error_code(std::errc::operation_canceled);
        if (::rename(tmp.c_str(), target.c_str()) != 0) return io_error();
    } else {
#if defined(__APPLE__)
        if (::renamex_np(tmp.c_str(), target.c_str(), RENAME_EXCL) != 0) return io_error();
#elif defined(__linux__) && defined(SYS_renameat2)
        if (::syscall(SYS_renameat2, AT_FDCWD, tmp.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) != 0) {
            if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) return io_error();
            if (::link(tmp.c_str(), target.c_str()) != 0) return io_error();
            return {}; // cleanup unlinks our staging name
        }
#else
        if (::link(tmp.c_str(), target.c_str()) != 0) return io_error();
        return {};
#endif
    }
#endif
    cleanup.release();
    return {};
}

} // namespace acecode::ooxml
