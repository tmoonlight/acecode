// 覆盖 src/base/workspace/file_import.cpp:右侧文件树「从系统拖文件进来」的复制逻辑。
//   - 新复制:文件、带子目录的文件夹、中文名
//   - 重名三种处理:Ask 只报冲突不写、Replace 覆盖文件 / 合并文件夹、KeepBoth 编号
//   - 必须挡住的情况:文件夹拖进自己里面、源就是目标位置那一项、文件对文件夹
//   - 同一批两个同名源不互相覆盖;不存在 / 相对路径的源记失败
//
// 测试都在临时目录里进行,析构时整个删除。

#include <gtest/gtest.h>

#include "workspace/file_import.hpp"
#include "utils/utf8_path.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

using acecode::path_from_utf8;
using acecode::web::FileImportConflict;
using acecode::web::FileImportResult;
using acecode::web::import_into_directory;
using acecode::web::numbered_copy_name;

namespace {

struct TempDir {
    fs::path path;
    TempDir() {
        const auto stamp = std::to_string(reinterpret_cast<std::uintptr_t>(this));
        path = fs::temp_directory_path() / ("acecode_file_import_test_" + stamp);
        fs::remove_all(path);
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
    std::ofstream out(p, std::ios::binary);
    out << content;
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::size_t entry_count(const fs::path& dir) {
    return static_cast<std::size_t>(std::distance(fs::directory_iterator(dir), fs::directory_iterator{}));
}

} // namespace

// 场景:「保留两者」给重名项起新名字。
// 期望:扩展名留在编号后面;以点开头的文件和文件夹整体加编号;多重扩展名只看最后一个点。
TEST(FileImport, NumberedCopyNameKeepsExtension) {
    EXPECT_EQ(numbered_copy_name("a.txt", false, 2), "a (2).txt");
    EXPECT_EQ(numbered_copy_name("a.tar.gz", false, 3), "a.tar (3).gz");
    EXPECT_EQ(numbered_copy_name(".env", false, 2), ".env (2)");
    EXPECT_EQ(numbered_copy_name("Makefile", false, 2), "Makefile (2)");
    EXPECT_EQ(numbered_copy_name("v1.2", true, 2), "v1.2 (2)");
}

// 场景:从系统拖进一个文件和一个带子目录的文件夹,目标目录里没有同名项。
// 期望:原样复制,文件夹里的层级和内容都在;没有冲突、没有覆盖记录。
TEST(FileImport, CopiesFilesAndNestedFolders) {
    TempDir outside;
    TempDir workspace;
    write_file(outside.path / "note.txt", "hello");
    write_file(outside.path / "docs" / "a.md", "A");
    write_file(outside.path / "docs" / "deep" / "b.md", "B");

    const auto result = import_into_directory(
        workspace.path, {outside.path / "note.txt", outside.path / "docs"}, FileImportConflict::Ask);

    ASSERT_TRUE(result.clashes.empty());
    ASSERT_EQ(result.items.size(), 2u);
    EXPECT_EQ(result.items[0].status, "imported");
    EXPECT_FALSE(result.items[0].directory);
    EXPECT_EQ(result.items[1].status, "imported");
    EXPECT_TRUE(result.items[1].directory);
    EXPECT_EQ(read_file(workspace.path / "note.txt"), "hello");
    EXPECT_EQ(read_file(workspace.path / "docs" / "a.md"), "A");
    EXPECT_EQ(read_file(workspace.path / "docs" / "deep" / "b.md"), "B");
    EXPECT_TRUE(result.overwritten_files.empty());
    // 源不受影响(是复制不是移动)。
    EXPECT_EQ(read_file(outside.path / "note.txt"), "hello");
}

// 场景:目标目录里已有同名文件和同名文件夹,默认的 Ask 模式。
// 期望:只返回冲突清单(带是否文件夹),一个字节都不写,连不冲突的那一项也先不复制,
// 让用户一次决定。
TEST(FileImport, AskReportsClashesWithoutWriting) {
    TempDir outside;
    TempDir workspace;
    write_file(outside.path / "a.txt", "new");
    write_file(outside.path / "docs" / "x.md", "new");
    write_file(outside.path / "fresh.txt", "fresh");
    write_file(workspace.path / "a.txt", "old");
    write_file(workspace.path / "docs" / "keep.md", "old");

    const auto result = import_into_directory(
        workspace.path,
        {outside.path / "a.txt", outside.path / "docs", outside.path / "fresh.txt"},
        FileImportConflict::Ask);

    ASSERT_EQ(result.clashes.size(), 2u);
    EXPECT_EQ(result.clashes[0].name, "a.txt");
    EXPECT_FALSE(result.clashes[0].directory);
    EXPECT_EQ(result.clashes[1].name, "docs");
    EXPECT_TRUE(result.clashes[1].directory);
    EXPECT_TRUE(result.items.empty());
    EXPECT_EQ(read_file(workspace.path / "a.txt"), "old");
    EXPECT_FALSE(fs::exists(workspace.path / "docs" / "x.md"));
    EXPECT_FALSE(fs::exists(workspace.path / "fresh.txt"));
}

// 场景:用户在冲突框里选「覆盖」。
// 期望:同名文件被覆盖;同名文件夹是合并 —— 里面同名的文件覆盖、新文件加进来、
// 只在目标里有的文件保留(不删除任何已有内容);被覆盖的文件都记进 overwritten_files。
TEST(FileImport, ReplaceOverwritesFilesAndMergesFolders) {
    TempDir outside;
    TempDir workspace;
    write_file(outside.path / "a.txt", "new");
    write_file(outside.path / "docs" / "same.md", "new");
    write_file(outside.path / "docs" / "added.md", "added");
    write_file(workspace.path / "a.txt", "old");
    write_file(workspace.path / "docs" / "same.md", "old");
    write_file(workspace.path / "docs" / "keep.md", "keep");

    const auto result = import_into_directory(
        workspace.path, {outside.path / "a.txt", outside.path / "docs"}, FileImportConflict::Replace);

    ASSERT_TRUE(result.clashes.empty());
    ASSERT_EQ(result.items.size(), 2u);
    EXPECT_EQ(result.items[0].status, "imported");
    EXPECT_EQ(result.items[0].name, "a.txt");
    EXPECT_EQ(result.items[1].status, "imported");
    EXPECT_EQ(read_file(workspace.path / "a.txt"), "new");
    EXPECT_EQ(read_file(workspace.path / "docs" / "same.md"), "new");
    EXPECT_EQ(read_file(workspace.path / "docs" / "added.md"), "added");
    EXPECT_EQ(read_file(workspace.path / "docs" / "keep.md"), "keep");
    EXPECT_EQ(result.overwritten_files.size(), 2u);
}

// 场景:用户在冲突框里选「保留两者」。
// 期望:重名的文件和文件夹各复制一份带编号的,原来的不动;编号跳过已经被占的名字。
TEST(FileImport, KeepBothNumbersClashingNames) {
    TempDir outside;
    TempDir workspace;
    write_file(outside.path / "a.txt", "new");
    write_file(outside.path / "docs" / "x.md", "new");
    write_file(workspace.path / "a.txt", "old");
    write_file(workspace.path / "a (2).txt", "older copy");
    write_file(workspace.path / "docs" / "x.md", "old");

    const auto result = import_into_directory(
        workspace.path, {outside.path / "a.txt", outside.path / "docs"}, FileImportConflict::KeepBoth);

    ASSERT_EQ(result.items.size(), 2u);
    EXPECT_EQ(result.items[0].name, "a (3).txt");
    EXPECT_EQ(result.items[1].name, "docs (2)");
    EXPECT_EQ(read_file(workspace.path / "a.txt"), "old");
    EXPECT_EQ(read_file(workspace.path / "a (2).txt"), "older copy");
    EXPECT_EQ(read_file(workspace.path / "a (3).txt"), "new");
    EXPECT_EQ(read_file(workspace.path / "docs" / "x.md"), "old");
    EXPECT_EQ(read_file(workspace.path / "docs (2)" / "x.md"), "new");
}

// 场景:把工作区文件夹(或它的上级)拖进它自己的子目录。
// 期望:记为 into_itself 失败、不复制 —— 否则会一边复制一边产生新的源,无限递归。
// 同时同一批里的其它源照常复制。
TEST(FileImport, RejectsCopyingFolderIntoItself) {
    TempDir root;
    write_file(root.path / "proj" / "sub" / "a.txt", "A");
    write_file(root.path / "other.txt", "other");
    const auto target = root.path / "proj" / "sub";

    const auto result = import_into_directory(
        target, {root.path / "proj", target, root.path / "other.txt"}, FileImportConflict::Ask);

    ASSERT_EQ(result.items.size(), 3u);
    EXPECT_EQ(result.items[0].status, "failed");
    EXPECT_EQ(result.items[0].reason, "into_itself");
    EXPECT_EQ(result.items[1].status, "failed");
    EXPECT_EQ(result.items[1].reason, "into_itself");
    EXPECT_EQ(result.items[2].status, "imported");
    EXPECT_FALSE(fs::exists(target / "proj"));
    EXPECT_FALSE(fs::exists(target / "sub"));
    EXPECT_EQ(read_file(target / "other.txt"), "other");
}

// 场景:从资源管理器把工作区里的文件拖回它原来的目录(源就是目标位置那一项)。
// 期望:Ask 照样先报冲突;选「覆盖」算跳过(same_location),文件内容不被截断;
// 选「保留两者」复制出一份带编号的。
TEST(FileImport, SameLocationIsSkippedOnReplaceAndCopiedOnKeepBoth) {
    TempDir workspace;
    write_file(workspace.path / "a.txt", "content");
    const auto source = workspace.path / "a.txt";

    const auto ask = import_into_directory(workspace.path, {source}, FileImportConflict::Ask);
    ASSERT_EQ(ask.clashes.size(), 1u);

    const auto replace = import_into_directory(workspace.path, {source}, FileImportConflict::Replace);
    ASSERT_EQ(replace.items.size(), 1u);
    EXPECT_EQ(replace.items[0].status, "skipped");
    EXPECT_EQ(replace.items[0].reason, "same_location");
    EXPECT_EQ(read_file(source), "content");

    const auto keep = import_into_directory(workspace.path, {source}, FileImportConflict::KeepBoth);
    ASSERT_EQ(keep.items.size(), 1u);
    EXPECT_EQ(keep.items[0].status, "imported");
    EXPECT_EQ(keep.items[0].name, "a (2).txt");
    EXPECT_EQ(read_file(workspace.path / "a (2).txt"), "content");
}

// 场景:「覆盖」时一边是文件、一边是同名文件夹。
// 期望:不覆盖(否则要先删掉整个文件夹),记为 type_mismatch 失败,两边原样保留。
TEST(FileImport, ReplaceRefusesFileFolderMismatch) {
    TempDir outside;
    TempDir workspace;
    write_file(outside.path / "docs", "a file named docs");
    write_file(workspace.path / "docs" / "keep.md", "keep");

    const auto result = import_into_directory(
        workspace.path, {outside.path / "docs"}, FileImportConflict::Replace);

    ASSERT_EQ(result.items.size(), 1u);
    EXPECT_EQ(result.items[0].status, "failed");
    EXPECT_EQ(result.items[0].reason, "type_mismatch");
    EXPECT_EQ(read_file(workspace.path / "docs" / "keep.md"), "keep");
}

// 场景:一次拖进来两个不同目录下的同名文件(例如从搜索结果里多选),选「覆盖」。
// 期望:第二个不会把刚复制进来的第一个覆盖掉,而是自动编号。
TEST(FileImport, SameNameWithinOneBatchIsNumbered) {
    TempDir outside;
    TempDir workspace;
    write_file(outside.path / "one" / "readme.md", "first");
    write_file(outside.path / "two" / "readme.md", "second");

    const auto result = import_into_directory(
        workspace.path,
        {outside.path / "one" / "readme.md", outside.path / "two" / "readme.md"},
        FileImportConflict::Replace);

    ASSERT_EQ(result.items.size(), 2u);
    EXPECT_EQ(result.items[0].name, "readme.md");
    EXPECT_EQ(result.items[1].name, "readme (2).md");
    EXPECT_EQ(read_file(workspace.path / "readme.md"), "first");
    EXPECT_EQ(read_file(workspace.path / "readme (2).md"), "second");
}

// 场景:拖放过程中源被删了,或者桥接传来了相对路径 / 盘符根。
// 期望:逐项记失败(missing / invalid),不影响同一批里正常的源。
TEST(FileImport, MissingAndInvalidSourcesFailIndividually) {
    TempDir outside;
    TempDir workspace;
    write_file(outside.path / "ok.txt", "ok");

    const auto result = import_into_directory(
        workspace.path,
        {outside.path / "gone.txt", fs::path("relative.txt"), outside.path / "ok.txt"},
        FileImportConflict::Ask);

    ASSERT_EQ(result.items.size(), 3u);
    EXPECT_EQ(result.items[0].reason, "missing");
    EXPECT_EQ(result.items[1].reason, "invalid");
    EXPECT_EQ(result.items[2].status, "imported");
    EXPECT_EQ(entry_count(workspace.path), 1u);
}

// 场景:中文文件名和中文文件夹(用户目录、桌面上的文件常见)。
// 期望:名字按 UTF-8 原样返回,复制后的文件可按同名读到。
TEST(FileImport, KeepsUnicodeNames) {
    TempDir outside;
    TempDir workspace;
    const auto name = path_from_utf8("\xE8\xAE\xBE\xE8\xAE\xA1\xE7\xA8\xBF.txt");      // 设计稿.txt
    const auto folder = path_from_utf8("\xE8\xB5\x84\xE6\x96\x99");                    // 资料
    write_file(outside.path / name, "x");
    write_file(outside.path / folder / name, "y");

    const auto result = import_into_directory(
        workspace.path, {outside.path / name, outside.path / folder}, FileImportConflict::Ask);

    ASSERT_EQ(result.items.size(), 2u);
    EXPECT_EQ(result.items[0].name, "\xE8\xAE\xBE\xE8\xAE\xA1\xE7\xA8\xBF.txt");
    EXPECT_EQ(result.items[1].name, "\xE8\xB5\x84\xE6\x96\x99");
    EXPECT_EQ(read_file(workspace.path / folder / name), "y");
}

// 场景:拖进来的文件夹里有指向外面的目录链接(pnpm 的 node_modules、mac 应用包里常见)。
// 期望:不跟进链接把外面的内容复制进来;能建同样的链接就建,建不了(Windows 无权限)
// 就计入 links_skipped。
TEST(FileImport, DoesNotFollowDirectoryLinksInsideFolders) {
    TempDir outside;
    TempDir workspace;
    write_file(outside.path / "elsewhere" / "big.bin", "should not be copied through the link");
    write_file(outside.path / "pkg" / "index.js", "js");
    std::error_code ec;
    fs::create_directory_symlink(outside.path / "elsewhere", outside.path / "pkg" / "link", ec);
    if (ec) GTEST_SKIP() << "cannot create directory symlinks here: " << ec.message();

    const auto result = import_into_directory(
        workspace.path, {outside.path / "pkg"}, FileImportConflict::Ask);

    ASSERT_EQ(result.items.size(), 1u);
    EXPECT_EQ(result.items[0].status, "imported");
    EXPECT_EQ(read_file(workspace.path / "pkg" / "index.js"), "js");
    const auto copied_link = workspace.path / "pkg" / "link";
    if (fs::is_symlink(fs::symlink_status(copied_link))) {
        EXPECT_EQ(result.items[0].links_skipped, 0u);
    } else {
        EXPECT_FALSE(fs::exists(copied_link / "big.bin"));
        EXPECT_EQ(result.items[0].links_skipped, 1u);
    }
}
