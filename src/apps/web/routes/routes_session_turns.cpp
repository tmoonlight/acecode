#include "web/server_impl.hpp"
#include "session_host/session_registry.hpp"
#include "web/handlers/session_history_handler.hpp"

namespace acecode::web {
using nlohmann::json;

namespace {

// 一次最多带这么多轮(留最新的)。总数照实返回,所以序号不受影响。
constexpr std::size_t kMaxTurnsPerResponse = 1000;

} // namespace

std::string WebServer::Impl::session_history_path(const std::string& id,
                                                  const std::string& workspace_hint) const {
    if (deps.session_registry) {
        if (auto entry = deps.session_registry->acquire(id)) {
            return SessionStorage::session_path(SessionStorage::get_project_dir(entry->cwd), id);
        }
    }
    std::vector<std::string> directories;
    if (!workspace_hint.empty()) {
        if (auto workspace = resolve_workspace(workspace_hint)) {
            directories.push_back(workspace_project_dir(*workspace));
        }
    }
    directories.push_back(SessionStorage::get_project_dir(deps.cwd));
    return find_session_history_file(directories, id, [this, &id] {
        const auto meta = find_no_workspace_session_meta(id);
        return meta ? SessionStorage::get_project_dir(meta->cwd) : std::string{};
    });
}

// GET /api/sessions/:id/turns[?workspace=<hash>]
// 整个会话里用户提问的目录。对话页只加载最近一页记录,左侧的回合圆点用它补上
// 没加载的那些轮次(session/session_turn_index.hpp)。
void WebServer::Impl::register_session_turns() {
    CROW_ROUTE(app, "/api/sessions/<string>/turns").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });

    CROW_ROUTE(app, "/api/sessions/<string>/turns").methods(crow::HTTPMethod::GET)
    ([this](const crow::request& req, const std::string& id) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);

        const char* hint = req.url_params.get("workspace");
        const std::string path = session_history_path(id, hint ? hint : "");
        if (path.empty()) {
            crow::response response(404, R"({"error":"SESSION_NOT_FOUND"})");
            response.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(response));
        }
        const SessionTurnsResult result = session_turn_index.query(path, kMaxTurnsPerResponse);
        json turns = json::array();
        for (const auto& turn : result.turns) {
            json item{{"message_position", std::to_string(turn.position)},
                      {"question", turn.question}, {"answer", turn.answer}};
            if (!turn.id.empty()) item["message_id"] = turn.id;
            turns.push_back(std::move(item));
        }
        crow::response response(200);
        response.add_header("Content-Type", "application/json");
        response.add_header("Cache-Control", "no-store");
        response.body = json{{"session_id", id}, {"turns", std::move(turns)}, {"total", result.total},
                             {"covered_position", std::to_string(result.covered)}}
            .dump(-1, ' ', false, json::error_handler_t::replace);
        return with_cors(req, std::move(response));
    });
}

} // namespace acecode::web
