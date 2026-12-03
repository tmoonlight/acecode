#include "mac_proxy_settings.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

namespace acecode::network {

namespace {

std::string trimmed(const std::string& s) {
    const auto begin = s.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return "";
    const auto end = s.find_last_not_of(" \t\r\n");
    return s.substr(begin, end - begin + 1);
}

std::string lowered(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// 主机 + 端口 → 代理地址。SOCKS 用 socks5h:系统只支持 SOCKS5,域名交给代理解析
// (浏览器也是这样,Clash 这类按域名分流的代理依赖这一点)。主机不可用时返回空串。
std::string proxy_url_for(MacProxyEntry::Kind kind, const std::string& raw_host, int port) {
    std::string host = trimmed(raw_host);
    if (host.empty()) return "";
    const bool socks = kind == MacProxyEntry::Kind::Socks;
    if (port <= 0 || port > 65535) port = socks ? 1080 : 80;
    // IPv6 字面量要加方括号,否则端口前的冒号分不清。
    if (host.find(':') != std::string::npos && host.front() != '[') host = "[" + host + "]";
    return normalize_proxy_url(std::string(socks ? "socks5h://" : "http://") + host + ":" +
                               std::to_string(port));
}

std::string endpoint_url(const MacProxySettings::Endpoint& endpoint, MacProxyEntry::Kind kind) {
    if (!endpoint.enabled) return "";
    return proxy_url_for(kind, endpoint.host, endpoint.port);
}

} // namespace

ResolvedProxy resolve_mac_proxy_settings(const MacProxySettings& settings,
                                         const std::string& target_scheme) {
    const std::string scheme = lowered(target_scheme);
    const bool plain = scheme == "http" || scheme == "ws";

    ResolvedProxy out{"", "none"};
    std::string url = endpoint_url(plain ? settings.http : settings.https,
                                   MacProxyEntry::Kind::Http);
    if (url.empty()) url = endpoint_url(settings.socks, MacProxyEntry::Kind::Socks);
    if (!url.empty()) {
        out.url = std::move(url);
        out.source = "macos-system";
        for (const auto& raw : settings.exceptions) {
            std::string entry = lowered(trimmed(raw));
            if (!entry.empty()) out.bypass.push_back(std::move(entry));
        }
        if (settings.exclude_simple_hostnames) out.bypass.push_back("<local>");
    }
    out.pac_auto_detect = settings.auto_discovery;
    if (settings.pac_enabled) out.pac_url = trimmed(settings.pac_url);
    return out;
}

std::optional<ResolvedProxy> pick_mac_pac_proxy(const std::vector<MacProxyEntry>& entries) {
    if (entries.empty()) return ResolvedProxy{"", "macos-pac"};
    for (const auto& entry : entries) {
        if (entry.kind == MacProxyEntry::Kind::Direct) return ResolvedProxy{"", "macos-pac"};
        if (entry.kind == MacProxyEntry::Kind::Unsupported) continue;
        std::string url = proxy_url_for(entry.kind, entry.host, entry.port);
        if (!url.empty()) return ResolvedProxy{std::move(url), "macos-pac"};
    }
    return std::nullopt;
}

std::string mac_pac_query_url(const std::string& target_url) {
    const auto scheme_end = target_url.find("://");
    std::string scheme = scheme_end == std::string::npos ? "https"
                                                         : lowered(target_url.substr(0, scheme_end));
    if (scheme == "ws") scheme = "http";
    if (scheme == "wss") scheme = "https";

    std::string authority =
        scheme_end == std::string::npos ? target_url : target_url.substr(scheme_end + 3);
    const auto authority_end = authority.find_first_of("/?#");
    if (authority_end != std::string::npos) authority.resize(authority_end);
    // 去掉 user:pass@ —— 凭据不该交给代理脚本。
    const auto at = authority.rfind('@');
    if (at != std::string::npos) authority = authority.substr(at + 1);
    authority = trimmed(authority);
    if (authority.empty() || authority.front() == ':') return "";
    return scheme + "://" + lowered(authority) + "/";
}

} // namespace acecode::network
