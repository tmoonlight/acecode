// 覆盖 image::fit_image_for_channel(消息通道的图片消息,docs/channel-platform-plugin.md 的 image 卡片):
// 图片以 base64 发给 IM,base64 后不超过上限(默认 300 KB,config channel_images.max_base64_bytes)。
//   1. 本来就在上限内的 PNG / JPEG 原样发
//   2. 渲染出来的图先裁掉四周的空白
//   3. 截图类(颜色少)超限时先减色成调色板 PNG,尺寸不变
//   4. 照片类(颜色多)先 JPEG,再降分辨率;结果一定不超过上限
//   5. 压到最小仍超限时报失败(调用方发兜底文字)
// 测试图片用 PPM(stb 可解码),全部在内存里生成。

#include <gtest/gtest.h>

#include "image/channel_image.hpp"
#include "image/image_processor.hpp"

#include <cstdint>
#include <random>
#include <string>

namespace {

using acecode::image::ChannelImageOptions;
using acecode::image::base64_encoded_size;
using acecode::image::fit_image_for_channel;

std::string ppm_header(int width, int height) {
    return "P6\n" + std::to_string(width) + " " + std::to_string(height) + "\n255\n";
}

// 截图类:白底上几个带渐变边缘的色块(抗锯齿那样的过渡色),颜色种类多但大块同色。
std::string diagram_ppm(int width, int height, int border = 0) {
    std::string bytes = ppm_header(width, height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            unsigned char r = 255, g = 255, b = 255;
            const bool inside = x >= border && y >= border && x < width - border && y < height - border;
            if (inside && ((x / 90 + y / 70) % 3 == 0)) {
                const int edge = (x % 90) < 6 ? (x % 90) * 40 : 255;
                r = static_cast<unsigned char>(40 + (edge & 0x7F));
                g = static_cast<unsigned char>(110 + (y % 70));
                b = 210;
            }
            if (inside && (x * 7 + y * 3) % 97 == 0) r = g = b = 30;  // 散落的细线
            bytes.push_back(static_cast<char>(r));
            bytes.push_back(static_cast<char>(g));
            bytes.push_back(static_cast<char>(b));
        }
    }
    return bytes;
}

// 照片类:随机噪点,任何无损编码都压不小。
std::string noise_ppm(int width, int height) {
    std::string bytes = ppm_header(width, height);
    std::mt19937 rng(7);
    for (int i = 0; i < width * height * 3; ++i) bytes.push_back(static_cast<char>(rng() & 0xFF));
    return bytes;
}

// 场景:base64 长度的换算。期望:每 3 字节变 4 个字符,不足 3 字节按 4 个字符计。
TEST(ChannelImage, Base64SizeMatchesTheEncoding) {
    EXPECT_EQ(base64_encoded_size(0), 0u);
    EXPECT_EQ(base64_encoded_size(1), 4u);
    EXPECT_EQ(base64_encoded_size(3), 4u);
    EXPECT_EQ(base64_encoded_size(300), 400u);
}

// 场景:一张小图,编码后远小于上限。期望:转成 PNG 发出(不认识的格式不原样发),第一步就够了。
TEST(ChannelImage, SmallImagesNeedOnlyPng) {
    const auto result = fit_image_for_channel(diagram_ppm(120, 80), "image/x-portable-pixmap");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.mime_type, "image/png");
    EXPECT_EQ(result.step, "png");
    EXPECT_EQ(result.width, 120);
}

// 场景:渲染出来的图四周有一大圈白边(截图窗口比图大)。
// 期望:裁掉白边,四周只留 margin 像素,图本身不缩放。
TEST(ChannelImage, RenderedFiguresLoseTheirBlankBorder) {
    ChannelImageOptions options;
    options.trim_border = true;
    options.border_margin = 10;
    const auto result = fit_image_for_channel(diagram_ppm(600, 400, 150), "image/x-portable-pixmap", options);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_LE(result.width, 600 - 2 * 150 + 2 * 10);
    EXPECT_GE(result.width, 600 - 2 * 150 - 2);
}

// 场景:浏览器截出来的图整张都是白色(图没画出来)。
// 期望:渲染图(trim_border)按失败返回、带原因,由调用方退回文字;普通附件图不受这条影响。
// 回归:曾把一张 1520x4800 的白图当成功发到 IM 里。
TEST(ChannelImage, BlankRenderedFiguresAreRejected) {
    acecode::image::RgbaImage blank;
    blank.width = 300;
    blank.height = 200;
    blank.pixels.assign(static_cast<std::size_t>(300) * 200 * 4u, 255);
    EXPECT_TRUE(acecode::image::is_blank_image(blank));
    std::string ppm = ppm_header(300, 200) + std::string(static_cast<std::size_t>(300) * 200 * 3u, '\xff');
    ChannelImageOptions rendered;
    rendered.trim_border = true;
    const auto result = fit_image_for_channel(ppm, "image/x-portable-pixmap", rendered);
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.error.empty());
    EXPECT_TRUE(fit_image_for_channel(ppm, "image/x-portable-pixmap").ok);
}

// 截图类的 RGBA:白底、几块纯色、散落的几种灰点(像文字的笔画),颜色不多但真彩 PNG 不小。
acecode::image::RgbaImage diagram_rgba(int width, int height) {
    acecode::image::RgbaImage image;
    image.width = width;
    image.height = height;
    std::mt19937 rng(11);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            unsigned char r = 255, g = 255, b = 255;
            if ((x / 120 + y / 90) % 3 == 0) {
                r = 70;
                g = 130;
                b = 220;
            }
            if (rng() % 100 < 6) r = g = b = static_cast<unsigned char>(40 + (rng() % 8) * 25);
            image.pixels.insert(image.pixels.end(), {r, g, b, 255});
        }
    }
    return image;
}

std::string to_ppm(const acecode::image::RgbaImage& image) {
    std::string bytes = ppm_header(image.width, image.height);
    for (std::size_t i = 0; i < image.pixels.size(); i += 4)
        bytes.append(reinterpret_cast<const char*>(&image.pixels[i]), 3);
    return bytes;
}

// 场景:一张截图类图片,真彩 PNG 比上限大一点,减到 256 色的调色板 PNG 放得下。
// 期望:用调色板 PNG(IHDR 的颜色类型是 3),尺寸不变,不先降分辨率或改 JPEG。
TEST(ChannelImage, DiagramsAreReducedToAPaletteBeforeShrinking) {
    const auto image = diagram_rgba(900, 700);
    const auto ppm = to_ppm(image);
    ChannelImageOptions generous;
    generous.max_base64_bytes = 20u * 1024u * 1024u;
    const auto png = fit_image_for_channel(ppm, "image/x-portable-pixmap", generous);
    ASSERT_TRUE(png.ok);
    ASSERT_EQ(png.step, "png");
    const auto palette = acecode::image::encode_palette_png(image, 256);
    ASSERT_LT(palette.size(), png.bytes.size());
    ASSERT_GT(base64_encoded_size(palette.size()), 20u * 1024u);  // 高于上限的下限,下面的上限才生效
    ChannelImageOptions options;
    options.max_base64_bytes = base64_encoded_size(palette.size()) + 64;
    ASSERT_GT(base64_encoded_size(png.bytes.size()), options.max_base64_bytes);
    const auto result = fit_image_for_channel(ppm, "image/x-portable-pixmap", options);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.step, "palette-256");
    EXPECT_EQ(result.width, 900);
    EXPECT_LE(base64_encoded_size(result.bytes.size()), options.max_base64_bytes);
    ASSERT_GT(result.bytes.size(), 26u);
    EXPECT_EQ(static_cast<unsigned char>(result.bytes[25]), 3u);  // 8 位调色板
    const auto info = acecode::image::probe_image_info(result.bytes);
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->width, 900);
    EXPECT_EQ(info->height, 700);
}

// 场景:一张照片类图片(噪点),上限 150 KB。
// 期望:换成 JPEG 并降分辨率,base64 一定不超过上限,长边不小于 480。
TEST(ChannelImage, PhotosBecomeSmallerJpegs) {
    ChannelImageOptions options;
    options.max_base64_bytes = 150 * 1024;
    const auto result = fit_image_for_channel(noise_ppm(1200, 900), "image/x-portable-pixmap", options);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.mime_type, "image/jpeg");
    EXPECT_LE(base64_encoded_size(result.bytes.size()), options.max_base64_bytes);
    EXPECT_LT(result.width, 1200);
    EXPECT_GE(std::max(result.width, result.height), 480);
}

// 场景:2 倍截图(scale_hint = 2),原尺寸放不下。期望:缩小时不会比原图大,结果不超过上限。
TEST(ChannelImage, DoubleScaleScreenshotsStayWithinTheLimit) {
    ChannelImageOptions options;
    options.max_base64_bytes = 200 * 1024;
    options.scale_hint = 2.0;
    const auto result = fit_image_for_channel(noise_ppm(480, 360), "image/x-portable-pixmap", options);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_LE(base64_encoded_size(result.bytes.size()), options.max_base64_bytes);
    EXPECT_LE(result.width, 480);
}

// 场景:照片类大图,上限只有最低的 16 KB。期望:压到长边 480 仍超限,报失败。
TEST(ChannelImage, ImpossibleLimitsFail) {
    ChannelImageOptions options;
    options.max_base64_bytes = 1;  // 低于下限时按 16 KB
    const auto result = fit_image_for_channel(noise_ppm(1600, 1600), "image/x-portable-pixmap", options);
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.error.empty());
}

} // namespace
