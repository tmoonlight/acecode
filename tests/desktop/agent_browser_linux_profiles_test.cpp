#include "desktop/agent_browser_linux_profiles.hpp"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

namespace {

namespace fs = std::filesystem;
using namespace acecode::desktop;

const AgentBrowserCookieStoreKey kShared{};
const AgentBrowserCookieStoreKey kUntilQuit{AgentBrowserCookieStoreKind::UntilQuit, {}};

AgentBrowserCookieStoreKey session(const std::string& id) {
    return {AgentBrowserCookieStoreKind::Session, id};
}

class AgentBrowserLinuxProfilesTest : public testing::Test {
protected:
    void SetUp() override {
        root_ = fs::temp_directory_path() / ("acecode-browser-profiles-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root_ / "Default");
        fs::create_directories(root_ / "Profile 1");
    }
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    void touch(const std::string& directory) {
        fs::create_directories(root_ / directory / "Network");
        std::ofstream(root_ / directory / "Network" / "Cookies") << "secret";
    }
    std::set<std::string> names() const {
        std::set<std::string> result;
        for (const auto& entry : fs::directory_iterator(root_)) {
            result.insert(entry.path().filename().string());
        }
        // 界面自己的身份和用户的其它目录永远不能动。
        EXPECT_EQ(result.erase("Default"), 1u);
        EXPECT_EQ(result.erase("Profile 1"), 1u);
        return result;
    }

    fs::path root_;
};

} // namespace

TEST_F(AgentBrowserLinuxProfilesTest, EachStoreHasItsOwnDirectoryAndKeepsIt) {
    AgentBrowserLinuxProfiles profiles(root_);
    EXPECT_FALSE(profiles.exists(kShared));
    const auto shared = profiles.directory(kShared);
    const auto a = profiles.directory(session("a"));
    const auto b = profiles.directory(session("b"));
    EXPECT_EQ((std::set<std::string>{shared, a, b, profiles.directory(kUntilQuit)}).size(), 4u);
    EXPECT_EQ(profiles.directory(kShared), shared);
    EXPECT_TRUE(profiles.exists(kShared));
    EXPECT_EQ(AgentBrowserLinuxProfiles(root_).directory(session("a")), a) << "after a restart";

    std::ifstream file(root_ / shared / "Preferences");
    const auto preferences = nlohmann::json::parse(file);
    EXPECT_EQ(preferences["devtools"]["preferences"]["currentDockState"], "\"undocked\"");
    EXPECT_EQ(preferences["safebrowsing"]["enabled"], false);
}

TEST_F(AgentBrowserLinuxProfilesTest, ClearedStoreNeverReusesItsDirectoryInTheSameRun) {
    AgentBrowserLinuxProfiles profiles(root_);
    const auto other = profiles.directory(session("a"));
    const auto first = profiles.directory(kShared);
    touch(first);
    profiles.clear(kShared);
    EXPECT_EQ(names(), std::set<std::string>{other});
    EXPECT_FALSE(profiles.exists(kShared));
    const auto second = profiles.directory(kShared);
    EXPECT_NE(second, first);

    // 浏览器收尾时又按原路径写了点东西:不会被当成当前的存储,补清时删掉。
    touch(first);
    EXPECT_EQ(profiles.directory(kShared), second);
    profiles.remove_stale();
    EXPECT_EQ(names(), (std::set<std::string>{other, second}));
}

TEST_F(AgentBrowserLinuxProfilesTest, LeftoversAreRemovedAtStartup) {
    {
        AgentBrowserLinuxProfiles profiles(root_);
        touch(profiles.directory(kUntilQuit));
        const auto first = profiles.directory(kShared);
        profiles.clear(kShared);
        profiles.directory(kShared);
        touch(first);
        touch("acecode-browser-removed-1");
    }
    fs::create_directories(root_ / "acecode-browser-shared-x");
    fs::create_directories(root_ / "acecode-browser-");
    AgentBrowserLinuxProfiles profiles(root_);
    profiles.remove_leftovers();
    EXPECT_EQ(names(), (std::set<std::string>{profiles.directory(kShared),
                                              "acecode-browser-shared-x", "acecode-browser-"}));
}
