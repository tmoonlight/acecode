// routes_misc.cpp — Route registrations extracted from server.cpp
#include "web/server_impl.hpp"
#include "config/config_recovery.hpp"
#include "config/settings_mutations.hpp"
#include "feedback/feedback_upload.hpp"
#include "config/builtin_model_catalog.hpp"
#include "tool/mcp_manager.hpp"  // /api/mcp/toggle 运行时 enable/disable
#include "utils/state_file.hpp"
#include "provider/model_probe_cache.hpp"
#include "upgrade/diagnostics.hpp"
#include "utils/semver.hpp"
#include "utils/encoding.hpp"
#include "utils/semver.hpp"

#include <algorithm>
#include <fstream>
#include <thread>

namespace acecode::web {

namespace fs = std::filesystem;

using nlohmann::json;

namespace {

constexpr int kDesktopGuidedTourVersion = 1;
constexpr const char* kDesktopGuidedTourDismissedKey =
    "desktop_guided_tour_v1_dismissed";

json desktop_guided_tour_state_json() {
    return json{
        {"guide_version", kDesktopGuidedTourVersion},
        {"dismissed", acecode::read_state_flag(kDesktopGuidedTourDismissedKey)},
    };
}

constexpr const char* kSidebarExtensionsKey = "desktop_sidebar_extensions_v1";

bool valid_sidebar_extensions(const json& value) {
    const auto valid_ids = [](const json& ids) {
        return ids.is_array() && ids.size() <= 64 &&
            std::all_of(ids.begin(), ids.end(), [](const json& id) {
                return id.is_string() && !id.get_ref<const std::string&>().empty() &&
                    id.get_ref<const std::string&>().size() <= 64;
            });
    };
    return value.is_object() && value.size() == 2 &&
        value.contains("order") && valid_ids(value["order"]) &&
        value.contains("pinned") && valid_ids(value["pinned"]);
}

constexpr const char* kSidebarSortKey = "desktop_sidebar_sort_v1";

bool valid_sidebar_sort(const json& value) {
    const auto valid_mode = [&](const char* section) {
        const auto it = value.find(section);
        return it != value.end() && (*it == "recent" || *it == "name" || *it == "manual");
    };
    return value.is_object() && value.size() == 2 && valid_mode("workspaces") && valid_mode("tasks");
}

// 设置 > 快捷键 的自定义项(前端 shortcutBindings.js 的 persistableOverrides):动作 id → null
// (用户清空了这个快捷键)或 {code, key, modifiers: {ctrl, meta}, alt, shift}。这里只查结构、
// 不认动作 id:读取也走这个校验,写死 id 列表会让以后新增动作的整份设置读不出来。
constexpr const char* kShortcutsKey = "desktop_shortcuts_v1";

bool valid_shortcut_overrides(const json& value) {
    if (!value.is_object() || value.size() > 128) return false;
    const auto short_string = [](const json& node, const char* field, std::size_t max) {
        const auto it = node.find(field);
        return it != node.end() && it->is_string() && !it->get_ref<const std::string&>().empty() &&
            it->get_ref<const std::string&>().size() <= max;
    };
    const auto boolean = [](const json& node, const char* field) {
        const auto it = node.find(field);
        return it != node.end() && it->is_boolean();
    };
    for (const auto& [id, spec] : value.items()) {
        if (id.empty() || id.size() > 64) return false;
        if (spec.is_null()) continue;
        if (!spec.is_object() || !short_string(spec, "code", 32) || !short_string(spec, "key", 16) ||
            !boolean(spec, "alt") || !boolean(spec, "shift")) return false;
        const auto modifiers = spec.find("modifiers");
        if (modifiers == spec.end() || !modifiers->is_object() ||
            !boolean(*modifiers, "ctrl") || !boolean(*modifiers, "meta")) return false;
    }
    return true;
}

json stored_state_preference(const json& state, const char* key, bool (*valid)(const json&)) {
    const auto it = state.find(key);
    return it != state.end() && valid(*it) ? *it : json(nullptr);
}

json desktop_notifications_to_json(const DesktopNotificationsConfig& config) {
    return json{
        {"enabled", config.enabled},
        {"on_permission", config.on_permission},
        {"on_question", config.on_question},
        {"on_completion", config.on_completion},
        {"suppress_when_focused", config.suppress_when_focused},
    };
}

json ui_locale_to_json(const UiConfig& config) {
    return json{{"locale", config.locale}};
}

bool update_job_is_active(const UpdateJobStatus& status) {
    return status.state == "pending" || status.state == "running";
}

// 回滚目标只认清单里标了 rollback_available 的版本(版本号按语义比较,v 前缀可有可无)。
const acecode::upgrade::UpdateReleaseSummary* find_rollback_release(
    const acecode::upgrade::UpdateCheckResult& result,
    const std::string& requested_version) {
    const auto requested = acecode::upgrade::parse_sem_version(requested_version);
    if (!requested) return nullptr;
    for (const auto& release : result.releases) {
        if (!release.rollback_available) continue;
        const auto parsed = acecode::upgrade::parse_sem_version(release.version);
        if (parsed && acecode::upgrade::compare_sem_version(*parsed, *requested) == 0) {
            return &release;
        }
    }
    return nullptr;
}

std::string recovery_config_path(const WebServerDeps& deps) {
    if (!deps.config_path.empty()) return deps.config_path;
    return path_to_utf8(
        path_from_utf8(get_acecode_dir()) / "config.json");
}

json config_recovery_notice_json(const WebServerDeps& deps) {
    const auto notice = read_config_recovery_notice(
        recovery_config_path(deps));
    json result{{"pending", notice.pending}};
    if (notice.pending) {
        result["recovered_at_ms"] = notice.recovered_at_ms;
        result["config_path"] = notice.config_path;
        result["invalid_backup_path"] = notice.invalid_backup_path;
        result["invalid_backup_dir"] = notice.invalid_backup_dir;
    }
    return result;
}

bool update_job_can_cancel(const UpdateJobStatus& status) {
    return update_job_is_active(status) &&
           !status.cancel_requested &&
           status.phase != "installing" &&
           status.phase != "complete";
}

json update_job_to_json(const UpdateJobStatus& status) {
    int percent = 0;
    if (status.bytes_total && *status.bytes_total > 0) {
        const double ratio = static_cast<double>(status.bytes_downloaded) /
                             static_cast<double>(*status.bytes_total);
        percent = static_cast<int>((std::max)(0.0, (std::min)(1.0, ratio)) * 100.0);
    }
    json out{
        {"job_id", status.job_id},
        {"state", status.state},
        {"phase", status.phase},
        {"current_version", status.current_version},
        {"target_version", status.target_version},
        {"bytes_downloaded", status.bytes_downloaded},
        {"percent", percent},
        {"restart_required", status.restart_required},
        {"cancel_requested", status.cancel_requested},
        {"automatic", status.automatic},
        {"automatic_failures", status.automatic_failures},
        {"rollback", status.rollback},
        {"can_cancel", update_job_can_cancel(status)},
    };
    if (status.bytes_total) out["bytes_total"] = *status.bytes_total;
    if (!status.backup_dir.empty()) out["backup_dir"] = status.backup_dir;
    if (!status.error.empty()) out["error"] = status.error;
    if (!status.log_path.empty()) out["log_path"] = status.log_path;
    if (!status.log_error.empty()) out["log_error"] = status.log_error;
    return out;
}

std::string trim_update_error(std::string value) {
    while (!value.empty() &&
           std::isspace(static_cast<unsigned char>(value.back()))) {
        value.pop_back();
    }
    return value;
}

// 升级接口的出口兜底:检查结果与任务错误里拼着网络 / OS 错误文本和本地路径,
// 已在产生处转成 UTF-8;漏网的非法字节换成 U+FFFD,不让默认严格模式的 dump 抛
// type_error.316 —— 失败的任务会一直留在内存里,否则每次轮询都是 500。
std::string dump_update_json(const json& body) {
    return body.dump(-1, ' ', false, json::error_handler_t::replace);
}

int hex_value(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

std::string url_decode_component(std::string value) {
    std::string out;
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '%' && i + 2 < value.size()) {
            int hi = hex_value(value[i + 1]);
            int lo = hex_value(value[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(value[i]);
    }
    return out;
}

} // namespace

void WebServer::Impl::register_hooks() {
        auto json_err = [this](const crow::request& req,
                               int status,
                               const char* code,
                               const std::string& msg) {
            crow::response r(status);
            r.add_header("Content-Type", "application/json");
            r.body = json{{"error", code}, {"message", msg}}.dump();
            return with_cors(req, std::move(r));
        };

        auto load_store = [](std::string* error) {
            return acecode::load_hook_trust_store_from_path(
                acecode::default_hook_trust_state_path(), error);
        };

        auto reload_snapshot = [this](const acecode::HookTrustStore& store) {
            acecode::HookLoadOptions options;
            options.feature_enabled = deps.app_config ? deps.app_config->features.hooks : true;
            options.cwd = deps.cwd;
            options.project_trusted = true;
            return acecode::load_hook_registry(options, &store);
        };

        auto find_hook = [](const acecode::HookRegistrySnapshot& snapshot,
                            const std::string& hook_id) -> const acecode::NormalizedHook* {
            for (const auto& hook : snapshot.hooks) {
                if (hook.id == hook_id) return &hook;
            }
            return nullptr;
        };

        CROW_ROUTE(app, "/api/hooks").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/hooks/refresh").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/hooks/<string>/trust").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/hooks/<string>/disable").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/hooks/<string>/enable").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });

        CROW_ROUTE(app, "/api/hooks").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.hook_manager) return crow::response(503);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = acecode::hook_registry_snapshot_to_json(
                deps.hook_manager->registry_snapshot()).dump();
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/hooks/refresh").methods(crow::HTTPMethod::POST)
        ([this, load_store, reload_snapshot, json_err](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.hook_manager) return crow::response(503);
            std::string error;
            auto store = load_store(&error);
            if (!error.empty()) {
                LOG_WARN("[hooks] " + error);
            }
            auto snapshot = reload_snapshot(store);
            deps.hook_manager->refresh_registry(std::move(snapshot));
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = acecode::hook_registry_snapshot_to_json(
                deps.hook_manager->registry_snapshot()).dump();
            return with_cors(req, std::move(r));
        });

        auto mutate_hook = [this, load_store, reload_snapshot, find_hook, json_err](
            const crow::request& req,
            const std::string& hook_id,
            const std::string& action) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.hook_manager) return crow::response(503);

            const auto snapshot = deps.hook_manager->registry_snapshot();
            const auto decoded_hook_id = url_decode_component(hook_id);
            const auto* hook = find_hook(snapshot, decoded_hook_id);
            if (!hook) {
                return json_err(req, 404, "HOOK_NOT_FOUND", "hook not found");
            }
            if ((action == "disable" || action == "enable") &&
                (hook->managed || hook->trust_status == acecode::HookTrustStatus::ManagedTrusted)) {
                return json_err(req, 409, "HOOK_MANAGED", "managed hooks cannot be disabled");
            }

            std::string error;
            auto store = load_store(&error);
            if (!error.empty()) {
                LOG_WARN("[hooks] " + error);
            }

            const bool legacy_config_toggle =
                (action == "disable" || action == "enable") &&
                hook->legacy_direct &&
                hook->source_format == acecode::HookSourceFormat::AceCodeLegacyJson &&
                !hook->source_path.empty();

            if (action == "trust") {
                acecode::trust_hook_definition(store, *hook);
            } else if (action == "disable") {
                if (legacy_config_toggle) {
                    if (!acecode::set_hook_config_enabled_in_path(
                            hook->source_path, false, &error)) {
                        return json_err(req, 500, "HOOK_CONFIG_SAVE_FAILED", error);
                    }
                } else {
                    acecode::set_hook_disabled(store, *hook, true);
                }
            } else if (action == "enable") {
                acecode::set_hook_disabled(store, *hook, false);
            }

            if (!legacy_config_toggle || action == "enable") {
                if (!acecode::save_hook_trust_store_to_path(
                        store, acecode::default_hook_trust_state_path(), &error)) {
                    return json_err(req, 500, "HOOK_STATE_SAVE_FAILED", error);
                }
            }

            if (legacy_config_toggle && action == "enable" &&
                !acecode::set_hook_config_enabled_in_path(
                    hook->source_path, true, &error)) {
                return json_err(req, 500, "HOOK_CONFIG_SAVE_FAILED", error);
            }

            auto reloaded = reload_snapshot(store);
            deps.hook_manager->refresh_registry(std::move(reloaded));
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = acecode::hook_registry_snapshot_to_json(
                deps.hook_manager->registry_snapshot()).dump();
            return with_cors(req, std::move(r));
        };

        CROW_ROUTE(app, "/api/hooks/<string>/trust").methods(crow::HTTPMethod::POST)
        ([mutate_hook](const crow::request& req, const std::string& hook_id) {
            return mutate_hook(req, hook_id, "trust");
        });
        CROW_ROUTE(app, "/api/hooks/<string>/disable").methods(crow::HTTPMethod::POST)
        ([mutate_hook](const crow::request& req, const std::string& hook_id) {
            return mutate_hook(req, hook_id, "disable");
        });
        CROW_ROUTE(app, "/api/hooks/<string>/enable").methods(crow::HTTPMethod::POST)
        ([mutate_hook](const crow::request& req, const std::string& hook_id) {
            return mutate_hook(req, hook_id, "enable");
        });
    }

void WebServer::Impl::register_feedback() {
        auto json_err = [this](const crow::request& req,
                               int status,
                               const char* code,
                               const std::string& msg,
                               json extra = json::object()) {
            crow::response r(status);
            r.add_header("Content-Type", "application/json");
            json body = {{"error", code}, {"message", msg}};
            if (extra.is_object()) {
                for (auto it = extra.begin(); it != extra.end(); ++it) {
                    body[it.key()] = it.value();
                }
            }
            r.body = body.dump();
            return with_cors(req, std::move(r));
        };

        auto candidate_workspaces = [this]() {
            std::vector<acecode::desktop::WorkspaceMeta> workspaces;
            std::unordered_set<std::string> seen;
            auto add = [&](const acecode::desktop::WorkspaceMeta& ws) {
                const std::string key = ws.hash.empty() ? ws.cwd : ws.hash;
                if (key.empty() || seen.count(key)) return;
                seen.insert(key);
                workspaces.push_back(ws);
            };

            add(compatibility_workspace());
            if (deps.workspace_registry) {
                deps.workspace_registry->scan(projects_dir());
                for (const auto& ws : deps.workspace_registry->list()) {
                    add(ws);
                }
            }
            return workspaces;
        };

        auto find_selected_session = [this, candidate_workspaces](
            const std::string& session_id,
            const std::string& workspace_hash,
            acecode::desktop::WorkspaceMeta* out_ws,
            SessionMeta* out_meta,
            fs::path* out_jsonl) -> std::optional<std::string> {
            if (session_id.empty()) return std::string{"missing session id"};

            std::vector<acecode::desktop::WorkspaceMeta> workspaces;
            if (!workspace_hash.empty()) {
                auto ws = resolve_workspace(workspace_hash);
                if (!ws) return std::string{"workspace not found"};
                workspaces.push_back(*ws);
            } else {
                workspaces = candidate_workspaces();
            }

            struct Match {
                acecode::desktop::WorkspaceMeta ws;
                SessionMeta meta;
                fs::path jsonl;
                bool jsonl_exists = false;
            };
            std::vector<Match> matches;
            for (const auto& ws : workspaces) {
                const std::string project_dir = workspace_project_dir(ws);
                auto candidates = SessionStorage::find_session_files(project_dir, session_id);
                const bool jsonl_exists =
                    !candidates.empty() && !candidates.front().jsonl_path.empty();
                const fs::path meta_path = path_from_utf8(
                    jsonl_exists && !candidates.front().meta_path.empty()
                        ? candidates.front().meta_path
                        : SessionStorage::meta_path(project_dir, session_id));
                std::error_code ec;
                if (!jsonl_exists && !fs::is_regular_file(meta_path, ec)) continue;

                SessionMeta meta = SessionStorage::read_meta(
                    path_to_utf8(meta_path));
                if (meta.id.empty()) meta.id = session_id;
                if (!workspace_hash.empty() && meta.no_workspace) {
                    return std::string{"session does not belong to requested workspace"};
                }
                matches.push_back(Match{
                    ws,
                    std::move(meta),
                    jsonl_exists
                        ? path_from_utf8(candidates.front().jsonl_path)
                        : path_from_utf8(
                            SessionStorage::session_path(project_dir, session_id)),
                    jsonl_exists,
                });
            }

            // 「任务」(no-workspace)会话不属于任何 workspace:它的 JSONL 落在
            // cache/no-workspace/<id>/ 推导出的项目目录下,按 workspace 目录
            // 枚举永远找不到。列表接口给这类会话下发的 workspace_hash 恒为空,
            // 所以只在未指定 workspace 且 workspace 目录里没命中时兜底查它。
            // 修复前这里直接 404「session JSONL not found」,用户在反馈弹窗里
            // 只要选中侧栏「任务」区的会话就提交失败(会话 20260923-170433-bd13)。
            if (matches.empty() && workspace_hash.empty()) {
                if (auto meta = find_no_workspace_session_meta(session_id);
                    meta && !meta->cwd.empty()) {
                    const std::string project_dir =
                        SessionStorage::get_project_dir(meta->cwd);
                    auto candidates =
                        SessionStorage::find_session_files(project_dir, session_id);
                    const bool jsonl_exists =
                        !candidates.empty() && !candidates.front().jsonl_path.empty();
                    if (meta->id.empty()) meta->id = session_id;
                    matches.push_back(Match{
                        acecode::desktop::WorkspaceMeta{},
                        std::move(*meta),
                        jsonl_exists
                            ? path_from_utf8(candidates.front().jsonl_path)
                            : path_from_utf8(
                                SessionStorage::session_path(project_dir, session_id)),
                        jsonl_exists,
                    });
                }
            }

            if (matches.empty()) return std::string{"session JSONL not found"};
            if (matches.size() > 1) {
                return std::string{
                    "session id exists in multiple workspaces; workspace_hash is required"};
            }
            if (!matches.front().jsonl_exists) {
                // A brand-new Desktop session persists metadata before its
                // first message. Match TUI /feedback by materializing an empty
                // canonical transcript without truncating a concurrently
                // created file.
                std::ofstream empty_session(
                    matches.front().jsonl, std::ios::binary | std::ios::app);
                if (!empty_session.is_open()) {
                    return std::string{"failed to create empty session JSONL"};
                }
                empty_session.close();
                std::error_code ec;
                if (!fs::is_regular_file(matches.front().jsonl, ec)) {
                    return std::string{"failed to create empty session JSONL"};
                }
            }
            *out_ws = matches.front().ws;
            *out_meta = std::move(matches.front().meta);
            *out_jsonl = std::move(matches.front().jsonl);
            return std::nullopt;
        };

        CROW_ROUTE(app, "/api/feedback/desktop/recent-sessions").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/feedback/desktop").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });

        CROW_ROUTE(app, "/api/feedback/desktop/recent-sessions").methods(crow::HTTPMethod::GET)
        ([this, candidate_workspaces](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            int limit = 20;
            if (auto raw = req.url_params.get("limit")) {
                try {
                    limit = std::clamp(std::stoi(raw), 1, 100);
                } catch (...) {
                    limit = 20;
                }
            }

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = json{{"sessions", recent_feedback_sessions(candidate_workspaces(), limit)}}.dump();
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/feedback/desktop").methods(crow::HTTPMethod::POST)
        ([this, find_selected_session, json_err](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            json body = json::object();
            if (!req.body.empty()) {
                try { body = json::parse(req.body); }
                catch (const std::exception& e) {
                    return json_err(req, 400, "BAD_JSON",
                                    std::string("invalid JSON body: ") + e.what());
                }
                if (!body.is_object()) {
                    return json_err(req, 400, "BAD_REQUEST", "expected JSON object");
                }
            }

            auto optional_string = [&](const char* key) -> std::optional<std::string> {
                if (!body.contains(key) || body[key].is_null()) return std::string{};
                if (!body[key].is_string()) return std::nullopt;
                return body[key].get<std::string>();
            };
            auto feedback_text = optional_string("feedback_text");
            auto session_id = optional_string("session_id");
            auto workspace_hash = optional_string("workspace_hash");
            if (!feedback_text || !session_id || !workspace_hash) {
                return json_err(req, 400, "BAD_REQUEST",
                                "expected string feedback_text, session_id, and workspace_hash fields");
            }
            // JSON parsing validates UTF-8, so each non-continuation byte starts
            // one Unicode code point, matching the feedback form's counter.
            const auto feedback_characters = std::count_if(
                feedback_text->begin(), feedback_text->end(),
                [](unsigned char ch) { return (ch & 0xc0) != 0x80; });
            if (feedback_characters > 10000) {
                return json_err(req, 400, "FEEDBACK_TOO_LONG",
                                "feedback_text must not exceed 10000 Unicode characters");
            }

            UpgradeConfig upgrade_cfg;
            {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                upgrade_cfg = deps.app_config->upgrade;
            }
            const std::string upload_url = upgrade_cfg.feedback_upload_url();
            if (!is_valid_upgrade_base_url(upload_url)) {
                return json_err(req, 400, "BAD_REQUEST",
                                "upgrade.base_url must be a non-empty http or https URL");
            }

            acecode::feedback::FeedbackPackageRequest package_req;
            package_req.source = "desktop";
            package_req.feedback_text = *feedback_text;
            package_req.acecode_version = ACECODE_VERSION;
            if (!deps.feedback_output_dir.empty()) {
                package_req.output_dir = path_from_utf8(deps.feedback_output_dir);
            }

            // desktop 壳日志 + 处理本请求的 daemon 日志:排查问题两边都要看。
            const fs::path logs_dir = deps.logs_dir.empty()
                ? path_from_utf8(get_logs_dir())
                : path_from_utf8(deps.logs_dir);
            package_req.logs = acecode::feedback::collect_runtime_log_sources(logs_dir);
            // 最近三天的升级记录合并成一个条目:「更新之后就不对了」这类反馈要看的就是它。
            if (auto upgrade_logs =
                    acecode::feedback::collect_recent_upgrade_log_bundle(logs_dir)) {
                package_req.log_bundles.push_back(std::move(*upgrade_logs));
            }

            std::string selected_session_id = *session_id;
            std::string selected_workspace_hash = *workspace_hash;
            if (!selected_session_id.empty()) {
                acecode::desktop::WorkspaceMeta ws;
                SessionMeta meta;
                fs::path session_jsonl;
                if (auto error = find_selected_session(
                        selected_session_id, selected_workspace_hash, &ws, &meta, &session_jsonl)) {
                    return json_err(req, 404, "SESSION_NOT_FOUND", *error);
                }
                package_req.session_id = selected_session_id;
                package_req.session_jsonl_path = session_jsonl;
                // 同时附带这个会话发给模型的请求原文,文件不存在时打包层跳过。
                package_req.session_trajectory_path =
                    acecode::feedback::session_trajectory_path_for(
                        session_jsonl, selected_session_id);
                package_req.workspace_hash = meta.no_workspace ? std::string{} : ws.hash;
                selected_workspace_hash = package_req.workspace_hash;
            }

            auto package = acecode::feedback::build_feedback_package(package_req);
            if (!package.ok) {
                return json_err(req, 500, "PACKAGE_FAILED", package.error);
            }

            acecode::feedback::FeedbackUploadRequest upload_req;
            upload_req.upload_url = upload_url;
            upload_req.package_path = package.package_path;
            upload_req.package_filename = package.package_filename;
            upload_req.timeout_ms = upgrade_cfg.timeout_ms;

            auto upload = acecode::feedback::upload_feedback_package(upload_req);
            if (!upload.ok) {
                return json_err(req, 502, "UPLOAD_FAILED", upload.error,
                                json{{"upload_url", upload_url},
                                     {"package_path", path_to_utf8(package.package_path)},
                                     {"package_filename", package.package_filename}});
            }

            std::error_code ec;
            fs::remove(package.package_path, ec);

            json logs = json::array();
            for (const auto& inclusion : package.logs) {
                logs.push_back(json{
                    {"entry_name", inclusion.entry_name},
                    {"path", inclusion.source_path},
                    {"available", inclusion.included},
                    {"tail_bytes", static_cast<std::uint64_t>(inclusion.tail_bytes)},
                });
            }

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = json{
                {"ok", true},
                {"package_filename", package.package_filename},
                {"log_included", package.log_included},
                {"log_tail_bytes", static_cast<std::uint64_t>(package.log_tail_bytes)},
                {"logs", logs},
                {"included_files", package.included_files},
                {"selected_session_id", selected_session_id.empty()
                    ? json(nullptr)
                    : json(selected_session_id)},
                {"workspace_hash", selected_workspace_hash},
            }.dump();
            return with_cors(req, std::move(r));
        });
    }

void WebServer::Impl::register_health() {
        // GET /api/health: spec 9.2
        // Loopback remains token-optional, while remote bootstrap must present
        // the daemon token before any process metadata is disclosed.
        CROW_ROUTE(app, "/api/health").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            json j;
            j["guid"]            = deps.guid;
            j["pid"]             = deps.pid;
            j["port"]            = runtime_port;
            j["version"]         = ACECODE_VERSION;
            j["cwd"]             = deps.cwd;
            j["uptime_seconds"]  = (now_unix_ms() - deps.start_time_unix_ms) / 1000;
            j["desktop_managed"] = deps.desktop_managed;
            j["desktop_protocol_version"] =
                deps.desktop_managed ? deps.desktop_protocol_version : 0;
            if (!deps.phones.empty()) j["phones"] = deps.phones;
            // desktop.notifications 透传给前端,desktopNotify.js 用它判抑制规则
            // (见 openspec/changes/add-windows-wintoast-completion-notifications)。
            // 浏览器直连 daemon 模式没有桌面壳桥,前端会自然 no-op,这里始终输出。
            if (deps.app_config) {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                const auto& n = deps.app_config->desktop.notifications;
                j["notifications"] = desktop_notifications_to_json(n);
                j["features"] = {
                    {"completed_turn_self_heal", {
                        {"enabled", deps.app_config->features.completed_turn_self_heal},
                    }},
                };
            }
            // 控制台 capability(add-console-dock):前端据此显示/隐藏入口,
            // backend=="pipe" 时显示 legacy 降级提示。
            j["console"] = {
                {"available", deps.pty_registry != nullptr},
                {"backend", deps.pty_registry
                    ? pty_backend_kind_name(deps.pty_registry->backend()) : ""},
            };
            crow::response r(j.dump());
            r.add_header("Content-Type", "application/json");
            return r;
        });

        // GET /api/model-pool-status:模型池负载快照(load-monitor 缓存)。
        // 服务未启动 / 尚无数据时 models 为空数组,前端自然不显示负载指示。
        CROW_ROUTE(app, "/api/model-pool-status").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto snap = acecode::model_pool_status_service().snapshot();
            json models = json::array();
            for (const auto& kv : snap) {
                json o;
                o["modelPoolName"]          = kv.first;
                o["usageRate"]              = kv.second.usage_rate;
                o["maxWindowTokens"]        = kv.second.max_window_tokens;
                o["effectiveContextWindow"] =
                    acecode::effective_context_window(kv.second.max_window_tokens);
                models.push_back(std::move(o));
            }
            json j;
            j["models"] = std::move(models);
            crow::response r(j.dump());
            r.add_header("Content-Type", "application/json");
            return r;
        });
    }

void WebServer::Impl::register_usage() {
        CROW_ROUTE(app, "/api/usage").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });

        CROW_ROUTE(app, "/api/usage").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            auto query = usage_query_from_request(req);
            auto scopes = usage_scopes_for_request(query.workspace_hash);
            auto aggregate = aggregate_usage_ledgers(scopes, query);
            auto body = usage_aggregate_to_json(aggregate);
            if (!query.workspace_hash.empty()) {
                body["metadata"]["workspace_filter"] = query.workspace_hash;
            }
            crow::response r(body.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });
    }

void WebServer::Impl::register_history() {
        CROW_ROUTE(app, "/api/history").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });

        // GET /api/history?cwd=<cwd>&max=N: 拉 per-cwd 历史(与 TUI 共享同一份文件)
        CROW_ROUTE(app, "/api/history").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            std::string cwd;
            if (auto c = req.url_params.get("cwd")) cwd = c;
            if (cwd.empty()) {
                crow::response r(400);
                r.body = R"({"error":"cwd parameter required"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            int max = 0;
            if (auto m = req.url_params.get("max")) {
                try { max = std::stoi(m); } catch (...) { max = 0; }
            }
            InputHistoryConfig input_history;
            {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                input_history = deps.app_config->input_history;
            }
            auto arr = load_history(cwd, max, input_history);
            crow::response r(arr.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // POST /api/history body {text}: 追加。enabled=false 静默丢弃。
        // 用 daemon 自己的 cwd(deps.cwd)。
        CROW_ROUTE(app, "/api/history").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            std::string text;
            try {
                auto j = json::parse(req.body);
                text = j.value("text", std::string{});
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }
            InputHistoryConfig input_history;
            {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                input_history = deps.app_config->input_history;
            }
            append_history(deps.cwd, text, input_history);
            return with_cors(req, crow::response(204));
        });
    }

void WebServer::Impl::register_static() {
        // 静态资源直接按文件实际路径服务,不加 /static/ 前缀:
        //   /app.js                                  → web/app.js
        //   /components/ace-chat.js                  → web/components/ace-chat.js
        //   /vendor/bootstrap/fonts/x.woff2          → web/vendor/bootstrap/fonts/x.woff2
        // lookup miss 的请求 fallback 到 index.html 供 SPA 路由(/sessions/<id> 等)。
        // /api/*、/ws/* 由前面 explicit route 处理;若误进来直接 404。
        //
        // Crow 1.3.2 quirk: <path> 模板会破坏 server bind,catchall 对深路径也不
        // fallthrough。<string> 单段匹配可靠,所以按层数列举(前端最深 4 段:
        // vendor/bootstrap/fonts/x.woff2),catchall 兜底处理 / 与未匹配 path。
        // 不走 require_auth(index.html / 资源必须无 token 加载,否则
        // 前端 token-prompt 自身都进不去)。
        auto serve_path = [this](const crow::request& req, const std::string& full_url) -> crow::response {
            // HTML 预览的页面资源路径深度不定,<path> 模板用不了,只能在这里分流。
            if (req.method == crow::HTTPMethod::GET &&
                std::string_view(req.url).rfind("/api/html-site/", 0) == 0) {
                return serve_html_site(req);
            }
            // /api/*、/ws/* 没匹配到 explicit route 时直接 404,不 fallback 到 SPA。
            if (full_url.rfind("/api/", 0) == 0 || full_url == "/api"
             || full_url.rfind("/ws/",  0) == 0 || full_url == "/ws") {
                return crow::response(404);
            }
            if (!assets) return crow::response(503);

            std::string path = (!full_url.empty() && full_url[0] == '/') ? full_url.substr(1) : full_url;
            auto qpos = path.find('?');
            if (qpos != std::string::npos) path.resize(qpos);

            const bool gzip = accepts_gzip(req.get_header_value("Accept-Encoding"));

            // 缓存策略分两档:
            //   - Vite 产物 assets/<name>-<hash>.<ext> 按内容哈希命名,内容一变文件名就变,
            //     浏览器一年内不必再问(immutable);`?v=` 是旧的显式版本化入口,同样处理。
            //   - 其它路径(index.html、图标、主题、SPA 兜底)名字固定,回 no-cache 让
            //     浏览器每次带 If-None-Match 来问,内容没变就 304 不发 body。
            //     曾经这里只有 no-cache 没有 ETag,浏览器每次整页加载(Desktop 切工作区
            //     是整页导航)都全量重下 13 MB 的单文件前端。
            const auto cache_control_for = [&req](const std::string& asset_path) -> const char* {
                if (asset_path.rfind("assets/", 0) == 0 || req.url_params.get("v")) {
                    return "public, max-age=31536000, immutable";
                }
                return "no-cache";
            };
            const auto respond_with_asset = [&req](const AssetLookupResult& asset,
                                                   const char* cache_control) -> crow::response {
                const bool not_modified = etag_matches_if_none_match(
                    req.get_header_value("If-None-Match"), asset.etag);
                crow::response resp(not_modified ? 304 : 200);
                if (!not_modified) {
                    resp.body.assign(reinterpret_cast<const char*>(asset.data), asset.size);
                    resp.add_header("Content-Type", asset.content_type);
                    if (asset.gzip) resp.add_header("Content-Encoding", "gzip");
                }
                // 304 也要带 Vary / ETag / Cache-Control(RFC 7232 §4.1),否则浏览器
                // 会用 304 上缺失的头覆盖缓存条目的元数据。
                if (asset.vary_accept_encoding) resp.add_header("Vary", "Accept-Encoding");
                if (!asset.etag.empty()) resp.add_header("ETag", asset.etag);
                resp.add_header("Cache-Control", cache_control);
                resp.add_header("Referrer-Policy", "no-referrer");
                return resp;
            };

            if (!path.empty()) {
                auto r = assets->lookup(path, gzip);
                if (r.has_value()) {
                    return respond_with_asset(*r, cache_control_for(path));
                }
            }

            // SPA fallback: 任何不存在的资源都返回 index.html(让前端 hash 路由处理)
            auto idx = assets->lookup("index.html", gzip);
            if (!idx.has_value()) {
                crow::response resp(503);
                resp.body = "index.html missing — front-end not bundled";
                return resp;
            }
            return respond_with_asset(*idx, "no-cache");
        };

        // 显式 / 路由:/ 与 1~4 段路径都走显式 handler,catchall 只兜 >4 段的深路径。
        // 历史上 / 走 catchall 时会污染同一 keep-alive 连接的下一个请求(下一个响应
        // Content-Length:0、丢 Content-Type),根因见下面 catchall 处的说明;前端曾因此
        // 把整包 inline 进 index.html。现在 catchall 本身也修了,显式路由照旧保留。
        CROW_ROUTE(app, "/")
        ([serve_path](const crow::request& req) {
            return serve_path(req, "/");
        });
        CROW_ROUTE(app, "/<string>")
        ([serve_path](const crow::request& req, std::string a) {
            return serve_path(req, "/" + a);
        });
        CROW_ROUTE(app, "/<string>/<string>")
        ([serve_path](const crow::request& req, std::string a, std::string b) {
            return serve_path(req, "/" + a + "/" + b);
        });
        CROW_ROUTE(app, "/<string>/<string>/<string>")
        ([serve_path](const crow::request& req, std::string a, std::string b, std::string c) {
            return serve_path(req, "/" + a + "/" + b + "/" + c);
        });
        CROW_ROUTE(app, "/<string>/<string>/<string>/<string>")
        ([serve_path](const crow::request& req, std::string a, std::string b, std::string c, std::string d) {
            return serve_path(req, "/" + a + "/" + b + "/" + c + "/" + d);
        });

        // 未列举层数的兜底(>4 段)。/ 由上面 explicit 路由处理。
        //
        // 必须用 (request, response&) 这个 void 签名,不能返回 crow::response:
        // Crow 1.3.2 的 Router::handle 在 catchall handler 返回后会无条件再调一次
        // res.end()。返回值签名的包装器已经在 handler 里 end() 并同步写出、clear()
        // 了 res,第二次 end() 把这个已清空的 res 标成 completed;同一条 keep-alive
        // 连接上的下一个请求一进来就被当成「已完成」,跳过 handler 直接发出空响应
        // (Content-Length:0、没有 Content-Type)。void 签名的包装器原样透传、不 end(),
        // 完成只发生在 Router 的那一次。回归:web_server_smoke_test.cpp::
        // StaticAssetsKeepAliveConnectionServesEverySequentialResponse(深路径之后再取 /)。
        CROW_CATCHALL_ROUTE(app)
        ([serve_path](const crow::request& req, crow::response& res) {
            res = serve_path(req, std::string(req.url));
        });
    }

json WebServer::Impl::remote_web_state_json(
    const crow::request& req) const {
    std::string daemon_bind = kRemoteWebLoopbackBind;
    bool configured_enabled = false;
    {
        std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
        if (deps.app_config) {
            daemon_bind = deps.app_config->web.bind;
            configured_enabled = deps.app_config->web.remote_enabled;
        } else if (deps.web_cfg) {
            daemon_bind = deps.web_cfg->bind;
            configured_enabled = deps.web_cfg->remote_enabled;
        }
    }

    std::string listener_bind;
    int daemon_port = 0;
    {
        std::lock_guard<std::mutex> listener_lock(listener_state_mu);
        listener_bind = effective_bind;
        daemon_port = effective_port;
    }
    if (listener_bind.empty()) {
        listener_bind = daemon_bind;
        daemon_port = runtime_port;
    }

    RemoteWebProxyStatus proxy;
    proxy.configured = configured_enabled;
    if (deps.remote_web_proxy) proxy = deps.remote_web_proxy->status();
    proxy.configured = configured_enabled;
    if (configured_enabled && deps.dangerous && proxy.error.empty()) {
        proxy.error =
            "remote Web proxy is disabled while dangerous mode is active";
    }
    const bool direct = !deps.bind_override.empty();
    const bool proxy_running = proxy.running && proxy.port > 0;
    const bool effective_enabled = direct ? allows_remote_web() : proxy_running;
    const int access_port = direct ? daemon_port : proxy.port;
    if (direct) {
        daemon_bind = listener_bind = deps.bind_override;
        configured_enabled = effective_enabled;
    }
    json connections = json::array();
    if (effective_enabled && !deps.token.empty()) {
        const auto discovered = deps.remote_web_hosts
            ? deps.remote_web_hosts()
            : discover_remote_web_hosts();
        const auto computer_name = direct ? std::nullopt : deps.remote_web_computer_name
            ? deps.remote_web_computer_name()
            : discover_remote_web_computer_name();
        const auto preferred = direct ? std::nullopt : remote_web_host_from_header(
            req.get_header_value("Host"));
        const std::string_view filter = direct ? std::string_view{listener_bind}
            : proxy.ipv6 ? std::string_view{} : std::string_view{kRemoteWebProxyBind};
        for (const auto& host : rank_remote_web_hosts(
                 discovered, preferred, filter, computer_name)) {
            connections.push_back({
                {"host", host},
                {"kind", computer_name && host == *computer_name
                    ? "computer_name"
                    : "network_address"},
                {"url", build_remote_web_url(
                    host,
                    access_port,
                    deps.token)},
            });
        }
    }

    return json{
        {"enabled", configured_enabled},
        {"configured_enabled", configured_enabled},
        {"effective_enabled", effective_enabled},
        {"configured_bind", daemon_bind},
        {"effective_bind", proxy_running
            ? std::string(kRemoteWebProxyBind)
            : listener_bind},
        {"daemon_bind", listener_bind},
        {"daemon_port", daemon_port},
        {"proxy_bind", proxy_running
            ? std::string(kRemoteWebProxyBind)
            : std::string{}},
        {"proxy_pid", proxy.pid},
        {"proxy_state", proxy.starting
            ? "starting"
            : (proxy_running
                ? "running"
                : (!proxy.error.empty() ? "failed" : "stopped"))},
        {"proxy_ipv6", proxy.ipv6},
        {"error", proxy.error},
        {"applying", proxy.starting},
        {"port", effective_enabled ? access_port : 0},
        {"connections", std::move(connections)},
    };
}

void WebServer::Impl::register_ui_preferences() {
        CROW_ROUTE(app, "/api/ui/onboarding/desktop").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/ui/onboarding/desktop/dismiss").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/recovery-notice").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/recovery-notice/acknowledge").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/ui-preferences").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/ui-locale").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/custom-instructions").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/connectors").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/upgrade").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/default-permission-mode").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/desktop-notifications").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/desktop-multi-instance").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/config/remote-web").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/update/status").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/update/start").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/update/job").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/update/jobs/<string>").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/update/jobs/<string>/cancel").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req, const std::string&) {
            return cors_preflight(req);
        });
        // Desktop sidebar preferences live in state.json: localStorage is lost when
        // the loopback port changes. GET returns null until a value has been saved.
        const auto state_preference = [this](const crow::request& req, const char* key,
                                             bool (*valid)(const json&),
                                             const char* expected) -> crow::response {
            if (req.method == crow::HTTPMethod::Options) return cors_preflight(req);
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto respond = [&](int status, const json& body) {
                crow::response r(status);
                r.add_header("Content-Type", "application/json");
                r.add_header("Cache-Control", "no-store");
                r.body = body.dump();
                return with_cors(req, std::move(r));
            };
            if (req.method == crow::HTTPMethod::GET)
                return respond(200, stored_state_preference(read_state_json(), key, valid));

            const auto prefs = json::parse(req.body, nullptr, false);
            if (!valid(prefs))
                return respond(400, {{"error", "BAD_REQUEST"}, {"message", expected}});
            const auto flag = req.url_params.get("if_absent");
            const bool if_absent = flag && std::string(flag) == "1";
            const auto result = update_state_json_at({}, [&](json& state) {
                const auto current = stored_state_preference(state, key, valid);
                if (prefs == current || (if_absent && !current.is_null())) return false;
                state[key] = prefs;
                return true;
            });
            if (!result) return respond(500, {{"error", "PERSIST_FAILED"}, {"message", "Could not save preferences"}});
            return respond(200, result.state.at(key));
        };
        CROW_ROUTE(app, "/api/ui/desktop/sidebar-extensions")
            .methods(crow::HTTPMethod::Options, crow::HTTPMethod::GET, crow::HTTPMethod::PUT)
        ([state_preference](const crow::request& req) {
            return state_preference(req, kSidebarExtensionsKey, valid_sidebar_extensions,
                                    "Expected order and pinned ID lists");
        });
        CROW_ROUTE(app, "/api/ui/desktop/sidebar-sort")
            .methods(crow::HTTPMethod::Options, crow::HTTPMethod::GET, crow::HTTPMethod::PUT)
        ([state_preference](const crow::request& req) {
            return state_preference(req, kSidebarSortKey, valid_sidebar_sort,
                                    "Expected workspaces and tasks sort modes");
        });
        // 设置 > 快捷键:桌面版升级后 daemon 换了端口,只存在 localStorage 里的自定义快捷键会丢。
        CROW_ROUTE(app, "/api/ui/desktop/shortcuts")
            .methods(crow::HTTPMethod::Options, crow::HTTPMethod::GET, crow::HTTPMethod::PUT)
        ([state_preference](const crow::request& req) {
            return state_preference(req, kShortcutsKey, valid_shortcut_overrides,
                                    "Expected shortcut overrides keyed by action id");
        });

        // Desktop guided-tour state lives in state.json instead of localStorage:
        // Desktop's random daemon port and Edge fallback profile are not stable origins.
        CROW_ROUTE(app, "/api/ui/onboarding/desktop").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = desktop_guided_tour_state_json().dump();
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/ui/onboarding/desktop/dismiss").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!acecode::try_write_state_flag(kDesktopGuidedTourDismissedKey, true)) {
                crow::response r(500);
                r.add_header("Content-Type", "application/json");
                r.body = json{
                    {"error", "PERSIST_FAILED"},
                    {"message", "failed to persist Desktop guided-tour dismissal"},
                }.dump();
                return with_cors(req, std::move(r));
            }
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = desktop_guided_tour_state_json().dump();
            return with_cors(req, std::move(r));
        });

        // Recovery notice reads do not consume the pending state. The client
        // acknowledges only after the warning dialog is visible and closed.
        CROW_ROUTE(app, "/api/config/recovery-notice").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = config_recovery_notice_json(deps).dump();
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/config/recovery-notice/acknowledge").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const std::string config_path = recovery_config_path(deps);
            std::string error;
            if (!acknowledge_config_recovery_notice(config_path, &error)) {
                LOG_ERROR("[config_recovery] recovery notice acknowledgement "
                          "failed: path=" +
                          nlohmann::json(config_path).dump());
                crow::response r(500);
                r.add_header("Content-Type", "application/json");
                r.body = json{
                    {"error", "PERSIST_FAILED"},
                    {"message", "failed to acknowledge config recovery notice"},
                }.dump();
                return with_cors(req, std::move(r));
            }
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = json{{"pending", false}}.dump();
            return with_cors(req, std::move(r));
        });

        // GET /api/config/ui-preferences: non-sensitive Web/Desktop UI prefs.
        CROW_ROUTE(app, "/api/config/ui-preferences").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = ui_preferences_to_json(deps.app_config->web_ui).dump();
            return with_cors(req, std::move(r));
        });

        // Read from disk even on GET: other Desktop daemons can change this
        // global preference while this daemon is still running.
        CROW_ROUTE(app, "/api/config/desktop-multi-instance")
            .methods(crow::HTTPMethod::GET, crow::HTTPMethod::PUT)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            auto respond = [&](int status, const json& body) {
                crow::response r(status);
                r.add_header("Content-Type", "application/json");
                r.add_header("Cache-Control", "no-store");
                r.body = body.dump();
                return with_cors(req, std::move(r));
            };
            std::optional<bool> enabled;
            if (req.method == crow::HTTPMethod::PUT) {
                const auto body = json::parse(req.body, nullptr, false);
                if (body.is_discarded()) {
                    return respond(400, {{"error", "BAD_JSON"},
                                         {"message", "invalid JSON body"}});
                }
                if (!body.is_object() || !body.contains("enabled") ||
                    !body["enabled"].is_boolean()) {
                    return respond(400, {{"error", "BAD_REQUEST"},
                                         {"message", "expected {enabled: boolean}"}});
                }
                enabled = body["enabled"].get<bool>();
            }
            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            const auto result = mutate_config(
                [enabled](AppConfig& cfg, std::string&) {
                    if (!enabled.has_value() ||
                        cfg.desktop.allow_multiple_instances == *enabled) {
                        return false;
                    }
                    cfg.desktop.allow_multiple_instances = *enabled;
                    return true;
                },
                deps.config_path, deps.app_config);
            if (!result.ok) {
                return respond(500, {{"error", "CONFIG_FAILED"},
                                     {"message", "could not read or save desktop preference"}});
            }
            deps.app_config->desktop.allow_multiple_instances =
                result.config.desktop.allow_multiple_instances;
            return respond(200, {{"enabled", result.config.desktop.allow_multiple_instances}});
        });

        // GET /api/config/ui-locale: persisted Desktop/WebUI locale preference.
        CROW_ROUTE(app, "/api/config/ui-locale").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = ui_locale_to_json(deps.app_config->ui).dump();
            return with_cors(req, std::move(r));
        });

        // GET /api/config/custom-instructions: user-authored prompt context.
        CROW_ROUTE(app, "/api/config/custom-instructions").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = custom_instructions_to_json(
                deps.app_config->custom_instructions).dump();
            return with_cors(req, std::move(r));
        });

        // GET /api/config/connectors: configured desktop connectors.
        CROW_ROUTE(app, "/api/config/connectors").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = json{{"connectors", connectors_to_json(
                deps.app_config->connectors)}}.dump();
            return with_cors(req, std::move(r));
        });

        // GET /api/config/default-permission-mode: daemon default for new sessions.
        CROW_ROUTE(app, "/api/config/default-permission-mode").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            refresh_default_session_preferences_for_new_session_locked();
            auto parsed = parse_permission_mode_name(deps.app_config->default_permission_mode);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = permission_mode_to_json(parsed.value_or(PermissionMode::Default)).dump();
            return with_cors(req, std::move(r));
        });

        // GET /api/config/desktop-notifications: persisted native notification
        // settings. The UI currently exposes only the master enabled switch.
        CROW_ROUTE(app, "/api/config/desktop-notifications").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = desktop_notifications_to_json(
                deps.app_config->desktop.notifications).dump();
            return with_cors(req, std::move(r));
        });

        // GET /api/config/remote-web: authenticated because connection URLs
        // contain the bearer token used by remote API and WebSocket clients.
        CROW_ROUTE(app, "/api/config/remote-web").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config && !deps.web_cfg) return crow::response(503);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.add_header("Cache-Control", "no-store");
            r.body = remote_web_state_json(req).dump();
            return with_cors(req, std::move(r));
        });

        // GET /api/config/upgrade: self-upgrade service settings.
        CROW_ROUTE(app, "/api/config/upgrade").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);
            std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = upgrade_config_to_json(deps.app_config->upgrade).dump();
            return with_cors(req, std::move(r));
        });

        // GET /api/update/status: manifest-only update availability check.
        CROW_ROUTE(app, "/api/update/status").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            // 拷一份配置就放锁,不要拿着锁联网:清单请求没有超时,期间要独占配置的
            // GET /api/models 会排队,后面读会话的请求跟着等,切换会话就卡住。
            AppConfig config_snapshot;
            {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                config_snapshot = *deps.app_config;
            }
            acecode::upgrade::DiagnosticLog diagnostics("check", path_from_utf8(deps.logs_dir));
            auto result = acecode::upgrade::check_for_update(config_snapshot,
                                                             ACECODE_VERSION, &diagnostics);
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = dump_update_json(update_check_to_json(result));
            return with_cors(req, std::move(r));
        });

        // GET /api/update/job: latest GUI update job for reload/reopen recovery.
        CROW_ROUTE(app, "/api/update/job").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            std::lock_guard<std::mutex> lock(update_job_runtime->mu);
            if (!update_job_runtime->current) {
                crow::response r(404);
                r.add_header("Content-Type", "application/json");
                r.body = json{{"error", "UPDATE_JOB_NOT_FOUND"},
                              {"message", "no update job has been started"}}.dump();
                return with_cors(req, std::move(r));
            }
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            // 后一次安装失败或取消时,磁盘上仍是上一次装好的版本,刷新页面要拿到它。
            const auto& current = *update_job_runtime->current;
            const bool show_installed = update_job_runtime->installed &&
                (current.state == "failed" || current.state == "cancelled");
            r.body = dump_update_json(update_job_to_json(
                show_installed ? *update_job_runtime->installed : current));
            return with_cors(req, std::move(r));
        });

        // GET /api/update/jobs/:id: poll one GUI update job.
        CROW_ROUTE(app, "/api/update/jobs/<string>").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& job_id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            std::lock_guard<std::mutex> lock(update_job_runtime->mu);
            if (!update_job_runtime->current ||
                update_job_runtime->current->job_id != job_id) {
                crow::response r(404);
                r.add_header("Content-Type", "application/json");
                r.body = json{{"error", "UPDATE_JOB_NOT_FOUND"},
                              {"message", "update job not found"}}.dump();
                return with_cors(req, std::move(r));
            }
            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = dump_update_json(update_job_to_json(*update_job_runtime->current));
            return with_cors(req, std::move(r));
        });

        // POST /api/update/jobs/:id/cancel: cooperative cancellation before
        // install file replacement begins.
        CROW_ROUTE(app, "/api/update/jobs/<string>/cancel").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req, const std::string& job_id) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            std::lock_guard<std::mutex> lock(update_job_runtime->mu);
            if (!update_job_runtime->current ||
                update_job_runtime->current->job_id != job_id) {
                crow::response r(404);
                r.add_header("Content-Type", "application/json");
                r.body = json{{"error", "UPDATE_JOB_NOT_FOUND"},
                              {"message", "update job not found"}}.dump();
                return with_cors(req, std::move(r));
            }

            auto& job = *update_job_runtime->current;
            if (job.state == "cancelled") {
                crow::response r(200);
                r.add_header("Content-Type", "application/json");
                r.body = dump_update_json(update_job_to_json(job));
                return with_cors(req, std::move(r));
            }
            if (!update_job_can_cancel(job)) {
                crow::response r(409);
                r.add_header("Content-Type", "application/json");
                r.body = dump_update_json(json{{"error", "UPDATE_NOT_CANCELLABLE"},
                                               {"message", "update can no longer be cancelled"},
                                               {"job", update_job_to_json(job)}});
                return with_cors(req, std::move(r));
            }

            job.cancel_requested = true;
            if (update_job_runtime->diagnostics) {
                update_job_runtime->diagnostics->record("cancel_requested", {
                    {"job_id", job.job_id}, {"phase", job.phase}});
            }
            crow::response r(202);
            r.add_header("Content-Type", "application/json");
            r.body = dump_update_json(update_job_to_json(job));
            return with_cors(req, std::move(r));
        });

        // POST /api/update/start: manual or opted-in automatic GUI update job.
        CROW_ROUTE(app, "/api/update/start").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            auto pending_restart = [&](const std::string& available) -> std::optional<crow::response> {
                // Called with the job mutex held. An installed package stays the
                // answer unless a strictly newer release than it is available.
                const auto& job = update_job_runtime->installed;
                if (!job) return std::nullopt;
                const auto next = acecode::upgrade::parse_sem_version(available);
                const auto done = acecode::upgrade::parse_sem_version(job->target_version);
                if (!job->rollback && next && done &&
                    acecode::upgrade::compare_sem_version(*next, *done) > 0) {
                    return std::nullopt;
                }
                auto body = update_job_to_json(*job);
                body["started"] = false;
                body["latest_version"] = job->target_version;
                body["message"] = "update is already installed; restart ACECode to finish";
                crow::response response(202);
                response.add_header("Content-Type", "application/json");
                response.body = dump_update_json(body);
                return with_cors(req, std::move(response));
            };

            bool automatic = false;
            // 回滚:用户在版本更新记录里点了「回滚到此版本」。只拿它去清单里对版本号,
            // 下载地址与校验值一律取自清单。
            std::string rollback_version;
            if (!req.body.empty()) {
                const auto body = json::parse(req.body, nullptr, false);
                const bool automatic_requested = body.is_object() && body.contains("automatic") &&
                    body["automatic"].is_boolean() && body["automatic"].get<bool>();
                const bool bad_rollback = body.is_object() && body.contains("rollback_version") &&
                    (!body["rollback_version"].is_string() ||
                     body["rollback_version"].get<std::string>().empty() ||
                     automatic_requested);
                if (!body.is_object() ||
                    (body.contains("automatic") && !body["automatic"].is_boolean()) ||
                    bad_rollback) {
                    crow::response r(400);
                    r.add_header("Content-Type", "application/json");
                    r.body = json{{"error", "BAD_REQUEST"},
                                  {"message", "expected {automatic: boolean} or "
                                              "{rollback_version: non-empty string}"}}.dump();
                    return with_cors(req, std::move(r));
                }
                automatic = body.value("automatic", false);
                if (body.contains("rollback_version")) {
                    rollback_version = body["rollback_version"].get<std::string>();
                }
            }
            const bool rollback = !rollback_version.empty();
            auto automatic_disabled = [&]() {
                crow::response r(409);
                r.add_header("Content-Type", "application/json");
                r.body = json{{"error", "AUTO_UPDATE_DISABLED"},
                              {"message", "automatic updates are disabled"}}.dump();
                return with_cors(req, std::move(r));
            };

            {
                std::lock_guard<std::mutex> lock(update_job_runtime->mu);
                if (update_job_runtime->current &&
                    update_job_is_active(*update_job_runtime->current)) {
                    crow::response r(409);
                    r.add_header("Content-Type", "application/json");
                    r.body = dump_update_json(json{
                        {"error", "UPDATE_IN_PROGRESS"},
                        {"message", "an update job is already running"},
                        {"job", update_job_to_json(*update_job_runtime->current)}});
                    return with_cors(req, std::move(r));
                }
                // 装好的是回滚(或这次要回滚)时不联网,只能先重启。
                const auto& installed = update_job_runtime->installed;
                if (installed && (rollback || installed->rollback)) {
                    return std::move(*pending_restart({}));
                }
            }

            acecode::upgrade::UpdateCheckResult result;
            auto diagnostics = std::make_shared<acecode::upgrade::DiagnosticLog>(
                "gui_upgrade", path_from_utf8(deps.logs_dir));
            AppConfig config_snapshot;
            {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                if (automatic && !deps.app_config->upgrade.auto_update) return automatic_disabled();
                config_snapshot = *deps.app_config;
            }
            result = acecode::upgrade::check_for_update(config_snapshot,
                                                        ACECODE_VERSION, diagnostics.get());
            const std::string available =
                !rollback && result.update_available() ? result.latest_version : std::string{};
            {
                std::lock_guard<std::mutex> lock(update_job_runtime->mu);
                const bool active = update_job_runtime->current &&
                                    update_job_is_active(*update_job_runtime->current);
                if (!active) {
                    if (auto response = pending_restart(available)) return std::move(*response);
                }
            }
            const acecode::upgrade::UpdateReleaseSummary* rollback_release =
                rollback ? find_rollback_release(result, rollback_version) : nullptr;
            if (rollback && !rollback_release) {
                crow::response r(409);
                r.add_header("Content-Type", "application/json");
                r.body = dump_update_json(json{
                    {"error", "ROLLBACK_UNAVAILABLE"},
                    {"message", !result.error.empty()
                                    ? result.error
                                    : "version " + rollback_version +
                                          " is not available for rollback"},
                    {"log_path", result.log_path},
                    {"status", update_check_to_json(result)}});
                return with_cors(req, std::move(r));
            }
            if (!rollback && !result.update_available()) {
                const bool no_compatible_package =
                    result.status ==
                    acecode::upgrade::UpdateCheckStatus::NoCompatiblePackage;
                crow::response r(409);
                r.add_header("Content-Type", "application/json");
                r.body = dump_update_json(json{
                    {"error", no_compatible_package ? "NO_COMPATIBLE_PACKAGE" : "NO_UPDATE"},
                    {"message", !result.error.empty()
                                    ? result.error
                                    : "no compatible update is available"},
                    {"log_path", result.log_path},
                    {"status", update_check_to_json(result)}});
                return with_cors(req, std::move(r));
            }

            UpdateJobStatus initial;
            initial.job_id = SessionStorage::generate_session_id();
            initial.current_version = ACECODE_VERSION;
            initial.target_version = rollback ? rollback_release->version : result.latest_version;
            initial.bytes_total = rollback ? rollback_release->rollback_package_size
                                           : result.package_size;
            initial.log_path = diagnostics->path();
            initial.log_error = diagnostics->error();
            initial.automatic = automatic;
            initial.rollback = rollback;
            {
                // 回滚要先把自动更新关掉并落盘,否则装回旧版后马上又被自动升级回来;
                // 关开关与登记任务在同一把(独占)配置锁里完成,其余请求只读配置。
                std::shared_lock<std::shared_mutex> shared_config(app_config_mu, std::defer_lock);
                std::unique_lock<std::shared_mutex> exclusive_config(app_config_mu, std::defer_lock);
                if (rollback) exclusive_config.lock();
                else shared_config.lock();
                if (automatic && !deps.app_config->upgrade.auto_update) return automatic_disabled();
                std::lock_guard<std::mutex> lock(update_job_runtime->mu);
                if (update_job_runtime->current &&
                    update_job_is_active(*update_job_runtime->current)) {
                    crow::response r(409);
                    r.add_header("Content-Type", "application/json");
                    r.body = dump_update_json(json{
                        {"error", "UPDATE_IN_PROGRESS"},
                        {"message", "an update job is already running"},
                        {"job", update_job_to_json(*update_job_runtime->current)}});
                    return with_cors(req, std::move(r));
                }
                if (auto response = pending_restart(available)) return std::move(*response);
                if (rollback && deps.app_config->upgrade.auto_update) {
                    SettingsMutationOptions options;
                    options.config_path = deps.config_path;
                    options.live_config = deps.app_config;
                    const auto disabled = set_upgrade_settings(std::nullopt, false, options);
                    diagnostics->record("rollback_auto_update_disabled", {
                        {"ok", disabled.ok}, {"error", disabled.error}});
                    if (!disabled.ok) {
                        crow::response r(500);
                        r.add_header("Content-Type", "application/json");
                        r.body = dump_update_json(json{
                            {"error", "PERSIST_FAILED"},
                            {"message", "cannot turn off automatic updates before rollback: " +
                                            disabled.error}});
                        return with_cors(req, std::move(r));
                    }
                }
                if (update_job_runtime->current &&
                    update_job_runtime->current->target_version == initial.target_version) {
                    initial.automatic_failures = update_job_runtime->current->automatic_failures;
                }
                update_job_runtime->current = initial;
                update_job_runtime->diagnostics = diagnostics;
            }
            diagnostics->record("job_created", {{"job_id", initial.job_id},
                {"target_version", initial.target_version}, {"rollback", initial.rollback}});

            auto runtime = update_job_runtime;
            auto injected_runner = deps.run_update_command;
            auto run_job = [runtime, injected_runner, config_snapshot, initial, diagnostics]() mutable {
                auto publish = [runtime, diagnostics, job_id = initial.job_id](
                                   const acecode::upgrade::UpgradeProgress& progress) {
                    std::lock_guard<std::mutex> lock(runtime->mu);
                    if (!runtime->current || runtime->current->job_id != job_id) return;
                    auto& job = *runtime->current;
                    const auto phase = acecode::upgrade::upgrade_phase_name(progress.phase);
                    if (job.phase != phase) diagnostics->record("job_phase", {
                        {"job_id", job_id}, {"phase", phase}});
                    job.state = "running";
                    job.phase = phase;
                    if (!progress.current_version.empty()) {
                        job.current_version = progress.current_version;
                    }
                    if (!progress.target_version.empty()) {
                        job.target_version = progress.target_version;
                    }
                    job.bytes_downloaded = progress.bytes_downloaded;
                    job.bytes_total = progress.bytes_total;
                    if (!progress.backup_dir.empty()) job.backup_dir = progress.backup_dir;
                };
                auto cancellation_requested = [runtime, job_id = initial.job_id]() {
                    std::lock_guard<std::mutex> lock(runtime->mu);
                    return runtime->current &&
                           runtime->current->job_id == job_id &&
                           runtime->current->cancel_requested;
                };

                {
                    std::lock_guard<std::mutex> lock(runtime->mu);
                    if (runtime->current && runtime->current->job_id == initial.job_id) {
                        runtime->current->state = "running";
                    }
                }

                const std::string rollback_target =
                    initial.rollback ? initial.target_version : std::string{};
                std::string error;
                int code = 1;
                try {
                    if (injected_runner) {
                        code = injected_runner(
                            config_snapshot, publish, cancellation_requested, &error,
                            rollback_target);
                    } else {
                        std::ostringstream output;
                        std::ostringstream errors;
                        code = acecode::upgrade::run_upgrade_command(
                            config_snapshot, "", ACECODE_VERSION,
                            output, errors, false, publish, cancellation_requested, diagnostics.get(),
                            rollback_target);
                        if (code != 0 && error.empty()) {
                            error = trim_update_error(errors.str());
                        }
                    }
                } catch (const std::exception& e) {
                    // MSVC 的 filesystem_error / system_error 文本走 ANSI 代码页(中文
                    // Windows 为 GBK),在这里单独转码。上面 errors 流的文本已在各产生处
                    // 转好,其中的 UTF-8 路径经不起整串 ensure_utf8;漏网字节交给
                    // dump_update_json 兜底。
                    error = ensure_utf8(e.what());
                    code = 1;
                } catch (...) {
                    error = "unknown update failure";
                    code = 1;
                }

                diagnostics->record("job_finished", {{"job_id", initial.job_id},
                    {"exit_code", code}, {"error", error}});

                std::lock_guard<std::mutex> lock(runtime->mu);
                if (!runtime->current || runtime->current->job_id != initial.job_id) return;
                auto& job = *runtime->current;
                job.log_path = diagnostics->path();
                job.log_error = diagnostics->error();
                if (code == acecode::upgrade::kUpgradeCancelledExitCode) {
                    job.state = "cancelled";
                    job.phase = "cancelled";
                    job.restart_required = false;
                    job.error.clear();
                } else if (code == 0) {
                    job.state = "succeeded";
                    job.phase = "complete";
                    job.restart_required = true;
                    job.error.clear();
                    job.automatic_failures = 0;
                    runtime->installed = job;
                } else {
                    job.state = "failed";
                    if (job.automatic) job.automatic_failures = (std::min)(3, job.automatic_failures + 1);
                    job.restart_required = false;
                    job.error = diagnostics->with_location(error.empty() ? "update failed" : error);
                }
            };
            try {
                std::thread(std::move(run_job)).detach();
            } catch (const std::exception& e) {
                const std::string start_error = ensure_utf8(e.what());
                diagnostics->record("job_start_failed", {{"job_id", initial.job_id}, {"error", start_error}});
                std::lock_guard<std::mutex> lock(runtime->mu);
                auto& job = *runtime->current;
                job.state = "failed";
                job.error = diagnostics->with_location(start_error);
                if (job.automatic) job.automatic_failures = (std::min)(3, job.automatic_failures + 1);
                job.log_error = diagnostics->error();
                crow::response r(500);
                r.add_header("Content-Type", "application/json");
                r.body = dump_update_json(json{{"error", "UPDATE_START_FAILED"},
                                               {"message", job.error},
                                               {"job", update_job_to_json(job)}});
                return with_cors(req, std::move(r));
            }

            crow::response r(202);
            r.add_header("Content-Type", "application/json");
            auto body = update_job_to_json(initial);
            body["started"] = true;
            body["latest_version"] = result.latest_version;
            body["message"] = "acecode update job started";
            r.body = dump_update_json(body);
            return with_cors(req, std::move(r));
        });

        // PUT /api/config/custom-instructions body {text?:string, enabled?:bool},
        // 至少带一个;缺省的字段保持原值。
        CROW_ROUTE(app, "/api/config/custom-instructions").methods(crow::HTTPMethod::PUT)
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
            const bool has_text = body.is_object() && body.contains("text");
            const bool has_enabled = body.is_object() && body.contains("enabled");
            if (!body.is_object() || (!has_text && !has_enabled) ||
                (has_text && !body["text"].is_string()) ||
                (has_enabled && !body["enabled"].is_boolean())) {
                return json_err(400, "BAD_REQUEST",
                                "expected {text?: string, enabled?: boolean}");
            }

            std::optional<std::string> text;
            if (has_text) text = body["text"].get<std::string>();
            std::optional<bool> enabled;
            if (has_enabled) enabled = body["enabled"].get<bool>();
            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            SettingsMutationOptions options;
            options.config_path = deps.config_path;
            options.live_config = deps.app_config;
            const auto result =
                set_custom_instructions_settings(text, enabled, options);
            if (!result.ok) {
                const bool validation =
                    result.error_kind == SettingsMutationErrorKind::Validation;
                return json_err(
                    validation ? 400 : 500,
                    validation ? "BAD_REQUEST" : "PERSIST_FAILED",
                    result.error);
            }

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = custom_instructions_to_json(
                deps.app_config->custom_instructions).dump();
            return with_cors(req, std::move(r));
        });

        // PUT /api/config/connectors body {connectors:[...]}.
        CROW_ROUTE(app, "/api/config/connectors").methods(crow::HTTPMethod::PUT)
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
            if (!body.is_object() || !body.contains("connectors")) {
                return json_err(400, "BAD_REQUEST", "expected {connectors: array}");
            }

            std::vector<ConnectorConfig> parsed;
            std::string parse_error;
            if (!parse_connectors_json(body["connectors"], parsed, &parse_error)) {
                return json_err(400, "BAD_REQUEST", parse_error);
            }

            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            const auto before = deps.app_config->connectors;
            deps.app_config->connectors = std::move(parsed);
            try {
                if (!deps.config_path.empty()) {
                    save_config(*deps.app_config, deps.config_path);
                } else {
                    save_config(*deps.app_config);
                }
            } catch (const std::exception& e) {
                deps.app_config->connectors = before;
                return json_err(500, "PERSIST_FAILED", e.what());
            }

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = json{{"connectors", connectors_to_json(
                deps.app_config->connectors)}}.dump();
            return with_cors(req, std::move(r));
        });

        // PUT /api/config/ui-locale body {locale:string}.
        CROW_ROUTE(app, "/api/config/ui-locale").methods(crow::HTTPMethod::PUT)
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
                return json_err(400, "BAD_JSON",
                                std::string("invalid JSON body: ") + e.what());
            }
            if (!body.is_object() || !body.contains("locale") ||
                !body["locale"].is_string()) {
                return json_err(400, "BAD_REQUEST", "expected {locale: string}");
            }
            const std::string locale = body["locale"].get<std::string>();
            if (!is_valid_ui_locale(locale)) {
                return json_err(400, "INVALID_UI_LOCALE",
                                "locale must be auto, zh-CN, or en-US");
            }

            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            const std::string before = deps.app_config->ui.locale;
            deps.app_config->ui.locale = locale;
            try {
                if (!deps.config_path.empty()) {
                    save_config(*deps.app_config, deps.config_path);
                } else {
                    save_config(*deps.app_config);
                }
            } catch (const std::exception& e) {
                deps.app_config->ui.locale = before;
                return json_err(500, "PERSIST_FAILED", e.what());
            }

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = ui_locale_to_json(deps.app_config->ui).dump();
            return with_cors(req, std::move(r));
        });

        // PUT /api/config/default-permission-mode body {mode:string}.
        CROW_ROUTE(app, "/api/config/default-permission-mode").methods(crow::HTTPMethod::PUT)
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
            if (!body.is_object() ||
                !body.contains("mode") ||
                !body["mode"].is_string()) {
                return json_err(400, "BAD_REQUEST", "expected {mode: string}");
            }
            auto mode = parse_permission_mode_name(body["mode"].get<std::string>());
            if (!mode.has_value()) {
                return json_err(400, "INVALID_PERMISSION_MODE", "invalid permission mode");
            }

            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            SettingsMutationOptions options;
            options.config_path = deps.config_path;
            options.live_config = deps.app_config;
            options.apply_live = [this, mode](
                const AppConfig&,
                std::string&) {
                if (deps.session_registry) {
                    deps.session_registry->set_default_permission_mode(*mode);
                }
                return true;
            };
            const auto result = set_default_permission_mode(
                PermissionManager::mode_name(*mode),
                options);
            if (!result.ok) {
                const bool validation =
                    result.error_kind == SettingsMutationErrorKind::Validation;
                return json_err(
                    validation ? 400 : 500,
                    validation ? "INVALID_PERMISSION_MODE" : "PERSIST_FAILED",
                    result.error);
            }

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = permission_mode_to_json(*mode).dump();
            return with_cors(req, std::move(r));
        });

        // PUT /api/config/desktop-notifications body {enabled:boolean}.
        CROW_ROUTE(app, "/api/config/desktop-notifications").methods(crow::HTTPMethod::PUT)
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
                return json_err(400, "BAD_JSON",
                                std::string("invalid JSON body: ") + e.what());
            }
            if (!body.is_object() || !body.contains("enabled") ||
                !body["enabled"].is_boolean()) {
                return json_err(400, "BAD_REQUEST", "expected {enabled: boolean}");
            }

            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            SettingsMutationOptions options;
            options.config_path = deps.config_path;
            options.live_config = deps.app_config;
            const auto result = set_native_notifications_enabled(
                body["enabled"].get<bool>(),
                options);
            if (!result.ok) {
                return json_err(500, "PERSIST_FAILED", result.error);
            }

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = desktop_notifications_to_json(
                deps.app_config->desktop.notifications).dump();
            return with_cors(req, std::move(r));
        });

        // PUT /api/config/remote-web body {enabled:boolean}. The daemon's Crow
        // listener stays on loopback; only the supervised proxy child changes.
        CROW_ROUTE(app, "/api/config/remote-web").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return crow::response(503);

            const auto json_err =
                [this, &req](
                    int status,
                    const char* code,
                    const std::string& message) {
                    crow::response r(status);
                    r.add_header("Content-Type", "application/json");
                    r.add_header("Cache-Control", "no-store");
                    r.body = json{
                        {"error", code},
                        {"message", message},
                    }.dump();
                    return with_cors(req, std::move(r));
                };

            json body;
            try {
                body = json::parse(req.body);
            } catch (const std::exception& e) {
                return json_err(
                    400,
                    "BAD_JSON",
                    std::string("invalid JSON body: ") + e.what());
            }
            if (!body.is_object() ||
                !body.contains("enabled") ||
                !body["enabled"].is_boolean()) {
                return json_err(
                    400,
                    "BAD_REQUEST",
                    "expected {enabled: boolean}");
            }

            const bool enabled = body["enabled"].get<bool>();
            if (enabled && deps.dangerous) {
                return json_err(
                    409,
                    "DANGEROUS_MODE_REMOTE_WEB_FORBIDDEN",
                    "remote Web mode is unavailable while dangerous mode is active");
            }
            if (!deps.bind_override.empty()) {
                return json_err(409, "DAEMON_BIND_OVERRIDE",
                    "Restart the daemon without --bind to change remote Web mode");
            }
            if (!deps.remote_web_proxy) {
                return json_err(
                    503,
                    "REMOTE_WEB_PROXY_UNAVAILABLE",
                    "remote Web proxy control is unavailable");
            }

            std::lock_guard<std::mutex> proxy_lock(remote_web_proxy_mu);
            SettingsMutationResult result;
            if (enabled) {
                int configured_port = 0;
                {
                    std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                    configured_port = deps.app_config->web.remote_port;
                }
                const auto proxy = deps.remote_web_proxy->start(
                    configured_port,
                    runtime_port);
                if (!proxy.running || !proxy.error.empty() ||
                    (configured_port != 0 &&
                     proxy.port != configured_port)) {
                    return json_err(
                        502,
                        "REMOTE_WEB_PROXY_START_FAILED",
                        proxy.error.empty()
                            ? "remote Web proxy did not become ready"
                            : proxy.error);
                }

                std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
                SettingsMutationOptions options;
                options.config_path = deps.config_path;
                options.live_config = deps.app_config;
                result = set_remote_web_enabled(true, options);
                if (!result.ok && !shares->has_active(now_unix_ms() / 1000)) deps.remote_web_proxy->stop();
            } else {
                {
                    std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
                    SettingsMutationOptions options;
                    options.config_path = deps.config_path;
                    options.live_config = deps.app_config;
                    result = set_remote_web_enabled(false, options);
                }
                if (result.ok && !shares->has_active(now_unix_ms() / 1000)) deps.remote_web_proxy->stop();
            }
            if (!result.ok) {
                return json_err(500, "PERSIST_FAILED", result.error);
            }

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.add_header("Cache-Control", "no-store");
            r.body = remote_web_state_json(req).dump();
            return with_cors(req, std::move(r));
        });

        // PUT /api/config/upgrade: partial URL / automatic installation settings.
        CROW_ROUTE(app, "/api/config/upgrade").methods(crow::HTTPMethod::PUT)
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
            if (!body.is_object() ||
                (!body.contains("base_url") && !body.contains("auto_update")) ||
                (body.contains("base_url") && !body["base_url"].is_string()) ||
                (body.contains("auto_update") && !body["auto_update"].is_boolean())) {
                return json_err(400, "BAD_REQUEST", "expected base_url: string and/or auto_update: boolean");
            }

            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            SettingsMutationOptions options;
            options.config_path = deps.config_path;
            options.live_config = deps.app_config;
            const auto result = set_upgrade_settings(
                body.contains("base_url")
                    ? std::optional<std::string>(body["base_url"].get<std::string>()) : std::nullopt,
                body.contains("auto_update")
                    ? std::optional<bool>(body["auto_update"].get<bool>()) : std::nullopt,
                options);
            if (!result.ok) {
                const bool validation =
                    result.error_kind == SettingsMutationErrorKind::Validation;
                return json_err(
                    validation ? 400 : 500,
                    validation ? "BAD_REQUEST" : "PERSIST_FAILED",
                    result.error);
            }

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = upgrade_config_to_json(deps.app_config->upgrade).dump();
            return with_cors(req, std::move(r));
        });

        // POST /api/models/probe/cache is local-only. It accepts the same
        // connection draft as a real probe but never contacts the Provider.
        CROW_ROUTE(app, "/api/models/probe/cache").methods(crow::HTTPMethod::POST)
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
            std::string err_code;
            std::string err;
            auto parsed = parse_model_probe_request(body, err_code, err);
            if (!parsed) {
                return json_err(400,
                                err_code.empty() ? "BAD_REQUEST" : err_code.c_str(),
                                err);
            }

            const auto cached = read_model_probe_cache(
                model_probe_connection_fingerprint(*parsed));
            json out{{"cached", cached.has_value()}};
            if (cached) {
                out["models"] = cached->models;
                const auto capabilities =
                    model_probe_capabilities(*parsed, cached->models, cached->reasoning);
                out["model_reasoning"] = model_probe_reasoning_to_json(
                    cached->models, cached->reasoning);
                if (!capabilities.empty()) {
                    out["model_capabilities"] = capabilities;
                }
                if (!cached->context_windows.empty()) {
                    out["model_context_windows"] = cached->context_windows;
                }
                out["probed_at_ms"] = cached->probed_at_ms;
            }
            crow::response r(out.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // POST /api/models/probe: best-effort OpenAI-compatible or Anthropic /models probe.
        CROW_ROUTE(app, "/api/models/probe").methods(crow::HTTPMethod::POST)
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

            std::string err_code;
            std::string err;
            auto parsed = parse_model_probe_request(body, err_code, err);
            if (!parsed) {
                return json_err(400, err_code.empty() ? "BAD_REQUEST" : err_code.c_str(), err);
            }

            auto probe_success = [&](ParsedOpenAiModels parsed_models) {
                const auto capabilities =
                    model_probe_capabilities(*parsed, parsed_models.ids,
                                             parsed_models.reasoning);
                ModelProbeCacheEntry entry;
                entry.models = parsed_models.ids;
                entry.context_windows = parsed_models.context_windows;
                entry.reasoning = parsed_models.reasoning;
                entry.probed_at_ms = now_unix_ms();
                const bool cache_persisted = write_model_probe_cache(
                    model_probe_connection_fingerprint(*parsed),
                    entry);

                json out;
                out["model_reasoning"] = model_probe_reasoning_to_json(
                    parsed_models.ids, parsed_models.reasoning);
                out["models"] = std::move(parsed_models.ids);
                if (!capabilities.empty()) {
                    out["model_capabilities"] = capabilities;
                }
                if (!parsed_models.context_windows.empty()) {
                    out["model_context_windows"] =
                        std::move(parsed_models.context_windows);
                }
                out["probed_at_ms"] = entry.probed_at_ms;
                out["cache_persisted"] = cache_persisted;
                crow::response r(out.dump());
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };

            if (parsed->provider == "copilot") {
                const std::string github_token = load_github_token();
                if (github_token.empty()) {
                    return json_err(401,
                                    "COPILOT_AUTH_REQUIRED",
                                    "GitHub Copilot authentication is required");
                }

                CopilotModelsResult result = fetch_copilot_model_ids(github_token);
                if (!result.error.empty()) {
                    const int status = result.status_code == 401 ? 401 : 502;
                    return json_err(status,
                                    result.error.c_str(),
                                    result.message.empty()
                                        ? "Copilot model discovery failed"
                                        : result.message);
                }

                return probe_success({std::move(result.models), {}});
            }

            if (parsed->provider == "grok") {
                GrokModelsResult result = fetch_grok_model_ids();
                if (!result.error.empty()) {
                    const int status = result.status_code == 401 ? 401 : 502;
                    return json_err(status,
                                    result.error.c_str(),
                                    redact_grok_auth_diagnostic(
                                        result.message.empty()
                                            ? "Grok model discovery failed"
                                            : result.message));
                }
                return probe_success({std::move(result.models), {}});
            }

            auto result = probe_connection_models(*parsed);
            if (!result.models) {
                return json_err(result.error_code == "INVALID_REQUEST_HEADER" ? 400 : 502,
                                result.error_code.c_str(), result.error);
            }
            return probe_success(std::move(*result.models));
        });

        // PUT /api/config/ui-preferences accepts partial legacy or appearance
        // fields. Avatar display remains disabled; appearance values are the
        // stable, daemon-backed source of truth across loopback origins.
        CROW_ROUTE(app, "/api/config/ui-preferences").methods(crow::HTTPMethod::PUT)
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
            if (!body.is_object()) {
                return json_err(400, "BAD_REQUEST",
                                "expected a UI preferences object");
            }

            bool has_supported_field = false;
            if (body.contains("show_acecode_avatar")) {
                has_supported_field = true;
                if (!body["show_acecode_avatar"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "show_acecode_avatar must be a boolean");
                }
            }
            if (body.contains("theme")) {
                has_supported_field = true;
                if (!body["theme"].is_string() ||
                    !is_valid_web_ui_theme(body["theme"].get<std::string>())) {
                    return json_err(400, "BAD_REQUEST",
                                    "theme must be system, light, or dark");
                }
            }
            if (body.contains("color_theme")) {
                has_supported_field = true;
                if (!body["color_theme"].is_string() ||
                    !is_valid_web_ui_color_theme(
                        body["color_theme"].get<std::string>())) {
                    return json_err(400, "BAD_REQUEST",
                                    "color_theme must be blue, orange, eva-01, national-day-2026, new-year-2027, or an installed ai-* theme");
                }
            }
            if (body.contains("font_size")) {
                has_supported_field = true;
                if (!body["font_size"].is_string() ||
                    !is_valid_web_ui_font_size(
                        body["font_size"].get<std::string>())) {
                    return json_err(400, "BAD_REQUEST",
                                    "font_size must be small, medium, or large");
                }
            }
            if (body.contains("message_auto_collapse")) {
                has_supported_field = true;
                if (!body["message_auto_collapse"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "message_auto_collapse must be a boolean");
                }
            }
            if (body.contains("sidebar_session_time")) {
                has_supported_field = true;
                if (!body["sidebar_session_time"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "sidebar_session_time must be a boolean");
                }
            }
            if (body.contains("theme_variant")) {
                has_supported_field = true;
                if (!body["theme_variant"].is_string() ||
                    !is_valid_web_ui_theme_variant(
                        body["theme_variant"].get<std::string>())) {
                    return json_err(400, "BAD_REQUEST",
                                    "theme_variant must be empty or a lowercase variant ID");
                }
            }
            if (body.contains("theme_effects")) {
                has_supported_field = true;
                if (!body["theme_effects"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "theme_effects must be a boolean");
                }
            }
            if (body.contains("theme_sounds")) {
                has_supported_field = true;
                if (!body["theme_sounds"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "theme_sounds must be a boolean");
                }
            }
            if (body.contains("subagent_avatar_style")) {
                has_supported_field = true;
                if (!body["subagent_avatar_style"].is_string() ||
                    !is_valid_web_ui_subagent_avatar_style(
                        body["subagent_avatar_style"].get<std::string>())) {
                    return json_err(400, "BAD_REQUEST",
                                    "subagent_avatar_style must be geometric or pixel");
                }
            }
            if (body.contains("follow_up_prompts")) {
                has_supported_field = true;
                if (!body["follow_up_prompts"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "follow_up_prompts must be a boolean");
                }
            }
            if (body.contains("home_intent_prompts")) {
                has_supported_field = true;
                if (!body["home_intent_prompts"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "home_intent_prompts must be a boolean");
                }
            }
            if (body.contains("new_session_last_model")) {
                has_supported_field = true;
                if (!body["new_session_last_model"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "new_session_last_model must be a boolean");
                }
            }
            if (body.contains("busy_send_mode")) {
                has_supported_field = true;
                if (!body["busy_send_mode"].is_string() ||
                    !is_valid_web_ui_busy_send_mode(
                        body["busy_send_mode"].get<std::string>())) {
                    return json_err(400, "BAD_REQUEST",
                                    "busy_send_mode must be steer or queue");
                }
            }
            if (body.contains("confirm_message_edit")) {
                has_supported_field = true;
                if (!body["confirm_message_edit"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "confirm_message_edit must be a boolean");
                }
            }
            if (body.contains("next_step_box")) {
                has_supported_field = true;
                if (!body["next_step_box"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "next_step_box must be a boolean");
                }
            }
            if (body.contains("show_thinking")) {
                has_supported_field = true;
                if (!body["show_thinking"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "show_thinking must be a boolean");
                }
            }
            if (body.contains("side_chat_retention")) {
                has_supported_field = true;
                if (!body["side_chat_retention"].is_string() ||
                    !is_valid_web_ui_side_chat_retention(
                        body["side_chat_retention"].get<std::string>())) {
                    return json_err(400, "BAD_REQUEST",
                                    "side_chat_retention must be 30m, 1d, or forever");
                }
            }
            if (body.contains("weather_placement")) {
                has_supported_field = true;
                if (!body["weather_placement"].is_string() ||
                    !is_valid_web_ui_weather_placement(body["weather_placement"].get<std::string>())) {
                    return json_err(400, "BAD_REQUEST",
                                    "weather_placement must be home, session, or both");
                }
            }
            if (body.contains("code_theme")) {
                has_supported_field = true;
                if (!body["code_theme"].is_string() ||
                    !is_valid_web_ui_code_theme(body["code_theme"].get<std::string>())) {
                    return json_err(400, "BAD_REQUEST",
                                    "code_theme must be auto, light, or dark");
                }
            }
            if (body.contains("home_icon_hidden")) {
                has_supported_field = true;
                if (!body["home_icon_hidden"].is_boolean()) {
                    return json_err(400, "BAD_REQUEST",
                                    "home_icon_hidden must be a boolean");
                }
            }
            if (body.contains("home_icon_size")) {
                has_supported_field = true;
                if (!body["home_icon_size"].is_number_integer() ||
                    !is_valid_web_ui_home_icon_size(body["home_icon_size"].get<long long>())) {
                    return json_err(400, "BAD_REQUEST",
                                    "home_icon_size must be an integer between 24 and 160");
                }
            }
            if (body.contains("home_icon_shape")) {
                has_supported_field = true;
                if (!body["home_icon_shape"].is_string() ||
                    !is_valid_web_ui_home_icon_shape(body["home_icon_shape"].get<std::string>())) {
                    return json_err(400, "BAD_REQUEST",
                                    "home_icon_shape must be fit, rect, rounded, or circle");
                }
            }
            for (const char* key : {"home_title_no_workspace", "home_title_workspace"}) {
                if (!body.contains(key)) continue;
                has_supported_field = true;
                if (!body[key].is_string() || !is_valid_web_ui_home_title(body[key].get<std::string>())) {
                    return json_err(400, "BAD_REQUEST",
                                    std::string(key) + " must be at most 100 characters without control characters");
                }
            }
            if (!has_supported_field) {
                return json_err(400, "BAD_REQUEST",
                                "no supported UI preference field was provided");
            }

            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            if (body.contains("expected_appearance")) {
                if (!body["expected_appearance"].is_object())
                    return json_err(400, "BAD_REQUEST", "expected_appearance must be a UI preferences object");
                if (body["expected_appearance"] != ui_preferences_to_json(deps.app_config->web_ui))
                    return json_err(409, "APPEARANCE_CHANGED", "Appearance was changed by a later user action");
            }
            if (body.contains("color_theme")) {
                const auto id = body["color_theme"].get<std::string>();
                if ((themes::is_downloadable_theme(id) || themes::is_local_theme(id)) &&
                    (!theme_store || !theme_store->installed(id)))
                    return json_err(409, "THEME_NOT_INSTALLED", "Install the theme before applying it");
            }
            const auto before = deps.app_config->web_ui;
            deps.app_config->web_ui.show_acecode_avatar = false;
            if (body.contains("message_auto_collapse")) {
                deps.app_config->web_ui.message_auto_collapse =
                    body["message_auto_collapse"].get<bool>();
            }
            if (body.contains("theme")) {
                deps.app_config->web_ui.theme =
                    body["theme"].get<std::string>();
            }
            if (body.contains("color_theme")) {
                deps.app_config->web_ui.color_theme =
                    body["color_theme"].get<std::string>();
            }
            if (body.contains("font_size")) {
                deps.app_config->web_ui.font_size =
                    body["font_size"].get<std::string>();
            }
            if (body.contains("sidebar_session_time")) {
                deps.app_config->web_ui.sidebar_session_time =
                    body["sidebar_session_time"].get<bool>();
            }
            if (body.contains("theme_variant")) {
                deps.app_config->web_ui.theme_variant =
                    body["theme_variant"].get<std::string>();
            }
            if (body.contains("theme_effects")) {
                deps.app_config->web_ui.theme_effects =
                    body["theme_effects"].get<bool>();
            }
            if (body.contains("theme_sounds")) {
                deps.app_config->web_ui.theme_sounds =
                    body["theme_sounds"].get<bool>();
            }
            if (body.contains("subagent_avatar_style")) {
                deps.app_config->web_ui.subagent_avatar_style =
                    body["subagent_avatar_style"].get<std::string>();
            }
            if (body.contains("follow_up_prompts")) {
                deps.app_config->web_ui.follow_up_prompts =
                    body["follow_up_prompts"].get<bool>();
            }
            if (body.contains("home_intent_prompts")) {
                deps.app_config->web_ui.home_intent_prompts =
                    body["home_intent_prompts"].get<bool>();
            }
            if (body.contains("new_session_last_model")) {
                deps.app_config->web_ui.new_session_last_model =
                    body["new_session_last_model"].get<bool>();
            }
            if (body.contains("busy_send_mode")) {
                deps.app_config->web_ui.busy_send_mode =
                    body["busy_send_mode"].get<std::string>();
            }
            if (body.contains("confirm_message_edit")) {
                deps.app_config->web_ui.confirm_message_edit =
                    body["confirm_message_edit"].get<bool>();
            }
            if (body.contains("next_step_box")) {
                deps.app_config->web_ui.next_step_box =
                    body["next_step_box"].get<bool>();
            }
            if (body.contains("show_thinking")) {
                deps.app_config->web_ui.show_thinking =
                    body["show_thinking"].get<bool>();
            }
            if (body.contains("side_chat_retention")) {
                deps.app_config->web_ui.side_chat_retention =
                    body["side_chat_retention"].get<std::string>();
            }
            if (body.contains("weather_placement")) {
                deps.app_config->web_ui.weather_placement =
                    body["weather_placement"].get<std::string>();
            }
            if (body.contains("code_theme")) {
                deps.app_config->web_ui.code_theme =
                    body["code_theme"].get<std::string>();
            }
            if (body.contains("home_title_no_workspace")) {
                deps.app_config->web_ui.home_title_no_workspace =
                    body["home_title_no_workspace"].get<std::string>();
            }
            if (body.contains("home_title_workspace")) {
                deps.app_config->web_ui.home_title_workspace =
                    body["home_title_workspace"].get<std::string>();
            }
            if (body.contains("home_icon_hidden")) {
                deps.app_config->web_ui.home_icon_hidden =
                    body["home_icon_hidden"].get<bool>();
            }
            if (body.contains("home_icon_size")) {
                deps.app_config->web_ui.home_icon_size = body["home_icon_size"].get<int>();
            }
            if (body.contains("home_icon_shape")) {
                deps.app_config->web_ui.home_icon_shape =
                    body["home_icon_shape"].get<std::string>();
            }
            try {
                if (!deps.config_path.empty()) {
                    save_config(*deps.app_config, deps.config_path);
                } else {
                    save_config(*deps.app_config);
                }
            } catch (const std::exception& e) {
                deps.app_config->web_ui = before;
                return json_err(500, "PERSIST_FAILED", e.what());
            }

            crow::response r(200);
            r.add_header("Content-Type", "application/json");
            r.body = ui_preferences_to_json(deps.app_config->web_ui).dump();
            return with_cors(req, std::move(r));
        });
    }
} // namespace acecode::web
