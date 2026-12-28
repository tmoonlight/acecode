#ifdef __linux__

#include "desktop/agent_browser_proxy_socket.hpp"

#include "ipc/agent_browser_runtime.hpp"
#include "test_support/desktop/scoped_agent_browser_desktop.hpp"
#include "tool/agent_browser/cdp_client.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

#include <sys/stat.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using acecode::agent_browser::AgentBrowserCdpClient;
using acecode::desktop::AgentBrowserProxySocket;
using nlohmann::json;

// 用 daemon 里真正的客户端连桌面壳的服务端:两边的报文格式、权限检查对得上。
class AgentBrowserProxySocketTest : public testing::Test {
protected:
    void SetUp() override {
        root_ = fs::temp_directory_path() / ("ace-proxy-" + std::to_string(::getpid()));
        fs::remove_all(root_);
        socket_ = acecode::desktop::agent_browser_proxy_socket_path(root_.string()).string();
    }
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    void publish() {
        acecode::desktop::AgentBrowserRuntimeManifest manifest;
        manifest.desktop_pid = ::getpid();
        manifest.desktop_instance_id = "test";
        manifest.user_data_dir = root_.string();
        manifest.pipe_name = socket_;
        manifest.auth_token = std::string(40, 't');
        manifest.ready_at_ms = 1;
        ASSERT_TRUE(acecode::desktop::write_agent_browser_runtime_manifest(manifest, root_.string()));
    }

    fs::path root_;
    std::string socket_;
};

} // namespace

TEST_F(AgentBrowserProxySocketTest, ClientAndServerUnderstandEachOther) {
    AgentBrowserProxySocket server;
    json seen;
    const std::string large(3u * 1024u * 1024u, 'x');
    ASSERT_EQ(server.start(socket_, [&](const json& request) {
        seen = request;
        return json{{"ok", true}, {"page_id", "browser-1-1"}, {"result", {{"data", large}}}};
    }), "");
    struct stat info {};
    ASSERT_EQ(::stat(socket_.c_str(), &info), 0);
    EXPECT_EQ(info.st_mode & 0777, 0600);
    publish();

    AgentBrowserCdpClient client(root_.string());
    client.set_owner({{"session_id", "s1"}});
    std::string error;
    ASSERT_TRUE(client.connect(2s, nullptr, error)) << error;
    const auto result = client.command("Page.captureScreenshot", {{"format", "png"}}, 5s, nullptr, error);
    EXPECT_EQ(error, "");
    EXPECT_EQ(result.value("data", "").size(), large.size());
    EXPECT_EQ(client.page_id(), "browser-1-1");
    EXPECT_EQ(seen.value("auth_token", ""), std::string(40, 't'));
    EXPECT_EQ(seen.value("method", ""), "Page.captureScreenshot");
    EXPECT_EQ(seen["owner"]["session_id"], "s1");
    server.stop();
    EXPECT_FALSE(fs::exists(socket_));
}

TEST_F(AgentBrowserProxySocketTest, StoppingInterruptsARunningRequest) {
    AgentBrowserProxySocket server;
    std::atomic<bool> running{false};
    ASSERT_EQ(server.start(socket_, [&](const json&) {
        running = true;
        while (!server.stopping()) std::this_thread::sleep_for(1ms);
        return json{{"ok", false}, {"error", "stopped"}};
    }), "");
    publish();
    acecode::JoiningThread caller([this] {
        AgentBrowserCdpClient client(root_.string());
        std::string error;
        if (client.connect(2s, nullptr, error)) client.command("X.y", json::object(), 20s, nullptr, error);
    });
    for (int i = 0; i < 2000 && !running; ++i) std::this_thread::sleep_for(1ms);
    ASSERT_TRUE(running);
    const auto started = std::chrono::steady_clock::now();
    server.stop();
    EXPECT_LT(std::chrono::steady_clock::now() - started, 5s);
}

// 触发场景:Linux 上没有带内嵌浏览器的桌面壳(服务器、纯命令行)。
// 期望行为:当场失败。网页搜索给它 3 秒,干等的话每次搜索都会慢 3 秒。
TEST_F(AgentBrowserProxySocketTest, ClientDoesNotWaitForADesktopThatCannotCome) {
    const acecode::test_support::ScopedAgentBrowserDesktop desktop(false);
    AgentBrowserCdpClient client(root_.string());
    std::string error;
    const auto started = std::chrono::steady_clock::now();
    EXPECT_FALSE(client.connect(5s, nullptr, error));
    EXPECT_LT(std::chrono::steady_clock::now() - started, 2s);
    EXPECT_NE(error, "");
}

TEST_F(AgentBrowserProxySocketTest, PathThatDoesNotFitIsRefused) {
    AgentBrowserProxySocket server;
    EXPECT_NE(server.start("/tmp/" + std::string(200, 'a'), [](const json&) { return json(); }), "");
}

#endif
