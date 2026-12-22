#include "web/server_impl.hpp"

#include "documents/document_check.hpp"
#include "documents/office_edits.hpp"
#include "documents/sheet_comments.hpp"
#include "documents/sheet_view.hpp"
#include "documents/word_comments.hpp"
#include "documents/word_model.hpp"
#include "documents/word_read.hpp"
#include "platform/user_name.hpp"
#include "tool/office_document.hpp"
#include "utils/sha256.hpp"
#include "web/document_history.hpp"
#include "web/document_revision.hpp"

#include <algorithm>
#include <chrono>
#include <optional>
#include <system_error>
#include <thread>

// Word 和 Excel 预览的接口(docs/documents.md、docs/daemon-api.md 的 /api/documents)。

namespace acecode::web {
using nlohmann::json;
using documents::DocumentKind;

namespace {

// 与 /api/files/blob 相同:再大的文件浏览器里也画不动。
constexpr std::uint64_t kMaxPreviewBytes = 20ull * 1024 * 1024;

bool only_comments(const json& edits) {
    return edits.is_array() && std::all_of(edits.begin(), edits.end(), [](const json& edit) {
        const auto action = edit.is_object() ? edit.value("action", json{}) : json{};
        const auto name = action.is_string() ? action.get<std::string>() : std::string{};
        return name == "set_note" || (name.size() > 8 && name.compare(name.size() - 8, 8, "_comment") == 0);
    });
}

// 存盘是整份替换,换上去的那一瞬间读不到,稍等再试。
template <typename Attempt>
auto settled(const Attempt& attempt) {
    auto done = attempt();
    for (int left = 4; !done && left > 0; --left) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        done = attempt();
    }
    return done;
}

std::optional<std::string> read_settled(const std::string& path) {
    return settled([&path] { return read_document_file(path); });
}

} // namespace

void WebServer::Impl::register_documents() {
    CROW_ROUTE(app, "/api/documents/document").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/documents/revision").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/documents/outline").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/documents/workbook").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/documents/comments").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/documents/edit").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/documents/undo").methods(crow::HTTPMethod::Options)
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
        const auto exists = [&target, &ec] { return std::filesystem::is_regular_file(target.path, ec) && !ec; };
        if (!settled(exists)) return refused(404, {{"error", "not found"}});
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
        auto bytes = read_settled(path_to_utf8(target.path));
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
        auto bytes = read_settled(path_to_utf8(target.path));
        if (!bytes) return respond(req, 500, {{"error", "io error"}});
        const auto revision = sha256_hex(*bytes);
        std::string problem;
        const auto package = documents::open_word(std::move(*bytes), &problem);
        const auto document = package ? documents::load_word(*package, &problem) : std::nullopt;
        if (!document) return respond(req, 422, {{"error", "unreadable document"}, {"detail", problem}});
        auto body = documents::word_outline(*document);
        body["revision"] = revision;
        if (!documents::word_settings(*package, *document).protection.empty()) body["restricted"] = true;
        return respond(req, 200, body);
    });

    // 表格预览的内容:单元格的值、公式、格式和行列大小(sheet_view.hpp)。读不了的工作簿 422,页面改读原文件。
    CROW_ROUTE(app, "/api/documents/workbook").methods(crow::HTTPMethod::GET)
    ([this, respond, locate, editable](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, target.body);
        if (target.kind != DocumentKind::Sheet) return respond(req, 415, {{"error", "unsupported file type"}});
        auto bytes = read_settled(path_to_utf8(target.path));
        if (!bytes) return respond(req, 500, {{"error", "io error"}});
        const auto revision = sha256_hex(*bytes);
        std::string problem;
        const auto package = documents::open_workbook(std::move(*bytes), &problem);
        const auto workbook = package ? documents::Workbook::load(*package, &problem) : nullptr;
        if (!workbook) return respond(req, 422, {{"error", "unreadable document"}, {"detail", problem}});
        auto body = documents::workbook_view(*package, *workbook);
        body["revision"] = revision;
        body["editable"] = editable(req);
        return respond(req, 200, body);
    });

    const auto history = std::make_shared<DocumentHistory>();

    // 文件自带的批注,以及现在能不能撤销、重做。
    CROW_ROUTE(app, "/api/documents/comments").methods(crow::HTTPMethod::GET)
    ([this, respond, locate, history](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, target.body);
        const auto path = path_to_utf8(target.path);
        auto bytes = read_settled(path);
        if (!bytes) return respond(req, 500, {{"error", "io error"}});
        const auto revision = sha256_hex(*bytes);
        std::string problem;
        json comments = json::array();
        if (target.kind == DocumentKind::Word) {
            const auto package = documents::open_word(std::move(*bytes), &problem);
            const auto document = package ? documents::load_word(*package, &problem) : std::nullopt;
            if (!document) return respond(req, 422, {{"error", "unreadable document"}, {"detail", problem}});
            comments = documents::comments_json(documents::word_comments(*package, *document));
        } else {
            const auto package = documents::open_workbook(std::move(*bytes), &problem);
            const auto workbook = package ? documents::Workbook::load(*package, &problem) : nullptr;
            if (!workbook) return respond(req, 422, {{"error", "unreadable document"}, {"detail", problem}});
            comments = documents::comments_json(documents::sheet_comments(*package, *workbook));
        }
        const auto steps = history->available(path);
        return respond(req, 200, {{"revision", revision}, {"comments", std::move(comments)}, {"undo", steps.undo}, {"redo", steps.redo}});
    });

    // 请求体里的文件;不能改时返回 nullopt。
    struct Writable {
        std::string path;
        DocumentKind kind = DocumentKind::None;
    };
    const auto writable = [this](const json& body) -> std::optional<Writable> {
        const auto text = [&body](const char* name) {
            const auto value = body.value(name, json{});
            return value.is_string() ? value.get<std::string>() : std::string{};
        };
        const auto cwd = text("cwd");
        const auto file = text("path");
        if (!deps.desktop_managed || cwd.empty() || file.empty()) return std::nullopt;
        const auto resolved = resolve_editable_path(cwd.c_str(), file.c_str(), allowed_file_cwds());
        if (!std::holds_alternative<std::filesystem::path>(resolved)) return std::nullopt;
        Writable out{path_to_utf8(std::get<std::filesystem::path>(resolved)), DocumentKind::None};
        out.kind = documents::document_kind(lowercase_extension(out.path));
        return out.kind == DocumentKind::None ? std::nullopt : std::optional(out);
    };
    // 存盘,并记下前后内容。
    struct Saved {
        DocumentUpdate update;
        std::string before;
        std::string after;
    };
    const auto save = [](const Writable& target, const std::string& revision,
                         const std::function<std::optional<std::string>(const std::string&, std::string&)>& change) {
        Saved out;
        DocumentUpdateRequest request;
        request.path = target.path;
        request.expected_revision = revision;
        request.change = change;
        request.prepare = [&out](std::string next, const std::string& current) {
            auto checked = documents::check_for_save(std::move(next), current);
            out.before = current;
            out.after = checked.bytes;
            return PreparedDocument{std::move(checked.bytes), std::move(checked.problems), std::move(checked.error)};
        };
        out.update = update_document_file(request);
        return out;
    };
    const auto answer = [respond, history](const crow::request& req, const Writable& target, const Saved& saved, bool comments_only) {
        const auto& update = saved.update;
        const auto steps = history->available(target.path);
        switch (update.status) {
        case DocumentUpdate::Status::Saved: {
            json body{{"revision", update.revision}, {"base", saved.before.empty() ? update.revision : sha256_hex(saved.before)},
                      {"comments_only", comments_only}, {"undo", steps.undo}, {"redo", steps.redo}};
            if (target.kind == DocumentKind::Sheet && !comments_only && !saved.before.empty()) {
                if (auto changes = documents::workbook_changes(saved.before, saved.after)) body["changes"] = std::move(*changes);
            }
            return respond(req, 200, body);
        }
        case DocumentUpdate::Status::Conflict: return respond(req, 409, {{"error", "file changed"}, {"revision", update.revision}});
        case DocumentUpdate::Status::Declined: return respond(req, 422, {{"error", "cannot be done"}, {"detail", update.detail}});
        case DocumentUpdate::Status::Rejected: return respond(req, 422, {{"error", "Office could not open the result"}, {"detail", update.detail}});
        case DocumentUpdate::Status::Busy: return respond(req, 423, {{"error", "file is in use"}});
        case DocumentUpdate::Status::IoError: break;
        }
        return respond(req, 500, {{"error", "io error"}});
    };

    // {cwd, path, revision, edits}:执行与对话工具相同的指令并存盘。批注署用户自己的名字。
    CROW_ROUTE(app, "/api/documents/edit").methods(crow::HTTPMethod::POST)
    ([this, respond, writable, save, answer, history](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (req.body.size() > kMaxPreviewBytes) return respond(req, 413, {{"error", "request is too large"}});
        const auto body = json::parse(req.body, nullptr, false);
        const auto revision = body.is_object() ? body.value("revision", json{}) : json{};
        if (!revision.is_string() || revision.get<std::string>().empty() || !body.contains("edits")) {
            return respond(req, 400, {{"error", "cwd, path, revision and edits required"}});
        }
        const auto target = writable(body);
        if (!target) return respond(req, 403, {{"error", "document is read-only here"}});
        const auto& edits = body["edits"];
        auto saved = save(*target, revision.get<std::string>(), [&](const std::string& current, std::string& error) {
            documents::DocumentEditResult applied;
            auto next = documents::apply_document_edits(target->kind, current, edits, {system_user_name()}, applied, error);
            if (!next && !applied.error.empty()) error = applied.error;
            return next;
        });
        const bool comments_only = only_comments(edits);
        if (saved.update.written) history->record(target->path, saved.before, saved.after, comments_only);
        return answer(req, *target, saved, comments_only);
    });

    // {cwd, path, redo?}:退回(或重做)用户自己的上一次修改。之后又被别处改过时只退自己改的那几处。
    CROW_ROUTE(app, "/api/documents/undo").methods(crow::HTTPMethod::POST)
    ([this, respond, writable, save, answer, history](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto body = json::parse(req.body, nullptr, false);
        if (!body.is_object()) return respond(req, 400, {{"error", "cwd and path required"}});
        const auto target = writable(body);
        if (!target) return respond(req, 403, {{"error", "document is read-only here"}});
        const bool redo = body.value("redo", json{}) == json(true);
        const auto step = history->next(target->path, redo);
        if (!step) return respond(req, 409, {{"error", "nothing to undo"}});
        const auto saved = save(*target, {}, [&](const std::string& current, std::string& error) {
            return documents::revert_document_edits(target->kind, redo ? *step->after : *step->before, redo ? *step->before : *step->after, current, error);
        });
        if (saved.update.status == DocumentUpdate::Status::Saved) history->moved(target->path, step->id, redo);
        if (saved.update.status == DocumentUpdate::Status::Declined) return respond(req, 409, {{"error", "changed since"}, {"detail", saved.update.detail}});
        return answer(req, *target, saved, step->comments_only);
    });
}

} // namespace acecode::web
