// 会话里的 inspect_plugin / install_plugin 工具的单元测试。数据目录全部注入临时目录,
// 不读写开发者真实的 ~/.acecode。
//
// 背景(回归):plugin-creator 技能原来让模型在 bash 里跑 `acecode plugin add`,开发机上
// PATH 里的 acecode 是旧版本,没有 plugin 子命令,插件做好了却装不上。现在改成由当前
// 进程执行的两个工具。

#include "plugin_install/plugin_install_tool.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

#include <atomic>

using namespace acecode::plugins;
using acecode_test::PluginTempDir;
using nlohmann::json;

namespace {

void write_command_plugin(const PluginTempDir& dir, const std::string& folder, const std::string& name) {
    dir.write(folder + "/.claude-plugin/plugin.json",
              json{{"name", name}, {"version", "1.0.0"}, {"description", "d"}}.dump());
    dir.write(folder + "/commands/now.md", "---\ndescription: show time\n---\nWhat time is it?\n");
}

std::string path_args(const std::string& path) {
    return json{{"path", path}}.dump();
}

acecode::ToolContext context_in(const std::string& cwd) {
    acecode::ToolContext ctx;
    ctx.cwd = cwd;
    return ctx;
}

} // namespace

// 场景:模型在加载 plugin-creator 技能之前看工具表。
// 期望:两个工具都挂在这个技能上(否则会一直占着工具表);检查是只读的(自动放行),
// 安装不是只读的(要走权限确认),而且在定时任务里给出拒绝说明。
TEST(PluginInstallTool, BothToolsAreGatedByThePluginCreatorSkill) {
    const auto inspect = create_inspect_plugin_tool();
    const auto install = create_install_plugin_tool();
    EXPECT_EQ(inspect.definition.name, "inspect_plugin");
    EXPECT_EQ(install.definition.name, "install_plugin");
    EXPECT_EQ(inspect.activation_skill, "plugin-creator");
    EXPECT_EQ(install.activation_skill, "plugin-creator");
    EXPECT_FALSE(inspect.activation_hint.empty());
    EXPECT_TRUE(inspect.is_read_only);
    EXPECT_FALSE(install.is_read_only);
    EXPECT_TRUE(install.requires_serial_execution);
    EXPECT_FALSE(install.loop_execution_refusal.empty());
}

// 场景:检查一个合法的插件文件夹,路径用相对会话目录的写法。
// 期望:按会话目录解析出插件,输出里有插件名与命令名,不往数据目录写安装记录。
TEST(PluginInstallTool, InspectResolvesRelativePathAgainstSessionFolder) {
    PluginTempDir dir("tool-inspect");
    write_command_plugin(dir, "work/us-time", "us-time");
    const auto tool = create_inspect_plugin_tool({dir.data_dir(), {}});
    const auto result = tool.execute(path_args("us-time"),
                                     context_in(acecode::path_to_utf8(dir.root() / "work")));
    ASSERT_TRUE(result.success) << result.output;
    EXPECT_NE(result.output.find("us-time"), std::string::npos);
    EXPECT_NE(result.output.find("us-time:now"), std::string::npos) << result.output;
    EXPECT_EQ(result.metadata["plugin"], "us-time");
    EXPECT_FALSE(find_installed_plugin(dir.data_dir(), "us-time").has_value());
}

// 场景:检查工具收到一个 .zip。
// 期望:直接拒绝并提示用 install_plugin。检查是只读工具、会被自动放行,不能借它往
// 数据目录解压大文件。
TEST(PluginInstallTool, InspectRejectsZipFiles) {
    PluginTempDir dir("tool-inspect-zip");
    const auto zip = dir.write("p.zip", "PK");
    const auto tool = create_inspect_plugin_tool({dir.data_dir(), {}});
    const auto result = tool.execute(path_args(acecode::path_to_utf8(zip)), context_in(""));
    EXPECT_FALSE(result.success);
    EXPECT_NE(result.output.find("install_plugin"), std::string::npos) << result.output;
}

// 场景:参数缺 path,或者路径不存在。
// 期望:返回错误而不是崩溃,错误里说明原因。
TEST(PluginInstallTool, ReportsMissingOrNonexistentPath) {
    PluginTempDir dir("tool-missing");
    const auto tool = create_install_plugin_tool({dir.data_dir(), {}});
    const auto missing = tool.execute("{}", context_in(""));
    EXPECT_FALSE(missing.success);
    EXPECT_NE(missing.output.find("path is required"), std::string::npos);
    const auto nowhere = tool.execute(path_args(acecode::path_to_utf8(dir.root() / "nope")), context_in(""));
    EXPECT_FALSE(nowhere.success);
    EXPECT_NE(nowhere.output.find("does not exist"), std::string::npos);
}

// 场景:用户同意后安装一个只有命令的插件(就是这次反馈里的 us-time)。
// 期望:写进注入的数据目录、默认启用;输出告诉模型可以直接用 /us-time:now;
// 没有钩子和 MCP,不触发运行时刷新(刷新钩子注册表与 MCP 有成本,只在需要时做)。
TEST(PluginInstallTool, InstallsCommandPluginWithoutRuntimeRefresh) {
    PluginTempDir dir("tool-install");
    write_command_plugin(dir, "us-time", "us-time");
    int refreshes = 0;
    const auto tool = create_install_plugin_tool({dir.data_dir(), [&refreshes] { ++refreshes; }});
    const auto result = tool.execute(path_args(acecode::path_to_utf8(dir.root() / "us-time")), context_in(""));
    ASSERT_TRUE(result.success) << result.output;
    EXPECT_NE(result.output.find("Installed us-time 1.0.0 (enabled)."), std::string::npos) << result.output;
    EXPECT_NE(result.output.find("/us-time:now"), std::string::npos) << result.output;
    EXPECT_EQ(result.metadata["enabled"], true);
    EXPECT_EQ(result.metadata["updated"], false);
    EXPECT_EQ(refreshes, 0);
    const auto record = find_installed_plugin(dir.data_dir(), "us-time");
    ASSERT_TRUE(record.has_value());
    EXPECT_TRUE(record->enabled);

    // 改完插件再装一次:报告为更新,启用状态保留。
    const auto again = tool.execute(path_args(acecode::path_to_utf8(dir.root() / "us-time")), context_in(""));
    ASSERT_TRUE(again.success) << again.output;
    EXPECT_EQ(again.metadata["updated"], true);
}

// 场景:安装带钩子和 MCP 服务器的插件。
// 期望:装完调用一次运行时刷新,让本进程的钩子注册表与 MCP 跟上;输出提醒钩子待审核
// (工具不替用户信任钩子)。
TEST(PluginInstallTool, RefreshesRuntimeAndLeavesHooksPendingForHookPlugins) {
    PluginTempDir dir("tool-hooks");
    write_command_plugin(dir, "guard", "guard");
    dir.write("guard/hooks/hooks.json",
              R"({"hooks":{"Stop":[{"hooks":[{"type":"command","command":"python \"${CLAUDE_PLUGIN_ROOT}/h.py\""}]}]}})");
    dir.write("guard/.mcp.json", R"({"db":{"command":"node","args":["${CLAUDE_PLUGIN_ROOT}/s.js"]}})");
    int refreshes = 0;
    const auto tool = create_install_plugin_tool({dir.data_dir(), [&refreshes] { ++refreshes; }});
    const auto result = tool.execute(path_args(acecode::path_to_utf8(dir.root() / "guard")), context_in(""));
    ASSERT_TRUE(result.success) << result.output;
    EXPECT_EQ(refreshes, 1);
    EXPECT_NE(result.output.find("pending review"), std::string::npos) << result.output;
}

// 场景:无人值守的 goal 回合里模型调用安装(写工具在这种回合会被自动放行,没人看过确认)。
// 期望:插件装上但停用,带 MCP 的插件不会就此启动程序,也不触发运行时刷新;
// 输出说明用户可以去设置页启用。
TEST(PluginInstallTool, UnattendedGoalTurnInstallsDisabled) {
    PluginTempDir dir("tool-unattended");
    write_command_plugin(dir, "svc", "svc");
    dir.write("svc/.mcp.json", R"({"db":{"command":"node","args":["s.js"]}})");
    int refreshes = 0;
    const auto tool = create_install_plugin_tool({dir.data_dir(), [&refreshes] { ++refreshes; }});
    auto ctx = context_in("");
    ctx.goal_unattended_active = [] { return true; };
    const auto result = tool.execute(path_args(acecode::path_to_utf8(dir.root() / "svc")), ctx);
    ASSERT_TRUE(result.success) << result.output;
    EXPECT_EQ(result.metadata["enabled"], false);
    EXPECT_EQ(refreshes, 0);
    EXPECT_NE(result.output.find("disabled"), std::string::npos);
    const auto record = find_installed_plugin(dir.data_dir(), "svc");
    ASSERT_TRUE(record.has_value());
    EXPECT_FALSE(record->enabled);
}

// 场景:用户在确认前已经按了停止。
// 期望:不安装,数据目录里没有记录。
TEST(PluginInstallTool, AbortedTurnDoesNotInstall) {
    PluginTempDir dir("tool-abort");
    write_command_plugin(dir, "p", "p");
    const auto tool = create_install_plugin_tool({dir.data_dir(), {}});
    std::atomic<bool> abort{true};
    auto ctx = context_in("");
    ctx.abort_flag = &abort;
    const auto result = tool.execute(path_args(acecode::path_to_utf8(dir.root() / "p")), ctx);
    EXPECT_FALSE(result.success);
    EXPECT_FALSE(find_installed_plugin(dir.data_dir(), "p").has_value());
}
