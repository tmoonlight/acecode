// routes_loops.cpp — daemon-owned LOOP CRUD and run-history routes.
#include "web/server_impl.hpp"
#include "web/content_revision.hpp"

#include "loop/loop_schedule.hpp"
#include "loop/loop_request.hpp"
#include "loop/loop_scheduler.hpp"

#include <algorithm>
#include <chrono>
#include <string_view>

namespace acecode::web {

using nlohmann::json;

namespace {

std::int64_t loop_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

json store_error_json(const acecode::loop::StoreError& error) {
    return json{{"error", error.code.empty() ? "LOOP_STORE_ERROR" : error.code},
                {"message", error.message.empty() ? "LOOP operation failed" : error.message}};
}

} // namespace

void WebServer::Impl::register_loops() {
    CROW_ROUTE(app, "/api/loops").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/loops/<string>").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/loops/<string>/enabled").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/loops/<string>/runs").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/loops/<string>/run").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });

    auto unsupported = [this](const crow::request& req) {
        crow::response r(501);
        r.add_header("Content-Type", "application/json");
        r.body = json{{"error", "LOOP_UNAVAILABLE"},
                      {"message", "This daemon does not support LOOP"}}.dump();
        return with_cors(req, std::move(r));
    };
    auto json_response = [this](const crow::request& req, int status, const json& body) {
        crow::response r(status);
        r.add_header("Content-Type", "application/json");
        r.body = body.dump();
        return with_cors(req, std::move(r));
    };
    auto parse_definition = [this, json_response](const crow::request& req,
                                                   acecode::loop::LoopDefinition& value)
        -> std::optional<crow::response> {
        json body = json::parse(req.body, nullptr, false);
        if (body.is_discarded()) {
            return json_response(req, 400,
                {{"error", "BAD_JSON"}, {"message", "invalid JSON body"}});
        }
        std::vector<std::string> model_names;
        {
            std::shared_lock<std::shared_mutex> lock(app_config_mu);
            if (deps.app_config) model_names = acecode::loop::loop_model_names(*deps.app_config);
        }
        acecode::loop::ValidationError validation;
        std::optional<std::string> workspace_cwd;
        if (body.is_object() && body.contains("workspace_hash") && body["workspace_hash"].is_string()) {
            if (const auto workspace = resolve_workspace(body["workspace_hash"].get<std::string>())) {
                workspace_cwd = workspace->cwd;
            }
        }
        const auto resolve = [workspace_cwd](const std::string&) {
            return workspace_cwd;
        };
        if (!acecode::loop::parse_loop_request(body, loop_now_ms(), model_names, resolve, value, validation)) {
            return json_response(req, 400,
                {{"error", validation.code}, {"field", validation.field},
                 {"message", validation.message}});
        }
        return std::nullopt;
    };

    CROW_ROUTE(app, "/api/loops").methods(crow::HTTPMethod::GET)
    ([this, unsupported, json_response](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!deps.loop_store) return unsupported(req);
        // 定时任务页开着时每 2 秒取一次:只要正在显示的那几个(limit)、不带提示词
        // (summary=1,编辑时另取 GET /api/loops/:id),内容没变就只回一句(if_revision)。
        // 不带参数 = 全部任务、带提示词,和以前一样。
        int limit = 0;
        if (const char* raw = req.url_params.get("limit")) {
            try { limit = std::max(std::stoi(raw), 0); } catch (...) {}
        }
        const char* raw_summary = req.url_params.get("summary");
        const bool summary = raw_summary && std::string_view(raw_summary) == "1";
        acecode::loop::StoreError error;
        auto page = deps.loop_store->list_overviews(limit, &error);
        if (!error.code.empty()) return json_response(req, 503, store_error_json(error));
        json items = json::array();
        const auto now = loop_now_ms();
        for (const auto& [loop, latest_run] : page.items) {
            auto item = acecode::loop::loop_to_json(loop);
            if (summary) item.erase("prompt");
            item["latest_run"] = latest_run ? acecode::loop::run_to_json(*latest_run, now) : json(nullptr);
            items.push_back(std::move(item));
        }
        json body{{"loops", std::move(items)}, {"total", page.total}};
        const std::string revision = content_revision(body);
        if (const char* known = req.url_params.get("if_revision"); known && revision == known) {
            return json_response(req, 200, {{"unchanged", true}, {"revision", revision}});
        }
        body["revision"] = revision;
        return json_response(req, 200, body);
    });

    CROW_ROUTE(app, "/api/loops/<string>").methods(crow::HTTPMethod::GET)
    ([this, unsupported, json_response](const crow::request& req, const std::string& id) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!deps.loop_store) return unsupported(req);
        acecode::loop::StoreError error;
        auto loop = deps.loop_store->get_loop(id, &error);
        if (!loop) {
            if (error.code.empty()) {
                error.code = "NOT_FOUND";
                error.message = "LOOP not found";
            }
            return json_response(req, error.code == "NOT_FOUND" ? 404 : 503,
                                 store_error_json(error));
        }
        return json_response(req, 200, acecode::loop::loop_to_json(*loop));
    });

    CROW_ROUTE(app, "/api/loops").methods(crow::HTTPMethod::POST)
    ([this, unsupported, json_response, parse_definition](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!deps.loop_store) return unsupported(req);
        acecode::loop::LoopDefinition value;
        if (auto invalid = parse_definition(req, value)) return std::move(*invalid);
        acecode::loop::StoreError error;
        auto created = deps.loop_store->create_loop(std::move(value), loop_now_ms(), &error);
        if (!created) {
            return json_response(req, 400, store_error_json(error));
        }
        if (deps.on_loops_changed) deps.on_loops_changed();
        return json_response(req, 201, acecode::loop::loop_to_json(*created));
    });

    CROW_ROUTE(app, "/api/loops/<string>").methods(crow::HTTPMethod::PUT)
    ([this, unsupported, json_response, parse_definition](const crow::request& req,
                                                           const std::string& id) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!deps.loop_store) return unsupported(req);
        acecode::loop::LoopDefinition value;
        if (auto invalid = parse_definition(req, value)) return std::move(*invalid);
        acecode::loop::StoreError error;
        auto updated = deps.loop_store->update_loop(id, std::move(value), loop_now_ms(), &error);
        if (!updated) {
            return json_response(req, error.code == "NOT_FOUND" ? 404 : 400,
                                 store_error_json(error));
        }
        if (deps.on_loops_changed) deps.on_loops_changed();
        return json_response(req, 200, acecode::loop::loop_to_json(*updated));
    });

    CROW_ROUTE(app, "/api/loops/<string>/enabled").methods(crow::HTTPMethod::PUT)
    ([this, unsupported, json_response](const crow::request& req, const std::string& id) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!deps.loop_store) return unsupported(req);
        auto body = json::parse(req.body, nullptr, false);
        if (body.is_discarded() || !body.is_object() || !body.contains("enabled") ||
            !body["enabled"].is_boolean()) {
            return json_response(req, 400,
                {{"error", "BAD_REQUEST"}, {"message", "enabled must be boolean"}});
        }
        const bool enabled = body["enabled"].get<bool>();
        acecode::loop::StoreError error;
        auto updated = deps.loop_store->set_loop_enabled(id, enabled, loop_now_ms(), &error);
        if (!updated) {
            return json_response(req, error.code == "NOT_FOUND" ? 404 : 400,
                                 store_error_json(error));
        }
        if (deps.on_loops_changed) deps.on_loops_changed();
        return json_response(req, 200, acecode::loop::loop_to_json(*updated));
    });

    CROW_ROUTE(app, "/api/loops/<string>").methods(crow::HTTPMethod::Delete)
    ([this, unsupported, json_response](const crow::request& req, const std::string& id) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!deps.loop_store) return unsupported(req);
        acecode::loop::StoreError error;
        if (!deps.loop_store->delete_loop(id, &error)) {
            return json_response(req, error.code == "NOT_FOUND" ? 404 : 503,
                                 store_error_json(error));
        }
        if (deps.on_loops_changed) deps.on_loops_changed();
        return json_response(req, 200, {{"ok", true}});
    });

    CROW_ROUTE(app, "/api/loops/<string>/run").methods(crow::HTTPMethod::POST)
    ([this, unsupported, json_response](const crow::request& req, const std::string& id) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!deps.loop_store || !deps.loop_scheduler) return unsupported(req);
        acecode::loop::StoreError error;
        auto run = deps.loop_scheduler->run_now(id, &error);
        if (!run) {
            const int status = error.code == "NOT_FOUND" ? 404 : 503;
            return json_response(req, status, store_error_json(error));
        }
        return json_response(req, 202, acecode::loop::run_to_json(*run, loop_now_ms()));
    });

    CROW_ROUTE(app, "/api/loops/<string>/runs").methods(crow::HTTPMethod::GET)
    ([this, unsupported, json_response](const crow::request& req, const std::string& id) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!deps.loop_store) return unsupported(req);
        int limit = 100;
        if (const char* raw = req.url_params.get("limit")) {
            try { limit = std::clamp(std::stoi(raw), 1, 500); } catch (...) {}
        }
        acecode::loop::StoreError error;
        auto runs = deps.loop_store->list_runs(id, limit, &error);
        if (!error.code.empty()) return json_response(req, 503, store_error_json(error));
        json items = json::array();
        const auto now = loop_now_ms();
        for (const auto& run : runs) items.push_back(acecode::loop::run_to_json(run, now));
        return json_response(req, 200, {{"runs", std::move(items)}});
    });
}

} // namespace acecode::web
