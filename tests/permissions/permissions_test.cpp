// 覆盖 src/permissions.hpp 的决策逻辑:
//   - 三种模式(Default / Auto / Yolo)下哪些工具自动放行
//   - 用户自定义 PermissionRule(按 tool/path/command 匹配 + priority)
//   - 会话级 always-allow(/permissions 的 "always" 记忆)
// 任何回归都会让用户在 TUI 上要么多出现确认弹窗、要么危险命令被静默放行,
// 体感非常直接,所以这块测试用例密度意图高于别的模块。

#include <gtest/gtest.h>

#include "permissions/permissions.hpp"

using acecode::PermissionManager;
using acecode::PermissionMode;
using acecode::PermissionRule;
using acecode::RuleAction;

// 场景:Default 模式下,read-only 工具(is_read_only=true)自动放行,
// 写/执行工具(is_read_only=false)需要提示用户确认。
TEST(Permissions, DefaultModeAllowsReadOnlyTools) {
    PermissionManager pm;
    pm.set_mode(PermissionMode::Default);

    // Read-only: auto-allow without prompt.
    EXPECT_TRUE(pm.should_auto_allow("file_read", /*is_read_only=*/true));
    EXPECT_TRUE(pm.should_auto_allow("grep",      /*is_read_only=*/true));
    EXPECT_TRUE(pm.should_auto_allow("TodoWrite", /*is_read_only=*/false));

    // Write/exec: require prompt in default mode.
    EXPECT_FALSE(pm.should_auto_allow("file_write", /*is_read_only=*/false));
    EXPECT_FALSE(pm.should_auto_allow("bash",       /*is_read_only=*/false));
}

TEST(Permissions, AllowsOnlyTheNativeAgentBrowserToolSetWithoutPrompt) {
    PermissionManager pm;
    pm.set_mode(PermissionMode::Default);

    EXPECT_TRUE(pm.should_auto_allow("browser_click", false));
    EXPECT_TRUE(pm.should_auto_allow("browser_evaluate", false));
    EXPECT_TRUE(pm.should_auto_allow("browser_close", false));
    EXPECT_FALSE(pm.should_auto_allow("browser_untrusted_plugin_action", false));
}

// 场景:Yolo 模式自动放行全部工具权限,包括 bash、file_write 这类高风险项。
// AgentLoop 不得在此之上追加任何权限确认门。
TEST(Permissions, YoloModeAllowsAll) {
    PermissionManager pm;
    pm.set_mode(PermissionMode::Yolo);
    EXPECT_TRUE(pm.should_auto_allow("bash",       false));
    EXPECT_TRUE(pm.should_auto_allow("file_write", false));
    EXPECT_TRUE(pm.should_auto_allow("file_edit",  false));
}

// 场景:Auto 模式自动放行 file_write / file_edit,但仍然拦截 bash;
// 这个模式是为了让"大段写代码"不被反复打断,但危险命令(shell 执行)
// 还要用户确认,测试锁定这条边界。
TEST(Permissions, AutoModeAllowsFileWritesButNotBash) {
    PermissionManager pm;
    pm.set_mode(PermissionMode::Auto);
    EXPECT_TRUE(pm.should_auto_allow("file_write", false));
    EXPECT_TRUE(pm.should_auto_allow("file_edit",  false));
    EXPECT_FALSE(pm.should_auto_allow("bash",      false));
}

// 场景:Plan 模式只按 Default 一样自动放行 read-only 工具;普通写工具
// 不能因为之前处在 Auto/Yolo 就被 PermissionManager 直接放行。
TEST(Permissions, PlanModeAllowsOnlyReadOnlyByDefault) {
    PermissionManager pm;
    pm.set_mode(PermissionMode::Auto);
    pm.set_mode(PermissionMode::Plan);

    EXPECT_TRUE(pm.should_auto_allow("file_read", true));
    EXPECT_TRUE(pm.should_auto_allow("TodoWrite", false));
    EXPECT_FALSE(pm.should_auto_allow("file_write", false));
    EXPECT_FALSE(pm.should_auto_allow("file_edit", false));
    EXPECT_FALSE(pm.should_auto_allow("bash", false));
}

// 场景:进入 Plan 模式时保存之前的非 Plan mode,ExitPlanMode 恢复它;
// 如果原来就在 Plan 里重复 set,不能把 pre-plan 覆盖成 Plan。
TEST(Permissions, PlanModeRestoresPreviousNonPlanMode) {
    PermissionManager pm;
    pm.set_mode(PermissionMode::Auto);
    pm.set_mode(PermissionMode::Plan);
    EXPECT_EQ(pm.mode(), PermissionMode::Plan);
    EXPECT_EQ(pm.pre_plan_mode(), PermissionMode::Auto);

    pm.set_mode(PermissionMode::Plan);
    EXPECT_EQ(pm.pre_plan_mode(), PermissionMode::Auto);

    EXPECT_EQ(pm.restore_pre_plan_mode(), PermissionMode::Auto);
    EXPECT_EQ(pm.mode(), PermissionMode::Auto);
    EXPECT_EQ(pm.pre_plan_mode(), PermissionMode::Default);
}

TEST(Permissions, CycleModeIncludesPlanMode) {
    PermissionManager pm;
    EXPECT_EQ(pm.cycle_mode(), PermissionMode::Auto);
    EXPECT_EQ(pm.cycle_mode(), PermissionMode::Yolo);
    EXPECT_EQ(pm.cycle_mode(), PermissionMode::Plan);
    EXPECT_EQ(pm.cycle_mode(), PermissionMode::Default);
}

// 场景:添加一条针对 bash + command 前缀 "ls " 的 Allow 规则后,ls -la
// 自动放行,rm -rf / 不命中规则(走 Default 模式的常规确认)仍被拦截。
TEST(Permissions, GlobRuleMatchingAllowsMatchedCommand) {
    PermissionManager pm;
    pm.set_mode(PermissionMode::Default);

    PermissionRule rule;
    rule.tool_pattern = "bash";
    rule.command_pattern = "ls ";  // prefix match
    rule.action = RuleAction::Allow;
    rule.priority = 10;
    pm.add_rule(rule);

    EXPECT_TRUE(pm.should_auto_allow("bash", /*is_read_only=*/false,
                                     /*path=*/"", /*command=*/"ls -la"));
    EXPECT_FALSE(pm.should_auto_allow("bash", /*is_read_only=*/false,
                                      /*path=*/"", /*command=*/"rm -rf /"));
}

// 场景:规则的 tool_pattern 必须生效——针对 bash 的规则不能顺带把
// file_write 也一起放行,否则"只给某个工具加 allow"就失去语义。
TEST(Permissions, GlobRuleMatchingRespectsToolPattern) {
    PermissionManager pm;
    pm.set_mode(PermissionMode::Default);

    // Rule targets bash only — file_write should fall back to default prompt.
    PermissionRule rule;
    rule.tool_pattern = "bash";
    rule.action = RuleAction::Allow;
    rule.priority = 10;
    pm.add_rule(rule);

    EXPECT_TRUE(pm.should_auto_allow("bash",       false));
    EXPECT_FALSE(pm.should_auto_allow("file_write", false));
}

// 场景:即使在 Yolo 这种 baseline 全放行的模式下,一条高优先级的 Deny
// 规则仍能精准拦住 rm -rf;而未命中 Deny 的命令还是按 Yolo 放行。
// 这是"即使开 yolo,也要能黑名单少数危险命令"的守门机制。
TEST(Permissions, HigherPriorityDenyBeatsAllow) {
    PermissionManager pm;
    pm.set_mode(PermissionMode::Yolo);  // baseline allow-all

    // Explicit deny on a specific pattern must win over mode-based allow.
    PermissionRule deny;
    deny.tool_pattern = "bash";
    deny.command_pattern = "rm -rf";
    deny.action = RuleAction::Deny;
    deny.priority = 100;
    pm.add_rule(deny);

    EXPECT_FALSE(pm.should_auto_allow("bash", false, "", "rm -rf /"));
    // Commands that don't match the deny pattern still go through Yolo.
    EXPECT_TRUE(pm.should_auto_allow("bash", false, "", "echo hi"));
}

// 场景:用户在确认弹窗选"总是允许"后,该工具在后续会话内自动放行;
// clear_session_allows 调用后 sticky 状态清零——mode 切换时触发。
TEST(Permissions, SessionAllowStickyForTool) {
    PermissionManager pm;
    pm.set_mode(PermissionMode::Default);
    EXPECT_FALSE(pm.should_auto_allow("bash", false));
    pm.add_session_allow("bash");
    EXPECT_FALSE(pm.should_auto_allow("bash", false));
    EXPECT_FALSE(pm.has_session_allow("bash"));
    pm.add_session_allow("file_edit");
    EXPECT_TRUE(pm.has_session_allow("file_edit"));
    pm.clear_session_allows();
    EXPECT_FALSE(pm.has_session_allow("file_edit"));
    EXPECT_FALSE(pm.has_session_allow("bash"));
}

// 场景:apply_patch(GPT / Codex 系模型的编辑工具)在各模式下的权限语义
// (openspec add-gpt-apply-patch-adaptation)。
// 期望:与 file_edit 完全一致 —— Default 需确认,Auto 自动放行,Yolo 放行;
// 内置的 .acecode/rules/** 保护对它同样生效(matched_rule 给 Deny)。
// 回归:漏掉 Auto 分支时 GPT 用户在 Auto 模式下每次改文件都会被弹窗打断。
TEST(Permissions, ApplyPatchFollowsFileEditSemantics) {
    PermissionManager pm;
    pm.set_mode(PermissionMode::Default);
    EXPECT_FALSE(pm.should_auto_allow("apply_patch", false));

    pm.set_mode(PermissionMode::Auto);
    EXPECT_TRUE(pm.should_auto_allow("apply_patch", false));

    pm.set_mode(PermissionMode::Yolo);
    EXPECT_TRUE(pm.should_auto_allow("apply_patch", false));

    pm.set_mode(PermissionMode::Auto);
    EXPECT_EQ(pm.matched_rule("apply_patch", "proj/.acecode/rules/exec.json"),
              std::optional<RuleAction>(RuleAction::Deny));
    EXPECT_FALSE(pm.should_auto_allow("apply_patch", false, "proj/.acecode/rules/exec.json"));
}

// 场景:Default / Auto 模式下调用 memory_read 与 memory_write(写入全局或当前工作区
// 作用域,openspec unify-memory-system 4.3)。
// 期望:memory_read 按只读自动放行;memory_write 在非 Yolo 模式下也自动放行 —— 目标
// 路径由工具在作用域目录内按清洗过的名字拼出,解析到作用域外(含符号链接逃逸)的
// 写入由存储层一律拒绝(见 memory_scope_store_test 的 SymlinkEscapeIsRejected)。
TEST(Permissions, MemoryToolsAreAutoApprovedForEitherScope) {
    for (const auto mode : {PermissionMode::Default, PermissionMode::Auto}) {
        PermissionManager pm;
        pm.set_mode(mode);
        EXPECT_TRUE(pm.should_auto_allow("memory_read", /*is_read_only=*/true));
        EXPECT_TRUE(pm.should_auto_allow("memory_write", /*is_read_only=*/false));
    }
}

TEST(Permissions, LegacyAutoReviewNormalizesToAuto) {
    const auto parsed = PermissionManager::parse_mode_name("auto-review");
    ASSERT_EQ(parsed, PermissionMode::Auto);
    EXPECT_STREQ(PermissionManager::mode_name(*parsed), "auto");
    EXPECT_EQ(PermissionManager::canonical_mode_name(" auto-review "), "auto");
    EXPECT_FALSE(PermissionManager::parse_mode_name("auto_review").has_value());
    EXPECT_FALSE(PermissionManager::parse_mode_name("AutoReview").has_value());

    PermissionManager pm;
    pm.set_mode(*parsed);
    const auto generation = pm.mode_generation();
    pm.set_mode(PermissionMode::Auto);
    EXPECT_EQ(pm.mode_generation(), generation);
    EXPECT_TRUE(pm.should_auto_allow("file_write", false));
    EXPECT_TRUE(pm.should_auto_allow("file_edit", false));
    EXPECT_TRUE(pm.should_auto_allow("apply_patch", false));
    EXPECT_FALSE(pm.should_auto_allow("bash", false));
}
