#include <gtest/gtest.h>

#include "hooks/hook_manager.hpp"
#include "platform/process/process_runner.hpp"
#include "test_support/platform/inherited_file_probe.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

TEST(HookRunner, SendsPayloadOnStdinWithZeroTimeoutAsInfinite) {
    acecode::platform::ProcessSpec cmd;
#ifdef _WIN32
    cmd.command = "cmd.exe";
    cmd.args = {"/c", "more"};
#else
    cmd.command = "/bin/cat";
#endif

    auto result = acecode::run_hook_process(cmd, "hello hook\n", 0, "");
    EXPECT_TRUE(result.started) << result.error;
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.exit_code, 0);
    EXPECT_NE(result.output.find("hello hook"), std::string::npos);
}

TEST(HookRunner, LargeStdinIsDeliveredCompletelyWhileDrainingOutput) {
    acecode::platform::ProcessSpec cmd;
#ifdef _WIN32
    cmd.command = "powershell.exe";
    cmd.args = {"-NoLogo", "-NoProfile", "-NonInteractive", "-Command",
                "[Console]::OpenStandardInput().CopyTo([Console]::OpenStandardOutput())"};
#else
    cmd.command = "/bin/cat";
#endif
    const std::string payload = std::string(256 * 1024, 'x') + "\n";
    acecode::HookProcessOptions options;
    options.timeout_ms = 5000;
    options.max_stdout_bytes = payload.size() + 1024;
    const auto result = acecode::run_hook_process(cmd, payload, "", options);
    EXPECT_TRUE(result.started) << result.error;
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.exit_code, 0);
    EXPECT_EQ(std::count(result.stdout_text.begin(), result.stdout_text.end(), 'x'), 256 * 1024);
}

TEST(HookRunner, ShellCommandRunsThroughPlatformShellWithStdin) {
#ifdef _WIN32
    const std::string command = "more";
#else
    const std::string command = "cat";
#endif
    auto result = acecode::run_hook_shell_command(command, "hello shell hook\n", 3000, "");
    EXPECT_TRUE(result.started) << result.error;
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.exit_code, 0);
    EXPECT_NE(result.stdout_text.find("hello shell hook"), std::string::npos);
}

TEST(HookRunner, ShellCommandReceivesExactEnvironmentOverride) {
    const std::string expected = "修复 \"登录\" & deploy %PATH% $HOME";
    acecode::HookEnvironment environment{
        {"ACECODE_HOOK_SESSION_TITLE", expected},
    };
#ifdef _WIN32
    const std::string command =
        "powershell.exe -NoLogo -NoProfile -NonInteractive -Command "
        "\"[Console]::Out.Write($env:ACECODE_HOOK_SESSION_TITLE)\"";
#else
    const std::string command = "printf '%s' \"$ACECODE_HOOK_SESSION_TITLE\"";
#endif
    auto result = acecode::run_hook_shell_command(
        command, "", 3000, "", environment);
    EXPECT_TRUE(result.started) << result.error;
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.exit_code, 0) << result.stderr_text;
    EXPECT_EQ(result.stdout_text, expected);
}

TEST(HookRunner, PositiveTimeoutTerminatesLongRunningHook) {
    acecode::platform::ProcessSpec cmd;
#ifdef _WIN32
    cmd.command = "cmd.exe";
    cmd.args = {"/c", "ping -n 3 127.0.0.1 > nul"};
#else
    cmd.command = "/bin/sh";
    cmd.args = {"-c", "sleep 2"};
#endif

    auto result = acecode::run_hook_process(cmd, "", 50, "");
    EXPECT_TRUE(result.started) << result.error;
    EXPECT_TRUE(result.timed_out);
}

TEST(HookRunner, BoundedOptionsAbortLongRunningProcess) {
    acecode::platform::ProcessSpec cmd;
#ifdef _WIN32
    cmd.command = "cmd.exe";
    cmd.args = {"/d", "/s", "/c", "ping -n 6 127.0.0.1 > nul"};
#else
    cmd.command = "/bin/sh";
    cmd.args = {"-c", "sleep 5"};
#endif

    std::atomic<bool> abort{false};
    acecode::HookProcessOptions options;
    options.timeout_ms = 5000;
    options.abort_flag = &abort;
    options.terminate_process_tree = true;

    std::thread canceller([&abort] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        abort.store(true);
    });
    const auto started = std::chrono::steady_clock::now();
    auto result = acecode::run_hook_process(cmd, "", "", options);
    canceller.join();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);

    EXPECT_TRUE(result.started) << result.error;
    EXPECT_TRUE(result.aborted);
    EXPECT_FALSE(result.timed_out);
    EXPECT_LT(elapsed.count(), 2000);
}

#ifdef _WIN32
TEST(HookRunner, ChildDoesNotInheritUnrelatedOpenFiles) {
    // 触发场景:通用子进程运行器(hooks、grep、git 调用、终端探测都走这里)起子进程的
    // 那一刻,别的线程正用 std::ifstream 读文件(MSVC 运行库打开的句柄默认可继承,且不允许
    // 别人删除 / 改名)。多数调用很快结束,但 hook 命令可以跑很久,它再起的后台进程更久。
    // 期望:子进程只拿到自己的三个标准流;父进程关掉文件后马上就能给它改名。
    // 回归:CreateProcessW 以 bInheritHandles=TRUE 启动且没有限定句柄清单,子进程把那一刻
    // 所有可继承句柄都带走。实际表现:这个文件在命令(以及它留下的后台进程)结束之前
    // 改不了名、删不掉,报「另一个程序正在使用此文件」(错误 32)。
    //
    // 运行器是同步的:返回时子进程已经退出、带走的句柄也放了,所以改名必须趁它还在跑。
    // 命令先写一个标记文件报告「已经起来了」再空转;主线程看到标记后改名,然后中止命令。
    acecode_test::InheritedFileProbe probe("hook-inherit");
    ASSERT_TRUE(probe.reading());
    const auto marker = probe.root() / "started";
    const std::string command = "echo started> \"" + acecode::path_to_utf8(marker) +
                                "\" & \"" + acecode_test::idle_child_path() + "\"";

    std::atomic<bool> abort{false};
    acecode::HookProcessOptions options;
    options.timeout_ms = 20000;
    options.abort_flag = &abort;
    options.terminate_process_tree = true;
    acecode::HookProcessResult result;
    std::thread runner([&result, &options, &command] {
        result = acecode::run_hook_shell_command(command, "", "", options);
    });

    bool child_started = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        std::error_code ec;
        if (std::filesystem::exists(marker, ec)) {
            child_started = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    const int rename_error = probe.close_and_rename();
    abort.store(true);
    runner.join();

    ASSERT_TRUE(child_started) << result.error;
    // 是被中止的而不是自己结束的:改名那一刻命令还在跑,结果才说明问题。
    EXPECT_TRUE(result.aborted);
    EXPECT_EQ(rename_error, 0);
}
#endif

namespace {

// 起一个后台进程后立刻退出的命令(像 Edge 的启动器):后台进程等 seconds 秒后在 cwd 里写 marker.txt。
std::string background_marker_command(int seconds) {
#ifdef _WIN32
    // ping -n N 大约等 N-1 秒。
    return "start \"\" /b cmd /d /c \"ping -n " + std::to_string(seconds + 1) +
           " 127.0.0.1 >nul & echo done>marker.txt\"";
#else
    return "(sleep " + std::to_string(seconds) + "; echo done > marker.txt) &";
#endif
}

std::filesystem::path fresh_dir(const std::string& name) {
    const auto dir = std::filesystem::temp_directory_path() /
        ("acecode-tree-" + name + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    return dir;
}

} // namespace

// 场景:命令起了一个后台进程就退出,活由后台进程稍后做完(Edge 截图就是这样:启动器几十毫秒退出,
// 真正的浏览器稍后写出截图)。调用方给了 tree_done:看到后台进程的产物才算完。
// 期望:直接子进程退出后运行器继续等,直到 tree_done 为真才返回;不算超时,产物已经在了。
// 回归:没有这个选项时,terminate_process_tree 在直接子进程退出时就关掉作业对象,后台进程被一起
// 结束,截图永远写不出来;不挂进程树又会在浏览器卡住时留下一堆进程。
TEST(HookRunner, TreeDoneKeepsTheTreeAliveAfterTheLauncherExits) {
    const auto dir = fresh_dir("done");
    const auto marker = dir / "marker.txt";
    acecode::HookProcessOptions options;
    options.timeout_ms = 15000;
    options.terminate_process_tree = true;
    options.tree_done = [&marker] {
        std::error_code ec;
        return std::filesystem::exists(marker, ec);
    };
    const auto result =
        acecode::run_hook_shell_command(background_marker_command(1), "", acecode::path_to_utf8(dir), options);
    EXPECT_TRUE(result.started) << result.error;
    EXPECT_FALSE(result.timed_out);
    EXPECT_TRUE(std::filesystem::exists(marker));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// 场景:同样的后台进程要 3 秒才做完,tree_done 一直不成立(像浏览器里的图脚本死循环),超时 600 毫秒。
// 期望:按超时返回,并且剩下的后台进程被结束:之后再等 4 秒,产物也不会出现。
TEST(HookRunner, TreeDoneTimeoutKillsWhatIsLeftOfTheTree) {
    const auto dir = fresh_dir("timeout");
    const auto marker = dir / "marker.txt";
    acecode::HookProcessOptions options;
    options.timeout_ms = 600;
    options.terminate_process_tree = true;
    options.tree_done = [] { return false; };
    const auto started = std::chrono::steady_clock::now();
    const auto result =
        acecode::run_hook_shell_command(background_marker_command(3), "", acecode::path_to_utf8(dir), options);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    EXPECT_TRUE(result.started) << result.error;
    EXPECT_TRUE(result.timed_out);
    EXPECT_LT(elapsed.count(), 3000);
    std::this_thread::sleep_for(std::chrono::seconds(4));
    EXPECT_FALSE(std::filesystem::exists(marker));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST(HookRunner, BoundedOptionsStopAtStdoutLineLimit) {
    acecode::platform::ProcessSpec cmd;
#ifdef _WIN32
    cmd.command = "powershell.exe";
    cmd.args = {"-NoLogo", "-NoProfile", "-NonInteractive", "-Command",
                "1..50 | ForEach-Object { Write-Output ('line-' + $_) }; "
                "Start-Sleep -Seconds 5"};
#else
    cmd.command = "/bin/sh";
    cmd.args = {"-c", "i=0; while [ $i -lt 50 ]; do echo line-$i; "
                         "i=$((i+1)); done; sleep 5"};
#endif

    acecode::HookProcessOptions options;
    options.timeout_ms = 5000;
    options.max_stdout_lines = 3;
    options.terminate_on_stdout_limit = true;
    options.terminate_process_tree = true;
    options.append_output_truncation_notice = false;

    const auto started = std::chrono::steady_clock::now();
    auto result = acecode::run_hook_process(cmd, "", "", options);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);

    EXPECT_TRUE(result.started) << result.error;
    EXPECT_TRUE(result.stdout_truncated);
    EXPECT_TRUE(result.output_limit_reached);
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(static_cast<std::size_t>(
                  std::count(result.stdout_text.begin(), result.stdout_text.end(), '\n')),
              3u);
    EXPECT_LT(elapsed.count(), 2000);
}

TEST(HookRunner, BoundedOptionsCapStdoutWithoutProtocolMarker) {
    acecode::platform::ProcessSpec cmd;
#ifdef _WIN32
    cmd.command = "cmd.exe";
    cmd.args = {"/d", "/s", "/c", "<nul set /p =abcdefghijklmnopqrstuvwxyz"};
#else
    cmd.command = "/bin/sh";
    cmd.args = {"-c", "printf abcdefghijklmnopqrstuvwxyz"};
#endif

    acecode::HookProcessOptions options;
    options.timeout_ms = 3000;
    options.max_stdout_bytes = 10;
    options.append_output_truncation_notice = false;

    auto result = acecode::run_hook_process(cmd, "", "", options);
    EXPECT_TRUE(result.started) << result.error;
    EXPECT_TRUE(result.stdout_truncated);
    EXPECT_FALSE(result.output_limit_reached);
    EXPECT_EQ(result.stdout_text, "abcdefghij");
}

TEST(HookRunner, ResolvesCommandBesideCurrentExecutableBeforePathSearch) {
#ifdef _WIN32
    const std::string binary_name = "acecode_unit_tests.exe";
#else
    const std::string binary_name = "acecode_unit_tests";
#endif

    auto resolved = acecode::resolve_hook_command_path(binary_name);
    EXPECT_NE(resolved, binary_name);
    EXPECT_TRUE(std::filesystem::path(resolved).is_absolute());
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(resolved)));
}

TEST(HookRunner, MissingBareCommandStaysAvailableForPathSearch) {
    const std::string command = "__acecode_missing_hook_command_for_path_search__";
    EXPECT_EQ(acecode::resolve_hook_command_path(command), command);
}

TEST(HookRunner, LegacyDispatchPreservesDirectRunnerAndDiagnosticOnlyOutput) {
    acecode::HookConfig cfg;
    cfg.enabled = true;

    for (const std::string event : {
             acecode::kHookEventStartupBeforeModelLoad,
             acecode::kHookEventStartupModelsLoaded,
             acecode::kHookEventAssistantMessageCompleted,
         }) {
        acecode::HookDefinition hook;
        hook.id = event + ".test";
        hook.event = event;
        hook.mode = acecode::HookMode::Sync;
        hook.timeout_ms = 123;
        hook.command.command = "legacy-hook";
        hook.command.args = {event};
        cfg.events[event].push_back(std::move(hook));
    }

    std::vector<std::string> events_seen;
    std::vector<std::string> cwd_seen;
    acecode::HookManager manager(std::move(cfg),
        [&](const acecode::platform::ProcessSpec& command,
            const std::string& stdin_text,
            int timeout_ms,
            const std::string& cwd) -> acecode::HookProcessResult {
            EXPECT_EQ(command.command, "legacy-hook");
            EXPECT_EQ(command.args.size(), 1u);
            if (!command.args.empty()) {
                EXPECT_EQ(timeout_ms, 123);
            }
            auto payload = nlohmann::json::parse(stdin_text);
            events_seen.push_back(payload.value("event", ""));
            cwd_seen.push_back(cwd);

            acecode::HookProcessResult result;
            result.started = true;
            result.exit_code = 0;
            result.stdout_text = R"({"decision":"block","reason":"ignored for legacy"})";
            result.output = result.stdout_text;
            return result;
        });

    const std::string cwd = "/tmp/acecode-legacy-hooks";
    for (const std::string event : {
             acecode::kHookEventStartupBeforeModelLoad,
             acecode::kHookEventStartupModelsLoaded,
             acecode::kHookEventAssistantMessageCompleted,
         }) {
        EXPECT_EQ(manager.dispatch(event, nlohmann::json::object(), cwd), 1u);
    }

    ASSERT_EQ(events_seen.size(), 3u);
    EXPECT_EQ(events_seen[0], acecode::kHookEventStartupBeforeModelLoad);
    EXPECT_EQ(events_seen[1], acecode::kHookEventStartupModelsLoaded);
    EXPECT_EQ(events_seen[2], acecode::kHookEventAssistantMessageCompleted);
    ASSERT_EQ(cwd_seen.size(), 3u);
    EXPECT_EQ(cwd_seen[0], cwd);
    EXPECT_EQ(cwd_seen[1], cwd);
    EXPECT_EQ(cwd_seen[2], cwd);
}
