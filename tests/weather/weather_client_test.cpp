// 覆盖 src/adapters/weather/weather_client.{hpp,cpp}:IP 定位与 Open-Meteo 返回的解析,
// 以及 WeatherService 的缓存规则(位置 6 小时、天气 15 分钟、失败后 5 分钟不重试、
// 2 小时内的旧结果兜底)。网络用注入的假请求,时钟用注入的假时钟,state.json 指到临时目录。
// 解析用的返回体取自 2026-12-06 对 geojs / ipwho.is / Open-Meteo 的真实请求,去掉了 IP 等字段。

#include <gtest/gtest.h>

#include "utils/state_file.hpp"
#include "weather/weather_client.hpp"

#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace acecode;
using namespace acecode::weather;

namespace {

const char* kGeojsBody = R"({"accuracy":20,"area_code":"0","asn":40065,"city":"Los Angeles","continent_code":"NA",
"country":"United States","country_code":"US","country_code3":"USA","latitude":"34.0515","longitude":"-118.2707",
"organization":"AS40065 CNSERVERS LLC","organization_name":"CNSERVERS LLC","region":"California",
"timezone":"America/Los_Angeles"})";

const char* kIpwhoisBody = R"({"success":true,"type":"IPv4","continent":"North America","country":"United States",
"country_code":"US","region":"California","region_code":"CA","city":"Los Angeles","latitude":34.0522293,
"longitude":-118.2436823,"postal":"90096","timezone":{"id":"America/Los_Angeles","utc":"-08:00"}})";

const char* kOpenMeteoBody = R"({"latitude":34.054245,"longitude":-118.26599,"generationtime_ms":0.25,
"utc_offset_seconds":-28800,"timezone":"America/Los_Angeles","timezone_abbreviation":"GMT-8","elevation":89.0,
"current_units":{"time":"iso8601","interval":"seconds","weather_code":"wmo code","is_day":"","temperature_2m":"°C"},
"current":{"time":"2026-12-05T18:45","interval":900,"weather_code":0,"is_day":0,"temperature_2m":13.4}})";

std::string meteo_with_code(int code) {
    return R"({"current":{"time":"2026-12-06T10:00","weather_code":)" + std::to_string(code) +
           R"(,"is_day":1,"temperature_2m":18.4}})";
}

class WeatherServiceTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() / ("acecode_weather_test_" + std::to_string(std::rand()));
        fs::create_directories(dir_);
        set_state_file_path_for_test((dir_ / "state.json").string());
    }
    void TearDown() override {
        set_state_file_path_for_test("");
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    // A scripted network: each URL prefix answers with its current response; every call is recorded.
    struct Network {
        std::map<std::string, HttpResult> answers;
        std::vector<std::string> calls;
    };
    HttpGet fake(const std::shared_ptr<Network>& network) {
        return [network](const std::string& url, int) {
            network->calls.push_back(url);
            for (const auto& [prefix, result] : network->answers) {
                if (url.rfind(prefix, 0) == 0) return result;
            }
            return HttpResult{0, "", "unreachable"};
        };
    }
    Clock clock(const std::shared_ptr<long long>& now) {
        return [now] { return *now; };
    }

    fs::path dir_;
};

constexpr const char* kMeteo = "https://api.open-meteo.com/";

} // namespace

// 场景:geojs 的真实返回,坐标是字符串。期望:解析出洛杉矶,坐标四舍五入到两位小数(约 1 公里)。
TEST(WeatherParse, GeojsGivesRoundedLocation) {
    const auto location = parse_geojs(kGeojsBody);
    ASSERT_TRUE(location.has_value());
    EXPECT_DOUBLE_EQ(location->latitude, 34.05);
    EXPECT_DOUBLE_EQ(location->longitude, -118.27);
    EXPECT_EQ(location->city, "Los Angeles");
    EXPECT_EQ(location->region, "California");
    EXPECT_EQ(location->country, "United States");
}

// 场景:定位服务返回坏数据:不是 JSON、缺坐标、坐标不是数字、超出范围、或者 0,0(查不到时常见的答案)。
// 期望:一律当作没定位到,而不是把天气取在大西洋上。
TEST(WeatherParse, GeojsRejectsUnusableLocations) {
    EXPECT_FALSE(parse_geojs("<html>blocked</html>").has_value());
    EXPECT_FALSE(parse_geojs(R"({"city":"X"})").has_value());
    EXPECT_FALSE(parse_geojs(R"({"latitude":"north","longitude":"1"})").has_value());
    EXPECT_FALSE(parse_geojs(R"({"latitude":"95","longitude":"10"})").has_value());
    EXPECT_FALSE(parse_geojs(R"({"latitude":"0","longitude":"0"})").has_value());
}

// 场景:ipwho.is 的真实返回(坐标是数字),以及它查失败时的 success:false。
// 期望:成功时解析出位置;success 为 false 时即使带坐标也不用。
TEST(WeatherParse, IpwhoisNeedsSuccess) {
    const auto location = parse_ipwhois(kIpwhoisBody);
    ASSERT_TRUE(location.has_value());
    EXPECT_DOUBLE_EQ(location->latitude, 34.05);
    EXPECT_DOUBLE_EQ(location->longitude, -118.24);
    EXPECT_FALSE(parse_ipwhois(R"({"success":false,"latitude":34.05,"longitude":-118.24})").has_value());
}

// 场景:Open-Meteo 的真实返回(夜里、晴、13.4°C)。期望:天气代码 0、夜间、温度和观测时间都取到;
// 缺 current 或天气代码不是整数时当作没有结果。
TEST(WeatherParse, OpenMeteoCurrentWeather) {
    const auto reading = parse_open_meteo(kOpenMeteoBody);
    ASSERT_TRUE(reading.has_value());
    EXPECT_EQ(reading->weather_code, 0);
    EXPECT_FALSE(reading->is_day);
    ASSERT_TRUE(reading->temperature.has_value());
    EXPECT_DOUBLE_EQ(*reading->temperature, 13.4);
    EXPECT_EQ(reading->observed_at, "2026-12-05T18:45");
    EXPECT_FALSE(parse_open_meteo(R"({"latitude":1})").has_value());
    EXPECT_FALSE(parse_open_meteo(R"({"current":{"weather_code":"61"}})").has_value());
}

// 场景:拼 Open-Meteo 请求地址。期望:只带两位小数的坐标,只要当前天气代码、白天黑夜和温度。
TEST(WeatherParse, ForecastUrlSendsRoundedCoordinates) {
    Location location;
    location.latitude = 25.04783;
    location.longitude = 121.53185;
    EXPECT_EQ(forecast_url(location),
        "https://api.open-meteo.com/v1/forecast?latitude=25.05&longitude=121.53"
        "&current=weather_code,is_day,temperature_2m&timezone=auto");
}

// 场景:第一次取天气,之后 15 分钟内反复取(首页每次打开、多个窗口都会问)。
// 期望:第一次先定位再取天气;15 分钟内都用缓存、不发请求;过了 15 分钟只重取天气,位置 6 小时内复用;
// 过了 6 小时连位置一起重新查。
TEST_F(WeatherServiceTest, CachesLocationAndReadingSeparately) {
    auto network = std::make_shared<Network>();
    network->answers[kGeojsUrl] = {200, kGeojsBody, ""};
    network->answers[kMeteo] = {200, meteo_with_code(61), ""};
    auto now = std::make_shared<long long>(1'000'000'000'000LL);
    WeatherService service(fake(network), clock(now));

    auto reading = service.current();
    ASSERT_TRUE(reading.has_value());
    EXPECT_EQ(reading->weather_code, 61);
    ASSERT_EQ(network->calls.size(), 2u);
    EXPECT_EQ(network->calls[0], kGeojsUrl);
    EXPECT_NE(network->calls[1].find("latitude=34.05&longitude=-118.27"), std::string::npos);

    *now += kReadingTtlMs - 1;
    EXPECT_EQ(service.current()->weather_code, 61);
    EXPECT_EQ(network->calls.size(), 2u);

    network->answers[kMeteo] = {200, meteo_with_code(95), ""};
    *now += 2;
    EXPECT_EQ(service.current()->weather_code, 95);
    ASSERT_EQ(network->calls.size(), 3u);
    EXPECT_EQ(network->calls[2].rfind(kMeteo, 0), 0u);

    *now += kLocationTtlMs;
    EXPECT_EQ(service.current()->weather_code, 95);
    ASSERT_EQ(network->calls.size(), 5u);
    EXPECT_EQ(network->calls[3], kGeojsUrl);
}

// 场景:每个工作区一个 daemon,都会问天气。期望:缓存在 state.json 里共用,另一个进程(新的实例)
// 直接读到结果,不再请求;落盘的坐标也只有两位小数。
TEST_F(WeatherServiceTest, CacheIsSharedThroughStateFile) {
    auto network = std::make_shared<Network>();
    network->answers[kGeojsUrl] = {200, kGeojsBody, ""};
    network->answers[kMeteo] = {200, meteo_with_code(3), ""};
    auto now = std::make_shared<long long>(1'000'000'000'000LL);
    WeatherService first(fake(network), clock(now));
    ASSERT_TRUE(first.current().has_value());

    auto other_network = std::make_shared<Network>();
    WeatherService second(fake(other_network), clock(now));
    const auto reading = second.current();
    ASSERT_TRUE(reading.has_value());
    EXPECT_EQ(reading->weather_code, 3);
    EXPECT_TRUE(other_network->calls.empty());

    const auto state = read_state_json();
    ASSERT_TRUE(state.contains("weather"));
    EXPECT_DOUBLE_EQ(state["weather"]["location"]["latitude"].get<double>(), 34.05);
    EXPECT_DOUBLE_EQ(state["weather"]["reading"]["longitude"].get<double>(), -118.27);
}

// 场景:geojs 被墙、限流或挂了。期望:改用 ipwho.is 定位,天气照常取到。
TEST_F(WeatherServiceTest, FallsBackToSecondLocationService) {
    auto network = std::make_shared<Network>();
    network->answers[kGeojsUrl] = {403, "<html>Just a moment...</html>", ""};
    network->answers[kIpwhoisUrl] = {200, kIpwhoisBody, ""};
    network->answers[kMeteo] = {200, meteo_with_code(71), ""};
    auto now = std::make_shared<long long>(1'000'000'000'000LL);
    WeatherService service(fake(network), clock(now));
    const auto reading = service.current();
    ASSERT_TRUE(reading.has_value());
    EXPECT_EQ(reading->weather_code, 71);
    ASSERT_EQ(network->calls.size(), 3u);
    EXPECT_EQ(network->calls[1], kIpwhoisUrl);
}

// 场景:内网或断网,所有请求都失败;首页每次打开都会问一次。
// 期望:返回没有结果;之后 5 分钟内不再发任何请求(免得每次打开首页都卡几秒、也免得被限流),
// 过了 5 分钟才再试。
TEST_F(WeatherServiceTest, BacksOffAfterFailure) {
    auto network = std::make_shared<Network>();
    auto now = std::make_shared<long long>(1'000'000'000'000LL);
    WeatherService service(fake(network), clock(now));
    EXPECT_FALSE(service.current().has_value());
    const auto attempts = network->calls.size();
    EXPECT_EQ(attempts, 2u); // geojs, then ipwho.is

    *now += kRetryAfterMs - 1;
    EXPECT_FALSE(service.current().has_value());
    EXPECT_EQ(network->calls.size(), attempts);

    *now += 2;
    EXPECT_FALSE(service.current().has_value());
    EXPECT_EQ(network->calls.size(), attempts * 2);
}

// 场景:之前取到过天气,后来 Open-Meteo 暂时连不上。
// 期望:2 小时内仍返回上次的天气(效果不会突然消失);超过 2 小时就不再拿旧结果充数。
TEST_F(WeatherServiceTest, ServesRecentReadingWhileLookupsFail) {
    auto network = std::make_shared<Network>();
    network->answers[kGeojsUrl] = {200, kGeojsBody, ""};
    network->answers[kMeteo] = {200, meteo_with_code(63), ""};
    auto now = std::make_shared<long long>(1'000'000'000'000LL);
    WeatherService service(fake(network), clock(now));
    ASSERT_TRUE(service.current().has_value());

    network->answers[kMeteo] = {502, "", ""};
    *now += kReadingTtlMs + 1;
    auto stale = service.current();
    ASSERT_TRUE(stale.has_value());
    EXPECT_EQ(stale->weather_code, 63);

    *now += kStaleLimitMs;
    EXPECT_FALSE(service.current().has_value());
}
