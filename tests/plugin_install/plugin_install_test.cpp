// 插件安装 / 卸载 / 预装同步 / Claude Code 导入的单元测试。全部在临时目录里进行,
// 不读写开发者真实的 ~/.acecode 与 ~/.claude。

#include "plugin_install/bundled_plugins.hpp"
#include "plugin_install/claude_import.hpp"
#include "plugin_install/plugin_install.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

using namespace acecode::plugins;
using acecode_test::PluginTempDir;
using nlohmann::json;

namespace {

void write_plugin(const PluginTempDir& dir, const std::string& folder, const std::string& name,
                  const std::string& version) {
    dir.write(folder + "/.acecode-plugin/plugin.json", json{
        {"name", name},
        {"version", version},
        {"userConfig", {{"on", {{"type", "boolean"}, {"title", "On"}, {"description", "d"}}}}},
    }.dump());
    dir.write(folder + "/skills/a/SKILL.md", "---\nname: a\ndescription: d\n---\nbody\n");
    dir.write(folder + "/.git/HEAD", "ref: refs/heads/main\n");
}

} // namespace

// 场景:从一个带 .git 目录的插件文件夹安装,改过选项后再装同名新版本。
// 期望:首装复制到 cache/<名字>/<版本>-<后缀>/,不带 .git,默认启用;
// 覆盖安装换新目录、删掉旧目录,并保留原来的启用状态与选项。
TEST(PluginInstall, InstallsIntoVersionedCacheAndKeepsStateOnUpdate) {
    PluginTempDir dir("install");
    write_plugin(dir, "v1", "demo", "1.0.0");
    const auto first = install_plugin_from_directory(dir.data_dir(), dir.root() / "v1", {});
    ASSERT_TRUE(first.ok) << first.error;
    EXPECT_FALSE(first.updated);
    const auto first_path = acecode::path_from_utf8(first.record.install_path);
    EXPECT_TRUE(std::filesystem::is_regular_file(first_path / "skills" / "a" / "SKILL.md"));
    EXPECT_FALSE(std::filesystem::exists(first_path / ".git"));
    EXPECT_EQ(acecode::path_to_utf8(first_path.parent_path().filename()), "demo");
    EXPECT_EQ(acecode::path_to_utf8(first_path.filename()).rfind("1.0.0-", 0), 0u);
    EXPECT_TRUE(first.record.enabled);
    EXPECT_EQ(first.report["skills"][0]["name"], "demo:a");

    ASSERT_TRUE(set_plugin_enabled(dir.data_dir(), "demo", false));
    ASSERT_TRUE(set_plugin_options(dir.data_dir(), "demo", json{{"on", true}}));
    write_plugin(dir, "v2", "demo", "2.0.0");
    const auto second = install_plugin_from_directory(dir.data_dir(), dir.root() / "v2", {});
    ASSERT_TRUE(second.ok) << second.error;
    EXPECT_TRUE(second.updated);
    EXPECT_FALSE(second.record.enabled);
    EXPECT_EQ(second.record.options["on"], true);
    EXPECT_EQ(second.record.version, "2.0.0");
    EXPECT_FALSE(std::filesystem::exists(first_path));
}

// 场景:安装一个不是插件的文件夹,以及插件名被保留的文件夹。
// 期望:安装失败,安装记录里什么都不留。
TEST(PluginInstall, RejectsInvalidSources) {
    PluginTempDir dir("invalid");
    dir.write("empty/readme.txt", "x");
    EXPECT_FALSE(install_plugin_from_directory(dir.data_dir(), dir.root() / "empty", {}).ok);
    dir.write("reserved/.acecode-plugin/plugin.json", R"({"name":"side"})");
    EXPECT_FALSE(install_plugin_from_directory(dir.data_dir(), dir.root() / "reserved", {}).ok);
    EXPECT_TRUE(read_plugin_store(dir.data_dir()).plugins.empty());
}

// 场景:卸载普通插件(不带 purge / 带 purge)。
// 期望:安装目录删掉;数据目录默认保留,purge 时一起删;再卸载一次报未安装。
TEST(PluginInstall, UninstallKeepsDataUnlessPurged) {
    PluginTempDir dir("uninstall");
    write_plugin(dir, "src", "demo", "1.0.0");
    ASSERT_TRUE(install_plugin_from_directory(dir.data_dir(), dir.root() / "src", {}).ok);
    const auto data = acecode::path_from_utf8(plugin_data_dir(dir.data_dir(), "demo"));
    ASSERT_TRUE(std::filesystem::is_directory(data));
    std::string error;
    ASSERT_TRUE(uninstall_plugin(dir.data_dir(), "demo", false, &error)) << error;
    EXPECT_TRUE(std::filesystem::is_directory(data));
    EXPECT_FALSE(std::filesystem::exists(acecode::path_from_utf8(plugin_cache_root(dir.data_dir())) / "demo"));
    EXPECT_FALSE(uninstall_plugin(dir.data_dir(), "demo", false, &error));

    ASSERT_TRUE(install_plugin_from_directory(dir.data_dir(), dir.root() / "src", {}).ok);
    ASSERT_TRUE(uninstall_plugin(dir.data_dir(), "demo", true, &error)) << error;
    EXPECT_FALSE(std::filesystem::exists(data));
}

// 场景:随包示例插件第一次同步、版本升级、用户卸载后再同步;另有用户自己装的同名插件。
// 期望:首次安装并启用;版本变化时升级且保留选项;用户卸载后不再装回;用户自己装的同名插件不被覆盖。
TEST(BundledPlugins, ReconcileInstallsUpdatesAndRespectsUninstall) {
    PluginTempDir dir("bundled");
    write_plugin(dir, "bundle/fireworks", "fireworks", "1.0.0");
    write_plugin(dir, "bundle/mine", "mine", "1.0.0");
    write_plugin(dir, "user-mine", "mine", "9.9.9");
    ASSERT_TRUE(install_plugin_from_directory(dir.data_dir(), dir.root() / "user-mine", {}).ok);

    auto result = reconcile_bundled_plugins(dir.data_dir(), dir.root() / "bundle");
    EXPECT_EQ(result.installed, (std::vector<std::string>{"fireworks"}));
    EXPECT_EQ(find_installed_plugin(dir.data_dir(), "mine")->version, "9.9.9");
    EXPECT_EQ(find_installed_plugin(dir.data_dir(), "fireworks")->source_type, "bundled");

    ASSERT_TRUE(set_plugin_options(dir.data_dir(), "fireworks", json{{"on", true}}));
    write_plugin(dir, "bundle/fireworks", "fireworks", "1.1.0");
    result = reconcile_bundled_plugins(dir.data_dir(), dir.root() / "bundle");
    EXPECT_EQ(result.updated, (std::vector<std::string>{"fireworks"}));
    EXPECT_EQ(find_installed_plugin(dir.data_dir(), "fireworks")->options["on"], true);

    ASSERT_TRUE(uninstall_plugin(dir.data_dir(), "fireworks", false));
    result = reconcile_bundled_plugins(dir.data_dir(), dir.root() / "bundle");
    EXPECT_TRUE(result.installed.empty());
    EXPECT_FALSE(find_installed_plugin(dir.data_dir(), "fireworks").has_value());
}

// 场景:一个假的 Claude Code 目录:同一插件有项目级与用户级两条记录、另一个插件的安装目录已被删掉,
// settings.json 里停用了其中一个。
// 期望:每个插件只列一次且取用户级记录;目录不存在的标为不可导入;导入后来源记为 claude,
// Claude 里停用的导入后仍是停用。
TEST(ClaudeImport, ListsAndImportsInstalledClaudePlugins) {
    PluginTempDir dir("claude");
    write_plugin(dir, "claude/cache/m/good/2.0.0", "good", "2.0.0");
    const auto good_path = acecode::path_to_utf8(dir.root() / "claude" / "cache" / "m" / "good" / "2.0.0");
    dir.write("claude/plugins/installed_plugins.json", json{
        {"version", 2},
        {"plugins", {
            {"good@m", json::array({
                {{"scope", "project"}, {"installPath", "/nowhere"}, {"version", "1.0.0"}, {"lastUpdated", "2026-12-01"}},
                {{"scope", "user"}, {"installPath", good_path}, {"version", "2.0.0"}, {"lastUpdated", "2026-01-01"}},
            })},
            {"gone@m", json::array({{{"scope", "user"}, {"installPath", "/does/not/exist"}, {"version", "1"}}})},
        }},
    }.dump());
    dir.write("claude/settings.json", R"({"enabledPlugins":{"good@m":false}})");
    const std::string claude_home = acecode::path_to_utf8(dir.root() / "claude");

    const auto candidates = list_claude_plugins(dir.data_dir(), claude_home);
    ASSERT_EQ(candidates.size(), 2u);
    EXPECT_EQ(candidates[0].id, "gone@m");
    EXPECT_FALSE(candidates[0].exists);
    EXPECT_EQ(candidates[1].id, "good@m");
    EXPECT_EQ(candidates[1].scope, "user");
    EXPECT_TRUE(candidates[1].exists);
    ASSERT_TRUE(candidates[1].enabled_in_claude.has_value());
    EXPECT_FALSE(*candidates[1].enabled_in_claude);

    EXPECT_FALSE(import_claude_plugin(dir.data_dir(), "gone@m", claude_home).ok);
    const auto imported = import_claude_plugin(dir.data_dir(), "good@m", claude_home);
    ASSERT_TRUE(imported.ok) << imported.error;
    EXPECT_EQ(imported.record.source_type, "claude");
    EXPECT_EQ(imported.record.source_ref, "good@m");
    EXPECT_FALSE(imported.record.enabled) << "Claude Code 里停用的插件导入后也应停用";
    EXPECT_TRUE(list_claude_plugins(dir.data_dir(), claude_home)[1].imported);
}

// 场景:插件全局启用;工作区项目设置停用它,本机设置没写;项目设置还启用了一个本机没装的插件。
// 期望:带工作区的列表里 enabled 是这个工作区的实际状态,并给出各层的值与决定来源(没写的层为 null);
// 不带工作区时只看全局层;工作区报告列出设置文件位置和缺失的插件。
TEST(PluginInstall, ReportsCarryWorkspaceLayers) {
    PluginTempDir dir("install-layers");
    write_plugin(dir, "v1", "demo", "1.0.0");
    ASSERT_TRUE(install_plugin_from_directory(dir.data_dir(), dir.root() / "v1", {}).ok);
    std::filesystem::create_directories(dir.root() / "ws" / ".git");
    dir.write("ws/.acecode/settings.json", R"({"enabledPlugins":{"demo":false,"ghost@market":true}})");
    const auto ws = acecode::path_to_utf8(dir.root() / "ws");

    const auto in_workspace = installed_plugin_report(dir.data_dir(), "demo", ws);
    ASSERT_TRUE(in_workspace.has_value());
    EXPECT_EQ((*in_workspace)["enabled"], false);
    EXPECT_EQ((*in_workspace)["userEnabled"], true);
    EXPECT_EQ((*in_workspace)["projectEnabled"], false);
    EXPECT_TRUE((*in_workspace)["localEnabled"].is_null());
    EXPECT_EQ((*in_workspace)["enabledSource"], "project");

    const auto global = installed_plugin_report(dir.data_dir(), "demo");
    ASSERT_TRUE(global.has_value());
    EXPECT_EQ((*global)["enabled"], true);
    EXPECT_EQ((*global)["enabledSource"], "user");

    const auto workspace = workspace_plugin_settings_report(dir.data_dir(), ws);
    ASSERT_TRUE(workspace.is_object());
    EXPECT_EQ(workspace["missing"], json::array({"ghost"}));
}
