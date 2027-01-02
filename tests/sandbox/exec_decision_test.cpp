#include <gtest/gtest.h>
#include "sandbox/exec_permission.hpp"

using namespace acecode;
using namespace acecode::sandbox;

// 场景:auto 模式的决策表主干。期望:未知命令沙盒不可用时确认、可用时进
// workspace-write 免确认;危险命令一律确认;已知安全放行;显式申请越权即便
// 是安全命令也要确认,且批准后是 full-access。
TEST(ExecDecision, AutoDecisionTable) {
    ExecDecisionInput input;
    input.mode = PermissionMode::Auto;
    input.kind = CommandKind::Unknown;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Prompt);
    input.sandbox_available = true;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Allow);
    EXPECT_EQ(decide_exec(input).sandbox, SandboxMode::WorkspaceWrite);
    input.kind = CommandKind::Dangerous;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Prompt);
    input.kind = CommandKind::KnownSafe;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Allow);
    input.escalation_requested = true;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Prompt);
    EXPECT_EQ(decide_exec(input).sandbox, SandboxMode::FullAccess);
}

// 场景:命中 forbidden 规则,同时是 yolo 模式 + --dangerous 启动。期望:仍是
// Forbidden —— forbidden 是用户写下的硬禁令,优先级高于任何放行模式。
TEST(ExecDecision, ForbiddenSurvivesYoloAndDangerousMode) {
    ExecDecisionInput input;
    input.rule = RuleDecision::Forbidden;
    input.mode = PermissionMode::Yolo;
    input.dangerous_mode = true;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Forbidden);
}

// 场景:default / plan 模式下已知安全命令,以及全局 allow 规则命中。期望:
// 沙盒可用时都进 read-only 沙盒 —— 这两个模式不该让 shell 写任何东西,
// 全局 allow 在 plan 下也不例外(只读约束优先)。
TEST(ExecDecision, DefaultsAndPlanPreferReadOnlyForSafeCommands) {
    ExecDecisionInput input;
    input.kind = CommandKind::KnownSafe;
    input.sandbox_available = true;
    for (const auto mode : {PermissionMode::Default, PermissionMode::Plan}) {
        input.mode = mode;
        EXPECT_EQ(decide_exec(input).sandbox, SandboxMode::ReadOnly);
    }
    input.rule = RuleDecision::Allow;
    EXPECT_EQ(decide_exec(input).sandbox, SandboxMode::ReadOnly);
}

// 场景:会话里记住的是"沙盒内批准"(不是越权批准),之后沙盒变得不可用;
// 以及项目 allow 规则碰上危险参数。期望:两者都回到确认 —— 沙盒内的批准
// 不能在沙盒失效后静默升级成完整访问,项目规则也压不过危险命令确认。
TEST(ExecDecision, SandboxedApprovalDoesNotEscalateWhenBackendFails) {
    ExecDecisionInput input;
    input.mode = PermissionMode::Auto;
    input.session_allow = SessionAllowKind::Sandboxed;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Prompt);
    input.sandbox_available = true;
    input.kind = CommandKind::Dangerous;
    input.rule = RuleDecision::AllowSandboxed;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Prompt);
}

// 场景:命令命中「沙盒内放行」规则,而沙盒没有在用。分别看:规则是用户自己的还是项目
// 目录带来的、沙盒是用户关掉的还是后端坏了、是不是危险命令、是不是 plan 模式。
// 期望:只有「用户自己的规则 + 用户自己关掉沙盒 + 不是危险命令 + 不是 plan」才免确认,
// 以完整访问执行;沙盒重新可用时同一条规则回到 workspace-write。
// 回归:曾经一律确认,关着沙盒的用户点了「以后都允许」,同一条命令下次照样弹窗。
TEST(ExecDecision, UserRulesKeepWorkingWhenTheUserTurnsTheSandboxOff) {
    for (const auto mode : {PermissionMode::Default, PermissionMode::Auto}) {
        ExecDecisionInput input;
        input.mode = mode;
        input.rule = RuleDecision::AllowSandboxed;
        input.rule_from_user = true;
        input.sandbox_disabled = true;
        EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Allow);
        EXPECT_EQ(decide_exec(input).sandbox, SandboxMode::FullAccess);
        EXPECT_EQ(decide_exec(input).reason, "rule_allow");

        auto dangerous = input;
        dangerous.kind = CommandKind::Dangerous;
        EXPECT_EQ(decide_exec(dangerous).verdict, ExecVerdict::Prompt);
        EXPECT_EQ(decide_exec(dangerous).reason, "dangerous_command");
        dangerous.escalation_requested = true;
        EXPECT_EQ(decide_exec(dangerous).verdict, ExecVerdict::Prompt) << "越权参数不能绕过危险命令确认";

        auto project = input;
        project.rule_from_user = false;
        EXPECT_EQ(decide_exec(project).verdict, ExecVerdict::Prompt) << "项目规则不可信";

        auto broken = input;
        broken.sandbox_disabled = false;
        EXPECT_EQ(decide_exec(broken).verdict, ExecVerdict::Prompt) << "后端不可用不是用户的选择";

        auto sandboxed = input;
        sandboxed.sandbox_disabled = false;
        sandboxed.sandbox_available = true;
        EXPECT_EQ(decide_exec(sandboxed).sandbox, SandboxMode::WorkspaceWrite);
    }
    ExecDecisionInput plan;
    plan.mode = PermissionMode::Plan;
    plan.rule = RuleDecision::AllowSandboxed;
    plan.rule_from_user = true;
    plan.sandbox_disabled = true;
    EXPECT_EQ(decide_exec(plan).verdict, ExecVerdict::Prompt) << "plan 的只读约束优先";
}

// 场景:命令已经命中全局 allow(不带越权参数也在沙盒外执行),模型又带上越权参数再跑。
// 期望:不再重复确认,执行边界与不带参数时相同;plan 模式仍确认;无人值守仍是 Forbidden。
// 回归:点过「以后都允许」的越权命令,换一个会话后只要模型带着同样的参数就会再问。
TEST(ExecDecision, EscalationIsNotAskedAgainWhenARuleAlreadyGrantsFullAccess) {
    ExecDecisionInput input;
    input.mode = PermissionMode::Auto;
    input.rule = RuleDecision::Allow;
    input.escalation_requested = true;
    for (const bool available : {true, false}) {
        input.sandbox_available = available;
        EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Allow);
        EXPECT_EQ(decide_exec(input).sandbox, SandboxMode::FullAccess);
    }
    input.unattended = true;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Forbidden);
    input.unattended = false;
    input.mode = PermissionMode::Plan;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Prompt);
}

// 场景:没有沙盒时,模型申请「留在沙盒里但加宽」的额外权限。期望:没有边界可以加宽,
// 按普通命令判断(未知命令确认、确认框按普通命令展示);无人值守下仍是 Forbidden。
// 回归:曾经按额外权限确认,「本次会话保留这些权限」记下的是对没有沙盒的命令无用的授权。
TEST(ExecDecision, AdditionalPermissionsAreAnOrdinaryCommandWithoutASandbox) {
    PermissionManager permissions;
    permissions.set_mode(PermissionMode::Default);
    ExecPermissionOptions options;
    options.home = "/home/u";
    options.sandbox_disabled = true;
    const std::string args = R"({"command":"pnpm install","sandbox_permissions":"with_additional_permissions",
        "justification":"cache","additional_permissions":{"file_system":{"write":["/home/u/.cache/pnpm"]}}})";
    const auto asked = evaluate_exec_permission(args, permissions, {}, false, CommandPlatform::Posix, options);
    ASSERT_TRUE(asked.error.empty()) << asked.error;
    EXPECT_EQ(asked.decision.verdict, ExecVerdict::Prompt);
    EXPECT_EQ(asked.decision.reason, "default_mode");
    EXPECT_EQ(asked.arguments["permission"]["request"], "use_default");
    EXPECT_FALSE(asked.arguments["permission"].contains("additional_permissions"));
    options.unattended = true;
    EXPECT_EQ(evaluate_exec_permission(args, permissions, {}, false, CommandPlatform::Posix, options).decision.verdict,
              ExecVerdict::Forbidden);
}

// 场景:prompt 规则命中且模型同时显式申请越权。期望:确认一次,批准后按
// 申请给 full-access,而不是把模型的越权申请悄悄降级回沙盒内执行。
TEST(ExecDecision, RulePromptCanApproveExplicitEscalation) {
    ExecDecisionInput input;
    input.mode = PermissionMode::Auto;
    input.sandbox_available = true;
    input.rule = RuleDecision::Prompt;
    input.escalation_requested = true;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Prompt);
    EXPECT_EQ(decide_exec(input).sandbox, SandboxMode::FullAccess);
}

// 场景:越权申请缺 justification / 类型错误;正常申请后用户"总是允许"。期望:
// 参数错误直接报错不弹确认;记住的是 `git commit` 这一个前缀(bypass),
// 同前缀免确认、`git push --force` 仍确认;切换模式清空记忆;bash 永远不会
// 被整个工具级"总是允许"。
TEST(ExecPermission, ValidatesEscalationBeforePromptAndRemembersOnlySpecificPrefixes) {
    PermissionManager permissions;
    permissions.set_mode(PermissionMode::Auto);
    EXPECT_FALSE(evaluate_exec_permission(R"({"command":"git status","with_escalated_permissions":true})",
        permissions, {}, true).error.empty());
    EXPECT_FALSE(evaluate_exec_permission(R"({"command":"git status","with_escalated_permissions":"yes"})",
        permissions, {}, true).error.empty());
    auto first = evaluate_exec_permission(R"({"command":"git commit -m x","with_escalated_permissions":true,"justification":"write repository metadata"})",
        permissions, {}, true);
    ASSERT_EQ(first.prefixes, std::vector<std::string>{"git commit"});
    EXPECT_EQ(first.arguments["permission"]["reason"], "escalation_requested");
    permissions.add_session_command_allow(first.prefixes[0], true);
    EXPECT_EQ(evaluate_exec_permission(first.arguments.dump(), permissions, {}, true).decision.verdict, ExecVerdict::Allow);
    EXPECT_EQ(evaluate_exec_permission(R"({"command":"git push --force"})", permissions, {}, true).decision.verdict, ExecVerdict::Prompt);
    permissions.set_mode(PermissionMode::Default);
    EXPECT_EQ(permissions.session_command_allow({"git commit"}), SessionCommandAllow::None);
    permissions.add_session_allow("bash");
    EXPECT_FALSE(permissions.has_session_allow("bash"));
}

// 场景:无人值守(active goal)下模型显式申请越权 / 额外权限(align-codex-sandboxing
// D1)。期望:一律 Forbidden(reason escalation_unattended),沙盒仍是模式沙盒;
// 会话授权已覆盖的额外权限申请不算申请,照常放行;forbidden 规则与 yolo 仍优先;
// 有人值守时同样的输入照旧 Prompt。
// 回归:曾经落到第 4 条 Prompt + FullAccess,再被 goal 自动放行,模型只要声明
// 越权就能出沙盒,已发布 0.9.15 里就有。
TEST(ExecDecision, UnattendedEscalationIsForbiddenNotAutoApproved) {
    ExecDecisionInput input;
    input.mode = PermissionMode::Auto;
    input.sandbox_available = true;
    input.unattended = true;
    input.escalation_requested = true;
    auto decision = decide_exec(input);
    EXPECT_EQ(decision.verdict, ExecVerdict::Forbidden);
    EXPECT_EQ(decision.reason, "escalation_unattended");
    EXPECT_EQ(decision.sandbox, SandboxMode::WorkspaceWrite);
    input.escalation_requested = false;
    input.additional_requested = true;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Forbidden);
    input.additional_covered = true;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Allow);
    input.additional_covered = false;
    input.mode = PermissionMode::Yolo;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Allow) << "yolo 仍先于无人值守判定";
    input.mode = PermissionMode::Auto;
    input.rule = RuleDecision::Forbidden;
    EXPECT_EQ(decide_exec(input).reason, "rule_forbidden");
    input.rule = RuleDecision::NoMatch;
    input.unattended = false;
    input.escalation_requested = true;
    EXPECT_EQ(decide_exec(input).verdict, ExecVerdict::Prompt);
}

// 场景:模型申请额外权限(with_additional_permissions,D3)。期望:会话授权没覆盖
// 时 Prompt(reason additional_permissions_requested),批准后的沙盒是 workspace-write
// (留在沙盒里加宽),plan 模式仍只读,沙盒不可用时 full-access;已覆盖时按普通
// 命令走;prompt 规则叠加额外申请同样落在 workspace-write。
TEST(ExecDecision, AdditionalPermissionsPromptStaysSandboxed) {
    ExecDecisionInput input;
    input.mode = PermissionMode::Default;
    input.sandbox_available = true;
    input.additional_requested = true;
    auto decision = decide_exec(input);
    EXPECT_EQ(decision.verdict, ExecVerdict::Prompt);
    EXPECT_EQ(decision.reason, "additional_permissions_requested");
    EXPECT_EQ(decision.sandbox, SandboxMode::WorkspaceWrite);
    input.mode = PermissionMode::Plan;
    EXPECT_EQ(decide_exec(input).sandbox, SandboxMode::ReadOnly);
    input.mode = PermissionMode::Auto;
    input.sandbox_available = false;
    EXPECT_EQ(decide_exec(input).sandbox, SandboxMode::FullAccess);
    input.sandbox_available = true;
    input.additional_covered = true;
    input.kind = CommandKind::Unknown;
    EXPECT_EQ(decide_exec(input).reason, "unknown_command_sandboxed");
    input.additional_covered = false;
    input.rule = RuleDecision::Prompt;
    decision = decide_exec(input);
    EXPECT_EQ(decision.reason, "rule_prompt");
    EXPECT_EQ(decision.sandbox, SandboxMode::WorkspaceWrite);
}

// 场景:新参数面的校验与解析。期望:sandbox_permissions 非法值 / 类型错误报错;
// with_additional_permissions 缺 additional_permissions 或缺 justification 报错;
// 相对路径报错;`~` 路径展开成家目录;use_default 却带 additional_permissions 报错;
// 旧 with_escalated_permissions=true 等价 require_escalated;prefix_rule 空串报错。
TEST(ExecPermission, ValidatesAndParsesAdditionalPermissionArguments) {
    using nlohmann::json;
    EXPECT_FALSE(validate_escalation_arguments(json::parse(R"({"command":"x","sandbox_permissions":"maybe"})")).empty());
    EXPECT_FALSE(validate_escalation_arguments(json::parse(R"({"command":"x","sandbox_permissions":1})")).empty());
    EXPECT_FALSE(validate_escalation_arguments(json::parse(
        R"({"command":"x","sandbox_permissions":"with_additional_permissions","justification":"y"})")).empty());
    EXPECT_FALSE(validate_escalation_arguments(json::parse(
        R"({"command":"x","sandbox_permissions":"with_additional_permissions","additional_permissions":{"file_system":{"write":["/a"]}}})")).empty());
    EXPECT_FALSE(validate_escalation_arguments(json::parse(
        R"({"command":"x","sandbox_permissions":"with_additional_permissions","justification":"y","additional_permissions":{"file_system":{"write":["relative"]}}})")).empty());
    EXPECT_FALSE(validate_escalation_arguments(json::parse(
        R"({"command":"x","additional_permissions":{"network":{"enabled":true}}})")).empty());
    EXPECT_FALSE(validate_escalation_arguments(json::parse(R"({"command":"x","prefix_rule":["git",""]})")).empty());
    const auto ok = json::parse(
        R"({"command":"pnpm install","sandbox_permissions":"with_additional_permissions","justification":"cache",
            "additional_permissions":{"file_system":{"write":["~/.cache/pnpm","/opt/x"],"read":["~/.cache/pnpm"]},"network":{"enabled":true}},
            "prefix_rule":["pnpm","install"]})");
    EXPECT_TRUE(validate_escalation_arguments(ok).empty()) << validate_escalation_arguments(ok);
    EXPECT_EQ(requested_sandbox_permissions(ok), SandboxPermissionsRequest::WithAdditional);
    const auto parsed = parse_additional_permissions(ok, "/home/u");
    ASSERT_EQ(parsed.write.size(), 2u);
    EXPECT_NE(parsed.write[0].find(".cache"), std::string::npos);
    EXPECT_EQ(parsed.write[0].find('~'), std::string::npos) << "~ 已展开";
    EXPECT_EQ(parsed.read.size(), 1u);
    EXPECT_TRUE(parsed.network);
    EXPECT_EQ(requested_prefix_rule(ok), (std::vector<std::string>{"pnpm", "install"}));
    EXPECT_EQ(requested_sandbox_permissions(json::parse(R"({"with_escalated_permissions":true})")),
              SandboxPermissionsRequest::RequireEscalated);
    EXPECT_EQ(requested_sandbox_permissions(json::parse(R"({"sandbox_permissions":"use_default"})")),
              SandboxPermissionsRequest::UseDefault);
}

// 场景:完整评估一条额外权限申请。期望:permission payload 带 request /
// additional_permissions / proposed_prefix_rule;会话授权覆盖后不再 Prompt 且
// 决策落在 workspace-write;无人值守标记透传。
TEST(ExecPermission, EvaluatesAdditionalPermissionsAgainstSessionGrants) {
    PermissionManager permissions;
    permissions.set_mode(PermissionMode::Auto);
    ExecPermissionOptions options;
    options.home = "/home/u";
    const std::string args = R"({"command":"pnpm install","sandbox_permissions":"with_additional_permissions",
        "justification":"cache","additional_permissions":{"file_system":{"write":["/home/u/.cache/pnpm"]}}})";
    auto first = evaluate_exec_permission(args, permissions, {}, true, CommandPlatform::Posix, options);
    ASSERT_TRUE(first.error.empty()) << first.error;
    EXPECT_EQ(first.decision.verdict, ExecVerdict::Prompt);
    EXPECT_EQ(first.decision.reason, "additional_permissions_requested");
    EXPECT_EQ(first.arguments["permission"]["request"], "with_additional_permissions");
    EXPECT_EQ(first.arguments["permission"]["additional_permissions"]["write"][0], "/home/u/.cache/pnpm");
    EXPECT_EQ(first.arguments["permission"]["proposed_prefix_rule"], "pnpm install");
    EXPECT_FALSE(first.arguments["permission"].contains("unattended"));
    options.session_grants.write = {"/home/u/.cache"};
    auto covered = evaluate_exec_permission(args, permissions, {}, true, CommandPlatform::Posix, options);
    EXPECT_EQ(covered.decision.verdict, ExecVerdict::Allow);
    EXPECT_EQ(covered.decision.sandbox, SandboxMode::WorkspaceWrite);
    options.session_grants = {};
    options.unattended = true;
    auto unattended = evaluate_exec_permission(args, permissions, {}, true, CommandPlatform::Posix, options);
    EXPECT_EQ(unattended.decision.verdict, ExecVerdict::Forbidden);
    EXPECT_EQ(unattended.arguments["permission"]["unattended"], true);
}

// 场景:旧模式名解析与规则目录保护。期望:auto / accept-edits / acceptEdits
// 都解析成 Auto 且归一成 "auto";未知名字返回空;内置 Deny 规则命中
// `.acecode/rules/` 下的文件写入;Windows 反斜杠路径也能识别为规则目录。
TEST(ExecPermission, LegacyModeNamesAndRuleDirectoryProtection) {
    for (const char* name : {"auto", "accept-edits", "acceptEdits"}) {
        EXPECT_EQ(PermissionManager::parse_mode_name(name), PermissionMode::Auto);
        EXPECT_EQ(PermissionManager::canonical_mode_name(name), "auto");
    }
    EXPECT_FALSE(PermissionManager::parse_mode_name("banana"));
    PermissionManager permissions;
    permissions.set_mode(PermissionMode::Auto);
    EXPECT_EQ(permissions.matched_rule("file_write", ".acecode/rules/default.rules"), RuleAction::Deny);
    EXPECT_TRUE(is_exec_rules_path("C:\\project\\.acecode\\rules\\default.rules"));
}

TEST(ExecDecision, LegacyAutoReviewUsesTheAutoSandbox) {
    const auto mode = parse_permission_mode_name("auto-review");
    ASSERT_TRUE(mode.has_value());
    EXPECT_EQ(mode_sandbox(*mode, true), SandboxMode::WorkspaceWrite);
    EXPECT_EQ(mode_sandbox(*mode, false), SandboxMode::FullAccess);
}
