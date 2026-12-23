#include "computer_use/native_backend.hpp"
#include "computer_use/availability.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#if defined(__linux__) && defined(ACECODE_HAS_COMPUTER_USE_LINUX)
#include "computer_use/linux_native.hpp"

// 触发场景:请求不是对象、动作名未知,或拿着伪造的观察编号要求点击。
// 期望行为:逐一拒绝并给出对应错误码,不向桌面发送任何输入;重复释放始终成功。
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

// 触发场景:设置页查询可用状态,机器可能没有图形桌面(CI)。
// 期望行为:能找到 helper、不弹授权;没就绪时必须带错误码,供页面说明原因。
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

// 触发场景:XDG 应用目录里有两个普通的 .desktop 文件,Exec 都只写了一个可执行文件。
// 期望行为:两个应用都列出来(回归:求值顺序曾把 map 的键提前移空,所有条目挤在同一个空键上)。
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

    // 触发场景:Exec 经 env 包装、带固定参数,或指向靠启动名区分应用的多用途程序
    // (Ubuntu 的 /snap/bin/firefox 是指向 /usr/bin/snap 的链接)。
    // 期望行为:各自单独列出,用 .desktop 文件名作标识,按这个标识启动时执行条目自己的完整命令。
    // 回归:旧实现只认解析后的可执行文件,它们全挤成 /usr/bin/env 一条,「启动 Firefox」只会空跑一次 env。
    const auto marker = root / "marker";
    const auto launcher = root / "launcher.sh";
    {
        std::ofstream script(launcher);
        script << "#!/bin/sh\necho \"$(basename \"$0\") $*\" >> \"" << marker.string() << "\"\n";
    }
    std::filesystem::permissions(launcher, std::filesystem::perms::owner_all);
    const auto alias = root / "gamma-app";
    std::filesystem::create_symlink(launcher, alias);
    write_entry("gamma.desktop", "Gamma Test", (alias.string() + " %u").c_str());
    write_entry("delta.desktop", "Delta Test", ("env ACECODE_X=1 " + launcher.string() + " --writer %U").c_str());
    std::string gamma_id, delta_id;
    const auto wrapped = list_apps_from_windows({})["apps"];
    for (const auto& app : wrapped) {
        if (app.value("displayName", std::string{}) == "Gamma Test") gamma_id = app.value("id", std::string{});
        if (app.value("displayName", std::string{}) == "Delta Test") delta_id = app.value("id", std::string{});
    }
    EXPECT_EQ(gamma_id, "gamma.desktop");
    EXPECT_EQ(delta_id, "delta.desktop");
    const auto launched = [&](const std::string& app) {
        std::filesystem::remove(marker);
        launch_app_desktop(app, false);
        // 启动是异步的,最多等 5 秒;正常几毫秒就写完。
        for (int i = 0; i < 500; ++i) {
            std::ifstream input(marker);
            std::string line;
            if (std::getline(input, line) && !input.eof()) return line;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return std::string("not started");
    };
    EXPECT_EQ(launched("gamma.desktop"), "gamma-app ");
    EXPECT_EQ(launched("delta.desktop"), "launcher.sh --writer");
    EXPECT_EQ(launched(alias.string()), "gamma-app ");
    // 只接受已安装的条目和绝对路径,不能借标识带进参数或相对路径。
    for (const auto* rejected : {"missing.desktop", "gamma.desktop --flag", "gamma-app", "../gamma.desktop", ""})
        EXPECT_THROW(launch_app_desktop(rejected, false), Error) << rejected;
    std::filesystem::remove_all(root);
}
#endif
#if defined(__linux__) && defined(ACECODE_HAS_COMPUTER_USE_LINUX)
// 触发场景:窗口比截图上限大,或左上角在负坐标(副屏在左侧)。
// 期望行为:最长边缩到 2560 像素(模型看图的上限),元素位置换算成截图像素;非法 UTF-8 标题替换成问号。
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
