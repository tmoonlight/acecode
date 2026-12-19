#include "computer_use/native_backend.hpp"
#include "computer_use/availability.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>

#if defined(__linux__) && defined(ACECODE_HAS_COMPUTER_USE_LINUX)
#include "computer_use/linux_native.hpp"

TEST(ComputerUseLinuxNative, RejectsMalformedAndUnobservedRequestsWithoutInput) {
    using namespace acecode::computer_use;
    NativeBackend backend;
    const auto non_object = backend.dispatch(nlohmann::json::array());
    EXPECT_FALSE(non_object["success"].get<bool>());
    EXPECT_EQ(non_object["error"], "invalid_argument");
    const auto unknown = backend.dispatch({{"action", "not_an_action"}});
    EXPECT_FALSE(unknown["success"].get<bool>());
    EXPECT_EQ(unknown["error"], "unsupported_action");
    const auto forged = backend.dispatch({{"action", "click"}, {"window", 1},
        {"observation_id", "forged"}, {"x", 1}, {"y", 1}});
    EXPECT_FALSE(forged["success"].get<bool>());
    EXPECT_EQ(forged["error"], "stale_observation");
    EXPECT_TRUE(backend.dispatch({{"action", "release"}})["success"].get<bool>());
    EXPECT_TRUE(backend.dispatch({{"action", "release"}})["success"].get<bool>());
}

TEST(ComputerUseLinuxAvailability, ProbesHelperWithoutRequestingPermissionsOrFailingOffline) {
    using namespace acecode::computer_use;
    const auto avail = availability();
    EXPECT_TRUE(avail.value("supported", false));
    EXPECT_TRUE(avail.value("helper_available", false));
    EXPECT_EQ(avail.value("accessibility", std::string()), "not_required");
    EXPECT_EQ(avail.value("screen_recording", std::string()), "not_required");
    EXPECT_TRUE(avail.contains("display_server"));
    EXPECT_TRUE(avail["ready"].is_boolean());
    if (!avail["ready"].get<bool>())
        EXPECT_TRUE(avail.contains("error"));
    if (avail["ready"].get<bool>() && avail.value("display_server", std::string{}) == "wayland")
        EXPECT_TRUE(avail.contains("backend"));
}

TEST(ComputerUseLinuxApps, DiscoversAllInstalledDesktopEntries) {
    using namespace acecode::computer_use::linux_x11;
    const auto root = std::filesystem::path(testing::TempDir()) / "acecode-cu-apps-test";
    std::filesystem::remove_all(root);
    const auto applications = root / "share" / "applications";
    const auto home = root / "home";
    std::filesystem::create_directories(applications);
    std::filesystem::create_directories(home);
    const auto write_entry = [&](const char* file, const char* name, const char* exec) {
        std::ofstream output(applications / file);
        output << "[Desktop Entry]\nType=Application\nName=" << name << "\nExec=" << exec << "\nTerminal=false\n";
    };
    write_entry("alpha.desktop", "Alpha Test", "/bin/sh");
    write_entry("beta.desktop", "Beta Test", "/bin/cat");
    struct EnvironmentGuard {
        std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
        std::string data_home = std::getenv("XDG_DATA_HOME") ? std::getenv("XDG_DATA_HOME") : "";
        std::string data_dirs = std::getenv("XDG_DATA_DIRS") ? std::getenv("XDG_DATA_DIRS") : "";
        ~EnvironmentGuard() {
            setenv("HOME", home.c_str(), 1);
            if (data_home.empty()) unsetenv("XDG_DATA_HOME"); else setenv("XDG_DATA_HOME", data_home.c_str(), 1);
            if (data_dirs.empty()) unsetenv("XDG_DATA_DIRS"); else setenv("XDG_DATA_DIRS", data_dirs.c_str(), 1);
        }
    } guard;
    setenv("HOME", home.c_str(), 1);
    setenv("XDG_DATA_HOME", (root / "share").c_str(), 1);
    setenv("XDG_DATA_DIRS", (root / "empty").c_str(), 1);
    const auto apps = list_apps_from_windows({})["apps"];
    bool alpha = false, beta = false;
    for (const auto& app : apps) {
        if (app.value("displayName", std::string{}) == "Alpha Test") alpha = true;
        if (app.value("displayName", std::string{}) == "Beta Test") beta = true;
    }
    EXPECT_TRUE(alpha);
    EXPECT_TRUE(beta);
    std::filesystem::remove_all(root);
}
#endif
#if defined(__linux__) && defined(ACECODE_HAS_COMPUTER_USE_LINUX)
TEST(ComputerUseLinuxGeometry, ScalesLongestSideAndMapsElementBounds) {
    using namespace acecode::computer_use;
    const auto large = linux_x11::image_size(3000, 2000);
    EXPECT_EQ(large.first, 2560);
    EXPECT_EQ(large.second, 1707);
    const auto small = linux_x11::image_size(320, 200);
    EXPECT_EQ(small.first, 320);
    EXPECT_EQ(small.second, 200);
    linux_x11::Surface surface;
    surface.window.rect = {-100, 50, 300, 250};
    surface.width = 200;
    surface.height = 100;
    const auto geometry = linux_x11::geometry_json(surface);
    EXPECT_EQ(geometry["native_width"], 400);
    EXPECT_EQ(geometry["native_height"], 200);
    EXPECT_EQ(geometry["originX"], -100);
    EXPECT_EQ(geometry["originY"], 50);
    EXPECT_DOUBLE_EQ(geometry["scaleX"].get<double>(), 2.0);
    const auto bounds = linux_x11::element_bounds_json({0, 50, 100, 100}, surface);
    EXPECT_DOUBLE_EQ(bounds["x"].get<double>(), 50.0);
    EXPECT_DOUBLE_EQ(bounds["width"].get<double>(), 50.0);
    EXPECT_EQ(linux_x11::clean_utf8(std::string{"ok\xff"}), "ok?");
}
#endif
