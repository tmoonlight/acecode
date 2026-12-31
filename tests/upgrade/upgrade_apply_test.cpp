#include "upgrade/apply.hpp"
#include "upgrade/diagnostics.hpp"
#include "upgrade/package.hpp"
#include "upgrade/upgrade.hpp"
#include "test_support/platform/inherited_file_probe.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

using namespace acecode::upgrade;

namespace {

#ifdef _WIN32
constexpr const char* kHomeEnvName = "USERPROFILE";
void set_home_env(const std::string& value) {
    _putenv_s(kHomeEnvName, value.c_str());
}
void clear_home_env() {
    _putenv_s(kHomeEnvName, "");
}
#else
constexpr const char* kHomeEnvName = "HOME";
void set_home_env(const std::string& value) {
    setenv(kHomeEnvName, value.c_str(), 1);
}
void clear_home_env() {
    unsetenv(kHomeEnvName);
}
#endif

class ScopedHomeOverride {
public:
    explicit ScopedHomeOverride(const fs::path& home) {
        acecode::reset_run_mode_for_test();
        if (const char* current = std::getenv(kHomeEnvName)) {
            previous_ = current;
            had_previous_ = true;
        }
        fs::create_directories(home);
        set_home_env(home.string());
    }

    ~ScopedHomeOverride() {
        if (had_previous_) {
            set_home_env(previous_);
        } else {
            clear_home_env();
        }
        acecode::reset_run_mode_for_test();
    }

private:
    std::string previous_;
    bool had_previous_ = false;
};

fs::path temp_root(const std::string& name) {
    auto p = fs::temp_directory_path() /
             (name + "-" + std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::remove_all(p, ec);
    fs::create_directories(p, ec);
    return p;
}

void write_file(const fs::path& path, const std::string& body) {
    fs::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary);
    ofs << body;
}

std::string read_file(const fs::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

#ifdef _WIN32
class ProcessGuard {
public:
    ~ProcessGuard() { stop(); }

    void stop() {
        if (process_) {
            ::TerminateProcess(process_, 0);
            ::WaitForSingleObject(process_, 5000);
            ::CloseHandle(process_);
            process_ = nullptr;
        }
        if (thread_) {
            ::CloseHandle(thread_);
            thread_ = nullptr;
        }
    }

    HANDLE* process_address() { return &process_; }
    HANDLE* thread_address() { return &thread_; }
    HANDLE process() const { return process_; }

private:
    HANDLE process_ = nullptr;
    HANDLE thread_ = nullptr;
};
#endif

} // namespace

TEST(UpgradeApply, ResolvesCurrentExecutableWithoutArgvZeroFallback) {
    const fs::path executable = current_executable_path("");
    EXPECT_TRUE(executable.is_absolute());
    std::error_code ec;
    EXPECT_TRUE(fs::is_regular_file(executable, ec)) << executable << ": " << ec.message();
}

TEST(UpgradeApply, UsesAcecodeDataDirectoryForUpgradeWorkspace) {
    const fs::path root = temp_root("acecode-workspace-base");
    const fs::path home = root / "home";
    {
        ScopedHomeOverride scoped_home(home);
        EXPECT_EQ(upgrade_workspace_base_dir(), home / ".acecode" / "updates");
    }

    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(UpgradeApply, BuildsAndParsesRunnerArguments) {
    ApplyOptions opts;
    opts.parent_pid = 1234;
    opts.staging_dir = "C:/Temp/staging dir";
    opts.install_dir = "C:/Program Files/ACECode";
    opts.backup_dir = "C:/Temp/backup";

    auto args = build_apply_runner_args(opts);
    ASSERT_EQ(args.front(), "--apply-update");

    std::string err;
    std::vector<std::string> tail(args.begin() + 1, args.end());
    auto parsed = parse_apply_runner_args(tail, &err);
    ASSERT_TRUE(parsed.has_value()) << err;
    EXPECT_EQ(parsed->parent_pid, opts.parent_pid);
    EXPECT_EQ(parsed->staging_dir, opts.staging_dir);
    EXPECT_EQ(parsed->install_dir, opts.install_dir);
    EXPECT_EQ(parsed->backup_dir, opts.backup_dir);
    EXPECT_EQ(quote_command_arg("C:/Program Files/ACECode/acecode.exe"),
              "\"C:/Program Files/ACECode/acecode.exe\"");

    auto runner = make_runner_path(1234, "C:/Program Files/ACECode");
    EXPECT_EQ(runner.parent_path().filename(), ".acecode_update_runner");
#ifdef _WIN32
    EXPECT_EQ(runner.filename(), "acecode_update_runner_1234.exe");
#else
    EXPECT_EQ(runner.filename(), "acecode_update_runner_1234");
#endif
}

TEST(UpgradeApply, AppliesStagedUpdateAndKeepsBackup) {
    fs::path root = temp_root("acecode-apply");
    fs::path install = root / "install";
    fs::path staging = root / "staging";
    fs::path backup = root / "backup";

    write_file(install / "acecode.exe", "old exe");
    write_file(install / "old.txt", "old unrelated");
    write_file(staging / "acecode.exe", "new exe");
    write_file(staging / "share" / "asset.txt", "asset");

    std::string err;
    DiagnosticLog diagnostics("apply_test", root / "logs");
    ASSERT_TRUE(apply_staged_update(staging, install, backup, "windows-x64", &err, &diagnostics)) << err;
    const auto log = read_file(fs::u8path(diagnostics.path()));
    EXPECT_NE(log.find("backup_move"), std::string::npos);
    EXPECT_NE(log.find("install_copy"), std::string::npos);
    EXPECT_EQ(log.find("rollback_started"), std::string::npos);
    EXPECT_EQ(read_file(install / "acecode.exe"), "new exe");
    EXPECT_EQ(read_file(install / "share" / "asset.txt"), "asset");
    EXPECT_EQ(read_file(install / "old.txt"), "old unrelated");
    EXPECT_EQ(read_file(backup / "acecode.exe"), "old exe");
    EXPECT_FALSE(fs::exists(backup / "old.txt"));

    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(UpgradeApply, LegacyMacFlatInstallAcceptsOneAppAndSmallForwarder) {
    const auto root = temp_root("acecode-apply-mac-dedup");
    const auto install = root / "install";
    const auto staging = root / "staging";
    const auto bundle = fs::path("ACECode.app") / "Contents";
    write_file(install / "acecode", "previous standalone executable");
    write_file(install / "user-file.txt", "preserved");
    write_file(staging / "acecode", "small CLI forwarder");
    write_file(staging / bundle / "MacOS" / "ACECode", "desktop");
    write_file(staging / bundle / "MacOS" / "acecode-daemon", "single runtime");
    write_file(staging / bundle / "Resources" / "share" / "acecode" / "models_dev" / "api.json", "{}");
    std::string error;
    const auto package = validate_staged_package(staging, "macos-arm64", &error);
    ASSERT_TRUE(package) << error;
    EXPECT_EQ(package->content_root, staging);
    ASSERT_TRUE(apply_staged_update(staging, install, root / "backup", "macos-arm64", &error)) << error;
    EXPECT_EQ(read_file(install / "acecode"), "small CLI forwarder");
    EXPECT_EQ(read_file(install / bundle / "MacOS" / "acecode-daemon"), "single runtime");
    EXPECT_TRUE(fs::exists(install / bundle / "Resources" / "share" / "acecode" / "models_dev" / "api.json"));
    EXPECT_FALSE(fs::exists(install / "share"));
    EXPECT_EQ(read_file(install / "user-file.txt"), "preserved");
    EXPECT_EQ(read_file(root / "backup" / "acecode"), "previous standalone executable");
    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(UpgradeApply, AllowsSafeUpdateWhenInstallContainsUserDataDirectory) {
    const fs::path root = temp_root("acecode-apply-home-install");
    const fs::path home = root / "home";
    const fs::path staging = root / "staging";
    const fs::path backup = home / ".acecode" / "updates" / "test" / "backup";
    {
        ScopedHomeOverride scoped_home(home);
        write_file(home / "acecode.exe", "old exe");
        write_file(home / ".acecode" / "config.json", "user config");
        write_file(staging / "acecode.exe", "new exe");

        std::string err;
        ASSERT_TRUE(apply_staged_update(
            staging, home, backup, "windows-x64", &err)) << err;
        EXPECT_EQ(read_file(home / "acecode.exe"), "new exe");
        EXPECT_EQ(read_file(home / ".acecode" / "config.json"), "user config");
        EXPECT_EQ(read_file(backup / "acecode.exe"), "old exe");
    }

    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(UpgradeApply, RejectsPackageTargetInsideUserDataDirectory) {
    const fs::path root = temp_root("acecode-apply-user-data-target");
    const fs::path home = root / "home";
    const fs::path staging = root / "staging";
    const fs::path backup = home / ".acecode" / "updates" / "test" / "backup";
    {
        ScopedHomeOverride scoped_home(home);
        write_file(home / "acecode.exe", "old exe");
        write_file(home / ".acecode" / "config.json", "user config");
        write_file(backup / "keep.txt", "keep backup");
        write_file(staging / "acecode.exe", "new exe");
        write_file(staging / ".acecode" / "config.json", "malicious config");

        std::string err;
        EXPECT_FALSE(apply_staged_update(
            staging, home, backup, "windows-x64", &err));
        EXPECT_NE(err.find("ACECode user data"), std::string::npos) << err;
        EXPECT_EQ(read_file(home / "acecode.exe"), "old exe");
        EXPECT_EQ(read_file(home / ".acecode" / "config.json"), "user config");
        EXPECT_EQ(read_file(backup / "keep.txt"), "keep backup");
    }

    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(UpgradeApply, RejectsInstallInsideUserDataDirectory) {
    const fs::path root = temp_root("acecode-apply-user-data-install");
    const fs::path home = root / "home";
    const fs::path install = home / ".acecode" / "bin";
    const fs::path staging = root / "staging";
    const fs::path backup = home / ".acecode" / "updates" / "test" / "backup";
    {
        ScopedHomeOverride scoped_home(home);
        write_file(install / "acecode.exe", "old exe");
        write_file(staging / "acecode.exe", "new exe");

        std::string err;
        EXPECT_FALSE(apply_staged_update(
            staging, install, backup, "windows-x64", &err));
        EXPECT_NE(err.find("ACECode user data"), std::string::npos) << err;
        EXPECT_EQ(read_file(install / "acecode.exe"), "old exe");
        EXPECT_FALSE(fs::exists(backup));
    }

    std::error_code ec;
    fs::remove_all(root, ec);
}

#ifndef _WIN32
TEST(UpgradeApply, PreservesExecutableModeForFlatMacPackage) {
    fs::path root = temp_root("acecode-apply-macos-mode");
    fs::path install = root / "install";
    fs::path staging = root / "staging";
    fs::path backup = root / "backup";

    write_file(install / "acecode", "old executable");
    write_file(staging / "acecode", "new executable");
    std::error_code ec;
    fs::permissions(staging / "acecode",
                    fs::perms::owner_read | fs::perms::owner_write |
                        fs::perms::owner_exec | fs::perms::group_read |
                        fs::perms::group_exec | fs::perms::others_read |
                        fs::perms::others_exec,
                    fs::perm_options::replace, ec);
    ASSERT_FALSE(ec) << ec.message();

    std::string err;
    ASSERT_TRUE(apply_staged_update(staging, install, backup,
                                    "macos-x64", &err))
        << err;
    EXPECT_EQ(read_file(install / "acecode"), "new executable");
    const fs::perms installed_mode = fs::status(install / "acecode", ec).permissions();
    ASSERT_FALSE(ec) << ec.message();
    EXPECT_NE(installed_mode & fs::perms::owner_exec, fs::perms::none);
    EXPECT_NE(installed_mode & fs::perms::group_exec, fs::perms::none);
    EXPECT_NE(installed_mode & fs::perms::others_exec, fs::perms::none);

    fs::remove_all(root, ec);
}
#endif

TEST(UpgradeApply, KeepsRunnerDirectoryInInstallDir) {
    fs::path root = temp_root("acecode-apply-runner-dir");
    fs::path install = root / "install";
    fs::path staging = root / "staging";
    fs::path backup = root / "backup";

    write_file(install / "old.txt", "old");
    write_file(install / ".acecode-update-runner" / "acecode-update-runner-1234.exe",
               "runner");
    write_file(staging / "acecode.exe", "new exe");

    std::string err;
    ASSERT_TRUE(apply_staged_update(staging, install, backup, "windows-x64", &err)) << err;
    EXPECT_EQ(read_file(install / "acecode.exe"), "new exe");
    EXPECT_EQ(read_file(install / "old.txt"), "old");
    EXPECT_EQ(read_file(install / ".acecode-update-runner" /
                        "acecode-update-runner-1234.exe"), "runner");
    EXPECT_FALSE(fs::exists(backup / ".acecode-update-runner"));
    EXPECT_FALSE(fs::exists(backup / "old.txt"));

    std::error_code ec;
    fs::remove_all(root, ec);
}

#ifdef _WIN32
TEST(UpgradeApply, LogsReplacementFailureAndRollbackErrors) {
    const auto root = temp_root("acecode-apply-rollback-log");
    const auto install = root / "install";
    const auto staging = root / "staging";
    const auto backup = root / "backup";
    write_file(install / "acecode.exe", "old exe");
    write_file(staging / "acecode.exe", "new exe");
    write_file(install / "z-blocked.txt", "old locked file");
    write_file(staging / "z-blocked.txt", "replacement");
    DiagnosticLog diagnostics("rollback_test", root / "logs");
    {
        struct FileHandle {
            HANDLE value;
            ~FileHandle() { if (value != INVALID_HANDLE_VALUE) ::CloseHandle(value); }
        } handle{::CreateFileW((install / "z-blocked.txt").c_str(), GENERIC_READ,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
        ASSERT_NE(handle.value, INVALID_HANDLE_VALUE);
        std::string error;
        EXPECT_FALSE(apply_staged_update(staging, install, backup,
            "windows-x64", &error, &diagnostics));
        EXPECT_NE(error.find("failed to move"), std::string::npos);
        const auto text = read_file(fs::u8path(diagnostics.path()));
        EXPECT_NE(text.find("rollback_started"), std::string::npos);
        EXPECT_NE(text.find("rollback_restore"), std::string::npos);
        EXPECT_NE(text.find("rollback_remove"), std::string::npos);
        EXPECT_NE(text.find("\"error_code\":32"), std::string::npos);
        EXPECT_EQ(read_file(install / "acecode.exe"), "old exe");
    }
    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(UpgradeApply, RollbackKeepsUntouchedFilesAfterTheFailurePoint) {
    // 触发场景:安装目录里的 channels/locked.json 被别的进程占着(这里用不带
    // FILE_SHARE_DELETE 的句柄模拟),升级备份它时失败。包里排在它后面的
    // share/later.txt 在安装目录里本来就有,此刻既没备份也没被替换。
    // 处理顺序按层级再按名字:README.md、acecode.exe、channels/locked.json、share/later.txt。
    // 期望:回滚后 share/later.txt 还是原内容;已替换的 acecode.exe 还原成旧版;
    // 本次新写进去的 README.md(原来没有)被清掉;被占用的文件原样留着。
    // 回归:回滚原先按整份包清单删除目标,失败点之后的原有文件被删掉且无从还原,
    // 表现为一次失败的升级之后安装目录里 share/ 下的资源整批消失。
    const auto root = temp_root("acecode-apply-rollback-untouched");
    const auto install = root / "install";
    const auto staging = root / "staging";
    const auto backup = root / "backup";
    write_file(install / "acecode.exe", "old exe");
    write_file(install / "channels" / "locked.json", "old locked");
    write_file(install / "share" / "later.txt", "old later");
    write_file(staging / "README.md", "new readme");
    write_file(staging / "acecode.exe", "new exe");
    write_file(staging / "channels" / "locked.json", "new locked");
    write_file(staging / "share" / "later.txt", "new later");
    {
        struct FileHandle {
            HANDLE value;
            ~FileHandle() { if (value != INVALID_HANDLE_VALUE) ::CloseHandle(value); }
        } handle{::CreateFileW((install / "channels" / "locked.json").c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr)};
        ASSERT_NE(handle.value, INVALID_HANDLE_VALUE);
        std::string error;
        EXPECT_FALSE(apply_staged_update(staging, install, backup, "windows-x64", &error));
        EXPECT_NE(error.find("failed to move"), std::string::npos) << error;
    }
    EXPECT_EQ(read_file(install / "share" / "later.txt"), "old later");
    EXPECT_EQ(read_file(install / "acecode.exe"), "old exe");
    EXPECT_EQ(read_file(install / "channels" / "locked.json"), "old locked");
    EXPECT_FALSE(fs::exists(install / "README.md"));
    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(UpgradeApply, AppliesAgainBeforeRestartKeepingTheRunningBackup) {
    // 触发场景:装完一版后旧程序还在运行(没重启),又往同一个安装目录装更新的版本,
    // 每次用自己的备份目录。第三次安装时有个文件被占用而失败。
    // 期望:第二次成功,第一次的备份(里面是还在运行的旧程序)原样保留;
    // 第三次失败后安装目录回到第二次装好的内容。
    const auto root = temp_root("acecode-apply-twice");
    const auto install = root / "install";
    std::array<wchar_t, MAX_PATH> system_dir{};
    ASSERT_GT(::GetSystemDirectoryW(system_dir.data(),
                                    static_cast<UINT>(system_dir.size())), 0U);
    fs::create_directories(install);
    std::error_code ec;
    fs::copy_file(fs::path(system_dir.data()) / "PING.EXE", install / "acecode.exe", ec);
    ASSERT_FALSE(ec) << ec.message();
    const auto running_size = fs::file_size(install / "acecode.exe");
    write_file(install / "locked.txt", "first");

    std::wstring command = L"\"" + (install / "acecode.exe").wstring() + L"\" -t 127.0.0.1";
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    ASSERT_TRUE(::CreateProcessW(nullptr, mutable_command.data(), nullptr, nullptr, FALSE,
                                 CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process));
    struct Child {
        PROCESS_INFORMATION& info;
        ~Child() {
            ::TerminateProcess(info.hProcess, 0);
            ::WaitForSingleObject(info.hProcess, 5000);
            ::CloseHandle(info.hThread);
            ::CloseHandle(info.hProcess);
        }
    };
    {
        Child child{process};
        for (const std::string version : {"second", "third"}) {
            write_file(root / version / "acecode.exe", version + " exe");
            write_file(root / version / "locked.txt", version);
        }
        std::string error;
        ASSERT_TRUE(apply_staged_update(root / "second", install, root / "backup1",
                                        "windows-x64", &error)) << error;
        {
            struct FileHandle {
                HANDLE value;
                ~FileHandle() { if (value != INVALID_HANDLE_VALUE) ::CloseHandle(value); }
            } handle{::CreateFileW((install / "locked.txt").c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL, nullptr)};
            ASSERT_NE(handle.value, INVALID_HANDLE_VALUE);
            EXPECT_FALSE(apply_staged_update(root / "third", install, root / "backup2",
                                             "windows-x64", &error));
        }
        EXPECT_EQ(read_file(install / "acecode.exe"), "second exe");
        EXPECT_EQ(read_file(install / "locked.txt"), "second");
        ASSERT_TRUE(apply_staged_update(root / "third", install, root / "backup3",
                                        "windows-x64", &error)) << error;
        EXPECT_EQ(read_file(install / "acecode.exe"), "third exe");
        EXPECT_EQ(fs::file_size(root / "backup1" / "acecode.exe"), running_size);
        EXPECT_EQ(read_file(root / "backup3" / "acecode.exe"), "second exe");
    }
    fs::remove_all(root, ec);
}

TEST(UpgradeApply, ReplacesExecutableWhileItIsRunning) {
    fs::path root = temp_root("acecode-apply-running-exe");
    fs::path install = root / "install";
    fs::path staging = root / "staging";
    fs::path backup = root / "backup";
    fs::create_directories(install);

    std::array<wchar_t, MAX_PATH> system_dir{};
    const UINT system_dir_length = ::GetSystemDirectoryW(
        system_dir.data(), static_cast<UINT>(system_dir.size()));
    ASSERT_GT(system_dir_length, 0U);
    ASSERT_LT(system_dir_length, system_dir.size());

    const fs::path running_exe = install / "acecode.exe";
    std::error_code ec;
    fs::copy_file(fs::path(system_dir.data()) / "PING.EXE", running_exe,
                  fs::copy_options::overwrite_existing, ec);
    ASSERT_FALSE(ec) << ec.message();
    write_file(staging / "acecode.exe", "new exe");

    std::wstring command_line = L"\"" + running_exe.wstring() +
                                L"\" -t 127.0.0.1";
    std::vector<wchar_t> mutable_command(command_line.begin(), command_line.end());
    mutable_command.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process_info{};
    ASSERT_TRUE(::CreateProcessW(
        running_exe.c_str(), mutable_command.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process_info))
        << "CreateProcessW error " << ::GetLastError();

    ProcessGuard process;
    *process.process_address() = process_info.hProcess;
    *process.thread_address() = process_info.hThread;
    ASSERT_EQ(::WaitForSingleObject(process.process(), 0), WAIT_TIMEOUT);

    std::string err;
    ASSERT_TRUE(apply_staged_update(staging, install, backup,
                                    "windows-x64", &err))
        << err;
    EXPECT_EQ(read_file(running_exe), "new exe");
    EXPECT_TRUE(fs::is_regular_file(backup / "acecode.exe"));
    EXPECT_GT(fs::file_size(backup / "acecode.exe"), 0U);

    process.stop();
    fs::remove_all(root, ec);
}

TEST(UpgradeApply, UpdateRunnerDoesNotInheritUnrelatedOpenFiles) {
    // 触发场景:升级把替换安装目录的活交给独立的 runner 进程(launch_update_runner),启动它的
    // 那一刻别的线程正用 std::ifstream 读安装目录里的文件(MSVC 运行库打开的句柄默认
    // 可继承,且不允许别人删除 / 改名)。
    // 期望:runner 不带走父进程的任何文件句柄;父进程关掉文件后马上就能给它改名。runner
    // 没有重定向标准流,也不靠句柄和父进程交接(父进程按 --parent-pid 重新打开),
    // 所以它一个句柄都不该继承。
    // 回归:CreateProcessA 以 bInheritHandles=TRUE 启动,runner 把那一刻所有可继承句柄都带走,
    // 而 runner 正是要替换这些文件的进程:父进程退出后句柄还在 runner 自己手里,备份这个
    // 文件时报「另一个程序正在使用此文件」(错误 32),重试多少次都一样。
    //
    // 用空转辅助进程顶替 runner(它忽略 --apply-update 这些参数)。launch_update_runner 不交出
    // 进程句柄,收场靠停止文件:辅助进程看到环境变量指的那个文件出现就退出。
    acecode_test::InheritedFileProbe probe("update-runner-inherit");
    ASSERT_TRUE(probe.reading());
    const fs::path stop_file = probe.root() / "stop";
    struct StopFileEnvironment {
        explicit StopFileEnvironment(const fs::path& file) {
            ::SetEnvironmentVariableW(L"ACECODE_IDLE_CHILD_STOP_FILE", file.c_str());
        }
        ~StopFileEnvironment() {
            ::SetEnvironmentVariableW(L"ACECODE_IDLE_CHILD_STOP_FILE", nullptr);
        }
    } stop_environment(stop_file);

    ApplyOptions options;
    options.parent_pid = ::GetCurrentProcessId();
    options.staging_dir = probe.root() / "staging";
    options.install_dir = probe.root() / "install";
    options.backup_dir = probe.root() / "backup";
    std::string error;
    ASSERT_TRUE(launch_update_runner(acecode::path_from_utf8(acecode_test::idle_child_path()),
                                     options, &error)) << error;

    // 辅助进程刚起来,最多空转 30 秒:改名这一刻它一定还活着。
    const int rename_error = probe.close_and_rename();
    EXPECT_EQ(rename_error, 0);
    write_file(stop_file, "stop");
}
#endif

TEST(UpgradeApply, ReplacesNestedPackageFilesWithoutMovingUnrelatedSiblings) {
    fs::path root = temp_root("acecode-apply-nested");
    fs::path install = root / "install";
    fs::path staging = root / "staging";
    fs::path backup = root / "backup";

    write_file(install / "acecode.exe", "old exe");
    write_file(install / "share" / "asset.txt", "old asset");
    write_file(install / "share" / "local-only.txt", "keep me");
    write_file(install / "apikey-generator-rs" / "locked-sentinel.txt", "do not touch");
    write_file(staging / "acecode.exe", "new exe");
    write_file(staging / "share" / "asset.txt", "new asset");

    std::string err;
    ASSERT_TRUE(apply_staged_update(staging, install, backup, "windows-x64", &err)) << err;
    EXPECT_EQ(read_file(install / "acecode.exe"), "new exe");
    EXPECT_EQ(read_file(install / "share" / "asset.txt"), "new asset");
    EXPECT_EQ(read_file(install / "share" / "local-only.txt"), "keep me");
    EXPECT_EQ(read_file(install / "apikey-generator-rs" / "locked-sentinel.txt"),
              "do not touch");
    EXPECT_EQ(read_file(backup / "acecode.exe"), "old exe");
    EXPECT_EQ(read_file(backup / "share" / "asset.txt"), "old asset");
    EXPECT_FALSE(fs::exists(backup / "share" / "local-only.txt"));
    EXPECT_FALSE(fs::exists(backup / "apikey-generator-rs"));

    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(UpgradeApply, InvalidStageDoesNotModifyInstall) {
    fs::path root = temp_root("acecode-apply-invalid");
    fs::path install = root / "install";
    fs::path staging = root / "staging";
    fs::path backup = root / "backup";

    write_file(install / "old.txt", "old");
    write_file(staging / "readme.txt", "missing exe");

    std::string err;
    EXPECT_FALSE(apply_staged_update(staging, install, backup, "windows-x64", &err));
    EXPECT_EQ(read_file(install / "old.txt"), "old");

    std::error_code ec;
    fs::remove_all(root, ec);
}
