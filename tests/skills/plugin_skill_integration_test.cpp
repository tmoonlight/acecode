// 插件技能与插件命令接入技能注册表 / opencode 命令表的测试。

#include "config/config.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_settings.hpp"
#include "plugins/plugin_store.hpp"
#include "skills/opencode_command.hpp"
#include "skills/skill_loader.hpp"
#include "skills/skill_registry.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

using namespace acecode;
using acecode_test::PluginTempDir;

namespace {

void install_demo(const PluginTempDir& dir) {
    dir.write("demo/.claude-plugin/plugin.json", R"({"name":"demo"})");
    dir.write("demo/skills/review/SKILL.md",
              "---\nname: review\ndescription: Review code\n---\nSee ${CLAUDE_PLUGIN_ROOT}/rules.md\n");
    dir.write("demo/commands/fix.md", "---\ndescription: Fix\n---\nFix $ARGUMENTS[0] then $1\n");
    dir.write("demo/commands/plain.md", "Just do it\n");
    plugins::InstalledPlugin record;
    record.name = "demo";
    record.install_path = path_to_utf8(dir.root() / "demo");
    ASSERT_TRUE(plugins::put_installed_plugin(dir.data_dir(), record));
}

} // namespace

// 场景:技能注册表没有任何扫描根,进程快照里有一个启用的插件。
// 期望:插件技能以「插件名:技能名」出现,命令键也带冒号;正文读取时替换插件目录变量;
// 快照关闭后技能消失(注册表每次刷新都看快照,不需要重新 configure)。
TEST(PluginSkills, RegistryListsNamespacedPluginSkills) {
    PluginTempDir dir("skills");
    install_demo(dir);
    SkillRegistry registry;
    registry.configure({}, {}, std::nullopt);
    {
        plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});
        const auto skill = registry.find("demo:review");
        ASSERT_TRUE(skill.has_value());
        EXPECT_EQ(skill->command_key, "demo:review");
        EXPECT_EQ(skill->plugin, "demo");
        const auto text = registry.read_skill_text("demo:review");
        ASSERT_TRUE(text.has_value());
        EXPECT_NE(text->find(path_to_utf8_generic(dir.root() / "demo") + "/rules.md"), std::string::npos);
        EXPECT_EQ(text->find("${CLAUDE_PLUGIN_ROOT}"), std::string::npos);
    }
    EXPECT_FALSE(registry.find("demo:review").has_value());
}

// 场景:用户在 skills.disabled 里写了插件技能的完整名字;另外普通技能名带冒号。
// 期望:插件技能被过滤;普通技能的命令键规则保持不变(冒号仍被丢弃,行为与改动前逐字节一致)。
TEST(PluginSkills, DisabledFilterAndUnchangedPlainCommandKeys) {
    PluginTempDir dir("skills-disabled");
    install_demo(dir);
    plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});
    SkillRegistry registry;
    registry.configure({}, {"demo:review"}, std::nullopt);
    EXPECT_FALSE(registry.find("demo:review").has_value());
    EXPECT_EQ(normalize_skill_command_key("a:b"), "ab");
    EXPECT_EQ(plugin_skill_command_key("Demo", "My Skill"), "demo:my-skill");
}

// 场景:插件的 commands/*.md 进入命令表,用户敲 /demo:fix a b。
// 期望:按 Claude 的规则展开($ARGUMENTS[0] 与 $1 都从 0 开始计);没有占位符的命令在末尾追加
// "ARGUMENTS: ..."。
TEST(PluginCommands, LoadedWithClaudeArgumentRules) {
    PluginTempDir dir("commands");
    install_demo(dir);
    plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});
    AppConfig config;
    config.skills.reuse_opencode = false;
    const auto fix = find_opencode_command(config, path_to_utf8(dir.root()), "demo:fix");
    ASSERT_TRUE(fix.has_value());
    EXPECT_TRUE(fix->claude_arguments);
    EXPECT_EQ(expand_opencode_command_template(*fix, "alpha beta"), "Fix alpha then beta");
    const auto plain = find_opencode_command(config, path_to_utf8(dir.root()), "demo:plain");
    ASSERT_TRUE(plain.has_value());
    EXPECT_EQ(expand_opencode_command_template(*plain, "x y"), "Just do it\n\nARGUMENTS: x y");
    EXPECT_EQ(expand_opencode_command_template(*plain, ""), "Just do it");
}

// 场景:插件全局启用;工作区 A 的本机设置停用它,工作区 B 没有设置。daemon 给每个会话建
// 自己的技能注册表,工作目录就是会话目录。
// 期望:A 的注册表里没有插件技能,命令表也没有插件命令;B 的注册表与命令表都有。
TEST(PluginSkills, WorkspaceDisableHidesSkillsAndCommands) {
    PluginTempDir dir("skills-workspace");
    install_demo(dir);
    std::filesystem::create_directories(dir.root() / "a" / ".git");
    std::filesystem::create_directories(dir.root() / "b" / ".git");
    dir.write("a/.acecode/settings.local.json", R"({"enabledPlugins":{"demo":false}})");
    const auto ws_a = path_to_utf8(dir.root() / "a");
    const auto ws_b = path_to_utf8(dir.root() / "b");
    plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});
    SkillRegistry a;
    a.set_working_dir(ws_a);
    a.configure({}, {}, std::nullopt);
    SkillRegistry b;
    b.set_working_dir(ws_b);
    b.configure({}, {}, std::nullopt);
    EXPECT_FALSE(a.find("demo:review").has_value());
    EXPECT_TRUE(b.find("demo:review").has_value());
    AppConfig config;
    config.skills.reuse_opencode = false;
    EXPECT_FALSE(find_opencode_command(config, ws_a, "demo:fix").has_value());
    EXPECT_TRUE(find_opencode_command(config, ws_b, "demo:fix").has_value());
}
