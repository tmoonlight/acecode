#include "weather_client.hpp"

#include "network/interface_addresses.hpp"
#include "network/proxy_auth.hpp"
#include "network/proxy_resolver.hpp"
#include "utils/logger.hpp"
#include "utils/state_file.hpp"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace acecode::weather {

namespace {

using nlohmann::json;

constexpr int kTimeoutMs = 5000;

long long system_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

HttpResult cpr_get(const std::string& url, int timeout_ms) {
    cpr::Session session;
    session.SetUrl(cpr::Url{url});
    session.SetHeader(cpr::Header{{"User-Agent", "ACECode-Weather/1.0"}, {"Accept", "application/json"}});
    session.SetTimeout(cpr::Timeout{timeout_ms});
    network::apply_proxy_options(session, network::proxy_options_for(url));
    cpr::Response response = session.Get();
    return HttpResult{response.status_code, std::move(response.text), response.error.message};
}

std::optional<json> parse_object(const std::string& body) {
    auto value = json::parse(body, nullptr, false);
    if (value.is_discarded() || !value.is_object()) return std::nullopt;
    return value;
}

// geojs sends coordinates as strings, ipwho.is as numbers.
std::optional<double> coordinate(const json& value) {
    if (value.is_number()) return value.get<double>();
    if (!value.is_string()) return std::nullopt;
    const std::string text = value.get<std::string>();
    if (text.empty()) return std::nullopt;
    char* end = nullptr;
    const double parsed = std::strtod(text.c_str(), &end);
    if (end != text.c_str() + text.size()) return std::nullopt;
    return parsed;
}

std::string text_field(const json& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

std::optional<Location> location_from(const json& object, const char* lat_key, const char* lon_key) {
    const auto lat = object.find(lat_key);
    const auto lon = object.find(lon_key);
    if (lat == object.end() || lon == object.end()) return std::nullopt;
    const auto latitude = coordinate(*lat);
    const auto longitude = coordinate(*lon);
    if (!latitude || !longitude || !std::isfinite(*latitude) || !std::isfinite(*longitude)) return std::nullopt;
    if (std::fabs(*latitude) > 90 || std::fabs(*longitude) > 180) return std::nullopt;
    // 0,0 is what a lookup that found nothing tends to answer.
    if (*latitude == 0 && *longitude == 0) return std::nullopt;
    Location location;
    location.latitude = round_coordinate(*latitude);
    location.longitude = round_coordinate(*longitude);
    location.city = text_field(object, "city");
    location.region = text_field(object, "region");
    location.country = text_field(object, "country");
    return location;
}

json location_json(const Location& location, long long at_ms) {
    return json{{"latitude", location.latitude}, {"longitude", location.longitude}, {"city", location.city},
        {"region", location.region}, {"country", location.country}, {"at_ms", at_ms}};
}

json reading_json(const Reading& reading, const Location& location, long long at_ms) {
    json value{{"weather_code", reading.weather_code}, {"is_day", reading.is_day},
        {"observed_at", reading.observed_at}, {"latitude", location.latitude},
        {"longitude", location.longitude}, {"at_ms", at_ms}};
    if (reading.temperature) value["temperature"] = *reading.temperature;
    return value;
}

struct Cached {
    std::optional<Location> location;
    long long location_at = 0;
    std::optional<Reading> reading;
    long long reading_at = 0;
    double reading_latitude = 0;
    double reading_longitude = 0;
};

long long at_ms(const json& object) {
    const auto it = object.find("at_ms");
    return it != object.end() && it->is_number_integer() ? it->get<long long>() : 0;
}

Cached read_cache() {
    Cached cached;
    const auto state = read_state_json();
    const auto section = state.find("weather");
    if (section == state.end() || !section->is_object()) return cached;
    if (const auto it = section->find("location"); it != section->end() && it->is_object()) {
        cached.location = location_from(*it, "latitude", "longitude");
        cached.location_at = at_ms(*it);
    }
    if (const auto it = section->find("reading"); it != section->end() && it->is_object()) {
        const auto code = it->find("weather_code");
        if (code != it->end() && code->is_number_integer()) {
            Reading reading;
            reading.weather_code = code->get<int>();
            reading.is_day = it->value("is_day", true);
            if (const auto t = it->find("temperature"); t != it->end() && t->is_number()) reading.temperature = t->get<double>();
            reading.observed_at = text_field(*it, "observed_at");
            cached.reading = std::move(reading);
            cached.reading_at = at_ms(*it);
            cached.reading_latitude = coordinate(it->value("latitude", json())).value_or(0);
            cached.reading_longitude = coordinate(it->value("longitude", json())).value_or(0);
        }
    }
    return cached;
}

// Updates the parts given; a null part keeps what is stored.
void write_cache(const json& location, const json& reading) {
    (void)update_state_json([location, reading](json& state) {
        json& section = state["weather"];
        if (!section.is_object()) section = json::object();
        if (!location.is_null()) section["location"] = location;
        if (!reading.is_null()) section["reading"] = reading;
        return true;
    });
}

// A recent enough earlier reading is better than nothing while lookups fail.
std::optional<Reading> stale_reading(const Cached& cached, long long now) {
    return cached.reading && now - cached.reading_at < kStaleLimitMs ? cached.reading : std::nullopt;
}

} // namespace

double round_coordinate(double value) {
    return std::round(value * 100.0) / 100.0;
}

std::optional<Location> parse_geojs(const std::string& body) {
    const auto object = parse_object(body);
    return object ? location_from(*object, "latitude", "longitude") : std::nullopt;
}

std::optional<Location> parse_ipwhois(const std::string& body) {
    const auto object = parse_object(body);
    if (!object || !object->value("success", false)) return std::nullopt;
    return location_from(*object, "latitude", "longitude");
}

std::optional<Reading> parse_open_meteo(const std::string& body) {
    const auto object = parse_object(body);
    if (!object) return std::nullopt;
    const auto current = object->find("current");
    if (current == object->end() || !current->is_object()) return std::nullopt;
    const auto code = current->find("weather_code");
    if (code == current->end() || !code->is_number_integer()) return std::nullopt;
    Reading reading;
    reading.weather_code = code->get<int>();
    if (const auto day = current->find("is_day"); day != current->end() && day->is_number_integer())
        reading.is_day = day->get<int>() != 0;
    if (const auto t = current->find("temperature_2m"); t != current->end() && t->is_number())
        reading.temperature = t->get<double>();
    reading.observed_at = text_field(*current, "time");
    return reading;
}

std::optional<Location> preset_location(const std::vector<std::string>& addresses) {
    for (const auto& address : addresses) {
        if (!network::host_matches_cidr(address, kShenzhenNetwork)) continue;
        Location location;
        location.latitude = kShenzhenLatitude;
        location.longitude = kShenzhenLongitude;
        location.city = "Nanshan, Shenzhen";
        location.region = "Guangdong";
        location.country = "China";
        return location;
    }
    return std::nullopt;
}

std::string forecast_url(const Location& location) {
    char buffer[256];
    std::snprintf(buffer, sizeof buffer,
        "https://api.open-meteo.com/v1/forecast?latitude=%.2f&longitude=%.2f"
        "&current=weather_code,is_day,temperature_2m&timezone=auto",
        round_coordinate(location.latitude), round_coordinate(location.longitude));
    return buffer;
}

WeatherService::WeatherService(HttpGet get, Clock now, LocalAddresses addresses)
    : get_(get ? std::move(get) : HttpGet(cpr_get)),
      now_(now ? std::move(now) : Clock(system_now_ms)),
      local_addresses_(addresses ? std::move(addresses) : LocalAddresses(network::local_ipv4_addresses)) {}

std::optional<Location> WeatherService::locate() {
    struct Source {
        const char* name;
        const char* url;
        std::optional<Location> (*parse)(const std::string&);
    };
    for (const Source& source : {Source{"geojs", kGeojsUrl, parse_geojs}, Source{"ipwho.is", kIpwhoisUrl, parse_ipwhois}}) {
        const HttpResult result = get_(source.url, kTimeoutMs);
        if (result.status == 200) {
            if (auto location = source.parse(result.body)) {
                LOG_INFO("[weather] location from " + std::string(source.name) + ": " + location->city + ", " +
                         location->region + ", " + location->country);
                return location;
            }
        }
        LOG_INFO("[weather] location lookup via " + std::string(source.name) + " failed (status " +
                 std::to_string(result.status) + (result.error.empty() ? "" : ", " + result.error) + ")");
    }
    return std::nullopt;
}

std::optional<Reading> WeatherService::current() {
    std::lock_guard<std::mutex> lock(mu_);
    const long long now = now_();
    Cached cached = read_cache();
    // The 10.113 network preset (see kShenzhenNetwork) wins over the stored lookup and is never stored.
    const std::optional<Location> preset = preset_location(local_addresses_());
    const bool location_fresh = preset || (cached.location && now - cached.location_at < kLocationTtlMs);
    const std::optional<Location> known = preset ? preset : cached.location;
    const bool reading_matches = cached.reading && known &&
        cached.reading_latitude == known->latitude && cached.reading_longitude == known->longitude;
    if (location_fresh && reading_matches && now - cached.reading_at < kReadingTtlMs) return cached.reading;
    if (failed_at_ && now - failed_at_ < kRetryAfterMs) return stale_reading(cached, now);

    std::optional<Location> location = location_fresh ? known : locate();
    if (preset) LOG_INFO("[weather] location preset to Nanshan, Shenzhen (local address in " + std::string(kShenzhenNetwork) + ")");
    if (!location) {
        failed_at_ = now;
        return stale_reading(cached, now);
    }
    const long long location_at = location_fresh ? cached.location_at : now;
    const HttpResult result = get_(forecast_url(*location), kTimeoutMs);
    std::optional<Reading> reading = result.status == 200 ? parse_open_meteo(result.body) : std::nullopt;
    if (!reading) {
        LOG_INFO("[weather] forecast lookup failed (status " + std::to_string(result.status) +
                 (result.error.empty() ? "" : ", " + result.error) + ")");
        failed_at_ = now;
        if (!location_fresh) write_cache(location_json(*location, location_at), json());
        return stale_reading(cached, now);
    }
    failed_at_ = 0;
    LOG_INFO("[weather] weather code " + std::to_string(reading->weather_code) + (reading->is_day ? " (day)" : " (night)"));
    write_cache(preset ? json() : location_json(*location, location_at), reading_json(*reading, *location, now));
    return reading;
}

} // namespace acecode::weather
