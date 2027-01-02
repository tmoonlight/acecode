// 覆盖 src/daemon/cli.cpp 的 argv 解析(纯函数,不依赖文件系统/spawn)。
// daemon 子命令是 daemon 模块的"前门",误判会让 start/stop 跑错分支或把
// 用户参数静默吞掉,所以每个分支都要有对应用例兜底。
//
// 端到端的 start→status→stop 走真实进程在 manual QA(已 2026-04-26 验证)。

#include <gtest/gtest.h>

#include "config/config.hpp"
#include "daemon/cli.hpp"
#include "utils/constants.hpp"

using acecode::daemon::cli::Args;
using acecode::daemon::cli::parse;
using acecode::daemon::cli::resolve_startup_cwd;

// 场景: 仅 "start" → sub=start,无 dangerous/supervised
TEST(DaemonCliParse, BareStart) {
    Args a = parse({"start"});
    EXPECT_EQ(a.sub, "start");
    EXPECT_TRUE(a.bind_override.empty());
    EXPECT_FALSE(a.dangerous);
    EXPECT_FALSE(a.supervised);
    EXPECT_TRUE(a.error.empty());
}

TEST(DaemonCliParse, BindsStandaloneAndPairWithTheRequestedPort) {
    const auto detached = parse({"--bind=0.0.0.0", "--port=12401"});
    EXPECT_TRUE(detached.error.empty()) << detached.error;
    EXPECT_EQ(detached.sub, "start");
    EXPECT_EQ(detached.bind_override, "0.0.0.0");
    EXPECT_EQ(detached.port_override, 12401);
    for (const auto* command : {"start", "--foreground", "pair"}) {
        const auto args = parse({command, "--bind", "192.168.50.12", "--port=12402"});
        EXPECT_TRUE(args.error.empty()) << args.error;
        EXPECT_EQ(args.bind_override, "192.168.50.12");
        EXPECT_EQ(args.port_override, 12402);
    }
    EXPECT_EQ(parse({"pair", "--bind=2001:db8::1"}).bind_override, "2001:db8::1");
    EXPECT_EQ(parse({"--bind=0:0:0:0:0:0:0:1", "--yolo"}).bind_override, "::1");
}

TEST(DaemonCliParse, RejectsInvalidBindAndUnsafeCombinations) {
    for (const auto* value : {"", "localhost", "127.invalid", "127.1", "127.0.0.1:55", "[::1]",
                              "999.1.2.3", " 0.0.0.0", "224.0.0.1", "::ffff:127.0.0.1"}) {
        EXPECT_FALSE(parse({"--bind=" + std::string(value)}).error.empty()) << value;
    }
    EXPECT_FALSE(parse({"--bind"}).error.empty());
    EXPECT_FALSE(parse({"--bind=::1", "--bind=0.0.0.0"}).error.empty());
    EXPECT_FALSE(parse({"--yolo", "--bind=0.0.0.0"}).error.empty());
    EXPECT_FALSE(parse({"--bind=::", "--dangerous"}).error.empty());
    EXPECT_FALSE(parse({"pair", "--bind=127.0.0.1", "--dangerous"}).error.empty());
    EXPECT_FALSE(parse({"--foreground", "--supervised", "--guid=x", "--bind=::1"}).error.empty());
    for (const auto* command : {"stop", "status", "phones"})
        EXPECT_FALSE(parse({command, "--bind=192.168.1.2"}).error.empty());
}

// 场景: --foreground 单独使用 → sub=foreground(连字符前缀也接受 -foreground)
TEST(DaemonCliParse, ForegroundFlag) {
    EXPECT_EQ(parse({"--foreground"}).sub, "foreground");
    EXPECT_EQ(parse({"-foreground"}).sub, "foreground");
}

// 场景: --foreground 同时给 start → 报错(不允许两个 sub)
TEST(DaemonCliParse, ForegroundConflictsWithStart) {
    Args a = parse({"start", "--foreground"});
    EXPECT_FALSE(a.error.empty()) << "start 和 foreground 不能共存";
}

// 场景: --supervised 必须配 --guid(launcher 派 worker 时必填),否则报错。
// 漏 guid 直接进 worker 会让 GUID 校验失效,这条用例守住启动接口。
TEST(DaemonCliParse, SupervisedRequiresGuid) {
    Args a = parse({"--foreground", "--supervised"});
    EXPECT_FALSE(a.error.empty());
}

// 场景: --supervised + --guid=<G> 正确解析
TEST(DaemonCliParse, SupervisedWithGuid) {
    Args a = parse({"--foreground", "--supervised", "--guid=abc-123"});
    EXPECT_TRUE(a.error.empty());
    EXPECT_TRUE(a.supervised);
    EXPECT_EQ(a.guid, "abc-123");
    EXPECT_EQ(a.sub, "foreground");
}

// 场景: -dangerous 透传给 worker(下游 worker 启动期再做 loopback 互斥校验)
TEST(DaemonCliParse, DangerousFlag) {
    Args a = parse({"start", "-dangerous"});
    EXPECT_TRUE(a.dangerous);
    EXPECT_EQ(a.sub, "start");
}

// 场景: --yolo 是 dangerous 模式的友好别名。
TEST(DaemonCliParse, YoloAliasEnablesDangerousMode) {
    Args a = parse({"start", "--yolo"});
    EXPECT_TRUE(a.dangerous);
    EXPECT_EQ(a.sub, "start");
    EXPECT_TRUE(a.error.empty());
}

// 场景: 未知参数必须报错,不能被静默吞掉(否则 typo 会让用户以为命令生效了)
TEST(DaemonCliParse, UnknownArgRejected) {
    Args a = parse({"start", "--turbo"});
    EXPECT_FALSE(a.error.empty());
}

// 场景: 多个子命令冲突 → 报错
TEST(DaemonCliParse, MultipleSubcommandsRejected) {
    Args a = parse({"start", "stop"});
    EXPECT_FALSE(a.error.empty());
}

// 场景: 空 argv → 直接走默认后台启动。
TEST(DaemonCliParse, EmptyTokens) {
    Args a = parse({});
    EXPECT_EQ(a.sub, "start");
    EXPECT_TRUE(a.error.empty());
}

// 场景: 只给启动选项、不写 start,仍按后台启动解析。
TEST(DaemonCliParse, StartOptionsDoNotRequireExplicitSubcommand) {
    Args a = parse({"--port=49321", "--cwd=C:\\workspace"});
    EXPECT_TRUE(a.error.empty()) << a.error;
    EXPECT_EQ(a.sub, "start");
    EXPECT_EQ(a.port_override, 49321);
    EXPECT_EQ(a.cwd_override, "C:\\workspace");
}

// 场景: --help 仍显式选择帮助,不触发默认启动。
TEST(DaemonCliParse, HelpRemainsExplicit) {
    Args a = parse({"--help"});
    EXPECT_TRUE(a.error.empty()) << a.error;
    EXPECT_EQ(a.sub, "help");
}

// 场景: --port=N 正常解析,与 --foreground 共用(desktop 父进程预选空闲端口注入子进程)
TEST(DaemonCliParse, PortOverride) {
    Args a = parse({"--foreground", "--port=49321"});
    EXPECT_TRUE(a.error.empty());
    EXPECT_EQ(a.port_override, 49321);
    EXPECT_EQ(a.sub, "foreground");
}

// 场景: --port=0 越界,必须报错(0 不是合法绑定端口,且会与"未指定"语义混淆)
TEST(DaemonCliParse, PortZeroRejected) {
    Args a = parse({"--foreground", "--port=0"});
    EXPECT_FALSE(a.error.empty());
}

// 场景: --port=65536 越界,必须报错(uint16 上限 65535)
TEST(DaemonCliParse, PortOutOfRange) {
    Args a = parse({"--foreground", "--port=65536"});
    EXPECT_FALSE(a.error.empty());
}

// 场景: --port=foo 非整数,必须报错(否则 stoi 抛异常会让 parse 崩,这里走兜底)
TEST(DaemonCliParse, PortNotInteger) {
    Args a = parse({"--foreground", "--port=abc"});
    EXPECT_FALSE(a.error.empty());
}

// 场景: --token=<T> 正常解析(desktop 父进程预生成 token,子进程不再走 generate_auth_token)
TEST(DaemonCliParse, TokenOverride) {
    Args a = parse({"--foreground", "--token=secret-xyz-123"});
    EXPECT_TRUE(a.error.empty());
    EXPECT_EQ(a.token_override, "secret-xyz-123");
}

// 场景: --token= 空字符串必须报错(若静默接受会让 worker.cpp 写出空 token 文件)
TEST(DaemonCliParse, TokenEmptyRejected) {
    Args a = parse({"--foreground", "--token="});
    EXPECT_FALSE(a.error.empty());
}

// 场景: 安卓 App 的启动形式 --foreground --port --token --require-local-token。
// 期望: 开关被解析出来且不影响其它参数;不带这个开关时默认 false
//       (桌面 / TUI 场景保持"本机免 token"的原有体验)。
TEST(DaemonCliParse, RequireLocalTokenFlag) {
    Args a = parse({"--foreground", "--port=23456", "--token=abc", "--require-local-token"});
    EXPECT_TRUE(a.error.empty());
    EXPECT_TRUE(a.require_local_token);
    EXPECT_EQ(a.port_override, 23456);
    EXPECT_EQ(a.token_override, "abc");
    EXPECT_EQ(a.sub, "foreground");

    Args plain = parse({"--foreground"});
    EXPECT_FALSE(plain.require_local_token);
}

// 场景: --port + --token 同时存在,模拟 desktop 完整调用形式
TEST(DaemonCliParse, PortAndTokenCombined) {
    Args a = parse({"--foreground", "--port=12345", "--token=abc"});
    EXPECT_TRUE(a.error.empty());
    EXPECT_EQ(a.port_override, 12345);
    EXPECT_EQ(a.token_override, "abc");
    EXPECT_EQ(a.sub, "foreground");
}

TEST(DaemonCliParse, DesktopManagedIdentityParsesAsOneValidatedBundle) {
    Args a = parse({
        "--foreground",
        "--supervised",
        "--guid=daemon-guid",
        "--desktop-managed",
        "--desktop-protocol=1",
        "--desktop-owner-pid=1234",
        "--desktop-owner-instance=desktop-instance",
    });
    EXPECT_TRUE(a.error.empty()) << a.error;
    EXPECT_TRUE(a.desktop_managed);
    EXPECT_EQ(a.guid, "daemon-guid");
    EXPECT_EQ(a.desktop_protocol_version, 1);
    EXPECT_EQ(a.desktop_owner_pid, 1234);
    EXPECT_EQ(a.desktop_owner_instance, "desktop-instance");
}

TEST(DaemonCliParse, DesktopManagedIdentityRejectsPartialBundle) {
    Args a = parse({
        "--foreground",
        "--desktop-managed",
        "--desktop-protocol=1",
    });
    EXPECT_FALSE(a.error.empty());
}

TEST(DaemonCliParse, DesktopLifecycleFieldsRequireManagedMode) {
    Args a = parse({
        "--foreground",
        "--desktop-protocol=1",
        "--desktop-owner-pid=1234",
        "--desktop-owner-instance=desktop-instance",
    });
    EXPECT_FALSE(a.error.empty());
}

TEST(DaemonCliParse, DesktopManagedModeRequiresForegroundWorker) {
    Args a = parse({
        "start",
        "--supervised",
        "--guid=daemon-guid",
        "--desktop-managed",
        "--desktop-protocol=1",
        "--desktop-owner-pid=1234",
        "--desktop-owner-instance=desktop-instance",
    });
    EXPECT_FALSE(a.error.empty());
}

// 场景: --cwd=<path> 正常解析,让 daemon 从任意启动目录服务指定 workspace。
TEST(DaemonCliParse, CwdOverrideEqualsForm) {
    Args a = parse({"--foreground", "--cwd=C:\\Users\\shao\\shzdebug"});
    EXPECT_TRUE(a.error.empty());
    EXPECT_EQ(a.cwd_override, "C:\\Users\\shao\\shzdebug");
    EXPECT_EQ(a.sub, "foreground");
}

// 场景: --cwd <path> 空格形式也支持,方便路径由脚本变量传入。
TEST(DaemonCliParse, CwdOverrideSplitForm) {
    Args a = parse({"--foreground", "--cwd", "C:\\Users\\shao\\shzdebug"});
    EXPECT_TRUE(a.error.empty());
    EXPECT_EQ(a.cwd_override, "C:\\Users\\shao\\shzdebug");
}

// 场景: --cwd 缺 path 必须报错,不能让 worker 悄悄用 process cwd。
TEST(DaemonCliParse, CwdOverrideMissingPathRejected) {
    Args a = parse({"--foreground", "--cwd"});
    EXPECT_FALSE(a.error.empty());
}

// 场景: --cwd= 空字符串必须报错。
TEST(DaemonCliParse, CwdOverrideEmptyRejected) {
    Args a = parse({"--foreground", "--cwd="});
    EXPECT_FALSE(a.error.empty());
}

// 场景: 未传 --cwd 时快照调用者当前目录,供 foreground 与 detached 共用。
TEST(DaemonCliParse, StartupCwdDefaultsToCallerDirectory) {
    Args a = parse({});
    EXPECT_EQ(resolve_startup_cwd(a, "C:/caller/workspace"),
              "C:/caller/workspace");
}

// 场景: 显式 --cwd 始终覆盖调用者当前目录。
TEST(DaemonCliParse, StartupCwdOverrideTakesPrecedence) {
    Args a = parse({"--cwd=D:/selected/project"});
    EXPECT_EQ(resolve_startup_cwd(a, "C:/caller/workspace"),
              "D:/selected/project");
}

// 场景: 配置未提供端口时,WebConfig 与共享常量都固定为 12399。
TEST(DaemonCliParse, DefaultDaemonPortIs12399) {
    EXPECT_EQ(acecode::constants::DEFAULT_WEB_PORT, 12399);
    EXPECT_EQ(acecode::WebConfig{}.port,
              acecode::constants::DEFAULT_WEB_PORT);
}

// ---- add-ask-question-policy: --question-policy ----

// 场景: --question-policy=<v> 等号形式,三个合法值 + timeout 冒号秒数。
TEST(DaemonCliParse, QuestionPolicyEqualsForm) {
    for (const char* v : {"ask", "deny", "timeout"}) {
        Args a = parse({"--foreground",
                        std::string("--question-policy=") + v});
        EXPECT_TRUE(a.error.empty()) << v;
        EXPECT_EQ(a.question_policy_override, v);
        EXPECT_EQ(a.question_timeout_seconds_override, 0);
    }
    Args a = parse({"--foreground", "--question-policy=timeout:90"});
    EXPECT_TRUE(a.error.empty());
    EXPECT_EQ(a.question_policy_override, "timeout");
    EXPECT_EQ(a.question_timeout_seconds_override, 90);
}

// 场景: --question-policy <v> 空格形式。
TEST(DaemonCliParse, QuestionPolicySplitForm) {
    Args a = parse({"--foreground", "--question-policy", "deny"});
    EXPECT_TRUE(a.error.empty());
    EXPECT_EQ(a.question_policy_override, "deny");
}

// 场景: 非法取值 / 越界秒数 / 缺值必须报错(fail fast,不静默归一化)。
TEST(DaemonCliParse, QuestionPolicyInvalidRejected) {
    EXPECT_FALSE(parse({"--foreground", "--question-policy=sometimes"}).error.empty());
    EXPECT_FALSE(parse({"--foreground", "--question-policy=timeout:2"}).error.empty());
    EXPECT_FALSE(parse({"--foreground", "--question-policy=timeout:abc"}).error.empty());
    EXPECT_FALSE(parse({"--foreground", "--question-policy"}).error.empty());
}

// 场景: pair 接受和 start 一样的启动参数(后台没开时要用它们启动),但不接受 --yolo:
// 这样启动的后台不接手机,与其等十几秒再失败,不如当场说清。
TEST(DaemonCliParse, PairTakesStartOptionsButNotYolo) {
    Args a = parse({"pair", "--port=12400", "--cwd=/work"});
    EXPECT_TRUE(a.error.empty());
    EXPECT_EQ(a.sub, "pair");
    EXPECT_EQ(a.port_override, 12400);
    EXPECT_EQ(a.cwd_override, "/work");
    EXPECT_FALSE(parse({"pair", "--yolo"}).error.empty());
    EXPECT_FALSE(parse({"pair", "stop"}).error.empty());
}

// 场景: phones 后面跟动作。期望:只认 on / off / add [文件夹] / remove <编号>;
// 名叫 stop 的文件夹是参数,不会变成停后台;多了少了都报用法。
TEST(DaemonCliParse, PhonesTakesItsOwnArguments) {
    using Tokens = std::vector<std::string>;
    EXPECT_TRUE(parse({"phones"}).error.empty());
    EXPECT_EQ(parse({"phones", "remove", "2"}).phones, (Tokens{"remove", "2"}));
    const Args folder = parse({"phones", "add", "stop"});
    EXPECT_TRUE(folder.error.empty());
    EXPECT_EQ(folder.sub, "phones");
    for (const Tokens& good : {Tokens{"phones", "on"}, {"phones", "off"}, {"phones", "add"}})
        EXPECT_TRUE(parse(good).error.empty());
    for (const Tokens& bad : {Tokens{"phones", "remove"}, {"phones", "on", "x"}, {"phones", "list"}, {"phones", "add", "a", "b"}})
        EXPECT_FALSE(parse(bad).error.empty()) << bad.back();
}
