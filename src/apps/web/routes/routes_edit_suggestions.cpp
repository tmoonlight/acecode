#include "web/server_impl.hpp"

#include "session_host/document_edit_suggestion.hpp"
#include "session_host/session_model_resolution.hpp"
#include "session_host/slide_edit_suggestion.hpp"

// 「让 AI 改」:把页面上选中的内容和要求转给会话正在用的模型,原样交回它的回答。不带工具,不碰文件。
// 幻灯片见 docs/slides.md,Word 和 Excel 见 docs/documents.md。

namespace acecode::web {
using nlohmann::json;

namespace {

constexpr std::size_t kMaxRequestBytes = 2 * 1024 * 1024;

} // namespace

void WebServer::Impl::register_edit_suggestions() {
    CROW_ROUTE(app, "/api/slides/edit-suggestion").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/documents/edit-suggestion").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });

    const auto respond = [this](const crow::request& req, int status, const json& body) {
        crow::response r(status, body.dump(-1, ' ', false, json::error_handler_t::replace));
        r.add_header("Content-Type", "application/json");
        r.add_header("Cache-Control", "no-store");
        return with_cors(req, std::move(r));
    };
    // build 从请求里取出给模型的内容;缺东西时返回空。
    using Build = std::vector<ChatMessage> (*)(const json& body);
    const auto suggest = [this, respond](const crow::request& req, Build build) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (req.body.size() > kMaxRequestBytes) return respond(req, 413, {{"error", "the selection is too large"}});
        const auto body = json::parse(req.body, nullptr, false);
        std::vector<ChatMessage> messages;
        if (body.is_object() && body.contains("request") && body["request"].is_string() &&
            !body["request"].get_ref<const std::string&>().empty()) {
            messages = build(body);
        }
        if (messages.empty()) return respond(req, 400, {{"error", "content and request required"}});
        if (!deps.app_config) return respond(req, 503, {{"error", "configuration unavailable"}});
        const std::string session = body.contains("session_id") && body["session_id"].is_string()
            ? body["session_id"].get<std::string>() : std::string{};
        std::shared_ptr<LlmProvider> provider;
        if (!session.empty() && deps.session_registry) {
            const auto entry = deps.session_registry->acquire_or_restore(session);
            if (!entry || !entry->model_binding) return respond(req, 404, {{"error", "session not found"}});
            deps.session_registry->reload_model_profile(session, false); // 手改过的模型设置先生效,与发消息一致
            provider = entry->model_binding->provider_snapshot();
        } else {
            std::shared_ptr<const AppConfig> config;
            {
                std::shared_lock<std::shared_mutex> lock(app_config_mu);
                config = session_model_detail::config_with_account_models(*deps.app_config);
            }
            provider = default_edit_provider(*config);
        }
        EditSuggestion result;
        try {
            result = suggest_edit(std::move(provider), std::move(messages));
        } catch (const std::exception& e) {
            LOG_WARN(std::string("[edit-suggestion] threw: ") + e.what());
            result.error = "the model request failed";
        }
        if (!result.error.empty()) return respond(req, 502, {{"error", result.error}});
        return respond(req, 200, {{"text", result.text}});
    };

    // {session_id?, slide, selected, request}
    CROW_ROUTE(app, "/api/slides/edit-suggestion").methods(crow::HTTPMethod::POST)
    ([suggest](const crow::request& req) {
        return suggest(req, [](const json& body) {
            if (!body.contains("slide") || !body["slide"].is_object()) return std::vector<ChatMessage>{};
            return slide_edit_messages({{"slide", body["slide"]}, {"selected", body.value("selected", json::array())}, {"request", body["request"]}});
        });
    });

    // {session_id?, kind:"word"|"spreadsheet", content, request}
    CROW_ROUTE(app, "/api/documents/edit-suggestion").methods(crow::HTTPMethod::POST)
    ([suggest](const crow::request& req) {
        return suggest(req, [](const json& body) {
            const auto kind = body.value("kind", json{});
            if (!body.contains("content") || !body["content"].is_object()) return std::vector<ChatMessage>{};
            auto input = body["content"];
            input["request"] = body["request"];
            if (kind == "word") return word_edit_messages(input);
            if (kind == "spreadsheet") return sheet_edit_messages(input);
            return std::vector<ChatMessage>{};
        });
    });
}

} // namespace acecode::web
