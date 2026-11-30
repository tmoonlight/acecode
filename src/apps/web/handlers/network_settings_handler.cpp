#include "network_settings_handler.hpp"

#include <cctype>

namespace acecode::web {
namespace {

std::string trim_copy(const std::string& value) {
    std::size_t start = 0;
    while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start]))) ++start;
    std::size_t end = value.size();
    while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
    return value.substr(start, end - start);
}

} // namespace

nlohmann::json detected_system_proxy_json(const network::ResolvedProxy& detected) {
    if (!detected.pac_url.empty()) {
        return {{"kind", "pac"}, {"value", network::redact_credentials(detected.pac_url)},
                {"auto_detect", detected.pac_auto_detect}};
    }
    if (detected.pac_auto_detect) return {{"kind", "auto_detect"}, {"value", ""}};
    if (!detected.url.empty()) {
        return {{"kind", "proxy"}, {"value", network::redact_credentials(detected.url)},
                {"source", detected.source}};
    }
    return {{"kind", "none"}, {"value", ""}};
}

nlohmann::json network_settings_snapshot(const NetworkConfig& cfg,
                                         const network::ResolvedProxy& detected,
                                         const network::ProxyResolver::FallbackInfo& fallback) {
    return {
        {"mode", cfg.proxy_mode},
        {"proxy_url", network::redact_credentials(cfg.proxy_url)},
        {"no_proxy", cfg.proxy_no_proxy},
        {"detected", detected_system_proxy_json(detected)},
        {"fallback", {{"active", fallback.active},
                      {"original_url", fallback.original_url},
                      {"reason", fallback.reason}}},
    };
}

bool parse_network_settings_request(const nlohmann::json& body,
                                    const NetworkConfig& current,
                                    NetworkConfig& out,
                                    std::string& error_code) {
    if (!body.is_object()) {
        error_code = "invalid_body";
        return false;
    }
    NetworkConfig next = current;
    if (body.contains("mode")) {
        if (!body["mode"].is_string()) {
            error_code = "invalid_mode";
            return false;
        }
        const auto mode = body["mode"].get<std::string>();
        if (mode != "auto" && mode != "off" && mode != "manual") {
            error_code = "invalid_mode";
            return false;
        }
        next.proxy_mode = mode;
    }
    if (body.contains("proxy_url")) {
        if (!body["proxy_url"].is_string()) {
            error_code = "invalid_proxy_url";
            return false;
        }
        const auto url = trim_copy(body["proxy_url"].get<std::string>());
        const bool unchanged_redacted = !current.proxy_url.empty() &&
            url == network::redact_credentials(current.proxy_url);
        if (!unchanged_redacted) {
            if (!url.empty() && network::normalize_proxy_url(url).empty()) {
                error_code = "invalid_proxy_url";
                return false;
            }
            next.proxy_url = url;
        }
    }
    if (body.contains("no_proxy")) {
        if (!body["no_proxy"].is_string()) {
            error_code = "invalid_no_proxy";
            return false;
        }
        next.proxy_no_proxy = trim_copy(body["no_proxy"].get<std::string>());
    }
    // 与启动加载同一条规则:manual 没有地址的配置写下去,下次启动直接失败。
    if (next.proxy_mode == "manual" &&
        (next.proxy_url.empty() || network::normalize_proxy_url(next.proxy_url).empty())) {
        error_code = next.proxy_url.empty() ? "manual_requires_url" : "invalid_proxy_url";
        return false;
    }
    out = next;
    return true;
}

} // namespace acecode::web
