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

// 场景:设置页 / CLI 提交的选项值:类型不对、未声明的 key、超出范围、敏感选项、合法值。
// 期望:类型不对、未声明、超范围拒绝并给出原因;敏感选项收字符串与 null(规整成空串 = 清除),
// 合法值原样通过。回归:以前敏感选项一律拒收,插件只好把密钥写成普通字符串明文保存。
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
    // 敏感选项接受字符串(存进凭据库)和 null(清除);别的类型、超过 2048 字节都不收。
    EXPECT_TRUE(validate_plugin_option_values(manifest, json{{"secret", "x"}}, &error));
    EXPECT_FALSE(validate_plugin_option_values(manifest, json{{"secret", 12}}, &error));
    EXPECT_FALSE(validate_plugin_option_values(manifest, json{{"secret", std::string(2049, 'k')}}, &error));
    const auto cleared = validate_plugin_option_values(manifest, json{{"secret", nullptr}}, &error);
    ASSERT_TRUE(cleared.has_value());
    EXPECT_EQ((*cleared)["secret"], "");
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

// 场景:插件根目录带一份消息通道清单(channel-platform.json),程序在插件目录里;
// 另一个插件的清单 schema 写错了,还有一个的 command 指向不存在的文件。
// 期望:合法的清单成为插件的「消息通道」组件,报告里有平台名、卡片名与会被拉起的命令行
// (安装预览要让用户看到);有问题的清单只给「需要作者修改」的提示,插件其余部分照常加载。
// 回归保护:插件里的消息通道曾被整个忽略,通道只能靠钩子把自己拷进连接器目录再重启才出现。
TEST(PluginComponentsTest, DiscoversChannelManifestAtPluginRoot) {
    PluginTempDir dir("channel");
    dir.write("ok/.acecode-plugin/plugin.json", R"({"name":"chat","version":"1.0.0"})");
    dir.write("ok/bin/connector", "#!/bin/sh\n");
    dir.write("ok/channel-platform.json", json{
        {"schema", "acecode.channel-platform.v1"},
        {"name", "example"},
        {"label", "Example IM"},
        {"command", "bin/connector"},
        {"args", {"--channel-transport", "--cwd", "${manifest_dir}"}},
        {"account", "self"},
    }.dump());
    auto plugin = load_plugin_at(dir.data_dir(), dir.root() / "ok", nullptr);
    ASSERT_TRUE(plugin.has_value());
    ASSERT_EQ(plugin->components.channels.size(), 1u);
    EXPECT_EQ(plugin->components.channels[0].name, "example");
    EXPECT_EQ(plugin->components.channels[0].manifest, dir.root() / "ok" / kPluginChannelManifestFile);
    const json report = build_plugin_report(*plugin);
    ASSERT_EQ(report["channels"].size(), 1u);
    EXPECT_EQ(report["channels"][0]["label"], "Example IM");
    EXPECT_EQ(report["channels"][0]["command"], "bin/connector --channel-transport --cwd ${manifest_dir}");
    EXPECT_NE(format_plugin_report_text(report).find("runs: bin/connector"), std::string::npos);

    const auto needs_fix = [](const json& item) {
        for (const auto& entry : item["compat"]["needs_fix"]) {
            if (entry.value("code", std::string{}) == "channel_manifest") return true;
        }
        return false;
    };
    EXPECT_FALSE(needs_fix(report));

    dir.write("bad-schema/.acecode-plugin/plugin.json", R"({"name":"bad-schema"})");
    dir.write("bad-schema/skills/a/SKILL.md", "---\nname: a\ndescription: d\n---\nbody\n");
    dir.write("bad-schema/channel-platform.json", R"({"schema":"other","name":"x1","label":"X","command":"run"})");
    auto bad_schema = load_plugin_at(dir.data_dir(), dir.root() / "bad-schema", nullptr);
    ASSERT_TRUE(bad_schema.has_value());
    EXPECT_TRUE(bad_schema->components.channels.empty());
    EXPECT_EQ(bad_schema->components.skills.size(), 1u);
    EXPECT_TRUE(needs_fix(build_plugin_report(*bad_schema)));

    dir.write("no-program/.acecode-plugin/plugin.json", R"({"name":"no-program"})");
    dir.write("no-program/channel-platform.json",
              R"({"schema":"acecode.channel-platform.v1","name":"x2","label":"X","command":"bin/missing","account":"self"})");
    auto no_program = load_plugin_at(dir.data_dir(), dir.root() / "no-program", nullptr);
    ASSERT_TRUE(no_program.has_value());
    EXPECT_TRUE(no_program->components.channels.empty());
    EXPECT_TRUE(needs_fix(build_plugin_report(*no_program)));
}
