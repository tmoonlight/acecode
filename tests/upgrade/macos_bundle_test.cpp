#include "upgrade/macos_bundle.hpp"
#ifdef __APPLE__
#include "upgrade/macos_app_installer.hpp"
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace {

class TempDir {
public:
    explicit TempDir(const std::string& label) {
        path_ = fs::temp_directory_path() /
            (label + "-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        std::error_code ec;
        fs::create_directories(path_, ec);
        EXPECT_FALSE(ec) << ec.message();
    }

    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }

    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

void write_file(const fs::path& path) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << "fixture";
}

void create_bundle(const fs::path& bundle) {
    write_file(bundle / "Contents" / "Info.plist");
    write_file(bundle / "Contents" / "MacOS" / "ACECode");
    write_file(bundle / "Contents" / "MacOS" / "acecode-daemon");
}

} // namespace

TEST(MacosBundleLayout, FindsEnclosingBundleOnlyForBundledDaemon) {
    const fs::path app = fs::path("/Users/test/Applications/ACECode.app");
    const fs::path daemon = app / "Contents" / "MacOS" / "acecode-daemon";

    auto found = acecode::upgrade::macos_app_bundle_from_executable(daemon);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(*found, app);

    EXPECT_FALSE(acecode::upgrade::macos_app_bundle_from_executable(
        app / "Contents" / "MacOS" / "ACECode"));
    EXPECT_FALSE(acecode::upgrade::macos_app_bundle_from_executable(
        fs::path("/usr/local/bin/acecode")));
    EXPECT_FALSE(acecode::upgrade::macos_app_bundle_from_executable(
        fs::path("ACECode.app/Contents/MacOS/acecode-daemon")));
}

TEST(MacosBundleLayout, RenamedBackupIsNeverTreatedAsAStandaloneCli) {
    const fs::path backup = "/Users/test/Applications/.ACECode-1234.previous.app";
    const auto found = acecode::upgrade::macos_app_bundle_from_executable(
        backup / "Contents" / "MacOS" / "acecode-daemon");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(*found, backup);
    EXPECT_FALSE(acecode::upgrade::macos_app_install_path_is_safe(*found));
}

TEST(MacosBundleLayout, FindsDirectAndSingleWrapperStagedApps) {
    TempDir direct("acecode-macos-stage-direct");
    create_bundle(direct.path() / "ACECode.app");
    std::string error;
    auto direct_result = acecode::upgrade::find_staged_macos_app_bundle(
        direct.path(), &error);
    ASSERT_TRUE(direct_result.has_value()) << error;
    EXPECT_EQ(*direct_result, direct.path() / "ACECode.app");

    TempDir wrapped("acecode-macos-stage-wrapped");
    create_bundle(wrapped.path() / "acecode-macos-arm64" / "ACECode.app");
    auto wrapped_result = acecode::upgrade::find_staged_macos_app_bundle(
        wrapped.path(), &error);
    ASSERT_TRUE(wrapped_result.has_value()) << error;
    EXPECT_EQ(*wrapped_result,
              wrapped.path() / "acecode-macos-arm64" / "ACECode.app");
}

TEST(MacosBundleLayout, RejectsIncompleteAmbiguousAndSymlinkedApps) {
    TempDir incomplete("acecode-macos-stage-incomplete");
    write_file(incomplete.path() / "ACECode.app" / "Contents" / "Info.plist");
    std::string error;
    EXPECT_FALSE(acecode::upgrade::find_staged_macos_app_bundle(
        incomplete.path(), &error));
    EXPECT_NE(error.find("complete ACECode.app"), std::string::npos);

    TempDir ambiguous("acecode-macos-stage-ambiguous");
    create_bundle(ambiguous.path() / "one" / "ACECode.app");
    create_bundle(ambiguous.path() / "two" / "ACECode.app");
    EXPECT_FALSE(acecode::upgrade::find_staged_macos_app_bundle(
        ambiguous.path(), &error));

    TempDir symlinked("acecode-macos-stage-symlinked");
    TempDir source("acecode-macos-stage-source");
    create_bundle(source.path() / "ACECode.app");
    std::error_code ec;
    fs::create_directory_symlink(source.path() / "ACECode.app",
                                 symlinked.path() / "ACECode.app", ec);
    if (!ec) {
        EXPECT_FALSE(acecode::upgrade::find_staged_macos_app_bundle(
            symlinked.path(), &error));
    }
}

TEST(MacosBundleInstallPath, AcceptsRealArbitraryLocation) {
    TempDir temp("acecode-macos-custom-location");
    const fs::path installed = fs::canonical(temp.path()) /
        "My Tools" / "ACECode.app";
    create_bundle(installed);
    std::string error;
    EXPECT_TRUE(acecode::upgrade::macos_app_install_path_is_safe(installed, &error))
        << error;
}

TEST(MacosBundleInstallPath, RejectsUnsafeLocations) {
    TempDir temp("acecode-macos-unsafe-location");
    const fs::path root = fs::canonical(temp.path());
    for (const auto& relative : {"Other.app", "Outer.app/ACECode.app",
                                 "Outer.APP/Tools/ACECode.app",
                                 ".acecode-stage-test/ACECode.app",
                                 ".acecode_update_test/previous/ACECode.app",
                                 "AppTranslocation/id/d/ACECode.app"}) {
        const fs::path installed = root / relative;
        create_bundle(installed);
        EXPECT_FALSE(acecode::upgrade::macos_app_install_path_is_safe(installed))
            << installed;
    }
    const fs::path installed = root / "real" / "ACECode.app";
    create_bundle(installed);
    EXPECT_FALSE(acecode::upgrade::macos_app_install_path_is_safe({}));
    EXPECT_FALSE(acecode::upgrade::macos_app_install_path_is_safe("ACECode.app"));
    EXPECT_FALSE(acecode::upgrade::macos_app_install_path_is_safe(root / "ACECode.app"));
    EXPECT_FALSE(acecode::upgrade::macos_app_install_path_is_safe(
        root / "real" / "." / "ACECode.app"));

    std::error_code ec;
    fs::create_directory_symlink(installed, root / "ACECode.app", ec);
    if (ec) GTEST_SKIP() << "directory symlinks unavailable: " << ec.message();
    EXPECT_FALSE(acecode::upgrade::macos_app_install_path_is_safe(root / "ACECode.app"));
    fs::create_directory_symlink(root / "real", root / "alias", ec);
    ASSERT_FALSE(ec) << ec.message();
    EXPECT_FALSE(acecode::upgrade::macos_app_install_path_is_safe(
        root / "alias" / "ACECode.app"));
    fs::create_directories(root / "real" / "nested");
    create_bundle(root / "real" / "nested" / "ACECode.app");
    EXPECT_FALSE(acecode::upgrade::macos_app_install_path_is_safe(
        root / "alias" / "nested" / "ACECode.app"));
}

TEST(MacosAppUpdateWorkspace, KeepsAppNamesAndCleansCancelledEmptyWorkspace) {
    TempDir temp("acecode-macos-update-cancel");
    const fs::path root = fs::canonical(temp.path()) / ".acecode-update-test";
    {
        acecode::upgrade::MacosAppUpdateWorkspace workspace(root);
        std::string error;
        ASSERT_TRUE(workspace.create(&error)) << error;
        const auto app = workspace.previous_bundle();
        EXPECT_EQ(app, root / "previous" / "ACECode.app");
        EXPECT_TRUE(fs::is_directory(app.parent_path()));
#ifndef _WIN32
        EXPECT_EQ(fs::status(app.parent_path()).permissions() & fs::perms::all,
                  fs::perms::owner_all);
        EXPECT_EQ(fs::status(root).permissions() & fs::perms::all, fs::perms::owner_all);
#endif
        EXPECT_FALSE(workspace.create(&error));
    }
    EXPECT_FALSE(fs::exists(root));
}

TEST(MacosAppUpdateWorkspace, DoesNotAdoptExistingDirectoryOrSymlink) {
    TempDir temp("acecode-macos-update-collision");
    const fs::path root = fs::canonical(temp.path());
    const fs::path existing = root / ".acecode-update-existing";
    fs::create_directory(existing);
    {
        acecode::upgrade::MacosAppUpdateWorkspace workspace(existing);
        std::string error;
        EXPECT_FALSE(workspace.create(&error));
        EXPECT_FALSE(error.empty());
    }
    EXPECT_TRUE(fs::is_directory(existing));
    write_file(existing / "sentinel");
    const fs::path alias = root / ".acecode-update-alias";
    std::error_code ec;
    fs::create_directory_symlink(existing, alias, ec);
    if (ec) GTEST_SKIP() << "directory symlinks unavailable: " << ec.message();
    {
        acecode::upgrade::MacosAppUpdateWorkspace workspace(alias);
        EXPECT_FALSE(workspace.create());
    }
    EXPECT_TRUE(fs::is_symlink(alias));
    EXPECT_TRUE(fs::is_regular_file(existing / "sentinel"));
    EXPECT_FALSE(fs::exists(existing / "previous"));
}

TEST(MacosAppUpdateWorkspace, PreservesNamedBackupAndRejectsItsSelfUpdate) {
    TempDir temp("acecode-macos-update-preserve");
    const fs::path root = fs::canonical(temp.path()) / ".acecode-update-test";
    fs::path backup;
    {
        acecode::upgrade::MacosAppUpdateWorkspace workspace(root);
        ASSERT_TRUE(workspace.create());
        backup = workspace.previous_bundle();
        create_bundle(backup);
    }
    EXPECT_TRUE(fs::is_regular_file(backup / "Contents" / "Info.plist"));
    EXPECT_FALSE(acecode::upgrade::macos_app_install_path_is_safe(backup));
}

#ifdef __APPLE__
TEST(MacosAppUpdateWorkspace, RepeatedExchangeKeepsDirectoryAndMovesCompletePayload) {
    TempDir temp("acecode-macos-update-replace");
    const fs::path parent = fs::canonical(temp.path());
    const fs::path installed = parent / "ACECode.app";
    create_bundle(installed);
    write_file(installed / "Contents" / "version-0");
    struct stat original{};
    ASSERT_EQ(::stat(installed.c_str(), &original), 0);
    for (int version = 1; version <= 2; ++version) {
        acecode::upgrade::MacosAppUpdateWorkspace workspace(
            parent / (".acecode_update_" + std::to_string(version)));
        ASSERT_TRUE(workspace.create());
        const auto backup = workspace.previous_bundle();
        create_bundle(backup);
        const auto previous = "version-" + std::to_string(version - 1);
        const auto next = "version-" + std::to_string(version);
        write_file(backup / "Contents" / next);
        std::string error;
        ASSERT_TRUE(workspace.exchange_contents(installed, &error)) << error;
        struct stat current{};
        ASSERT_EQ(::stat(installed.c_str(), &current), 0);
        EXPECT_EQ(current.st_ino, original.st_ino);
        EXPECT_TRUE(fs::exists(installed / "Contents" / next));
        EXPECT_FALSE(fs::exists(installed / "Contents" / previous));
        EXPECT_TRUE(fs::exists(backup / "Contents" / previous));
        EXPECT_FALSE(fs::exists(backup / "Contents" / next));
        EXPECT_FALSE(acecode::upgrade::macos_app_install_path_is_safe(backup));
    }
}

TEST(MacosAppUpdateWorkspace, ReverseExchangeRestoresOriginalAndCleansContainers) {
    TempDir temp("acecode-macos-update-rollback");
    const fs::path parent = fs::canonical(temp.path());
    const fs::path installed = parent / "ACECode.app";
    const fs::path root = parent / ".acecode_update_test";
    create_bundle(installed);
    write_file(installed / "Contents" / "old");
    {
        acecode::upgrade::MacosAppUpdateWorkspace workspace(root);
        ASSERT_TRUE(workspace.create());
        create_bundle(workspace.previous_bundle());
        ASSERT_TRUE(workspace.exchange_contents(installed));
        ASSERT_FALSE(fs::exists(installed / "Contents" / "old"));
        ASSERT_TRUE(workspace.exchange_contents(installed));
        fs::remove_all(workspace.previous_bundle());
    }
    EXPECT_TRUE(fs::exists(installed / "Contents" / "old"));
    EXPECT_FALSE(fs::exists(root));
}

TEST(MacosAppUpdateWorkspace, UnsafeContentsStopsExchangeAndPreservesBackup) {
    TempDir temp("acecode-macos-update-unsafe");
    const fs::path parent = fs::canonical(temp.path());
    const fs::path installed = parent / "ACECode.app";
    create_bundle(installed);
    write_file(installed / "Contents" / "old");
    fs::path backup;
    {
        acecode::upgrade::MacosAppUpdateWorkspace workspace(parent / ".acecode_update_test");
        ASSERT_TRUE(workspace.create());
        backup = workspace.previous_bundle();
        create_bundle(backup);
        ASSERT_TRUE(workspace.exchange_contents(installed));
        fs::rename(installed / "Contents", parent / "outside");
        fs::create_directory_symlink(parent / "outside", installed / "Contents");
        EXPECT_FALSE(workspace.exchange_contents(installed));
    }
    EXPECT_TRUE(fs::is_symlink(installed / "Contents"));
    EXPECT_TRUE(fs::exists(backup / "Contents" / "old"));
    EXPECT_FALSE(fs::exists(parent / "outside" / "old"));
}

TEST(MacosBundleInstaller, UnwritableParentOrBundleFailsWithoutMutation) {
    if (::geteuid() == 0) GTEST_SKIP() << "root bypasses directory permissions";
    TempDir temp("acecode-macos-read-only-parent");
    const fs::path parent = fs::canonical(temp.path()) / "Read Only";
    const fs::path installed = parent / "ACECode.app";
    create_bundle(installed);
    for (const auto& directory : {parent, installed}) {
        fs::permissions(directory, fs::perms::owner_read | fs::perms::owner_exec);
        std::string error;
        const bool accepted = acecode::upgrade::preflight_macos_app_update(
            installed, installed, "9.9.9", &error);
        fs::permissions(directory, fs::perms::owner_all);
        EXPECT_FALSE(accepted);
        EXPECT_NE(error.find("cannot modify " + directory.string()), std::string::npos) << error;
        EXPECT_TRUE(fs::is_directory(installed));
    }
}

TEST(MacosBundleInstaller, ArbitraryInstallPathStillRequiresSignatureWithoutMutation) {
    TempDir temp("acecode-macos-install-preflight");
    const fs::path installed = fs::canonical(temp.path()) / "ACECode.app";
    const fs::path candidate = temp.path() / "candidate" / "ACECode.app";
    create_bundle(installed);
    create_bundle(candidate);
    write_file(installed / "sentinel.txt");

    std::string error;
    EXPECT_FALSE(acecode::upgrade::preflight_macos_app_update(
        installed, candidate, "9.9.9", &error));
    EXPECT_NE(error.find("signature"), std::string::npos) << error;
    EXPECT_TRUE(fs::is_regular_file(installed / "sentinel.txt"));
    EXPECT_TRUE(fs::is_directory(candidate));
}
#endif
