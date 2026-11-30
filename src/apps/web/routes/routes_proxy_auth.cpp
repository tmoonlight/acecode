#include "web/server_impl.hpp"
#include "web/auth.hpp"
#include "network/proxy_auth.hpp"
#include "utils/logger.hpp"

#include <cpr/cpr.h>
#include <cpr/curlholder.h>
#include <curl/curl.h>

namespace acecode::web {
using nlohmann::json;

namespace {

json pending_json(const network::ProxyAuthPending& pending) {
    return {{"proxy", pending.key},
            {"username", pending.username_hint},
            {"rejected", pending.rejected_saved},
            {"offered", pending.offered}};
}

// 保存后发一次验证请求:只看代理是否仍回 407。其它失败(超时、目标站点不通)
// 不代表账号错,按通过处理,真正的请求会再报。
bool sign_in_rejected(const std::string& probe_url) {
    if (probe_url.empty()) return false;
    const auto options = network::proxy_options_with_sign_in(probe_url);
    if (options.resolved.url.empty()) return false;
    cpr::Session session;
    session.SetUrl(cpr::Url{probe_url});
    session.SetTimeout(cpr::Timeout{8000});
    network::apply_proxy_options(session, options);
    const auto response = session.Head();
    long connect_code = 0;
    curl_easy_getinfo(session.GetCurlHolder()->handle, CURLINFO_HTTP_CONNECTCODE, &connect_code);
    return network::is_proxy_auth_failure(response.status_code, connect_code,
                                          response.error.message);
}

} // namespace

// 代理登录(openspec enterprise-system-proxy):网络层遇到 407 时推
// proxy_auth_required 给本机页面弹出登录框;页面经这里保存账号。只接受本机直连,
// 凭据存进 Windows 凭据管理器,不写 config.json,不进日志。
void WebServer::Impl::register_proxy_auth() {
    const auto respond = [this](const crow::request& req, int status, const json& body) {
        crow::response response(status);
        response.add_header("Content-Type", "application/json");
        response.add_header("Cache-Control", "no-store");
        response.body = body.dump(-1, ' ', false, json::error_handler_t::replace);
        return with_cors(req, std::move(response));
    };
    const auto gate = [this, respond](const crow::request& req) -> std::optional<crow::response> {
        if (!is_trusted_local_client_address(req.remote_ip_address)) {
            log_unauthorized(req.url, req.remote_ip_address, "proxy auth non-local");
            return respond(req, 403, {{"error", "LOCAL_ONLY"}});
        }
        if (auto rejected = require_auth(req)) return rejected;
        return std::nullopt;
    };

    network::set_proxy_auth_listener(
        [ref = ws_listener_lifetime.ref(*this)](const network::ProxyAuthPending& pending) {
            int delivered = 0;
            const json payload = pending_json(pending);
            ref.with([&delivered, &payload](Impl& owner) {
                delivered = owner.broadcast_local_event("proxy_auth_required", payload);
            });
            return delivered;
        });

    CROW_ROUTE(app, "/api/network/proxy-auth").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });

    CROW_ROUTE(app, "/api/network/proxy-auth").methods(crow::HTTPMethod::GET)
    ([gate, respond](const crow::request& req) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        auto pending = network::pending_proxy_auth();
        // 桌面版每个工作区一个 daemon,各自在启动探测时记下「等待登录」。在一个窗口里
        // 登录后,别的工作区打开时存储里已有凭据,不再弹窗(被拒的那种除外)。
        if (pending && !pending->rejected_saved && network::load_proxy_credential(pending->key)) {
            network::resolve_proxy_auth(pending->key);
            pending.reset();
        }
        return respond(req, 200, {{"pending", pending ? pending_json(*pending) : json(nullptr)}});
    });

    CROW_ROUTE(app, "/api/network/proxy-auth").methods(crow::HTTPMethod::POST)
    ([gate, respond](const crow::request& req) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        const auto body = json::parse(req.body, nullptr, false);
        if (!body.is_object()) return respond(req, 400, {{"error", "BAD_JSON"}});
        const auto proxy = body.value("proxy", std::string{});
        const auto pending = network::pending_proxy_auth();
        if (!pending || pending->key != proxy) {
            return respond(req, 409, {{"error", "NO_PENDING"}});
        }
        network::ProxyCredential credential{body.value("username", std::string{}),
                                            body.value("password", std::string{})};
        if (credential.username.empty()) return respond(req, 400, {{"error", "MISSING_USERNAME"}});
        std::string error;
        if (!network::save_proxy_credential(proxy, credential, &error)) {
            LOG_WARN("[proxy] saving sign-in for " + proxy + " failed: " + error);
            return respond(req, 500, {{"error", "SAVE_FAILED"}});
        }
        if (sign_in_rejected(network::proxy_auth_probe_url(proxy))) {
            // 账号被拒:立即删掉,别让错误密码继续被发送(域账号会被锁)。
            network::erase_proxy_credential(proxy);
            LOG_INFO("[proxy] sign-in for " + proxy + " was rejected by the proxy");
            return respond(req, 200, {{"ok", false}, {"code", "rejected"}});
        }
        network::resolve_proxy_auth(proxy);
        LOG_INFO("[proxy] saved sign-in for " + proxy);
        return respond(req, 200, {{"ok", true}});
    });

    CROW_ROUTE(app, "/api/network/proxy-auth/dismiss").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });

    CROW_ROUTE(app, "/api/network/proxy-auth/dismiss").methods(crow::HTTPMethod::POST)
    ([gate, respond](const crow::request& req) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        const auto body = json::parse(req.body, nullptr, false);
        const auto proxy = body.is_object() ? body.value("proxy", std::string{}) : std::string{};
        if (proxy.empty()) return respond(req, 400, {{"error", "BAD_REQUEST"}});
        network::dismiss_proxy_auth(proxy);
        return respond(req, 200, {{"ok", true}});
    });
}

} // namespace acecode::web
