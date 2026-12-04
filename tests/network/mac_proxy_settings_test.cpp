// 覆盖 openspec macos-system-proxy 里与系统接口无关的部分:
//   - 「系统设置 > 网络 > 代理」的内容 → 用哪个代理(resolve_mac_proxy_settings)
//   - PAC 求值结果 → 代理(pick_mac_pac_proxy)、交给求值器的网址(mac_pac_query_url)
//   - 例外列表的新写法:网段与通配(host_matches_no_proxy / host_matches_cidr)
//   - 系统设置变化后 ProxyResolver 重新探测
// 这些都是纯函数或用桩函数注入,在 Windows / Linux 上同样会跑;真正调用 macOS 系统
// 接口的用例在 proxy_resolver_mac_test.cpp(只在 macOS 编译)。

#include <gtest/gtest.h>

#include "config/config.hpp"
#include "network/mac_proxy_settings.hpp"
#include "network/proxy_resolver.hpp"
#include "network/tcp_probe.hpp"

#include <atomic>
#include <optional>
#include <string>
#include <vector>

using namespace acecode::network;

namespace {

// 代理软件(Clash / Surge 一类)打开「系统代理」后,系统设置里的典型内容:
// 三种代理都指向本机端口,例外列表是内网网段加几个域名。
MacProxySettings proxy_app_settings() {
    MacProxySettings s;
    s.http = {true, "127.0.0.1", 7890};
    s.https = {true, "127.0.0.1", 7890};
    s.socks = {true, "127.0.0.1", 7891};
    s.exceptions = {"192.168.0.0/16", "10.0.0.0/8", "127.0.0.1", "localhost", "*.local",
                    "Timestamp.Apple.com"};
    return s;
}

} // namespace

// 场景:用户开着代理软件的「系统代理」,ACECode 发 https 请求(模型、网页搜索)。
// 期望:用「安全网页代理」那一项,地址写成 http://主机:端口(代理本身是 HTTP 代理),
// 来源 macos-system;例外列表带进 bypass 并转成小写。
TEST(ResolveMacProxySettings, HttpsTargetUsesSecureWebProxy) {
    const auto res = resolve_mac_proxy_settings(proxy_app_settings(), "https");
    EXPECT_EQ(res.url, "http://127.0.0.1:7890");
    EXPECT_EQ(res.source, "macos-system");
    EXPECT_FALSE(res.uses_pac());
    ASSERT_EQ(res.bypass.size(), 6u);
    EXPECT_EQ(res.bypass[5], "timestamp.apple.com");
}

// 场景:系统里「网页代理」和「安全网页代理」填了不同的地址。
// 期望:按目标协议各用各的 —— http / ws 用网页代理,https / wss 用安全网页代理。
// 回归:如果不分协议一律取第一项,https 请求会被送进只接受明文 HTTP 的代理。
TEST(ResolveMacProxySettings, SchemePicksMatchingProxy) {
    MacProxySettings s;
    s.http = {true, "plain.corp", 8080};
    s.https = {true, "secure.corp", 8443};
    EXPECT_EQ(resolve_mac_proxy_settings(s, "http").url, "http://plain.corp:8080");
    EXPECT_EQ(resolve_mac_proxy_settings(s, "ws").url, "http://plain.corp:8080");
    EXPECT_EQ(resolve_mac_proxy_settings(s, "https").url, "http://secure.corp:8443");
    EXPECT_EQ(resolve_mac_proxy_settings(s, "WSS").url, "http://secure.corp:8443");
}

// 场景:用户只勾了「网页代理(HTTP)」,没勾「安全网页代理(HTTPS)」。
// 期望:https 请求直连 —— 浏览器也是这样,不会拿 HTTP 那一项去代理 https。
TEST(ResolveMacProxySettings, OnlyWebProxyLeavesHttpsDirect) {
    MacProxySettings s;
    s.http = {true, "plain.corp", 8080};
    const auto res = resolve_mac_proxy_settings(s, "https");
    EXPECT_EQ(res.url, "");
    EXPECT_EQ(res.source, "none");
    EXPECT_EQ(resolve_mac_proxy_settings(s, "http").url, "http://plain.corp:8080");
}

// 场景:系统里只配了 SOCKS 代理。
// 期望:所有协议都走它,写成 socks5h(系统只支持 SOCKS5,域名交给代理解析;
// 写成 socks5 的话域名在本机解析,按域名分流的代理会失效)。
TEST(ResolveMacProxySettings, SocksIsTheFallbackForEveryScheme) {
    MacProxySettings s;
    s.socks = {true, "127.0.0.1", 7891};
    EXPECT_EQ(resolve_mac_proxy_settings(s, "https").url, "socks5h://127.0.0.1:7891");
    EXPECT_EQ(resolve_mac_proxy_settings(s, "http").url, "socks5h://127.0.0.1:7891");
}

// 场景:用户关掉了代理软件的「系统代理」。系统只把开关置 0,主机和端口还留着。
// 期望:不用任何一项,结果是「系统未设置代理」。
// 回归:只看主机名是否为空会让关掉的代理继续生效,请求全部打到已经没人监听的端口。
TEST(ResolveMacProxySettings, DisabledEntriesAreIgnoredEvenWithHostLeftBehind) {
    MacProxySettings s = proxy_app_settings();
    s.http.enabled = s.https.enabled = s.socks.enabled = false;
    const auto res = resolve_mac_proxy_settings(s, "https");
    EXPECT_EQ(res.url, "");
    EXPECT_EQ(res.source, "none");
    EXPECT_TRUE(res.bypass.empty());
}

// 场景:系统没给端口(设置页端口留空),或者代理主机是 IPv6 地址。
// 期望:HTTP 代理默认 80、SOCKS 默认 1080(与 Chromium 相同);IPv6 字面量加方括号,
// 否则「地址里的冒号」和「端口前的冒号」分不开。开着开关但主机为空的项当作没配。
TEST(ResolveMacProxySettings, DefaultPortsIpv6AndEmptyHost) {
    MacProxySettings s;
    s.https = {true, "proxy.corp", 0};
    EXPECT_EQ(resolve_mac_proxy_settings(s, "https").url, "http://proxy.corp:80");

    s.https = {true, "  ", 8080};
    s.socks = {true, "::1", 0};
    EXPECT_EQ(resolve_mac_proxy_settings(s, "https").url, "socks5h://[::1]:1080");
}

// 场景:系统例外列表(「忽略这些主机与域的代理设置」)加上「不包括简单主机名」。
// 期望:列表里的每种写法都能让对应主机直连 —— 内网网段、通配域名、精确域名、
// 不带点的主机名;不在列表里的外网主机照常走代理。
TEST(ResolveMacProxySettings, ExceptionsBypassTheManualProxy) {
    MacProxySettings s = proxy_app_settings();
    s.exclude_simple_hostnames = true;
    const auto res = resolve_mac_proxy_settings(s, "https");
    ASSERT_FALSE(res.bypass.empty());
    EXPECT_EQ(res.bypass.back(), "<local>");

    EXPECT_TRUE(host_matches_no_proxy("192.168.3.20", res.bypass));
    EXPECT_TRUE(host_matches_no_proxy("10.1.2.3", res.bypass));
    EXPECT_TRUE(host_matches_no_proxy("printer.local", res.bypass));
    EXPECT_TRUE(host_matches_no_proxy("timestamp.apple.com", res.bypass));
    EXPECT_TRUE(host_matches_no_proxy("buildbox", res.bypass));
    EXPECT_FALSE(host_matches_no_proxy("api.openai.com", res.bypass));
    EXPECT_FALSE(host_matches_no_proxy("11.1.2.3", res.bypass));
}

// 场景:企业用「自动代理配置」下发 PAC 地址,同时也可能手填了代理。
// 期望:PAC 地址进 pac 字段(由调用方按网址求值),手填代理留作求值失败后的退回值。
TEST(ResolveMacProxySettings, PacUrlIsCarriedWithManualProxyAsFallback) {
    MacProxySettings s = proxy_app_settings();
    s.pac_enabled = true;
    s.pac_url = " http://pac.corp/proxy.pac ";
    const auto res = resolve_mac_proxy_settings(s, "https");
    EXPECT_TRUE(res.uses_pac());
    EXPECT_EQ(res.pac_url, "http://pac.corp/proxy.pac");
    EXPECT_FALSE(res.pac_auto_detect);
    EXPECT_EQ(res.url, "http://127.0.0.1:7890");
}

// 场景:用户关掉了「自动代理配置」,系统仍留着上次填的 PAC 地址;或者只开了
// 「自动发现代理」。
// 期望:关着的 PAC 地址不用;自动发现单独记成 pac_auto_detect。
TEST(ResolveMacProxySettings, PacSwitchOffIgnoresLeftoverUrlAndAutoDiscoveryIsSeparate) {
    MacProxySettings s;
    s.pac_url = "http://pac.corp/proxy.pac";
    EXPECT_FALSE(resolve_mac_proxy_settings(s, "https").uses_pac());

    s.auto_discovery = true;
    const auto res = resolve_mac_proxy_settings(s, "https");
    EXPECT_TRUE(res.pac_auto_detect);
    EXPECT_EQ(res.pac_url, "");
    EXPECT_EQ(res.url, "");
}

// 场景:公司网络常见的一种设置 —— 只开「自动代理配置」(脚本地址是明文 http、真实主机名),
// 没有任何手填代理,例外列表里只有一个 `*`(管理端下发的配置里常带)。
// 期望:脚本地址原样交给 PAC 求值;例外列表只管手填代理,没有手填代理时不带出来,
// 否则 `*` 会让所有请求直连、连不上外网。
// 回归:这一种形状在 mac 实机上出现过,此前的用例都带着手填代理。
TEST(ResolveMacProxySettings, PacOnlyWithCatchAllExceptionKeepsThePacScript) {
    MacProxySettings s;
    s.pac_enabled = true;
    s.pac_url = "http://proxy.corp.example/proxy.pac";
    s.exceptions = {"*"};
    const auto res = resolve_mac_proxy_settings(s, "https");
    EXPECT_EQ(res.url, "");
    EXPECT_EQ(res.source, "none");
    EXPECT_EQ(res.pac_url, "http://proxy.corp.example/proxy.pac");
    EXPECT_TRUE(res.uses_pac());
    EXPECT_TRUE(res.bypass.empty()) << "没有手填代理时例外列表不生效";
}

// 场景:PAC 脚本返回 "PROXY a:3128; PROXY b:3129; DIRECT",系统把它拆成一个列表。
// 期望:取第一条能用的;HTTP 类型写成 http://,SOCKS 写成 socks5h://;来源 macos-pac。
TEST(PickMacPacProxy, TakesFirstUsableEntry) {
    using Kind = MacProxyEntry::Kind;
    const auto http = pick_mac_pac_proxy({{Kind::Http, "a.corp", 3128},
                                          {Kind::Http, "b.corp", 3129},
                                          {Kind::Direct, "", 0}});
    ASSERT_TRUE(http.has_value());
    EXPECT_EQ(http->url, "http://a.corp:3128");
    EXPECT_EQ(http->source, "macos-pac");

    const auto socks = pick_mac_pac_proxy({{Kind::Socks, "127.0.0.1", 1081}});
    ASSERT_TRUE(socks.has_value());
    EXPECT_EQ(socks->url, "socks5h://127.0.0.1:1081");
}

// 场景:脚本对内网主机返回 DIRECT,或者系统给了一个空列表。
// 期望:都是直连(url 为空)且算「求值成功」—— 这是脚本的明确结论,调用方不能再
// 退回手填代理(内网主机经外网代理必然失败)。
TEST(PickMacPacProxy, DirectAndEmptyListMeanDirect) {
    using Kind = MacProxyEntry::Kind;
    const auto direct = pick_mac_pac_proxy({{Kind::Direct, "", 0}, {Kind::Http, "a.corp", 3128}});
    ASSERT_TRUE(direct.has_value());
    EXPECT_EQ(direct->url, "");
    EXPECT_EQ(direct->source, "macos-pac");

    const auto empty = pick_mac_pac_proxy({});
    ASSERT_TRUE(empty.has_value());
    EXPECT_EQ(empty->url, "");
}

// 场景:列表里先是认不出的类型(比如又指向另一个 PAC 脚本)或缺主机名的条目。
// 期望:跳过它们继续往后找;一条能用的都没有时返回 nullopt,让调用方退回手填代理,
// 而不是当成直连把企业内网的请求直接发出去。
TEST(PickMacPacProxy, SkipsUnusableEntriesAndFailsWhenNoneUsable) {
    using Kind = MacProxyEntry::Kind;
    const auto later = pick_mac_pac_proxy({{Kind::Unsupported, "x", 1},
                                           {Kind::Http, "", 3128},
                                           {Kind::Http, "b.corp", 3129}});
    ASSERT_TRUE(later.has_value());
    EXPECT_EQ(later->url, "http://b.corp:3129");

    EXPECT_FALSE(pick_mac_pac_proxy({{Kind::Unsupported, "x", 1}, {Kind::Http, " ", 80}})
                     .has_value());
}

// 场景:网页搜索的请求地址里带着搜索词,要交给系统的 PAC 求值器。
// 期望:只给 协议://主机[:端口]/ —— 路径、查询串、账号密码都不外传(PAC 脚本按主机
// 做决定,Chromium 对 https 网址也是这样裁的);ws / wss 换成 http / https,因为系统
// 求值器不认 WebSocket 网址。
TEST(MacPacQueryUrl, KeepsOnlySchemeHostAndPort) {
    EXPECT_EQ(mac_pac_query_url("https://www.so.com/s?q=secret+words"), "https://www.so.com/");
    EXPECT_EQ(mac_pac_query_url("http://Example.COM:8080/a/b#frag"), "http://example.com:8080/");
    EXPECT_EQ(mac_pac_query_url("https://user:pw@api.corp/v1"), "https://api.corp/");
    EXPECT_EQ(mac_pac_query_url("wss://stream.example/ws"), "https://stream.example/");
    EXPECT_EQ(mac_pac_query_url("ws://stream.example:9000/ws"), "http://stream.example:9000/");
    EXPECT_EQ(mac_pac_query_url("https://[::1]:8443/x"), "https://[::1]:8443/");
    EXPECT_EQ(mac_pac_query_url("api.corp/v1"), "https://api.corp/");
    EXPECT_EQ(mac_pac_query_url("https:///nohost"), "");
    EXPECT_EQ(mac_pac_query_url(""), "");
}

// 场景:例外列表里的网段写法。macOS 默认带 `169.254/16`(省略后两段),用户常填
// `10.0.0.0/8`、`192.168.0.0/16`,IPv6 用 `fd00::/8`。
// 期望:目标主机本身是这个网段里的 IP 字面量时命中;省略的段按 0 补齐。
// 回归:Chromium 把 `169.254/16` 解析成 169.0.0.254/16(错的网段),靠别的规则兜住;
// 这里要解析成 169.254.0.0/16。
TEST(HostMatchesCidr, MatchesIpLiteralsInsideTheBlock) {
    EXPECT_TRUE(host_matches_cidr("10.200.3.4", "10.0.0.0/8"));
    EXPECT_FALSE(host_matches_cidr("11.0.0.1", "10.0.0.0/8"));
    EXPECT_TRUE(host_matches_cidr("169.254.10.20", "169.254/16"));
    EXPECT_FALSE(host_matches_cidr("169.0.0.254", "169.254/16"));
    EXPECT_TRUE(host_matches_cidr("10.9.9.9", "10/8"));
    // 前缀长度不是 8 的倍数:172.16.0.0/12 覆盖 172.16.x.x ~ 172.31.x.x。
    EXPECT_TRUE(host_matches_cidr("172.31.255.1", "172.16.0.0/12"));
    EXPECT_FALSE(host_matches_cidr("172.32.0.1", "172.16.0.0/12"));
    EXPECT_TRUE(host_matches_cidr("8.8.8.8", "0.0.0.0/0"));
    EXPECT_TRUE(host_matches_cidr("fd12:3456::1", "fd00::/8"));
    EXPECT_TRUE(host_matches_cidr("[fd12:3456::1]", "fd00::/8"));
    EXPECT_FALSE(host_matches_cidr("2001:db8::1", "fd00::/8"));
}

// 场景:目标是域名(哪怕它解析到这个网段),或者网段写法不合法。
// 期望:都不命中。不做 DNS 解析是有意的(与浏览器相同):解析会拖慢每个请求,
// 而且代理环境下本机往往解析不了外部域名。IPv4 网段也不匹配 IPv6 地址。
TEST(HostMatchesCidr, DomainsAndMalformedBlocksNeverMatch) {
    EXPECT_FALSE(host_matches_cidr("intranet.corp", "10.0.0.0/8"));
    EXPECT_FALSE(host_matches_cidr("::1", "10.0.0.0/8"));
    EXPECT_FALSE(host_matches_cidr("10.0.0.1", "10.0.0.0/33"));
    EXPECT_FALSE(host_matches_cidr("10.0.0.1", "10.0.0.0/"));
    EXPECT_FALSE(host_matches_cidr("10.0.0.1", "/8"));
    EXPECT_FALSE(host_matches_cidr("10.0.0.1", "10.0.0.0.0/8"));
    EXPECT_FALSE(host_matches_cidr("10.0.0.1", "10.300/8"));
    EXPECT_FALSE(host_matches_cidr("10.0.0.1", "ten/8"));
    EXPECT_FALSE(host_matches_cidr("10.0.0.1", "10.0.0.0/x"));
    EXPECT_FALSE(host_matches_cidr("", "10.0.0.0/8"));
}

// 场景:例外列表(以及 NO_PROXY、Windows 的「不使用代理的地址」)里的网段与通配写法。
// 期望:网段条目只按 IP 字面量匹配;带 `*` 的条目按通配匹配整个主机名。
// 这两类条目以前在列表里完全不起作用(只会被拿去做精确 / 后缀比较)。
TEST(NoProxy, CidrAndWildcardEntries) {
    const std::vector<std::string> list = {"100.64.0.0/10", "192.0.2.*", "*-dev.corp.com",
                                           "git*"};
    EXPECT_TRUE(host_matches_no_proxy("100.100.1.1", list));
    EXPECT_FALSE(host_matches_no_proxy("100.128.0.1", list));
    EXPECT_TRUE(host_matches_no_proxy("192.0.2.77", list));
    EXPECT_FALSE(host_matches_no_proxy("192.0.3.77", list));
    EXPECT_TRUE(host_matches_no_proxy("api-dev.corp.com", list));
    EXPECT_FALSE(host_matches_no_proxy("api-dev.corp.com.evil.test", list));
    EXPECT_TRUE(host_matches_no_proxy("GitLab.corp", list));
    EXPECT_FALSE(host_matches_no_proxy("mygit.corp", list));
}

namespace {

// 「系统设置」「设置变没变」「代理端口通不通」都用桩函数,析构时恢复默认。
class SystemProxyChangeFixture : public ::testing::Test {
protected:
    ResolvedProxy system{"", "none"};
    std::atomic<bool> changed{false};
    std::atomic<int> change_polls{0};
    std::atomic<int> detect_calls{0};
    std::atomic<int> pac_calls{0};
    std::optional<ResolvedProxy> pac_result;
    TcpProbeReason probe_reason = TcpProbeReason::Ok;

    void SetUp() override {
        set_auto_detect_for_testing([this](const acecode::NetworkConfig&, const std::string&) {
            ++detect_calls;
            return system;
        });
        set_system_proxy_change_for_testing([this] {
            ++change_polls;
            return changed.exchange(false);
        });
        set_system_pac_for_testing([this](bool, const std::string&, const std::string&) {
            ++pac_calls;
            return pac_result;
        });
        set_tcp_probe_for_testing([this](const std::string&, int, int) {
            return TcpProbeResult{probe_reason, ""};
        });
    }
    void TearDown() override {
        set_auto_detect_for_testing(nullptr);
        set_system_proxy_change_for_testing(nullptr);
        set_system_pac_for_testing(nullptr);
        set_tcp_probe_for_testing(nullptr);
    }

    static acecode::NetworkConfig auto_config(bool probe = false) {
        acecode::NetworkConfig cfg;
        cfg.proxy_mode = "auto";
        cfg.proxy_probe_enabled = probe;
        return cfg;
    }
};

} // namespace

// 场景:ACECode 启动时系统没开代理,之后用户才打开代理软件的「系统代理」。
// 期望:不用重启、不用 /proxy refresh,下一个请求就走新代理。没有变化通知时
// 仍然用缓存,不重复读系统设置。
TEST_F(SystemProxyChangeFixture, ProxyTurnedOnAfterStartupIsPickedUp) {
    ProxyResolver r;
    r.init(auto_config());
    EXPECT_EQ(r.effective("https://api.example.com/").url, "");
    EXPECT_EQ(r.effective("https://api.example.com/").url, "");
    EXPECT_EQ(detect_calls.load(), 1) << "设置没变时只探测一次";

    system = ResolvedProxy{"http://127.0.0.1:7890", "macos-system"};
    changed = true;
    const auto res = r.effective("https://api.example.com/");
    EXPECT_EQ(res.url, "http://127.0.0.1:7890");
    EXPECT_EQ(res.source, "macos-system");
    EXPECT_EQ(detect_calls.load(), 2);
}

// 场景:启动时系统代理指向本机端口,但代理软件还没起来 —— 探测不通,整个进程改成
// 直连(auto-fallback)。随后用户启动代理软件,系统代理设置跟着刷新了一次。
// 期望:回退状态被清掉并重新探测,请求走代理。
// 回归:只丢探测缓存、不清回退状态的话,进程会一直直连到重启。
TEST_F(SystemProxyChangeFixture, ChangeClearsUnreachableFallback) {
    system = ResolvedProxy{"http://127.0.0.1:7890", "macos-system"};
    probe_reason = TcpProbeReason::Refused;
    ProxyResolver r;
    r.init(auto_config(/*probe=*/true));
    EXPECT_EQ(r.options_for("https://api.example.com/").resolved.source, "auto-fallback");
    ASSERT_TRUE(r.is_fallback_active());

    probe_reason = TcpProbeReason::Ok;
    EXPECT_EQ(r.options_for("https://api.example.com/").resolved.source, "auto-fallback")
        << "没有变化通知时回退是粘性的";

    changed = true;
    const auto opts = r.options_for("https://api.example.com/");
    EXPECT_EQ(opts.resolved.url, "http://127.0.0.1:7890");
    EXPECT_FALSE(r.is_fallback_active());
}

// 场景:公司 PAC 服务器一时不通,失败被记住 5 分钟;这期间用户换了网络(系统代理
// 设置随之变化)。
// 期望:失败记忆作废,下一个请求重新求值 PAC。
TEST_F(SystemProxyChangeFixture, ChangeClearsRememberedPacFailure) {
    system = ResolvedProxy{"", "none"};
    system.pac_url = "http://pac.corp/proxy.pac";
    ProxyResolver r;
    r.init(auto_config());
    r.effective("https://www.so.com/");
    r.effective("https://www.so.com/");
    ASSERT_EQ(pac_calls.load(), 1) << "失败记忆期内不再求值";

    pac_result = ResolvedProxy{"http://pac-proxy.corp:3128", "macos-pac"};
    changed = true;
    EXPECT_EQ(r.effective("https://www.so.com/").url, "http://pac-proxy.corp:3128");
    EXPECT_EQ(pac_calls.load(), 2);
}

// 场景:用户在 ACECode 里把代理设成「手动」或「关闭」。
// 期望:系统设置怎么变都不影响结果,也不去消费那次变化通知(留给以后切回「自动」)。
TEST_F(SystemProxyChangeFixture, ManualAndOffModesIgnoreSystemChanges) {
    acecode::NetworkConfig cfg;
    cfg.proxy_mode = "manual";
    cfg.proxy_url = "http://manual.corp:8080";
    cfg.proxy_probe_enabled = false;
    ProxyResolver r;
    r.init(cfg);
    changed = true;
    EXPECT_EQ(r.effective("https://api.example.com/").url, "http://manual.corp:8080");

    cfg.proxy_mode = "off";
    r.init(cfg);
    EXPECT_EQ(r.effective("https://api.example.com/").source, "mode=off");
    EXPECT_EQ(change_polls.load(), 0);
    EXPECT_TRUE(changed.load());
}

// 场景:用户在会话里 /proxy off,期间系统代理变了,之后 /proxy reset。
// 期望:override 生效时不处理变化;reset 之后的第一个请求按新的系统设置来,而不是
// override 之前缓存的旧代理。
TEST_F(SystemProxyChangeFixture, ChangeDuringSessionOverrideIsAppliedAfterReset) {
    system = ResolvedProxy{"http://old.corp:8080", "macos-system"};
    ProxyResolver r;
    r.init(auto_config());
    EXPECT_EQ(r.effective("https://api.example.com/").url, "http://old.corp:8080");

    r.set_session_override_off();
    system = ResolvedProxy{"http://new.corp:8080", "macos-system"};
    changed = true;
    EXPECT_EQ(r.effective("https://api.example.com/").source, "session-override:off");
    EXPECT_TRUE(changed.load()) << "override 期间不消费变化通知";

    r.reset_session_override();
    EXPECT_EQ(r.effective("https://api.example.com/").url, "http://new.corp:8080");
}

// 场景:同上那种设置(只有 PAC,例外列表是 `*`),脚本给外网地址返回公司代理。
// 期望:请求走脚本给的代理;系统例外列表里的 `*` 不会把请求变成直连。
TEST_F(SystemProxyChangeFixture, PacOnlySettingsWithCatchAllExceptionUseThePacProxy) {
    MacProxySettings settings;
    settings.pac_enabled = true;
    settings.pac_url = "http://proxy.corp.example/proxy.pac";
    settings.exceptions = {"*"};
    system = resolve_mac_proxy_settings(settings, "https");
    pac_result = ResolvedProxy{"http://gateway.corp.example:8080", "macos-pac"};

    ProxyResolver r;
    r.init(auto_config());
    const auto res = r.effective("https://www.so.com/");
    EXPECT_EQ(res.url, "http://gateway.corp.example:8080");
    EXPECT_EQ(res.source, "macos-pac");
    EXPECT_EQ(pac_calls.load(), 1);
}
