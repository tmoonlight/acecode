// 插件工作区级启用(全局 < 项目 .acecode/settings.json < 本机 .acecode/settings.local.json)的单元测试。

#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_settings.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <fstream>
#include <sstream>

using namespace acecode::plugins;
using acecode_test::PluginTempDir;
using nlohmann::json;

namespace {

// 写一个带 MCP 服务器的插件并登记进安装记录,enabled 是全局层的开关。
void install_plugin(const PluginTempDir& dir, const std::string& name, bool enabled) {
    dir.write("src/" + name + "/.claude-plugin/plugin.json", json{{"name", name}}.dump());
    dir.write("src/" + name + "/.mcp.json", R"({"db":{"command":"node","args":["s.js"]}})");
    InstalledPlugin record;
    record.name = name;
    record.install_path = acecode::path_to_utf8(dir.root() / "src" / name);
    record.enabled = enabled;
    ASSERT_TRUE(put_installed_plugin(dir.data_dir(), record));
}

// 建一个带 .git 的工作区目录,让项目根就停在这里(不往上找到开发机的其它仓库)。
std::string make_workspace(const PluginTempDir& dir, const std::string& name) {
    const auto root = dir.root() / name;
    std::filesystem::create_directories(root / ".git");
    std::filesystem::create_directories(root / "sub" / "deeper");
    return acecode::path_to_utf8(root);
}

std::string read_text(const std::string& path) {
    std::ifstream in(acecode::path_from_utf8(path), std::ios::binary);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

std::vector<std::string> plugin_names(const PluginCatalog& catalog) {
    std::vector<std::string> names;
    for (const auto& plugin : catalog.plugins) names.push_back(plugin.name);
    return names;
}

} // namespace

TEST(PluginSettings, FingerprintDistinguishesSubsecondChangesAtTheSameSize) {
    PluginTempDir dir("settings-timestamp");
    const auto workspace = make_workspace(dir, "ws");
    dir.write("ws/.acecode/settings.json", "{}");
    const auto path = dir.root() / "ws/.acecode/settings.json";
    const auto second = std::chrono::time_point_cast<std::chrono::seconds>(
        std::filesystem::last_write_time(path));

    std::filesystem::last_write_time(path, second + std::chrono::milliseconds(100));
    const auto first = read_workspace_plugin_settings(workspace, dir.data_dir()).fingerprint;
    ASSERT_FALSE(first.empty());
    EXPECT_EQ(first, read_workspace_plugin_settings(workspace, dir.data_dir()).fingerprint);
    std::filesystem::last_write_time(path, second + std::chrono::milliseconds(200));
    EXPECT_NE(first, read_workspace_plugin_settings(workspace, dir.data_dir()).fingerprint);
}

// 场景:全局启用 alpha;项目文件把它关掉,本机文件又把它打开;项目文件用 Claude 的
// "beta@market" 写法打开 beta;值不是布尔的键。
// 期望:本机层胜过项目层,项目层胜过全局层;"名字@市场" 按插件名生效;非布尔值被忽略;
// 从子目录读取时找到同一个项目根。
TEST(PluginSettings, LocalOverridesProjectOverridesUser) {
    PluginTempDir dir("settings-layers");
    const auto ws = make_workspace(dir, "ws");
    dir.write("ws/.acecode/settings.json",
              R"({"enabledPlugins":{"alpha":false,"beta@market":true,"gamma":"yes"},"other":1})");
    dir.write("ws/.acecode/settings.local.json", R"({"enabledPlugins":{"alpha":true}})");

    const auto settings = read_workspace_plugin_settings(ws + "/sub/deeper", dir.data_dir());
    ASSERT_FALSE(settings.project_root.empty());
    EXPECT_EQ(std::filesystem::path(acecode::path_from_utf8(settings.project_root)).filename(), "ws");
    EXPECT_EQ(settings.project.count("gamma"), 0u);

    const auto alpha = effective_plugin_enabled(true, settings, "alpha");
    EXPECT_TRUE(alpha.enabled);
    EXPECT_EQ(alpha.source, PluginScope::Local);
    const auto beta = effective_plugin_enabled(false, settings, "beta");
    EXPECT_TRUE(beta.enabled);
    EXPECT_EQ(beta.source, PluginScope::Project);
    const auto delta = effective_plugin_enabled(false, settings, "delta");
    EXPECT_FALSE(delta.enabled);
    EXPECT_EQ(delta.source, PluginScope::User);
}

// 场景:往本机层写 alpha=false,文件里原来有别的设置和 Claude 写法的 "alpha@market" 键;
// 之后 reset(写 nullopt)。
// 期望:只动 enabledPlugins 里这一个插件,别的键原样保留;旧的 "alpha@market" 被换成规范键;
// reset 后键被删掉、回到跟随上一级;项目文件不受影响。
TEST(PluginSettings, WriteKeepsOtherContentAndResetRemovesKey) {
    PluginTempDir dir("settings-write");
    const auto ws = make_workspace(dir, "ws");
    dir.write("ws/.acecode/settings.local.json",
              R"({"theme":"dark","enabledPlugins":{"alpha@market":true,"beta":true}})");
    std::string error;
    ASSERT_TRUE(write_workspace_plugin_setting(ws, dir.data_dir(), PluginScope::Local, "alpha", false, &error))
        << error;
    const auto local_path = ws + "/.acecode/settings.local.json";
    json written = json::parse(read_text(local_path));
    EXPECT_EQ(written["theme"], "dark");
    EXPECT_EQ(written["enabledPlugins"]["alpha"], false);
    EXPECT_TRUE(written["enabledPlugins"]["beta"].get<bool>());
    EXPECT_FALSE(written["enabledPlugins"].contains("alpha@market"));
    EXPECT_FALSE(std::filesystem::exists(acecode::path_from_utf8(ws + "/.acecode/settings.json")));

    ASSERT_TRUE(write_workspace_plugin_setting(ws, dir.data_dir(), PluginScope::Local, "alpha", std::nullopt, &error));
    written = json::parse(read_text(local_path));
    EXPECT_FALSE(written["enabledPlugins"].contains("alpha"));
    const auto settings = read_workspace_plugin_settings(ws, dir.data_dir());
    EXPECT_EQ(effective_plugin_enabled(true, settings, "alpha").source, PluginScope::User);
}

// 场景:项目设置文件被人手改坏(不是合法 JSON);另外尝试往全局层写、用非法插件名写。
// 期望:写入被拒绝并给出原因,坏文件原样保留不被覆盖;读取时坏文件当作没有设置。
TEST(PluginSettings, RefusesToOverwriteInvalidFilesAndBadArguments) {
    PluginTempDir dir("settings-invalid");
    const auto ws = make_workspace(dir, "ws");
    dir.write("ws/.acecode/settings.json", "{ not json");
    std::string error;
    EXPECT_FALSE(write_workspace_plugin_setting(ws, dir.data_dir(), PluginScope::Project, "alpha", true, &error));
    EXPECT_NE(error.find("settings.json"), std::string::npos);
    EXPECT_EQ(read_text(ws + "/.acecode/settings.json"), "{ not json");
    EXPECT_TRUE(read_workspace_plugin_settings(ws, dir.data_dir()).project.empty());

    EXPECT_FALSE(write_workspace_plugin_setting(ws, dir.data_dir(), PluginScope::User, "alpha", true, &error));
    EXPECT_FALSE(write_workspace_plugin_setting(ws, dir.data_dir(), PluginScope::Local, "../x", true, &error));
}

// 场景:当前目录就是用户目录,它下面的 .acecode 正好是 ACECode 数据目录。
// 期望:不当作工作区——不读这里的 settings.json,也拒绝往数据目录里写工作区设置。
// 回归:否则在用户目录里开会话时,工作区设置会和数据目录里的文件混在一起。
TEST(PluginSettings, DataDirectoryIsNotAWorkspace) {
    PluginTempDir dir("settings-home");
    std::filesystem::create_directories(dir.root() / "home" / ".git");
    const auto home = acecode::path_to_utf8(dir.root() / "home");
    const auto data_dir = home + "/.acecode";
    dir.write("home/.acecode/settings.json", R"({"enabledPlugins":{"alpha":false}})");
    const auto settings = read_workspace_plugin_settings(home, data_dir);
    EXPECT_TRUE(settings.project_root.empty());
    EXPECT_TRUE(settings.project.empty());
    std::string error;
    EXPECT_FALSE(write_workspace_plugin_setting(home, data_dir, PluginScope::Local, "alpha", true, &error));
    EXPECT_FALSE(std::filesystem::exists(dir.root() / "home" / ".acecode" / "settings.local.json"));
}

// 场景:全局启用 alpha、停用 beta;工作区 A 的本机文件停用 alpha,项目文件启用 beta;
// 工作区 B 没有设置。进程快照按 daemon 方式开启(default_cwd 为空)。
// 期望:不带目录读取只看全局层(alpha);A 里是 beta 且标明由项目层启用;B 里跟全局一样;
// 经写入接口改了 A 的设置后不用手动失效,下次读取就反映出来(写入会让快照失效)。
TEST(PluginSettings, ProcessCatalogLayersPerWorkspace) {
    PluginTempDir dir("settings-catalog");
    install_plugin(dir, "alpha", true);
    install_plugin(dir, "beta", false);
    const auto ws_a = make_workspace(dir, "a");
    const auto ws_b = make_workspace(dir, "b");
    dir.write("a/.acecode/settings.local.json", R"({"enabledPlugins":{"alpha":false}})");
    dir.write("a/.acecode/settings.json", R"({"enabledPlugins":{"beta":true}})");
    ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});

    auto global = process_plugin_catalog();
    ASSERT_NE(global, nullptr);
    EXPECT_EQ(plugin_names(*global), std::vector<std::string>{"alpha"});
    EXPECT_TRUE(global->project_root.empty());

    auto a = process_plugin_catalog(ws_a + "/sub");
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(plugin_names(*a), std::vector<std::string>{"beta"});
    ASSERT_NE(a->find("beta"), nullptr);
    EXPECT_EQ(a->find("beta")->enabled_source, PluginScope::Project);

    auto b = process_plugin_catalog(ws_b);
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(plugin_names(*b), std::vector<std::string>{"alpha"});

    std::string error;
    ASSERT_TRUE(write_workspace_plugin_setting(ws_a, dir.data_dir(), PluginScope::Local, "alpha", std::nullopt, &error));
    a = process_plugin_catalog(ws_a);
    EXPECT_EQ(plugin_names(*a), (std::vector<std::string>{"alpha", "beta"}));
}

// 场景:同上的分层,算各工作区相对全局层的 MCP 差异。
// 期望:A 新增 beta 的服务器(带「插件名:」前缀)、去掉 alpha 的服务器;B 与空目录都没有差异。
TEST(PluginSettings, WorkspaceMcpDeltaAgainstGlobalLayer) {
    PluginTempDir dir("settings-mcp");
    install_plugin(dir, "alpha", true);
    install_plugin(dir, "beta", false);
    const auto ws_a = make_workspace(dir, "a");
    const auto ws_b = make_workspace(dir, "b");
    dir.write("a/.acecode/settings.local.json", R"({"enabledPlugins":{"alpha":false,"beta":true}})");
    ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});

    const auto a = workspace_plugin_mcp_delta(ws_a);
    EXPECT_TRUE(a.added.contains("beta:db"));
    EXPECT_EQ(a.added.size(), 1u);
    EXPECT_EQ(a.removed, std::set<std::string>{"alpha:db"});

    const auto b = workspace_plugin_mcp_delta(ws_b);
    EXPECT_TRUE(b.added.empty());
    EXPECT_TRUE(b.removed.empty());
    EXPECT_TRUE(workspace_plugin_mcp_delta("").added.empty());
}

// 场景:TUI / headless 方式开启快照(default_cwd 填当前工作区),工作区本机层停用 alpha。
// 期望:不带目录的读取按 default_cwd 分层,alpha 不在;快照关闭后恢复为空指针。
TEST(PluginSettings, DefaultCwdAppliesWorkspaceLayerToPlainReads) {
    PluginTempDir dir("settings-default-cwd");
    install_plugin(dir, "alpha", true);
    const auto ws = make_workspace(dir, "ws");
    dir.write("ws/.acecode/settings.local.json", R"({"enabledPlugins":{"alpha":false}})");
    {
        ProcessPluginCatalogOptions options{dir.data_dir(), {}, std::nullopt};
        options.default_cwd = ws;
        ScopedProcessPluginCatalog scope(options);
        auto catalog = process_plugin_catalog();
        ASSERT_NE(catalog, nullptr);
        EXPECT_TRUE(catalog->plugins.empty());
    }
    EXPECT_EQ(process_plugin_catalog(), nullptr);
}
