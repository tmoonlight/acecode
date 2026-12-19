#pragma once

// 发往 IM 的图片(消息通道的 image 卡片,docs/channel-platform-plugin.md「Rich messages」):
// 图片以 base64 放进消息,base64 之后的大小有上限(默认 300 KB,config channel_images.max_base64_bytes)。
// 超过上限时按顺序尝试,每一步够小就停:
//   1. 裁掉四周与背景同色的空白(渲染出来的图);
//   2. 当前尺寸下:截图类(颜色少)先 PNG,再减色成调色板 PNG(256 / 64 色),再 JPEG;
//      照片类(颜色多)先 JPEG 再调色板;
//   3. 降分辨率:2 倍截图先回到 1 倍,之后每次缩到 3/4,长边不小于 min_long_side;
//   4. 最小尺寸下再试 16 色与更低的 JPEG 质量。
// 都超过上限时返回失败(调用方发兜底文字)。纯函数,不写日志。

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace acecode::image {

inline constexpr std::size_t kDefaultChannelImageBase64Bytes = 300u * 1024u;
inline constexpr std::size_t kMinChannelImageBase64Bytes = 16u * 1024u;

// n 字节原始数据 base64 编码后的长度(带填充)。
std::size_t base64_encoded_size(std::size_t raw_bytes);

struct RgbaImage {
    std::vector<unsigned char> pixels;  // RGBA,逐行
    int width = 0;
    int height = 0;
};

struct ChannelImageOptions {
    std::size_t max_base64_bytes = kDefaultChannelImageBase64Bytes;
    bool trim_border = false;  // 渲染出来的图:先裁空白边
    int border_margin = 16;    // 裁边后四周留下的像素
    double scale_hint = 1.0;   // 渲染时的设备缩放(2 = 2 倍截图),缩小时先回到 1 倍
    int min_long_side = 480;
};

struct ChannelImage {
    bool ok = false;
    std::string bytes;
    std::string mime_type;
    int width = 0;
    int height = 0;
    std::string step;   // 最后用的是哪一步:original / png / palette-256 / jpeg-85 …(日志与测试用)
    std::string error;
};

ChannelImage fit_image_for_channel(std::string_view bytes, std::string_view mime_type,
                                   const ChannelImageOptions& options = {});

// 原样把 RGBA 像素编码成 PNG(不缩放、不调色)。
std::string encode_png_rgba(const RgbaImage& image);

// 以下是上面用到的几步,单独露出来便于测试。
// 裁掉四周与左上角像素同色(每个通道差不超过 tolerance)的行列,四周再留 margin 像素(不超出原图)。
RgbaImage trim_uniform_border(const RgbaImage& image, int margin, int tolerance = 6);
// 整张图都是同一种颜色(允许 tolerance 以内的差别)。
bool is_blank_image(const RgbaImage& image, int tolerance = 6);
// 中位切分把颜色减到最多 max_colors 种,编码成 8 位调色板 PNG(透明像素先叠到白底上)。
std::string encode_palette_png(const RgbaImage& image, int max_colors);
// 颜色多到像照片(按每通道 5 位统计超过 limit 种)。
bool looks_photographic(const RgbaImage& image, std::size_t limit = 2048);

} // namespace acecode::image
