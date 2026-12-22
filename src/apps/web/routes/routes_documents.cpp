#include "web/server_impl.hpp"

#include "documents/office_edits.hpp"
#include "documents/word_model.hpp"
#include "documents/word_read.hpp"
#include "tool/office_document.hpp"
#include "utils/sha256.hpp"
#include "web/document_revision.hpp"

#include <system_error>

// Word 和 Excel 预览的接口(docs/documents.md、docs/daemon-api.md 的 /api/documents)。

namespace acecode::web {
using nlohmann::json;
using documents::DocumentKind;

namespace {

// 与 /api/files/blob 相同:再大的文件浏览器里也画不动。
constexpr std::uint64_t kMaxPreviewBytes = 20ull * 1024 * 1024;

} // namespace

void WebServer::Impl::register_documents() {
    CROW_ROUTE(app, "/api/documents/document").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/documents/revision").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/documents/outline").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });

    const auto respond = [this](const crow::request& req, int status, const json& body) {
        crow::response r(status, body.dump(-1, ' ', false, json::error_handler_t::replace));
        r.add_header("Content-Type", "application/json");
        r.add_header("Cache-Control", "no-store");
        return with_cors(req, std::move(r));
    };
    // 解析出目标文件;不合格时 status 非 0,body 是要回给页面的内容。
    struct Target {
        std::filesystem::path path;
        DocumentKind kind = DocumentKind::None;
        int status = 0;
        json body;
    };
    const auto locate = [](const crow::request& req) {
        const auto refused = [](int status, json body) { return Target{{}, DocumentKind::None, status, std::move(body)}; };
        const char* cwd = req.url_params.get("cwd");
        const char* path = req.url_params.get("path");
        if (!cwd || !path || !*cwd || !*path) return refused(400, {{"error", "cwd and path parameters required"}});
        const auto resolved = resolve_preview_path(cwd, path);
        if (std::holds_alternative<FileError>(resolved)) return refused(400, {{"error", "invalid path"}});
        Target target;
        target.path = std::get<std::filesystem::path>(resolved);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(target.path, ec) || ec) return refused(404, {{"error", "not found"}});
        target.kind = documents::document_kind(lowercase_extension(path_to_utf8(target.path)));
        if (target.kind == DocumentKind::None) return refused(415, {{"error", "unsupported file type"}});
        const auto size = std::filesystem::file_size(target.path, ec);
        if (ec) return refused(500, {{"error", "io error"}});
        if (size > kMaxPreviewBytes) return refused(413, {{"error", "file too large"}, {"size", size}});
        return target;
    };
    // 与文本文件编辑同一条规矩:只有桌面版托管的 daemon、且文件在已登记的根里才能写。
    const auto editable = [this](const crow::request& req) {
        if (!deps.desktop_managed) return false;
        return std::holds_alternative<std::filesystem::path>(resolve_editable_path(
            req.url_params.get("cwd"), req.url_params.get("path"), allowed_file_cwds()));
    };

    // 画预览用的内容。Word 给的是每段开头带编号书签的副本,书签名的前缀在响应头里;读不出结构的文件照原样给,
    // 预览照常能看,只是没有编号。Excel 就是文件本身。
    CROW_ROUTE(app, "/api/documents/document").methods(crow::HTTPMethod::GET)
    ([this, respond, locate, editable](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, target.body);
        auto bytes = read_document_file(path_to_utf8(target.path));
        if (!bytes) return respond(req, 500, {{"error", "io error"}});
        const auto revision = sha256_hex(*bytes);
        std::string prefix;
        if (target.kind == DocumentKind::Word) {
            std::string problem;
            const auto package = documents::open_word(*bytes, &problem);
            if (!package && problem == "encrypted or legacy file") {
                return respond(req, 415, {{"error", "unreadable document"}, {"detail", problem}});
            }
            const auto document = package ? documents::load_word(*package, &problem) : std::nullopt;
            if (auto copy = document ? documents::word_preview_copy(*package, *document) : std::nullopt) {
                bytes = std::move(copy->bytes);
                prefix = std::move(copy->prefix);
            }
        }
        crow::response r(std::move(*bytes));
        r.add_header("Content-Type", target.kind == DocumentKind::Word
                                         ? "application/vnd.openxmlformats-officedocument.wordprocessingml.document"
                                         : "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet");
        r.add_header("Cache-Control", "no-store");
        r.add_header("X-Content-Type-Options", "nosniff");
        r.add_header("X-Document-Revision", revision);
        r.add_header("X-Document-Editable", editable(req) ? "1" : "0");
        r.add_header("X-Document-Paragraph-Prefix", prefix);
        r.add_header("Access-Control-Expose-Headers",
                     "X-Document-Revision, X-Document-Editable, X-Document-Paragraph-Prefix");
        return with_cors(req, std::move(r));
    });

    CROW_ROUTE(app, "/api/documents/revision").methods(crow::HTTPMethod::GET)
    ([this, respond, locate](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, target.body);
        const auto revision = document_revision(target.path);
        if (!revision) return respond(req, 500, {{"error", "io error"}});
        return respond(req, 200, {{"revision", *revision}});
    });

    // Word 每一段的编号、原文和不能改的原因,页面用来核对画出来的段落。
    CROW_ROUTE(app, "/api/documents/outline").methods(crow::HTTPMethod::GET)
    ([this, respond, locate](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, target.body);
        if (target.kind != DocumentKind::Word) return respond(req, 415, {{"error", "unsupported file type"}});
        auto bytes = read_document_file(path_to_utf8(target.path));
        if (!bytes) return respond(req, 500, {{"error", "io error"}});
        const auto revision = sha256_hex(*bytes);
        std::string problem;
        const auto package = documents::open_word(std::move(*bytes), &problem);
        const auto document = package ? documents::load_word(*package, &problem) : std::nullopt;
        if (!document) return respond(req, 422, {{"error", "unreadable document"}, {"detail", problem}});
        auto body = documents::word_outline(*document);
        body["revision"] = revision;
        return respond(req, 200, body);
    });
}

} // namespace acecode::web
