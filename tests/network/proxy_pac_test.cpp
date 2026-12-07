// 覆盖 openspec enterprise-system-proxy 的 PAC / 自动检测流程(ProxyResolver 一侧):
// 求值结果的优先级、DIRECT、失败退回手填代理并记住 5 分钟、绕过列表、求值时不占
// 解析器的全局锁、启动探测跳过 PAC。系统设置与 PAC 求值都用桩函数注入,不依赖本机
// 网络或真实系统代理;真实 WinHTTP 求值在 proxy_pac_winhttp_test.cpp。
// 后半部分覆盖 openspec pac-last-known-result:只配了脚本、没有手填代理时,求值失败
// 沿用上次结论而不是一律直连。

#include <gtest/gtest.h>

#include "config/config.hpp"
#include "network/proxy_resolver.hpp"
#include "network/tcp_probe.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace acecode::network;

namespace {

// 记录 PAC 桩函数收到的调用,方便断言「求值了几次、拿到的参数对不对」。
struct PacCall {
    bool auto_detect = false;
    std::string pac_url;
    std::string target_url;
};

// 每个 TEST 一份:装上「系统设置」与 PAC 桩函数,析构时恢复默认,防止跨用例污染。
class PacFixture : public ::testing::Test {
protected:
    ResolvedProxy system{"http://manual.corp:8080", "windows-system", {}, false,
                         "http://pac.corp/proxy.pac"};
    std::optional<ResolvedProxy> pac_result;
    std::mutex calls_mu;
    std::vector<PacCall> calls;
    std::atomic<int> probe_calls{0};
    TcpProbeReason probe_reason = TcpProbeReason::Ok;
    // 按主机指定探测结果(没列出的主机用 probe_reason)。只在发起探测的线程上改。
    std::map<std::string, TcpProbeReason> probe_by_host;

    void SetUp() override {
        set_auto_detect_for_testing(
            [this](const acecode::NetworkConfig&, const std::string&) { return system; });
        set_system_pac_for_testing(
            [this](bool auto_detect, const std::string& pac_url, const std::string& target) {
                std::lock_guard<std::mutex> lk(calls_mu);
                calls.push_back({auto_detect, pac_url, target});
                return pac_result;
            });
        set_tcp_probe_for_testing([this](const std::string& host, int, int) {
            ++probe_calls;
            const auto found = probe_by_host.find(host);
            return TcpProbeResult{found == probe_by_host.end() ? probe_reason : found->second, ""};
        });
    }
    void TearDown() override {
        set_auto_detect_for_testing(nullptr);
        set_system_pac_for_testing(nullptr);
        set_tcp_probe_for_testing(nullptr);
    }

    std::size_t call_count() {
        std::lock_guard<std::mutex> lk(calls_mu);
        return calls.size();
    }

    static acecode::NetworkConfig auto_config(bool probe = false) {
        acecode::NetworkConfig cfg;
        cfg.proxy_mode = "auto";
        cfg.proxy_probe_enabled = probe;
        return cfg;
    }

    // 只写了脚本地址、没有手填代理的系统设置:企业内网 macOS 的常见配法。
    static ResolvedProxy script_only_system() {
        ResolvedProxy s{"", "none"};
        s.pac_url = "http://pac.corp/proxy.pac";
        return s;
    }
};

constexpr char kPacProxy[] = "http://pac-proxy.corp:3128";

} // namespace

// 场景:企业内网用「使用设置脚本」下发代理,脚本对外网返回 PROXY。
// 期望:用脚本给的代理(来源 windows-pac),不用系统里同时手填的代理;桩函数收到的
// 是系统脚本地址和本次目标网址(PAC 结果因网址而异,不能复用别的网址的结果)。
TEST_F(PacFixture, PacProxyWinsOverManualSystemProxy) {
    pac_result = ResolvedProxy{"http://pac-proxy.corp:3128", "windows-pac"};
    ProxyResolver r;
    r.init(auto_config());

    const auto res = r.effective("https://www.so.com/s?q=1");
    EXPECT_EQ(res.url, "http://pac-proxy.corp:3128");
    EXPECT_EQ(res.source, "windows-pac");
    EXPECT_FALSE(res.uses_pac()) << "求值结果不能再带 pac 字段,否则调用方会重复求值";
    ASSERT_EQ(call_count(), 1u);
    EXPECT_EQ(calls[0].pac_url, "http://pac.corp/proxy.pac");
    EXPECT_EQ(calls[0].target_url, "https://www.so.com/s?q=1");

    r.effective("https://api.example.com/v1");
    ASSERT_EQ(call_count(), 2u) << "每个网址都要求值,不能落进单槽缓存";
    EXPECT_EQ(calls[1].target_url, "https://api.example.com/v1");
}

// 场景:脚本对内网主机返回 DIRECT。
// 期望:直连。DIRECT 是脚本的明确结论,不能再退到系统手填代理(内网主机经外网代理
// 必然失败)。
TEST_F(PacFixture, PacDirectMeansDirectEvenWithManualProxy) {
    pac_result = ResolvedProxy{"", "windows-pac"};
    ProxyResolver r;
    r.init(auto_config());

    const auto res = r.effective("https://wiki.intranet.corp/");
    EXPECT_EQ(res.url, "");
    EXPECT_EQ(res.source, "windows-pac");
}

// 场景:脚本服务器不在(笔记本离开公司网络、脚本地址写错)。
// 期望:与 Chromium 一样退回系统手填代理;失败记住 5 分钟,之后的请求(换主机也一样)
// 不再求值 —— 实测脚本服务器不通时 WinHTTP 要等约 2 秒,不能每个请求都等。
TEST_F(PacFixture, PacFailureFallsBackToManualAndIsRemembered) {
    pac_result = std::nullopt;
    ProxyResolver r;
    r.init(auto_config());

    const auto first = r.effective("https://www.so.com/");
    EXPECT_EQ(first.url, "http://manual.corp:8080");
    EXPECT_EQ(first.source, "windows-system");
    EXPECT_EQ(call_count(), 1u);

    const auto second = r.effective("https://another.example/");
    EXPECT_EQ(second.url, "http://manual.corp:8080");
    EXPECT_EQ(call_count(), 1u) << "失败记忆期内不应再求值";
}

// 场景:PAC 失败且系统里也没有手填代理(只开了「自动检测设置」的家用电脑)。
// 期望:直连,和改动前的行为一致。
TEST_F(PacFixture, PacFailureWithoutManualProxyIsDirect) {
    system = ResolvedProxy{"", "none"};
    system.pac_auto_detect = true;
    pac_result = std::nullopt;
    ProxyResolver r;
    r.init(auto_config());

    const auto res = r.effective("https://www.so.com/");
    EXPECT_EQ(res.url, "");
    ASSERT_EQ(call_count(), 1u);
    EXPECT_TRUE(calls[0].auto_detect);
    EXPECT_EQ(calls[0].pac_url, "");
}

// 场景:用户在 /proxy refresh 或修好网络后希望立即重试脚本。
// 期望:refresh() 清掉失败记忆,下一次请求重新求值。
TEST_F(PacFixture, RefreshClearsRememberedPacFailure) {
    pac_result = std::nullopt;
    ProxyResolver r;
    r.init(auto_config());
    r.effective("https://www.so.com/");
    ASSERT_EQ(call_count(), 1u);

    pac_result = ResolvedProxy{"http://pac-proxy.corp:3128", "windows-pac"};
    r.refresh();
    EXPECT_EQ(r.effective("https://www.so.com/").url, "http://pac-proxy.corp:3128");
    EXPECT_EQ(call_count(), 2u);
}

// 场景:设置页保存了相同的配置(或其它 daemon 写回了同样的 network 段)。
// 期望:reconfigure 对相同配置什么都不做(失败记忆仍在);配置真的变了才清状态。
// 同时会话级 /proxy off 不能被设置页保存冲掉。
TEST_F(PacFixture, ReconfigureOnlyResetsWhenConfigChanges) {
    pac_result = std::nullopt;
    ProxyResolver r;
    r.init(auto_config());
    r.effective("https://www.so.com/");
    ASSERT_EQ(call_count(), 1u);

    r.reconfigure(auto_config());
    r.effective("https://www.so.com/");
    EXPECT_EQ(call_count(), 1u) << "相同配置不应清失败记忆";

    auto changed = auto_config();
    changed.proxy_no_proxy = "localhost.corp";
    r.reconfigure(changed);
    r.effective("https://www.so.com/");
    EXPECT_EQ(call_count(), 2u) << "配置变了要重新求值";

    r.set_session_override_off();
    auto again = changed;
    again.proxy_no_proxy = "other.corp";
    r.reconfigure(again);
    EXPECT_EQ(r.effective("https://www.so.com/").source, "session-override:off");
}

// 场景:用户在 ACECode 里填了「不走代理的地址」(proxy_no_proxy)。
// 期望:在求值 PAC 之前就直连,桩函数一次都不调用。
TEST_F(PacFixture, AceCodeNoProxyAppliesBeforePac) {
    pac_result = ResolvedProxy{"http://pac-proxy.corp:3128", "windows-pac"};
    auto cfg = auto_config();
    cfg.proxy_no_proxy = ".intranet.corp";
    ProxyResolver r;
    r.init(cfg);

    const auto res = r.effective("https://wiki.intranet.corp/");
    EXPECT_EQ(res.source, "no_proxy");
    EXPECT_EQ(call_count(), 0u);
}

// 场景:系统设置里的「不走代理的地址」只属于手填代理那一栏。
// 期望:PAC 成功时由脚本决定(不看系统绕过列表);PAC 失败退回手填代理时才按它直连。
TEST_F(PacFixture, SystemBypassOnlyAppliesToManualFallback) {
    system.bypass = {".corp"};
    pac_result = ResolvedProxy{"http://pac-proxy.corp:3128", "windows-pac"};
    ProxyResolver r;
    r.init(auto_config());
    EXPECT_EQ(r.effective("https://git.corp/").url, "http://pac-proxy.corp:3128");

    pac_result = std::nullopt;
    r.refresh();
    const auto res = r.effective("https://git.corp/");
    EXPECT_EQ(res.url, "");
    EXPECT_EQ(res.source, "no_proxy");
}

// 场景:企业脚本服务器很慢,一个请求卡在 PAC 求值里。
// 期望:解析器的全局锁不被占着 —— 同一实例上只需要这把锁的操作(is_fallback_active、
// config_snapshot)在 1 秒内返回。回归:如果把求值放回锁内,所有模型请求都会排在这个
// 慢请求后面。
TEST_F(PacFixture, PacEvaluationDoesNotHoldResolverLock) {
    std::promise<void> entered;
    std::promise<void> release;
    auto release_future = release.get_future().share();
    std::atomic<bool> entered_once{false};
    set_system_pac_for_testing(
        [&entered, &entered_once, release_future](bool, const std::string&, const std::string&) {
            if (!entered_once.exchange(true)) entered.set_value();
            release_future.wait_for(std::chrono::seconds(5));
            return std::optional<ResolvedProxy>(ResolvedProxy{"http://slow.corp:3128", "windows-pac"});
        });
    ProxyResolver r;
    r.init(auto_config());

    std::thread worker([&r] { r.effective("https://www.so.com/"); });
    ASSERT_EQ(entered.get_future().wait_for(std::chrono::seconds(2)), std::future_status::ready);

    const auto started = std::chrono::steady_clock::now();
    EXPECT_FALSE(r.is_fallback_active());
    (void)r.config_snapshot();
    const auto elapsed = std::chrono::steady_clock::now() - started;
    release.set_value();
    worker.join();
    EXPECT_LT(elapsed, std::chrono::milliseconds(1000));
}

// 场景:daemon 启动时做一次代理可达性探测,但系统用的是 PAC。
// 期望:启动探测跳过(不知道该探哪个网址的代理),不触发进程级改直连;真正发请求时
// 才探测 PAC 给出的代理。
TEST_F(PacFixture, StartupProbeSkipsPacAndUseTimeProbeChecksPacProxy) {
    pac_result = ResolvedProxy{"http://pac-proxy.corp:3128", "windows-pac"};
    ProxyResolver r;
    r.init(auto_config(/*probe=*/true));

    r.probe_and_maybe_fallback();
    EXPECT_EQ(probe_calls.load(), 0);
    EXPECT_FALSE(r.is_fallback_active());
    EXPECT_EQ(call_count(), 0u) << "启动探测不应触发 PAC 下载";

    const auto opts = r.options_for("https://www.so.com/");
    EXPECT_EQ(probe_calls.load(), 1);
    EXPECT_EQ(opts.resolved.url, "http://pac-proxy.corp:3128");
    EXPECT_TRUE(opts.proxies.has("https"));
}

// 场景:PAC 给的代理连不上(端口没开)。
// 期望:与手填代理相同,改为直连并标记 auto-fallback,而不是把请求送进一个不通的代理。
TEST_F(PacFixture, UnreachablePacProxyFallsBackToDirect) {
    pac_result = ResolvedProxy{"http://pac-proxy.corp:3128", "windows-pac"};
    probe_reason = TcpProbeReason::Refused;
    ProxyResolver r;
    r.init(auto_config(/*probe=*/true));

    const auto opts = r.options_for("https://www.so.com/");
    EXPECT_EQ(opts.resolved.url, "");
    EXPECT_EQ(opts.resolved.source, "auto-fallback");
    EXPECT_FALSE(opts.proxies.has("https"));
    EXPECT_TRUE(r.is_fallback_active());
}

// 场景:WinHTTP 返回的 PAC 代理列表(实测格式 `a:3128;b:3129`,也可能有空白)。
// 期望:取第一个能用的条目并补 http://;全部不可用返回空。
TEST(ParsePacProxyList, TakesFirstUsableEntry) {
    EXPECT_EQ(parse_pac_proxy_list("127.0.0.1:3128;127.0.0.1:3129"), "http://127.0.0.1:3128");
    EXPECT_EQ(parse_pac_proxy_list("  ; proxy.corp:8080 "), "http://proxy.corp:8080");
    EXPECT_EQ(parse_pac_proxy_list("a.corp:1 b.corp:2"), "http://a.corp:1");
    EXPECT_EQ(parse_pac_proxy_list(""), "");
    EXPECT_EQ(parse_pac_proxy_list(" ; ; "), "");
}

// 场景:Windows 系统代理里只填了 SOCKS(高级设置里的「套接字」一栏)。
// 期望:按 Chromium 的规则当作 SOCKS4 给没有单独条目的协议用。回归:旧实现直接丢掉
// socks=,内网只给 SOCKS 时解析成直连而失败。
TEST(ParseWinHttpProxy, SocksOnlyBecomesSocks4) {
    EXPECT_EQ(parse_winhttp_proxy_string("socks=10.0.0.2:1080", "https"),
              "socks4://10.0.0.2:1080");
    EXPECT_EQ(parse_winhttp_proxy_string("socks=10.0.0.2:1080", "http"),
              "socks4://10.0.0.2:1080");
}

// 场景:同协议条目与 socks= 同时存在。
// 期望:同协议条目优先;没有同协议条目时 socks= 优先于另一个协议的条目
// (Chromium MapUrlSchemeToProxyList);都没有时才保留旧的「https 借用 http=」行为。
TEST(ParseWinHttpProxy, SchemeEntryThenSocksThenOtherScheme) {
    EXPECT_EQ(parse_winhttp_proxy_string("https=10.0.0.3:443;socks=10.0.0.2:1080", "https"),
              "http://10.0.0.3:443");
    EXPECT_EQ(parse_winhttp_proxy_string("http=10.0.0.4:80;socks=10.0.0.2:1080", "https"),
              "socks4://10.0.0.2:1080");
    EXPECT_EQ(parse_winhttp_proxy_string("http=10.0.0.4:80;socks=10.0.0.2:1080", "http"),
              "http://10.0.0.4:80");
}

// 场景:socks= 里已经写了 scheme(socks5 / socks5h)。
// 期望:按写的来,不强改成 socks4。
TEST(ParseWinHttpProxy, SocksWithExplicitSchemeIsKept) {
    EXPECT_EQ(parse_winhttp_proxy_string("socks=socks5h://10.0.0.2:1080", "https"),
              "socks5h://10.0.0.2:1080");
}

// ---------------------------------------------------------------------------
// PAC 求值失败时沿用上次结论(openspec pac-last-known-result)
// ---------------------------------------------------------------------------

// 场景:企业内网只在系统里写了脚本地址(没有手填代理),脚本求值偶发超时。
// 期望:沿用这个主机上次求值的代理(来源 pac-last-known);失败记忆期内不再求值。
// 回归:改动前超时后 5 分钟内全部直连,而这种内网里直连连公网域名都解析不了,网页
// 搜索与天气报 DNS 错误 —— 内网实测一天 17 次超时,每次坏 5 分钟。
TEST_F(PacFixture, ScriptOnlyFailureReusesLastResultInsteadOfDirect) {
    system = script_only_system();
    pac_result = ResolvedProxy{kPacProxy, "macos-pac"};
    ProxyResolver r;
    r.init(auto_config());
    EXPECT_EQ(r.effective("https://www.so.com/s?q=1").url, kPacProxy);

    pac_result = std::nullopt;
    const auto res = r.effective("https://www.so.com/s?q=2");
    EXPECT_EQ(res.url, kPacProxy);
    EXPECT_EQ(res.source, kPacLastKnownSource);
    EXPECT_FALSE(res.uses_pac());
    EXPECT_EQ(call_count(), 2u);

    EXPECT_EQ(r.effective("https://www.so.com/s?q=3").url, kPacProxy);
    EXPECT_EQ(call_count(), 2u) << "失败记忆期内不应再求值";
}

// 场景:脚本对内网的模型服务返回 DIRECT、对公网返回代理;之后脚本取不到。
// 期望:模型服务继续直连,公网主机继续走代理 —— 各用各的上次结论。
// 回归防护:如果失败时一律改用「最近一次的代理」,模型请求会被送进外网代理;代理
// 要求登录而模型请求不做代理认证,对话直接以 407 失败,比搜索不可用严重得多。
TEST_F(PacFixture, ScriptOnlyFailureKeepsDirectForHostsTheScriptSentDirect) {
    system = script_only_system();
    ProxyResolver r;
    r.init(auto_config());
    pac_result = ResolvedProxy{"", "macos-pac"};
    EXPECT_EQ(r.effective("https://llm.intranet.corp/v1/chat").url, "");
    pac_result = ResolvedProxy{kPacProxy, "macos-pac"};
    EXPECT_EQ(r.effective("https://www.so.com/").url, kPacProxy);

    pac_result = std::nullopt;
    const auto model = r.effective("https://llm.intranet.corp/v1/chat");
    EXPECT_EQ(model.url, "");
    EXPECT_EQ(model.source, kPacLastKnownSource);
    EXPECT_EQ(r.effective("https://www.so.com/").url, kPacProxy);
}

// 场景:脚本取不到时,要访问一个这次进程里还没求值过的主机(读网页常见)。
// 期望:先看直连连不连得上 —— 连不上(内网 DNS 解析不了公网域名)才用最近一次的代理,
// 连得上就直连(与改动前一致,没见过的内网主机不会被误送进代理)。同一主机在失败记忆
// 期内只探测一次。
TEST_F(PacFixture, ScriptOnlyFailureProbesHostsNeverEvaluated) {
    system = script_only_system();
    pac_result = ResolvedProxy{kPacProxy, "macos-pac"};
    ProxyResolver r;
    r.init(auto_config(/*probe=*/true));
    r.effective("https://www.so.com/");
    ASSERT_EQ(probe_calls.load(), 0) << "effective() 不探测代理,下面数到的都是直连探测";

    pac_result = std::nullopt;
    probe_by_host["news.example.com"] = TcpProbeReason::DnsFail;
    const auto unreachable = r.effective("https://news.example.com/a");
    EXPECT_EQ(unreachable.url, kPacProxy);
    EXPECT_EQ(unreachable.source, kPacLastKnownSource);
    EXPECT_EQ(probe_calls.load(), 1);

    const auto reachable = r.effective("https://git.corp.example/");
    EXPECT_EQ(reachable.url, "");
    EXPECT_EQ(probe_calls.load(), 2);

    EXPECT_EQ(r.effective("https://news.example.com/b").url, kPacProxy);
    EXPECT_EQ(r.effective("https://git.corp.example/x").url, "");
    EXPECT_EQ(probe_calls.load(), 2) << "同一主机不应重复探测";
}

// 场景:用户关了代理探测(proxy_probe_enabled=false),脚本取不到,访问没求值过的主机。
// 期望:不发任何探测;带点的主机名用最近一次的代理,不带点的内网短名直连(脚本的通行
// 写法 isPlainHostName → DIRECT)。
TEST_F(PacFixture, ScriptOnlyFailureWithoutProbingGuessesByHostName) {
    system = script_only_system();
    pac_result = ResolvedProxy{kPacProxy, "macos-pac"};
    ProxyResolver r;
    r.init(auto_config(/*probe=*/false));
    r.effective("https://www.so.com/");

    pac_result = std::nullopt;
    EXPECT_EQ(r.effective("https://news.example.com/").url, kPacProxy);
    EXPECT_EQ(r.effective("http://wiki/").url, "");
    EXPECT_EQ(probe_calls.load(), 0);
}

// 场景:这个进程里脚本从没求值成功过(启动时网络还没通)。
// 期望:没有任何结论可沿用,直连,来源保持 none(与改动前一致)。
TEST_F(PacFixture, ScriptOnlyFailureWithNothingKnownIsDirect) {
    system = script_only_system();
    pac_result = std::nullopt;
    ProxyResolver r;
    r.init(auto_config(/*probe=*/true));

    const auto res = r.effective("https://www.so.com/");
    EXPECT_EQ(res.url, "");
    EXPECT_EQ(res.source, "none");
    EXPECT_EQ(probe_calls.load(), 0) << "没有可用的代理时不必探测直连";
}

// 场景:系统里既写了脚本又手填了代理,脚本求值成功过一次之后取不到了。
// 期望:仍按原规则退回手填代理(与 Chromium 一致),不用上次结论 —— 这条改动只替换
// 「没有手填代理所以直连」那一种结果。
TEST_F(PacFixture, ManualSystemProxyStillWinsOverLastKnownResult) {
    pac_result = ResolvedProxy{kPacProxy, "windows-pac"};
    ProxyResolver r;
    r.init(auto_config());
    EXPECT_EQ(r.effective("https://www.so.com/").url, kPacProxy);

    pac_result = std::nullopt;
    const auto res = r.effective("https://www.so.com/");
    EXPECT_EQ(res.url, "http://manual.corp:8080");
    EXPECT_EQ(res.source, "windows-system");
}

// 场景:笔记本带回家,系统里还留着公司的脚本地址;脚本取不到,记住的公司代理也连不上。
// 期望:这次直连,且不置进程级回退(is_fallback_active 仍为 false);冷却期内不再探测
// 那个代理。回到公司、脚本求值成功后照常走代理。
// 回归防护:如果这里沿用「代理不通 → 进程级改直连」,Windows 上没有系统代理变化通知,
// 回到公司后要等用户 /proxy refresh 或重启才恢复。
TEST_F(PacFixture, UnreachableLastKnownProxyGoesDirectWithoutProcessFallback) {
    system = script_only_system();
    pac_result = ResolvedProxy{kPacProxy, "macos-pac"};
    ProxyResolver r;
    r.init(auto_config(/*probe=*/true));
    EXPECT_EQ(r.options_for("https://www.so.com/").resolved.url, kPacProxy);

    pac_result = std::nullopt;
    probe_by_host["pac-proxy.corp"] = TcpProbeReason::Timeout;
    const auto opts = r.options_for("https://www.so.com/");
    EXPECT_EQ(opts.resolved.url, "");
    EXPECT_FALSE(opts.proxies.has("https"));
    EXPECT_FALSE(r.is_fallback_active());

    const int probes = probe_calls.load();
    EXPECT_EQ(r.options_for("https://www.so.com/").resolved.url, "");
    EXPECT_EQ(probe_calls.load(), probes) << "冷却期内不应再探测记住的代理";

    probe_by_host.clear();
    pac_result = ResolvedProxy{kPacProxy, "macos-pac"};
    r.refresh();
    EXPECT_EQ(r.options_for("https://www.so.com/").resolved.url, kPacProxy);
}

// 场景:唤醒或换 Wi-Fi 之后(系统代理变化通知、/proxy refresh 都会清失败记忆并重新
// 求值),头一次求值又超时。
// 期望:refresh 不丢上次结论,仍走代理;设置页改了网络配置(reconfigure)才丢。
TEST_F(PacFixture, RefreshKeepsLastKnownResultsButConfigChangeForgetsThem) {
    system = script_only_system();
    pac_result = ResolvedProxy{kPacProxy, "macos-pac"};
    ProxyResolver r;
    r.init(auto_config());
    r.effective("https://www.so.com/");

    pac_result = std::nullopt;
    r.refresh();
    EXPECT_EQ(r.effective("https://www.so.com/").url, kPacProxy);

    auto changed = auto_config();
    changed.proxy_no_proxy = "localhost.corp";
    r.reconfigure(changed);
    const auto res = r.effective("https://www.so.com/");
    EXPECT_EQ(res.url, "");
    EXPECT_EQ(res.source, "none");
}

// 求值失败后多久再试。5 分钟是为了不让每个请求都等脚本服务器超时(只开「自动检测
// 设置」的家用电脑每次失败要等数秒);30 秒只给「写了脚本地址、头一次失败、没有任何
// 代理可退」这一种:此时只能直连,而写了脚本地址的网络里直连多半不通。连续第二次
// 失败回到 5 分钟 —— 笔记本带回家后脚本服务器一直不在,不能每半分钟等一次超时。
TEST(PacFailureRetryAfter, OnlyFirstFailureWithScriptAndNoFallbackRetriesSoon) {
    EXPECT_EQ(pac_failure_retry_after(/*has_script_url=*/true, /*has_fallback_proxy=*/false, 1),
              kPacFirstFailureRetryAfter);
    EXPECT_EQ(pac_failure_retry_after(true, false, 2), kPacFailureRetryAfter);
    EXPECT_EQ(pac_failure_retry_after(true, true, 1), kPacFailureRetryAfter);
    EXPECT_EQ(pac_failure_retry_after(false, false, 1), kPacFailureRetryAfter);
}
