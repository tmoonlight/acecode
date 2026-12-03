#pragma once

// macOS 系统代理的纯逻辑部分(openspec macos-system-proxy)。
//
// 「系统设置 > 网络 > 代理」读出来的内容先落成这里的结构,再由纯函数决定用哪个
// 代理。读系统接口的代码在 proxy_resolver_mac.cpp(只在 macOS 编译);本文件不碰
// 任何系统接口,所有平台都编译,单测可以在 Windows / Linux 上直接构造各种设置。

#include "proxy_resolver.hpp"

#include <optional>
#include <string>
#include <vector>

namespace acecode::network {

// 系统设置里的一份代理配置。字段名对应设置页上的各项。
struct MacProxySettings {
    struct Endpoint {
        bool enabled = false;
        std::string host;
        int port = 0; // 0 = 系统没给端口,用该类型的默认端口
    };
    Endpoint http;  // 网页代理(HTTP)
    Endpoint https; // 安全网页代理(HTTPS)
    Endpoint socks; // SOCKS 代理
    bool pac_enabled = false; // 自动代理配置
    std::string pac_url;
    bool auto_discovery = false; // 自动发现代理
    std::vector<std::string> exceptions; // 忽略这些主机与域的代理设置
    bool exclude_simple_hostnames = false; // 不包括简单主机名
};

// 把系统设置折成 auto_detect() 的返回值。target_scheme 是目标网址的 scheme。
//
// 手填代理的选法与浏览器一致(Chromium proxy_config_service_mac.cc):https / wss
// 目标只看「安全网页代理」,http / ws 目标只看「网页代理」,没有对应项时用 SOCKS;
// 只填了网页代理时 https 请求是直连,不会借用它。开关关着的项即使留着主机名也不用
// (系统在关掉开关后仍保留上次填的地址)。
//
// 「自动代理配置」「自动发现代理」记进结果的 pac 字段,手填代理是它们求值失败后的
// 退回值。例外列表进 bypass,只作用于手填代理。
ResolvedProxy resolve_mac_proxy_settings(const MacProxySettings& settings,
                                         const std::string& target_scheme);

// 系统给出的一条代理(PAC 求值结果里的一项)。
struct MacProxyEntry {
    enum class Kind { Direct, Http, Socks, Unsupported };
    Kind kind = Kind::Unsupported;
    std::string host;
    int port = 0;
};

// PAC 求值结果 → 代理。按顺序取第一条能用的:Direct 是直连(url 为空);空列表也当
// 直连(与 Chromium 相同);有条目但没有一条能用时返回 nullopt,调用方退回手填代理。
// 来源一律是 "macos-pac"。
std::optional<ResolvedProxy> pick_mac_pac_proxy(const std::vector<MacProxyEntry>& entries);

// 交给系统 PAC 求值器的网址:只留 scheme://host[:port]/,路径和查询串(里面有搜索
// 词)不外传;ws / wss 换成 http / https(系统求值器不认 WebSocket 网址)。
// 解析不出主机时返回空串。
std::string mac_pac_query_url(const std::string& target_url);

} // namespace acecode::network
