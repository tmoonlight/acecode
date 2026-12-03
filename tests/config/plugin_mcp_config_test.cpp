// 插件提供的 MCP 服务器在运行时合并进服务器表的测试。

#include "config/mcp_config.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

using namespace acecode;
using acecode_test::PluginTempDir;

namespace {

void install_mcp_plugin(const PluginTempDir& dir) {
    dir.write("p/.claude-plugin/plugin.json", R"({"name":"mcpy"})");
    dir.write("p/.mcp.json", R"({"mcpServers":{
      "db":{"command":"node","args":["${CLAUDE_PLUGIN_ROOT}/server.js"]},
      "web":{"type":"http","url":"https://example.com/mcp"}
    }})");
    plugins::InstalledPlugin record;
    record.name = "mcpy";
    record.install_path = path_to_utf8(dir.root() / "p");
    ASSERT_TRUE(plugins::put_installed_plugin(dir.data_dir(), record));
}

} // namespace

// 场景:进程快照开启,插件带一个 stdio 与一个 http 服务器;用户自己的配置里已有同名服务器。
// 期望:插件服务器以「插件名:服务器名」合并进来,路径变量已替换;用户的同名配置优先;
// 快照关闭时表里没有插件服务器(不写回 config.json 的那份配置)。
TEST(PluginMcpConfig, HostConfigMergesPluginServersAtRuntime) {
    PluginTempDir dir("mcp");
    install_mcp_plugin(dir);
    McpServerMap configured;
    McpServerConfig mine;
    mine.command = "my-own";
    configured["mcpy:web"] = mine;
    EXPECT_EQ(host_mcp_config(configured).count("mcpy:db"), 0u);

    plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});
    const auto merged = host_mcp_config(configured);
    ASSERT_EQ(merged.count("mcpy:db"), 1u);
    const auto& db = merged.at("mcpy:db");
    EXPECT_EQ(db.transport, McpTransport::Stdio);
    ASSERT_EQ(db.args.size(), 1u);
    EXPECT_EQ(db.args[0], path_to_utf8_generic(dir.root() / "p") + "/server.js");
    EXPECT_EQ(merged.at("mcpy:web").command, "my-own");
    EXPECT_EQ(configured.count("mcpy:db"), 0u);
}

// 场景:headless 没写 --enable-mcp(放行集为空),或只点名了其中一个插件服务器。
// 期望:空放行集时不接入任何插件服务器;点名时只接入点名的那个。
TEST(PluginMcpConfig, HeadlessAllowListLimitsPluginServers) {
    PluginTempDir dir("mcp-allow");
    install_mcp_plugin(dir);
    {
        plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::set<std::string>{}});
        EXPECT_EQ(host_mcp_config({}).size(), 0u);
    }
    {
        plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::set<std::string>{"mcpy:web"}});
        const auto merged = host_mcp_config({});
        EXPECT_EQ(merged.size(), 1u);
        ASSERT_EQ(merged.count("mcpy:web"), 1u);
        EXPECT_EQ(merged.at("mcpy:web").transport, McpTransport::Http);
        EXPECT_EQ(merged.at("mcpy:web").url, "https://example.com");
    }
}
