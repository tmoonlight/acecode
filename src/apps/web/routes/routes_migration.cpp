// 设置 > 迁移:从 Claude Code / Codex / OpenCode 一次性搬到 ACECode。
// 只给本机请求:扫描会读用户主目录、迁移会搬接口密钥。
// 配置类(模型、MCP、全局指令、技能、命令)在请求里同步写完;会话在后台导入。
// 规则全文见 docs/settings-migration.md。

#include "web/server_impl.hpp"
#include "web/auth.hpp"

#include "config/mcp_config.hpp"
#include "config/settings_mutations.hpp"
#include "migration/config_items.hpp"
#include "migration/migration_scan.hpp"
#include "migration/migration_util.hpp"
#include "migration/session_import.hpp"
#include "session/session_storage.hpp"
#include "tool/mcp_manager.hpp"
#include "utils/abandonable_call.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <set>
#include <unordered_map>

namespace acecode::web {

using nlohmann::json;
namespace mig = acecode::migration;

namespace {

constexpr auto kScanCacheTtl = std::chrono::minutes(5);

json scan_to_json(const mig::MigrationScan& scan) {
    json items = json::array();
    for (const auto& item : scan.items) items.push_back(mig::item_to_json(item));
    return {
        {"source", scan.source},
        {"detected", scan.detected},
        {"root", ensure_utf8(scan.root)},
        {"items", std::move(items)},
    };
}

mig::ItemOutcome make_outcome(const mig::MigrationItem& item, const char* outcome, std::string reason = {}) {
    mig::ItemOutcome out;
    out.id = item.id;
    out.name = item.name;
    out.kind = item.kind;
    out.outcome = outcome;
    out.reason = std::move(reason);
    return out;
}

} // namespace

void WebServer::Impl::register_migration() {
    const auto respond = [this](const crow::request& req, int status, const json& body) {
        crow::response r(status);
        r.add_header("Content-Type", "application/json");
        r.add_header("Cache-Control", "no-store");
        r.body = body.dump(-1, ' ', false, json::error_handler_t::replace);
        return with_cors(req, std::move(r));
    };
    // 先验身份再看来源地址:分享访客走远程代理,要得到与其它接口一致的 401。
    const auto gate = [this, respond](const crow::request& req) -> std::optional<crow::response> {
        if (auto rejected = require_auth(req)) return rejected;
        if (!is_trusted_local_client_address(req.remote_ip_address)) {
            return respond(req, 403, {{"error", "LOCAL_ONLY"}});
        }
        return std::nullopt;
    };

    // 扫描时判断「已存在」用的 ACECode 现状。
    const auto target_state = [this](bool* reuse_external) {
        mig::MigrationTargetState target;
        {
            std::shared_lock<std::shared_mutex> lock(app_config_mu);
            if (deps.app_config) {
                target.saved_models = deps.app_config->saved_models;
                for (const auto& [name, server] : deps.app_config->mcp_servers) {
                    (void)server;
                    target.mcp_server_names.insert(name);
                }
                if (reuse_external) *reuse_external = deps.app_config->skills.reuse_opencode;
            }
        }
        if (deps.skill_registry) {
            for (const auto& skill : deps.skill_registry->list()) {
                target.skill_names.insert(skill.name);
                target.skill_names.insert(path_to_utf8(skill.skill_dir.filename()));
            }
        }
        std::vector<acecode::desktop::WorkspaceMeta> workspaces;
        if (deps.workspace_registry) workspaces = deps.workspace_registry->list();
        for (const auto& ws : workspaces) target.registered_project_keys.insert(mig::path_compare_key(ws.cwd));
        target.project_dir_for_cwd = [this, workspaces](const std::string& cwd) {
            const std::string key = mig::path_compare_key(cwd);
            for (const auto& ws : workspaces) {
                if (mig::path_compare_key(ws.cwd) == key) return workspace_project_dir(ws);
            }
            return SessionStorage::get_project_dir(cwd);
        };
        return target;
    };

    // 取缓存的扫描结果;过期或要求刷新时重扫。
    const auto get_scan = [this, target_state](const std::string& source, bool refresh) {
        if (!refresh) {
            std::lock_guard<std::mutex> lock(migration_runtime->mu);
            const auto it = migration_runtime->scans.find(source);
            if (it != migration_runtime->scans.end() &&
                std::chrono::steady_clock::now() - it->second.at < kScanCacheTtl) {
                return it->second.scan;
            }
        }
        bool reuse_external = true;
        const auto target = target_state(&reuse_external);
        const auto env = mig::default_migration_environment();
        auto scan = mig::scan_migration_source(source, env, target, reuse_external);
        std::size_t logged = 0;
        for (const auto& warning : scan.warnings) {
            if (++logged > 20) break;
            LOG_WARN("[migration] " + source + " scan: " + ensure_utf8(warning));
        }
        LOG_INFO("[migration] scanned " + source + " items=" + std::to_string(scan.items.size()));
        std::lock_guard<std::mutex> lock(migration_runtime->mu);
        migration_runtime->scans[source] = {scan, std::chrono::steady_clock::now()};
        return scan;
    };

    CROW_ROUTE(app, "/api/migration/sources").methods(crow::HTTPMethod::GET)
    ([this, respond, gate](const crow::request& req) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        const auto env = mig::default_migration_environment();
        json sources = json::array();
        for (const char* source : {mig::kSourceClaude, mig::kSourceCodex, mig::kSourceOpencode}) {
            std::string root;
            const bool detected = mig::source_detected(source, env, &root);
            json entry = {{"id", source}, {"detected", detected}, {"root", ensure_utf8(root)}};
            std::lock_guard<std::mutex> lock(migration_runtime->mu);
            const auto latest = migration_runtime->latest_job_by_source.find(source);
            if (latest != migration_runtime->latest_job_by_source.end()) {
                const auto job = migration_runtime->jobs.find(latest->second);
                if (job != migration_runtime->jobs.end()) entry["job"] = mig::job_to_json(job->second);
            }
            sources.push_back(std::move(entry));
        }
        return respond(req, 200, {{"sources", std::move(sources)}});
    });

    CROW_ROUTE(app, "/api/migration/sources/<string>").methods(crow::HTTPMethod::GET)
    ([respond, gate, get_scan](const crow::request& req, const std::string& source) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        if (!mig::is_known_source(source)) return respond(req, 404, {{"error", "UNKNOWN_SOURCE"}});
        const char* refresh = req.url_params.get("refresh");
        const auto scan = get_scan(source, refresh && std::string(refresh) == "1");
        return respond(req, 200, scan_to_json(scan));
    });

    CROW_ROUTE(app, "/api/migration/sources/<string>/run").methods(crow::HTTPMethod::POST)
    ([this, respond, gate, get_scan](const crow::request& req, const std::string& source) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        if (!mig::is_known_source(source)) return respond(req, 404, {{"error", "UNKNOWN_SOURCE"}});
        if (!deps.app_config) return respond(req, 503, {{"error", "CONFIG_UNAVAILABLE"}});
        std::set<std::string> wanted;
        try {
            const json body = json::parse(req.body.empty() ? "{}" : req.body);
            if (!body.contains("item_ids") || !body["item_ids"].is_array()) {
                return respond(req, 400, {{"error", "ITEM_IDS_REQUIRED"}});
            }
            for (const auto& id : body["item_ids"]) {
                if (id.is_string()) wanted.insert(id.get<std::string>());
            }
        } catch (const std::exception&) {
            return respond(req, 400, {{"error", "BAD_JSON"}});
        }
        {
            std::lock_guard<std::mutex> lock(migration_runtime->mu);
            for (const auto& [id, job] : migration_runtime->jobs) {
                (void)id;
                if (job.state == "running") return respond(req, 409, {{"error", "MIGRATION_RUNNING"}});
            }
        }

        const auto scan = get_scan(source, false);
        std::vector<mig::MigrationItem> selected;
        for (const auto& item : scan.items) {
            if (wanted.count(item.id) && item.status == "ready") selected.push_back(item);
        }
        const auto env = mig::default_migration_environment();
        mig::MigrationJob job;
        job.job_id = SessionStorage::generate_session_id();
        job.source = source;
        job.total = static_cast<int>(selected.size());

        // ---- 模型:走「新增模型」同一条写入路径 ----
        for (const auto& item : selected) {
            if (item.kind != "model") continue;
            std::string err;
            auto draft = parse_model_draft(item.payload, err);
            if (!draft) {
                job.results.push_back(make_outcome(item, "failed", err));
                continue;
            }
            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            SettingsMutationOptions options;
            options.config_path = deps.config_path;
            options.live_config = deps.app_config;
            const auto result = add_saved_model_setting(*draft, options);
            if (!result.ok) {
                job.results.push_back(make_outcome(item, result.error_code == "NAME_TAKEN" ? "skipped" : "failed",
                    result.error_code.empty() ? result.error : result.error_code));
                continue;
            }
            refresh_image_generation_tool_locked();
            request_model_reasoning_sync(draft->name);
            job.results.push_back(make_outcome(item, "migrated"));
        }

        // ---- MCP:合并进全局配置后一次落盘,再让运行中的连接对齐 ----
        std::vector<const mig::MigrationItem*> mcp_items;
        for (const auto& item : selected) {
            if (item.kind == "mcp") mcp_items.push_back(&item);
        }
        if (!mcp_items.empty()) {
            std::lock_guard<std::mutex> operation_lock(mcp_config_mu);
            McpServerMap servers;
            AppConfig snapshot;
            std::vector<const mig::MigrationItem*> added;
            try {
                std::lock_guard<std::shared_mutex> lock(app_config_mu);
                servers = deps.app_config->mcp_servers;
                for (const auto* item : mcp_items) {
                    if (servers.count(item->name)) {
                        job.results.push_back(make_outcome(*item, "skipped", "exists"));
                        continue;
                    }
                    try {
                        auto parsed = parse_mcp_config(json{{item->name, item->payload}});
                        for (auto& [name, cfg] : parsed) servers[name] = std::move(cfg);
                        added.push_back(item);
                    } catch (const std::exception&) {
                        job.results.push_back(make_outcome(*item, "failed", "invalid"));
                    }
                }
                if (!added.empty()) {
                    snapshot = *deps.app_config;
                    snapshot.mcp_servers = servers;
                    if (deps.config_path.empty()) save_config(snapshot);
                    else save_config(snapshot, deps.config_path);
                    deps.app_config->mcp_servers = servers;
                }
                for (const auto* item : added) job.results.push_back(make_outcome(*item, "migrated"));
            } catch (const std::exception& e) {
                for (const auto* item : added) job.results.push_back(make_outcome(*item, "failed", e.what()));
                added.clear();
            }
            if (!added.empty()) {
                if (deps.mcp_manager && deps.tools) deps.mcp_manager->reconcile_scope("", servers, *deps.tools);
                if (deps.session_registry) deps.session_registry->refresh_mcp_policy(snapshot);
            }
        }

        // ---- 全局指令 / 技能 / 命令:写 ACECode 自己的目录 ----
        bool skills_changed = false;
        for (const auto& item : selected) {
            if (item.kind != "instructions" && item.kind != "skill" && item.kind != "command") continue;
            auto outcome = mig::apply_file_item(item, env);
            if (item.kind == "skill" && outcome.outcome == "migrated") skills_changed = true;
            job.results.push_back(std::move(outcome));
        }
        if (skills_changed && deps.skill_registry) deps.skill_registry->reload();

        // ---- 会话:先把目标项目定下来(没登记的文件夹自动登记,草稿目录放「无工作区」),再交给后台 ----
        std::vector<std::pair<mig::MigrationItem, mig::SessionImportTarget>> tasks;
        std::set<std::string> touched_hashes;
        if (deps.workspace_registry) deps.workspace_registry->scan(projects_dir());
        const std::string no_workspace_root = no_workspace_cache_root();
        bool no_workspace_touched = false;
        for (const auto& item : selected) {
            if (item.kind != "session") continue;
            if (item.payload.value("no_workspace", false)) {
                mig::SessionImportTarget target;
                target.no_workspace_cwd = [no_workspace_root](const std::string& session_id) {
                    return no_workspace_session_cwd(session_id, no_workspace_root);
                };
                tasks.push_back({item, std::move(target)});
                no_workspace_touched = true;
                continue;
            }
            if (!deps.workspace_registry) {
                job.results.push_back(make_outcome(item, "failed", "workspace_registry_unavailable"));
                continue;
            }
            const std::string root = item.payload.value("project_root", item.cwd);
            if (!mig::directory_exists(root)) {
                job.results.push_back(make_outcome(item, "failed", "folder_missing"));
                continue;
            }
            const std::string key = mig::path_compare_key(root);
            std::optional<acecode::desktop::WorkspaceMeta> workspace;
            for (const auto& ws : deps.workspace_registry->list()) {
                if (mig::path_compare_key(ws.cwd) == key) {
                    workspace = ws;
                    break;
                }
            }
            if (!workspace) {
                workspace = deps.workspace_registry->register_new(projects_dir(), root);
                LOG_INFO("[migration] workspace registered hash=" + workspace->hash);
                if (global_session_search) global_session_search->request_discovery();
            }
            touched_hashes.insert(workspace->hash);
            tasks.push_back({item, mig::SessionImportTarget{workspace->cwd, workspace_project_dir(*workspace)}});
        }

        if (no_workspace_touched && global_session_search) global_session_search->request_discovery();
        int migrated = 0;
        for (const auto& r : job.results) migrated += r.outcome == "migrated" ? 1 : 0;
        LOG_INFO("[migration] " + source + " config items=" + std::to_string(job.results.size()) +
                 " migrated=" + std::to_string(migrated) + " sessions=" + std::to_string(tasks.size()));
        job.done = static_cast<int>(job.results.size());
        job.state = tasks.empty() ? "complete" : "running";
        {
            std::lock_guard<std::mutex> lock(migration_runtime->mu);
            migration_runtime->scans.erase(source);
            migration_runtime->jobs[job.job_id] = job;
            migration_runtime->latest_job_by_source[source] = job.job_id;
        }
        const json initial = mig::job_to_json(job);

        if (!tasks.empty()) {
            spawn_owned_detached("settings-migration",
                [runtime = migration_runtime,
                 search = std::weak_ptr<GlobalSessionSearchService>(global_session_search),
                 job_id = job.job_id, source, env, tasks = std::move(tasks),
                 hashes = std::move(touched_hashes)] {
                    int imported = 0;
                    int failed = 0;
                    for (const auto& [item, target] : tasks) {
                        {
                            std::lock_guard<std::mutex> lock(runtime->mu);
                            runtime->jobs[job_id].current = item.name;
                        }
                        auto outcome = mig::import_session_item(item, target, env);
                        imported += outcome.outcome == "migrated" ? 1 : 0;
                        failed += outcome.outcome == "failed" ? 1 : 0;
                        std::lock_guard<std::mutex> lock(runtime->mu);
                        auto& job = runtime->jobs[job_id];
                        job.results.push_back(std::move(outcome));
                        job.done += 1;
                    }
                    {
                        std::lock_guard<std::mutex> lock(runtime->mu);
                        auto& job = runtime->jobs[job_id];
                        job.current.clear();
                        job.state = "complete";
                        runtime->scans.erase(source);
                    }
                    LOG_INFO("[migration] " + source + " sessions imported=" + std::to_string(imported) +
                             " failed=" + std::to_string(failed));
                    if (auto service = search.lock()) {
                        for (const auto& hash : hashes) service->invalidate_project(hash);
                    }
                });
        }
        return respond(req, 202, initial);
    });

    CROW_ROUTE(app, "/api/migration/jobs/<string>").methods(crow::HTTPMethod::GET)
    ([this, respond, gate](const crow::request& req, const std::string& job_id) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        std::lock_guard<std::mutex> lock(migration_runtime->mu);
        const auto it = migration_runtime->jobs.find(job_id);
        if (it == migration_runtime->jobs.end()) return respond(req, 404, {{"error", "JOB_NOT_FOUND"}});
        return respond(req, 200, mig::job_to_json(it->second));
    });
}

} // namespace acecode::web
