#include "desktop/linux_web_engine_policy.hpp"

#include <gtest/gtest.h>

namespace acecode::desktop {
namespace {

TEST(LinuxWebEnginePolicyTest, UnknownValuesMeanAuto) {
    EXPECT_EQ(parse_linux_web_engine("auto"), LinuxWebEngine::Auto);
    EXPECT_EQ(parse_linux_web_engine("chromium"), LinuxWebEngine::Chromium);
    EXPECT_EQ(parse_linux_web_engine("webkitgtk"), LinuxWebEngine::WebKitGtk);
    EXPECT_EQ(parse_linux_web_engine(""), LinuxWebEngine::Auto);
    EXPECT_EQ(parse_linux_web_engine("Chromium "), LinuxWebEngine::Auto);
}

TEST(LinuxWebEnginePolicyTest, EnvironmentOverridesConfiguration) {
    EXPECT_EQ(effective_linux_web_engine("webkitgtk", ""), LinuxWebEngine::WebKitGtk);
    EXPECT_EQ(effective_linux_web_engine("chromium", "webkitgtk"), LinuxWebEngine::WebKitGtk);
    EXPECT_EQ(effective_linux_web_engine("webkitgtk", "chromium"), LinuxWebEngine::Chromium);
}

TEST(LinuxWebEnginePolicyTest, TooOldBrowserIsRetriedOnlyAfterItChanged) {
    const ChromiumExecutable browser{"/usr/share/browser/browser", 1000, 2000};
    nlohmann::json state = {{"other", true}};
    EXPECT_FALSE(is_known_too_old_chromium(state, browser));

    remember_too_old_chromium(state, browser, "Browser/93.0.4577.63");
    EXPECT_TRUE(is_known_too_old_chromium(state, browser));
    EXPECT_EQ(state.at("other"), true);

    auto updated = browser;
    updated.size = 1001;
    EXPECT_FALSE(is_known_too_old_chromium(state, updated));
    updated = browser;
    updated.modified_at = 2001;
    EXPECT_FALSE(is_known_too_old_chromium(state, updated));
    updated = browser;
    updated.path = "/usr/bin/chromium";
    EXPECT_FALSE(is_known_too_old_chromium(state, updated));
}

TEST(LinuxWebEnginePolicyTest, VerdictFromHigherMinimumDoesNotCount) {
    const ChromiumExecutable browser{"/usr/bin/chromium", 1000, 2000};
    nlohmann::json state;
    remember_too_old_chromium(state, browser, "Chrome/110.0.0.0");
    auto& entry = state[kChromiumTooOldStateKey][browser.path];
    entry["minimum"] = kMinimumChromiumVersion + 1;
    EXPECT_FALSE(is_known_too_old_chromium(state, browser));
    entry["minimum"] = kMinimumChromiumVersion - 1;
    EXPECT_TRUE(is_known_too_old_chromium(state, browser));
}

TEST(LinuxWebEnginePolicyTest, DamagedStateIsIgnoredAndReplaced) {
    const ChromiumExecutable browser{"/usr/bin/chromium", 1000, 2000};
    for (nlohmann::json value : {nlohmann::json(true), nlohmann::json::array(),
                                 nlohmann::json{{browser.path, "old"}},
                                 nlohmann::json{{browser.path, {{"size", "1000"}}}}}) {
        nlohmann::json state;
        state[kChromiumTooOldStateKey] = value;
        EXPECT_FALSE(is_known_too_old_chromium(state, browser));
        remember_too_old_chromium(state, browser, "Chrome/93.0.0.0");
        EXPECT_TRUE(is_known_too_old_chromium(state, browser));
    }
}

} // namespace
} // namespace acecode::desktop
