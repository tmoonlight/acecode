// 已启用插件目录(catalog)、安装记录与选项、变量替换、兼容性报告的单元测试。

#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_report.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

using namespace acecode::plugins;
using acecode_test::PluginTempDir;
using nlohmann::json;

namespace {

// 在 dir 下写一个带选项、技能、钩子、MCP 的插件,并以 enabled 状态登记进安装记录。
std::filesystem::path write_demo_plugin(const PluginTempDir& dir, const std::string& name, bool enabled) {
    const std::string base = "src/" + name + "/";
    dir.write(base + ".claude-plugin/plugin.json", json{
        {"name", name},
        {"version", "1.0.0"},
        {"userConfig", {
            {"region", {{"type", "string"}, {"title", "Region"}, {"description", "d"}, {"default", "cn"}}},
            {"verbose", {{"type", "boolean"}, {"title", "Verbose"}, {"description", "d"}}},
        }},
    }.dump());
    dir.write(base + "skills/review/SKILL.md",
              "---\nname: review\ndescription: d\n---\nRead ${CLAUDE_PLUGIN_ROOT}/guide.md in ${user_config.region}\n");
    dir.write(base + "hooks/hooks.json",
              R"({"hooks":{"Stop":[{"hooks":[{"type":"command","command":"python \"${CLAUDE_PLUGIN_ROOT}/h.py\""}]}]}})");
    dir.write(base + ".mcp.json", R"({"db":{"command":"node","args":["${CLAUDE_PLUGIN_ROOT}/s.js"],"env":{"D":"${CLAUDE_PLUGIN_DATA}"}}})");
    const auto root = dir.root() / "src" / name;
    InstalledPlugin record;
    record.name = name;
    record.version = "1.0.0";
    record.install_path = acecode::path_to_utf8(root);
    record.enabled = enabled;
    record.source_type = "local";
    EXPECT_TRUE(put_installed_plugin(dir.data_dir(), record));
    return root;
}

} // namespace

// 场景:安装记录里一个启用、一个停用的插件;启用的那个没存过任何选项值。
// 期望:catalog 只含启用的;选项补齐默认值(字符串取 default,布尔没写默认值时为 false)。
TEST(PluginCatalog, LoadsOnlyEnabledPluginsWithDefaultOptions) {
    PluginTempDir dir("catalog");
    write_demo_plugin(dir, "alpha", true);
    write_demo_plugin(dir, "beta", false);
    const auto catalog = load_plugin_catalog(dir.data_dir());
    ASSERT_EQ(catalog.plugins.size(), 1u);
    const auto& plugin = catalog.plugins[0];
    EXPECT_EQ(plugin.name, "alpha");
    EXPECT_EQ(plugin.options["region"], "cn");
    EXPECT_EQ(plugin.options["verbose"], false);
    EXPECT_TRUE(std::filesystem::is_directory(plugin.data_dir));
}

// 场景:技能正文、钩子环境、MCP 定义里都用了 ${CLAUDE_PLUGIN_ROOT} / *_DATA / ${user_config.X}。
// 期望:替换成正斜杠的绝对路径与选项值;钩子拿到 ACECODE_* 与 CLAUDE_* 两套变量和选项变量;
// MCP 服务器名加「插件名:」前缀。
TEST(PluginCatalog, SubstitutesClaudeVariables) {
    PluginTempDir dir("vars");
    const auto root = write_demo_plugin(dir, "alpha", true);
    const auto catalog = load_plugin_catalog(dir.data_dir());
    ASSERT_EQ(catalog.plugins.size(), 1u);
    const auto& plugin = catalog.plugins[0];
    const std::string root_text = acecode::path_to_utf8_generic(root);

    const auto text = substitute_plugin_variables("${CLAUDE_PLUGIN_ROOT}/x ${user_config.region} ${CLAUDE_SKILL_DIR}",
                                                  plugin, root / "skills" / "review");
    EXPECT_EQ(text, root_text + "/x cn " + root_text + "/skills/review");
    EXPECT_EQ(text.find('\\'), std::string::npos);

    const auto env = plugin_hook_environment(plugin);
    EXPECT_EQ(env.at("ACECODE_PLUGIN_ROOT"), root_text);
    EXPECT_EQ(env.at("CLAUDE_PLUGIN_ROOT"), root_text);
    EXPECT_EQ(env.at("CLAUDE_PLUGIN_OPTION_REGION"), "cn");
    EXPECT_EQ(env.at("ACECODE_PLUGIN_OPTION_VERBOSE"), "false");

    const auto servers = plugin_runtime_mcp_servers(plugin);
    ASSERT_TRUE(servers.contains("alpha:db"));
    EXPECT_EQ(servers["alpha:db"]["args"][0], root_text + "/s.js");
    EXPECT_EQ(servers["alpha:db"]["env"]["D"], acecode::path_to_utf8_generic(plugin.data_dir));
}

// 场景:进程级快照默认关闭;headless 以空的放行集开启(没写 --enable-mcp)。
// 期望:关闭时返回空指针;空放行集时插件 MCP 一个都不接入,点名后只接入点名的那个。
TEST(PluginCatalog, ProcessCatalogIsOptInAndHonorsMcpAllowList) {
    PluginTempDir dir("process");
    write_demo_plugin(dir, "alpha", true);
    EXPECT_EQ(process_plugin_catalog(), nullptr);
    EXPECT_TRUE(process_plugin_mcp_servers().empty());
    {
        ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::set<std::string>{}});
        ASSERT_NE(process_plugin_catalog(), nullptr);
        EXPECT_TRUE(process_plugin_mcp_servers().empty());
    }
    {
        ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::set<std::string>{"alpha:db"}});
        EXPECT_TRUE(process_plugin_mcp_servers().contains("alpha:db"));
    }
    EXPECT_EQ(process_plugin_catalog(), nullptr);
}

// 场景:启停、改选项、卸载预装插件(要记进 dismissed_bundled)。
// 期望:每一步都写进 installed.json;对未安装插件的操作返回错误。
TEST(PluginStore, MutationsPersistAndReportMissingPlugins) {
    PluginTempDir dir("store");
    write_demo_plugin(dir, "alpha", true);
    std::string error;
    EXPECT_TRUE(set_plugin_enabled(dir.data_dir(), "alpha", false, &error));
    EXPECT_FALSE(find_installed_plugin(dir.data_dir(), "alpha")->enabled);
    EXPECT_TRUE(set_plugin_options(dir.data_dir(), "alpha", json{{"verbose", true}}, &error));
    EXPECT_EQ(find_installed_plugin(dir.data_dir(), "alpha")->options["verbose"], true);
    EXPECT_FALSE(set_plugin_enabled(dir.data_dir(), "ghost", true, &error));
    EXPECT_NE(error.find("ghost"), std::string::npos);
    EXPECT_TRUE(erase_installed_plugin(dir.data_dir(), "alpha", true, &error));
    const auto state = read_plugin_store(dir.data_dir());
    EXPECT_TRUE(state.plugins.empty());
    EXPECT_EQ(state.dismissed_bundled, (std::vector<std::string>{"alpha"}));
}

// 场景:设置页 / CLI 提交的选项值:类型不对、未声明的 key、敏感选项、合法值。
// 期望:前三种拒绝并给出原因,合法值原样通过。
TEST(PluginStore, ValidatesOptionValuesAgainstManifest) {
    PluginManifest manifest;
    manifest.user_config.push_back({"on", "boolean", "On"});
    UserConfigOption count{"count", "number", "Count"};
    count.min = 1;
    count.max = 5;
    manifest.user_config.push_back(count);
    UserConfigOption secret{"secret", "string", "Secret"};
    secret.sensitive = true;
    manifest.user_config.push_back(secret);
    std::string error;
    EXPECT_FALSE(validate_plugin_option_values(manifest, json{{"on", "yes"}}, &error));
    EXPECT_FALSE(validate_plugin_option_values(manifest, json{{"nope", 1}}, &error));
    EXPECT_FALSE(validate_plugin_option_values(manifest, json{{"secret", "x"}}, &error));
    EXPECT_FALSE(validate_plugin_option_values(manifest, json{{"count", 9}}, &error));
    const auto ok = validate_plugin_option_values(manifest, json{{"on", true}, {"count", 3}}, &error);
    ASSERT_TRUE(ok.has_value());
    EXPECT_EQ((*ok)["count"], 3);
}

// 场景:一个典型的 Claude 插件:agents/ 有子代理定义、钩子用了 $TOOL_INPUT 和 POSIX 单行命令、
// 还挂了 ACECode 不触发的 SubagentStop 事件和 prompt 型钩子。
// 期望:兼容性报告把它们分别归到 ignored / needs_fix;POSIX 单行命令只在 Windows 上判为需要修改。
TEST(PluginReport, ClassifiesClaudeCompatibility) {
    PluginTempDir dir("report");
    dir.write("p/.claude-plugin/plugin.json", R"({"name":"p"})");
    dir.write("p/agents/helper.md", "---\nname: helper\ndescription: d\n---\nbody\n");
    dir.write("p/hooks/hooks.json", R"({"hooks":{
      "PostToolUse":[{"matcher":"Bash","hooks":[{"type":"command","command":"printf '%s' \"$TOOL_INPUT\" | grep -q x || true"}]}],
      "SubagentStop":[{"hooks":[{"type":"command","command":"echo hi"}]}],
      "Stop":[{"hooks":[{"type":"prompt","prompt":"check"}]}]
    }})");
    auto plugin = load_plugin_at(dir.data_dir(), dir.root() / "p", nullptr);
    ASSERT_TRUE(plugin.has_value());
    const json report = build_plugin_report(*plugin);
    const auto has = [&report](const char* group, const std::string& code) {
        for (const auto& item : report["compat"][group]) {
            if (item.value("code", std::string{}) == code) return true;
        }
        return false;
    };
    EXPECT_TRUE(has("converted", "manifest_format"));
    EXPECT_TRUE(has("ignored", "agents"));
    EXPECT_TRUE(has("ignored", "hook_event"));
    EXPECT_TRUE(has("ignored", "hook_handler_type"));
    EXPECT_TRUE(has("needs_fix", "hook_tool_input_env"));
#ifdef _WIN32
    EXPECT_TRUE(has("needs_fix", "posix_hook"));
#else
    EXPECT_FALSE(has("needs_fix", "posix_hook"));
#endif
    EXPECT_EQ(report["hooks"]["handlers"], 1);
    EXPECT_FALSE(format_plugin_report_text(report).empty());
}
