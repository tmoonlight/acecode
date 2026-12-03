// 真实调用 macOS 系统接口的用例(openspec macos-system-proxy):读系统代理设置、
// 用系统求值器跑 PAC。只在 macOS 编译。不改本机的系统设置 —— PAC 脚本由本地起的
// HTTP 服务提供,地址直接交给 evaluate_system_pac。「设置 → 用哪个代理」的判断在
// mac_proxy_settings_test.cpp,各平台都跑。

#ifdef __APPLE__

#include <gtest/gtest.h>
#include <httplib.h>

#include "config/config.hpp"
#include "network/proxy_resolver.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>

using namespace acecode::network;

namespace {

// 与 proxy_pac_winhttp_test.cpp 同款:绑定随机端口,析构时停服务。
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

    // 系统可能按脚本地址缓存,每个用例换一个路径,避免读到上一个用例的脚本。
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

// 场景:启动时读一次系统代理设置(系统设置 > 网络 > 代理),之后查询有没有变化。
// 期望:不崩溃、不卡住,来源字段总有值。跑测试的机器上系统代理是什么不确定,
// 所以不对具体地址下断言;这条用例守的是「系统接口调用本身是通的」。
TEST(ProxyMacSystem, AutoDetectReadsSystemSettings) {
    const ResolvedProxy detected = auto_detect(acecode::NetworkConfig{}, "https://example.com");
    EXPECT_FALSE(detected.source.empty());
    std::cout << "[mac-proxy] detected source=" << detected.source
              << " url=" << redact_credentials(detected.url)
              << " pac=" << (detected.uses_pac() ? "yes" : "no") << std::endl;
    (void)consume_system_proxy_change();
}

// 场景:系统「自动代理配置」指向公司 PAC,脚本对不同主机给不同结果。
// 期望:按目标网址分别求值 —— *.so.com 取列表第一个代理,其它主机用默认代理,
// DIRECT 是空 url,SOCKS 写成 socks5h;来源都是 macos-pac。网址里的查询串不影响
// 结果(交给系统求值器之前已经裁掉)。
TEST(ProxyMacPac, EvaluatesScriptPerTargetUrl) {
    LocalPacServer server(kScript);
    const std::string pac = server.url_for("per-target");

    auto so = evaluate_system_pac(false, pac, "https://www.so.com/s?q=1");
    ASSERT_TRUE(so.has_value());
    EXPECT_EQ(so->url, "http://127.0.0.1:3128");
    EXPECT_EQ(so->source, "macos-pac");

    auto other = evaluate_system_pac(false, pac, "http://other.example/");
    ASSERT_TRUE(other.has_value());
    EXPECT_EQ(other->url, "http://127.0.0.1:8080");

    auto direct = evaluate_system_pac(false, pac, "https://direct.test/");
    ASSERT_TRUE(direct.has_value());
    EXPECT_EQ(direct->url, "");
    EXPECT_EQ(direct->source, "macos-pac");

    auto socks = evaluate_system_pac(false, pac, "https://socksonly.test/");
    ASSERT_TRUE(socks.has_value());
    EXPECT_EQ(socks->url, "socks5h://127.0.0.1:1081");
    EXPECT_GE(server.hits.load(), 1);
}

// 场景:脚本地址连不上(笔记本离开公司网络)。
// 期望:10 秒内返回,而且绝不会给出一个代理。系统在脚本下载失败时是报错(这里得到
// nullopt,调用方退回手填代理)还是直接当直连,不同系统版本不保证一致,两种都接受,
// 实际是哪种打印出来方便对照。
// 回归:求值没有超时保护时,这里会一直卡住。
TEST(ProxyMacPac, UnreachableScriptNeverYieldsAProxyAndReturnsInTime) {
    const auto started = std::chrono::steady_clock::now();
    const auto res =
        evaluate_system_pac(false, "http://127.0.0.1:1/missing.pac", "https://www.so.com/");
    const auto elapsed = std::chrono::steady_clock::now() - started;
    EXPECT_LT(elapsed, std::chrono::seconds(10));
    if (res.has_value()) EXPECT_EQ(res->url, "");
    std::cout << "[mac-proxy] unreachable script -> "
              << (res.has_value() ? "direct" : "failure") << std::endl;
}

// 场景:既没开自动发现也没有脚本地址。
// 期望:不调用系统求值器,直接 nullopt。
TEST(ProxyMacPac, NoPacSettingsReturnsNullopt) {
    EXPECT_FALSE(evaluate_system_pac(false, "", "https://www.so.com/").has_value());
}

#endif // __APPLE__
