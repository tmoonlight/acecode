#include <gtest/gtest.h>

#include "platform/native_ui/open_in_explorer.hpp"
#include "utils/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

using acecode::path_to_utf8;
using acecode::desktop::decide_file_manager_window_action;
using acecode::desktop::FileManagerWindowAction;
using acecode::desktop::open_in_explorer_response_json;
using acecode::desktop::open_path_in_file_manager;
using acecode::desktop::OpenInExplorerFallback;
using acecode::desktop::OpenInExplorerTargetKind;
using acecode::desktop::resolve_open_in_explorer_target;

namespace {

// 每个用例一个独立目录,里面有 dir/file.txt。
class DesktopOpenInExplorer : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        root_ = fs::weakly_canonical(fs::temp_directory_path()) /
            ("ace_open_" + std::string(info->name()));
        std::error_code ec;
        fs::remove_all(root_, ec);
        fs::create_directories(root_ / "dir");
        file_ = root_ / "dir" / "file.txt";
        std::ofstream(file_) << "x";
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(root_, ec);
    }

    fs::path root_;
    fs::path file_;
};

} // namespace

// 触发场景:空路径、相对路径。
// 期望行为:直接报 invalid_path,不猜它相对哪个目录。
TEST_F(DesktopOpenInExplorer, RejectsEmptyAndRelativePaths) {
    for (const char* path : {"", "   ", "relative/path", "https://example.com/a"}) {
        const auto target = resolve_open_in_explorer_target(path);
        EXPECT_FALSE(target.ok) << path;
        EXPECT_EQ(target.code, "invalid_path") << path;
    }
}

// 触发场景:目标还在,路径里带 .. 或末尾分隔符。
// 期望行为:文件按「选中」、目录按「打开」,都不算退到上级文件夹。
TEST_F(DesktopOpenInExplorer, ExistingTargetsAreOpenedAsIs) {
    const auto file = resolve_open_in_explorer_target(path_to_utf8(root_ / "dir" / ".." / "dir" / "file.txt"));
    ASSERT_TRUE(file.ok) << file.error;
    EXPECT_EQ(file.path, file_);
    EXPECT_EQ(file.kind, OpenInExplorerTargetKind::File);
    EXPECT_EQ(file.fallback, OpenInExplorerFallback::None);

    const auto dir = resolve_open_in_explorer_target(path_to_utf8(root_ / "dir") + "/");
    ASSERT_TRUE(dir.ok) << dir.error;
    EXPECT_EQ(dir.path, root_ / "dir");
    EXPECT_EQ(dir.kind, OpenInExplorerTargetKind::Directory);
}

// 触发场景:对话里的链接指向后来被删掉、移走的文件,或者整个文件夹(例如 worktree)都没了。
// 期望行为:打开离它最近的、还在的上级文件夹,并标明原位置已不存在。
// 回归:本机真实会话抽样里 383 条链接有 83 条是这种,原来一律只弹
// 「打开失败:path is not an existing file or directory」。
TEST_F(DesktopOpenInExplorer, MissingTargetsFallBackToNearestExistingFolder) {
    const std::vector<std::pair<fs::path, fs::path>> cases{
        {root_ / "dir" / "deleted.txt", root_ / "dir"},
        {root_ / "gone" / "deeper" / "deleted.txt", root_},
        {file_ / "not-a-folder" / "x", root_ / "dir" / "file.txt"},
    };
    for (const auto& [requested, expected] : cases) {
        const auto target = resolve_open_in_explorer_target(path_to_utf8(requested));
        ASSERT_TRUE(target.ok) << requested;
        EXPECT_EQ(target.path, expected);
        EXPECT_EQ(target.fallback, OpenInExplorerFallback::Missing);
    }
}

// 触发场景:整条路径上除了根目录什么都不存在。
// 期望行为:报 not_found,不把用户丢到盘符根目录;但文件本来就在根目录下时打开根目录。
TEST_F(DesktopOpenInExplorer, DoesNotFallBackToDriveRootUnlessItIsTheParent) {
    const fs::path drive = root_.root_path();
    const auto far = resolve_open_in_explorer_target(
        path_to_utf8(drive / "ace_no_such_dir" / "deeper" / "x.txt"));
    EXPECT_FALSE(far.ok);
    EXPECT_EQ(far.code, "not_found");
    const auto near = resolve_open_in_explorer_target(path_to_utf8(drive / "ace_no_such_file.txt"));
    ASSERT_TRUE(near.ok) << near.error;
    EXPECT_EQ(near.path, drive);
}

// 触发场景:模型把终端里看到的写法原样写进回复。
// 期望行为:引号、file:// 地址、末尾的行号都能认出来,并落到同一个文件。
TEST_F(DesktopOpenInExplorer, UnderstandsCommonPathSpellings) {
    const std::string plain = path_to_utf8(file_);
    const std::string generic = acecode::path_to_utf8_generic(file_);
    const std::string url = generic.front() == '/' ? "file://" + generic : "file:///" + generic;
    for (const std::string& text : std::vector<std::string>{
             " " + plain + "\n", "\"" + plain + "\"", "`" + plain + "`", url,
             plain + ":12", plain + ":12:3", plain + "#L10", plain + "#L10-L20"}) {
        const auto target = resolve_open_in_explorer_target(text);
        ASSERT_TRUE(target.ok) << text;
        EXPECT_EQ(target.path, file_) << text;
        EXPECT_EQ(target.fallback, OpenInExplorerFallback::None) << text;
    }
}

// 触发场景:file:// 地址里的空格和中文是百分号编码。
// 期望行为:解码后找到文件。
TEST_F(DesktopOpenInExplorer, DecodesFileUrls) {
    const fs::path named = root_ / "dir" / acecode::path_from_utf8("报告 1.txt");
    std::ofstream(named) << "x";
    const std::string generic = acecode::path_to_utf8_generic(root_ / "dir");
    const auto target = resolve_open_in_explorer_target(
        std::string(generic.front() == '/' ? "file://" : "file:///") + generic +
        "/%E6%8A%A5%E5%91%8A%201.txt");
    ASSERT_TRUE(target.ok) << target.error;
    EXPECT_EQ(target.path, named);
}

#ifdef _WIN32
// 触发场景:Git Bash(/n/…)、WSL(/mnt/n/…)、Cygwin 的盘符写法。
// 期望行为:换成 Windows 盘符后找到文件。
// 回归:原来报「path must be absolute」。
TEST_F(DesktopOpenInExplorer, UnderstandsPosixDriveSpellings) {
    std::string rest = acecode::path_to_utf8_generic(file_);
    ASSERT_EQ(rest[1], ':');
    const std::string tail = rest.substr(0, 1) + rest.substr(2);
    for (const char* prefix : {"/", "/mnt/", "/cygdrive/"}) {
        const auto target = resolve_open_in_explorer_target(prefix + tail);
        ASSERT_TRUE(target.ok) << prefix;
        EXPECT_TRUE(fs::equivalent(target.path, file_)) << prefix;
    }
    const auto drive = resolve_open_in_explorer_target(rest.substr(0, 2));
    ASSERT_TRUE(drive.ok);
    EXPECT_EQ(drive.path, root_.root_path());
}

// 触发场景:目录存在,但当前用户没有权限看里面(System Volume Information)。
// 期望行为:在上级文件夹里选中它,并标明原位置打不开。
// 回归:直接打开时资源管理器只弹「位置不可用 / 拒绝访问」,页面却说「已打开文件夹」。
TEST_F(DesktopOpenInExplorer, LockedFolderIsSelectedInItsParent) {
    const fs::path locked = root_.root_path() / "System Volume Information";
    std::error_code ec;
    const fs::directory_iterator probe(locked, ec);
    if (ec != std::errc::permission_denied) GTEST_SKIP() << "no locked folder on this drive";
    for (const fs::path& requested : {locked, locked / "inside" / "x.txt"}) {
        const auto target = resolve_open_in_explorer_target(path_to_utf8(requested));
        ASSERT_TRUE(target.ok) << requested;
        EXPECT_EQ(target.path, locked);
        EXPECT_EQ(target.kind, OpenInExplorerTargetKind::File);
        EXPECT_EQ(target.fallback, OpenInExplorerFallback::Unsupported);
    }
}

// 触发场景:node_modules 之类的深层目录,整条路径超过 260 个字符。
// 期望行为:交给资源管理器的路径一定不到 260 个字符(短名,或者最近的上级文件夹)。
// 回归:原来报「failed to inspect path」。
TEST_F(DesktopOpenInExplorer, LongPathsAreShortenedOrFallBack) {
    fs::path deep = root_;
    for (int i = 0; i < 6; ++i) deep /= std::string(45, static_cast<char>('a' + i));
    const fs::path extended = acecode::to_extended_length_path(deep);
    fs::create_directories(extended);
    const auto target = resolve_open_in_explorer_target(path_to_utf8(deep));
    ASSERT_TRUE(target.ok) << target.error;
    EXPECT_LT(target.path.native().size(), 260u);
    EXPECT_TRUE(fs::is_directory(target.path));
    std::error_code ec;
    fs::remove_all(acecode::to_extended_length_path(root_), ec);
}
#endif

// 触发场景:系统文件管理器拒绝打开目标(例如没有权限的目录)。
// 期望行为:再试它的上级文件夹,并标明原位置打不开。
TEST_F(DesktopOpenInExplorer, RetriesParentWhenLauncherRejectsTarget) {
    std::vector<fs::path> launched;
    const auto result = open_path_in_file_manager(
        path_to_utf8(root_ / "dir"),
        [&](const fs::path& path, OpenInExplorerTargetKind, std::string& error) {
            launched.push_back(path);
            error = "denied";
            return launched.size() == 2;
        });
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(launched, (std::vector<fs::path>{root_ / "dir", root_}));
    EXPECT_EQ(result.fallback, OpenInExplorerFallback::Unsupported);
    EXPECT_EQ(result.opened_path, path_to_utf8(root_));
}

// 触发场景:打开成功 / 两次都失败 / 路径不合法。
// 期望行为:成功时把种类传给 launcher;失败带回原因;路径不合法时不调用 launcher。
TEST_F(DesktopOpenInExplorer, ReportsLauncherOutcome) {
    auto kind = OpenInExplorerTargetKind::Directory;
    const auto ok = open_path_in_file_manager(
        path_to_utf8(file_),
        [&](const fs::path&, OpenInExplorerTargetKind value, std::string&) {
            kind = value;
            return true;
        });
    EXPECT_TRUE(ok.ok);
    EXPECT_EQ(kind, OpenInExplorerTargetKind::File);

    int calls = 0;
    auto reject = [&](const fs::path&, OpenInExplorerTargetKind, std::string& error) {
        ++calls;
        error = "mock failure";
        return false;
    };
    const auto failed = open_path_in_file_manager(path_to_utf8(file_), reject);
    EXPECT_FALSE(failed.ok);
    EXPECT_EQ(failed.code, "launch_failed");
    EXPECT_EQ(failed.error, "mock failure");

    calls = 0;
    EXPECT_FALSE(open_path_in_file_manager("relative/path", reject).ok);
    EXPECT_EQ(calls, 0);
}

// 触发场景:bridge 和 REST 把结果回给页面。
// 期望行为:页面靠 fallback / code 选文案,正常打开时不带 fallback。
TEST_F(DesktopOpenInExplorer, ResponseJsonCarriesFallbackAndCode) {
    EXPECT_EQ(nlohmann::json::parse(open_in_explorer_response_json(
                  {true, "", "", "C:/a", OpenInExplorerFallback::None})),
              (nlohmann::json{{"ok", true}, {"path", "C:/a"}}));
    EXPECT_EQ(nlohmann::json::parse(open_in_explorer_response_json(
                  {true, "", "", "C:/a", OpenInExplorerFallback::Missing}))["fallback"],
              "missing");
    EXPECT_EQ(nlohmann::json::parse(open_in_explorer_response_json(
                  {false, "why", "not_found", "", OpenInExplorerFallback::None})),
              (nlohmann::json{{"ok", false}, {"code", "not_found"}, {"error", "why"}}));
}

// 下面几条守的是「打开文件夹后资源管理器窗口要不要由我们拉到前台」。
// 句柄用整数代替 HWND:1 = ACECode 窗口,2 = 资源管理器窗口,3 = 其它程序窗口。

// 触发场景:点「在资源管理器中显示」后,资源管理器自己拿到了前台。
// 期望行为:不再动它,避免重复激活造成闪烁。
TEST(DesktopOpenInExplorerWindow, LeavesFileManagerAloneWhenItAlreadyHasForeground) {
    EXPECT_EQ(decide_file_manager_window_action(1, 2, 2), FileManagerWindowAction::None);
}

// 触发场景:资源管理器窗口出来了,但前台仍是发起打开的 ACECode 窗口
// (Explorer 抢前台被系统拒绝,新窗口被压在 ACECode 后面)。
// 期望行为:由我们拉到前台。
// 回归:改用 SHOpenFolderAndSelectItems 之前担心的就是窗口开在后面、只在任务栏闪。
TEST(DesktopOpenInExplorerWindow, RaisesFileManagerStuckBehindRequestingWindow) {
    EXPECT_EQ(decide_file_manager_window_action(1, 1, 2), FileManagerWindowAction::Raise);
}

// 触发场景:前台切换的瞬间 GetForegroundWindow 返回 0(没有任何窗口在前台)。
// 期望行为:当作还没人接手,照样拉起,否则这次打开会停在后面。
TEST(DesktopOpenInExplorerWindow, RaisesFileManagerWhenForegroundIsMomentarilyEmpty) {
    EXPECT_EQ(decide_file_manager_window_action(1, 0, 2), FileManagerWindowAction::Raise);
}

// 触发场景:等窗口出现的这段时间里(目录约 0.3 秒),用户已经切到别的程序。
// 期望行为:不抢焦点,用户切走就尊重用户。
TEST(DesktopOpenInExplorerWindow, DoesNotStealFocusAfterUserSwitchedAway) {
    EXPECT_EQ(decide_file_manager_window_action(1, 3, 2), FileManagerWindowAction::None);
}

// 触发场景:2 秒内没找到显示目标文件夹的资源管理器窗口(窗口句柄 0)。
// 期望行为:什么都不做,不能对空句柄调置前 / 置顶。
TEST(DesktopOpenInExplorerWindow, DoesNothingWhenFileManagerWindowWasNotFound) {
    EXPECT_EQ(decide_file_manager_window_action(1, 1, 0), FileManagerWindowAction::None);
    EXPECT_EQ(decide_file_manager_window_action(1, 0, 0), FileManagerWindowAction::None);
}
