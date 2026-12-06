#include "web/server_impl.hpp"

namespace acecode::web {
using nlohmann::json;

// GET /api/weather: the current outside weather for the home composer, from the
// daemon's IP location (see weather/weather_client.hpp). 503 when it cannot be
// found out (no network, an intranet, both lookups failing); the page then
// shows no weather. The lookup can take a few seconds the first time; repeated
// requests are answered from the shared cache.
void WebServer::Impl::register_weather() {
    CROW_ROUTE(app, "/api/weather").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/weather").methods(crow::HTTPMethod::GET)
    ([this](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        crow::response response;
        response.add_header("Content-Type", "application/json");
        response.add_header("Cache-Control", "no-store");
        const auto reading = weather_service.current();
        if (!reading) {
            response.code = 503;
            response.body = json{{"error", "WEATHER_UNAVAILABLE"}}.dump();
            return with_cors(req, std::move(response));
        }
        json body{{"weather_code", reading->weather_code}, {"is_day", reading->is_day},
            {"observed_at", reading->observed_at}};
        body["temperature"] = reading->temperature ? json(*reading->temperature) : json(nullptr);
        response.code = 200;
        response.body = body.dump();
        return with_cors(req, std::move(response));
    });
}

} // namespace acecode::web
