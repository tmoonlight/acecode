// 真实 WinHTTP 求值 PAC(openspec enterprise-system-proxy)。本地起一个 HTTP 服务放
// PAC 脚本,把它的地址当作「使用设置脚本」交给 evaluate_system_pac,不改本机系统
// 代理设置。只在 Windows 编译;别的平台 evaluate_system_pac 恒为 nullopt。

#ifdef _WIN32

#include <gtest/gtest.h>
#include <httplib.h>

#include "network/proxy_resolver.hpp"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

using namespace acecode::network;

namespace {

// 与 upgrade_http_test.cpp 同款:绑定随机端口,析构时停服务。
struct LocalPacServer {
    httplib::Server svr;
    int port = 0;
    std::thread th;
    std::atomic<int> hits{0};

    explicit LocalPacServer(std::string script) {
        svr.Get(R"(/.*\.pac)", [this, script](const httplib::Request&, httplib::Response& res) {
            ++hits;
            res.set_content(script, "application/x-ns-proxy-autoconfig");
        });
        port = svr.bind_to_any_port("127.0.0.1");
        th = std::thread([this] { svr.listen_after_bind(); });
        for (int i = 0; i < 50 && !svr.is_running(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    ~LocalPacServer() {
        svr.stop();
        if (th.joinable()) th.join();
    }

    // WinHTTP 的自动代理服务会按脚本地址缓存,每个用例换一个路径,避免读到上一个
    // 用例(或上一次运行)的脚本。
    std::string url_for(const std::string& name) const {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        return "http://127.0.0.1:" + std::to_string(port) + "/" + name + "-" +
               std::to_string(stamp) + ".pac";
    }
};

const char* kScript = R"(function FindProxyForURL(url, host) {
  if (host == "direct.test") return "DIRECT";
  if (host == "socksonly.test") return "SOCKS 127.0.0.1:1081";
  if (shExpMatch(host, "*.so.com")) return "PROXY 127.0.0.1:3128; PROXY 127.0.0.1:3129; DIRECT";
  return "PROXY 127.0.0.1:8080";
})";

} // namespace

// 场景:系统「使用设置脚本」指向公司 PAC,脚本对不同主机给不同结果。
// 期望:按目标网址分别求值 —— *.so.com 取列表第一个代理,其它主机用默认代理,
// DIRECT 是空 url;来源都是 windows-pac。
TEST(ProxyPacWinHttp, EvaluatesScriptPerTargetUrl) {
    reset_system_pac_state();
    LocalPacServer server(kScript);
    const std::string pac = server.url_for("per-target");

    auto so = evaluate_system_pac(false, pac, "https://www.so.com/s?q=1");
    ASSERT_TRUE(so.has_value());
    EXPECT_EQ(so->url, "http://127.0.0.1:3128");
    EXPECT_EQ(so->source, "windows-pac");

    auto other = evaluate_system_pac(false, pac, "http://other.example/");
    ASSERT_TRUE(other.has_value());
    EXPECT_EQ(other->url, "http://127.0.0.1:8080");

    auto direct = evaluate_system_pac(false, pac, "https://direct.test/");
    ASSERT_TRUE(direct.has_value());
    EXPECT_EQ(direct->url, "");
    EXPECT_EQ(direct->source, "windows-pac");
}

// 场景:脚本只给 SOCKS。
// 期望:WinHTTP 不认 PAC 里的 SOCKS 条目,结果是直连(2026-11-30 本机实测)。这条用例
// 把这个已知限制钉住:如果哪天 WinHTTP 开始支持,这里会失败,提醒更新文档。
TEST(ProxyPacWinHttp, SocksOnlyScriptIsReportedAsDirect) {
    reset_system_pac_state();
    LocalPacServer server(kScript);
    auto res = evaluate_system_pac(false, server.url_for("socks"), "https://socksonly.test/");
    ASSERT_TRUE(res.has_value());
    EXPECT_EQ(res->url, "");
}

// 场景:脚本地址连不上 / 是 file:// 地址。
// 期望:返回 nullopt,由 ProxyResolver 退回手填代理并记住失败。
TEST(ProxyPacWinHttp, UnreachableOrFileScriptFails) {
    reset_system_pac_state();
    EXPECT_FALSE(evaluate_system_pac(false, "http://127.0.0.1:1/missing.pac",
                                     "https://www.so.com/").has_value());
    EXPECT_FALSE(evaluate_system_pac(false, "file:///C:/does-not-exist.pac",
                                     "https://www.so.com/").has_value());
}

// 场景:既没开自动检测也没有脚本地址。
// 期望:不调用 WinHTTP,直接 nullopt。
TEST(ProxyPacWinHttp, NoPacSettingsReturnsNullopt) {
    EXPECT_FALSE(evaluate_system_pac(false, "", "https://www.so.com/").has_value());
}

#endif // _WIN32
