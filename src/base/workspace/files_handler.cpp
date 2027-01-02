#include "files_handler.hpp"

#include "utils/canonical_path.hpp"
#include "utils/encoding.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace acecode::web {

namespace fs = std::filesystem;

namespace {

// 把 path 字符串归一到比较友好的形式:
//   - lexically_normal + generic_string(forward slash)
//   - 剥 trailing '/'(若不是 root)
//   - Windows 上转 lowercase(NTFS / FAT 都 case-insensitive,且 `D:\acetest`
//     vs `d:\acetest` 是同一目录;current_path / desktop bridge 报告的盘符大小写
//     不一致是常见坑)
std::string normalize_path_for_compare(const std::string& s) {
#ifdef _WIN32
    fs::path path(acecode::utf8_to_wide(s));
#else
    fs::path path(s);
#endif
    std::string out;
#ifdef _WIN32
    out = acecode::wide_to_utf8(path.lexically_normal().generic_wstring());
#else
    out = path.lexically_normal().generic_string();
#endif
    if (out.size() > 1 && out.back() == '/') out.pop_back();
#ifdef _WIN32
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
#endif
    return out;
}

fs::path path_from_utf8(const std::string& s) {
#ifdef _WIN32
    return fs::path(acecode::utf8_to_wide(s));
#else
    return fs::path(s);
#endif
}

std::string path_to_utf8_generic(const fs::path& p) {
    auto normalized = p.lexically_normal();
#ifdef _WIN32
    return acecode::wide_to_utf8(normalized.generic_wstring());
#else
    return normalized.generic_string();
#endif
}

// 噪音目录黑名单 — 始终过滤,与 show_hidden 无关。
// 选择标准:1) 体积大(node_modules 几万项)2) 内容用户不应通过 web UI 浏览(.git
// 元数据)3) 通用编译产物(dist/build/target)。.gitignore 解析延后,见 design.md。
constexpr std::array<const char*, 10> NOISE_DIRS = {
    ".git", "node_modules", "dist", "build", "__pycache__",
    ".venv", "venv", "target", ".next", ".cache",
};

constexpr std::uint64_t kMaxPreviewBytes = 5ull * 1024 * 1024; // 5 MiB
constexpr std::size_t kBinarySniffBytes = 512;

bool is_noise_dir(const std::string& name) {
    for (const auto* n : NOISE_DIRS) {
        if (name == n) return true;
    }
    return false;
}

bool is_hidden(const std::string& name) {
    return !name.empty() && name.front() == '.';
}

#ifdef _WIN32
bool is_windows_reparse_directory(const fs::path& path) {
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY);
}
#endif

// path 是做文件 IO 用的形态(见 io_path)。
bool is_linked_directory(const fs::path& path) {
#ifdef _WIN32
    // Windows 的 mklink /J junction 不一定被 std::filesystem 归类为 symlink,
    // 但文件属性会带 REPARSE_POINT + DIRECTORY。统一跳过这类目录。
    if (is_windows_reparse_directory(path)) return true;
#endif

    std::error_code ec;
    auto st = fs::symlink_status(path, ec);
    if (ec || !fs::is_symlink(st)) return false;

    std::error_code dir_ec;
    return fs::is_directory(path, dir_ec) && !dir_ec;
}

// 文件 IO 用的形态:绝对路径超过 Windows 普通形态的长度时加 `\\?\` 前缀,深层目录才列得出、
// 读得到(ACECode 不是 longPathAware 程序)。只给文件系统调用,不进返回给前端的路径。
fs::path io_path(const fs::path& path) {
    return acecode::long_path_for_io(path);
}

// 把 fs::path 归一成 forward-slash 字符串(跨平台,前端拼 URL 用)。
std::string to_forward_slash(const fs::path& p) {
    return path_to_utf8_generic(p);
}

// fs::file_time_type → unix epoch ms。C++17 没有标准转换,用 chrono::clock_cast
// 不可移植,这里走 file_time_type::clock::now() + system_clock::now() 的偏移。
std::int64_t file_time_to_unix_ms(fs::file_time_type ftime) {
    using namespace std::chrono;
    auto ftime_now   = fs::file_time_type::clock::now();
    auto sysclock_now = system_clock::now();
    auto delta = ftime - ftime_now;
    auto sys_time = sysclock_now + duration_cast<system_clock::duration>(delta);
    return duration_cast<milliseconds>(sys_time.time_since_epoch()).count();
}

} // namespace

std::variant<fs::path, FileError>
validate_path_within(const std::string& cwd,
                     const std::string& path,
                     const std::vector<std::string>& allowed_cwds) {
    // 1) cwd 必须 ∈ allowed_cwds(归一比较,容错 trailing slash / 反斜杠 /
    //    Windows 盘符大小写)
    auto cwd_norm = normalize_path_for_compare(cwd);
    bool found = false;
    for (const auto& allow : allowed_cwds) {
        if (normalize_path_for_compare(allow) == cwd_norm) {
            found = true; break;
        }
    }
    if (!found) {
        return FileError{FileErrorKind::UnknownWorkspace, 0,
                         "cwd '" + cwd + "' not in allowed list"};
    }

    // 2) 拼接 + 规整(不要求路径存在,允许部分不存在前缀)
    fs::path abs_cwd;
    fs::path abs_target;
    {
        std::error_code ec;
        abs_cwd = fs::weakly_canonical(path_from_utf8(cwd), ec);
        if (ec) abs_cwd = path_from_utf8(cwd).lexically_normal();
    }
    {
        std::error_code ec;
        fs::path joined = path.empty() ? abs_cwd : (abs_cwd / path_from_utf8(path));
        abs_target = canonical_file_path(joined, ec);
        if (ec) abs_target = joined.lexically_normal();
    }

    // 3) prefix 比较 — 走同样的归一(forward slash + 大小写)
    auto cwd_cmp    = normalize_path_for_compare(path_to_utf8_generic(abs_cwd));
    auto target_cmp = normalize_path_for_compare(path_to_utf8_generic(abs_target));
    if (target_cmp == cwd_cmp) return abs_target;
    if (cwd_cmp.empty() || cwd_cmp.back() != '/') cwd_cmp += '/';
    if (target_cmp.rfind(cwd_cmp, 0) != 0) {
        return FileError{FileErrorKind::PathOutsideWorkspace, 0,
                         "path '" + path + "' escapes cwd"};
    }
    return abs_target;
}

std::variant<fs::path, FileError>
resolve_preview_path(const std::string& cwd,
                     const std::string& path) {
    const fs::path cwd_path = path_from_utf8(cwd);
    if (!cwd_path.is_absolute()) {
        return FileError{FileErrorKind::PathOutsideWorkspace, 0,
                         "preview cwd must be absolute"};
    }

    const fs::path requested = path_from_utf8(path);
    const fs::path joined = requested.is_absolute()
        ? requested
        : (cwd_path / requested);

    std::error_code ec;
    fs::path abs_target = canonical_file_path(joined, ec);
    if (ec) abs_target = joined.lexically_normal();
    if (!abs_target.is_absolute()) {
        return FileError{FileErrorKind::PathOutsideWorkspace, 0,
                         "preview target must be absolute"};
    }
    return abs_target;
}

std::variant<fs::path, FileError>
resolve_editable_path(const std::string& cwd,
                      const std::string& path,
                      const std::vector<std::string>& allowed_cwds) {
    auto resolved = resolve_preview_path(cwd, path);
    if (std::holds_alternative<FileError>(resolved)) return resolved;
    const fs::path target = std::get<fs::path>(resolved);
    const std::string target_cmp = normalize_path_for_compare(path_to_utf8_generic(target));

    const auto inside = [&target_cmp](const fs::path& root) {
        std::string root_cmp = normalize_path_for_compare(path_to_utf8_generic(root));
        if (root_cmp.empty()) return false;
        if (target_cmp == root_cmp) return true;
        if (root_cmp.back() != '/') root_cmp += '/';
        return target_cmp.rfind(root_cmp, 0) == 0;
    };
    // 先按字面比较(常见情况,不碰磁盘);对不上再把根也 canonical 一遍,
    // 认出 junction / 符号链接 / 8.3 短名这类同一目录的另一种写法。
    for (const auto& allow : allowed_cwds) {
        if (!allow.empty() && inside(path_from_utf8(allow).lexically_normal())) return target;
    }
    for (const auto& allow : allowed_cwds) {
        if (allow.empty()) continue;
        std::error_code ec;
        const fs::path root = fs::weakly_canonical(path_from_utf8(allow), ec);
        if (!ec && root.is_absolute() && inside(root)) return target;
    }
    return FileError{FileErrorKind::UnknownWorkspace, 0,
                     "path '" + path + "' is not inside a registered workspace"};
}

std::variant<std::vector<FileEntry>, FileError>
list_directory(const fs::path& abs_dir,
               const fs::path& abs_cwd,
               bool show_hidden,
               bool show_noise,
               std::size_t limit) {
    const fs::path dir_io = io_path(abs_dir);
    std::error_code ec;
    if (!fs::exists(dir_io, ec) || ec) {
        return FileError{FileErrorKind::NotFound, 0, "directory not found"};
    }
    if (!fs::is_directory(dir_io, ec) || ec) {
        return FileError{FileErrorKind::NotFound, 0, "not a directory"};
    }

    // 条目相对 cwd 的路径(供前端拼回 URL)= 目录相对 cwd 的路径 + 条目名。按目录算一次:
    // 逐条 fs::relative 要逐条查盘,超长路径上也查不了。
    fs::path rel_dir = fs::relative(abs_dir, abs_cwd, ec);
    if (ec || rel_dir.empty()) {
        // relative 失败 → 用 lexically_relative fallback(不查盘)
        ec.clear();
        rel_dir = abs_dir.lexically_relative(abs_cwd);
    }
    if (rel_dir == fs::path(".")) rel_dir.clear();

    std::vector<FileEntry> out;
    out.reserve(64);

    fs::directory_iterator it(dir_io, ec);
    if (ec) return FileError{FileErrorKind::IoError, 0, ec.message()};
    fs::directory_iterator end;
    for (; it != end && out.size() < limit; it.increment(ec)) {
        if (ec) break; // 单项错误不致命,跳出循环返回已收集
        const fs::path filename = it->path().filename();
        std::string name = path_to_utf8_generic(filename);
        if (name.empty()) continue;
        // 目录本身不长、加上条目名才超长时,迭代器给的路径没有前缀,条目要单独换成 IO 形态。
        const fs::path entry_io = io_path(abs_dir / filename);

        // noise 黑名单永远过滤
        if (!show_noise && is_noise_dir(name)) continue;
        // 隐藏文件按 show_hidden 决定
        if (!show_hidden && is_hidden(name)) continue;
        // 软连接目录不展示。否则点击后 validate_path_within 会解析到真实目标,
        // 若目标在 workspace 外就会返回 400,体验上像文件树坏了。
        if (is_linked_directory(entry_io)) continue;

        FileEntry e;
        e.name = name;
        e.path = to_forward_slash(rel_dir.empty() ? filename : rel_dir / filename);

        // 绝对路径超过普通形态的长度时,不走 IO 形态的 stat 会失败,目录就被当成「文件」。
        std::error_code stat_ec;
        bool is_dir = fs::is_directory(entry_io, stat_ec);
        e.kind = is_dir ? "dir" : "file";
        if (!is_dir) {
            auto sz = fs::file_size(entry_io, stat_ec);
            if (!stat_ec) e.size = static_cast<std::uint64_t>(sz);
        }
        auto ftime = fs::last_write_time(entry_io, stat_ec);
        if (!stat_ec) e.modified_ms = file_time_to_unix_ms(ftime);

        out.push_back(std::move(e));
    }

    // 排序:dir 优先,然后 name 字典序(case-sensitive,与文件系统一致)
    std::sort(out.begin(), out.end(), [](const FileEntry& a, const FileEntry& b) {
        if (a.kind != b.kind) return a.kind == "dir";
        return a.name < b.name;
    });

    return out;
}

std::variant<std::string, FileError>
read_file_content(const fs::path& abs_path, bool check_only) {
    const fs::path abs_file = io_path(abs_path);
    std::error_code ec;
    if (!fs::exists(abs_file, ec) || ec) {
        return FileError{FileErrorKind::NotFound, 0, "file not found"};
    }
    if (fs::is_directory(abs_file, ec) || ec) {
        return FileError{FileErrorKind::NotFound, 0, "is a directory"};
    }

    auto sz = fs::file_size(abs_file, ec);
    if (ec) return FileError{FileErrorKind::IoError, 0, ec.message()};
    if (sz > kMaxPreviewBytes) {
        return FileError{FileErrorKind::TooLarge, static_cast<std::uint64_t>(sz),
                         "file exceeds 5 MB cap"};
    }

    std::ifstream ifs(abs_file, std::ios::binary);
    if (!ifs) return FileError{FileErrorKind::IoError, 0, "cannot open file"};

    // 二进制嗅探:读前 kBinarySniffBytes 字节(或文件尾),出现 \0 → Binary
    std::string head;
    head.resize(static_cast<std::size_t>(std::min<std::uint64_t>(sz, kBinarySniffBytes)));
    if (!head.empty()) {
        ifs.read(head.data(), static_cast<std::streamsize>(head.size()));
        head.resize(static_cast<std::size_t>(ifs.gcount()));
    }
    for (char c : head) {
        if (c == '\0') {
            return FileError{FileErrorKind::Binary, 0, "binary content detected"};
        }
    }

    if (check_only) return std::string{};

    // 嗅探通过,继续读完剩余内容
    std::string rest;
    if (sz > head.size()) {
        rest.resize(static_cast<std::size_t>(sz - head.size()));
        ifs.read(rest.data(), static_cast<std::streamsize>(rest.size()));
        rest.resize(static_cast<std::size_t>(ifs.gcount()));
    }
    return head + rest;
}

} // namespace acecode::web
