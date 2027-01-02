#include "web/server_impl.hpp"
#include "web/desktop_account_callback.hpp"
#include "provider/auth/desktop_account.hpp"
#include "config/saved_models_revision.hpp"

namespace acecode::web {

RelayPass WebServer::relay_pass(const std::string& host) {
    return impl_->desktop_account->relay_pass(host);
}

bool WebServer::sync_account() {
    // The last known models come back before the network is asked.
    impl_->desktop_account->restore();
    impl_->publish_desktop_account();
    const auto state = impl_->desktop_account->command("refresh");
    impl_->publish_desktop_account();
    return state.at("error") != "offline";
}

void WebServer::Impl::register_desktop_account() {
    desktop_account = DesktopAccount::open(runtime_port);
    const auto publish = [this] { publish_desktop_account(); };
    CROW_ROUTE(app, "/api/desktop/account/<string>").methods(crow::HTTPMethod::POST)
    ([this, publish](const crow::request& req, const std::string& action) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!is_loopback_address(req.remote_ip_address) ||
            req.get_header_value("Content-Type").find("application/json") != 0)
            return crow::response(403);
        if (action != "sync" && action != "status" && action != "login" &&
            action != "cancel" && action != "logout") return crow::response(404);
        try {
            if (action == "sync") {
                // The last known models come back before the network is asked.
                desktop_account->restore();
                publish();
            }
            auto state = desktop_account->command(action);
            publish();
            crow::response response(state.dump());
            response.add_header("Content-Type", "application/json");
            response.add_header("Cache-Control", "no-store");
            return with_cors(req, std::move(response));
        } catch (...) {
            return crow::response(503);
        }
    });

    // Browser navigation has no daemon credential. Only accept an outstanding,
    // unexpired state on the exact loopback host registered for this login.
    CROW_ROUTE(app, "/api/desktop/account/callback").methods(crow::HTTPMethod::GET)
    ([this, publish](const crow::request& req) {
        if (!is_loopback_address(req.remote_ip_address) ||
            req.get_header_value("Host") != "127.0.0.1:" + std::to_string(runtime_port))
            return crow::response(403);
        const char* state = req.url_params.get("state");
        const char* code = req.url_params.get("code");
        try {
            const bool ok = state && desktop_account->callback(state, code ? code : "");
            publish();
            return desktop_account_callback_response(ok);
        } catch (...) {
            return crow::response(503);
        }
    });
}

// Serializes snapshot publication across status polls, browser callbacks and the
// daemon's own syncs. No network operation runs with the configuration lock held.
void WebServer::Impl::publish_desktop_account() {
    std::lock_guard<std::mutex> serial(account_publication);
    auto catalog = desktop_account->catalog();
    {
        std::unique_lock<std::shared_mutex> lock(app_config_mu);
        if (!deps.app_config || deps.app_config->desktop_catalog == catalog) return;
        publish_desktop_catalog(*deps.app_config, std::move(catalog));
        refresh_image_generation_tool_locked();
    }
    // The catalog only arrives with the page's first sync. A session resumed
    // before that resolved its account model as missing; re-resolve it now
    // rather than at its next message. Idle sessions only, as for any
    // profile change. Outside the configuration lock: the reload takes it.
    if (!deps.session_registry || !deps.session_client) return;
    for (const auto& session : deps.session_client->list_sessions()) {
        const auto state = deps.session_registry->current_model_state(session.id);
        if (state && state->name.rfind("(acecode:", 0) == 0) {
            deps.session_registry->reload_model_profile(session.id, false);
        }
    }
}
} // namespace acecode::web
