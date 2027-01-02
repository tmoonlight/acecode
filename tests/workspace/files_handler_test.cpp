// 覆盖 src/web/handlers/files_handler.cpp 的纯函数:
//   - validate_path_within: cwd 白名单 + 越权防御(.. / 绝对 / Windows 反斜杠 /
//     符号链接)
//   - list_directory: 隐藏文件过滤、noise 黑名单、kind=dir 排序优先
//   - read_file_content: 5MB cap、二进制嗅探、UTF-8 文本读取、不存在文件
//
// 测试均在 tmp dir 下,RAII 清理(TempDir 析构 → fs::remove_all)。同 process 内
// 不与其它测试共享路径,跨平台一致(Windows / POSIX)。

#include <gtest/gtest.h>

#include "workspace/files_handler.hpp"
#include "test_support/utils/file_replacement.hpp"
#include "utils/encoding.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

using acecode::web::FileEntry;
using acecode::web::FileError;
using acecode::web::FileErrorKind;
using acecode::web::list_directory;
using acecode::web::read_file_content;
using acecode::web::resolve_preview_path;
using acecode::web::validate_path_within;

namespace {

// RAII 临时目录:构造时建,析构时 remove_all。失败 swallow(unit test 环境).
struct TempDir {
    fs::path path;
    TempDir() {
        auto base = fs::temp_directory_path();
        // 用 PID + 时间避免并发测试撞名
        auto stamp = std::to_string(reinterpret_cast<std::uintptr_t>(this));
        path = base / ("acecode_files_test_" + stamp);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void write_file(const fs::path& p, const std::string& content) {
    fs::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary);
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
}

fs::path path_from_utf8(const std::string& s) {
#ifdef _WIN32
    return fs::path(acecode::utf8_to_wide(s));
#else
    return fs::path(s);
#endif
}

std::string path_to_utf8(const fs::path& p) {
#ifdef _WIN32
    return acecode::wide_to_utf8(p.lexically_normal().generic_wstring());
#else
    return p.lexically_normal().generic_string();
#endif
}

std::string cwd_str(const TempDir& d) {
    return path_to_utf8(d.path);
}

} // namespace

// 场景:cwd 不在 allowed_cwds 列表 → UnknownWorkspace。
TEST(FilesHandler, PathValidatorRejectsUnknownCwd) {
    TempDir tmp;
    auto result = validate_path_within(cwd_str(tmp), "", {"/some/other/path"});
    ASSERT_TRUE(std::holds_alternative<FileError>(result));
    EXPECT_EQ(std::get<FileError>(result).kind, FileErrorKind::UnknownWorkspace);
}

// 场景:cwd 在白名单 + path 用 `..` 跳出 → PathOutsideWorkspace。
TEST(FilesHandler, PathValidatorRejectsParentTraversal) {
    TempDir tmp;
    auto cwd = cwd_str(tmp);
    auto result = validate_path_within(cwd, "../../../../etc", {cwd});
    ASSERT_TRUE(std::holds_alternative<FileError>(result));
    EXPECT_EQ(std::get<FileError>(result).kind, FileErrorKind::PathOutsideWorkspace);
}

// 场景:path 用绝对路径跳出 cwd 子树 → PathOutsideWorkspace。
TEST(FilesHandler, PathValidatorRejectsAbsoluteEscape) {
    TempDir tmp;
    auto cwd = cwd_str(tmp);
#ifdef _WIN32
    auto outside = std::string("C:/Windows");
#else
    auto outside = std::string("/etc/passwd");
#endif
    auto result = validate_path_within(cwd, outside, {cwd});
    ASSERT_TRUE(std::holds_alternative<FileError>(result));
    EXPECT_EQ(std::get<FileError>(result).kind, FileErrorKind::PathOutsideWorkspace);
}

// 场景:合法子路径 → 返回解析后的绝对 path。
TEST(FilesHandler, PathValidatorAcceptsValidSubpath) {
    TempDir tmp;
    fs::create_directories(tmp.path / "src" / "deep");
    auto cwd = cwd_str(tmp);
    auto result = validate_path_within(cwd, "src/deep", {cwd});
    ASSERT_TRUE(std::holds_alternative<fs::path>(result));
    auto p = std::get<fs::path>(result);
    EXPECT_TRUE(fs::equivalent(p, tmp.path / "src" / "deep"));
}

// 场景:空 path = cwd 根本身,合法。
TEST(FilesHandler, PathValidatorAcceptsEmptyPath) {
    TempDir tmp;
    auto cwd = cwd_str(tmp);
    auto result = validate_path_within(cwd, "", {cwd});
    ASSERT_TRUE(std::holds_alternative<fs::path>(result));
}

// 文件详情的 parent + basename 请求不受 workspace 白名单限制。
TEST(FilesHandler, PreviewPathResolvesFileOutsideWorkspace) {
    TempDir external;
    const auto file = external.path / "test.txt";
    write_file(file, "test");

    auto resolved = resolve_preview_path(cwd_str(external), "test.txt");
    ASSERT_TRUE(std::holds_alternative<fs::path>(resolved));
    EXPECT_TRUE(fs::equivalent(std::get<fs::path>(resolved), file));
}

// 绝对 path 优先于 cwd,允许详情直接打开另一根目录中的文件。
TEST(FilesHandler, PreviewPathAcceptsAbsoluteTargetOutsideCwd) {
    TempDir workspace;
    TempDir external;
    const auto file = external.path / "outside.txt";
    write_file(file, "outside");

    auto resolved = resolve_preview_path(cwd_str(workspace), path_to_utf8(file));
    ASSERT_TRUE(std::holds_alternative<fs::path>(resolved));
    EXPECT_TRUE(fs::equivalent(std::get<fs::path>(resolved), file));
}

// 相对 path 可通过 .. 指向 cwd 外;最终目标仍会先规范化再交给读取层。
TEST(FilesHandler, PreviewPathCanonicalizesParentSegmentsOutsideCwd) {
    TempDir root;
    const auto nested = root.path / "workspace";
    const auto file = root.path / "outside.txt";
    fs::create_directories(nested);
    write_file(file, "outside");

    auto resolved = resolve_preview_path(path_to_utf8(nested), "../outside.txt");
    ASSERT_TRUE(std::holds_alternative<fs::path>(resolved));
    EXPECT_TRUE(fs::equivalent(std::get<fs::path>(resolved), file));
}

namespace {

// 给 target 建一个目录别名(符号链接,Windows 上建不了就退回 junction)。
// 两种都建不了返回 false,调用方跳过用例。
bool make_directory_alias(const fs::path& target, const fs::path& alias) {
    std::error_code ec;
    fs::create_directory_symlink(target, alias, ec);
    if (!ec) return true;
#ifdef _WIN32
    const std::wstring command = L"cmd /c mklink /J \"" + alias.wstring() + L"\" \"" +
                                 target.wstring() + L"\" >NUL 2>NUL";
    if (_wsystem(command.c_str()) == 0 && fs::exists(alias / ".", ec)) return true;
#endif
    return false;
}

} // namespace

// 场景:详情页签用绝对路径打开工作区里的文件时,前端把文件所在子目录当成 cwd
// (src/ 不是登记过的根)。期望:只要文件落在登记的根里就可编辑。
// 回归:以前要求 cwd 本身在白名单里,这类页签一律 400 unknown workspace,
// 详情里点不进光标。
TEST(FilesHandler, EditablePathAcceptsFileWhenCwdIsSubdirectoryOfAllowedRoot) {
    TempDir workspace;
    const auto file = workspace.path / "src" / "main.cpp";
    write_file(file, "int main() {}\n");

    auto resolved = acecode::web::resolve_editable_path(
        path_to_utf8(workspace.path / "src"), "main.cpp", {cwd_str(workspace)});
    ASSERT_TRUE(std::holds_alternative<fs::path>(resolved));
    EXPECT_TRUE(fs::equivalent(std::get<fs::path>(resolved), file));
}

// 场景:登记的根是目录别名(Windows 上用户目录常是 junction,C:\Users\x 与
// N:\Users\x 指向同处),文件路径用的是另一种写法。期望:按真实位置认出同一个根。
TEST(FilesHandler, EditablePathAcceptsAllowedRootSpelledThroughDirectoryAlias) {
    TempDir real;
    TempDir holder;
    const auto alias = holder.path / "alias";
    if (!make_directory_alias(real.path, alias)) {
        GTEST_SKIP() << "directory alias unsupported in this environment";
    }
    const auto file = real.path / "docs" / "notes.md";
    write_file(file, "# notes\n");

    // 白名单写别名、文件用真实路径;反过来也要成立。
    auto via_real = acecode::web::resolve_editable_path(
        path_to_utf8(real.path / "docs"), "notes.md", {path_to_utf8(alias)});
    ASSERT_TRUE(std::holds_alternative<fs::path>(via_real));
    EXPECT_TRUE(fs::equivalent(std::get<fs::path>(via_real), file));

    auto via_alias = acecode::web::resolve_editable_path(
        path_to_utf8(alias), path_to_utf8(alias / "docs" / "notes.md"), {cwd_str(real)});
    ASSERT_TRUE(std::holds_alternative<fs::path>(via_alias));
    EXPECT_TRUE(fs::equivalent(std::get<fs::path>(via_alias), file));
}

// 场景:文件真的在所有登记根之外(cwd 就是它自己的目录)。期望:仍然拒绝,
// 错误种类与以前一致(UnknownWorkspace → 400 unknown workspace)。
TEST(FilesHandler, EditablePathRejectsFileOutsideEveryAllowedRoot) {
    TempDir workspace;
    TempDir external;
    write_file(external.path / "outside.txt", "outside\n");

    auto resolved = acecode::web::resolve_editable_path(
        cwd_str(external), "outside.txt", {cwd_str(workspace)});
    ASSERT_TRUE(std::holds_alternative<FileError>(resolved));
    EXPECT_EQ(std::get<FileError>(resolved).kind, FileErrorKind::UnknownWorkspace);
}

// 场景:cwd 是登记的根,但 path 用 .. 走出去;以及根名只是目标的字符串前缀
// (workspace 与 workspace-other)。期望:两者都拒绝,不能按字符串前缀误放行。
TEST(FilesHandler, EditablePathRejectsTraversalAndSiblingWithSharedPrefix) {
    TempDir root;
    const auto workspace = root.path / "workspace";
    const auto sibling = root.path / "workspace-other";
    write_file(workspace / "in.txt", "in\n");
    write_file(sibling / "out.txt", "out\n");
    const std::vector<std::string> allowed{path_to_utf8(workspace)};

    auto traversal = acecode::web::resolve_editable_path(
        path_to_utf8(workspace), "../workspace-other/out.txt", allowed);
    ASSERT_TRUE(std::holds_alternative<FileError>(traversal));
    EXPECT_EQ(std::get<FileError>(traversal).kind, FileErrorKind::UnknownWorkspace);

    auto sibling_file = acecode::web::resolve_editable_path(
        path_to_utf8(sibling), "out.txt", allowed);
    ASSERT_TRUE(std::holds_alternative<FileError>(sibling_file));

    auto inside = acecode::web::resolve_editable_path(path_to_utf8(workspace), "in.txt", allowed);
    ASSERT_TRUE(std::holds_alternative<fs::path>(inside));
}

#ifdef _WIN32
// 场景:解析路径走到一半时,存盘把这个文件整份换掉了(旧文件刚改名、新文件已就位、整个换完三种情形)。
// 期望:三个解析函数给出的都是这个文件原来的位置,扩展名还在,仍在登记的根里。
// 回归表现:得到 book.xlsx~RF20ae851.TMP,页面存盘回 403「document is read-only here」;整个换完时落到
// N:\$Extend\$Deleted 下面,说文件不在工作区里。
TEST(FilesHandler, AFileBeingReplacedResolvesToItsPlace) {
    using Stage = acecode::test::ReplacedWhileResolving::Stage;
    TempDir workspace;
    const auto file = fs::canonical(workspace.path) / "book.xlsx";
    const std::string cwd = cwd_str(workspace);
    for (const auto stage : {Stage::InPlace, Stage::Gap, Stage::Done}) {
        const auto during_a_save = [&file, stage](const auto& resolve) {
            write_file(file, "content");
            acecode::test::ReplacedWhileResolving swap(file, stage);
            const auto resolved = resolve();
            EXPECT_TRUE(swap.happened());
            fs::remove(swap.aside());
            const auto* path = std::get_if<fs::path>(&resolved);
            return path ? path_to_utf8(*path) : std::get<FileError>(resolved).message;
        };
        EXPECT_EQ(during_a_save([&cwd] { return resolve_preview_path(cwd, "book.xlsx"); }), path_to_utf8(file));
        EXPECT_EQ(during_a_save([&cwd] { return acecode::web::resolve_editable_path(cwd, "book.xlsx", {cwd}); }), path_to_utf8(file));
        EXPECT_EQ(during_a_save([&cwd] { return validate_path_within(cwd, "book.xlsx", {cwd}); }), path_to_utf8(file));
    }
}
#endif

// API 契约仍要求 cwd 是绝对路径,避免按 daemon 进程目录隐式解析。
TEST(FilesHandler, PreviewPathRejectsRelativeCwd) {
    auto resolved = resolve_preview_path("relative/workspace", "test.txt");
    ASSERT_TRUE(std::holds_alternative<FileError>(resolved));
    EXPECT_EQ(std::get<FileError>(resolved).kind, FileErrorKind::PathOutsideWorkspace);
}

// 场景:列出目录默认过滤 dot 开头的隐藏文件。
TEST(FilesHandler, ListDirectoryFiltersHiddenByDefault) {
    TempDir tmp;
    write_file(tmp.path / ".env", "secret");
    write_file(tmp.path / "README.md", "# hi");
    auto result = list_directory(tmp.path, tmp.path, /*show_hidden=*/false);
    ASSERT_TRUE(std::holds_alternative<std::vector<FileEntry>>(result));
    auto& entries = std::get<std::vector<FileEntry>>(result);
    bool saw_dot = false;
    bool saw_readme = false;
    for (auto& e : entries) {
        if (e.name == ".env") saw_dot = true;
        if (e.name == "README.md") saw_readme = true;
    }
    EXPECT_FALSE(saw_dot);
    EXPECT_TRUE(saw_readme);
}

// 场景:给了上限(手机搜索时一个文件夹里可能有几万个文件)。
// 期望:收够就停;被过滤掉的不占名额;不给上限时照旧全列。
TEST(FilesHandler, ListDirectoryStopsAtTheLimit) {
    TempDir tmp;
    for (int i = 0; i < 8; ++i) write_file(tmp.path / ("f" + std::to_string(i)), "x");
    for (int i = 0; i < 8; ++i) write_file(tmp.path / (".h" + std::to_string(i)), "x");
    const auto count = [&](std::size_t limit) {
        return std::get<std::vector<FileEntry>>(list_directory(tmp.path, tmp.path, false, false, limit)).size();
    };
    EXPECT_EQ(count(5), 5u);
    EXPECT_EQ(count(20), 8u);
    EXPECT_EQ(std::get<std::vector<FileEntry>>(list_directory(tmp.path, tmp.path, false)).size(), 8u);
}

// 场景:show_hidden=true 透出 dot 文件,但仍过滤 noise 黑名单(.git)。
TEST(FilesHandler, ListDirectoryRespectsShowHidden) {
    TempDir tmp;
    write_file(tmp.path / ".env", "x");
    fs::create_directories(tmp.path / ".git");
    auto result = list_directory(tmp.path, tmp.path, /*show_hidden=*/true);
    ASSERT_TRUE(std::holds_alternative<std::vector<FileEntry>>(result));
    auto& entries = std::get<std::vector<FileEntry>>(result);
    bool saw_env = false;
    bool saw_git = false;
    for (auto& e : entries) {
        if (e.name == ".env") saw_env = true;
        if (e.name == ".git") saw_git = true;
    }
    EXPECT_TRUE(saw_env);
    EXPECT_FALSE(saw_git);  // noise 黑名单优先级高于 show_hidden
}

// 场景:noise 黑名单始终过滤(node_modules / dist / build / __pycache__)。
TEST(FilesHandler, ListDirectoryAlwaysFiltersNoiseDirs) {
    TempDir tmp;
    fs::create_directories(tmp.path / "node_modules");
    fs::create_directories(tmp.path / "dist");
    fs::create_directories(tmp.path / "build");
    fs::create_directories(tmp.path / "__pycache__");
    fs::create_directories(tmp.path / "src");
    auto result = list_directory(tmp.path, tmp.path, /*show_hidden=*/true);
    ASSERT_TRUE(std::holds_alternative<std::vector<FileEntry>>(result));
    auto& entries = std::get<std::vector<FileEntry>>(result);
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].name, "src");
    EXPECT_EQ(entries[0].kind, "dir");
}

// 场景:目录软连接 / mklink 目录不展示,避免前端点击后解析到 workspace 外报 400。
TEST(FilesHandler, ListDirectorySkipsSymlinkDirectories) {
    TempDir tmp;
    TempDir target;
    fs::create_directories(tmp.path / "real_dir");
    fs::create_directories(target.path / "linked_target");

    std::error_code ec;
    fs::create_directory_symlink(target.path / "linked_target", tmp.path / "linked_dir", ec);
    if (ec) {
        GTEST_SKIP() << "directory symlink unsupported in this environment: " << ec.message();
    }

    auto result = list_directory(tmp.path, tmp.path, /*show_hidden=*/true);
    ASSERT_TRUE(std::holds_alternative<std::vector<FileEntry>>(result));
    auto& entries = std::get<std::vector<FileEntry>>(result);
    bool saw_real = false;
    bool saw_link = false;
    for (auto& e : entries) {
        if (e.name == "real_dir") saw_real = true;
        if (e.name == "linked_dir") saw_link = true;
    }
    EXPECT_TRUE(saw_real);
    EXPECT_FALSE(saw_link);
}

// 场景:排序 — 目录优先,然后 name 字典序。
TEST(FilesHandler, ListDirectorySortsDirFirst) {
    TempDir tmp;
    write_file(tmp.path / "z_file.txt", "");
    write_file(tmp.path / "a_file.txt", "");
    fs::create_directories(tmp.path / "z_dir");
    fs::create_directories(tmp.path / "a_dir");
    auto result = list_directory(tmp.path, tmp.path, /*show_hidden=*/false);
    ASSERT_TRUE(std::holds_alternative<std::vector<FileEntry>>(result));
    auto& entries = std::get<std::vector<FileEntry>>(result);
    ASSERT_EQ(entries.size(), 4u);
    EXPECT_EQ(entries[0].name, "a_dir");
    EXPECT_EQ(entries[1].name, "z_dir");
    EXPECT_EQ(entries[2].name, "a_file.txt");
    EXPECT_EQ(entries[3].name, "z_file.txt");
}

// 场景:list_directory 返回的相对路径用 forward-slash(跨平台)。
TEST(FilesHandler, ListDirectoryUsesForwardSlash) {
    TempDir tmp;
    fs::create_directories(tmp.path / "src");
    write_file(tmp.path / "src" / "main.cpp", "int main() {}");
    auto sub = tmp.path / "src";
    auto result = list_directory(sub, tmp.path, /*show_hidden=*/false);
    ASSERT_TRUE(std::holds_alternative<std::vector<FileEntry>>(result));
    auto& entries = std::get<std::vector<FileEntry>>(result);
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].path, "src/main.cpp");
}

// 场景:@ 路径建议显式要求完整 cwd 列表时,show_noise=true 透出 .git 等目录。
TEST(FilesHandler, ListDirectoryCanIncludeNoiseForPathReferences) {
    TempDir tmp;
    fs::create_directories(tmp.path / ".git");
    fs::create_directories(tmp.path / "node_modules");
    auto result = list_directory(tmp.path, tmp.path,
                                 /*show_hidden=*/true,
                                 /*show_noise=*/true);
    ASSERT_TRUE(std::holds_alternative<std::vector<FileEntry>>(result));
    const auto& entries = std::get<std::vector<FileEntry>>(result);
    EXPECT_NE(std::find_if(entries.begin(), entries.end(), [](const FileEntry& e) {
        return e.name == ".git" && e.kind == "dir";
    }), entries.end());
    EXPECT_NE(std::find_if(entries.begin(), entries.end(), [](const FileEntry& e) {
        return e.name == "node_modules" && e.kind == "dir";
    }), entries.end());
}

// 场景:Windows 中文文件名必须以 UTF-8 进入 JSON 层,不能走 ACP 窄字符串导致 500。
TEST(FilesHandler, ListDirectoryReturnsUtf8ForChineseNames) {
    TempDir tmp;
    fs::create_directories(tmp.path / path_from_utf8(u8"中文目录"));
    write_file(tmp.path / path_from_utf8(u8"中文文件.txt"), "hello");

    auto result = list_directory(tmp.path, tmp.path, /*show_hidden=*/false);
    ASSERT_TRUE(std::holds_alternative<std::vector<FileEntry>>(result));
    auto& entries = std::get<std::vector<FileEntry>>(result);

    bool saw_dir = false;
    bool saw_file = false;
    for (const auto& e : entries) {
        EXPECT_TRUE(acecode::is_valid_utf8(e.name));
        EXPECT_TRUE(acecode::is_valid_utf8(e.path));
        if (e.name == u8"中文目录") {
            saw_dir = true;
            EXPECT_EQ(e.path, u8"中文目录");
        }
        if (e.name == u8"中文文件.txt") {
            saw_file = true;
            EXPECT_EQ(e.path, u8"中文文件.txt");
        }
    }
    EXPECT_TRUE(saw_dir);
    EXPECT_TRUE(saw_file);
}

// 场景:URL query 传入 UTF-8 中文相对路径时,validate_path_within 能解析到真实目录。
TEST(FilesHandler, PathValidatorAcceptsUtf8ChineseSubpath) {
    TempDir tmp;
    auto sub = tmp.path / path_from_utf8(u8"中文目录");
    fs::create_directories(sub);

    auto cwd = cwd_str(tmp);
    auto result = validate_path_within(cwd, u8"中文目录", {cwd});
    ASSERT_TRUE(std::holds_alternative<fs::path>(result));
    EXPECT_TRUE(fs::equivalent(std::get<fs::path>(result), sub));
}

// 场景:list_directory 目标不存在 → NotFound。
TEST(FilesHandler, ListDirectoryNotFound) {
    TempDir tmp;
    auto missing = tmp.path / "does_not_exist";
    auto result = list_directory(missing, tmp.path, false);
    ASSERT_TRUE(std::holds_alternative<FileError>(result));
    EXPECT_EQ(std::get<FileError>(result).kind, FileErrorKind::NotFound);
}

// 场景:read_file_content 拒绝超过 5MB 的文件,size 字段填实际大小。
TEST(FilesHandler, ReadFileContentRejectsOversize) {
    TempDir tmp;
    auto big = tmp.path / "big.bin";
    constexpr std::uint64_t big_size = 6ull * 1024 * 1024;
    {
        std::ofstream ofs(big, std::ios::binary);
        std::string chunk(1024, 'a');
        for (std::uint64_t i = 0; i < big_size; i += chunk.size()) {
            ofs.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        }
    }
    auto result = read_file_content(big);
    ASSERT_TRUE(std::holds_alternative<FileError>(result));
    auto err = std::get<FileError>(result);
    EXPECT_EQ(err.kind, FileErrorKind::TooLarge);
    EXPECT_GE(err.size, big_size);
}

// 场景:read_file_content 检测到二进制(前 512 字节出现 \0) → Binary。
TEST(FilesHandler, ReadFileContentRejectsBinary) {
    TempDir tmp;
    auto bin = tmp.path / "logo.png";
    std::string content;
    content.push_back('\x89'); content.push_back('P'); content.push_back('N'); content.push_back('G');
    content.push_back('\0');  // \0 触发 binary 嗅探
    content += "rest of binary content";
    write_file(bin, content);
    auto result = read_file_content(bin);
    ASSERT_TRUE(std::holds_alternative<FileError>(result));
    EXPECT_EQ(std::get<FileError>(result).kind, FileErrorKind::Binary);
}

// 场景:UTF-8 文本文件 → 返回完整内容。
TEST(FilesHandler, ReadFileContentReturnsTextUtf8) {
    TempDir tmp;
    auto src = tmp.path / "main.cpp";
    std::string code = "// 你好 world\nint main() { return 0; }\n";
    write_file(src, code);
    auto result = read_file_content(src);
    ASSERT_TRUE(std::holds_alternative<std::string>(result));
    EXPECT_EQ(std::get<std::string>(result), code);
}

// 场景:read_file_content 文件不存在 → NotFound。
TEST(FilesHandler, ReadFileContentRejectsMissingFile) {
    TempDir tmp;
    auto result = read_file_content(tmp.path / "nope.txt");
    ASSERT_TRUE(std::holds_alternative<FileError>(result));
    EXPECT_EQ(std::get<FileError>(result).kind, FileErrorKind::NotFound);
}

// 场景:read_file_content 目录路径 → NotFound(防止误读目录元数据)。
TEST(FilesHandler, ReadFileContentRejectsDirectory) {
    TempDir tmp;
    fs::create_directories(tmp.path / "sub");
    auto result = read_file_content(tmp.path / "sub");
    ASSERT_TRUE(std::holds_alternative<FileError>(result));
    EXPECT_EQ(std::get<FileError>(result).kind, FileErrorKind::NotFound);
}

// 场景:空文件 → 成功返回空字符串(不被误判为二进制)。
TEST(FilesHandler, ReadFileContentEmptyOk) {
    TempDir tmp;
    auto empty = tmp.path / "empty.txt";
    write_file(empty, "");
    auto result = read_file_content(empty);
    ASSERT_TRUE(std::holds_alternative<std::string>(result));
    EXPECT_TRUE(std::get<std::string>(result).empty());
}

// 场景:工作区里有一串很深的目录,绝对路径超过 Windows 普通形态的 260 字符上限(用户反馈「在文件
// 列表展示」到很深的文件夹就展不开;ACECode 不是 longPathAware 程序)。
// 期望:超长的那几层照样报成 dir,一路往下都列得出来,最深处的文件有大小、能读出内容;
// 返回的相对路径是普通形态的正斜杠路径,不带 `\\?\` 前缀。
// 回归:以前超过 260 字符的那一层被报成 file(没有大小和修改时间),再往下列直接 not found。
TEST(FilesHandler, ListDirectoryAndReadWorkBeyondMaxPath) {
    TempDir tmp;
    // 测试结束时连同超长部分一起删掉(普通形态的 remove_all 删不到 260 字符以外)。
    struct LongTreeCleanup {
        fs::path root;
        ~LongTreeCleanup() {
            std::error_code ec;
            fs::remove_all(acecode::to_extended_length_path(root), ec);
        }
    } cleanup{tmp.path};

    std::vector<std::string> segments;
    fs::path deepest = tmp.path;
    for (int i = 0; i < 8; ++i) {
        segments.push_back("a_fairly_long_directory_name_for_testing_" + std::to_string(i));
        deepest /= segments.back();
    }
    ASSERT_GT(deepest.native().size(), 300u);
    fs::create_directories(acecode::to_extended_length_path(deepest));
    {
        std::ofstream ofs(acecode::to_extended_length_path(deepest / "Deep.java"), std::ios::binary);
        ofs << "class Deep {}\n";
    }

    fs::path dir = tmp.path;
    std::string dir_rel;
    for (const auto& segment : segments) {
        auto listed = list_directory(dir, tmp.path, /*show_hidden=*/false);
        ASSERT_TRUE(std::holds_alternative<std::vector<FileEntry>>(listed)) << dir_rel;
        const auto& entries = std::get<std::vector<FileEntry>>(listed);
        ASSERT_EQ(entries.size(), 1u) << dir_rel;
        const std::string expected = dir_rel.empty() ? segment : dir_rel + "/" + segment;
        EXPECT_EQ(entries[0].kind, "dir") << expected;
        EXPECT_EQ(entries[0].path, expected);
        EXPECT_TRUE(entries[0].modified_ms.has_value()) << expected;
        dir /= segment;
        dir_rel = expected;
    }

    auto listed = list_directory(deepest, tmp.path, /*show_hidden=*/false);
    ASSERT_TRUE(std::holds_alternative<std::vector<FileEntry>>(listed));
    const auto& entries = std::get<std::vector<FileEntry>>(listed);
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].name, "Deep.java");
    EXPECT_EQ(entries[0].kind, "file");
    EXPECT_EQ(entries[0].path, dir_rel + "/Deep.java");
    ASSERT_TRUE(entries[0].size.has_value());
    EXPECT_EQ(*entries[0].size, 14u);

    auto content = read_file_content(deepest / "Deep.java");
    ASSERT_TRUE(std::holds_alternative<std::string>(content));
    EXPECT_EQ(std::get<std::string>(content), "class Deep {}\n");
}
