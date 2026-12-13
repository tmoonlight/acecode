// POST /api/files/import — 右侧文件树「从系统拖文件进来」(docs/web-chat/file-tree-external-drop.md)。
//
// 桌面壳把被拖文件的本机路径交给页面,页面连同目标目录一起发到这里,daemon 在本机复制。
// 只在桌面版托管的 daemon、且请求来自本机时开放:按路径读的是 daemon 所在机器的任意
// 文件,远程客户端拿到的路径也不是这台机器的。写入只落在已登记的工作区目录里。
#include "web/server_impl.hpp"
#include "workspace/file_import.hpp"
#include "tool/mtime_tracker.hpp"

namespace acecode::web {

using nlohmann::json;

namespace {

constexpr std::size_t kMaxImportSources = 1000;

std::optional<FileImportConflict> parse_conflict(const json& body) {
    if (!body.contains("conflict")) return FileImportConflict::Ask;
    if (!body["conflict"].is_string()) return std::nullopt;
    const auto value = body["conflict"].get<std::string>();
    if (value == "ask") return FileImportConflict::Ask;
    if (value == "replace") return FileImportConflict::Replace;
    if (value == "keep_both") return FileImportConflict::KeepBoth;
    return std::nullopt;
}

std::string join_tree_path(const std::string& dir, const std::string& name) {
    std::string base = dir;
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) base.pop_back();
    return base.empty() ? name : base + "/" + name;
}

} // namespace

void WebServer::Impl::register_file_import() {
    CROW_ROUTE(app, "/api/files/import").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });

    CROW_ROUTE(app, "/api/files/import").methods(crow::HTTPMethod::POST)
    ([this](const crow::request& req) {
        if (auto rej = require_auth(req)) return std::move(*rej);
        const auto respond = [this, &req](int status, const json& body) {
            crow::response r(status, body.dump(-1, ' ', false, json::error_handler_t::replace));
            r.add_header("Content-Type", "application/json");
            r.add_header("Cache-Control", "no-store");
            return with_cors(req, std::move(r));
        };
        if (!deps.desktop_managed || !is_trusted_local_client_address(req.remote_ip_address)) {
            return respond(403, {{"error", "file import unavailable"}});
        }

        const auto body = json::parse(req.body, nullptr, false);
        if (!body.is_object() || !body.contains("cwd") || !body["cwd"].is_string() ||
            body["cwd"].get<std::string>().empty() ||
            (body.contains("dir") && !body["dir"].is_string()) ||
            !body.contains("sources") || !body["sources"].is_array()) {
            return respond(400, {{"error", "cwd and sources required"}});
        }
        const auto conflict = parse_conflict(body);
        if (!conflict) return respond(400, {{"error", "invalid conflict"}});
        const auto& raw_sources = body["sources"];
        if (raw_sources.empty() || raw_sources.size() > kMaxImportSources) {
            return respond(400, {{"error", "invalid sources"}});
        }
        std::vector<std::filesystem::path> sources;
        sources.reserve(raw_sources.size());
        for (const auto& source : raw_sources) {
            if (!source.is_string() || source.get<std::string>().empty()) {
                return respond(400, {{"error", "invalid sources"}});
            }
            sources.push_back(path_from_utf8(source.get<std::string>()));
        }

        const std::string cwd = body["cwd"].get<std::string>();
        const std::string dir = body.value("dir", std::string{});
        const auto validated = validate_path_within(cwd, dir, allowed_file_cwds());
        if (std::holds_alternative<FileError>(validated)) {
            const auto& err = std::get<FileError>(validated);
            return respond(400, {{"error", err.kind == FileErrorKind::UnknownWorkspace
                ? "unknown workspace" : "path outside workspace"}});
        }
        const auto target = std::get<std::filesystem::path>(validated);
        std::error_code ec;
        if (!std::filesystem::is_directory(target, ec) || ec) {
            return respond(404, {{"error", "target directory not found"}});
        }

        const auto result = import_into_directory(target, sources, *conflict);
        if (!result.clashes.empty()) {
            json clashes = json::array();
            for (const auto& clash : result.clashes) {
                clashes.push_back({{"name", clash.name},
                                   {"kind", clash.directory ? "dir" : "file"}});
            }
            return respond(409, {{"error", "conflict"}, {"conflicts", std::move(clashes)}});
        }

        json items = json::array();
        bool wrote = false;
        for (const auto& item : result.items) {
            json entry{
                {"source_name", item.source_name},
                {"name", item.name},
                {"kind", item.directory ? "dir" : "file"},
                {"status", item.status},
            };
            if (item.status == "imported") {
                wrote = true;
                entry["path"] = join_tree_path(dir, item.name);
            }
            if (!item.reason.empty()) entry["reason"] = item.reason;
            if (!item.detail.empty()) entry["detail"] = item.detail;
            if (item.entries_failed > 0) entry["entries_failed"] = item.entries_failed;
            if (item.links_skipped > 0) entry["links_skipped"] = item.links_skipped;
            items.push_back(std::move(entry));
        }
        for (const auto& file : result.overwritten_files) {
            MtimeTracker::instance().invalidate_agent_read_state(path_to_utf8(file));
        }
        if (wrote && deps.session_registry) {
            deps.session_registry->invalidate_git_snapshots_in_cwd(cwd);
        }
        return respond(200, {{"items", std::move(items)}});
    });
}

} // namespace acecode::web
