// 覆盖 src/base/config/channels_config.cpp:消息通道的全局设置(config.json channels)。
//   - verbose:true = 每一步的回复都发到通道,默认 false = 每轮只发最后一条
// IM 里的 /verbose 与设置页都经 save_channels_verbose 写盘。

#include <gtest/gtest.h>

#include "config/config.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace acecode;

namespace {

class ConfigChannels : public ::testing::Test {
protected:
    void SetUp() override {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        dir = std::filesystem::temp_directory_path() / ("acecode-config-channels-" + std::to_string(stamp));
        std::filesystem::create_directories(dir);
        path = (dir / "config.json").string();
    }
    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    void write(const nlohmann::json& j) { std::ofstream(path, std::ios::binary) << j.dump(); }
    nlohmann::json read() {
        std::ifstream in(path, std::ios::binary);
        return nlohmann::json::parse(in, nullptr, false);
    }
    std::filesystem::path dir;
    std::string path;
};

} // namespace

// 场景:没有 channels 段;另一份写了错误类型。
// 期望:都是「只发最后一条」,写回时省略默认值。
TEST_F(ConfigChannels, DefaultsToTheFinalReplyOnly) {
    ChannelsConfig cfg;
    EXPECT_FALSE(cfg.verbose);
    EXPECT_TRUE(channels_config_to_json(cfg).empty());
    load_channels_config_json({{"verbose", "on"}}, cfg);
    EXPECT_FALSE(cfg.verbose);
    write({{"channels", nlohmann::json::array()}});
    EXPECT_FALSE(load_config_from_path(path).channels.verbose);
}

// 场景:机主发 /verbose on,之后又 /verbose off;配置文件里还有别的设置。
// 期望:立即写盘并更新内存,重新加载(相当于重启)后仍是开;关掉后回到默认、段落省略;别的设置不丢。
TEST_F(ConfigChannels, SavingPersistsAndKeepsOtherSettings) {
    write({{"web_ui", {{"font_size", "large"}}}});
    AppConfig live = load_config_from_path(path);
    std::string error;
    ASSERT_TRUE(save_channels_verbose(live, true, path, &error)) << error;
    EXPECT_TRUE(live.channels.verbose);
    EXPECT_TRUE(load_config_from_path(path).channels.verbose);
    EXPECT_EQ(read()["web_ui"].value("font_size", ""), "large");
    ASSERT_TRUE(save_channels_verbose(live, false, path, &error)) << error;
    EXPECT_FALSE(load_config_from_path(path).channels.verbose);
    EXPECT_FALSE(read().contains("channels"));
}

// 场景:config.json 的位置被一个同名目录占着(写不进去),机主发 /verbose on。
// 期望:报告失败,内存里的设置不变。
TEST_F(ConfigChannels, FailedSaveKeepsTheCurrentValue) {
    std::filesystem::create_directories(path);
    AppConfig live;
    std::string error;
    EXPECT_FALSE(save_channels_verbose(live, true, path, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(live.channels.verbose);
}

// 场景:用户手改 config.json 后发 /verbose 查看;随后文件写到一半读不出来。
// 期望:读到手改的值;读不出来时保持上一次的值。
TEST_F(ConfigChannels, ReloadFollowsHandEdits) {
    AppConfig live;
    write({{"channels", {{"verbose", true}}}});
    reload_channels_config(live, path);
    EXPECT_TRUE(live.channels.verbose);
    std::ofstream(path, std::ios::binary) << "{ \"channels\": ";
    reload_channels_config(live, path);
    EXPECT_TRUE(live.channels.verbose);
    write(nlohmann::json::object());
    reload_channels_config(live, path);
    EXPECT_FALSE(live.channels.verbose);
}
