#pragma once

// daemon CLI 子命令分发: acecode daemon [start|stop|status|--foreground]
// 负责 argv 解析、与 worker.cpp 交互、维护 ~/.acecode/run/ 文件状态。
//
// 接口设计上,run() 接收一个 argv 切片(去掉 "daemon" 这个前缀字)和当前
// 进程的可执行路径(用于 spawn 自身),返回 ExitCode。main.cpp 只负责派发。

#include <string>
#include <vector>
#include <cstdint>

namespace acecode::daemon::cli {

struct Args {
    // 解析后的子命令: "start" / "stop" / "status" / "pair" / "phones" / "foreground" / "help"。
    // 未显式指定子命令时默认为 "start"。
    std::string sub;
    std::vector<std::string> phones; // "phones" 后面的参数:on / off / add [文件夹] / remove <编号>,空 = 列出。
    bool dangerous = false;     // 透传给 worker
    bool supervised = false;    // --supervised 标记(launcher 派 worker 用)
    std::string guid;           // --guid=<G>(配合 --supervised)
    std::string bind_override;  // Empty keeps the default loopback + optional proxy.
    int port_override = 0;      // --port=<N> 覆盖 cfg.web.port,0 = 不覆盖。desktop 子进程用。
    std::string token_override; // --token=<T> 覆盖自动生成的 token。desktop 子进程用,让父进程预知 token。
    bool require_local_token = false; // --require-local-token:本机请求也要 token(安卓所有 App 共用回环地址)。
    std::string static_dir_override; // --static-dir=<path> 覆盖 cfg.web.static_dir。desktop dev 模式注入仓库 web/ 目录。
    std::string cwd_override;   // --cwd=<path> 覆盖 daemon 工作目录,用于从任意目录调试指定 workspace。
    std::string run_dir_override; // --run-dir=<path> 把 daemon runtime files (heartbeat/pid/port/token/GUID 锁) 切到非默认目录。desktop 多 workspace 用 ~/.acecode/projects/<hash>/run/。
    bool native_folder_picker_enabled = false; // desktop 内部:启用 native folder picker API。
    bool desktop_managed = false; // Desktop 内部:写 managed manifest + owner lifecycle。
    int desktop_protocol_version = 0;
    std::int64_t desktop_owner_pid = 0;
    std::string desktop_owner_instance;
    // --question-policy=<ask|deny|timeout[:N]> AskUserQuestion 应答策略覆盖
    // (add-ask-question-policy),对该 daemon 全部会话生效。空 = 不覆盖。
    std::string question_policy_override;
    int question_timeout_seconds_override = 0; // 仅 timeout:N 冒号语法时非 0
    std::string error;          // 解析错误,非空时打印 + 非零退出
};

Args parse(const std::vector<std::string>& tokens);

// 将未设置的 --cwd 解析为调用者启动 daemon 时的当前目录。该 helper
// 不访问文件系统,路径存在性仍由 worker 的 apply_cwd_override 校验。
std::string resolve_startup_cwd(const Args& args,
                                const std::string& caller_cwd);

// 主入口。tokens 是 daemon 子命令之后的参数(不含 argv[0] 也不含 "daemon")。
// exe_path 用于 spawn_detached 时找到自身;留空则使用 current_executable_path。
int run(const std::vector<std::string>& tokens,
        const std::string& exe_path = {});

} // namespace acecode::daemon::cli
