// 覆盖 src/apps/web/handlers/network_settings_handler.cpp(设置 > 配置「网络代理」,
// openspec enterprise-system-proxy)的纯函数:
//   1. GET 快照把密码换成 ***,系统检测结果按 pac / auto_detect / proxy / none 归类
//   2. PUT 的 patch 语义、模式与地址校验、manual 必须有可用地址
//   3. 页面原样保存脱敏地址时保留原密码

#include <gtest/gtest.h>

#include "web/handlers/network_settings_handler.hpp"

#include <string>

using acecode::NetworkConfig;
using acecode::network::ProxyResolver;
using acecode::network::ResolvedProxy;
using acecode::web::detected_system_proxy_json;
using acecode::web::network_settings_snapshot;
using acecode::web::parse_network_settings_request;

// 场景:手动代理地址里带了用户名密码。
// 期望:GET 响应只给脱敏地址,密码不出现在页面上。
TEST(NetworkSettingsHandler, SnapshotRedactsPassword) {
    NetworkConfig cfg;
    cfg.proxy_mode = "manual";
    cfg.proxy_url = "http://alice:secret@proxy.corp:8080";
    const auto snap = network_settings_snapshot(cfg, ResolvedProxy{"", "none"},
                                                ProxyResolver::FallbackInfo{});
    EXPECT_EQ(snap.at("mode"), "manual");
    EXPECT_EQ(snap.at("proxy_url"), "http://alice:***@proxy.corp:8080");
    EXPECT_EQ(snap.dump().find("secret"), std::string::npos);
    EXPECT_FALSE(snap.at("fallback").at("active").get<bool>());
}

// 场景:「跟随系统」那一行要说明系统里配了什么。
// 期望:有脚本地址 → pac(优先于手填代理,因为实际按脚本走);只开自动检测 →
// auto_detect;只有手填代理 → proxy(脱敏);什么都没有 → none。
TEST(NetworkSettingsHandler, DetectedSystemProxyKinds) {
    ResolvedProxy pac{"http://manual.corp:8080", "windows-system", {}, true,
                      "http://wpad.corp/proxy.pac"};
    EXPECT_EQ(detected_system_proxy_json(pac).at("kind"), "pac");
    EXPECT_EQ(detected_system_proxy_json(pac).at("value"), "http://wpad.corp/proxy.pac");

    ResolvedProxy auto_only{"", "none"};
    auto_only.pac_auto_detect = true;
    EXPECT_EQ(detected_system_proxy_json(auto_only).at("kind"), "auto_detect");

    ResolvedProxy manual{"http://bob:pw@manual.corp:8080", "windows-system"};
    const auto manual_json = detected_system_proxy_json(manual);
    EXPECT_EQ(manual_json.at("kind"), "proxy");
    EXPECT_EQ(manual_json.at("value"), "http://bob:***@manual.corp:8080");

    EXPECT_EQ(detected_system_proxy_json(ResolvedProxy{"", "none"}).at("kind"), "none");
}

// 场景:设置页切换到手动并填 SOCKS5 地址;再只改「不走代理的地址」。
// 期望:按 patch 合并,未提交的字段沿用当前值;两端空白被去掉。
TEST(NetworkSettingsHandler, PatchSemantics) {
    NetworkConfig current;
    NetworkConfig out;
    std::string code;
    ASSERT_TRUE(parse_network_settings_request(
        {{"mode", "manual"}, {"proxy_url", "  socks5://10.0.0.2:1080 "}}, current, out, code))
        << code;
    EXPECT_EQ(out.proxy_mode, "manual");
    EXPECT_EQ(out.proxy_url, "socks5://10.0.0.2:1080");

    NetworkConfig next;
    ASSERT_TRUE(parse_network_settings_request({{"no_proxy", " .corp , localhost "}}, out,
                                               next, code)) << code;
    EXPECT_EQ(next.proxy_mode, "manual");
    EXPECT_EQ(next.proxy_url, "socks5://10.0.0.2:1080");
    EXPECT_EQ(next.proxy_no_proxy, ".corp , localhost");
}

// 场景:页面拿到的是脱敏地址,用户只改了模式又改回手动,原样把 *** 地址提交回来。
// 期望:保留原密码,不能把密码改成 ***。回归保护:凭据「只回脱敏值」的接口都要这样处理。
TEST(NetworkSettingsHandler, RedactedUrlKeepsStoredPassword) {
    NetworkConfig current;
    current.proxy_mode = "off";
    current.proxy_url = "http://alice:secret@proxy.corp:8080";
    NetworkConfig out;
    std::string code;
    ASSERT_TRUE(parse_network_settings_request(
        {{"mode", "manual"}, {"proxy_url", "http://alice:***@proxy.corp:8080"}}, current, out,
        code)) << code;
    EXPECT_EQ(out.proxy_url, "http://alice:secret@proxy.corp:8080");
}

// 场景:各种不合法的提交。
// 期望:返回对应错误码,out 不变 —— 尤其 manual 没有地址:写进 config.json 下次启动就会
// 失败(load_config 的同一条规则)。
TEST(NetworkSettingsHandler, RejectsInvalidRequests) {
    NetworkConfig current;
    NetworkConfig out;
    out.proxy_no_proxy = "sentinel";
    std::string code;

    EXPECT_FALSE(parse_network_settings_request(nlohmann::json::array(), current, out, code));
    EXPECT_EQ(code, "invalid_body");
    EXPECT_FALSE(parse_network_settings_request({{"mode", "system"}}, current, out, code));
    EXPECT_EQ(code, "invalid_mode");
    EXPECT_FALSE(parse_network_settings_request({{"mode", "manual"}}, current, out, code));
    EXPECT_EQ(code, "manual_requires_url");
    EXPECT_FALSE(parse_network_settings_request(
        {{"mode", "manual"}, {"proxy_url", "ftp://proxy:21"}}, current, out, code));
    EXPECT_EQ(code, "invalid_proxy_url");
    EXPECT_FALSE(parse_network_settings_request({{"proxy_url", 8080}}, current, out, code));
    EXPECT_EQ(code, "invalid_proxy_url");
    EXPECT_FALSE(parse_network_settings_request({{"no_proxy", false}}, current, out, code));
    EXPECT_EQ(code, "invalid_no_proxy");
    EXPECT_EQ(out.proxy_no_proxy, "sentinel") << "失败时 out 不能被改写";
}

// 场景:从手动切回「跟随系统」。
// 期望:允许,且保留之前填的地址(再切回手动时不用重填)。
TEST(NetworkSettingsHandler, SwitchingAwayFromManualKeepsUrl) {
    NetworkConfig current;
    current.proxy_mode = "manual";
    current.proxy_url = "http://proxy.corp:8080";
    NetworkConfig out;
    std::string code;
    ASSERT_TRUE(parse_network_settings_request({{"mode", "auto"}}, current, out, code)) << code;
    EXPECT_EQ(out.proxy_mode, "auto");
    EXPECT_EQ(out.proxy_url, "http://proxy.corp:8080");
}
