// routes_models.cpp — Route registrations extracted from server.cpp
#include "web/server_impl.hpp"
#include "web/handlers/model_catalog_handler.hpp"
#include "web/handlers/model_connection_test_handler.hpp"
#include "config/settings_mutations.hpp"
#include "provider/models_dev_registry.hpp"
#include "config/models_dev_catalog.hpp"
#include "provider/models_dev_catalog_cache.hpp"
#include "utils/url_encoding.hpp"

#include <cstdlib>

namespace acecode::web {

using nlohmann::json;

void WebServer::Impl::register_models() {
        CROW_ROUTE(app, "/api/models/test").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/models/test").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            const auto body = json::parse(req.body, nullptr, false);
            if (body.is_discarded()) {
                crow::response response(400);
                response.add_header("Content-Type", "application/json");
                response.body = json{{"error", "BAD_JSON"}}.dump();
                return with_cors(req, std::move(response));
            }
            AppConfig snapshot;
            {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                snapshot = *deps.app_config;
            }
            const auto result = test_model_connection(body, std::move(snapshot));
            crow::response response(result.status);
            response.add_header("Content-Type", "application/json");
            response.body = result.body.dump();
            return with_cors(req, std::move(response));
        });
        CROW_ROUTE(app, "/api/models").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/models/<string>").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/models/probe").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/models/probe/cache").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/models/catalog").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/models/catalog/refresh").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/models/catalog/<string>").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/default-model").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/last-selected-model").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/copilot/auth").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/copilot/auth/device").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/copilot/auth/device/poll").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/grok/auth").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/grok/auth/device").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/grok/auth/device/poll").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/model").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/reasoning").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/sessions/<string>/model/reload").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });

        CROW_ROUTE(app, "/api/models/reasoning/refresh").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) { return cors_preflight(req); });
        CROW_ROUTE(app, "/api/models/reasoning/refresh").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            request_model_reasoning_sync();
            crow::response response(202);
            response.add_header("Content-Type", "application/json");
            response.body = R"({"accepted":true})";
            return with_cors(req, std::move(response));
        });

        // GET /api/models: 返回 saved_models。「刷新模型列表」靠它取列表,
        // 先读入手改过的 config.json,点一次就能看到磁盘上的新配置。
        CROW_ROUTE(app, "/api/models").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            sync_model_config_from_disk_locked();
            auto arr = list_models(*deps.app_config);
            if (deps.desktop_managed && is_loopback_address(req.remote_ip_address) &&
                req.url_params.get("session_models")) {
                auto managed = list_desktop_models(*deps.app_config);
                arr.insert(arr.end(), managed.begin(), managed.end());
            }
            crow::response r(arr.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // Catalog reads are local-only. They never trigger models.dev network
        // access; refresh is a separate authenticated POST below.
        CROW_ROUTE(app, "/api/models/catalog").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto& providers = all_providers();
            const RegistrySource source = current_registry_source();
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = model_catalog_summary_to_json(
                providers, source, catalog_version()).dump();
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/models/catalog/<string>").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& provider_id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto decoded_provider_id =
                utils::percent_decode_path_segment(provider_id);
            if (!decoded_provider_id.has_value()) {
                crow::response r(400);
                r.add_header("Content-Type", "application/json");
                r.body = json{{"error", "BAD_REQUEST"},
                              {"message", "invalid percent-encoding in provider id"}}.dump();
                return with_cors(req, std::move(r));
            }
            const std::string query = req.url_params.get("q")
                ? req.url_params.get("q")
                : "";
            int limit = kDefaultModelCatalogQueryLimit;
            if (const char* raw_limit = req.url_params.get("limit")) {
                char* end = nullptr;
                const long parsed = std::strtol(raw_limit, &end, 10);
                if (end == raw_limit || *end != '\0' || parsed <= 0) {
                    crow::response r(400);
                    r.add_header("Content-Type", "application/json");
                    r.body = json{{"error", "INVALID_LIMIT"},
                                  {"message", "limit must be a positive integer"}}.dump();
                    return with_cors(req, std::move(r));
                }
                limit = parsed > kMaxModelCatalogQueryLimit
                    ? kMaxModelCatalogQueryLimit
                    : static_cast<int>(parsed);
            }
            auto result = query_model_catalog_to_json(
                all_providers(), *decoded_provider_id, query, limit);
            if (!result.has_value()) {
                crow::response r(404);
                r.add_header("Content-Type", "application/json");
                r.body = json{{"error", "CATALOG_PROVIDER_NOT_FOUND"},
                              {"message", "catalog provider was not found"}}.dump();
                return with_cors(req, std::move(r));
            }
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = result->dump();
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/models/catalog/refresh").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                if (!deps.app_config->models_dev.allow_network) {
                    crow::response r(403);
                    r.add_header("Content-Type", "application/json");
                    r.body = json{{"error", "CATALOG_NETWORK_DISABLED"},
                                  {"message", "models.dev network refresh is disabled"}}.dump();
                    return with_cors(req, std::move(r));
                }
            }
            if (!refresh_registry_from_network()) {
                crow::response r(502);
                r.add_header("Content-Type", "application/json");
                r.body = json{
                    {"error", "CATALOG_REFRESH_FAILED"},
                    {"message", "models.dev refresh failed; the previous catalog remains active"},
                    {"catalog", catalog_metadata_to_json(
                        current_registry_source(), catalog_version())},
                }.dump();
                return with_cors(req, std::move(r));
            }
            const auto& providers = all_providers();
            const RegistrySource source = current_registry_source();
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = model_catalog_summary_to_json(
                providers, source, catalog_version()).dump();
            return with_cors(req, std::move(r));
        });

        // GET /api/config/default-model: 返回当前 default_model_name
        // (给 WebUI 模型设置页标星用)。读 cfg 的字段,空字符串也照返。
        // 「新会话沿用上次选择的模型」开着且那个模型还能用时另带 last_selected_model,
        // 首页据此选模型;关着就不带,首页照旧用默认模型。
        CROW_ROUTE(app, "/api/config/default-model").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            const std::string remembered = read_last_selected_model();
            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            refresh_default_session_preferences_for_new_session_locked();
            json body{{"name", deps.app_config->default_model_name}};
            const auto last = last_selected_model_for_new_session(*deps.app_config, remembered);
            if (!last.empty()) body["last_selected_model"] = last;
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = body.dump();
            return with_cors(req, std::move(r));
        });

        // PUT /api/config/last-selected-model body {name}: 首页选了只属于登录账号的模型时,
        // 不改默认模型,只记下这次选择。切换会话模型、设默认模型的路由自己会记。
        CROW_ROUTE(app, "/api/config/last-selected-model").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            auto reply = [&](int status, json body) {
                crow::response r(status);
                r.add_header("Content-Type", "application/json");
                r.body = body.dump();
                return with_cors(req, std::move(r));
            };
            const auto body = json::parse(req.body, nullptr, false);
            if (!body.is_object() || !body.contains("name") || !body["name"].is_string() ||
                body["name"].get_ref<const std::string&>().empty()) {
                return reply(400, {{"error", "BAD_REQUEST"}, {"message", "expected {name: string}"}});
            }
            const auto name = body["name"].get<std::string>();
            bool known = false;
            {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                known = find_model_by_name(*deps.app_config, name).has_value();
            }
            if (!known) return reply(404, {{"error", "NOT_FOUND"}, {"message", "Unknown model name: " + name}});
            if (!remember_last_selected_model(name)) {
                return reply(500, {{"error", "PERSIST_FAILED"}, {"message", "Could not save the model choice"}});
            }
            return reply(200, {{"name", name}});
        });

        // GET /api/copilot/auth: local credential status only; never returns tokens.
        CROW_ROUTE(app, "/api/copilot/auth").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const bool has_token = has_saved_github_token();
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = json{
                {"provider", "copilot"},
                {"has_token", has_token},
                {"authenticated", has_token}
            }.dump();
            return with_cors(req, std::move(r));
        });

        // DELETE /api/copilot/auth: remove saved GitHub token; saved_models stay intact.
        CROW_ROUTE(app, "/api/copilot/auth").methods(crow::HTTPMethod::Delete)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            std::string error;
            if (!delete_github_token(&error)) {
                crow::response r(500);
                r.add_header("Content-Type", "application/json");
                r.body = json{{"error", "DELETE_FAILED"}, {"message", error}}.dump();
                return with_cors(req, std::move(r));
            }
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = json{
                {"ok", true},
                {"provider", "copilot"},
                {"has_token", false},
                {"authenticated", false}
            }.dump();
            return with_cors(req, std::move(r));
        });

        // POST /api/copilot/auth/device: start GitHub OAuth device flow.
        CROW_ROUTE(app, "/api/copilot/auth/device").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            DeviceCodeResponse dc = request_device_code();
            if (dc.device_code.empty()) {
                crow::response r(502);
                r.add_header("Content-Type", "application/json");
                r.body = json{
                    {"error", "DEVICE_CODE_FAILED"},
                    {"message", "failed to request GitHub device code"}
                }.dump();
                return with_cors(req, std::move(r));
            }
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = json{
                {"status", "pending"},
                {"provider", "copilot"},
                {"device_code", dc.device_code},
                {"user_code", dc.user_code},
                {"verification_uri", dc.verification_uri},
                {"interval", dc.interval},
                {"expires_in", dc.expires_in},
                {"expires_at_unix_ms", now_unix_ms() + static_cast<std::int64_t>(dc.expires_in) * 1000}
            }.dump();
            return with_cors(req, std::move(r));
        });

        // POST /api/copilot/auth/device/poll body {device_code}: one poll tick.
        CROW_ROUTE(app, "/api/copilot/auth/device/poll").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            auto json_err = [&](int status, const char* code, const std::string& msg) {
                crow::response r(status);
                r.body = json{{"error", code}, {"message", msg}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };

            json body;
            try { body = json::parse(req.body); }
            catch (const std::exception& e) {
                return json_err(400, "BAD_JSON", std::string("invalid JSON body: ") + e.what());
            }
            if (!body.is_object() ||
                !body.contains("device_code") ||
                !body["device_code"].is_string() ||
                body["device_code"].get<std::string>().empty()) {
                return json_err(400, "BAD_REQUEST", "expected {device_code: string}");
            }

            DevicePollResult poll = poll_for_access_token_once(
                body["device_code"].get<std::string>());
            if (poll.status == "authorized") {
                CopilotToken ct = exchange_copilot_token(poll.access_token);
                if (ct.token.empty()) {
                    return json_err(401,
                                    "COPILOT_TOKEN_EXCHANGE_FAILED",
                                    "GitHub login succeeded, but Copilot token exchange failed");
                }
                save_github_token(poll.access_token);
                crow::response r(200);
                r.add_header("Content-Type", "application/json");
                r.body = json{
                    {"status", "authenticated"},
                    {"provider", "copilot"},
                    {"authenticated", true},
                    {"has_token", true}
                }.dump();
                return with_cors(req, std::move(r));
            }

            crow::response r(poll.status == "failed" ? 400 : 200);
            r.add_header("Content-Type", "application/json");
            r.body = json{
                {"status", poll.status.empty() ? "failed" : poll.status},
                {"provider", "copilot"},
                {"authenticated", false},
                {"has_token", has_saved_github_token()},
                {"error", poll.error},
                {"message", poll.message},
                {"interval_delta_seconds", poll.interval_delta_seconds}
            }.dump();
            return with_cors(req, std::move(r));
        });

        // Grok Coding Plan uses xAI's Device OAuth flow. Only the device code
        // contract crosses HTTP; access/refresh tokens remain daemon-managed.
        CROW_ROUTE(app, "/api/grok/auth").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = grok_auth_status_to_json(has_saved_grok_auth()).dump();
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/grok/auth").methods(crow::HTTPMethod::Delete)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            std::string error;
            if (!delete_grok_auth("", &error)) {
                crow::response r(500);
                r.add_header("Content-Type", "application/json");
                r.body = json{{"error", "GROK_AUTH_DELETE_FAILED"},
                              {"message", redact_grok_auth_diagnostic(error)}}.dump();
                return with_cors(req, std::move(r));
            }
            auto body = grok_auth_status_to_json(false);
            body["ok"] = true;
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = body.dump();
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/grok/auth/device").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const GrokDeviceCodeResponse device = request_grok_device_code();
            if (!device.error.empty() || device.device_code.empty()) {
                crow::response r(502);
                r.add_header("Content-Type", "application/json");
                r.body = json{
                    {"error", device.error.empty()
                        ? "GROK_DEVICE_AUTH_FAILED"
                        : redact_grok_auth_diagnostic(device.error)},
                    {"message", redact_grok_auth_diagnostic(
                        device.message.empty()
                            ? "failed to request Grok device code"
                            : device.message)},
                }.dump();
                return with_cors(req, std::move(r));
            }
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = grok_device_code_to_json(device, now_unix_ms()).dump();
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/grok/auth/device/poll").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            auto json_err = [&](int status, const char* code, const std::string& msg) {
                crow::response r(status);
                r.add_header("Content-Type", "application/json");
                r.body = json{{"error", code},
                              {"message", redact_grok_auth_diagnostic(msg)}}.dump();
                return with_cors(req, std::move(r));
            };

            json body;
            try {
                body = json::parse(req.body);
            } catch (const std::exception& e) {
                return json_err(400, "BAD_JSON",
                                std::string("invalid JSON body: ") + e.what());
            }
            std::string parse_error;
            auto device_code = parse_grok_device_poll_request(body, parse_error);
            if (!device_code.has_value()) {
                return json_err(400, "GROK_DEVICE_CODE_REQUIRED", parse_error);
            }

            const GrokDevicePollResult poll =
                poll_grok_device_code_once(*device_code);
            const bool authenticated = poll.status == "authorized" &&
                has_saved_grok_auth();
            int status = 200;
            if (poll.status == "failed") {
                status = poll.status_code == 0 ? 502
                    : poll.status_code == 401 ? 401
                    : 400;
            } else if (poll.status == "expired") {
                status = 400;
            }
            crow::response r(status);
            r.add_header("Content-Type", "application/json");
            r.body = grok_device_poll_to_json(poll, authenticated).dump();
            return with_cors(req, std::move(r));
        });

        // GET /api/sessions/:id/model: 返回当前 session model state。
        CROW_ROUTE(app, "/api/sessions/<string>/model").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& sid) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_registry) return crow::response(503);

            std::string workspace_hash;
            if (auto w = req.url_params.get("workspace")) workspace_hash = w;

            auto state = current_model_state_for_session(sid, workspace_hash);
            if (!state.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"session not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            crow::response r(model_state_to_json(*state).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // POST /api/sessions/:id/model/reload: force an on-demand profile
        // recheck for this session only. GET above remains side-effect free.
        CROW_ROUTE(app, "/api/sessions/<string>/model/reload").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& sid) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_registry) return crow::response(503);

            auto result = deps.session_registry->reload_model_profile(sid, true);
            if (!result.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"session not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (!result->ok) {
                crow::response r(500);
                r.body = json{
                    {"error", "MODEL_RELOAD_FAILED"},
                    {"message", result->error.empty()
                        ? "model profile reload failed"
                        : result->error},
                }.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            json body{
                {"outcome", to_string(result->outcome)},
                {"model_state", model_state_to_json(result->state)},
            };
            if (!result->warning.empty()) body["warning"] = result->warning;
            crow::response r(body.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // POST /api/sessions/:id/model body {name}: 切当前 effective model
        CROW_ROUTE(app, "/api/sessions/<string>/model").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& sid) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            if (!deps.session_registry) return crow::response(503);

            // 校验 session 存在
            if (!deps.session_registry->acquire(sid)) {
                crow::response r(404);
                r.body = R"({"error":"session not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            std::string name;
            try {
                auto j = json::parse(req.body);
                name = j.value("name", std::string{});
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (name.empty()) {
                crow::response r(400);
                r.body = R"({"error":"name required"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            std::optional<ModelProfile> entry;
            {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                entry = find_model_by_name(*deps.app_config, name);
            }
            if (!entry.has_value()) {
                crow::response r(400);
                r.body = json{{"error", "Unknown model name: " + name}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            SessionModelState state;
            std::string error;
            if (!deps.session_registry->switch_model(sid, *entry, &state, &error)) {
                crow::response r(error == "session not found" ? 404 : 500);
                r.body = json{{"error", error.empty() ? "model switch failed" : error}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            // 用户在会话里换了模型:下一个新会话沿用它(开关在 web_ui.new_session_last_model)。
            remember_last_selected_model(name);

            crow::response r(model_state_to_json(state).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // Session reasoning updates the provider snapshot for the next request.
        CROW_ROUTE(app, "/api/sessions/<string>/reasoning").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& sid) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_registry) return crow::response(503);
            auto failure = [&](int status, const char* code, const std::string& message) {
                crow::response response(status);
                response.add_header("Content-Type", "application/json");
                response.body = json{{"error", code}, {"message", message}}.dump();
                return with_cors(req, std::move(response));
            };
            const auto body = json::parse(req.body, nullptr, false);
            if (!body.is_object() || !body.contains("effort") ||
                (!body["effort"].is_null() && !body["effort"].is_string())) {
                return failure(400, "INVALID_REASONING_EFFORT", "effort must be a string or null");
            }
            const std::optional<std::string> effort = body["effort"].is_null()
                ? std::nullopt : std::optional<std::string>{body["effort"].get<std::string>()};
            SessionReasoningResult result;
            try {
                result = deps.session_registry->set_reasoning_effort(sid, effort);
            } catch (...) {
                return failure(500, "REASONING_UPDATE_FAILED", "reasoning update failed");
            }
            switch (result.status) {
                case SessionReasoningStatus::UnknownSession:
                    return failure(404, "SESSION_NOT_FOUND", result.error);
                case SessionReasoningStatus::InvalidEffort:
                    return failure(400, "INVALID_REASONING_EFFORT", result.error);
                case SessionReasoningStatus::Unavailable:
                    return failure(409, "MODEL_UNAVAILABLE", result.error);
                case SessionReasoningStatus::Failed:
                    return failure(500, "REASONING_UPDATE_FAILED", result.error);
                case SessionReasoningStatus::Updated:
                    break;
            }
            crow::response response(model_state_to_json(result.state).dump());
            response.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(response));
        });

        CROW_ROUTE(app, "/api/config/model-order").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/model-order").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            auto json_err = [&](int status, const char* code, const std::string& msg) {
                crow::response r(status);
                r.body = json{{"error", code}, {"message", msg}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };
            const auto body = json::parse(req.body, nullptr, false);
            if (body.is_discarded()) return json_err(400, "BAD_JSON", "invalid JSON body");
            if (!body.is_object() || !body.contains("names") ||
                !body["names"].is_array() ||
                !std::all_of(body["names"].begin(), body["names"].end(),
                    [](const json& name) { return name.is_string(); })) {
                return json_err(400, "BAD_REQUEST", "expected {names: string[]}");
            }

            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            SettingsMutationOptions options;
            options.config_path = deps.config_path;
            options.live_config = deps.app_config;
            const auto result = reorder_saved_models_setting(
                body["names"].get<std::vector<std::string>>(), options);
            if (!result.ok) {
                const bool conflict = result.error_code == "MODEL_ORDER_CONFLICT";
                return json_err(conflict ? 409 : 500,
                    conflict ? "MODEL_ORDER_CONFLICT" : "PERSIST_FAILED", result.error);
            }
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = json{{"ok", true}}.dump();
            return with_cors(req, std::move(r));
        });

        // POST /api/models: 新增 saved_models 条目。body = SavedModelDraft JSON。
        // 失败时 cfg 不变;落盘失败时 cfg 内存回滚保持与磁盘一致。
        CROW_ROUTE(app, "/api/models").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            auto json_err = [&](int status, const char* code, const std::string& msg) {
                crow::response r(status);
                r.body = json{{"error", code}, {"message", msg}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };

            json body;
            try { body = json::parse(req.body); }
            catch (const std::exception& e) {
                return json_err(400, "BAD_JSON", std::string("invalid JSON body: ") + e.what());
            }
            std::string err;
            auto draft = parse_model_draft(body, err);
            if (!draft) return json_err(400, "BAD_REQUEST", err);

            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            SettingsMutationOptions options;
            options.config_path = deps.config_path;
            options.live_config = deps.app_config;
            const auto result = add_saved_model_setting(*draft, options);
            if (!result.ok) {
                const bool validation =
                    result.error_kind == SettingsMutationErrorKind::Validation;
                const bool conflict = result.error_code == "NAME_TAKEN";
                return json_err(
                    conflict ? 409 : (validation ? 400 : 500),
                    validation
                        ? (result.error_code.empty()
                            ? "MODEL_VALIDATION"
                            : result.error_code.c_str())
                        : "PERSIST_FAILED",
                    result.error);
            }

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            const auto added = std::find_if(
                deps.app_config->saved_models.begin(),
                deps.app_config->saved_models.end(),
                [&](const ModelProfile& profile) {
                    return profile.name == draft->name;
                });
            refresh_image_generation_tool_locked();
            r.body = profile_to_json(*added).dump();
            request_model_reasoning_sync(added->name);
            return with_cors(req, std::move(r));
        });

        // PUT /api/models/<name>: 更新 saved_models 条目(可改名)。
        CROW_ROUTE(app, "/api/models/<string>").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& url_name) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            auto json_err = [&](int status, const char* code, const std::string& msg) {
                crow::response r(status);
                r.body = json{{"error", code}, {"message", msg}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };

            const auto decoded_name = utils::percent_decode_path_segment(url_name);
            if (!decoded_name.has_value()) {
                return json_err(400, "BAD_REQUEST",
                                "invalid percent-encoding in model name");
            }

            json body;
            try { body = json::parse(req.body); }
            catch (const std::exception& e) {
                return json_err(400, "BAD_JSON", std::string("invalid JSON body: ") + e.what());
            }
            std::string err;
            auto draft = parse_model_draft(body, err);
            if (!draft) return json_err(400, "BAD_REQUEST", err);

            ModelProfile updated;
            {
                std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
                SettingsMutationOptions options;
                options.config_path = deps.config_path;
                options.live_config = deps.app_config;
                const auto result = update_saved_model_setting(
                    *decoded_name,
                    *draft,
                    options);
                if (!result.ok) {
                    const bool validation =
                        result.error_kind == SettingsMutationErrorKind::Validation;
                    const bool conflict = result.error_code == "NAME_TAKEN";
                    const bool not_found = result.error_code == "NOT_FOUND";
                    return json_err(
                        conflict ? 409 : (not_found ? 404 : (validation ? 400 : 500)),
                        validation
                            ? (result.error_code.empty()
                                ? "MODEL_VALIDATION"
                                : result.error_code.c_str())
                            : "PERSIST_FAILED",
                        result.error);
                }

                refresh_image_generation_tool_locked();
                // 找到刚改完的条目(name 可能与 decoded_name 不同)，并在解锁前
                // 复制；后续 registry 同步会自行获取同一 config 锁。
                const auto found = std::find_if(
                    deps.app_config->saved_models.begin(),
                    deps.app_config->saved_models.end(),
                    [&](const ModelProfile& profile) {
                        return profile.name == draft->name;
                    });
                if (found == deps.app_config->saved_models.end()) {
                    return json_err(500, "INVARIANT_BROKEN",
                                    "post-update entry not found in saved_models");
                }
                updated = *found;
            }
            if (deps.session_registry && updated.name == *decoded_name) {
                deps.session_registry->sync_model_context_window(*decoded_name, updated);
            }
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = profile_to_json(updated).dump();
            request_model_reasoning_sync(updated.name);
            return with_cors(req, std::move(r));
        });

        // DELETE /api/models/<name>: 删除 saved_models 条目。若删除 default,
        // 清空 default_model_name;若 busy active session 正在使用则拒绝。
        CROW_ROUTE(app, "/api/models/<string>").methods(crow::HTTPMethod::Delete)
        ([this](const crow::request& req, const std::string& url_name) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            auto json_err = [&](int status, const char* code, const std::string& msg) {
                crow::response r(status);
                r.body = json{{"error", code}, {"message", msg}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };

            const auto decoded_name = utils::percent_decode_path_segment(url_name);
            if (!decoded_name.has_value()) {
                return json_err(400, "BAD_REQUEST",
                                "invalid percent-encoding in model name");
            }

            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            SettingsMutationOptions options;
            options.config_path = deps.config_path;
            options.live_config = deps.app_config;
            const auto result = remove_saved_model_setting(
                *decoded_name,
                [this](const std::string& name) {
                    return deps.session_registry &&
                        deps.session_registry
                            ->model_profile_used_by_busy_session(name);
                },
                options);
            if (!result.ok) {
                const bool validation =
                    result.error_kind == SettingsMutationErrorKind::Validation;
                const bool busy = result.error_code == "MODEL_IN_USE";
                const bool not_found = result.error_code == "NOT_FOUND";
                return json_err(
                    busy ? 409 : (not_found ? 404 : (validation ? 400 : 500)),
                    busy
                        ? "MODEL_IN_USE"
                        : (validation
                            ? (result.error_code.empty()
                                ? "MODEL_VALIDATION"
                                : result.error_code.c_str())
                            : "PERSIST_FAILED"),
                    result.error);
            }

            refresh_image_generation_tool_locked();

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = json{{"ok", true}}.dump();
            return with_cors(req, std::move(r));
        });

        // POST /api/config/default-model body {name}: 设置 cfg.default_model_name。
        // name 必须存在于 saved_models。
        CROW_ROUTE(app, "/api/config/default-model").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            auto json_err = [&](int status, const char* code, const std::string& msg) {
                crow::response r(status);
                r.body = json{{"error", code}, {"message", msg}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };

            json body;
            try { body = json::parse(req.body); }
            catch (const std::exception& e) {
                return json_err(400, "BAD_JSON", std::string("invalid JSON body: ") + e.what());
            }
            if (!body.is_object() || !body.contains("name") || !body["name"].is_string()) {
                return json_err(400, "BAD_REQUEST", "expected {name: string}");
            }
            std::string name = body["name"].get<std::string>();

            {
                std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
                SettingsMutationOptions options;
                options.config_path = deps.config_path;
                options.live_config = deps.app_config;
                const auto result = set_default_model_setting(name, options);
                if (!result.ok) {
                    const bool not_found =
                        result.error_kind == SettingsMutationErrorKind::Validation;
                    return json_err(
                        not_found ? 404 : 500,
                        not_found ? "NOT_FOUND" : "PERSIST_FAILED",
                        result.error);
                }
            }
            // 设默认模型也是一次选择(首页模型菜单、模型设置里的星标)。
            remember_last_selected_model(name);

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = json{{"default_model_name", name}}.dump();
            return with_cors(req, std::move(r));
        });
    }
} // namespace acecode::web
