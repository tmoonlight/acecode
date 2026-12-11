#pragma once

// 通用子进程运行器(原 hooks/hook_runner,refactor20260927 P2-03 下沉到
// platform/process)。hooks、grep 工具、worktree git 调用、channels 安装、
// 终端探测都经这里 spawn 子进程;函数名暂保留 run_hook_* 形式,调用点逐步改名。

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace acecode::platform {

// 子进程调用规格:可执行文件 + 参数向量。原为 hooks/hook_config.hpp 的
// HookCommandSpec;hooks 侧保留同名别名,既有调用点不必改。
struct ProcessSpec {
    std::string command;
    std::vector<std::string> args;

    bool valid() const { return !command.empty(); }
};

} // namespace acecode::platform

namespace acecode {

using HookEnvironment = std::map<std::string, std::string>;

struct HookProcessResult {
    bool started = false;
    bool timed_out = false;
    bool aborted = false;
    bool stdout_truncated = false;
    bool stderr_truncated = false;
    bool output_limit_reached = false;
    int exit_code = -1;
    long long duration_ms = 0;
    std::string stdout_text;
    std::string stderr_text;
    // Legacy combined output for existing diagnostics.
    std::string output;
    // Process start / runner errors, not child stderr.
    std::string error;
};

// Optional controls for callers that need a cancellable, bounded subprocess.
// The legacy run_hook_process overload below preserves the original 64 KiB
// capture and direct-process timeout behavior.
struct HookProcessOptions {
    int timeout_ms = 0;
    const std::atomic<bool>* abort_flag = nullptr;
    std::size_t max_stdout_bytes = 64 * 1024;
    std::size_t max_stderr_bytes = 64 * 1024;
    // 0 means unlimited. The newline that fills the budget is retained.
    std::size_t max_stdout_lines = 0;
    bool terminate_on_stdout_limit = false;
    bool terminate_process_tree = false;
    bool append_output_truncation_notice = true;
    // Preserve NUL record delimiters while normalizing each field to UTF-8.
    // Text-oriented callers keep the existing whole-buffer behavior by default.
    bool preserve_stdout_nuls = false;
    // With terminate_process_tree: the direct child exiting does not end the run
    // while tree_done() returns false, because a launcher (Edge's msedge.exe) can
    // exit at once and leave the real work to processes it started. Polled until
    // it returns true, the timeout passes or abort_flag is set; then whatever is
    // left of the tree (job object / process group) is killed.
    std::function<bool()> tree_done;
};

std::string resolve_hook_command_path(const std::string& command);

HookProcessResult run_hook_process(const platform::ProcessSpec& command,
                                   const std::string& stdin_text,
                                   int timeout_ms,
                                   const std::string& cwd);

HookProcessResult run_hook_process(const platform::ProcessSpec& command,
                                   const std::string& stdin_text,
                                   const std::string& cwd,
                                   const HookProcessOptions& options);

HookProcessResult run_hook_shell_command(const std::string& command,
                                         const std::string& stdin_text,
                                         int timeout_ms,
                                         const std::string& cwd,
                                         const HookEnvironment& environment = {});

HookProcessResult run_hook_shell_command(const std::string& command,
                                         const std::string& stdin_text,
                                         const std::string& cwd,
                                         const HookProcessOptions& options,
                                         const HookEnvironment& environment = {});

} // namespace acecode
