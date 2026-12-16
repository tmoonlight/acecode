// 插件说明文件与组件发现的单元测试:Claude Code 写法的兼容、查找顺序、越界路径、
// ACECode 独有的特效字段,以及 Claude 写法 MCP 定义的翻译。

#include "plugins/plugin_components.hpp"
#include "plugins/plugin_manifest.hpp"
#include "test_support/plugins/plugin_fixture.hpp"

#include <gtest/gtest.h>

#include <algorithm>

using namespace acecode::plugins;
using acecode_test::PluginTempDir;
using nlohmann::json;

namespace {

bool has_diag(const std::vector<ManifestDiagnostic>& diags, const std::string& code) {
    return std::any_of(diags.begin(), diags.end(),
                       [&code](const ManifestDiagnostic& d) { return d.code == code; });
}

} // namespace

// 场景:一个 Claude Code 插件的 .claude-plugin/plugin.json,带 userConfig 与 ACECode
// 不支持的 lspServers / outputStyles。
// 期望:按 Claude 格式解析;选项全部读出;不支持的字段记进 ignored_fields 而不是报错。
TEST(PluginManifestParse, ParsesClaudeManifestWithUserConfigAndIgnoredFields) {
    PluginTempDir dir("claude-manifest");
    const auto root = dir.root() / "demo";
    dir.write("demo/.claude-plugin/plugin.json", R"({
      "name": "demo",
      "version": "1.2.0",
      "author": {"name": "Someone"},
      "userConfig": {
        "apiBase": {"type": "string", "title": "API base", "description": "d", "default": "https://x"},
        "loud": {"type": "boolean", "title": "Loud", "description": "d"},
        "token": {"type": "string", "title": "Token", "description": "d", "sensitive": true}
      },
      "lspServers": {},
      "outputStyles": "./styles"
    })");
    const auto result = load_plugin_manifest(root);
    ASSERT_FALSE(result.has_error());
    const auto& m = *result.manifest;
    EXPECT_EQ(m.name, "demo");
    EXPECT_EQ(m.format, ManifestFormat::Claude);
    EXPECT_EQ(m.author, "Someone");
    ASSERT_EQ(m.user_config.size(), 3u);
    EXPECT_TRUE(m.user_config[2].sensitive);
    // 敏感选项已支持(值存进系统凭据库),单个字符串的敏感选项不再给警告。
    EXPECT_FALSE(has_diag(result.diagnostics, "USER_CONFIG_SENSITIVE_TYPE"));
    EXPECT_EQ(m.ignored_fields, (std::vector<std::string>{"lspServers", "outputStyles"}));
}

// 场景:同一个插件同时带 .acecode-plugin 与 .claude-plugin 两份说明文件(多端发布)。
// 期望:只读 .acecode-plugin,不合并;ACECode 扩展字段 displayName 生效。
TEST(PluginManifestParse, PrefersAceCodeManifestOverClaude) {
    PluginTempDir dir("lookup-order");
    dir.write("p/.claude-plugin/plugin.json", R"({"name":"from-claude"})");
    dir.write("p/.acecode-plugin/plugin.json", R"({"name":"from-acecode","displayName":"Shown"})");
    const auto result = load_plugin_manifest(dir.root() / "p");
    ASSERT_FALSE(result.has_error());
    EXPECT_EQ(result.manifest->name, "from-acecode");
    EXPECT_EQ(result.manifest->display_name, "Shown");
    EXPECT_EQ(result.manifest->manifest_path, ".acecode-plugin/plugin.json");
}

// 场景:根目录有一个普通项目的 plugin.json(没有 agent-plugins.org 的 $schema),另有 skills/。
// 期望:根目录 plugin.json 不当作说明文件,退回按约定目录识别,名字取文件夹名。
TEST(PluginManifestParse, RootPluginJsonNeedsAgentPluginsSchema) {
    PluginTempDir dir("root-json");
    dir.write("My Tools/plugin.json", R"({"name":"something-else"})");
    dir.write("My Tools/skills/a/SKILL.md", "---\nname: a\ndescription: d\n---\nbody\n");
    const auto result = load_plugin_manifest(dir.root() / "My Tools");
    ASSERT_FALSE(result.has_error());
    EXPECT_EQ(result.manifest->format, ManifestFormat::Convention);
    EXPECT_EQ(result.manifest->name, "my-tools");
}

// 场景:说明文件里的追加路径想跳出插件目录(../、绝对路径)。
// 期望:这些路径一律拒绝并报 PATH_OUTSIDE_PLUGIN,不会被读取。
TEST(PluginManifestParse, RejectsComponentPathsOutsideThePlugin) {
    PluginTempDir dir("escape");
    dir.write("p/.claude-plugin/plugin.json",
              R"({"name":"p","skills":["../other","./ok"],"commands":"/etc"})");
    const auto result = load_plugin_manifest(dir.root() / "p");
    ASSERT_TRUE(result.manifest.has_value());
    EXPECT_TRUE(has_diag(result.diagnostics, "PATH_OUTSIDE_PLUGIN"));
    EXPECT_EQ(result.manifest->skill_paths, (std::vector<std::string>{"./ok"}));
    EXPECT_TRUE(result.manifest->command_paths.empty());
    EXPECT_FALSE(resolve_contained_path(dir.root() / "p", "../x").has_value());
    EXPECT_TRUE(resolve_contained_path(dir.root() / "p", "./skills").has_value());
}

// 场景:插件名是 btw(会被 Web 的内置命令路由劫持)。
// 期望:直接拒绝;大小写混写的名字规整成小写连字符形式并给出警告。
TEST(PluginManifestParse, ReservedAndNormalizedNames) {
    PluginTempDir dir("names");
    dir.write("a/.claude-plugin/plugin.json", R"({"name":"btw"})");
    EXPECT_TRUE(load_plugin_manifest(dir.root() / "a").has_error());
    dir.write("b/.claude-plugin/plugin.json", R"({"name":"Understand_Anything"})");
    const auto result = load_plugin_manifest(dir.root() / "b");
    ASSERT_FALSE(result.has_error());
    EXPECT_EQ(result.manifest->name, "understand-anything");
    EXPECT_TRUE(has_diag(result.diagnostics, "NAME_NORMALIZED"));
}

// 场景:ACECode 说明文件里的特效:一个合法(由布尔选项控制)、一个页面不存在、
// 一个 option 指向非布尔选项;同样的 effects 写在 Claude 说明文件里。
// 期望:只保留合法的那个;非布尔 option 被清空并报错;Claude 说明文件里的 effects 不生效。
TEST(PluginManifestParse, EffectsAreAceCodeOnlyAndValidated) {
    PluginTempDir dir("effects");
    dir.write("p/effects/show.html", "<html></html>");
    dir.write("p/.acecode-plugin/plugin.json", R"({
      "name": "p",
      "userConfig": {
        "on": {"type": "boolean", "title": "On", "description": "d"},
        "label": {"type": "string", "title": "Label", "description": "d"}
      },
      "effects": [
        {"name": "show", "page": "./effects/show.html", "on": "Stop", "durationMs": 99999, "option": "on"},
        {"name": "missing", "page": "./effects/none.html"},
        {"name": "bad-option", "page": "./effects/show.html", "option": "label"}
      ]
    })");
    const auto result = load_plugin_manifest(dir.root() / "p");
    ASSERT_TRUE(result.manifest.has_value());
    const auto& effects = result.manifest->effects;
    ASSERT_EQ(effects.size(), 2u);
    EXPECT_EQ(effects[0].name, "show");
    EXPECT_EQ(effects[0].duration_ms, 15000);
    EXPECT_EQ(effects[0].option, "on");
    EXPECT_TRUE(effects[1].option.empty());
    EXPECT_TRUE(has_diag(result.diagnostics, "EFFECT_PAGE"));
    EXPECT_TRUE(has_diag(result.diagnostics, "EFFECT_OPTION"));

    dir.write("q/effects/show.html", "<html></html>");
    dir.write("q/.claude-plugin/plugin.json",
              R"({"name":"q","effects":[{"name":"show","page":"./effects/show.html"}]})");
    const auto claude = load_plugin_manifest(dir.root() / "q");
    ASSERT_FALSE(claude.has_error());
    EXPECT_TRUE(claude.manifest->effects.empty());
}

// 场景:按 Claude 约定放置的组件:skills/ 下一层与「分类/技能」两层、commands/ 带子目录、
// hooks/hooks.json 与说明文件内联钩子、.mcp.json 用 mcpServers 包一层。
// 期望:技能名取 frontmatter;命令名用冒号连接子目录;两处钩子按事件合并;MCP 翻译成 ACECode 写法。
TEST(PluginComponents, DiscoversClaudeLayout) {
    PluginTempDir dir("components");
    const auto root = dir.root() / "p";
    dir.write("p/.claude-plugin/plugin.json", R"({
      "name": "p",
      "hooks": {"Stop": [{"hooks": [{"type": "command", "command": "echo inline"}]}]}
    })");
    dir.write("p/skills/review/SKILL.md", "---\nname: review-it\ndescription: d\n---\nbody\n");
    dir.write("p/skills/group/nested/SKILL.md", "---\nname: nested\ndescription: d\n---\nbody\n");
    dir.write("p/commands/top.md", "---\ndescription: Top\nargument-hint: <x>\n---\nDo $ARGUMENTS\n");
    dir.write("p/commands/git/commit.md", "Commit\n");
    dir.write("p/hooks/hooks.json",
              R"({"hooks":{"Stop":[{"hooks":[{"type":"command","command":"echo file"}]}],"PreToolUse":[]}})");
    dir.write("p/.mcp.json", R"({"mcpServers":{"db":{"command":"node","args":["${CLAUDE_PLUGIN_ROOT}/s.js",3]}}})");
    const auto manifest = load_plugin_manifest(root);
    ASSERT_FALSE(manifest.has_error());
    const auto components = discover_plugin_components(root, *manifest.manifest);

    ASSERT_EQ(components.skills.size(), 2u);
    EXPECT_EQ(components.skills[0].name, "nested");
    EXPECT_EQ(components.skills[1].name, "review-it");

    ASSERT_EQ(components.commands.size(), 2u);
    EXPECT_EQ(components.commands[0].name, "git:commit");
    EXPECT_EQ(components.commands[1].name, "top");
    EXPECT_EQ(components.commands[1].description, "Top");
    EXPECT_EQ(components.commands[1].argument_hint, "<x>");

    ASSERT_TRUE(components.hooks.is_object());
    EXPECT_EQ(components.hooks["hooks"]["Stop"].size(), 2u);

    ASSERT_TRUE(components.mcp_servers.contains("db"));
    const json& db = components.mcp_servers["db"];
    EXPECT_EQ(db["transport"], "stdio");
    EXPECT_EQ(db["args"], json::array({"${CLAUDE_PLUGIN_ROOT}/s.js", "3"}));
}

// 场景:Claude 插件常见的 MCP 写法:服务器名直接放在顶层、http 类型带路径和 headers、
// sse 类型、一个不支持的 transport、一个缺 command 的 stdio。
// 期望:http/sse 的 url 拆成 base + sse_endpoint;不支持与缺字段的跳过并给出诊断。
TEST(PluginComponents, TranslatesClaudeMcpServers) {
    std::vector<ManifestDiagnostic> diags;
    const json http = translate_mcp_server(
        "gh", json{{"type", "http"}, {"url", "https://api.example.com/mcp/v1?x=1"},
                   {"headers", {{"Authorization", "Bearer t"}}}}, diags);
    EXPECT_EQ(http["transport"], "http");
    EXPECT_EQ(http["url"], "https://api.example.com");
    EXPECT_EQ(http["sse_endpoint"], "/mcp/v1?x=1");
    EXPECT_EQ(http["headers"]["Authorization"], "Bearer t");

    const json sse = translate_mcp_server("s", json{{"type", "sse"}, {"url", "http://localhost:3000"}}, diags);
    EXPECT_EQ(sse["transport"], "sse");
    EXPECT_FALSE(sse.contains("sse_endpoint"));

    EXPECT_TRUE(translate_mcp_server("w", json{{"type", "ws"}, {"url", "ws://x"}}, diags).is_null());
    EXPECT_TRUE(translate_mcp_server("n", json{{"args", json::array()}}, diags).is_null());
    EXPECT_TRUE(has_diag(diags, "MCP_TRANSPORT"));
    EXPECT_TRUE(has_diag(diags, "MCP_NO_COMMAND"));
}

// 场景:Codex 插件的说明文件写了 "skills": "./skills/",和默认目录是同一个(本机 game-studio 实例)。
// 回归:改动前同一批技能被扫两次,每个技能都报一条 SKILL_DUPLICATE。
// 期望:只扫一次,技能各出现一次,没有重复警告。
TEST(PluginComponents, ManifestPathSameAsDefaultIsScannedOnce) {
    PluginTempDir dir("same-path");
    dir.write("gs/.codex-plugin/plugin.json", R"({"name":"gs","skills":"./skills/"})");
    dir.write("gs/skills/one/SKILL.md", "---\nname: one\ndescription: d\n---\nbody\n");
    const auto manifest = load_plugin_manifest(dir.root() / "gs");
    ASSERT_FALSE(manifest.has_error());
    const auto components = discover_plugin_components(dir.root() / "gs", *manifest.manifest);
    EXPECT_EQ(components.skills.size(), 1u);
    EXPECT_FALSE(has_diag(components.diagnostics, "SKILL_DUPLICATE"));
}
