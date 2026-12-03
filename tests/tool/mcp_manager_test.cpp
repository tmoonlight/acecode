#include <gtest/gtest.h>

#include "config/config.hpp"
#include "config/mcp_config.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_settings.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "tool/mcp_manager.hpp"
#include "tool/mcp_scope.hpp"
#include "tool/tool_executor.hpp"
#include "utils/abandonable_call.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;

std::vector<std::string> helper_args(std::initializer_list<std::string> args) {
    return std::vector<std::string>(args.begin(), args.end());
}

acecode::AppConfig config_with_stdio_server(const std::string& name,
                                            std::vector<std::string> args,
                                            const std::string& command =
                                                ACECODE_MCP_STDIO_TEST_SERVER_PATH) {
    acecode::AppConfig cfg;
    acecode::McpServerConfig server;
    server.transport = acecode::McpTransport::Stdio;
    server.command = command;
    server.args = std::move(args);
    cfg.mcp_servers[name] = std::move(server);
    return cfg;
}

struct ScopedTempDirectory {
    fs::path path;

    ScopedTempDirectory() {
        const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() /
               ("neutral mcp command test " + std::to_string(unique));
        fs::create_directories(path);
    }

    ~ScopedTempDirectory() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

bool has_state(const std::vector<acecode::McpServerInfo>& infos,
               acecode::McpServerState state) {
    return std::any_of(infos.begin(), infos.end(), [&](const auto& info) {
        return info.state == state;
    });
}

class ScopedCerrCapture {
public:
    ScopedCerrCapture()
        : old_(std::cerr.rdbuf(buffer_.rdbuf())) {}

    ~ScopedCerrCapture() {
        std::cerr.rdbuf(old_);
    }

    std::string str() const {
        return buffer_.str();
    }

private:
    std::ostringstream buffer_;
    std::streambuf* old_ = nullptr;
};

} // namespace

TEST(McpManagerAsync, ConnectAllOnlyRecordsConfiguration) {
    auto cfg = config_with_stdio_server("alpha", helper_args({"--tool", "echo"}));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;

    ASSERT_TRUE(manager.connect_all(cfg));

    EXPECT_EQ(manager.configured_server_count(), 1u);
    EXPECT_EQ(manager.connected_server_count(), 0u);
    EXPECT_EQ(manager.discovered_tool_count(), 0u);
    EXPECT_FALSE(manager.has_starting_servers());
    EXPECT_FALSE(tools.has_tool("mcp_alpha_echo"));
}

// 场景:插件 alpha 全局启用、beta 全局停用,两个都带 MCP 服务器;工作区 A 的本机设置停用 alpha、
// 启用 beta,工作区 B 没有设置。全局 MCP 配置里只有 alpha 的服务器(daemon 启动时这样合并)。
// 期望:A 的会话只看到 beta 的工具(按项目级服务器接入),看不到 alpha 的;B 的会话照旧只有 alpha。
TEST(McpManagerAsync, WorkspacePluginEnablementAddsAndRemovesServers) {
    acecode_test::PluginTempDir dir("mcp-workspace");
    for (const std::string name : {"alpha", "beta"}) {
        dir.write("src/" + name + "/.claude-plugin/plugin.json", nlohmann::json{{"name", name}}.dump());
        dir.write("src/" + name + "/.mcp.json",
                  nlohmann::json{{"db", {{"command", ACECODE_MCP_STDIO_TEST_SERVER_PATH},
                                         {"args", {"--tool", name}}}}}.dump());
        acecode::plugins::InstalledPlugin record;
        record.name = name;
        record.install_path = acecode::path_to_utf8(dir.root() / "src" / name);
        record.enabled = name == "alpha";
        ASSERT_TRUE(acecode::plugins::put_installed_plugin(dir.data_dir(), record));
    }
    fs::create_directories(dir.root() / "a" / ".git");
    fs::create_directories(dir.root() / "b" / ".git");
    const auto ws_a = acecode::path_to_utf8(dir.root() / "a");
    const auto ws_b = acecode::path_to_utf8(dir.root() / "b");
    dir.write("a/.acecode/settings.local.json", R"({"enabledPlugins":{"alpha":false,"beta":true}})");
    acecode::plugins::ScopedProcessPluginCatalog scope({dir.data_dir(), {}, std::nullopt});

    acecode::AppConfig global;
    global.mcp_servers = acecode::parse_mcp_config(acecode::plugins::process_plugin_mcp_servers());
    ASSERT_EQ(global.mcp_servers.count("alpha:db"), 1u);
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    manager.connect_all(global);
    manager.start_async(tools);
    const auto policy_a = acecode::mcp_scope_policy(&global, ws_a, std::nullopt, &manager, &tools);
    const auto policy_b = acecode::mcp_scope_policy(&global, ws_b, std::nullopt, &manager, &tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    const auto tools_a = tools.get_tool_definitions(&policy_a);
    const auto tools_b = tools.get_tool_definitions(&policy_b);
    ASSERT_EQ(tools_a.size(), 1u);
    ASSERT_EQ(tools_b.size(), 1u);
    EXPECT_NE(tools_a[0].name.find("beta"), std::string::npos);
    EXPECT_NE(tools_b[0].name.find("alpha"), std::string::npos);
    manager.shutdown();
}

TEST(McpManagerAsync, ProjectOverridesHaveIsolatedToolDiscoveryAndDispatch) {
    ScopedTempDirectory temp;
    const auto project_a = (temp.path / "project-a").string();
    const auto project_b = (temp.path / "project-b").string();
    fs::create_directories(fs::path(project_a) / ".git");
    fs::create_directories(fs::path(project_b) / ".git");
    auto global = config_with_stdio_server("shared", helper_args({"--tool", "global"}));
    auto a = config_with_stdio_server("shared", helper_args({"--tool", "alpha"}));
    auto b = config_with_stdio_server("shared", helper_args({"--tool", "beta"}));
    acecode::save_project_mcp_config(project_a, acecode::serialize_mcp_config(a.mcp_servers));
    acecode::save_project_mcp_config(project_b, acecode::serialize_mcp_config(b.mcp_servers));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    manager.connect_all(global);
    manager.start_async(tools);
    const auto policy_a = acecode::mcp_scope_policy(&global, project_a, std::nullopt, &manager, &tools);
    const auto policy_b = acecode::mcp_scope_policy(&global, project_b, std::nullopt, &manager, &tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    const auto tools_a = tools.get_tool_definitions(&policy_a);
    const auto tools_b = tools.get_tool_definitions(&policy_b);
    ASSERT_EQ(tools_a.size(), 1u);
    ASSERT_EQ(tools_b.size(), 1u);
    EXPECT_NE(tools_a[0].name, tools_b[0].name);
    EXPECT_NE(tools_a[0].name.find("alpha"), std::string::npos);
    EXPECT_NE(tools_b[0].name.find("beta"), std::string::npos);
    acecode::ToolContext context_a;
    context_a.capability_policy = policy_a;
    EXPECT_TRUE(tools.execute(tools_a[0].name, R"({"text":"hello"})", context_a).success);
    EXPECT_FALSE(tools.execute(tools_b[0].name, R"({"text":"hello"})", context_a).success);
    EXPECT_FALSE(tools.execute("mcp_shared_global", "{}", context_a).success);
    a.mcp_servers.at("shared").disabled = true;
    acecode::save_project_mcp_config(project_a, acecode::serialize_mcp_config(a.mcp_servers));
    const auto disabled = acecode::mcp_scope_policy(&global, project_a, std::nullopt, &manager, &tools);
    EXPECT_TRUE(tools.get_tool_definitions(&disabled).empty());
    EXPECT_EQ(tools.get_tool_definitions(&policy_b).size(), 1u);
    EXPECT_TRUE(tools.has_tool("mcp_shared_global"));
    manager.shutdown();
}

TEST(McpManagerAsync, ScopeReconfigurationRejectsInvalidInputAndLateOldStartup) {
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    auto slow = config_with_stdio_server("same", helper_args({"--delay-ms", "450", "--tool", "old"}));
    manager.reconcile_scope("", slow.mcp_servers, tools);
    auto next = config_with_stdio_server("same", helper_args({"--tool", "new"}));
    manager.reconcile_scope("", next.mcp_servers, tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    EXPECT_TRUE(tools.has_tool("mcp_same_new"));
    next.mcp_servers.at("same").timeout_seconds = 0;
    EXPECT_THROW(manager.reconcile_scope("", next.mcp_servers, tools), acecode::McpConfigError);
    EXPECT_TRUE(tools.has_tool("mcp_same_new"));
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    EXPECT_FALSE(tools.has_tool("mcp_same_old"));
    EXPECT_TRUE(tools.has_tool("mcp_same_new"));
    manager.shutdown();
}

TEST(McpManagerAsync, ExpertRetentionPreservesConnectionAndPersistedDisabledDefinition) {
    ScopedTempDirectory temp;
    fs::create_directories(temp.path / ".git");
    auto cfg = config_with_stdio_server("shared", helper_args({"--tool", "echo"}));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    manager.reconcile_scope(temp.path.string(), cfg.mcp_servers, tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    cfg.mcp_servers.at("shared").disabled = true;
    manager.reconcile_scope(temp.path.string(), cfg.mcp_servers, tools, {"shared"});
    EXPECT_EQ(manager.connected_server_count(), 1u);
    EXPECT_FALSE(manager.has_starting_servers());
    const auto owner = acecode::mcp_project_server_id(temp.path.string(), "shared");
    ASSERT_TRUE(manager.server_config(owner).has_value());
    EXPECT_TRUE(manager.server_config(owner)->disabled);
    // Subsequent session refreshes see the persisted definition, and must not
    // tear down the expert's existing connection a second time.
    manager.reconcile_scope(temp.path.string(), cfg.mcp_servers, tools);
    EXPECT_EQ(manager.connected_server_count(), 1u);
    EXPECT_FALSE(manager.has_starting_servers());
    manager.shutdown();
}

TEST(McpManagerAsync, StartAsyncPublishesToolsAndStatusUpdates) {
    auto cfg = config_with_stdio_server(
        "alpha",
        helper_args({"--delay-ms", "60", "--tool", "echo"}));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    std::mutex updates_mu;
    std::vector<acecode::McpServerInfo> updates;
    manager.set_status_callback([&](const acecode::McpServerInfo& info) {
        std::lock_guard<std::mutex> lk(updates_mu);
        updates.push_back(info);
    });

    manager.start_async(tools);

    EXPECT_TRUE(manager.has_starting_servers());
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    EXPECT_EQ(manager.connected_server_count(), 1u);
    EXPECT_EQ(manager.discovered_tool_count(), 1u);
    EXPECT_TRUE(tools.has_tool("mcp_alpha_echo"));
    const auto catalog = tools.get_registered_tools();
    const auto registered = std::find_if(
        catalog.begin(), catalog.end(),
        [](const acecode::RegisteredToolInfo& item) {
            return item.definition.name == "mcp_alpha_echo";
        });
    ASSERT_NE(registered, catalog.end());
    EXPECT_EQ(registered->source, acecode::ToolSource::Mcp);
    EXPECT_EQ(registered->source_owner, "alpha");

    auto result = tools.execute("mcp_alpha_echo", R"({"text":"hello"})");
    EXPECT_TRUE(result.success);
    EXPECT_EQ(result.output, "hello");

    std::lock_guard<std::mutex> lk(updates_mu);
    EXPECT_TRUE(has_state(updates, acecode::McpServerState::Starting));
    EXPECT_TRUE(has_state(updates, acecode::McpServerState::Connected));
}

#ifdef _WIN32
TEST(McpManagerAsync, WindowsStdioPreservesExecutableAndArgumentBoundaries) {
    ScopedTempDirectory temp;
    const fs::path helper_dir = temp.path / "fixture directory";
    const fs::path helper_path = helper_dir / "neutral stdio fixture.exe";
    ASSERT_TRUE(fs::create_directories(helper_dir));

    std::error_code copy_error;
    ASSERT_TRUE(fs::copy_file(
        fs::path(ACECODE_MCP_STDIO_TEST_SERVER_PATH),
        helper_path,
        fs::copy_options::overwrite_existing,
        copy_error)) << copy_error.message();

    const std::vector<std::string> expected = {
        "value with spaces",
        "embedded \"quote\" value",
        "trailing-backslash\\",
        "%COMSPEC%",
        "%CD%",
        "!NAME!",
        "^",
        "&",
    };
    std::vector<std::string> args = {"--tool", "argv", "--report-args"};
    for (const auto& value : expected) {
        args.push_back("--record-arg");
        args.push_back(value);
    }

    auto cfg = config_with_stdio_server("argv", std::move(args), helper_path.string());
    cfg.mcp_servers["argv"].env["NAME"] = "must-not-expand";
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    manager.start_async(tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    ASSERT_TRUE(tools.has_tool("mcp_argv_argv"));

    const auto result = tools.execute("mcp_argv_argv", R"({})");
    ASSERT_TRUE(result.success) << result.output;
    EXPECT_EQ(nlohmann::json::parse(result.output).get<std::vector<std::string>>(),
              expected);
    manager.shutdown();
}

TEST(McpManagerAsync, WindowsStdioServerDoesNotInheritUnrelatedOpenFiles) {
    // 触发场景:宿主的一个线程正用 std::ifstream 读文件(MSVC 运行库打开的句柄默认
    // 可继承,且不允许别人删除 / 改名),同一时刻启动阶段的后台线程拉起 stdio MCP 服务。
    // 期望:MCP 服务进程只拿到自己的两个管道;宿主关掉文件后马上就能给它改名。
    // 回归:stdio 客户端以 bInheritHandles=TRUE 起进程且没有限定句柄清单,服务进程把
    // 那一刻所有可继承句柄都带走并持有到退出。实际表现:daemon 启动时恰好在读安装目录
    // 里的文件,之后升级备份这个文件报「另一个程序正在使用此文件」(错误 32),
    // 重试多少次都一样,直到那个 MCP 服务退出。
    ScopedTempDirectory temp;
    const fs::path file = temp.path / "being-read.json";
    { std::ofstream out(file, std::ios::binary); out << "{}"; }
    std::ifstream reader(file, std::ios::binary);
    ASSERT_TRUE(reader.is_open());

    auto cfg = config_with_stdio_server("alpha", helper_args({"--tool", "echo"}));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));
    manager.start_async(tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    // 服务进程连着才说明它还活着:句柄要是被带走了,此刻一定还占着。
    ASSERT_EQ(manager.connected_server_count(), 1u);
    reader.close();

    std::error_code ec;
    fs::rename(file, temp.path / "renamed.json", ec);
    EXPECT_FALSE(ec) << "error " << ec.value();
    manager.shutdown();
}

TEST(McpManagerAsync, WindowsStdioRetainsBatchScriptCompatibility) {
    ScopedTempDirectory temp;
    const fs::path fixture_dir = temp.path / "fixture directory";
    const fs::path helper_path = fixture_dir / "neutral stdio fixture.exe";
    const fs::path wrapper_path = fixture_dir / "neutral stdio wrapper.cmd";
    ASSERT_TRUE(fs::create_directories(fixture_dir));

    std::error_code copy_error;
    ASSERT_TRUE(fs::copy_file(
        fs::path(ACECODE_MCP_STDIO_TEST_SERVER_PATH),
        helper_path,
        fs::copy_options::overwrite_existing,
        copy_error)) << copy_error.message();

    {
        std::ofstream wrapper(wrapper_path, std::ios::binary);
        ASSERT_TRUE(wrapper.is_open());
        wrapper << "@echo off\r\n"
                << "\"%~dp0neutral stdio fixture.exe\" --tool \"%~1\"\r\n";
        ASSERT_TRUE(wrapper.good());
    }

    auto cfg = config_with_stdio_server("shell", {"shell"}, wrapper_path.string());
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    manager.start_async(tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    EXPECT_TRUE(tools.has_tool("mcp_shell_shell"));
    manager.shutdown();
}
#endif

TEST(McpManagerAsync, MapsReadOnlyHintTrueFalseAndMissing) {
    auto cfg = config_with_stdio_server(
        "hints",
        helper_args({"--annotation-matrix"}));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    manager.start_async(tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));

    EXPECT_TRUE(tools.is_read_only("mcp_hints_read_only"));
    EXPECT_FALSE(tools.is_read_only("mcp_hints_write_capable"));
    EXPECT_FALSE(tools.is_read_only("mcp_hints_unspecified"));
}

TEST(McpManagerAsync, StartAsyncDoesNotMirrorCppMcpInfoLogsToStderr) {
    auto cfg = config_with_stdio_server("alpha", helper_args({"--tool", "echo"}));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    ScopedCerrCapture capture;
    manager.start_async(tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    manager.shutdown();

    const std::string stderr_text = capture.str();
    EXPECT_EQ(stderr_text.find("Server process started successfully"), std::string::npos);
    EXPECT_EQ(stderr_text.find("Creating MCP stdio client"), std::string::npos);
}

TEST(McpManagerAsync, DisableDuringStartupPreventsStaleToolRegistration) {
    auto cfg = config_with_stdio_server(
        "slow",
        helper_args({"--delay-ms", "180", "--tool", "echo"}));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    manager.start_async(tools);
    ASSERT_TRUE(manager.has_starting_servers());
    ASSERT_TRUE(manager.disable("slow", tools));

    std::this_thread::sleep_for(std::chrono::milliseconds(1300));

    auto servers = manager.list_servers();
    ASSERT_EQ(servers.size(), 1u);
    EXPECT_EQ(servers[0].state, acecode::McpServerState::Disabled);
    EXPECT_FALSE(tools.has_tool("mcp_slow_echo"));
    EXPECT_EQ(manager.discovered_tool_count(), 0u);
}

// 触发场景:config.mcp_servers['alpha'].disabled=true(用户在设置页关掉了它)。
// 期望:connect_all 把它记成 Disabled 态,start_async 跳过它 —— 全 app 不连接、
// 不注册工具;随后运行时 enable() 能把同一 entry 拉起来并注册工具(免重启)。
// 这是「设置页开关影响整个 app」承诺的后端回归点。
TEST(McpManagerAsync, DisabledConfigServerSkipsStartupUntilRuntimeEnable) {
    auto cfg = config_with_stdio_server("alpha", helper_args({"--tool", "echo"}));
    cfg.mcp_servers["alpha"].disabled = true;
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    // 配置态 disabled → entry 建成 Disabled,start_async 不应把它排进连接。
    {
        auto servers = manager.list_servers();
        ASSERT_EQ(servers.size(), 1u);
        EXPECT_EQ(servers[0].state, acecode::McpServerState::Disabled);
    }

    manager.start_async(tools);
    // Disabled 态不参与启动:没有 starting server,也不会注册工具。
    EXPECT_FALSE(manager.has_starting_servers());
    EXPECT_FALSE(tools.has_tool("mcp_alpha_echo"));
    EXPECT_EQ(manager.discovered_tool_count(), 0u);

    // 运行时开关打开:entry 仍在册,enable 应拉起并最终注册工具。
    ASSERT_TRUE(manager.enable("alpha", tools));
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    EXPECT_EQ(manager.connected_server_count(), 1u);
    EXPECT_TRUE(tools.has_tool("mcp_alpha_echo"));
}

TEST(McpManagerAsync, DisableConnectedServerUnregistersToolsAndSnapshots) {
    auto cfg = config_with_stdio_server("alpha", helper_args({"--tool", "echo"}));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    manager.start_async(tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    ASSERT_TRUE(tools.has_tool("mcp_alpha_echo"));
    ASSERT_EQ(manager.get_tool_definitions().size(), 1u);

    ASSERT_TRUE(manager.disable("alpha", tools));

    EXPECT_FALSE(tools.has_tool("mcp_alpha_echo"));
    EXPECT_TRUE(manager.get_tool_definitions().empty());
    EXPECT_EQ(manager.discovered_tool_count(), 0u);
    auto servers = manager.list_servers();
    ASSERT_EQ(servers.size(), 1u);
    EXPECT_EQ(servers[0].state, acecode::McpServerState::Disabled);
}

TEST(McpManagerAsync, CollidingLegacyServerIdsKeepIndependentToolsAndTeardown) {
    auto cfg = config_with_stdio_server(
        "foo-bar", helper_args({"--tool", "echo"}));
    acecode::McpServerConfig second;
    second.transport = acecode::McpTransport::Stdio;
    second.command = ACECODE_MCP_STDIO_TEST_SERVER_PATH;
    second.args = helper_args({"--tool", "echo"});
    cfg.mcp_servers["foo_bar"] = std::move(second);

    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));
    manager.start_async(tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));

    constexpr const char* kDashTool = "mcp_foo_2dbar_echo";
    constexpr const char* kUnderscoreTool = "mcp_foo_5fbar_echo";
    ASSERT_TRUE(tools.has_tool(kDashTool));
    ASSERT_TRUE(tools.has_tool(kUnderscoreTool));
    EXPECT_EQ(manager.discovered_tool_count(), 2u);

    const auto catalog = tools.get_registered_tools();
    auto owner_for = [&](const std::string& name) {
        const auto it = std::find_if(
            catalog.begin(), catalog.end(), [&](const auto& item) {
                return item.definition.name == name;
            });
        return it == catalog.end() ? std::string{} : it->source_owner;
    };
    EXPECT_EQ(owner_for(kDashTool), "foo-bar");
    EXPECT_EQ(owner_for(kUnderscoreTool), "foo_bar");

    ASSERT_TRUE(manager.disable("foo-bar", tools));
    EXPECT_FALSE(tools.has_tool(kDashTool));
    EXPECT_TRUE(tools.has_tool(kUnderscoreTool));
    EXPECT_EQ(manager.discovered_tool_count(), 1u);

    ASSERT_TRUE(manager.disable("foo_bar", tools));
    EXPECT_FALSE(tools.has_tool(kUnderscoreTool));
    EXPECT_EQ(manager.discovered_tool_count(), 0u);
}

TEST(McpManagerAsync, ShutdownDuringStartupReturnsQuicklyAndPreventsLateRegistration) {
    auto cfg = config_with_stdio_server(
        "slow",
        helper_args({"--delay-ms", "250", "--tool", "echo"}));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    manager.start_async(tools);
    ASSERT_TRUE(manager.has_starting_servers());

    const auto start = std::chrono::steady_clock::now();
    manager.shutdown();
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(), 500);
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    EXPECT_FALSE(tools.has_tool("mcp_slow_echo"));
    EXPECT_EQ(manager.configured_server_count(), 0u);
}

TEST(McpManagerAsync, ConnectedNoToolServerHasEmptyToolSnapshot) {
    auto cfg = config_with_stdio_server("empty", helper_args({"--no-tools"}));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    manager.start_async(tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));

    EXPECT_EQ(manager.connected_server_count(), 1u);
    EXPECT_EQ(manager.discovered_tool_count(), 0u);
    auto grouped = manager.list_tools_by_server();
    ASSERT_EQ(grouped.size(), 1u);
    EXPECT_EQ(grouped[0].first, "empty");
    EXPECT_TRUE(grouped[0].second.empty());
}

// 触发场景:MCP 工具单次调用耗时很长(实测 windows-mcp 的 Snapshot 30+ 秒),
// 用户点停止/Esc。修复前 invoke 在本线程硬等 cpp-mcp 的 60s 超时,abort 标志
// 只能等工具自己返回才被检查 —— daemon 表现为「点停止提示已终止,busy 却持续
// 到工具返回,切走再切回看到任务还在跑」(2026-07-10 daemon 日志复盘)。
// 期望:abort 置位后 invoke 在百毫秒级返回 [Aborted] 失败结果,不等服务器;
// 迟到的真实响应由 detached 工作线程收下后整体丢弃。
// 阈值说明:服务器 call 延迟 3000ms,300ms 后置 abort;断言总耗时 < 2000ms
// —— 远小于服务器延迟即证明没有等到真实响应,又给轮询(100ms 粒度)和线程
// 调度留足余量,CI 慢机不至于假红。
TEST(McpManagerAsync, AbortDuringSlowToolCallReturnsQuickly) {
    auto cfg = config_with_stdio_server(
        "slow",
        helper_args({"--call-delay-ms", "3000", "--tool", "echo"}));
    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    manager.start_async(tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    ASSERT_TRUE(tools.has_tool("mcp_slow_echo"));

    std::atomic<bool> abort_flag{false};
    acecode::ToolContext ctx;
    ctx.abort_flag = &abort_flag;

    std::thread aborter([&abort_flag]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        abort_flag = true;
    });

    const auto start = std::chrono::steady_clock::now();
    auto result = tools.execute("mcp_slow_echo", R"({"text":"hi"})", ctx);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    aborter.join();

    EXPECT_FALSE(result.success);
    EXPECT_EQ(result.output.rfind("[Aborted]", 0), 0u) << result.output;
    EXPECT_LT(elapsed_ms, 2000) << "abort 应在百毫秒级打断慢工具调用";

    // 给 detached 工作线程留时间收下迟到响应,再拆 manager —— 避免测试进程
    // 退出时工作线程还握着 client 引用(生产环境无此约束,shared_ptr 保活)。
    std::this_thread::sleep_for(std::chrono::milliseconds(3200));
    manager.shutdown();
}

TEST(McpManagerAsync, FailedStartupRecordsFailureText) {
    acecode::AppConfig cfg;
    acecode::McpServerConfig server;
    server.transport = acecode::McpTransport::Stdio;
    server.command = ACECODE_MCP_STDIO_TEST_SERVER_PATH;
    server.args = helper_args({"--fail-initialize"});
    cfg.mcp_servers["bad"] = std::move(server);

    acecode::ToolExecutor tools;
    acecode::McpManager manager;
    ASSERT_TRUE(manager.connect_all(cfg));

    manager.start_async(tools);
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));

    auto servers = manager.list_servers();
    ASSERT_EQ(servers.size(), 1u);
    EXPECT_EQ(servers[0].state, acecode::McpServerState::Failed);
    EXPECT_NE(servers[0].error.find("initialization failed"), std::string::npos);
    EXPECT_FALSE(tools.has_tool("mcp_bad_echo"));
}

TEST(McpManagerAsync, ShutdownAllowsExecutorDestructionBeforeConnectionCompletes) {
    // 场景:连接仍在发现工具时 shutdown,随后工具执行器先析构。期望连接任务
    // 只保留自有状态并丢弃迟到结果;原线程捕获 &executor,存在悬垂引用。
    auto cfg = config_with_stdio_server("slow_release",
        helper_args({"--delay-ms", "300", "--tool", "echo"}));
    acecode::McpManager manager;
    auto tools = std::make_unique<acecode::ToolExecutor>();
    ASSERT_TRUE(manager.connect_all(cfg));
    manager.start_async(*tools);
    ASSERT_TRUE(manager.has_starting_servers());
    manager.shutdown();
    tools.reset();
    EXPECT_TRUE(acecode::wait_for_abandoned_work(std::chrono::seconds(5)));
    EXPECT_EQ(manager.configured_server_count(), 0u);
    EXPECT_EQ(manager.discovered_tool_count(), 0u);
}

TEST(McpManagerAsync, DestroyedExecutorCancelsLatePublicationWithoutHangingStartup) {
    // 场景:执行器在慢连接返回前被销毁,manager 仍存活。期望拒绝发布并结束
    // Starting 状态;原引用捕获可能在 register_tool 时访问已释放的 mutex/map。
    auto cfg = config_with_stdio_server("executor_first",
        helper_args({"--delay-ms", "300", "--tool", "echo"}));
    acecode::McpManager manager;
    auto tools = std::make_unique<acecode::ToolExecutor>();
    ASSERT_TRUE(manager.connect_all(cfg));
    manager.start_async(*tools);
    tools.reset();
    ASSERT_TRUE(manager.wait_for_startup_settled(std::chrono::seconds(5)));
    EXPECT_TRUE(has_state(manager.list_servers(), acecode::McpServerState::Cancelled));
    EXPECT_EQ(manager.discovered_tool_count(), 0u);
    manager.shutdown();
    EXPECT_TRUE(acecode::wait_for_abandoned_work(std::chrono::seconds(5)));
}
