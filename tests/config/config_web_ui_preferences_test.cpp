// 覆盖 Web UI 偏好配置段的默认值、解析兼容和落盘语义。

#include <gtest/gtest.h>

#include "config/config.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>

using namespace acecode;

namespace {

std::filesystem::path temp_config_path(const std::string& label) {
    const auto suffix =
        std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() /
        ("acecode-web-ui-prefs-" + label + "-" +
         std::to_string(suffix) + ".json");
}

void write_json(const std::filesystem::path& path,
                const nlohmann::json& value) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output.is_open());
    output << value.dump(2);
    ASSERT_TRUE(output.good());
}

} // namespace

TEST(ConfigWebUiPreferencesDefaults, StructUsesStableAppearanceDefaults) {
    WebUiPreferencesConfig prefs;
    EXPECT_FALSE(prefs.show_acecode_avatar);
    EXPECT_EQ(prefs.theme, "system");
    EXPECT_EQ(prefs.color_theme, "blue");
    EXPECT_EQ(prefs.font_size, "medium");
}

TEST(ConfigWebUiPreferencesDefaults, NestedInAppConfigUsesStableDefaults) {
    AppConfig cfg;
    EXPECT_FALSE(cfg.web_ui.show_acecode_avatar);
    EXPECT_EQ(cfg.web_ui.theme, "system");
    EXPECT_EQ(cfg.web_ui.color_theme, "blue");
    EXPECT_EQ(cfg.web_ui.font_size, "medium");
}

TEST(ConfigWebUiPreferencesLoader, MissingBlockKeepsDefault) {
    const auto path = temp_config_path("missing");
    write_json(path, nlohmann::json::object());
    const AppConfig cfg = load_config_from_path(path.string());
    EXPECT_EQ(cfg.web_ui.theme, "system");
    EXPECT_EQ(cfg.web_ui.color_theme, "blue");
    EXPECT_EQ(cfg.web_ui.font_size, "medium");
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST(ConfigWebUiPreferencesLoader, LegacyExplicitTrueIsIgnored) {
    const auto path = temp_config_path("legacy-avatar");
    write_json(path, {{"web_ui", {{"show_acecode_avatar", true}}}});
    const AppConfig cfg = load_config_from_path(path.string());
    EXPECT_FALSE(cfg.web_ui.show_acecode_avatar);
    EXPECT_EQ(cfg.web_ui.theme, "system");
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST(ConfigWebUiPreferencesLoader, ValidAppearanceValuesLoad) {
    const auto path = temp_config_path("valid");
    write_json(path, {{"web_ui", {
        {"theme", "dark"},
        {"color_theme", "orange"},
        {"font_size", "large"},
    }}});
    const AppConfig cfg = load_config_from_path(path.string());
    EXPECT_EQ(cfg.web_ui.theme, "dark");
    EXPECT_EQ(cfg.web_ui.color_theme, "orange");
    EXPECT_EQ(cfg.web_ui.font_size, "large");
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST(ConfigWebUiPreferencesLoader, InvalidAppearanceValuesKeepDefaults) {
    const auto path = temp_config_path("invalid");
    write_json(path, {{"web_ui", {
        {"theme", "sepia"},
        {"color_theme", 7},
        {"font_size", "huge"},
    }}});
    const AppConfig cfg = load_config_from_path(path.string());
    EXPECT_EQ(cfg.web_ui.theme, "system");
    EXPECT_EQ(cfg.web_ui.color_theme, "blue");
    EXPECT_EQ(cfg.web_ui.font_size, "medium");
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST(ConfigWebUiPreferencesSave, DoesNotPersistDisabledDefault) {
    const auto path = temp_config_path("default-save");
    std::error_code ec;
    std::filesystem::remove(path, ec);

    AppConfig cfg;
    cfg.web_ui.show_acecode_avatar = false;
    save_config(cfg, path.string());

    std::ifstream ifs(path);
    ASSERT_TRUE(ifs.is_open());
    const auto j = nlohmann::json::parse(ifs);
    EXPECT_FALSE(j.contains("web_ui"));

    std::filesystem::remove(path, ec);
}

TEST(ConfigWebUiPreferencesSave, NonDefaultAppearanceRoundTrips) {
    const auto path = temp_config_path("roundtrip");
    std::error_code ec;
    std::filesystem::remove(path, ec);

    AppConfig cfg;
    cfg.web_ui.theme = "light";
    cfg.web_ui.color_theme = "orange";
    cfg.web_ui.font_size = "small";
    save_config(cfg, path.string());

    std::ifstream input(path, std::ios::binary);
    ASSERT_TRUE(input.is_open());
    const auto json = nlohmann::json::parse(input);
    ASSERT_TRUE(json.contains("web_ui"));
    EXPECT_EQ(json["web_ui"]["theme"], "light");
    EXPECT_EQ(json["web_ui"]["color_theme"], "orange");
    EXPECT_EQ(json["web_ui"]["font_size"], "small");
    EXPECT_FALSE(json["web_ui"].contains("show_acecode_avatar"));

    const AppConfig loaded = load_config_from_path(path.string());
    EXPECT_EQ(loaded.web_ui.theme, "light");
    EXPECT_EQ(loaded.web_ui.color_theme, "orange");
    EXPECT_EQ(loaded.web_ui.font_size, "small");

    std::filesystem::remove(path, ec);
}

// 场景:产品对「侧栏是否显示任务时间」有分歧,做成可配置项。期望:默认开,
// 只有显式 false 才关,非布尔值保留默认,默认值不写进 config.json(稀疏落盘
// 约定),非默认值能完整往返。
TEST(ConfigWebUiPreferencesSidebarSessionTime, DefaultsToShown) {
    WebUiPreferencesConfig prefs;
    EXPECT_TRUE(prefs.sidebar_session_time);

    AppConfig cfg;
    EXPECT_TRUE(cfg.web_ui.sidebar_session_time);
}

TEST(ConfigWebUiPreferencesSidebarSessionTime, ExplicitFalseLoads) {
    const auto path = temp_config_path("session-time-false");
    write_json(path, nlohmann::json{
        {"web_ui", {{"sidebar_session_time", false}}},
    });

    AppConfig cfg = load_config_from_path(path.string());
    EXPECT_FALSE(cfg.web_ui.sidebar_session_time);

    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST(ConfigWebUiPreferencesSidebarSessionTime, NonBooleanKeepsDefault) {
    const auto path = temp_config_path("session-time-invalid");
    write_json(path, nlohmann::json{
        {"web_ui", {{"sidebar_session_time", "no"}}},
    });

    AppConfig cfg = load_config_from_path(path.string());
    EXPECT_TRUE(cfg.web_ui.sidebar_session_time);

    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST(ConfigWebUiPreferencesSidebarSessionTime, OnlyNonDefaultIsPersisted) {
    const auto path = temp_config_path("session-time-roundtrip");
    std::error_code ec;
    std::filesystem::remove(path, ec);

    AppConfig cfg;
    // 默认值不落盘:整个 web_ui 块应当仍然缺席。
    save_config(cfg, path.string());
    {
        std::ifstream ifs(path);
        ASSERT_TRUE(ifs.is_open());
        const auto saved = nlohmann::json::parse(ifs);
        EXPECT_FALSE(saved.contains("web_ui"));
    }

    cfg.web_ui.sidebar_session_time = false;
    save_config(cfg, path.string());
    {
        std::ifstream ifs(path);
        ASSERT_TRUE(ifs.is_open());
        const auto saved = nlohmann::json::parse(ifs);
        ASSERT_TRUE(saved.contains("web_ui"));
        EXPECT_EQ(saved["web_ui"]["sidebar_session_time"], false);
    }

    AppConfig loaded = load_config_from_path(path.string());
    EXPECT_FALSE(loaded.web_ui.sidebar_session_time);

    std::filesystem::remove(path, ec);
}

TEST(ConfigWebUiPreferencesValidation, AcceptsOnlyCanonicalValues) {
    EXPECT_TRUE(is_valid_web_ui_theme("system"));
    EXPECT_TRUE(is_valid_web_ui_theme("light"));
    EXPECT_TRUE(is_valid_web_ui_theme("dark"));
    EXPECT_FALSE(is_valid_web_ui_theme("auto"));

    EXPECT_TRUE(is_valid_web_ui_color_theme("blue"));
    EXPECT_TRUE(is_valid_web_ui_color_theme("orange"));
    EXPECT_TRUE(is_valid_web_ui_color_theme("eva-01"));
    EXPECT_TRUE(is_valid_web_ui_color_theme("national-day-2026"));
    EXPECT_TRUE(is_valid_web_ui_color_theme("new-year-2027"));
    EXPECT_FALSE(is_valid_web_ui_color_theme("new-year-2028"));
    EXPECT_TRUE(is_valid_web_ui_color_theme("ai-eva-01"));
    EXPECT_FALSE(is_valid_web_ui_color_theme("ai-../outside"));
    EXPECT_FALSE(is_valid_web_ui_color_theme("green"));

    EXPECT_TRUE(is_valid_web_ui_font_size("small"));
    EXPECT_TRUE(is_valid_web_ui_font_size("medium"));
    EXPECT_TRUE(is_valid_web_ui_font_size("large"));
    EXPECT_FALSE(is_valid_web_ui_font_size("huge"));
}

TEST(ConfigWebUiPreferencesSave, LocalThemeRoundTripsWithOrdinaryModePreference) {
    const auto path = temp_config_path("ai-theme");
    AppConfig cfg;
    cfg.web_ui.theme = "system";
    cfg.web_ui.color_theme = "ai-eva-night";
    save_config(cfg, path.string());
    const auto loaded = load_config_from_path(path.string());
    EXPECT_EQ(loaded.web_ui.theme, "system");
    EXPECT_EQ(loaded.web_ui.color_theme, "ai-eva-night");
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST(ConfigWebUiPreferencesSave, NationalDayThemeRoundTripsForUpgradedProfiles) {
    const auto path = temp_config_path("national-day-theme");
    AppConfig cfg;
    cfg.web_ui.theme = "system";
    cfg.web_ui.color_theme = "national-day-2026";
    save_config(cfg, path.string());
    const auto loaded = load_config_from_path(path.string());
    EXPECT_EQ(loaded.web_ui.theme, "system");
    EXPECT_EQ(loaded.web_ui.color_theme, "national-day-2026");
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 消息自动折叠默认开启，旧配置和无效值兼容默认；关闭后稀疏落盘并可恢复。
TEST(ConfigWebUiPreferencesMessageAutoCollapse, DefaultsAndLegacyConfigStayEnabled) {
    EXPECT_TRUE(WebUiPreferencesConfig{}.message_auto_collapse);
    const auto path = temp_config_path("message-collapse-default");
    for (const auto& value : {nlohmann::json::object(),
                              nlohmann::json{{"message_auto_collapse", "false"}}}) {
        write_json(path, {{"web_ui", value}});
        EXPECT_TRUE(load_config_from_path(path.string()).web_ui.message_auto_collapse);
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST(ConfigWebUiPreferencesMessageAutoCollapse, DisabledRoundTripsAndDefaultIsOmitted) {
    const auto path = temp_config_path("message-collapse-roundtrip");
    AppConfig cfg;
    cfg.web_ui.message_auto_collapse = false;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        const auto saved = nlohmann::json::parse(input);
        EXPECT_EQ(saved["web_ui"]["message_auto_collapse"], false);
    }
    EXPECT_FALSE(load_config_from_path(path.string()).web_ui.message_auto_collapse);
    cfg.web_ui.message_auto_collapse = true;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:设置 > 外观 > 子代理头像(花瓣 / 像素小人)存在 config.json 的 web_ui 里。
// 期望:默认是 geometric(花瓣);旧配置没有这个键、或者值不认识 / 类型不对时仍按 geometric 加载,
// 不影响同一段里的其他外观设置;校验函数只认这两个值。
TEST(ConfigWebUiPreferencesSubagentAvatarStyle, DefaultsToGeometricAndIgnoresInvalidValues) {
    EXPECT_EQ(WebUiPreferencesConfig{}.subagent_avatar_style, "geometric");
    EXPECT_TRUE(is_valid_web_ui_subagent_avatar_style("pixel"));
    EXPECT_TRUE(is_valid_web_ui_subagent_avatar_style("geometric"));
    EXPECT_FALSE(is_valid_web_ui_subagent_avatar_style(""));
    EXPECT_FALSE(is_valid_web_ui_subagent_avatar_style("Geometric"));
    EXPECT_FALSE(is_valid_web_ui_subagent_avatar_style("flower"));

    const auto path = temp_config_path("subagent-avatar-default");
    for (const auto& value : {nlohmann::json{{"font_size", "large"}},
                              nlohmann::json{{"font_size", "large"}, {"subagent_avatar_style", "flower"}},
                              nlohmann::json{{"font_size", "large"}, {"subagent_avatar_style", 1}}}) {
        write_json(path, {{"web_ui", value}});
        const auto loaded = load_config_from_path(path.string());
        EXPECT_EQ(loaded.web_ui.subagent_avatar_style, "geometric") << value.dump();
        EXPECT_EQ(loaded.web_ui.font_size, "large") << value.dump();
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:用户把头像风格改成像素小人,之后又改回花瓣。
// 期望:pixel 写进 config.json 并能读回;改回默认值(geometric)后这个键不落盘
// (配置文件只记与默认不同的值)。
TEST(ConfigWebUiPreferencesSubagentAvatarStyle, PixelRoundTripsAndDefaultIsOmitted) {
    const auto path = temp_config_path("subagent-avatar-roundtrip");
    AppConfig cfg;
    cfg.web_ui.subagent_avatar_style = "pixel";
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        const auto saved = nlohmann::json::parse(input);
        EXPECT_EQ(saved["web_ui"]["subagent_avatar_style"], "pixel");
    }
    EXPECT_EQ(load_config_from_path(path.string()).web_ui.subagent_avatar_style, "pixel");
    cfg.web_ui.subagent_avatar_style = "geometric";
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:用户在代码块 / 文件预览右上角把代码切成浅色或深色(web_ui.code_theme),
// 桌面版每个工作区端口不同、浏览器本地存储留不住,只能存在 config.json 里。
// 期望:默认 auto(跟随主题)不落盘;light / dark 写进去能读回;旧配置没有这个键、
// 值不认识或类型不对时按 auto 加载,不影响同段的其它外观设置;校验函数只认这三个值。
TEST(ConfigWebUiPreferencesCodeTheme, ManualValueRoundTripsAndInvalidFallsBackToAuto) {
    EXPECT_EQ(WebUiPreferencesConfig{}.code_theme, "auto");
    EXPECT_TRUE(is_valid_web_ui_code_theme("auto"));
    EXPECT_TRUE(is_valid_web_ui_code_theme("light"));
    EXPECT_TRUE(is_valid_web_ui_code_theme("dark"));
    EXPECT_FALSE(is_valid_web_ui_code_theme(""));
    EXPECT_FALSE(is_valid_web_ui_code_theme("Dark"));

    const auto path = temp_config_path("code-theme");
    AppConfig cfg;
    cfg.web_ui.code_theme = "dark";
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_EQ(nlohmann::json::parse(input)["web_ui"]["code_theme"], "dark");
    }
    EXPECT_EQ(load_config_from_path(path.string()).web_ui.code_theme, "dark");
    cfg.web_ui.code_theme = "auto";
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    for (const auto& value : {nlohmann::json{{"font_size", "large"}},
                              nlohmann::json{{"font_size", "large"}, {"code_theme", "sepia"}},
                              nlohmann::json{{"font_size", "large"}, {"code_theme", 1}}}) {
        write_json(path, {{"web_ui", value}});
        const auto loaded = load_config_from_path(path.string());
        EXPECT_EQ(loaded.web_ui.code_theme, "auto") << value.dump();
        EXPECT_EQ(loaded.web_ui.font_size, "large") << value.dump();
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:设置 > 外观 > 天气效果的「显示位置」(web_ui.weather_placement)。
// 期望:默认 home(只在新建任务首页显示)且不落盘;session / both 写进去能读回;旧配置没有这个键、
// 值不认识或类型不对时按 home 加载,不影响同段的其它外观设置;校验函数只认这三个值。
TEST(ConfigWebUiPreferencesWeatherPlacement, DefaultsToHomeAndRoundTripsOtherPlaces) {
    EXPECT_EQ(WebUiPreferencesConfig{}.weather_placement, "home");
    for (const char* good : {"home", "session", "both"}) EXPECT_TRUE(is_valid_web_ui_weather_placement(good)) << good;
    for (const char* bad : {"", "Home", "none"}) EXPECT_FALSE(is_valid_web_ui_weather_placement(bad)) << bad;

    const auto path = temp_config_path("weather-placement");
    AppConfig cfg;
    for (const char* place : {"session", "both"}) {
        cfg.web_ui.weather_placement = place;
        save_config(cfg, path.string());
        {
            std::ifstream input(path);
            EXPECT_EQ(nlohmann::json::parse(input)["web_ui"]["weather_placement"], place);
        }
        EXPECT_EQ(load_config_from_path(path.string()).web_ui.weather_placement, place);
    }
    cfg.web_ui.weather_placement = "home";
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    for (const auto& value : {nlohmann::json{{"font_size", "large"}},
                              nlohmann::json{{"font_size", "large"}, {"weather_placement", "none"}},
                              nlohmann::json{{"font_size", "large"}, {"weather_placement", true}}}) {
        write_json(path, {{"web_ui", value}});
        const auto loaded = load_config_from_path(path.string());
        EXPECT_EQ(loaded.web_ui.weather_placement, "home") << value.dump();
        EXPECT_EQ(loaded.web_ui.font_size, "large") << value.dump();
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:主题风格 ID 的格式校验(配置文件、REST 与前端共用同一规则)。
// 期望:空串表示主题默认风格;只接受 1-24 位小写字母数字、单个连字符分隔的词。
// 大写、首尾或连续连字符、超长、非 ASCII 都拒绝——它会直接写进 HTML 属性。
TEST(ConfigWebUiPreferencesThemeVariant, ValidatorAcceptsOnlyLowercaseSlugs) {
    EXPECT_TRUE(is_valid_web_ui_theme_variant(""));
    EXPECT_TRUE(is_valid_web_ui_theme_variant("red"));
    EXPECT_TRUE(is_valid_web_ui_theme_variant("cyan-2"));
    EXPECT_TRUE(is_valid_web_ui_theme_variant(std::string(24, 'a')));
    EXPECT_FALSE(is_valid_web_ui_theme_variant(std::string(25, 'a')));
    // "\xE7\xBA\xA2" 是 UTF-8 的「红」:非 ASCII 风格名同样拒绝。
    for (const char* bad : {"Red", "-red", "red-", "red--cyan", "red cyan", "red_cyan", "\xE7\xBA\xA2", "red\n"}) {
        EXPECT_FALSE(is_valid_web_ui_theme_variant(bad)) << bad;
    }
}

// 场景:旧配置没有新字段 / 新字段合法 / 新字段被手改坏。
// 期望:缺省为默认风格 + 动效开启;合法值读入;坏值逐项回退默认并只记警告,
// 不能连带其它外观字段一起失效(外观整体判失败会把主题回退成蓝色)。
TEST(ConfigWebUiPreferencesThemeVariant, LoaderReadsValidValuesAndIgnoresInvalidOnes) {
    {
        const AppConfig defaults;
        EXPECT_EQ(defaults.web_ui.theme_variant, "");
        EXPECT_TRUE(defaults.web_ui.theme_effects);
    }
    const auto path = temp_config_path("theme-variant");
    write_json(path, {{"web_ui", {{"color_theme", "orange"}, {"theme_variant", "cyan"}, {"theme_effects", false}}}});
    {
        const AppConfig cfg = load_config_from_path(path.string());
        EXPECT_EQ(cfg.web_ui.theme_variant, "cyan");
        EXPECT_FALSE(cfg.web_ui.theme_effects);
        EXPECT_EQ(cfg.web_ui.color_theme, "orange");
    }
    write_json(path, {{"web_ui", {{"color_theme", "orange"}, {"theme_variant", "Cyan"}, {"theme_effects", "off"}}}});
    {
        const AppConfig cfg = load_config_from_path(path.string());
        EXPECT_EQ(cfg.web_ui.theme_variant, "");
        EXPECT_TRUE(cfg.web_ui.theme_effects);
        EXPECT_EQ(cfg.web_ui.color_theme, "orange");
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:主题音效开关(标题栏静音按钮写的 web_ui.theme_sounds)。
// 期望:旧配置没有这个键时默认开;false 读入后保存只写这一项、能原样读回;
// 手改成非布尔值时回退为开并只记警告,同段的其它外观值照常读入。
TEST(ConfigWebUiPreferencesThemeVariant, ThemeSoundsDefaultsOnAndRoundTrips) {
    EXPECT_TRUE(AppConfig{}.web_ui.theme_sounds);
    const auto path = temp_config_path("theme-sounds");
    write_json(path, {{"web_ui", {{"color_theme", "orange"}, {"theme_sounds", false}}}});
    {
        const AppConfig cfg = load_config_from_path(path.string());
        EXPECT_FALSE(cfg.web_ui.theme_sounds);
        EXPECT_TRUE(cfg.web_ui.theme_effects);
        save_config(cfg, path.string());
        std::ifstream input(path);
        const auto saved = nlohmann::json::parse(input);
        EXPECT_EQ(saved["web_ui"]["theme_sounds"], false);
        EXPECT_FALSE(saved["web_ui"].contains("theme_effects"));
    }
    write_json(path, {{"web_ui", {{"color_theme", "orange"}, {"theme_sounds", "muted"}}}});
    {
        const AppConfig cfg = load_config_from_path(path.string());
        EXPECT_TRUE(cfg.web_ui.theme_sounds);
        EXPECT_EQ(cfg.web_ui.color_theme, "orange");
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:保存配置时风格与动效保持稀疏写盘。
// 期望:默认值(空风格、动效开)不出现在 config.json;非默认值写盘后能原样读回,
// 切回默认后整个 web_ui 段再次消失。
TEST(ConfigWebUiPreferencesThemeVariant, SaveIsSparseAndRoundTrips) {
    const auto path = temp_config_path("theme-variant-save");
    AppConfig cfg;
    cfg.web_ui.theme_variant = "yellow";
    cfg.web_ui.theme_effects = false;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        const auto saved = nlohmann::json::parse(input);
        EXPECT_EQ(saved["web_ui"]["theme_variant"], "yellow");
        EXPECT_EQ(saved["web_ui"]["theme_effects"], false);
    }
    const auto loaded = load_config_from_path(path.string());
    EXPECT_EQ(loaded.web_ui.theme_variant, "yellow");
    EXPECT_FALSE(loaded.web_ui.theme_effects);
    cfg.web_ui.theme_variant.clear();
    cfg.web_ui.theme_effects = true;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST(ConfigWebUiPreferencesSave, DownloadedThemePreservesOrdinaryDarkPreference) {
    const auto path = temp_config_path("eva-theme");
    AppConfig cfg;
    cfg.web_ui.theme = "dark";
    cfg.web_ui.color_theme = "eva-01";
    save_config(cfg, path.string());
    const auto loaded = load_config_from_path(path.string());
    EXPECT_EQ(loaded.web_ui.theme, "dark");
    EXPECT_EQ(loaded.web_ui.color_theme, "eva-01");
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:设置 > 常规 > 输入框 的两项(显示预测消息、回复中发送消息的处理方式)存在 config.json 的 web_ui 里。
// 期望:默认开启预测、回复中 Enter 插话(steer),与加设置之前的行为一致;旧配置没有这两个键、
// 或者值不认识 / 类型不对时按默认加载,不影响同段其他设置;校验函数只认 steer / queue。
TEST(ConfigWebUiPreferencesComposer, DefaultsMatchPreviousBehaviorAndIgnoreInvalidValues) {
    EXPECT_TRUE(WebUiPreferencesConfig{}.follow_up_prompts);
    EXPECT_EQ(WebUiPreferencesConfig{}.busy_send_mode, "steer");
    EXPECT_TRUE(is_valid_web_ui_busy_send_mode("steer"));
    EXPECT_TRUE(is_valid_web_ui_busy_send_mode("queue"));
    EXPECT_FALSE(is_valid_web_ui_busy_send_mode(""));
    EXPECT_FALSE(is_valid_web_ui_busy_send_mode("Queue"));
    EXPECT_FALSE(is_valid_web_ui_busy_send_mode("send"));

    const auto path = temp_config_path("composer-default");
    for (const auto& value : {nlohmann::json{{"font_size", "large"}},
                              nlohmann::json{{"font_size", "large"}, {"follow_up_prompts", "off"},
                                             {"busy_send_mode", "later"}},
                              nlohmann::json{{"font_size", "large"}, {"follow_up_prompts", 0},
                                             {"busy_send_mode", 1}}}) {
        write_json(path, {{"web_ui", value}});
        const auto loaded = load_config_from_path(path.string());
        EXPECT_TRUE(loaded.web_ui.follow_up_prompts) << value.dump();
        EXPECT_EQ(loaded.web_ui.busy_send_mode, "steer") << value.dump();
        EXPECT_EQ(loaded.web_ui.font_size, "large") << value.dump();
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:用户关掉预测消息、把回复中发送改成排队,之后又全部改回默认。
// 期望:非默认值写进 config.json 并能读回;改回默认后这两个键不落盘(配置文件只记与默认不同的值)。
TEST(ConfigWebUiPreferencesComposer, NonDefaultValuesRoundTripAndDefaultsAreOmitted) {
    const auto path = temp_config_path("composer-roundtrip");
    AppConfig cfg;
    cfg.web_ui.follow_up_prompts = false;
    cfg.web_ui.busy_send_mode = "queue";
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        const auto saved = nlohmann::json::parse(input);
        EXPECT_EQ(saved["web_ui"]["follow_up_prompts"], false);
        EXPECT_EQ(saved["web_ui"]["busy_send_mode"], "queue");
    }
    const auto loaded = load_config_from_path(path.string());
    EXPECT_FALSE(loaded.web_ui.follow_up_prompts);
    EXPECT_EQ(loaded.web_ui.busy_send_mode, "queue");
    cfg.web_ui.follow_up_prompts = true;
    cfg.web_ui.busy_send_mode = "steer";
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:编辑消息的确认框勾了「不再显示」,存在 config.json 的 web_ui.confirm_message_edit。
// 期望:默认要确认;类型不对按默认加载;关掉后写盘并能读回,改回默认后这个键不落盘。
TEST(ConfigWebUiPreferencesComposer, ConfirmMessageEditRoundTrips) {
    EXPECT_TRUE(WebUiPreferencesConfig{}.confirm_message_edit);
    const auto path = temp_config_path("confirm-message-edit");
    write_json(path, {{"web_ui", {{"font_size", "large"}, {"confirm_message_edit", "no"}}}});
    EXPECT_TRUE(load_config_from_path(path.string()).web_ui.confirm_message_edit);
    AppConfig cfg;
    cfg.web_ui.confirm_message_edit = false;
    save_config(cfg, path.string());
    EXPECT_FALSE(load_config_from_path(path.string()).web_ui.confirm_message_edit);
    cfg.web_ui.confirm_message_edit = true;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:设置 > 常规 > 对话「任务结束时询问下一步」存在 config.json 的 web_ui.next_step_box。
// 期望:默认开(与加开关之前一致);类型不对按开加载;关掉后写盘并能读回,改回开后这个键不落盘。
TEST(ConfigWebUiPreferencesComposer, NextStepBoxRoundTrips) {
    EXPECT_TRUE(WebUiPreferencesConfig{}.next_step_box);
    const auto path = temp_config_path("next-step-box");
    write_json(path, {{"web_ui", {{"font_size", "large"}, {"next_step_box", "no"}}}});
    EXPECT_TRUE(load_config_from_path(path.string()).web_ui.next_step_box);
    AppConfig cfg;
    cfg.web_ui.next_step_box = false;
    save_config(cfg, path.string());
    EXPECT_FALSE(load_config_from_path(path.string()).web_ui.next_step_box);
    cfg.web_ui.next_step_box = true;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:设置 > 常规 > 对话「展示思考过程」存在 config.json 的 web_ui.show_thinking。
// 期望:默认关(加开关之前对话区从不显示思考);类型不对按关加载,不能因为写坏的值意外打开;
// 打开后写盘并能读回,改回关后这个键不落盘(省略默认值)。
TEST(ConfigWebUiPreferencesComposer, ShowThinkingRoundTrips) {
    EXPECT_FALSE(WebUiPreferencesConfig{}.show_thinking);
    const auto path = temp_config_path("show-thinking");
    write_json(path, {{"web_ui", {{"font_size", "large"}, {"show_thinking", "yes"}}}});
    EXPECT_FALSE(load_config_from_path(path.string()).web_ui.show_thinking);
    AppConfig cfg;
    cfg.web_ui.show_thinking = true;
    save_config(cfg, path.string());
    EXPECT_TRUE(load_config_from_path(path.string()).web_ui.show_thinking);
    cfg.web_ui.show_thinking = false;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:设置 > 常规 > 输入框「生成首页任务建议」存在 config.json 的 web_ui.home_intent_prompts。
// 期望:默认开(与加开关之前一致);旧配置没有这个键或类型不对按开加载;关掉后写盘并能读回,
// 改回开后这个键不落盘。
TEST(ConfigWebUiPreferencesComposer, HomeIntentPromptsSwitchRoundTrips) {
    EXPECT_TRUE(WebUiPreferencesConfig{}.home_intent_prompts);
    const auto path = temp_config_path("home-intent-switch");
    write_json(path, {{"web_ui", {{"font_size", "large"}, {"home_intent_prompts", "off"}}}});
    EXPECT_TRUE(load_config_from_path(path.string()).web_ui.home_intent_prompts);
    AppConfig cfg;
    cfg.web_ui.home_intent_prompts = false;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_EQ(nlohmann::json::parse(input)["web_ui"]["home_intent_prompts"], false);
    }
    EXPECT_FALSE(load_config_from_path(path.string()).web_ui.home_intent_prompts);
    cfg.web_ui.home_intent_prompts = true;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:设置 > 常规 > 输入框「新会话沿用上次选择的模型」存在 config.json 的 web_ui.new_session_last_model。
// 期望:默认开;旧配置没有这个键或类型不对按开加载;关掉后写盘并能读回,改回开后这个键不落盘。
TEST(ConfigWebUiPreferencesComposer, NewSessionLastModelSwitchRoundTrips) {
    EXPECT_TRUE(WebUiPreferencesConfig{}.new_session_last_model);
    const auto path = temp_config_path("new-session-last-model");
    write_json(path, {{"web_ui", {{"font_size", "large"}, {"new_session_last_model", "off"}}}});
    EXPECT_TRUE(load_config_from_path(path.string()).web_ui.new_session_last_model);
    AppConfig cfg;
    cfg.web_ui.new_session_last_model = false;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_EQ(nlohmann::json::parse(input)["web_ui"]["new_session_last_model"], false);
    }
    EXPECT_FALSE(load_config_from_path(path.string()).web_ui.new_session_last_model);
    cfg.web_ui.new_session_last_model = true;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:设置 > 常规 > 侧边聊天保留时间(半小时 / 一天 / 永久)存在 config.json 的 web_ui 里。
// 期望:默认半小时(30m),与加三档选择之前的默认分钟数一致;旧配置没有这个键、值不认识
// 或类型不对时按默认加载,不影响同段其他设置;校验函数只认 30m / 1d / forever。
TEST(ConfigWebUiPreferencesSideChat, RetentionDefaultsToHalfHourAndIgnoresInvalidValues) {
    EXPECT_EQ(WebUiPreferencesConfig{}.side_chat_retention, "30m");
    for (const char* valid : {"30m", "1d", "forever"})
        EXPECT_TRUE(is_valid_web_ui_side_chat_retention(valid)) << valid;
    for (const char* invalid : {"", "30", "1D", "Forever", "1h", "permanent"})
        EXPECT_FALSE(is_valid_web_ui_side_chat_retention(invalid)) << invalid;

    const auto path = temp_config_path("side-chat-retention-default");
    for (const auto& value : {nlohmann::json{{"font_size", "large"}},
                              nlohmann::json{{"font_size", "large"}, {"side_chat_retention", "week"}},
                              nlohmann::json{{"font_size", "large"}, {"side_chat_retention", 30}}}) {
        write_json(path, {{"web_ui", value}});
        const auto loaded = load_config_from_path(path.string());
        EXPECT_EQ(loaded.web_ui.side_chat_retention, "30m") << value.dump();
        EXPECT_EQ(loaded.web_ui.font_size, "large") << value.dump();
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:用户把侧边聊天保留时间改成一天、再改成永久,最后改回半小时。
// 期望:非默认值写进 config.json 并能读回(桌面版每次启动端口都变,浏览器本地存储留不住,
// 只能靠这里跨重启保留);改回默认后这个键不落盘。
TEST(ConfigWebUiPreferencesSideChat, NonDefaultRetentionRoundTripsAndDefaultIsOmitted) {
    const auto path = temp_config_path("side-chat-retention-roundtrip");
    AppConfig cfg;
    for (const char* value : {"1d", "forever"}) {
        cfg.web_ui.side_chat_retention = value;
        save_config(cfg, path.string());
        {
            std::ifstream input(path);
            EXPECT_EQ(nlohmann::json::parse(input)["web_ui"]["side_chat_retention"], value);
        }
        EXPECT_EQ(load_config_from_path(path.string()).web_ui.side_chat_retention, value);
    }
    cfg.web_ui.side_chat_retention = "30m";
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:设置 > 外观 > 首页「标题」的两段文字(web_ui.home_title_no_workspace / home_title_workspace)。
// 期望:默认空串(= 内置的「我们该做什么？」两句,随界面语言翻译)且不落盘;写进去的中文能原样读回;
// 校验只放行 UTF-8、无控制字符、不超过 100 个字符(按码点数,不按字节),所以 100 个汉字可以、101 个不行;
// 配置文件里带换行或超长的值整项按空串加载,不影响同段的其它外观设置。
TEST(ConfigWebUiPreferencesHomeTitle, EmptyByDefaultAndRoundTripsCustomText) {
    EXPECT_TRUE(WebUiPreferencesConfig{}.home_title_no_workspace.empty());
    EXPECT_TRUE(WebUiPreferencesConfig{}.home_title_workspace.empty());

    std::string hundred_han;
    for (int i = 0; i < 100; ++i) hundred_han += "\xe5\xa5\xbd";
    EXPECT_TRUE(is_valid_web_ui_home_title(""));
    EXPECT_TRUE(is_valid_web_ui_home_title(hundred_han));
    EXPECT_FALSE(is_valid_web_ui_home_title(hundred_han + "\xe5\xa5\xbd"));
    EXPECT_FALSE(is_valid_web_ui_home_title("line\nbreak"));
    EXPECT_FALSE(is_valid_web_ui_home_title("tab\there"));
    EXPECT_FALSE(is_valid_web_ui_home_title(std::string("bad\xff")));

    const auto path = temp_config_path("home-title");
    AppConfig cfg;
    cfg.web_ui.home_title_no_workspace = "\xe4\xbb\x8a\xe5\xa4\xa9\xe5\x81\x9a\xe4\xbb\x80\xe4\xb9\x88";
    cfg.web_ui.home_title_workspace = "{workspace} \xe9\x87\x8c\xe5\x81\x9a\xe4\xbb\x80\xe4\xb9\x88";
    save_config(cfg, path.string());
    auto loaded = load_config_from_path(path.string());
    EXPECT_EQ(loaded.web_ui.home_title_no_workspace, cfg.web_ui.home_title_no_workspace);
    EXPECT_EQ(loaded.web_ui.home_title_workspace, cfg.web_ui.home_title_workspace);

    cfg.web_ui.home_title_no_workspace.clear();
    cfg.web_ui.home_title_workspace.clear();
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    write_json(path, {{"web_ui", {{"font_size", "large"},
                                  {"home_title_no_workspace", "a\nb"},
                                  {"home_title_workspace", hundred_han + "x"}}}});
    loaded = load_config_from_path(path.string());
    EXPECT_TRUE(loaded.web_ui.home_title_no_workspace.empty());
    EXPECT_TRUE(loaded.web_ui.home_title_workspace.empty());
    EXPECT_EQ(loaded.web_ui.font_size, "large");
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:设置 > 外观 > 首页「图标」选了「无」(web_ui.home_icon_hidden),首页标题上方不画图标。
// 期望:默认 false 且不落盘;true 写进去能读回;值不是布尔时按 false 加载,不影响同段的其它外观设置。
TEST(ConfigWebUiPreferencesHomeIcon, HiddenFlagDefaultsOffAndRoundTrips) {
    EXPECT_FALSE(WebUiPreferencesConfig{}.home_icon_hidden);
    const auto path = temp_config_path("home-icon");
    AppConfig cfg;
    cfg.web_ui.home_icon_hidden = true;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_EQ(nlohmann::json::parse(input)["web_ui"]["home_icon_hidden"], true);
    }
    EXPECT_TRUE(load_config_from_path(path.string()).web_ui.home_icon_hidden);
    cfg.web_ui.home_icon_hidden = false;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    write_json(path, {{"web_ui", {{"font_size", "large"}, {"home_icon_hidden", "yes"}}}});
    const auto loaded = load_config_from_path(path.string());
    EXPECT_FALSE(loaded.web_ui.home_icon_hidden);
    EXPECT_EQ(loaded.web_ui.font_size, "large");
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 场景:设置 > 外观 > 首页「图标」选了自己的图,把尺寸改成 96px、裁切改成圆形(web_ui.home_icon_size /
// home_icon_shape)。
// 期望:默认 48 / fit 且不落盘;改过的值写进去能读回;尺寸越界(23、161)、是小数或字符串、形状不认识时
// 按默认加载,不影响同段的其它外观设置;validate_config 对越界值报错。
TEST(ConfigWebUiPreferencesHomeIcon, SizeAndShapeDefaultAndRoundTrip) {
    EXPECT_EQ(WebUiPreferencesConfig{}.home_icon_size, 48);
    EXPECT_EQ(WebUiPreferencesConfig{}.home_icon_shape, "fit");
    const auto path = temp_config_path("home-icon-style");
    AppConfig cfg;
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        EXPECT_FALSE(nlohmann::json::parse(input).contains("web_ui"));
    }
    cfg.web_ui.home_icon_size = 96;
    cfg.web_ui.home_icon_shape = "circle";
    save_config(cfg, path.string());
    {
        std::ifstream input(path);
        const auto saved = nlohmann::json::parse(input)["web_ui"];
        EXPECT_EQ(saved["home_icon_size"], 96);
        EXPECT_EQ(saved["home_icon_shape"], "circle");
    }
    auto loaded = load_config_from_path(path.string());
    EXPECT_EQ(loaded.web_ui.home_icon_size, 96);
    EXPECT_EQ(loaded.web_ui.home_icon_shape, "circle");
    for (const auto& bad_size : {nlohmann::json(23), nlohmann::json(161), nlohmann::json(64.5), nlohmann::json("64")}) {
        write_json(path, {{"web_ui", {{"font_size", "large"}, {"home_icon_size", bad_size}, {"home_icon_shape", "star"}}}});
        loaded = load_config_from_path(path.string());
        EXPECT_EQ(loaded.web_ui.home_icon_size, 48) << bad_size.dump();
        EXPECT_EQ(loaded.web_ui.home_icon_shape, "fit");
        EXPECT_EQ(loaded.web_ui.font_size, "large");
    }
    AppConfig invalid;
    invalid.web_ui.home_icon_size = 200;
    invalid.web_ui.home_icon_shape = "star";
    const auto errors = validate_config(invalid);
    EXPECT_NE(std::find_if(errors.begin(), errors.end(), [](const std::string& e) {
        return e.find("home_icon_size") != std::string::npos;
    }), errors.end());
    EXPECT_NE(std::find_if(errors.begin(), errors.end(), [](const std::string& e) {
        return e.find("home_icon_shape") != std::string::npos;
    }), errors.end());
    std::error_code ec;
    std::filesystem::remove(path, ec);
}
