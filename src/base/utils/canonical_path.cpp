#include "canonical_path.hpp"

#ifdef _WIN32
#include "encoding.hpp"
#include "utf8_path.hpp"

#include <windows.h>
#endif

namespace acecode {

namespace fs = std::filesystem;

#ifdef _WIN32
namespace {

fs::path folder_of(const fs::path& file, std::error_code& ec) {
    const auto full = fs::absolute(file, ec);
    return ec ? fs::path{} : fs::weakly_canonical(full.parent_path(), ec);
}

bool same_name(const fs::path& a, const fs::path& b) {
    return ::CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

} // namespace

fs::path canonical_file_path(const fs::path& path, std::error_code& ec) {
    // 文件的符号链接先自己走完:读链接不用打开它指向的文件,那个文件正被替换时也走得到。交给系统走,打不开目标就停在链接上。
    fs::path file = path;
    bool directory = false;
    for (int hops = 0; hops < 16; ++hops) {
        const DWORD attributes = ::GetFileAttributesW(long_path_for_io(file).c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) break;
        directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (directory || !(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) break;
        std::error_code failed;
        const auto target = fs::read_symlink(long_path_for_io(file), failed);
        if (failed) break; // 云端文件之类也是重解析点,不是链接
        const auto folder = folder_of(file, failed);
        if (failed) break;
        file = folder / target; // 绝对的目标会整个换掉 folder
    }

    auto resolved = fs::weakly_canonical(file, ec);
    const auto asked = file.lexically_normal().filename();
    if (ec || directory || asked.empty()) return resolved;
    std::error_code failed;
    const auto folder = folder_of(file, failed);
    if (failed || (resolved.parent_path() == folder && same_name(resolved.filename(), asked))) return resolved;

    // 不是要找的位置:用的是 8.3 短名,或者打开之后文件被改名挪走了。以文件夹里现在叫这个名字的那一条为准。
    WIN32_FIND_DATAW entry;
    const HANDLE search = ::FindFirstFileW(long_path_for_io(file).c_str(), &entry);
    if (search != INVALID_HANDLE_VALUE) {
        ::FindClose(search);
        return folder / entry.cFileName;
    }
    // 旧文件挪走了、新文件还没就位,位置仍是问的这一个。别的错误是问法本身查不了(book.xlsx::$DATA)。
    return ::GetLastError() == ERROR_FILE_NOT_FOUND ? folder / asked : resolved;
}

std::string file_lock_key(const std::string& canonical_path) {
    auto key = utf8_to_wide(canonical_path);
    const int size = static_cast<int>(key.size());
    ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, key.data(), size, key.data(), size, nullptr, nullptr, 0);
    return wide_to_utf8(key);
}
#else
fs::path canonical_file_path(const fs::path& path, std::error_code& ec) {
    return fs::weakly_canonical(path, ec); // 按路径逐级查,不经过打开的文件,没有上面的问题
}

std::string file_lock_key(const std::string& canonical_path) { return canonical_path; }
#endif

} // namespace acecode
