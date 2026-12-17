// 设置 > 外观 > 首页的背景 / 图标图片(home_appearance_store.hpp)。
//
//   GET    /api/config/home-appearance          两张图的版本,没有的是 null
//   GET    /api/config/home-appearance/<kind>   图片本体(kind = background | icon)
//   PUT    /api/config/home-appearance/<kind>   请求体是图片原始字节,换成这张
//   DELETE /api/config/home-appearance/<kind>   删掉,回到跟随主题
//
// 标题文字走外观偏好(/api/config/ui-preferences 的 home_title_*),不在这里。
#include "web/server_impl.hpp"
#include "web/home_appearance_store.hpp"

namespace acecode::web {

using nlohmann::json;

void WebServer::Impl::register_home_appearance() {
    const auto config_dir = deps.config_path.empty()
        ? path_from_utf8(get_acecode_dir()) : path_from_utf8(deps.config_path).parent_path();
    home_appearance_store = std::make_unique<HomeAppearanceStore>(config_dir / "home-appearance");

    CROW_ROUTE(app, "/api/config/home-appearance").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/config/home-appearance/<string>").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });

    const auto respond = [this](const crow::request& req, int status, const json& body) {
        crow::response response(status, body.dump());
        response.add_header("Content-Type", "application/json");
        response.add_header("Cache-Control", "no-store");
        return with_cors(req, std::move(response));
    };

    CROW_ROUTE(app, "/api/config/home-appearance").methods(crow::HTTPMethod::GET)
    ([this, respond](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        return respond(req, 200, home_appearance_store->state());
    });

    CROW_ROUTE(app, "/api/config/home-appearance/<string>").methods(crow::HTTPMethod::GET)
    ([this, respond](const crow::request& req, const std::string& kind) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (!HomeAppearanceStore::known_kind(kind)) {
            return respond(req, 404, {{"error", "UNKNOWN_KIND"}});
        }
        auto image = home_appearance_store->read(kind);
        if (!image) return respond(req, 404, {{"error", "NOT_FOUND"}});
        crow::response response(200);
        response.body = std::move(image->bytes);
        response.add_header("Content-Type", image->mime);
        // 前端按版本号缓存解码后的图,换图时版本号会变。
        response.add_header("Cache-Control", "private, no-store");
        response.add_header("X-Content-Type-Options", "nosniff");
        return with_cors(req, std::move(response));
    });

    CROW_ROUTE(app, "/api/config/home-appearance/<string>").methods(crow::HTTPMethod::PUT)
    ([this, respond](const crow::request& req, const std::string& kind) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (auto rejected = reject_if_migrating(req)) return std::move(*rejected);
        switch (home_appearance_store->save(kind, req.body)) {
            case HomeAppearanceSaveError::None:
                return respond(req, 200, home_appearance_store->state());
            case HomeAppearanceSaveError::UnknownKind:
                return respond(req, 404, {{"error", "UNKNOWN_KIND"}});
            case HomeAppearanceSaveError::TooLarge:
                return respond(req, 413, {{"error", "IMAGE_TOO_LARGE"},
                                          {"max_bytes", HomeAppearanceStore::max_bytes(kind)}});
            case HomeAppearanceSaveError::UnsupportedFormat:
                return respond(req, 415, {{"error", "UNSUPPORTED_IMAGE"}});
            case HomeAppearanceSaveError::WriteFailed:
                break;
        }
        return respond(req, 500, {{"error", "SAVE_FAILED"}});
    });

    CROW_ROUTE(app, "/api/config/home-appearance/<string>").methods(crow::HTTPMethod::DELETE)
    ([this, respond](const crow::request& req, const std::string& kind) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        if (auto rejected = reject_if_migrating(req)) return std::move(*rejected);
        if (!HomeAppearanceStore::known_kind(kind)) {
            return respond(req, 404, {{"error", "UNKNOWN_KIND"}});
        }
        if (!home_appearance_store->remove(kind)) {
            return respond(req, 500, {{"error", "REMOVE_FAILED"}});
        }
        return respond(req, 200, home_appearance_store->state());
    });
}

} // namespace acecode::web
