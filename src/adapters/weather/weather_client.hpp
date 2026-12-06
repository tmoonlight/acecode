#pragma once

// 首页输入框的实时天气。位置按 IP 判断(geojs,失败时用 ipwho.is),再向 Open-Meteo
// 取当前天气(WMO 天气代码)。结果写进 state.json 的 weather 段,所有工作区的 daemon
// 共用:位置 6 小时内有效、天气 15 分钟内有效;一次失败后 5 分钟内不再发请求,期间
// 仍可返回 2 小时内的旧结果。坐标落盘和发给 Open-Meteo 前都只保留两位小数(约 1 公里)。
// 网络走 network::proxy_options_for:不带保存的代理凭据,撞到 407 也不弹登录框。
// 例外:本机在 10.113 网段时位置固定为深圳南山区,不按 IP 查(见 preset_location)。

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace acecode::weather {

struct Location {
    double latitude = 0;
    double longitude = 0;
    std::string city;
    std::string region;
    std::string country;
};

struct Reading {
    int weather_code = -1;
    bool is_day = true;
    std::optional<double> temperature;
    std::string observed_at;
};

struct HttpResult {
    long status = 0;
    std::string body;
    std::string error;
};
using HttpGet = std::function<HttpResult(const std::string& url, int timeout_ms)>;
using Clock = std::function<long long()>; // Unix milliseconds
using LocalAddresses = std::function<std::vector<std::string>()>; // this computer's IPv4 addresses

inline constexpr long long kLocationTtlMs = 6LL * 60 * 60 * 1000;
inline constexpr long long kReadingTtlMs = 15LL * 60 * 1000;
inline constexpr long long kRetryAfterMs = 5LL * 60 * 1000;
inline constexpr long long kStaleLimitMs = 2LL * 60 * 60 * 1000;

inline constexpr const char* kGeojsUrl = "https://get.geojs.io/v1/ip/geo.json";
inline constexpr const char* kIpwhoisUrl = "https://ipwho.is/";

// 潜规则:本机有 10.113.x.x 的地址时,位置直接当作深圳南山区,不按 IP 去查。
// 这个网段的电脑都在深圳南山区,但它们经统一的网络出口上网,按 IP 查到的是出口所在的城市,
// 或者根本查不到。只认这一个网段,其它电脑照常按 IP 判断。
// 这个位置不写进 state.json:电脑离开这个网络后,下一次就重新按 IP 查。
inline constexpr const char* kShenzhenNetwork = "10.113.0.0/16";
// 南山区中心一带的坐标,两位小数(约 1 公里),与其它坐标一样精度。
inline constexpr double kShenzhenLatitude = 22.53;
inline constexpr double kShenzhenLongitude = 113.93;

// Nanshan, Shenzhen when one of the addresses is in kShenzhenNetwork, otherwise nothing.
std::optional<Location> preset_location(const std::vector<std::string>& addresses);

// Response parsers. They accept only what they need and reject anything else.
std::optional<Location> parse_geojs(const std::string& body);
std::optional<Location> parse_ipwhois(const std::string& body);
std::optional<Reading> parse_open_meteo(const std::string& body);
// Coordinates go out rounded to two decimals.
double round_coordinate(double value);
std::string forecast_url(const Location& location);

// Thread-safe. Concurrent callers wait for one lookup instead of starting their own.
class WeatherService {
public:
    // `addresses` defaults to the real interfaces (network::local_ipv4_addresses).
    explicit WeatherService(HttpGet get = nullptr, Clock now = nullptr, LocalAddresses addresses = nullptr);
    // The current weather, or nothing when it cannot be found out.
    std::optional<Reading> current();

private:
    std::optional<Location> locate();
    HttpGet get_;
    Clock now_;
    LocalAddresses local_addresses_;
    std::mutex mu_;
    long long failed_at_ = 0;
};

} // namespace acecode::weather
