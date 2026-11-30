#include "network_config.hpp"

#include "utils/logger.hpp"

namespace acecode {

bool read_network_config(const nlohmann::json& root, NetworkConfig& cfg, std::string& error) {
    const auto found = root.find("network");
    if (found == root.end() || !found->is_object()) return true;
    const auto& nj = *found;
    if (nj.contains("proxy_mode") && nj["proxy_mode"].is_string()) {
        std::string mode = nj["proxy_mode"].get<std::string>();
        if (mode != "auto" && mode != "off" && mode != "manual") {
            error = "network.proxy_mode is invalid; expected one of: auto, off, manual";
            return false;
        }
        cfg.proxy_mode = std::move(mode);
    }
    if (nj.contains("proxy_url") && nj["proxy_url"].is_string())
        cfg.proxy_url = nj["proxy_url"].get<std::string>();
    if (nj.contains("proxy_no_proxy") && nj["proxy_no_proxy"].is_string())
        cfg.proxy_no_proxy = nj["proxy_no_proxy"].get<std::string>();
    if (nj.contains("proxy_probe_enabled") && nj["proxy_probe_enabled"].is_boolean())
        cfg.proxy_probe_enabled = nj["proxy_probe_enabled"].get<bool>();
    if (nj.contains("proxy_probe_timeout_ms") && nj["proxy_probe_timeout_ms"].is_number_integer()) {
        const int raw = nj["proxy_probe_timeout_ms"].get<int>();
        int clamped = raw;
        if (clamped < 200) clamped = 200;
        if (clamped > 10000) clamped = 10000;
        if (clamped != raw) {
            LOG_WARN("[config] network.proxy_probe_timeout_ms=" + std::to_string(raw) +
                     " out of [200, 10000], clamped to " + std::to_string(clamped));
        }
        cfg.proxy_probe_timeout_ms = clamped;
    }
    if (cfg.proxy_mode == "manual" && cfg.proxy_url.empty()) {
        error = "network.proxy_mode='manual' requires non-empty network.proxy_url";
        return false;
    }
    return true;
}

void write_network_config(nlohmann::json& root, const NetworkConfig& cfg) {
    const NetworkConfig defaults;
    nlohmann::json nj = nlohmann::json::object();
    if (cfg.proxy_mode != defaults.proxy_mode) nj["proxy_mode"] = cfg.proxy_mode;
    if (cfg.proxy_url != defaults.proxy_url) nj["proxy_url"] = cfg.proxy_url;
    if (cfg.proxy_no_proxy != defaults.proxy_no_proxy) nj["proxy_no_proxy"] = cfg.proxy_no_proxy;
    if (cfg.proxy_probe_enabled != defaults.proxy_probe_enabled)
        nj["proxy_probe_enabled"] = cfg.proxy_probe_enabled;
    if (cfg.proxy_probe_timeout_ms != defaults.proxy_probe_timeout_ms)
        nj["proxy_probe_timeout_ms"] = cfg.proxy_probe_timeout_ms;
    if (!nj.empty()) root["network"] = std::move(nj);
}

} // namespace acecode
