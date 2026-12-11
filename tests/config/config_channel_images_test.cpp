// 覆盖 src/base/config/channel_images_config.cpp:消息通道图片消息的全局参数(config.json channel_images)。
//   - max_base64_bytes:图片 base64 后的上限,默认 300 KB,夹在 16 KB 到 20 MB 之间
//   - browser:把 visual / mermaid 图画成图片用的浏览器,空 = 自动找
// 写回时只写非默认项。

#include <gtest/gtest.h>

#include "config/config.hpp"

#include <nlohmann/json.hpp>

using namespace acecode;

// 场景:config.json 没有 channel_images 段。期望:上限 300 KB、自动找浏览器,写回为空对象。
TEST(ConfigChannelImages, DefaultsAre300KbAndAutoBrowser) {
    ChannelImagesConfig cfg;
    EXPECT_EQ(cfg.max_base64_bytes, 300u * 1024u);
    EXPECT_TRUE(cfg.browser.empty());
    EXPECT_TRUE(channel_images_config_to_json(cfg).empty());
}

// 场景:用户把上限调到 100 KB 并指定浏览器;另一份配置写了 1 字节和一个过大的值。
// 期望:前者原样生效并能写回;过小 / 过大的值夹到 16 KB / 20 MB。
TEST(ConfigChannelImages, LoadsOverridesAndClamps) {
    ChannelImagesConfig cfg;
    load_channel_images_config_json({{"max_base64_bytes", 102400}, {"browser", "C:/Chrome/chrome.exe"}}, cfg);
    EXPECT_EQ(cfg.max_base64_bytes, 102400u);
    EXPECT_EQ(cfg.browser, "C:/Chrome/chrome.exe");
    const auto j = channel_images_config_to_json(cfg);
    EXPECT_EQ(j.value("max_base64_bytes", 0), 102400);
    EXPECT_EQ(j.value("browser", ""), "C:/Chrome/chrome.exe");

    ChannelImagesConfig small;
    load_channel_images_config_json({{"max_base64_bytes", 1}}, small);
    EXPECT_EQ(small.max_base64_bytes, 16u * 1024u);
    ChannelImagesConfig big;
    load_channel_images_config_json({{"max_base64_bytes", 999999999999LL}}, big);
    EXPECT_EQ(big.max_base64_bytes, 20u * 1024u * 1024u);
}
