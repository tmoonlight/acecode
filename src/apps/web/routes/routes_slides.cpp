#include "web/server_impl.hpp"

#include "session_host/slide_edit_suggestion.hpp"
#include "slides/chart_parts.hpp"
#include "slides/deck_edit.hpp"
#include "slides/deck_merge.hpp"
#include "slides/deck_model.hpp"
#include "slides/deck_playback.hpp"
#include "slides/deck_template.hpp"
#include "slides/pptx_check.hpp"
#include "slides/system_fonts.hpp"
#include "tool/slides_document.hpp"
#include "utils/base64.hpp"
#include "utils/sha256.hpp"

#include <cstdlib>
#include <map>
#include <mutex>
#include <system_error>

// 幻灯片编辑器的接口(docs/slides.md、docs/daemon-api.md 的 /api/slides)。
// 多数编辑发生在网页里的引擎;这里读写文件、给字体、把「让 AI 改」转给模型,并做引擎做不了的修改。

namespace acecode::web {
using nlohmann::json;

namespace {

constexpr std::size_t kMaxFontFaces = 64;
constexpr std::size_t kMaxEditRequestBytes = 2 * 1024 * 1024;

std::optional<std::string> edited(const std::string& current, const json& edits, const slides::DeckEditOptions& options,
                                  slides::DeckEditResult& applied, std::string& error) {
    const auto package = slides::PptxPackage::open(current, &error);
    if (!package) return std::nullopt;
    applied = slides::apply_deck_edits(*package, edits, options);
    if (applied.ok) return package->save(&error);
    error = applied.error;
    return std::nullopt;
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
    CROW_ROUTE(app, "/api/slides/new").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/slides/edit").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/slides/merge").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/slides/chart").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/slides/paste").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/slides/playback").methods(crow::HTTPMethod::Options)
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
        if (!is_slides_path(path_to_utf8(target.path))) return Target{{}, 415, "unsupported file type"};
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

    // 没存成时回给页面的状态码。
    const auto failed = [respond](const crow::request& req, const SlidesUpdate& result) {
        switch (result.status) {
            case SlidesUpdate::Status::Saved:
            case SlidesUpdate::Status::Conflict:
                return respond(req, 409, {{"error", "file changed"}, {"revision", result.revision}});
            case SlidesUpdate::Status::Declined:
                return respond(req, 422, {{"error", "cannot be done"}, {"detail", result.detail}});
            case SlidesUpdate::Status::Rejected:
                return respond(req, 422, {{"error", "PowerPoint could not open the result"}, {"detail", result.detail}});
            case SlidesUpdate::Status::Busy:
                return respond(req, 423, {{"error", "file is in use"}});
            case SlidesUpdate::Status::IoError:
                break;
        }
        return respond(req, 500, {{"error", "io error"}});
    };

    CROW_ROUTE(app, "/api/slides/document").methods(crow::HTTPMethod::GET)
    ([this, respond, locate, editable](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, {{"error", target.error}});
        auto bytes = read_document_file(path_to_utf8(target.path));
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
    ([this, respond, failed, locate, editable](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, {{"error", target.error}});
        if (!editable(req)) return respond(req, 403, {{"error", "slides are read-only here"}});
        const char* expected = req.url_params.get("revision");
        if (!expected || !*expected) return respond(req, 400, {{"error", "revision parameter required"}});
        if (req.body.size() > kMaxSlidesBytes) return respond(req, 413, {{"error", "file too large"}});

        SlidesUpdateRequest update;
        update.path = path_to_utf8(target.path);
        update.expected_revision = expected;
        update.change = [&req](const std::string&, std::string&) { return std::optional<std::string>(req.body); };
        update.tag_languages = true;
        const auto result = update_slides_file(update);
        if (result.status == SlidesUpdate::Status::Saved) return respond(req, 200, {{"revision", result.revision}});
        return failed(req, result);
    });

    // {cwd, name, theme?}:在 cwd 里新建一份空白的,重名时依次加 (2)、(3)。
    CROW_ROUTE(app, "/api/slides/new").methods(crow::HTTPMethod::POST)
    ([this, respond](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!deps.desktop_managed) return respond(req, 403, {{"error", "slides are read-only here"}});
        const auto body = json::parse(req.body, nullptr, false);
        if (!body.is_object()) return respond(req, 400, {{"error", "body must be an object"}});
        const auto cwd = body.value("cwd", std::string{});
        const auto name = body.value("name", std::string{});
        const auto* theme = slides::find_deck_theme(body.value("theme", std::string("plain")));
        if (cwd.empty() || !theme || name.empty() || name.size() > 120 || name.find_first_of("/\\:*?\"<>|") != std::string::npos) {
            return respond(req, 400, {{"error", "cwd, name and a known theme are required"}});
        }
        const auto bytes = slides::new_deck(*theme);
        for (int number = 1; number <= 200; ++number) {
            const auto file = name + (number == 1 ? std::string{} : " (" + std::to_string(number) + ")") + ".pptx";
            const auto target = resolve_editable_path(cwd.c_str(), file.c_str(), allowed_file_cwds());
            if (!std::holds_alternative<std::filesystem::path>(target)) return respond(req, 403, {{"error", "this folder is not writable here"}});
            const auto path = path_to_utf8(std::get<std::filesystem::path>(target));
            const auto created = create_document_file(path, bytes);
            if (created.status == SlidesUpdate::Status::Conflict) continue;
            if (!created.written) break;
            return respond(req, 200, {{"path", file}, {"revision", created.revision}});
        }
        return respond(req, 500, {{"error", "the file could not be created"}});
    });

    // {cwd, path, revision, edits}:执行与对话工具相同的指令并存盘。页面里的引擎做不了的修改走这里,
    // 存完页面重新读。图片用 data: 地址直接带过来。
    CROW_ROUTE(app, "/api/slides/edit").methods(crow::HTTPMethod::POST)
    ([this, respond, failed](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (req.body.size() > kMaxSlidesBytes) return respond(req, 413, {{"error", "request is too large"}});
        const auto body = json::parse(req.body, nullptr, false);
        if (!body.is_object() || !body.contains("edits")) return respond(req, 400, {{"error", "edits required"}});
        const auto cwd = body.value("cwd", std::string{});
        const auto file = body.value("path", std::string{});
        const auto revision = body.value("revision", std::string{});
        if (cwd.empty() || file.empty() || revision.empty()) return respond(req, 400, {{"error", "cwd, path and revision required"}});
        const auto target = resolve_editable_path(cwd.c_str(), file.c_str(), allowed_file_cwds());
        if (!deps.desktop_managed || !std::holds_alternative<std::filesystem::path>(target)) {
            return respond(req, 403, {{"error", "slides are read-only here"}});
        }
        slides::DeckEditOptions options;
        options.read_image = [](const std::string& source, std::string& error) -> std::optional<std::string> {
            const auto comma = source.find(";base64,");
            if (source.rfind("data:image/", 0) == 0 && comma != std::string::npos) return base64_decode(source.substr(comma + 8));
            error = "the picture must be a data: address";
            return std::nullopt;
        };
        slides::DeckEditResult applied;
        SlidesUpdateRequest update;
        update.path = path_to_utf8(std::get<std::filesystem::path>(target));
        update.expected_revision = revision;
        update.change = [&body, &applied, &options](const std::string& current, std::string& error) {
            return edited(current, body["edits"], options, applied, error);
        };
        const auto result = update_slides_file(update);
        if (result.status == SlidesUpdate::Status::Saved) return respond(req, 200, {{"revision", result.revision}, {"shapes", applied.created}});
        return failed(req, result);
    });

    // 粘贴形状。正文是复制那一刻的整份 pptx(同一份、已经剪掉的、另一份都行);from 和 shapes 指其中哪一页的哪些对象,
    // to 是贴到本份的第几页,at 是错开多少像素。
    CROW_ROUTE(app, "/api/slides/paste").methods(crow::HTTPMethod::POST)
    ([this, respond, failed, locate, editable](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, {{"error", target.error}});
        if (!editable(req)) return respond(req, 403, {{"error", "slides are read-only here"}});
        if (req.body.size() > kMaxSlidesBytes) return respond(req, 413, {{"error", "file too large"}});
        const auto number = [&req](const char* name) {
            const char* text = req.url_params.get(name);
            return text ? static_cast<int>(std::strtol(text, nullptr, 10)) : 0;
        };
        const char* revision = req.url_params.get("revision");
        const char* list = req.url_params.get("shapes");
        if (!revision || !*revision || !list) return respond(req, 400, {{"error", "revision and shapes parameters required"}});
        json shapes = json::array();
        for (const char* at = list; *at;) {
            char* end = nullptr;
            shapes.push_back(static_cast<int>(std::strtol(at, &end, 10)));
            at = end == at || !*end ? "" : end + 1;
        }
        std::string problem;
        const auto origin = slides::PptxPackage::open(req.body, &problem);
        if (!origin) return respond(req, 422, {{"error", "cannot be done"}, {"detail", problem}});
        slides::DeckEditOptions options;
        options.copied_from = origin.get();
        const auto edits = json::array({json{{"action", "copy_shape"}, {"slide", number("from")}, {"shapes", shapes}, {"to", number("to")},
                                             {"dx", number("at")}, {"dy", number("at")}}});
        slides::DeckEditResult applied;
        SlidesUpdateRequest update;
        update.path = path_to_utf8(target.path);
        update.expected_revision = revision;
        update.change = [&edits, &applied, &options](const std::string& current, std::string& error) {
            return edited(current, edits, options, applied, error);
        };
        update.tag_languages = true; // 复制来的对象可能是引擎写的
        const auto result = update_slides_file(update);
        if (result.status == SlidesUpdate::Status::Saved) return respond(req, 200, {{"revision", result.revision}, {"shapes", applied.created}});
        return failed(req, result);
    });

    // 页面有没存的修改,文件又在别处变了:正文是「分开之前的内容」紧接着「页面现在的内容」,base 是前一段的长度。
    // 改的不是同一处就合并存盘;合不了回 409,由用户选。
    CROW_ROUTE(app, "/api/slides/merge").methods(crow::HTTPMethod::POST)
    ([this, respond, failed, locate, editable](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, {{"error", target.error}});
        if (!editable(req)) return respond(req, 403, {{"error", "slides are read-only here"}});
        const char* text = req.url_params.get("base");
        const auto size = text ? std::strtoull(text, nullptr, 10) : 0;
        if (!size || size >= req.body.size() || req.body.size() > 2 * kMaxSlidesBytes) return respond(req, 400, {{"error", "base length required"}});
        SlidesUpdateRequest update;
        update.path = path_to_utf8(target.path);
        update.change = [&req, size](const std::string& current, std::string& error) {
            auto merged = slides::merge_decks(req.body.substr(0, size), req.body.substr(size), current);
            if (!merged) error = "both sides changed the same thing";
            return merged;
        };
        update.tag_languages = true;
        const auto result = update_slides_file(update);
        if (result.status == SlidesUpdate::Status::Saved) return respond(req, 200, {{"revision", result.revision}});
        if (result.status == SlidesUpdate::Status::Declined) return respond(req, 409, {{"error", "file changed"}, {"revision", result.revision}});
        return failed(req, result);
    });

    // 图表现在的数据,给「编辑数据」用:{categories, series:[{name, values}]}。
    CROW_ROUTE(app, "/api/slides/chart").methods(crow::HTTPMethod::GET)
    ([this, respond, locate](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, {{"error", target.error}});
        const char* part = req.url_params.get("part");
        const auto bytes = read_document_file(path_to_utf8(target.path));
        const auto package = bytes ? slides::PptxPackage::open(*bytes) : nullptr;
        const auto raw = package && part ? package->read(part) : std::nullopt;
        std::string error;
        const auto data = raw ? slides::read_chart_data(*raw, error) : std::nullopt;
        if (!data) return respond(req, 404, {{"error", error.empty() ? "chart not found" : error}});
        json series = json::array();
        for (const auto& item : data->series) {
            json values = json::array();
            for (const auto& value : item.values) values.push_back(value ? json(*value) : json());
            series.push_back({{"name", item.name}, {"values", std::move(values)}});
        }
        return respond(req, 200, {{"categories", data->categories}, {"series", std::move(series)}});
    });

    // 各版式里占位符的位置(EMU),编辑器画版式示意图用:{layouts:[{part, name, boxes:[{type, x, y, width, height}]}]}。
    CROW_ROUTE(app, "/api/slides/layouts").methods(crow::HTTPMethod::GET)
    ([this, respond, locate](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, {{"error", target.error}});
        const auto bytes = read_document_file(path_to_utf8(target.path));
        const auto package = bytes ? slides::PptxPackage::open(*bytes) : nullptr;
        if (!package) return respond(req, 404, {{"error", "presentation not found"}});
        json list = json::array();
        for (const auto& layout : slides::layout_previews(*package)) {
            json boxes = json::array();
            for (const auto& box : layout.boxes) {
                boxes.push_back({{"type", box.type}, {"x", box.rect.x}, {"y", box.rect.y}, {"width", box.rect.w}, {"height", box.rect.h}});
            }
            list.push_back({{"part", layout.part}, {"name", layout.name}, {"boxes", std::move(boxes)}});
        }
        return respond(req, 200, {{"layouts", std::move(list)}});
    });

    // 放映要用的切换和动画。编辑器先存好再要,页数和顺序与页面里的一致。
    CROW_ROUTE(app, "/api/slides/playback").methods(crow::HTTPMethod::GET)
    ([this, respond, locate](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto target = locate(req);
        if (target.status) return respond(req, target.status, {{"error", target.error}});
        const auto bytes = read_document_file(path_to_utf8(target.path));
        const auto package = bytes ? slides::PptxPackage::open(*bytes) : nullptr;
        if (!package) return respond(req, 415, {{"error", "unreadable presentation"}});
        return respond(req, 200, {{"revision", sha256_hex(*bytes)}, {"slides", slides::deck_playback(*package)}});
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
