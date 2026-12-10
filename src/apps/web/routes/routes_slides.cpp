#include "web/server_impl.hpp"

#include "session_host/slide_edit_suggestion.hpp"
#include "slides/pptx_check.hpp"
#include "slides/slides_file.hpp"
#include "slides/system_fonts.hpp"
#include "tool/mtime_tracker.hpp"
#include "utils/base64.hpp"
#include "utils/sha256.hpp"

#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <system_error>

// 幻灯片编辑器的接口(docs/slides.md、docs/daemon-api.md 的 /api/slides)。
// 编辑全部发生在网页里的引擎,这里只负责读写文件、给字体、把「让 AI 改」转给模型。

namespace acecode::web {
using nlohmann::json;

namespace {

constexpr std::uint64_t kMaxSlidesBytes = 200ull * 1024 * 1024;
constexpr std::size_t kMaxFontFaces = 64;
constexpr std::size_t kMaxEditRequestBytes = 2 * 1024 * 1024;

std::optional<std::string> read_whole_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) return std::nullopt;
    return bytes;
}

bool is_pptx(const std::filesystem::path& path) {
    auto extension = path_to_utf8(path.extension());
    for (auto& c : extension) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return extension == ".pptx";
}

// 页面每两秒问一次「文件变没变」。大小和修改时间没变就不重算内容哈希。
std::optional<std::string> file_revision(const std::filesystem::path& path) {
    struct Entry {
        std::uintmax_t size = 0;
        std::filesystem::file_time_type modified;
        std::string revision;
    };
    static std::mutex mu;
    static std::map<std::string, Entry> cache;
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) return std::nullopt;
    const auto modified = std::filesystem::last_write_time(path, ec);
    if (ec) return std::nullopt;
    const auto key = path_to_utf8(path);
    {
        std::lock_guard<std::mutex> lock(mu);
        const auto found = cache.find(key);
        if (found != cache.end() && found->second.size == size && found->second.modified == modified) {
            return found->second.revision;
        }
    }
    const auto revision = sha256_file_hex(path);
    if (revision.empty()) return std::nullopt;
    // 刚写过的文件可能在同一个时间刻度里再被写一次,两秒内的结果不缓存。
    if (std::filesystem::file_time_type::clock::now() - modified > std::chrono::seconds(2)) {
        std::lock_guard<std::mutex> lock(mu);
        if (cache.size() > 64) cache.clear();
        cache[key] = {size, modified, revision};
    }
    return revision;
}

} // namespace

void WebServer::Impl::register_slides() {
    CROW_ROUTE(app, "/api/slides/document").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/slides/revision").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/slides/fonts").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/slides/font-file").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/slides/edit-suggestion").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });

    const auto respond = [this](const crow::request& req, int status, const json& body) {
        crow::response r(status, body.dump(-1, ' ', false, json::error_handler_t::replace));
        r.add_header("Content-Type", "application/json");
        r.add_header("Cache-Control", "no-store");
        return with_cors(req, std::move(r));
    };
    // 解析出目标文件;不合格时返回要回给页面的状态码和错误名。
    struct Target {
        std::filesystem::path path;
        int status = 0;
        std::string error;
    };
    const auto locate = [](const crow::request& req) {
        Target target;
        const char* cwd = req.url_params.get("cwd");
        const char* path = req.url_params.get("path");
        if (!cwd || !path || !*cwd || !*path) return Target{{}, 400, "cwd and path parameters required"};
        const auto resolved = resolve_preview_path(cwd, path);
        if (std::holds_alternative<FileError>(resolved)) return Target{{}, 400, "invalid path"};
        target.path = std::get<std::filesystem::path>(resolved);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(target.path, ec) || ec) return Target{{}, 404, "not found"};
        if (!is_pptx(target.path)) return Target{{}, 415, "unsupported file type"};
        const auto size = std::filesystem::file_size(target.path, ec);
        if (ec) return Target{{}, 500, "io error"};
        if (size > kMaxSlidesBytes) return Target{{}, 415, "file too large"};
        return target;
    };
    // 与文本文件编辑同一条规矩:只有桌面版托管的 daemon、且文件在已登记的根里才能写。
    const auto editable = [this](const crow::request& req) {
        if (!deps.desktop_managed) return false;
        return std::holds_alternative<std::filesystem::path>(resolve_editable_path(
            req.url_params.get("cwd"), req.url_params.get("path"), allowed_file_cwds()));
    };

    CROW_ROUTE(app, "/api/slides/document").methods(crow::HTTPMethod::GET)
    ([this, respond, locate, editable](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, {{"error", target.error}});
        auto guard = MtimeTracker::instance().acquire_write_guard(path_to_utf8(target.path));
        auto bytes = read_whole_file(target.path);
        if (!bytes) return respond(req, 500, {{"error", "io error"}});
        std::string problem;
        std::string font;
        {
            const auto package = slides::PptxPackage::open(*bytes, &problem);
            if (!package) return respond(req, 415, {{"error", "unreadable presentation"}, {"detail", problem}});
            font = slides::main_east_asian_font(*package);
        }
        const auto revision = sha256_hex(*bytes);
        crow::response r(std::move(*bytes));
        r.add_header("Content-Type", "application/vnd.openxmlformats-officedocument.presentationml.presentation");
        r.add_header("Cache-Control", "no-store");
        r.add_header("X-Content-Type-Options", "nosniff");
        r.add_header("X-Slides-Revision", revision);
        r.add_header("X-Slides-Editable", editable(req) ? "1" : "0");
        r.add_header("X-Slides-East-Asian-Font", base64_encode(font)); // 字体名是中文,响应头只能放 ASCII
        r.add_header("Access-Control-Expose-Headers",
                     "X-Slides-Revision, X-Slides-Editable, X-Slides-East-Asian-Font");
        return with_cors(req, std::move(r));
    });

    CROW_ROUTE(app, "/api/slides/revision").methods(crow::HTTPMethod::GET)
    ([this, respond, locate](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, {{"error", target.error}});
        const auto revision = file_revision(target.path);
        if (!revision) return respond(req, 500, {{"error", "io error"}});
        return respond(req, 200, {{"revision", *revision}});
    });

    // PUT 正文就是整份 pptx;revision 是页面打开时(或上次保存后)拿到的版本,
    // 与磁盘上现在的不一致就回 409,绝不覆盖别处的修改。
    CROW_ROUTE(app, "/api/slides/document").methods(crow::HTTPMethod::PUT)
    ([this, respond, locate, editable](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, {{"error", target.error}});
        if (!editable(req)) return respond(req, 403, {{"error", "slides are read-only here"}});
        const char* expected = req.url_params.get("revision");
        if (!expected || !*expected) return respond(req, 400, {{"error", "revision parameter required"}});
        if (req.body.size() > kMaxSlidesBytes) return respond(req, 413, {{"error", "file too large"}});

        const std::string path = path_to_utf8(target.path);
        auto guard = MtimeTracker::instance().acquire_write_guard(path);
        const auto current = read_whole_file(target.path);
        if (!current) return respond(req, 500, {{"error", "io error"}});
        const auto current_revision = sha256_hex(*current);
        if (current_revision != expected) {
            return respond(req, 409, {{"error", "file changed"}, {"revision", current_revision}});
        }
        auto prepared = slides::prepare_for_save(req.body, *current);
        if (!prepared.problems.empty() || prepared.bytes.empty()) {
            const auto detail = prepared.problems.empty() ? prepared.error : prepared.problems.front();
            LOG_WARN("[slides] refused to save " + path + ": " + detail);
            return respond(req, 422, {{"error", "PowerPoint could not open the result"}, {"detail", detail}});
        }
        if (prepared.bytes != *current && !slides::replace_slides_file(path, prepared.bytes)) {
            return respond(req, 423, {{"error", "file is in use"}});
        }
        return respond(req, 200, {{"revision", sha256_hex(prepared.bytes)}});
    });

    // 一次要齐一份文件用到的全部字体。找不到的那几个 found 为 false,由页面换别的字体再要。
    CROW_ROUTE(app, "/api/slides/fonts").methods(crow::HTTPMethod::POST)
    ([this, respond](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto body = json::parse(req.body, nullptr, false);
        if (!body.is_object() || !body.contains("faces") || !body["faces"].is_array() ||
            body["faces"].size() > kMaxFontFaces) {
            return respond(req, 400, {{"error", "faces required"}});
        }
        json faces = json::array();
        for (const auto& item : body["faces"]) {
            slides::FontFaceRequest wanted;
            if (item.is_object()) {
                wanted.family = item.value("family", std::string{});
                wanted.bold = item.value("bold", false);
                wanted.italic = item.value("italic", false);
            }
            json entry{{"family", wanted.family}, {"bold", wanted.bold}, {"italic", wanted.italic}, {"found", false}};
            if (const auto face = slides::find_system_font(wanted)) {
                if (const auto metrics = slides::read_font_metrics(*face)) {
                    entry["found"] = true;
                    entry["installed"] = face->installed;
                    entry["full_name"] = face->full_name;
                    entry["postscript_name"] = face->postscript_name;
                    entry["metrics"] = base64_encode(*metrics);
                }
            }
            faces.push_back(std::move(entry));
        }
        return respond(req, 200, {{"faces", std::move(faces)}});
    });

    // 完整字体文件:只在浏览器按名字找不到这份字体时才要(Office 云字体)。只认索引里的字体,不接受路径。
    CROW_ROUTE(app, "/api/slides/font-file").methods(crow::HTTPMethod::GET)
    ([this, respond](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto flag = [&req](const char* name) {
            const char* value = req.url_params.get(name);
            return value && std::string_view(value) == "1";
        };
        const char* family = req.url_params.get("family");
        const auto face = slides::find_system_font({family ? family : "", flag("bold"), flag("italic")});
        auto bytes = face ? slides::read_font_file(*face) : std::nullopt;
        if (!bytes) return respond(req, 404, {{"error", "font not found"}});
        crow::response r(std::move(*bytes));
        r.add_header("Content-Type", "font/sfnt");
        r.add_header("Cache-Control", "private, max-age=86400");
        r.add_header("X-Content-Type-Options", "nosniff");
        return with_cors(req, std::move(r));
    });

    // {session_id?, slide, selected, request} → {text}:text 是模型回的修改指令,页面解析后让用户确认。
    CROW_ROUTE(app, "/api/slides/edit-suggestion").methods(crow::HTTPMethod::POST)
    ([this, respond](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (req.body.size() > kMaxEditRequestBytes) return respond(req, 413, {{"error", "slide is too large"}});
        const auto body = json::parse(req.body, nullptr, false);
        if (!body.is_object() || !body.contains("slide") || !body["slide"].is_object() ||
            !body.contains("request") || !body["request"].is_string() ||
            body["request"].get_ref<const std::string&>().empty()) {
            return respond(req, 400, {{"error", "slide and request required"}});
        }
        if (!deps.app_config) return respond(req, 503, {{"error", "configuration unavailable"}});
        std::string model;
        if (body.contains("session_id") && body["session_id"].is_string() && deps.session_registry) {
            const auto entry = deps.session_registry->acquire(body["session_id"].get<std::string>());
            if (entry && entry->model_binding) model = entry->model_binding->state_snapshot().name;
        }
        AppConfig config;
        {
            std::shared_lock<std::shared_mutex> lock(app_config_mu);
            config = *deps.app_config;
        }
        const json input{{"slide", body["slide"]},
                         {"selected", body.contains("selected") ? body["selected"] : json::array()},
                         {"request", body["request"]}};
        SlideEditSuggestion result;
        try {
            result = suggest_slide_edit(config, model, input);
        } catch (const std::exception& e) {
            LOG_WARN(std::string("[slides] edit suggestion threw: ") + e.what());
            result.error = "the model request failed";
        }
        if (!result.error.empty()) return respond(req, 502, {{"error", result.error}});
        return respond(req, 200, {{"text", result.text}});
    });
}

} // namespace acecode::web
