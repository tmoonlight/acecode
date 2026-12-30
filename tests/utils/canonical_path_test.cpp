// 覆盖 canonical_file_path(src/base/utils/canonical_path.cpp):一个文件不管怎么写,都得到同一个位置,哪怕它正在被整份替换。
// 一旦回归:
//   - 同一份 docx / xlsx 两边各拿一把锁,同时存盘时后存的盖掉先存的
//   - 页面存盘偶尔回 403「document is read-only here」,因为扩展名变成了 .TMP
#include "utils/canonical_path.hpp"

#include "test_support/utils/file_replacement.hpp"
#include "utils/joining_thread.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <fstream>
#include <random>

using namespace acecode;
namespace fs = std::filesystem;

namespace {

class CanonicalFilePath : public testing::Test {
protected:
    void SetUp() override {
        fs::create_directories(root / "real");
        root = fs::canonical(root);
        file = root / "real" / path_from_utf8("Budget 预算 2026.xlsx");
        write(file);
    }
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    static void write(const fs::path& path) { std::ofstream(path, std::ios::binary) << "content"; }

    static fs::path resolved(const fs::path& path) {
        std::error_code ec;
        const auto out = canonical_file_path(path, ec);
        EXPECT_FALSE(ec) << path_to_utf8(path) << ": " << ec.value();
        return out;
    }

    // 同一个文件夹的另一个入口:符号链接,Windows 上没有权限就用 junction。
    fs::path folder_alias() {
        const auto alias = root / "alias";
        std::error_code ec;
        fs::create_directory_symlink(root / "real", alias, ec);
#ifdef _WIN32
        if (ec) _wsystem((L"cmd /c mklink /J \"" + alias.wstring() + L"\" \"" + (root / "real").wstring() + L"\" >NUL 2>NUL").c_str());
#endif
        return alias;
    }

    // 指向 target 的文件符号链接。没有权限时返回空。
    fs::path file_link(const fs::path& target, const char* name) {
        const auto link = root / name;
        std::error_code ec;
        fs::create_symlink(target, link, ec);
        return ec ? fs::path{} : link;
    }

    fs::path root = fs::temp_directory_path() / ("ace-canonical-" + std::to_string(std::random_device{}()));
    fs::path file;
};

} // namespace

// 场景:同一个文件用各种写法来问:带 .. 的、经过 junction 的、经过符号链接(绝对和相对的目标)的、大小写不同的。
// 期望:得到的都是磁盘上那一个位置,逐字相同。
TEST_F(CanonicalFilePath, SpellingsOfOneFileAgree) {
    EXPECT_EQ(resolved(file), file);
    EXPECT_EQ(resolved(root / "real" / ".." / "real" / file.filename()), file);
    const auto alias = folder_alias();
    ASSERT_TRUE(fs::exists(alias));
    EXPECT_EQ(resolved(alias / file.filename()), file);
    if (const auto link = file_link(file, "link.xlsx"); !link.empty()) {
        EXPECT_EQ(resolved(link), file);
    }
    // 相对的目标从链接真正所在的文件夹算起,不是从走进来的那个入口。
    if (const auto link = file_link(fs::path("..") / "real" / file.filename(), "real/relative.xlsx"); !link.empty()) {
        EXPECT_EQ(resolved(link), file);
        EXPECT_EQ(resolved(alias / "relative.xlsx"), file);
    }
#ifdef _WIN32
    EXPECT_EQ(resolved(root / "REAL" / path_from_utf8("BUDGET 预算 2026.XLSX")), file);
    EXPECT_EQ(resolved(alias / path_from_utf8("budget 预算 2026.xlsx ")), file); // 名字末尾的空格系统不认
#endif
}

// 场景:没有谁在替换文件时,去问各种特殊的位置:还不存在的文件、上级也不存在、文件夹、根目录、带通配符的名字、超长路径。
// 期望:与以前直接用 weakly_canonical 逐字相同。读过的记录和撤销历史都拿它当键,不能因为换了函数就对不上。
TEST_F(CanonicalFilePath, QuietPlacesAreWhatTheyWereBefore) {
    const auto alias = folder_alias();
    auto deep = alias;
    for (int i = 0; i < 6; ++i) deep /= std::string(60, static_cast<char>('a' + i));
    const std::vector<fs::path> places{
        file, alias / "new.xlsx", alias / "none" / "new.xlsx", alias, alias / "", root, root.root_path(), alias / ".", alias / "..",
        alias / "Budget*.xlsx", deep / "new.xlsx", fs::path("."),
#ifdef _WIN32
        file.native() + L":stream", file.native() + L"::$DATA",
#endif
    };
    for (const auto& place : places) {
        std::error_code ec;
        const auto before = fs::weakly_canonical(place, ec);
        ASSERT_FALSE(ec) << path_to_utf8(place);
        EXPECT_EQ(resolved(place), before) << path_to_utf8(place);
    }
#ifdef _WIN32
    // 唯一的不同:相对路径指向还不存在的文件时,以前原样还回来,文件一出现又变成绝对的,前后两个键。现在始终是绝对的。
    EXPECT_EQ(resolved("not-there.xlsx"), fs::canonical(fs::current_path()) / "not-there.xlsx");
#endif
}

// 场景:用户真的打开一个名字里带 ~RF、或者看着像 Word 临时文件的文件,旁边还有一份名字短一截的;以及一个指向它的链接。
// 期望:名字原样保留,不会当成临时名改写成旁边那一份。
TEST_F(CanonicalFilePath, NamesThatLookTemporaryAreKept) {
    for (const char* name : {"book.xlsx~RF20ae851.TMP", "book~RF20ae851.xlsx", "~WRL0001.tmp"}) {
        write(root / "book.xlsx");
        const auto odd = root / name;
        write(odd);
        EXPECT_EQ(resolved(odd), odd);
        if (const auto link = file_link(odd, "to-odd.xlsx"); !link.empty()) {
            EXPECT_EQ(resolved(link), odd);
            fs::remove(link);
        }
    }
}

// 场景:链接指向的文件不在。期望:给出它指向的位置,而不是链接自己。目标正被替换的那一瞬间也是这个样子,两种情况要一致;
// 按位置判断能不能改时,也不会把指到工作区外面的链接当成里面的文件。
TEST_F(CanonicalFilePath, ALinkToAMissingFileIsWhereItPoints) {
    const auto link = file_link(root / "real" / "gone.xlsx", "dangling.xlsx");
    if (link.empty()) GTEST_SKIP() << "symbolic links unsupported in this environment";
#ifdef _WIN32
    EXPECT_EQ(resolved(link), root / "real" / "gone.xlsx");
#else
    EXPECT_EQ(resolved(link), fs::weakly_canonical(link));
#endif
}

#ifdef _WIN32
// 场景:用 8.3 短名来问(BUDGET~1.XLS)。期望:得到长名。没开短名的卷上测不了,跳过。
TEST_F(CanonicalFilePath, ShortNamesBecomeLongOnes) {
    wchar_t name[1024]{};
    ASSERT_NE(::GetShortPathNameW(file.c_str(), name, 1024), 0u);
    const fs::path shortened(name);
    if (shortened.filename() == file.filename()) GTEST_SKIP() << "this volume has no 8.3 names";
    EXPECT_EQ(resolved(shortened), file);
    test::ReplacedWhileResolving swap(file, test::ReplacedWhileResolving::Stage::InPlace);
    EXPECT_EQ(resolved(shortened), file);
    EXPECT_TRUE(swap.happened());
}

// 场景:规整路径走到一半(文件已经打开、还没问它叫什么)时,存盘把它换掉了:旧文件刚改名、新文件已就位、整个换完三种情形,
// 原样写、经过 junction、经过符号链接、换大小写四种写法。
// 期望:得到的都是这个文件原来的位置。
// 回归表现:得到 …xlsx~RF20ae851.TMP;整个换完时得到 N:\$Extend\$Deleted\001F…,连文件夹都不对。
TEST_F(CanonicalFilePath, AFileReplacedHalfwayThroughStaysWhereItIs) {
    using Stage = test::ReplacedWhileResolving::Stage;
    const auto alias = folder_alias();
    const auto link = file_link(file, "link.xlsx");
    const auto other_case = root / "real" / path_from_utf8("BUDGET 预算 2026.XLSX");
    for (const auto stage : {Stage::InPlace, Stage::Gap, Stage::Done}) {
        for (const auto& asked : {file, alias / file.filename(), link, other_case}) {
            if (asked.empty()) continue;
            write(file);
            test::ReplacedWhileResolving swap(file, stage);
            const auto got = resolved(asked);
            EXPECT_TRUE(swap.happened());
            // 新文件还没就位时磁盘上查不到名字,大小写只能照问的写;锁的键因此不分大小写。
            const auto expected = stage == Stage::Gap && asked == other_case ? other_case : file;
            EXPECT_EQ(got, expected) << path_to_utf8(got) << " asked as " << path_to_utf8(asked) << " stage " << static_cast<int>(stage);
            EXPECT_EQ(file_lock_key(path_to_utf8(got)), file_lock_key(path_to_utf8(file)));
            fs::remove(swap.aside());
        }
    }
}

// 场景:另一条线程用真的 ReplaceFileW 连着存盘,这里不停地问。期望:一次都不错。
// 上一条是主证据;这一条只是用真实的替换再核对一遍,修之前每一百次大约错七次。
TEST_F(CanonicalFilePath, RealSavesNeverShowThrough) {
    std::atomic<bool> done{false};
    JoiningThread saver([&done, this] {
        const auto next = root / "next.tmp";
        while (!done) {
            write(next);
            while (!done && !::ReplaceFileW(file.c_str(), next.c_str(), nullptr, 0, nullptr, nullptr)) ::Sleep(1);
        }
    });
    int wrong = 0;
    for (int i = 0; i < 3000; ++i) wrong += resolved(file) != file;
    done = true;
    saver.join();
    EXPECT_EQ(wrong, 0);
}

// 场景:锁的键。期望:只差大小写的写法是同一个键(中文、带重音的字母也算),不同的文件不是。
TEST_F(CanonicalFilePath, LockKeysIgnoreCase) {
    EXPECT_EQ(file_lock_key("N:\\预算\\Résumé.XLSX"), file_lock_key("n:\\预算\\RÉSUMÉ.xlsx"));
    EXPECT_NE(file_lock_key("N:\\a.xlsx"), file_lock_key("N:\\b.xlsx"));
}
#endif
