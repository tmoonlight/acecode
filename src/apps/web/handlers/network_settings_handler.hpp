#pragma once

// 设置 > 配置「网络代理」的 REST 纯函数层(openspec enterprise-system-proxy):GET 快照
// 与 PUT 解析。读系统代理、落盘、让代理解析器生效在 routes_network.cpp。

#include "config/config.hpp"
#include "network/proxy_resolver.hpp"

#include <nlohmann/json.hpp>

#include <string>

namespace acecode::web {

// 系统里检测到的代理,只给「跟随系统」那一行用:
//   kind = "pac"(有设置脚本地址,value 为地址)/ "auto_detect"(只开了自动检测)/
//          "proxy"(手填代理或环境变量,value 为脱敏后的地址)/ "none"
nlohmann::json detected_system_proxy_json(const network::ResolvedProxy& detected);

// GET /api/config/network 的响应体:{mode, proxy_url(密码换成 ***), no_proxy,
// detected, fallback:{active, original_url, reason}}。
nlohmann::json network_settings_snapshot(const NetworkConfig& cfg,
                                         const network::ResolvedProxy& detected,
                                         const network::ProxyResolver::FallbackInfo& fallback);

// 解析 PUT body(patch 语义:缺省键沿用 current)。失败时 out 不变,error_code 是
// invalid_body / invalid_mode / invalid_proxy_url / manual_requires_url /
// invalid_no_proxy 之一,前端据此显示文案。收到与 current.proxy_url 脱敏结果相同的
// 地址时保留原值(GET 只给脱敏地址,原样保存不能把密码改成 ***)。
bool parse_network_settings_request(const nlohmann::json& body,
                                    const NetworkConfig& current,
                                    NetworkConfig& out,
                                    std::string& error_code);

} // namespace acecode::web
