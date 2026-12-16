// 插件选项的统一写入口、敏感选项(凭据库)与设置页按钮的单元测试
// (openspec add-plugin-settings-actions)。凭据库一律换成内存实现,不碰真实的 Windows 凭据管理器。

#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_options.hpp"
#include "plugins/plugin_report.hpp"
#include "plugins/plugin_secret_store.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <sstream>

using namespace acecode::plugins;
using acecode_test::PluginTempDir;
using nlohmann::json;

namespace {

constexpr const char* kSecret = "MARKER-sk-7f3a9c";  // 特征字符串:测试结束时在落盘文件里搜它

// 写一个 .acecode-plugin 插件:普通选项 region、敏感选项 token、四种设置页按钮,登记为已启用。
std::filesystem::path write_plugin(const PluginTempDir& dir, const std::string& name, json user_config = nullptr) {
    const std::string base = "src/" + name + "/";
    if (user_config.is_null()) {
        user_config = {
            {"region", {{"type", "string"}, {"title", "Region"}, {"default", "cn"}}},
            {"token", {{"type", "string"}, {"title", "Token"}, {"sensitive", true}}},
        };
    }
    dir.write(base + ".acecode-plugin/plugin.json", json{
        {"name", name},
        {"version", "1.0.0"},
        {"userConfig", user_config},
        {"settingsActions", json::array({
            {{"id", "console"}, {"title", "Console"}, {"kind", "url"}, {"url", "https://example.com/console"}},
            {{"id", "relogin"}, {"title", "Sign in"}, {"kind", "connector"}, {"action", "login"}},
            {{"id", "probe"}, {"title", "Test"}, {"kind", "command"}, {"command", "bin/tool"},
             {"commandWindows", "bin/tool.cmd"}, {"args", {"probe", "${CLAUDE_PLUGIN_ROOT}"}}},
            {{"id", "setup"}, {"title", "Setup"}, {"kind", "page"}, {"page", "ui/setup.html"}},
        })},
    }.dump());
    dir.write(base + "bin/tool", "#!/bin/sh\n");
    dir.write(base + "bin/tool.cmd", "@echo off\n");
    dir.write(base + "ui/setup.html", "<p>setup</p>");
    dir.write(base + "skills/use/SKILL.md", "---\nname: use\ndescription: d\n---\nRegion ${user_config.region} key ${user_config.token}\n");
    dir.write(base + ".mcp.json", R"({"db":{"command":"node","args":["--key=${user_config.token}"],"env":{"TOKEN":"${user_config.token}","REGION":"${user_config.region}"}}})");
    const auto root = dir.root() / "src" / name;
    InstalledPlugin record;
    record.name = name;
    record.version = "1.0.0";
    record.install_path = acecode::path_to_utf8(root);
    record.source_type = "local";
    EXPECT_TRUE(put_installed_plugin(dir.data_dir(), record));
    return root;
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

const json* find_option(const json& report, const std::string& key) {
    for (const auto& option : report["options"]) {
        if (option.value("key", std::string{}) == key) return &option;
    }
    return nullptr;
}

} // namespace

// 场景:设置页给敏感选项 token 填了密钥,同时改了普通选项 region。
// 期望:密钥进凭据库,安装记录里只有键名 secrets:["token"],没有值;revision 从 0 变成 1,
// changed 列出两个键;报告里 token 的 value 是 null、hasValue 为真。
// 回归:以前敏感选项一律不保存,接入方只好把密钥写成普通字符串,明文留在 installed.json。
TEST(PluginOptions, SensitiveValueGoesToCredentialStoreNotRegistry) {
    ScopedPluginSecretBackend secrets;
    PluginTempDir dir("options-secret");
    write_plugin(dir, "demo");
    const auto written = write_plugin_options(dir.data_dir(), "demo", json{{"token", kSecret}, {"region", "us"}});
    ASSERT_TRUE(written.ok) << written.error;
    EXPECT_EQ(written.revision, 1);
    EXPECT_EQ(written.changed, (std::vector<std::string>{"region", "token"}));

    const auto registry = read_file(acecode::path_from_utf8(plugin_registry_path(dir.data_dir())));
    EXPECT_EQ(registry.find(kSecret), std::string::npos);
    const auto record = find_installed_plugin(dir.data_dir(), "demo");
    ASSERT_TRUE(record);
    EXPECT_EQ(record->secret_keys, (std::vector<std::string>{"token"}));
    EXPECT_FALSE(record->options.contains("token"));

    const auto store_id = plugin_secret_store_id(dir.data_dir(), false);
    ASSERT_FALSE(store_id.empty());
    EXPECT_EQ(*secrets.backend().read(dir.data_dir(), plugin_secret_key(store_id, "demo", "token")), kSecret);

    const auto plugin = load_plugin_at(dir.data_dir(), acecode::path_from_utf8(record->install_path), &*record);
    ASSERT_TRUE(plugin);
    const auto report = build_plugin_report(*plugin);
    const auto* token = find_option(report, "token");
    ASSERT_NE(token, nullptr);
    EXPECT_TRUE((*token)["value"].is_null());
    EXPECT_TRUE(token->value("hasValue", false));
    EXPECT_EQ(report.dump().find(kSecret), std::string::npos);
    EXPECT_EQ(format_plugin_report_text(report).find(kSecret), std::string::npos);
}

// 场景:连接程序启动时把已经是这个值的选项再交还一遍(登录后回填同一个账号名、同一个密钥)。
// 期望:什么都不做:不写记录、revision 不变、changed 为空。
// 回归:值没变也算变化的话,回填 → 重启连接程序 → 再回填,会一直循环。
TEST(PluginOptions, UnchangedValuesAreNoOps) {
    ScopedPluginSecretBackend secrets;
    PluginTempDir dir("options-noop");
    write_plugin(dir, "demo");
    ASSERT_TRUE(write_plugin_options(dir.data_dir(), "demo", json{{"token", kSecret}, {"region", "us"}}).ok);
    const auto again = write_plugin_options(dir.data_dir(), "demo", json{{"token", kSecret}, {"region", "us"}});
    ASSERT_TRUE(again.ok);
    EXPECT_TRUE(again.changed.empty());
    EXPECT_EQ(again.revision, 1);
    // 等于默认值、但记录里没存过的普通选项:同样不算变化。
    PluginTempDir other("options-default");
    write_plugin(other, "demo");
    const auto defaulted = write_plugin_options(other.data_dir(), "demo", json{{"region", "cn"}});
    ASSERT_TRUE(defaulted.ok);
    EXPECT_TRUE(defaulted.changed.empty());
    EXPECT_EQ(find_installed_plugin(other.data_dir(), "demo")->options_revision, 0);
}

// 场景:用户在设置页清除已保存的密钥(提交 null);另一次提交未声明的键。
// 期望:清除:凭据库里的条目删掉,secrets 不再列出 token,revision 前进;未声明的键整次拒收(400)。
TEST(PluginOptions, ClearingSecretAndRejectingUnknownKeys) {
    ScopedPluginSecretBackend secrets;
    PluginTempDir dir("options-clear");
    write_plugin(dir, "demo");
    ASSERT_TRUE(write_plugin_options(dir.data_dir(), "demo", json{{"token", kSecret}}).ok);
    const auto cleared = write_plugin_options(dir.data_dir(), "demo", json{{"token", nullptr}});
    ASSERT_TRUE(cleared.ok);
    EXPECT_EQ(cleared.changed, (std::vector<std::string>{"token"}));
    EXPECT_EQ(cleared.revision, 2);
    EXPECT_TRUE(find_installed_plugin(dir.data_dir(), "demo")->secret_keys.empty());
    const auto store_id = plugin_secret_store_id(dir.data_dir(), false);
    EXPECT_EQ(*secrets.backend().read(dir.data_dir(), plugin_secret_key(store_id, "demo", "token")), "");

    const auto unknown = write_plugin_options(dir.data_dir(), "demo", json{{"nope", "x"}});
    EXPECT_FALSE(unknown.ok);
    EXPECT_EQ(unknown.status, 400);
    const auto missing = write_plugin_options(dir.data_dir(), "ghost", json{{"region", "x"}});
    EXPECT_EQ(missing.status, 404);
}

// 场景:插件快照(钩子、MCP、消息通道都从这里取)里的敏感值去向;插件的 MCP 服务器在参数和 env
// 里都引用了敏感选项。
// 期望:子进程环境变量带真实值;技能正文、钩子命令里的 ${user_config.token} 不替换(正文会进模型
// 上下文,命令行会出现在进程列表里);MCP 只有 env / headers 替换成真实值,命令参数保持占位符
// (MCP 连接日志会写出完整命令行);普通选项各处照常替换。
TEST(PluginOptions, SecretsReachProcessesButNeverSkillText) {
    ScopedPluginSecretBackend secrets;
    PluginTempDir dir("options-flow");
    write_plugin(dir, "demo");
    ASSERT_TRUE(write_plugin_options(dir.data_dir(), "demo", json{{"token", kSecret}}).ok);
    const auto catalog = load_plugin_catalog(dir.data_dir());
    const auto* plugin = catalog.find("demo");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->options.contains("token"));
    EXPECT_EQ(plugin->secret_options.value("token", std::string{}), kSecret);

    const auto env = plugin_hook_environment(*plugin);
    EXPECT_EQ(env.at("ACECODE_PLUGIN_OPTION_TOKEN"), kSecret);
    EXPECT_EQ(env.at("CLAUDE_PLUGIN_OPTION_TOKEN"), kSecret);

    const std::string text = "${user_config.region}/${user_config.token}";
    EXPECT_EQ(substitute_plugin_variables(text, *plugin), "cn/${user_config.token}");
    EXPECT_EQ(substitute_plugin_variables(text, *plugin, {}, true), std::string("cn/") + kSecret);

    const auto mcp = plugin_runtime_mcp_servers(*plugin);
    ASSERT_TRUE(mcp.contains("demo:db"));
    const auto& server = mcp["demo:db"];
    EXPECT_EQ(server["env"]["TOKEN"], kSecret);
    EXPECT_EQ(server["env"]["REGION"], "cn");
    EXPECT_EQ(server["args"][0], "--key=${user_config.token}");
    EXPECT_EQ(build_plugin_report(*plugin).dump().find(kSecret), std::string::npos);
}

// 场景:旧版本的插件把密钥声明成普通字符串,用户填过(明文在安装记录里);新版本改成 sensitive。
// 期望:安装 / 升级时把明文搬进凭据库、从记录里删掉,secrets 登记 token;凭据库里已有值时不拿旧明文覆盖。
TEST(PluginOptions, MigratesPlaintextIntoCredentialStore) {
    ScopedPluginSecretBackend secrets;
    PluginTempDir dir("options-migrate");
    const auto root = write_plugin(dir, "demo");
    ASSERT_TRUE(update_installed_plugin(dir.data_dir(), "demo", [](InstalledPlugin& record) {
        record.options["token"] = kSecret;
        return true;
    }));
    const auto manifest = load_plugin_manifest(root);
    ASSERT_TRUE(manifest.manifest);
    const auto moved = migrate_plaintext_plugin_secrets(dir.data_dir(), "demo", *manifest.manifest);
    EXPECT_EQ(moved, (std::vector<std::string>{"token"}));
    const auto registry = read_file(acecode::path_from_utf8(plugin_registry_path(dir.data_dir())));
    EXPECT_EQ(registry.find(kSecret), std::string::npos);
    const auto record = find_installed_plugin(dir.data_dir(), "demo");
    EXPECT_EQ(record->secret_keys, (std::vector<std::string>{"token"}));
    const auto catalog = load_plugin_catalog(dir.data_dir());
    EXPECT_EQ(catalog.find("demo")->secret_options.value("token", std::string{}), kSecret);

    // 卸载:凭据条目跟着删。
    erase_plugin_secrets(dir.data_dir(), *record);
    const auto store_id = plugin_secret_store_id(dir.data_dir(), false);
    EXPECT_EQ(*secrets.backend().read(dir.data_dir(), plugin_secret_key(store_id, "demo", "token")), "");
}

// 场景:说明文件声明了四种设置页按钮(url / connector / command / page)。
// 期望:全部解析;报告的 actions 带种类、命令行与是否已确认;command 的定义指纹随参数变化。
TEST(PluginSettingsActions, ParsesAllKindsAndReportsTrust) {
    ScopedPluginSecretBackend secrets;
    PluginTempDir dir("actions-parse");
    const auto root = write_plugin(dir, "demo");
    const auto loaded = load_plugin_manifest(root);
    ASSERT_TRUE(loaded.manifest);
    const auto& actions = loaded.manifest->settings_actions;
    ASSERT_EQ(actions.size(), 4u);
    EXPECT_EQ(actions[0].kind, "url");
    EXPECT_EQ(actions[1].action, "login");
    EXPECT_EQ(actions[2].command_windows, "bin/tool.cmd");
    EXPECT_EQ(actions[2].timeout_ms, 60000);
    EXPECT_EQ(actions[3].page, "ui/setup.html");
    EXPECT_TRUE(loaded.manifest->settings_action_problems.empty());

    auto changed = actions[2];
    changed.args.push_back("--more");
    EXPECT_NE(settings_action_fingerprint(changed), settings_action_fingerprint(actions[2]));

    ASSERT_TRUE(update_installed_plugin(dir.data_dir(), "demo", [&actions](InstalledPlugin& record) {
        record.trusted_actions["probe"] = settings_action_fingerprint(actions[2]);
        return true;
    }));
    const auto record = find_installed_plugin(dir.data_dir(), "demo");
    const auto plugin = load_plugin_at(dir.data_dir(), root, &*record);
    const auto report = build_plugin_report(*plugin);
    ASSERT_EQ(report["actions"].size(), 4u);
    EXPECT_EQ(report["actions"][2]["trusted"], true);
    EXPECT_NE(report["actions"][2]["command"].get<std::string>().find("bin/tool.cmd"), std::string::npos);
}

// 场景:按钮写错:未知 kind、command 指到插件外、url 不是网址、id 重复、connector 的 action 用了
// 传输层保留的 configure;另一个插件把按钮写在 .claude-plugin/plugin.json 里。
// 期望:写错的整条跳过,原因进兼容性报告的「需要作者修改」(不静默降级成别的控件);
// 写在 Claude 说明文件里的 settingsActions 不生效(ACECode 专有字段)。
TEST(PluginSettingsActions, InvalidActionsAreReportedNotDegraded) {
    PluginTempDir dir("actions-invalid");
    dir.write("bad/.acecode-plugin/plugin.json", json{
        {"name", "bad"},
        {"settingsActions", json::array({
            {{"id", "a"}, {"title", "A"}, {"kind", "action"}},
            {{"id", "b"}, {"title", "B"}, {"kind", "command"}, {"command", "../outside"}},
            {{"id", "c"}, {"title", "C"}, {"kind", "url"}, {"url", "file:///etc/passwd"}},
            {{"id", "d"}, {"title", "D"}, {"kind", "url"}, {"url", "https://ok.example"}},
            {{"id", "d"}, {"title", "D2"}, {"kind", "url"}, {"url", "https://ok.example"}},
            {{"id", "e"}, {"title", "E"}, {"kind", "connector"}, {"action", "configure"}},
        })},
    }.dump());
    const auto loaded = load_plugin_manifest(dir.root() / "bad");
    ASSERT_TRUE(loaded.manifest);
    ASSERT_EQ(loaded.manifest->settings_actions.size(), 1u);
    EXPECT_EQ(loaded.manifest->settings_actions[0].id, "d");
    EXPECT_EQ(loaded.manifest->settings_action_problems.size(), 5u);
    EXPECT_FALSE(loaded.has_error());

    const auto plugin = load_plugin_at(dir.data_dir(), dir.root() / "bad", nullptr);
    ASSERT_TRUE(plugin);
    const auto report = build_plugin_report(*plugin);
    int needs_fix = 0;
    for (const auto& item : report["compat"]["needs_fix"]) needs_fix += item.value("code", std::string{}) == "settings_action";
    EXPECT_EQ(needs_fix, 5);

    dir.write("claude/.claude-plugin/plugin.json", json{
        {"name", "claude"},
        {"settingsActions", json::array({{{"id", "x"}, {"title", "X"}, {"kind", "url"}, {"url", "https://x.example"}}})},
    }.dump());
    const auto claude = load_plugin_manifest(dir.root() / "claude");
    ASSERT_TRUE(claude.manifest);
    EXPECT_TRUE(claude.manifest->settings_actions.empty());
}
