// routes_workspaces.cpp — Route registrations extracted from server.cpp
#include "utils/abandonable_call.hpp"
#include "utils/atomic_file.hpp"
// Parse the Windows ACL helper before Crow, then expose Crow's HTTP aliases.
#ifdef DELETE
#undef DELETE
#endif
#include "web/server_impl.hpp"
#include "session/session_load_metrics.hpp"
#include "web/project_creation.hpp"
#include "session/composer_content.hpp"
#include "session/pasted_text_attachment.hpp"

#include <cstddef>
#include <fstream>
#include <mutex>
#include <stdexcept>

namespace acecode::web {

using nlohmann::json;

namespace {

json read_workspace_draft_strict(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return json{{"text", ""}};
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("failed to read workspace draft");
    auto draft = json::parse(input);
    if (!draft.is_object() || !draft.contains("text") || !draft["text"].is_string()) {
        throw std::runtime_error("invalid workspace draft");
    }
    json result{{"text", draft["text"]}};
    if (draft.contains("composer_content") && !draft["composer_content"].is_null()) {
        auto normalized = normalize_composer_content(draft["composer_content"]);
        if (!normalized.ok) throw std::runtime_error(normalized.error);
        result["text"] = std::move(normalized.text);
        result["composer_content"] = std::move(normalized.content);
    }
    return result;
}

// GET reports an unreadable draft as an error. PUT and DELETE pass
// tolerate_invalid: a draft this build cannot read (for example one written by
// a later version with part types it does not know) is treated as empty, so a
// PUT overwrites it and DELETE simply does not match. Without this, one such
// file would make the home composer fail with 500 forever.
json read_workspace_draft(const std::filesystem::path& path, bool tolerate_invalid) {
    if (!tolerate_invalid) return read_workspace_draft_strict(path);
    try {
        return read_workspace_draft_strict(path);
    } catch (const std::exception& e) {
        LOG_WARN("[web] unreadable workspace draft treated as empty path=" +
                 path_to_utf8(path) + " error=" + e.what());
        return json{{"text", ""}};
    }
}

json opencode_import_status_to_json(const OpencodeImportJobStatus& status) {
    return json{
        {"job_id", status.job_id},
        {"workspace_hash", status.workspace_hash},
        {"state", status.state},
        {"imported", status.imported},
        {"total", status.total},
        {"failed", status.failed},
        {"skipped", status.skipped},
        {"current_title", status.current_title},
        {"error", status.error},
        {"session_ids", status.session_ids},
    };
}

json opencode_import_preview_to_json(const OpencodeImportPreview& preview) {
    json sessions = json::array();
    for (const auto& session : preview.sessions) {
        sessions.push_back(json{
            {"id", session.opencode_session_id},
            {"title", session.title},
            {"directory", session.directory},
            {"provider", session.provider},
            {"model", session.model},
            {"archived", session.archived},
            {"time_created_ms", session.time_created_ms},
            {"time_updated_ms", session.time_updated_ms},
            {"time_archived_ms", session.time_archived_ms},
            {"message_count", session.message_count},
            {"part_count", session.part_count},
            {"source_database", session.source_database},
        });
    }
    return json{
        {"available", preview.available},
        {"count", preview.count},
        {"source_database", preview.source_database},
        {"error", preview.error},
        {"sessions", sessions},
    };
}

int project_creation_http_status(ProjectCreationError error) {
    switch (error) {
        case ProjectCreationError::NameRequired:
        case ProjectCreationError::ParentMustBeAbsolute:
        case ProjectCreationError::ParentNotFound:
        case ProjectCreationError::ParentNotDirectory:
            return 400;
        case ProjectCreationError::TargetExists:
            return 409;
        case ProjectCreationError::CreateFailed:
            return 500;
        case ProjectCreationError::None:
            return 200;
    }
    return 500;
}

} // namespace

void WebServer::Impl::register_workspaces() {
        CROW_ROUTE(app, "/api/workspaces/<string>/session-sidebar")
            .methods(crow::HTTPMethod::GET, crow::HTTPMethod::POST, crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string& hash) {
            return handle_sidebar_sessions(req, hash);
        });
        CROW_ROUTE(app, "/api/session-sidebar")
            .methods(crow::HTTPMethod::GET, crow::HTTPMethod::POST, crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return handle_sidebar_sessions(req, {});
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/draft").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/draft")
            .methods(crow::HTTPMethod::GET, crow::HTTPMethod::PUT, crow::HTTPMethod::DELETE)
        ([this](const crow::request& req, const std::string& hash) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto respond = [&](int status, json body) {
                crow::response response(status, body.dump());
                response.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(response));
            };
            const auto location = workspace_draft_location(hash);
            if (!location) return respond(404, {{"error", "workspace not found"}});
            const std::string& workspace_hash = location->workspace_hash;
            const std::filesystem::path& directory = location->draft_dir;
            json requested;
            if (req.method != crow::HTTPMethod::GET) {
                std::string text;
                json content;
                if (auto error = parse_session_input_draft_request(req, text, content)) {
                    return std::move(*error);
                }
                requested = json{{"text", std::move(text)}};
                if (content.is_object()) requested["composer_content"] = std::move(content);
            }
            try {
                // The shared daemon owns all home drafts. Serialize conditional
                // clears with writes, including atomic_write_file's temp file.
                static std::mutex draft_mutex;
                std::lock_guard<std::mutex> lock(draft_mutex);
                const auto path = directory / "input_draft.json";
                auto draft = read_workspace_draft(
                    path, /*tolerate_invalid=*/req.method != crow::HTTPMethod::GET);
                const bool clearing = req.method == crow::HTTPMethod::DELETE;
                const bool matched = clearing && draft == requested;
                if (req.method == crow::HTTPMethod::PUT || matched) {
                    draft = clearing ? json{{"text", ""}} : std::move(requested);
                    if (!atomic_write_file(path_to_utf8(path), draft.dump(), true)) {
                        return respond(500, {{"error", "failed to save workspace draft"}});
                    }
                    // Drop pasted-text attachments the saved draft no longer
                    // references. Still under draft_mutex, so no concurrent
                    // save can be referencing them; the age gate protects an
                    // upload whose referencing draft is still being debounced.
                    const auto pruned = prune_workspace_draft_attachments(
                        location->attachment_project_dir, draft,
                        kWorkspaceDraftAttachmentMinAge);
                    if (pruned > 0) {
                        LOG_INFO("[web] pruned workspace draft attachments count=" +
                                 std::to_string(pruned) + " workspace=" +
                                 (workspace_hash.empty() ? std::string("__no_workspace__")
                                                         : workspace_hash));
                    }
                }
                draft["workspace_hash"] = workspace_hash;
                if (clearing) draft["cleared"] = matched;
                return respond(200, std::move(draft));
            } catch (const std::exception&) {
                return respond(500, {{"error", "failed to access workspace draft"}});
            }
        });
        // Home draft attachments: pasted text too large to stay inline in the
        // home draft. Stored under <attachment_project_dir>/attachments/
        // .workspace-draft/ and copied into a session with
        // POST /api/sessions/:id/attachments {from_workspace_draft} right
        // before sending. Only pasted-text snapshots are accepted here.
        CROW_ROUTE(app, "/api/workspaces/<string>/draft/attachments").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/draft/attachments/<string>/blob").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/draft/attachments").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& hash) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto respond = [&](int status, json body) {
                crow::response response(status, body.dump());
                response.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(response));
            };
            const auto location = workspace_draft_location(hash);
            if (!location) return respond(404, {{"error", "workspace not found"}});

            json body;
            try {
                body = json::parse(req.body);
            } catch (const std::exception& e) {
                return respond(400, {{"error", std::string("bad json: ") + e.what()}});
            }
            if (!body.is_object()) return respond(400, {{"error", "request body must be an object"}});
            if (body.contains("source_path") || body.contains("reference_only") ||
                body.contains("from_workspace_draft")) {
                return respond(400, {{"error",
                    "workspace draft attachments only accept pasted text data"}});
            }
            json metadata = json::object();
            std::string error;
            if (!apply_pasted_text_upload_metadata(body, metadata, error)) {
                return respond(400, {{"error", error}});
            }
            if (!metadata.contains("origin")) {
                return respond(400, {{"error",
                    "workspace draft attachments require origin \"pasted_text\""}});
            }
            const std::string name = body.contains("name") && body["name"].is_string()
                ? body["name"].get<std::string>() : std::string{};
            const std::string mime_type = body.contains("mime_type") && body["mime_type"].is_string()
                ? body["mime_type"].get<std::string>() : std::string{};
            if (!body.contains("data_base64") || !body["data_base64"].is_string()) {
                return respond(400, {{"error", "data_base64 is required"}});
            }
            auto decoded = base64_decode(body["data_base64"].get_ref<const std::string&>());
            if (!decoded.has_value()) {
                return respond(400, {{"error", "invalid base64 attachment data"}});
            }
            body = json();  // release the encoded copy before writing
            auto record = save_attachment(
                path_to_utf8(location->attachment_project_dir),
                kWorkspaceDraftAttachmentOwner, name, mime_type, *decoded, &error, metadata);
            if (!record) {
                return respond(400, {{"error", error.empty() ? "failed to save attachment" : error}});
            }
            // The persisted record keeps the session-shaped blob_url that
            // save_attachment writes; that URL is never served. Clients read
            // the workspace blob route below instead.
            auto attachment = attachment_to_json(*record);
            attachment["blob_url"] = "/api/workspaces/" +
                (location->workspace_hash.empty() ? std::string("__no_workspace__")
                                                  : location->workspace_hash) +
                "/draft/attachments/" + record->id + "/blob";
            return respond(201, {{"attachment", std::move(attachment)}});
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/draft/attachments/<string>/blob").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& hash, const std::string& attachment_id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto respond = [&](int status, json body) {
                crow::response response(status, body.dump());
                response.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(response));
            };
            const auto location = workspace_draft_location(hash);
            if (!location) return respond(404, {{"error", "workspace not found"}});
            std::string error;
            const auto record = load_attachment(
                path_to_utf8(location->attachment_project_dir),
                kWorkspaceDraftAttachmentOwner, attachment_id, &error);
            if (!record) {
                return respond(404, {{"error", error.empty() ? "attachment not found" : error}});
            }
            auto bytes = read_attachment_bytes(*record, kMaxAttachmentBytes, &error);
            if (!bytes) {
                return respond(404, {{"error", error.empty() ? "attachment not found" : error}});
            }
            crow::response r(200);
            r.body = std::move(*bytes);
            r.add_header("Content-Type", record->mime_type.empty()
                ? "application/octet-stream"
                : record->mime_type);
            r.add_header("Cache-Control", "private, max-age=3600");
            return with_cors(req, std::move(r));
        });
        CROW_ROUTE(app, "/api/workspaces").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/pick-folder").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/order").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/projects/defaults").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/projects").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/sessions").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/opencode-import").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/opencode-import/<string>").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/resume").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/archive").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/title").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/draft").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/todos").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&, const std::string&) {
            return cors_preflight(req);
        });

        CROW_ROUTE(app, "/api/workspaces").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            json arr = json::array();
            std::unordered_set<std::string> seen;
            if (deps.workspace_registry) {
                deps.workspace_registry->scan(projects_dir());
                if (global_session_search) {
                    global_session_search->request_discovery();
                }
                // Newest update among this workspace's loaded tasks, including those no
                // page subscribes to (scheduled runs, IM channels). Memory only: the
                // sidebar polls this route, and status snapshots cover the rest.
                std::unordered_map<std::string, std::string> active_updated_at;
                if (deps.session_client) {
                    for (const auto& s : deps.session_client->list_sessions()) {
                        if (s.no_workspace || !s.parent_session_id.empty()) continue;
                        auto& latest = active_updated_at[s.workspace_hash];
                        if (s.updated_at > latest) latest = s.updated_at;
                    }
                }
                for (const auto& m : deps.workspace_registry->list()) {
                    auto item = workspace_to_json(m);
                    if (const auto latest = active_updated_at.find(m.hash);
                        latest != active_updated_at.end() && !latest->second.empty()) {
                        item["active_updated_at"] = latest->second;
                    }
                    arr.push_back(std::move(item));
                    seen.insert(m.hash);
                }
            }
            auto compat = compatibility_workspace();
            if (!deps.workspace_registry && !compat.hash.empty() && !seen.count(compat.hash)) {
                arr.push_back(workspace_to_json(compat));
            }
            crow::response r(arr.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/workspaces/order").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto respond = [&](int status, json body) {
                crow::response response(status, body.dump());
                response.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(response));
            };
            if (!deps.workspace_registry) {
                return respond(503, {{"error", "WORKSPACE_REGISTRY_UNAVAILABLE"},
                                     {"message", "workspace registry unavailable"}});
            }
            std::vector<std::string> hashes;
            try {
                const auto body = json::parse(req.body);
                if (!body.is_object() || !body.contains("hashes") || !body["hashes"].is_array()) {
                    return respond(400, {{"error", "BAD_REQUEST"}, {"message", "hashes array required"}});
                }
                for (const auto& hash : body["hashes"]) {
                    if (!hash.is_string()) {
                        return respond(400, {{"error", "BAD_REQUEST"}, {"message", "hashes must contain strings"}});
                    }
                    hashes.push_back(hash.get<std::string>());
                }
            } catch (const std::exception&) {
                return respond(400, {{"error", "BAD_REQUEST"}, {"message", "invalid workspace order JSON"}});
            }

            using acecode::desktop::WorkspaceOrderStatus;
            const auto status = deps.workspace_registry->set_order(projects_dir(), hashes);
            if (status == WorkspaceOrderStatus::InvalidOrder) {
                return respond(400, {{"error", "BAD_REQUEST"}, {"message", "hashes must be nonempty and unique"}});
            }
            if (status == WorkspaceOrderStatus::Conflict) {
                return respond(409, {{"error", "WORKSPACE_ORDER_CONFLICT"},
                                     {"message", "workspace list changed; refresh before reordering"}});
            }
            if (status == WorkspaceOrderStatus::WriteFailed) {
                return respond(500, {{"error", "PERSIST_FAILED"}, {"message", "failed to save workspace order"}});
            }
            return respond(200, {{"hashes", hashes}});
        });

        CROW_ROUTE(app, "/api/workspaces").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.workspace_registry) {
                crow::response r(503);
                r.body = R"({"error":"workspace registry unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            std::string cwd;
            try {
                auto j = json::parse(req.body);
                cwd = j.value("cwd", std::string{});
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (cwd.empty()) {
                crow::response r(400);
                r.body = R"({"error":"cwd required"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto m = deps.workspace_registry->register_new(projects_dir(), cwd);
            if (global_session_search) {
                global_session_search->request_discovery();
            }
            LOG_INFO("[web] workspace registered hash=" + m.hash + " cwd=" + m.cwd);
            crow::response r(201);
            r.body = workspace_to_json(m).dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // 「编辑项目」:名称 / 图标 / 附加文件夹。必须注册在 /api/workspaces/order、
        // /api/workspaces/pick-folder 之后 —— Crow 在静态段与 <string> 同时匹配时
        // 取注册更早的规则,静态路由因此不会被这里抢走。
        CROW_ROUTE(app, "/api/workspaces/<string>").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });

        CROW_ROUTE(app, "/api/workspaces/<string>").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& hash) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto respond = [&](int status, json body) {
                crow::response response(status, body.dump());
                response.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(response));
            };
            if (!deps.workspace_registry) {
                return respond(503, {{"error", "WORKSPACE_REGISTRY_UNAVAILABLE"},
                                     {"message", "workspace registry unavailable"}});
            }
            // resolve_workspace 只接受 16 位 hex 的持久化目录,顺带挡住路径穿越。
            const auto existing = resolve_workspace(hash);
            if (!existing || existing->hash != hash) {
                return respond(404, {{"error", "WORKSPACE_NOT_FOUND"},
                                     {"message", "workspace not found"}});
            }

            acecode::desktop::WorkspaceProfileUpdate update;
            update.icon = existing->icon;
            update.extra_folders = existing->extra_folders;
            try {
                const auto body = json::parse(req.body);
                if (!body.is_object() || !body.contains("name") || !body["name"].is_string()) {
                    return respond(400, {{"error", "BAD_REQUEST"}, {"message", "name required"}});
                }
                std::string name = body["name"].get<std::string>();
                const auto first = name.find_first_not_of(" \t\r\n");
                const auto last = name.find_last_not_of(" \t\r\n");
                update.name = first == std::string::npos ? std::string{} : name.substr(first, last - first + 1);
                // icon / extra_folders 缺省 = 保持原值;icon:null = 恢复默认图标。
                if (body.contains("icon")) {
                    update.icon = {};
                    const auto& icon = body["icon"];
                    if (icon.is_object()) {
                        if (icon.contains("id") && icon["id"].is_string()) update.icon.id = icon["id"].get<std::string>();
                        if (icon.contains("color") && icon["color"].is_string()) update.icon.color = icon["color"].get<std::string>();
                    } else if (!icon.is_null()) {
                        return respond(400, {{"error", "BAD_REQUEST"}, {"message", "icon must be an object or null"}});
                    }
                }
                if (body.contains("extra_folders")) {
                    if (!body["extra_folders"].is_array()) {
                        return respond(400, {{"error", "BAD_REQUEST"}, {"message", "extra_folders must be an array"}});
                    }
                    update.extra_folders.clear();
                    for (const auto& folder : body["extra_folders"]) {
                        if (!folder.is_string()) {
                            return respond(400, {{"error", "BAD_REQUEST"}, {"message", "extra_folders must contain strings"}});
                        }
                        update.extra_folders.push_back(folder.get<std::string>());
                    }
                }
            } catch (const std::exception&) {
                return respond(400, {{"error", "BAD_REQUEST"}, {"message", "invalid workspace JSON"}});
            }

            using acecode::desktop::WorkspaceProfileStatus;
            acecode::desktop::WorkspaceMeta saved;
            std::string error;
            const auto status = deps.workspace_registry->update_profile(
                projects_dir(), hash, update, &saved, error);
            if (status == WorkspaceProfileStatus::NotFound) {
                return respond(404, {{"error", "WORKSPACE_NOT_FOUND"}, {"message", "workspace not found"}});
            }
            if (status == WorkspaceProfileStatus::Invalid) {
                return respond(400, {{"error", "BAD_REQUEST"}, {"message", error}});
            }
            if (status == WorkspaceProfileStatus::WriteFailed) {
                return respond(500, {{"error", "PERSIST_FAILED"}, {"message", error}});
            }
            if (global_session_search) global_session_search->request_discovery();
            LOG_INFO("[web] workspace profile updated hash=" + hash +
                     " extra_folders=" + std::to_string(saved.extra_folders.size()));
            return respond(200, workspace_to_json(saved));
        });

        // 「移除本地项目」:只把 desktop_visible 写成 false,不删会话数据与磁盘文件。
        // Desktop 壳走自己的 aceDesktop_removeWorkspace(顺带维护活动项目),这里给
        // 没有桥接的网页模式用。
        CROW_ROUTE(app, "/api/workspaces/<string>").methods(crow::HTTPMethod::Delete)
        ([this](const crow::request& req, const std::string& hash) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto respond = [&](int status, json body) {
                crow::response response(status, body.dump());
                response.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(response));
            };
            if (!deps.workspace_registry) {
                return respond(503, {{"error", "WORKSPACE_REGISTRY_UNAVAILABLE"},
                                     {"message", "workspace registry unavailable"}});
            }
            const auto existing = resolve_workspace(hash);
            if (!existing || existing->hash != hash ||
                !deps.workspace_registry->hide(projects_dir(), hash)) {
                return respond(404, {{"error", "WORKSPACE_NOT_FOUND"}, {"message", "workspace not found"}});
            }
            if (global_session_search) global_session_search->request_discovery();
            LOG_INFO("[web] workspace hidden hash=" + hash);
            return respond(200, {{"ok", true}});
        });

        CROW_ROUTE(app, "/api/projects/defaults").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            crow::response r(json{
                {"parent_dir", default_project_parent_directory(projects_dir())},
            }.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/projects").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.workspace_registry) {
                crow::response r(503);
                r.body = R"({"error":"workspace registry unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            std::string name;
            std::string parent_dir;
            try {
                const auto body = json::parse(req.body);
                if (!body.is_object()) throw std::runtime_error("object required");
                if (auto it = body.find("name"); it != body.end()) {
                    if (!it->is_string()) throw std::runtime_error("name must be a string");
                    name = it->get<std::string>();
                }
                if (auto it = body.find("parent_dir"); it != body.end() && !it->is_null()) {
                    if (!it->is_string()) {
                        throw std::runtime_error("parent_dir must be a string");
                    }
                    parent_dir = it->get<std::string>();
                }
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", "PROJECT_BAD_REQUEST"},
                              {"message", std::string("请求格式错误：") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto created = create_project_directory(name, parent_dir, projects_dir());
            if (!created.ok()) {
                crow::response r(project_creation_http_status(created.error));
                r.body = json{
                    {"error", project_creation_error_code(created.error)},
                    {"message", created.message},
                    {"directory_name", created.directory_name},
                    {"parent_dir", created.parent_dir},
                    {"project_dir", created.project_dir},
                    {"sanitized", created.sanitized},
                }.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto workspace = deps.workspace_registry->register_new(
                projects_dir(), created.project_dir);
            if (global_session_search) {
                global_session_search->request_discovery();
            }
            json body = workspace_to_json(workspace);
            body["requested_name"] = created.requested_name;
            body["directory_name"] = created.directory_name;
            body["parent_dir"] = created.parent_dir;
            body["project_dir"] = created.project_dir;
            body["sanitized"] = created.sanitized;
            LOG_INFO("[web] project created cwd=" + created.project_dir +
                     " workspace_hash=" + workspace.hash);
            crow::response r(201);
            r.body = body.dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/workspaces/pick-folder").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.native_folder_picker_enabled) {
                crow::response r(501);
                r.body = R"({"error":"native folder picker unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (!deps.workspace_registry) {
                crow::response r(503);
                r.body = R"({"error":"workspace registry unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (!deps.native_folder_picker) {
                crow::response r(503);
                r.body = R"({"error":"native folder picker callback unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto picked = deps.native_folder_picker();
            if (!picked || picked->empty()) {
                crow::response r(200);
                r.body = "null";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            std::string cwd = *picked;
            for (auto& c : cwd) {
                if (c == '\\') c = '/';
            }
            auto m = deps.workspace_registry->register_new(projects_dir(), cwd);
            if (global_session_search) {
                global_session_search->request_discovery();
            }
            LOG_INFO("[web] native folder picker registered workspace hash=" + m.hash + " cwd=" + m.cwd);
            crow::response r(200);
            r.body = workspace_to_json(m).dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // webapp 兼容模式(Edge --app,无 webview bridge)的「在资源管理器中打开」。
        // 路径有效性校验(绝对路径 / 现存普通文件或目录)在回调内通过
        // desktop::open_path_in_file_manager 完成,这里只做形参与门控。
        CROW_ROUTE(app, "/api/open-in-explorer").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.open_in_explorer) {
                crow::response r(501);
                r.body = R"({"error":"open in explorer unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            std::string path;
            try {
                auto j = json::parse(req.body);
                path = j.value("path", std::string{});
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (path.empty()) {
                crow::response r(400);
                r.body = R"({"error":"path required"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto error = deps.open_in_explorer(path);
            if (error.has_value()) {
                crow::response r(400);
                r.body = json{{"ok", false}, {"error", *error}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            LOG_INFO("[web] open-in-explorer path=" + path);
            crow::response r(200);
            r.body = R"({"ok":true})";
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/opencode-import").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& hash) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            const std::string project_dir = workspace_project_dir(*ws);
            auto preview = preview_opencode_import(ws->cwd, project_dir);
            crow::response r(opencode_import_preview_to_json(preview).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/opencode-import").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& hash) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            OpencodeImportOptions opts;
            opts.workspace_hash = ws->hash;
            opts.cwd = ws->cwd;
            opts.project_dir = workspace_project_dir(*ws);
            try {
                const auto body = json::parse(req.body.empty() ? "{}" : req.body);
                if (auto it = body.find("session_ids"); it != body.end()) {
                    if (!it->is_array()) {
                        crow::response r(400);
                        r.body = R"({"error":"session_ids array required"})";
                        r.add_header("Content-Type", "application/json");
                        return with_cors(req, std::move(r));
                    }
                    opts.selected_session_ids_provided = true;
                    for (const auto& item : *it) {
                        if (!item.is_string()) {
                            crow::response r(400);
                            r.body = R"({"error":"session_ids must contain strings"})";
                            r.add_header("Content-Type", "application/json");
                            return with_cors(req, std::move(r));
                        }
                        opts.selected_session_ids.push_back(item.get<std::string>());
                    }
                }
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            const std::string job_id = SessionStorage::generate_session_id();
            OpencodeImportJobStatus initial;
            initial.job_id = job_id;
            initial.workspace_hash = ws->hash;
            initial.state = "pending";
            if (opts.selected_session_ids_provided) {
                initial.total = static_cast<int>(opts.selected_session_ids.size());
            }
            {
                std::lock_guard<std::mutex> lk(opencode_import_runtime->mu);
                opencode_import_runtime->jobs[job_id] = initial;
            }

            auto run_import = deps.run_opencode_import;
            if (!run_import) run_import = import_opencode_sessions;
            spawn_owned_detached("opencode-import",
                [runtime = opencode_import_runtime,
                 search = std::weak_ptr<GlobalSessionSearchService>(global_session_search),
                 job_id, opts, run_import = std::move(run_import)] {
                    const auto publish = [runtime, job_id](const OpencodeImportJobStatus& next) {
                        auto copy = next;
                        copy.job_id = job_id;
                        std::lock_guard<std::mutex> lock(runtime->mu);
                        runtime->jobs[job_id] = std::move(copy);
                    };
                    OpencodeImportJobStatus final_status;
                    try {
                        final_status = run_import(opts, publish);
                    } catch (const std::exception& e) {
                        final_status.state = "failed";
                        final_status.error = e.what();
                    } catch (...) {
                        final_status.state = "failed";
                        final_status.error = "import failed";
                    }
                    final_status.job_id = job_id;
                    final_status.workspace_hash = opts.workspace_hash;
                    publish(final_status);
                    if (auto service = search.lock()) service->invalidate_project(opts.workspace_hash);
                });

            crow::response r(202);
            r.body = opencode_import_status_to_json(initial).dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/opencode-import/<string>").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& hash, const std::string& job_id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            std::lock_guard<std::mutex> lk(opencode_import_runtime->mu);
            auto it = opencode_import_runtime->jobs.find(job_id);
            if (it == opencode_import_runtime->jobs.end() || it->second.workspace_hash != ws->hash) {
                crow::response r(404);
                r.body = R"({"error":"import job not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            crow::response r(opencode_import_status_to_json(it->second).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/sessions").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& hash) {
            SessionLoadTimer timer("workspace_list", hash);
            timer.quiet_under_ms(kRoutineSessionLoadQuietMs);
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            const char* parent_raw = req.url_params.get("parent");
            const int limit = parse_session_list_limit(req.url_params.get("limit"));
            SessionListPage page;
            auto arr = sessions_for_workspace(
                *ws, archived_query_requested(req),
                /*include_no_workspace=*/false,
                parent_raw ? std::string(parent_raw) : std::string{},
                limit,
                &page);
            crow::response r(bounded_session_list_body(
                std::move(arr), page.total, limit,
                page.total_exact, page.has_more).dump());
            r.add_header("Content-Type", "application/json");
            if (global_session_search) global_session_search->notify_startup_interaction();
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/sessions").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& hash) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_client) {
                crow::response r(503);
                r.body = R"({"error":"session client unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (!cwd_is_directory(ws->cwd)) {
                crow::response r(409);
                r.body = json{{"error", "workspace path unavailable"}, {"cwd", ws->cwd}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            SessionOptions opts;
            if (auto err = parse_session_options(req, *ws, opts)) return std::move(*err);
            opts.no_workspace = false;
            opts.workspace_hash = ws->hash;
            std::string id;
            try {
                {
                    std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
                    refresh_default_session_preferences_for_new_session_locked();
                }
                id = deps.session_client->create_session(opts);
            } catch (const SessionReasoningValidationError& ex) {
                crow::response r(400);
                r.body = json{{"error", "INVALID_REASONING_EFFORT"},
                              {"message", ex.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            } catch (const std::invalid_argument& ex) {
                crow::response r(400);
                r.body = json{{"error", "INVALID_EXPERT"},
                              {"message", ex.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            } catch (const std::exception& ex) {
                return session_route_failure(req, "SESSION_CREATE_FAILED", ws->cwd, ex);
            }
            LOG_INFO("[web] workspace session created hash=" + ws->hash + " id=" + id);
            if (global_session_search) {
                global_session_search->invalidate_project(ws->hash);
            }
            crow::response r(201);
            r.body = json{{"session_id", id}, {"id", id}, {"workspace_hash", ws->hash},
                          {"cwd", ws->cwd}, {"expert_id", opts.expert_id}}.dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/resume").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& hash, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.session_client) {
                crow::response r(503);
                r.body = R"({"error":"session client unavailable"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (!cwd_is_directory(ws->cwd)) {
                crow::response r(409);
                r.body = json{{"error", "workspace path unavailable"}, {"cwd", ws->cwd}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            SessionOptions opts;
            opts.cwd = ws->cwd;
            opts.workspace_hash = ws->hash;
            auto project_dir = workspace_project_dir(*ws);
            auto meta = SessionStorage::read_meta(SessionStorage::meta_path(project_dir, id));
            auto active_entry = deps.session_registry
                ? deps.session_registry->acquire(id)
                : nullptr;
            // resume_session() also returns true for an already-active id. A
            // missing project-local meta must not let another workspace claim it.
            if (meta.id.empty() || meta.no_workspace ||
                (active_entry && !session_entry_matches_workspace(*active_entry, *ws))) {
                crow::response r(404);
                r.body = R"({"error":"session not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            if (auto lease = SessionWriterLease::read(project_dir, id)) {
                const bool other_pid = lease->pid != 0 && lease->pid != daemon::current_pid();
                const auto age_ms = SessionWriterLease::now_ms() - lease->updated_at_ms;
                const bool fresh = lease->updated_at_ms > 0 &&
                                   age_ms >= 0 &&
                                   age_ms <= SessionWriterLease::kDefaultStaleMs;
                if (other_pid && fresh && daemon::is_pid_alive(lease->pid)) {
                    crow::response r(409);
                    r.body = json{
                        {"error", "session already active"},
                        {"pid", lease->pid},
                        {"surface", lease->surface}
                    }.dump();
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
            }
            // Registry 自己在短共享锁内取得 config+revision 快照；外层不再
            // 重入同一 shared_mutex，耗时的 jsonl 恢复和 Provider 构造均无锁。
            bool resumed = false;
            try {
                resumed = deps.session_client->resume_session(id, opts);
            } catch (const std::exception& ex) {
                return session_route_failure(req, "SESSION_RESUME_FAILED", ws->cwd, ex);
            }
            if (!resumed) {
                if (SessionStorage::has_incompatible_pid_session_files(project_dir, id)) {
                    crow::response r(409);
                    r.body = json{
                        {"error", "old session data incompatible"},
                        {"message", "PID-suffixed session data is no longer supported. Delete the old project session data under ~/.acecode/projects and start a new session."}
                    }.dump();
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                crow::response r(404);
                r.body = R"({"error":"session not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            LOG_INFO("[web] workspace session resumed hash=" + ws->hash + " id=" + id);
            auto resumed_entry = deps.session_registry
                ? deps.session_registry->acquire(id)
                : nullptr;
            const WorktreeSessionInfo worktree = resumed_entry && resumed_entry->sm
                ? resumed_entry->sm->active_worktree()
                : WorktreeSessionInfo{};
            json body{{"session_id", id}, {"id", id}, {"active", true},
                      {"workspace_hash", ws->hash}, {"cwd", ws->cwd},
                      {"working_cwd", worktree.active() ? worktree.worktree_path : ws->cwd},
                      {"worktree", nullptr}, {"no_workspace", false}};
            if (worktree.active()) {
                body["worktree"] = {{"name", worktree.worktree_name},
                                    {"branch", worktree.worktree_branch},
                                    {"path", worktree.worktree_path}};
            }
            crow::response r(200);
            r.body = body.dump();
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>").methods(crow::HTTPMethod::Delete)
        ([this](const crow::request& req, const std::string& hash, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const char* purge_raw = req.url_params.get("purge");
            const bool purge = purge_raw &&
                (std::string(purge_raw) == "1" || std::string(purge_raw) == "true");
            if (!purge) {
                crow::response r(400);
                r.body = R"({"error":"purge=1 is required"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            return purge_session_data(req, *ws, id);
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/archive").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& hash, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            return set_session_archive_state(req, *ws, id, true);
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/archive").methods(crow::HTTPMethod::Delete)
        ([this](const crow::request& req, const std::string& hash, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            return set_session_archive_state(req, *ws, id, false);
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/title").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& hash, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            return set_session_title_response(req, *ws, id);
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/draft").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& hash, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            return get_session_input_draft(req, *ws, id);
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/draft").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& hash, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            return set_session_input_draft(req, *ws, id);
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/sessions/<string>/todos").methods(crow::HTTPMethod::Delete)
        ([this](const crow::request& req, const std::string& hash, const std::string& id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            return clear_session_todos(req, *ws, id);
        });
    }

void WebServer::Impl::register_pinned_sessions() {
        CROW_ROUTE(app, "/api/no-workspace/pinned-sessions").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });

        CROW_ROUTE(app, "/api/no-workspace/pinned-sessions").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            SessionLoadTimer timer("pinned_sessions", "no-workspace");
            timer.quiet_under_ms(kRoutineSessionLoadQuietMs);
            if (auto rej = require_auth(req)) return std::move(*rej);

            const auto path = no_workspace_pinned_sessions_path();
            auto state = read_pinned_sessions_state(path);
            const auto pruned = prune_pinned_session_ids(
                state.session_ids, session_ids_for_no_workspace(state.session_ids));
            if (pruned != state.session_ids) {
                std::string ignored;
                write_pinned_sessions_state(path, PinnedSessionsState{pruned}, &ignored);
            }

            crow::response r(no_workspace_pinned_sessions_to_json(pruned).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/no-workspace/pinned-sessions").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            std::vector<std::string> ids;
            try {
                auto body = json::parse(req.body.empty() ? "{}" : req.body);
                if (!body.contains("session_ids") || !body["session_ids"].is_array()) {
                    crow::response r(400);
                    r.body = R"({"error":"session_ids array required"})";
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                for (const auto& item : body["session_ids"]) {
                    if (item.is_string()) ids.push_back(item.get<std::string>());
                }
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            const auto next = prune_pinned_session_ids(
                normalize_pinned_session_ids(ids), session_ids_for_no_workspace(ids));
            std::string error;
            if (!write_pinned_sessions_state(no_workspace_pinned_sessions_path(),
                                             PinnedSessionsState{next}, &error)) {
                crow::response r(500);
                r.body = json{{"error", "failed to write no-workspace pinned sessions"},
                              {"detail", error}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            crow::response r(no_workspace_pinned_sessions_to_json(next).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/pinned-sessions/order").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });

        CROW_ROUTE(app, "/api/pinned-sessions/order").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            SessionLoadTimer timer("pinned_order", "");
            timer.quiet_under_ms(kRoutineSessionLoadQuietMs);
            if (auto rej = require_auth(req)) return std::move(*rej);

            const auto path = pinned_session_order_path();
            auto state = read_pinned_session_order_state(path);
            const auto pruned = prune_pinned_session_order_items(
                state.items, available_pinned_session_order_items());
            if (pruned != state.items) {
                std::string ignored;
                write_pinned_session_order_state(path, PinnedSessionOrderState{pruned}, &ignored);
            }

            crow::response r(pinned_session_order_to_json(pruned).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/pinned-sessions/order").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            std::vector<PinnedSessionOrderItem> items;
            try {
                auto body = json::parse(req.body.empty() ? "{}" : req.body);
                if (!body.contains("items") || !body["items"].is_array()) {
                    crow::response r(400);
                    r.body = R"({"error":"items array required"})";
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                for (const auto& raw : body["items"]) {
                    if (!raw.is_object()) continue;
                    PinnedSessionOrderItem item;
                    if (raw.contains("workspace_hash") && raw["workspace_hash"].is_string()) {
                        item.workspace_hash = raw["workspace_hash"].get<std::string>();
                    }
                    if (raw.contains("session_id") && raw["session_id"].is_string()) {
                        item.session_id = raw["session_id"].get<std::string>();
                    }
                    items.push_back(std::move(item));
                }
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            const auto next = prune_pinned_session_order_items(
                normalize_pinned_session_order_items(items),
                available_pinned_session_order_items());
            std::string error;
            if (!write_pinned_session_order_state(pinned_session_order_path(),
                                                  PinnedSessionOrderState{next}, &error)) {
                crow::response r(500);
                r.body = json{{"error", "failed to write pinned session order"},
                              {"detail", error}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            crow::response r(pinned_session_order_to_json(next).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/pinned-sessions").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/pinned-sessions").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& hash) {
            SessionLoadTimer timer("pinned_sessions", hash);
            timer.quiet_under_ms(kRoutineSessionLoadQuietMs);
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            const auto path = pinned_sessions_path_for_workspace(*ws);
            auto state = read_pinned_sessions_state(path);
            const auto pruned = prune_pinned_session_ids(
                state.session_ids, session_ids_for_workspace(*ws, state.session_ids));
            if (pruned != state.session_ids) {
                std::string ignored;
                write_pinned_sessions_state(path, PinnedSessionsState{pruned}, &ignored);
            }

            crow::response r(pinned_sessions_to_json(*ws, pruned).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/workspaces/<string>/pinned-sessions").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& hash) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto ws = resolve_workspace(hash);
            if (!ws.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"workspace not found"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            std::vector<std::string> ids;
            try {
                auto body = json::parse(req.body.empty() ? "{}" : req.body);
                if (!body.contains("session_ids") || !body["session_ids"].is_array()) {
                    crow::response r(400);
                    r.body = R"({"error":"session_ids array required"})";
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
                for (const auto& item : body["session_ids"]) {
                    if (item.is_string()) ids.push_back(item.get<std::string>());
                }
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            const auto next = prune_pinned_session_ids(
                normalize_pinned_session_ids(ids), session_ids_for_workspace(*ws, ids));
            std::string error;
            if (!write_pinned_sessions_state(pinned_sessions_path_for_workspace(*ws),
                                             PinnedSessionsState{next}, &error)) {
                crow::response r(500);
                r.body = json{{"error", "failed to write pinned sessions"},
                              {"detail", error}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            crow::response r(pinned_sessions_to_json(*ws, next).dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });
    }

} // namespace acecode::web
