#include "web/server_impl.hpp"
#include "web/handlers/network_settings_handler.hpp"
#include "config/config_mutation.hpp"
#include "network/proxy_resolver.hpp"

namespace acecode::web {
using nlohmann::json;

// 设置 > 配置「网络代理」(openspec enterprise-system-proxy)。数据在 config.json 的
// network 段,全局一份(模型请求、网页搜索、升级检查共用)。PUT 是 patch 语义,落盘后
// 当前 daemon 立即换配置;同机其它 daemon 在下一次发消息前经运行期刷新跟上。
void WebServer::Impl::register_network_settings() {
    const auto respond = [this](const crow::request& req, int status, const json& body) {
        crow::response response(status);
        response.add_header("Content-Type", "application/json");
        response.add_header("Cache-Control", "no-store");
        response.body = body.dump();
        return with_cors(req, std::move(response));
    };
    // 检测系统代理只读注册表 / WinHTTP 设置 / 环境变量,不求值 PAC,很快。
    const auto snapshot = [](const NetworkConfig& cfg) {
        return network_settings_snapshot(
            cfg, network::auto_detect(cfg, "https://example.com"),
            network::proxy_resolver().fallback_info_snapshot());
    };

    CROW_ROUTE(app, "/api/config/network").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });

    CROW_ROUTE(app, "/api/config/network").methods(crow::HTTPMethod::GET)
    ([this, respond, snapshot](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!deps.app_config) return respond(req, 503, {{"error", "UNAVAILABLE"}});
        NetworkConfig current;
        {
            std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
            current = deps.app_config->network;
        }
        return respond(req, 200, snapshot(current));
    });

    CROW_ROUTE(app, "/api/config/network").methods(crow::HTTPMethod::PUT)
    ([this, respond, snapshot](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!deps.app_config) return respond(req, 503, {{"error", "UNAVAILABLE"}});
        const auto body = json::parse(req.body, nullptr, false);
        if (body.is_discarded()) return respond(req, 400, {{"error", "BAD_JSON"}});

        NetworkConfig saved;
        {
            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            NetworkConfig next;
            std::string error_code;
            if (!parse_network_settings_request(body, deps.app_config->network, next,
                                                error_code)) {
                return respond(req, 400, {{"error", "BAD_REQUEST"}, {"code", error_code}});
            }
            const auto result = mutate_config(
                [&next](AppConfig& cfg, std::string&) {
                    if (cfg.network == next) return false;
                    cfg.network = next;
                    return true;
                },
                deps.config_path, deps.app_config);
            if (!result.ok) {
                return respond(req, 500, {{"error", "CONFIG_FAILED"},
                                          {"message", "could not read or save network settings"}});
            }
            deps.app_config->network = result.config.network;
            saved = deps.app_config->network;
        }
        network::proxy_resolver().reconfigure(saved);
        return respond(req, 200, snapshot(saved));
    });
}

} // namespace acecode::web
