// 覆盖出站 HTTPS 的证书策略(openspec permissive-outbound-tls):所有 cpr 调用点共用
// network::build_ssl_options(),它交出的选项不校验服务器证书、不核对主机名。
//
// 背景:macOS / Linux 版内置的 libcurl 用 OpenSSL,只认随系统带的 CA 包;公司网关做
// TLS 中间人重签证书、内网站点用自签名或私有 CA 时,网页搜索、天气等请求全部失败在
// "unable to get local issuer certificate (20)"。ACECode 与内嵌浏览器同一口径,一律
// 放行,没有开关。

#include <gtest/gtest.h>

#include "network/proxy_resolver.hpp"

using acecode::network::ProxyOptions;
using acecode::network::build_ssl_options;

// 场景:任意一个出站请求向网络层要 TLS 选项(直连)。
// 期望:证书链与主机名校验都关闭,吊销检查保持关闭(Windows 上吊销服务器经常不可达),
// 也不指定 CA 包 —— 校验已经关了,CA 包没有意义。
// 回归:如果有人把校验改回开启,只配了公司根证书到系统钥匙串的 macOS 内网用户会再次
// 遇到全部搜索 / 天气请求证书失败。
TEST(OutboundTls, SslOptionsDoNotVerifyTheServerCertificate) {
    const cpr::SslOptions ssl = build_ssl_options(ProxyOptions{});
    EXPECT_FALSE(ssl.verify_peer);
    EXPECT_FALSE(ssl.verify_host);
    EXPECT_FALSE(ssl.verify_status);
#if SUPPORT_SSL_NO_REVOKE
    EXPECT_TRUE(ssl.ssl_no_revoke);
#endif
    EXPECT_TRUE(ssl.ca_info.empty());
    EXPECT_TRUE(ssl.ca_path.empty());
}

// 场景:请求经代理发出(公司网关就是代理本身)。
// 期望:与直连完全相同 —— 策略不因是否走代理而变,否则 PAC 对内网主机返回 DIRECT 时
// 自签名的内网站点仍然打不开。
TEST(OutboundTls, SslOptionsAreTheSameThroughAProxy) {
    ProxyOptions proxied;
    proxied.resolved.url = "http://proxy.corp:8080";
    proxied.proxies = cpr::Proxies{{"http", "http://proxy.corp:8080"},
                                   {"https", "http://proxy.corp:8080"}};
    const cpr::SslOptions ssl = build_ssl_options(proxied);
    EXPECT_FALSE(ssl.verify_peer);
    EXPECT_FALSE(ssl.verify_host);
}
