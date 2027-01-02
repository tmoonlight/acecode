// routes_files.cpp — Route registrations extracted from server.cpp
#include "web/server_impl.hpp"
#include "web/auth.hpp"
#include "web/preview_check.hpp"
#include "ooxml/document_file.hpp"
#include "skills/skill_init.hpp"
#include "config/config.hpp"
#include "tool/mtime_tracker.hpp"
#include "tool/text_file_errors.hpp"
#include "tool/safe_text_write.hpp"
#include "utils/url_encoding.hpp"
#include "utils/utf8_path.hpp"

namespace acecode::web {

using nlohmann::json;

namespace {

std::size_t mermaid_export_limit(const std::string& filename) {
    const auto dot = filename.rfind('.');
    if (dot == std::string::npos) return 0;
    const auto stem = filename.substr(0, dot);
    if (stem != "mermaid_flowchart" && stem != "mermaid_state" &&
        stem != "mermaid_class" && stem != "mermaid_er" &&
        stem != "mermaid_sequence" && stem != "mermaid_diagram") return 0;
    const auto extension = filename.substr(dot);
    if (extension == ".mmd") return 64 * 1024;
    if (extension == ".svg") return 4 * 1024 * 1024;
    // 16 Mpixels at four bytes per pixel plus PNG encoding overhead.
    if (extension == ".png") return 65 * 1024 * 1024;
    return 0;
}

} // namespace

void WebServer::Impl::register_files() {
        CROW_ROUTE(app, "/api/files").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/files/content").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/files/blob").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/files/editable").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
        CROW_ROUTE(app, "/api/files/export").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) { return cors_preflight(req); });
        CROW_ROUTE(app, "/api/files/export-mermaid").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) { return cors_preflight(req); });

        // 把 FileError 序列化为 (status_code, json) — 共用给两个端点。
        // err.message 透出到 body.detail 便于浏览器 network tab 排查;不会泄露
        // 系统路径以外的敏感信息(全是 caller 自己传的 cwd/path)。
        auto error_response = [this](const crow::request& req,
                                      const FileError& err) -> crow::response {
            crow::response r;
            r.add_header("Content-Type", "application/json");
            json body;
            switch (err.kind) {
                case FileErrorKind::UnknownWorkspace:
                    r.code = 400;
                    body["error"] = "unknown workspace";
                    break;
                case FileErrorKind::PathOutsideWorkspace:
                    r.code = 400;
                    body["error"] = "path outside workspace";
                    break;
                case FileErrorKind::NotFound:
                    r.code = 404;
                    body["error"] = "not found";
                    break;
                case FileErrorKind::TooLarge:
                    r.code = 415;
                    body["error"] = "file too large";
                    body["size"]  = err.size;
                    break;
                case FileErrorKind::Binary:
                    r.code = 415;
                    body["error"] = "binary";
                    break;
                case FileErrorKind::IoError:
                default:
                    r.code = 500;
                    body["error"] = "io error";
                    break;
            }
            if (!err.message.empty()) body["detail"] = err.message;
            r.body = body.dump();
            return with_cors(req, std::move(r));
        };

        // GET /api/files?cwd=<abs>&path=<rel>&show_hidden=<0|1>
        CROW_ROUTE(app, "/api/files").methods(crow::HTTPMethod::GET)
        ([this, error_response](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            std::string cwd_q;
            std::string path_q;
            bool show_hidden = false;
            bool show_noise = false;
            if (auto c = req.url_params.get("cwd"))         cwd_q = c;
            if (auto p = req.url_params.get("path"))        path_q = p;
            if (auto s = req.url_params.get("show_hidden")) {
                std::string v = s;
                show_hidden = (v == "1" || v == "true");
            }
            if (auto s = req.url_params.get("show_noise")) {
                std::string v = s;
                show_noise = (v == "1" || v == "true");
            }
            // 没给、不是正整数或长得离谱就当没有上限。
            auto limit = static_cast<std::size_t>(-1);
            if (auto l = req.url_params.get("limit")) {
                const std::string v = l;
                if (!v.empty() && v.size() < 10 && v.find_first_not_of("0123456789") == std::string::npos && std::stoul(v) > 0)
                    limit = std::stoul(v);
            }
            if (cwd_q.empty()) {
                crow::response r(400);
                r.body = R"({"error":"cwd parameter required"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto allowed_cwds = allowed_file_cwds();
            auto validated = validate_path_within(cwd_q, path_q, allowed_cwds);
            if (std::holds_alternative<FileError>(validated)) {
                return error_response(req, std::get<FileError>(validated));
            }
            auto abs_target = std::get<std::filesystem::path>(validated);
            auto abs_cwd_v = validate_path_within(cwd_q, "", allowed_cwds);
            // abs_cwd_v 不可能失败(同样的 cwd 才到这一步);保险起见 fallback
            std::filesystem::path abs_cwd =
                std::holds_alternative<std::filesystem::path>(abs_cwd_v)
                    ? std::get<std::filesystem::path>(abs_cwd_v)
                    : path_from_utf8(cwd_q);

            auto listed = list_directory(abs_target, abs_cwd, show_hidden, show_noise, limit);
            if (std::holds_alternative<FileError>(listed)) {
                return error_response(req, std::get<FileError>(listed));
            }
            auto& entries = std::get<std::vector<FileEntry>>(listed);
            json arr = json::array();
            for (const auto& e : entries) {
                json item;
                item["name"] = e.name;
                item["path"] = e.path;
                item["kind"] = e.kind;
                if (e.size.has_value())        item["size"]        = *e.size;
                if (e.modified_ms.has_value()) item["modified_ms"] = *e.modified_ms;
                arr.push_back(std::move(item));
            }
            crow::response r(arr.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // GET /api/files/content?cwd=<abs>&path=<rel>
        CROW_ROUTE(app, "/api/files/content").methods(crow::HTTPMethod::GET)
        ([this, error_response](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            std::string cwd_q;
            std::string path_q;
            if (auto c = req.url_params.get("cwd"))  cwd_q  = c;
            if (auto p = req.url_params.get("path")) path_q = p;
            if (cwd_q.empty() || path_q.empty()) {
                crow::response r(400);
                r.body = R"({"error":"cwd and path parameters required"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto validated = resolve_preview_path(cwd_q, path_q);
            if (std::holds_alternative<FileError>(validated)) {
                return error_response(req, std::get<FileError>(validated));
            }
            auto abs_file = std::get<std::filesystem::path>(validated);

            const bool check_only = preview_check_only(req);
            auto content = read_file_content(abs_file, check_only);
            if (std::holds_alternative<FileError>(content)) {
                return error_response(req, std::get<FileError>(content));
            }
            if (check_only) return with_cors(req, preview_check_passed());
            crow::response r(std::get<std::string>(content));
            r.add_header("Content-Type", "text/plain; charset=utf-8");
            r.add_header("Cache-Control", "no-cache");
            return with_cors(req, std::move(r));
        });

        auto desktop_edit_rejected = [this](const crow::request& req) {
            crow::response r(403);
            r.add_header("Content-Type", "application/json");
            r.body = R"({"error":"desktop file editing unavailable"})";
            return with_cors(req, std::move(r));
        };

        auto editable_text_payload = [](const TextFileBuffer& buffer) {
            return json{
                {"text", buffer.text},
                {"read_id", read_id_for_text_buffer(buffer.path, buffer.raw_bytes)},
                {"encoding", text_encoding_label(buffer.metadata.encoding)},
                {"line_ending", line_ending_label(buffer.metadata.line_ending)},
                {"has_bom", buffer.metadata.has_bom},
                {"size", buffer.raw_bytes.size()},
            };
        };

        auto editable_error_response = [this](const crow::request& req,
                                               int status,
                                               const std::string& error,
                                               const std::string& detail = "") {
            crow::response r(status);
            r.add_header("Content-Type", "application/json");
            json body{{"error", error}};
            if (!detail.empty()) body["detail"] = detail;
            r.body = body.dump();
            return with_cors(req, std::move(r));
        };

        auto validate_editable_target = [this](const std::string& cwd,
                                                const std::string& path)
            -> std::variant<std::filesystem::path, FileError> {
            // 只看文件最终落在哪个已登记的根里:详情页签打开绝对路径时 cwd 可能
            // 是文件所在子目录,或同一目录经 junction 的另一种写法。
            return resolve_editable_path(cwd, path, allowed_file_cwds());
        };

        // GET /api/files/editable?cwd=<registered-root>&path=<relative>
        // Strictly decodes a text file and returns an original-byte revision for PUT.
        CROW_ROUTE(app, "/api/files/editable").methods(crow::HTTPMethod::GET)
        ([this, desktop_edit_rejected, editable_error_response, editable_text_payload,
          validate_editable_target, error_response](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.desktop_managed) return desktop_edit_rejected(req);

            const std::string cwd_q = req.url_params.get("cwd")
                ? req.url_params.get("cwd") : "";
            const std::string path_q = req.url_params.get("path")
                ? req.url_params.get("path") : "";
            if (cwd_q.empty() || path_q.empty()) {
                return editable_error_response(
                    req, 400, "cwd and path parameters required");
            }

            auto validated = validate_editable_target(cwd_q, path_q);
            if (std::holds_alternative<FileError>(validated)) {
                return error_response(req, std::get<FileError>(validated));
            }
            const auto abs_file = std::get<std::filesystem::path>(validated);
            // 只给下面几个 stat 用;读写走的是同一套文本文件函数,它们自己处理超长路径。
            const auto file_io = long_path_for_io(abs_file);
            std::error_code ec;
            if (!std::filesystem::exists(file_io, ec) || ec ||
                std::filesystem::is_directory(file_io, ec)) {
                return editable_error_response(req, 404, "not found");
            }
            const auto size = std::filesystem::file_size(file_io, ec);
            constexpr std::uint64_t kMaxEditableBytes = 5ull * 1024 * 1024;
            if (ec) {
                return editable_error_response(req, 500, "io error", ec.message());
            }
            if (size > kMaxEditableBytes) {
                return editable_error_response(req, 415, "file too large");
            }

            const std::string abs_path = path_to_utf8(abs_file);
            auto guard = MtimeTracker::instance().acquire_write_guard(abs_path);
            auto decoded = with_text_file_tool_errors(read_text_file_buffer(abs_path, false));
            if (!decoded.success) {
                return editable_error_response(req, 415, "unsafe text", decoded.error);
            }
            if (preview_check_only(req)) return with_cors(req, preview_check_passed());

            crow::response r(editable_text_payload(decoded.buffer).dump());
            r.add_header("Content-Type", "application/json");
            r.add_header("Cache-Control", "no-cache");
            return with_cors(req, std::move(r));
        });

        // PUT /api/files/editable body {cwd,path,text,read_id}
        // Compares the original bytes while holding the same per-file lock used by
        // agent file tools, then writes with the file's current encoding/EOL metadata.
        CROW_ROUTE(app, "/api/files/editable").methods(crow::HTTPMethod::PUT)
        ([this, desktop_edit_rejected, editable_error_response, editable_text_payload,
          validate_editable_target, error_response](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.desktop_managed) return desktop_edit_rejected(req);

            json body;
            try {
                body = json::parse(req.body);
            } catch (const std::exception& e) {
                return editable_error_response(req, 400, "invalid json", e.what());
            }
            if (!body.is_object() || !body.contains("cwd") || !body["cwd"].is_string() ||
                !body.contains("path") || !body["path"].is_string() ||
                !body.contains("text") || !body["text"].is_string() ||
                !body.contains("read_id") || !body["read_id"].is_string()) {
                return editable_error_response(
                    req, 400, "cwd, path, text and read_id required");
            }
            const std::string cwd_q = body["cwd"].get<std::string>();
            const std::string path_q = body["path"].get<std::string>();
            const std::string text = body["text"].get<std::string>();
            const std::string expected_read_id = body["read_id"].get<std::string>();
            constexpr std::size_t kMaxEditableBytes = 5ull * 1024 * 1024;
            if (cwd_q.empty() || path_q.empty() || expected_read_id.empty()) {
                return editable_error_response(
                    req, 400, "cwd, path and read_id must not be empty");
            }
            if (text.size() > kMaxEditableBytes) {
                return editable_error_response(req, 413, "file too large");
            }

            auto validated = validate_editable_target(cwd_q, path_q);
            if (std::holds_alternative<FileError>(validated)) {
                return error_response(req, std::get<FileError>(validated));
            }
            const auto abs_file = std::get<std::filesystem::path>(validated);
            const auto file_io = long_path_for_io(abs_file);
            std::error_code ec;
            if (!std::filesystem::exists(file_io, ec) || ec ||
                std::filesystem::is_directory(file_io, ec)) {
                return editable_error_response(req, 404, "not found");
            }
            const auto current_size = std::filesystem::file_size(file_io, ec);
            if (ec) {
                return editable_error_response(req, 500, "io error", ec.message());
            }
            if (current_size > kMaxEditableBytes) {
                return editable_error_response(req, 415, "file too large");
            }
            const std::string abs_path = path_to_utf8(abs_file);
            auto guard = MtimeTracker::instance().acquire_write_guard(abs_path);
            auto current = with_text_file_tool_errors(read_text_file_buffer(abs_path, false));
            if (!current.success) {
                return editable_error_response(req, 415, "unsafe text", current.error);
            }
            const std::string current_read_id =
                read_id_for_text_buffer(abs_path, current.buffer.raw_bytes);
            if (current_read_id != expected_read_id) {
                crow::response r(409);
                r.add_header("Content-Type", "application/json");
                r.body = json{
                    {"error", "file changed"},
                    {"current_read_id", current_read_id},
                }.dump();
                return with_cors(req, std::move(r));
            }

            const std::string normalized_text = normalize_text_to_lf(text);
            auto encoded = with_text_file_tool_errors(encode_text_for_write(normalized_text, current.buffer.metadata));
            if (!encoded.success) {
                return editable_error_response(req, 415, "unsafe text", encoded.error);
            }
            if (encoded.bytes.size() > kMaxEditableBytes) {
                return editable_error_response(req, 413, "file too large");
            }
            auto written = safe_write_text_file(
                abs_path, normalized_text, current.buffer.metadata);
            if (!written.success) {
                return editable_error_response(req, 500, "write failed", written.error);
            }

            auto updated = with_text_file_tool_errors(read_text_file_buffer(abs_path, false));
            if (!updated.success) {
                return editable_error_response(
                    req, 500, "post-write read failed", updated.error);
            }
            MtimeTracker::instance().invalidate_agent_read_state(abs_path);
            if (deps.session_registry) {
                deps.session_registry->invalidate_git_snapshots_in_cwd(cwd_q);
            }

            crow::response r(editable_text_payload(updated.buffer).dump());
            r.add_header("Content-Type", "application/json");
            r.add_header("Cache-Control", "no-cache");
            return with_cors(req, std::move(r));
        });

        CROW_ROUTE(app, "/api/files/export").methods(crow::HTTPMethod::POST)
        ([this, error_response](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto respond = [this, &req](int status, const json& body) {
                crow::response r(status, body.dump());
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            };
            if (!deps.native_folder_picker_enabled || !deps.native_file_save_picker) {
                return respond(501, {{"error", "native save-file picker unavailable"}});
            }
            const auto body = json::parse(req.body, nullptr, false);
            if (!body.is_object() || !body.contains("cwd") || !body["cwd"].is_string() ||
                !body.contains("path") || !body["path"].is_string() ||
                body["cwd"].get<std::string>().empty() || body["path"].get<std::string>().empty()) {
                return respond(400, {{"error", "cwd and path parameters required"}});
            }
            const auto validated = resolve_preview_path(
                body["cwd"].get<std::string>(), body["path"].get<std::string>());
            if (std::holds_alternative<FileError>(validated)) {
                return error_response(req, std::get<FileError>(validated));
            }
            const auto source = std::get<std::filesystem::path>(validated);
            const auto source_io = long_path_for_io(source);
            std::error_code ec;
            if (!std::filesystem::is_regular_file(source_io, ec) || ec) {
                return respond(404, {{"error", "source file not found"}});
            }
            // Check readability before showing a dialog; do not retain a file handle
            // while waiting for the user's choice.
            if (!std::ifstream(source_io, std::ios::binary)) {
                return respond(500, {{"error", "failed to open file"}});
            }
            const auto picked = deps.native_file_save_picker(path_to_utf8(source.filename()));
            if (!picked.error.empty()) return respond(500, {{"error", picked.error}});
            if (!picked.path || picked.path->empty()) {
                return respond(200, {{"ok", true}, {"cancelled", true}});
            }
            const auto destination = path_from_utf8(*picked.path);
            const auto destination_io = long_path_for_io(destination);
            if (!destination.is_absolute() || destination.filename().empty() ||
                !std::filesystem::is_directory(long_path_for_io(destination.parent_path()), ec) || ec) {
                return respond(400, {{"error", "destination directory unavailable"}});
            }
            ec.clear();
            const bool same_file = std::filesystem::equivalent(source_io, destination_io, ec);
            if (!same_file) {
                ec.clear();
                std::filesystem::copy_file(source_io, destination_io,
                    std::filesystem::copy_options::overwrite_existing, ec);
                if (ec) return respond(500, {{"error", "unable to save file"}, {"detail", ec.message()}});
            }
            return respond(200, {{"ok", true}, {"cancelled", false},
                {"filename", path_to_utf8(destination.filename())}});
        });

        // Mermaid assets exist only in the renderer. Only the local picker
        // supplies a destination, never the page or the diagram source.
        CROW_ROUTE(app, "/api/files/export-mermaid").methods(crow::HTTPMethod::POST)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            const auto respond = [this, &req](int status, const json& body) {
                crow::response r(status, body.dump());
                r.add_header("Content-Type", "application/json");
                r.add_header("Cache-Control", "no-store");
                return with_cors(req, std::move(r));
            };
            if (!deps.desktop_managed || !is_trusted_local_client_address(req.remote_ip_address)) {
                return respond(403, {{"error", "desktop export unavailable"}});
            }
            if (!deps.native_folder_picker_enabled || !deps.native_file_save_picker) {
                return respond(501, {{"error", "native save-file picker unavailable"}});
            }
            const auto name = req.url_params.get("filename");
            const auto limit = name ? mermaid_export_limit(name) : 0;
            if (!limit || req.body.empty()) return respond(400, {{"error", "invalid Mermaid export"}});
            if (req.body.size() > limit) return respond(413, {{"error", "Mermaid export too large"}});

            const auto picked = deps.native_file_save_picker(name);
            if (!picked.error.empty()) return respond(500, {{"error", picked.error}});
            if (!picked.path || picked.path->empty()) {
                return respond(200, {{"ok", true}, {"cancelled", true}});
            }
            const auto destination = path_from_utf8(*picked.path);
            std::error_code ec;
            if (!destination.is_absolute() || destination.filename().empty() ||
                !std::filesystem::is_directory(long_path_for_io(destination.parent_path()), ec)) {
                return respond(400, {{"error", "destination directory unavailable"}});
            }
            const auto status = std::filesystem::symlink_status(long_path_for_io(destination), ec);
            if (status.type() != std::filesystem::file_type::not_found && !std::filesystem::is_regular_file(status)) {
                return respond(400, {{"error", "invalid destination file"}});
            }
            const auto mode = std::filesystem::exists(status)
                ? ooxml::DocumentFileMode::Replace : ooxml::DocumentFileMode::Create;
            if (ooxml::write_document_file(*picked.path, req.body, mode)) {
                return respond(500, {{"error", "unable to save Mermaid export"}});
            }
            return respond(200, {{"ok", true}, {"cancelled", false},
                {"filename", path_to_utf8(destination.filename())}, {"path", *picked.path}});
        });

        // GET /api/files/blob?cwd=<abs>&path=<rel>[&download=1]
        CROW_ROUTE(app, "/api/files/blob").methods(crow::HTTPMethod::GET)
        ([this, error_response](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            std::string cwd_q;
            std::string path_q;
            if (auto c = req.url_params.get("cwd"))  cwd_q  = c;
            if (auto p = req.url_params.get("path")) path_q = p;
            if (cwd_q.empty() || path_q.empty()) {
                crow::response r(400);
                r.body = R"({"error":"cwd and path parameters required"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            const bool download = req.url_params.get("download") &&
                std::string(req.url_params.get("download")) == "1";
            auto mime = download ? std::optional<std::string>("application/octet-stream")
                                 : preview_blob_mime(path_q);
            if (!mime.has_value()) {
                crow::response r(415);
                r.body = R"({"error":"unsupported file type"})";
                r.add_header("Content-Type", "application/json");
                return with_cors(req, std::move(r));
            }

            auto validated = resolve_preview_path(cwd_q, path_q);
            if (std::holds_alternative<FileError>(validated)) {
                return error_response(req, std::get<FileError>(validated));
            }
            auto abs_file = long_path_for_io(std::get<std::filesystem::path>(validated));

            std::error_code ec;
            if (!std::filesystem::exists(abs_file, ec) || ec) {
                return error_response(req, FileError{FileErrorKind::NotFound, 0, "file not found"});
            }
            if (std::filesystem::is_directory(abs_file, ec) || ec) {
                return error_response(req, FileError{FileErrorKind::NotFound, 0, "is a directory"});
            }
            auto sz = std::filesystem::file_size(abs_file, ec);
            if (ec) {
                return error_response(req, FileError{FileErrorKind::IoError, 0, ec.message()});
            }
            constexpr std::uint64_t kMaxBlobPreviewBytes = 20ull * 1024 * 1024;
            if (sz > kMaxBlobPreviewBytes) {
                return error_response(req, FileError{
                    FileErrorKind::TooLarge,
                    static_cast<std::uint64_t>(sz),
                    "file exceeds blob preview cap",
                });
            }

            std::ifstream in(abs_file, std::ios::binary);
            if (!in) {
                return error_response(req, FileError{FileErrorKind::IoError, 0, "failed to open file"});
            }
            if (preview_check_only(req)) return with_cors(req, preview_check_passed());
            std::string body((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
            if (!in.good() && !in.eof()) {
                return error_response(req, FileError{FileErrorKind::IoError, 0, "failed to read file"});
            }

            crow::response r(std::move(body));
            r.add_header("Content-Type", *mime);
            if (download) r.add_header("Content-Disposition", "attachment");
            r.add_header("Cache-Control", "no-cache");
            r.add_header("X-Content-Type-Options", "nosniff");
            return with_cors(req, std::move(r));
        });
    }

void WebServer::Impl::register_skills() {
        CROW_ROUTE(app, "/api/config/skill-paths").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) { return cors_preflight(req); });

        CROW_ROUTE(app, "/api/config/skill-paths").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config) return with_cors(req, crow::response(503));
            std::shared_lock<std::shared_mutex> lock(app_config_mu);
            crow::response response(skill_scan_paths_payload(*deps.app_config).dump());
            response.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(response));
        });

        CROW_ROUTE(app, "/api/config/skill-paths").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (auto rej = reject_if_migrating(req)) return std::move(*rej);
            if (!deps.app_config) return with_cors(req, crow::response(503));
            const auto body = json::parse(req.body, nullptr, false);
            std::lock_guard<std::shared_mutex> lock(app_config_mu);
            auto result = set_skill_scan_paths(body, *deps.app_config, deps.config_path);
            if (result.ok) {
                if (deps.skill_registry) {
                    const auto workspace = compatibility_workspace();
                    initialize_skill_registry(*deps.skill_registry, *deps.app_config,
                                              workspace.cwd);
                }
                if (deps.session_registry) {
                    deps.session_registry->refresh_skill_policy(*deps.app_config);
                }
            }
            crow::response response(result.http_status);
            response.body = result.body.dump();
            response.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(response));
        });

        CROW_ROUTE(app, "/api/skills/root").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });

        // GET /api/skills/root?workspace=<hash>: resolve effective skill directory
        CROW_ROUTE(app, "/api/skills/root").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);

            std::optional<acecode::desktop::WorkspaceMeta> ws;
            const char* workspace_q = req.url_params.get("workspace");
            if (workspace_q && *workspace_q) {
                ws = resolve_workspace(workspace_q);
                if (!ws.has_value()) {
                    crow::response r(404);
                    r.body = R"({"error":"workspace not found"})";
                    r.add_header("Content-Type", "application/json");
                    return with_cors(req, std::move(r));
                }
            } else {
                ws = compatibility_workspace();
            }

            std::shared_lock<std::shared_mutex> lock(app_config_mu);
            auto selected = resolve_skill_root_for_cwd(ws->cwd, deps.app_config);
            json body{
                {"path", path_to_utf8(selected.path)},
                {"source", selected.source},
                {"global_path", path_to_utf8(selected.global_path)},
                {"workspace_hash", ws->hash},
                {"cwd", ws->cwd},
            };
            crow::response r(body.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });

        // GET /api/skills?workspace=<hash>: spec 9.7 + 设置页技能 tab。
        // 全量扫描(含禁用中的 skill,带完整元数据),每条带 enabled 与
        // source("project"/"global")。workspace 缺省 = daemon 兼容 workspace。
        CROW_ROUTE(app, "/api/skills").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            json arr = json::array();
            if (deps.app_config) {
                std::optional<acecode::desktop::WorkspaceMeta> ws;
                const char* workspace_q = req.url_params.get("workspace");
                if (workspace_q && *workspace_q) {
                    ws = resolve_workspace(workspace_q);
                    if (!ws.has_value()) {
                        crow::response r(404);
                        r.body = R"({"error":"workspace not found"})";
                        r.add_header("Content-Type", "application/json");
                        return r;
                    }
                } else {
                    ws = compatibility_workspace();
                }
                // 扫描技能目录要读磁盘,技能多的时候不短,不能在配置锁里做:持共享锁
                // 期间只要有一个写配置的请求在等,后面所有读配置的请求都排在它后面。
                AppConfig config;
                {
                    std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                    config = *deps.app_config;
                }
                arr = build_skills_payload(config, ws->cwd, deps.skill_usage_store);
            }
            crow::response r(arr.dump());
            r.add_header("Content-Type", "application/json");
            return r;
        });

        // PUT /api/skills/<name>?workspace=<hash> body {enabled: bool}: 切启停。
        // workspace 参数用于"已知性"校验:daemon 全局 registry 只扫 daemon cwd
        // 的项目链,其它 workspace 的项目 skill 需要按该 workspace cwd 临时扫描
        // 才能 find 到,否则误报 404。
        CROW_ROUTE(app, "/api/skills/<string>").methods(crow::HTTPMethod::PUT)
        ([this](const crow::request& req, const std::string& raw_name) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.app_config || !deps.skill_registry) return crow::response(503);
            // 前端用 encodeURIComponent 拼路径;插件技能名带冒号(%3A),必须先解码。
            const std::string name =
                acecode::utils::percent_decode_path_segment(raw_name).value_or(raw_name);

            bool enabled;
            try {
                auto j = json::parse(req.body);
                if (!j.contains("enabled") || !j["enabled"].is_boolean()) {
                    crow::response r(400);
                    r.body = R"({"error":"enabled (boolean) required"})";
                    r.add_header("Content-Type", "application/json");
                    return r;
                }
                enabled = j["enabled"].get<bool>();
            } catch (const std::exception& e) {
                crow::response r(400);
                r.body = json{{"error", std::string("bad json: ") + e.what()}}.dump();
                r.add_header("Content-Type", "application/json");
                return r;
            }

            std::optional<acecode::desktop::WorkspaceMeta> ws;
            const char* workspace_q = req.url_params.get("workspace");
            if (workspace_q && *workspace_q) {
                ws = resolve_workspace(workspace_q);
                if (!ws.has_value()) {
                    crow::response r(404);
                    r.body = R"({"error":"workspace not found"})";
                    r.add_header("Content-Type", "application/json");
                    return r;
                }
            }

            std::lock_guard<std::shared_mutex> config_lock(app_config_mu);
            std::optional<acecode::SkillRegistry> workspace_lookup;
            if (ws.has_value() && !ws->cwd.empty()) {
                workspace_lookup.emplace();
                acecode::initialize_skill_registry(*workspace_lookup,
                                                   *deps.app_config, ws->cwd);
            }
            auto result = set_skill_enabled(name, enabled,
                                               *deps.app_config,
                                               *deps.skill_registry,
                                              deps.config_path,
                                              workspace_lookup ? &*workspace_lookup
                                                               : nullptr);
            if (result.ok && deps.session_registry) {
                deps.session_registry->refresh_skill_policy(*deps.app_config);
            }
            crow::response r(result.http_status);
            r.body = result.body.dump();
            r.add_header("Content-Type", "application/json");
            return r;
        });

        // GET /api/skills/<name>/body: 返回 SKILL.md 全文(含 frontmatter)
        CROW_ROUTE(app, "/api/skills/<string>/body").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req, const std::string& raw_name) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            if (!deps.skill_registry) return crow::response(503);
            const std::string name =
                acecode::utils::percent_decode_path_segment(raw_name).value_or(raw_name);
            auto body = get_skill_body(name, *deps.skill_registry);
            if (!body.has_value()) {
                crow::response r(404);
                r.body = R"({"error":"skill not found"})";
                r.add_header("Content-Type", "application/json");
                return r;
            }
            crow::response r(*body);
            r.add_header("Content-Type", "text/markdown; charset=utf-8");
            return r;
        });
    }

void WebServer::Impl::register_commands() {
        // GET /api/commands?workspace=<hash>: webui-slash-commands 用,只读返回
        // builtin + skill 列表。`workspace` 参数让 handler 按目标 workspace cwd
        // 实时扫描该项目下的 .agent/skills、.acecode/skills,与 daemon 全局 skills
        // 合并 — desktop 多 workspace 共享一个 daemon,daemon 启动 cwd 固定,
        // 不带 workspace 时用户切到的 workspace 项目里的 skill 会看不到。
        CROW_ROUTE(app, "/api/commands").methods(crow::HTTPMethod::GET)
        ([this](const crow::request& req) {
            if (auto rej = require_auth(req)) return std::move(*rej);
            std::optional<std::string> workspace_cwd;
            const char* workspace_q = req.url_params.get("workspace");
            if (workspace_q) {
                if (*workspace_q) {
                    if (auto m = resolve_workspace(workspace_q)) {
                        if (!m->cwd.empty()) workspace_cwd = m->cwd;
                    }
                } else {
                    // 显式 `?workspace=` 代表无工作区。必须保留 engaged empty
                    // 与完全省略 query(旧客户端兼容响应)的区别。
                    workspace_cwd = std::string{};
                }
            }
            SkillRegistry empty_registry;
            const auto& registry = deps.skill_registry ? *deps.skill_registry : empty_registry;
            // 同上:先拷配置,读技能目录放到配置锁外面。
            std::optional<AppConfig> config;
            if (deps.app_config) {
                std::shared_lock<std::shared_mutex> config_lock(app_config_mu);
                config = *deps.app_config;
            }
            const json payload =
                build_commands_payload(registry, workspace_cwd, config ? &*config : nullptr);
            crow::response r(payload.dump());
            r.add_header("Content-Type", "application/json");
            return with_cors(req, std::move(r));
        });
        CROW_ROUTE(app, "/api/commands").methods(crow::HTTPMethod::Options)
        ([this](const crow::request& req) {
            return cors_preflight(req);
        });
    }
} // namespace acecode::web
