#include "web/server_impl.hpp"
#include "session_host/session_registry.hpp"

namespace acecode::web {
using nlohmann::json;

namespace {

int edited_message_http_status(EditedMessageStatus status) {
    switch (status) {
        case EditedMessageStatus::Accepted:         return 202;
        case EditedMessageStatus::UnknownSession:   return 404;
        case EditedMessageStatus::Busy:             return 409;
        case EditedMessageStatus::NotLatest:        return 409;
        case EditedMessageStatus::FilesNotRestored: return 500;
        case EditedMessageStatus::Failed:           return 500;
    }
    return 500;
}

const char* edited_message_error_code(EditedMessageStatus status) {
    switch (status) {
        case EditedMessageStatus::Accepted:         return "";
        case EditedMessageStatus::UnknownSession:   return "UNKNOWN_SESSION";
        case EditedMessageStatus::Busy:             return "SESSION_BUSY";
        case EditedMessageStatus::NotLatest:        return "MESSAGE_NOT_LATEST";
        case EditedMessageStatus::FilesNotRestored: return "FILES_NOT_RESTORED";
        case EditedMessageStatus::Failed:           return "EDIT_FAILED";
    }
    return "EDIT_FAILED";
}

} // namespace

// POST /api/sessions/:id/messages/edit
// 编辑最后一条用户消息并重发:这条消息和它之后的内容移出对话,再以新内容开一个回合。
// 请求体 = 普通发送的请求体 + expected_user_message_id(+ 可选 restore_files)。
// 除 202 以外的结果都不改动对话。
void WebServer::Impl::register_message_edit() {
    CROW_ROUTE(app, "/api/sessions/<string>/messages/edit").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });

    CROW_ROUTE(app, "/api/sessions/<string>/messages/edit").methods(crow::HTTPMethod::POST)
    ([this](const crow::request& req, const std::string& id) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (auto rejected = reject_if_migrating(req)) return std::move(*rejected);
        const auto respond = [this, &req](int status, const json& body) {
            crow::response response(status);
            response.add_header("Content-Type", "application/json");
            // 还原失败的原因里有磁盘路径和系统错误文本,不保证是合法 UTF-8。
            response.body = body.dump(-1, ' ', false, json::error_handler_t::replace);
            return with_cors(req, std::move(response));
        };
        if (!deps.session_client || !deps.session_registry) {
            return respond(503, {{"error", "SESSION_CLIENT_UNAVAILABLE"},
                                 {"message", "session client unavailable"}});
        }

        const auto payload = json::parse(req.body, nullptr, false);
        const auto message_id = payload.is_object() ? payload.find("expected_user_message_id") : payload.end();
        if (!payload.is_object() || message_id == payload.end() || !message_id->is_string() ||
            message_id->get_ref<const std::string&>().empty() ||
            message_id->get_ref<const std::string&>().size() > 256) {
            return respond(400, {{"error", "BAD_REQUEST"},
                                 {"message", "expected_user_message_id is required"}});
        }
        EditedMessageRequest request;
        request.user_message_id = message_id->get<std::string>();
        if (const auto restore = payload.find("restore_files"); restore != payload.end()) {
            if (!restore->is_boolean()) {
                return respond(400, {{"error", "BAD_REQUEST"}, {"message", "restore_files must be a boolean"}});
            }
            request.restore_files = restore->get<bool>();
        }

        // 网状子 agent 只接受 agent_* 协作工具的投递,与普通发送同一条规则。
        if (const auto target = deps.session_registry->acquire(id);
            target && target->sm && !target->sm->current_agent_path().empty()) {
            return respond(409, {{"error", "SUBAGENT_READ_ONLY"},
                                 {"message", "direct input is not allowed for mesh swarm sub-agents"}});
        }
        auto parsed = parse_session_user_input_request(
            req.body, id, /*allow_worktree=*/false, /*force_detail_panel=*/true);
        if (!parsed.ok) {
            return respond(parsed.status, {{"error", "BAD_REQUEST"}, {"message", parsed.error}});
        }
        request.input = std::move(parsed.input);

        const auto result = deps.session_client->resend_edited_message(id, request);
        if (!result.accepted()) {
            return respond(edited_message_http_status(result.status),
                           {{"error", edited_message_error_code(result.status)},
                            {"message", result.message},
                            {"files_changed", result.files_changed}});
        }
        return respond(202, {{"queued", true}, {"files_changed", result.files_changed}});
    });
}

} // namespace acecode::web
