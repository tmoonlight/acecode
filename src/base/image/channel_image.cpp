#include "channel_image.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <utility>

#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "stb/stb_image.h"

#define STBI_WRITE_NO_STDIO
#include "stb/stb_image_write.h"

#include "stb/stb_image_resize2.h"

// stb_image_write 的实现(image_processor.cpp)导出了 zlib 压缩,头文件部分没有声明。
extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len, int quality);

namespace acecode::image {
namespace {

void append_bytes(void* context, void* data, int size) {
    if (!context || !data || size <= 0) return;
    static_cast<std::string*>(context)->append(static_cast<const char*>(data), static_cast<std::size_t>(size));
}

bool has_alpha(const RgbaImage& image) {
    for (std::size_t i = 3; i < image.pixels.size(); i += 4)
        if (image.pixels[i] != 255) return true;
    return false;
}

// 透明像素叠到白底上(调色板与 JPEG 都不带透明度)。
RgbaImage flatten_on_white(const RgbaImage& image) {
    RgbaImage out = image;
    for (std::size_t i = 0; i + 3 < out.pixels.size(); i += 4) {
        const unsigned a = out.pixels[i + 3];
        for (int c = 0; c < 3; ++c)
            out.pixels[i + c] = static_cast<unsigned char>((out.pixels[i + c] * a + 255u * (255u - a) + 127u) / 255u);
        out.pixels[i + 3] = 255;
    }
    return out;
}

std::string encode_png_rgba(const RgbaImage& image) {
    std::string out;
    stbi_write_png_to_func(append_bytes, &out, image.width, image.height, 4, image.pixels.data(), image.width * 4);
    return out;
}

std::string encode_jpeg(const RgbaImage& image, int quality) {
    const auto flat = flatten_on_white(image);
    std::string out;
    stbi_write_jpg_to_func(append_bytes, &out, flat.width, flat.height, 4, flat.pixels.data(), quality);
    return out;
}

RgbaImage resize(const RgbaImage& image, int width, int height) {
    RgbaImage out;
    out.width = width;
    out.height = height;
    out.pixels.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u);
    if (!stbir_resize_uint8_srgb(image.pixels.data(), image.width, image.height, 0, out.pixels.data(), width, height, 0,
                                 STBIR_RGBA))
        return {};
    return out;
}

std::uint32_t crc32(const unsigned char* data, std::size_t size, std::uint32_t crc = 0) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (std::size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

void put_u32(std::string& out, std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<char>((value >> shift) & 0xFFu));
}

void put_chunk(std::string& out, const char type[4], const std::string& data) {
    put_u32(out, static_cast<std::uint32_t>(data.size()));
    std::string body(type, 4);
    body += data;
    out += body;
    put_u32(out, crc32(reinterpret_cast<const unsigned char*>(body.data()), body.size()));
}

std::size_t color_key(const unsigned char* p) {
    return (static_cast<std::size_t>(p[0] >> 3) << 10) | (static_cast<std::size_t>(p[1] >> 3) << 5) |
           static_cast<std::size_t>(p[2] >> 3);
}

struct Bin {
    std::uint64_t count = 0;
    std::uint64_t sum[3] = {0, 0, 0};
};

// 一组颜色格子(按每通道 5 位分桶)。
struct Box {
    std::vector<std::size_t> keys;
    std::uint64_t weight = 0;
    int widest = 0;  // 跨度最大的通道
    int span = 0;
};

void measure(Box& box) {
    int lo[3] = {31, 31, 31}, hi[3] = {0, 0, 0};
    for (const auto key : box.keys) {
        const int c[3] = {static_cast<int>((key >> 10) & 31), static_cast<int>((key >> 5) & 31), static_cast<int>(key & 31)};
        for (int i = 0; i < 3; ++i) {
            lo[i] = std::min(lo[i], c[i]);
            hi[i] = std::max(hi[i], c[i]);
        }
    }
    box.span = -1;
    for (int i = 0; i < 3; ++i) {
        if (hi[i] - lo[i] > box.span) {
            box.span = hi[i] - lo[i];
            box.widest = i;
        }
    }
}

int channel_of(std::size_t key, int channel) {
    return static_cast<int>((key >> (10 - channel * 5)) & 31);
}

} // namespace

std::size_t base64_encoded_size(std::size_t raw_bytes) { return ((raw_bytes + 2) / 3) * 4; }

RgbaImage trim_uniform_border(const RgbaImage& image, int margin, int tolerance) {
    if (image.width <= 0 || image.height <= 0 || image.pixels.empty()) return image;
    const unsigned char* bg = image.pixels.data();
    const auto differs = [&](int x, int y) {
        const unsigned char* p = image.pixels.data() + (static_cast<std::size_t>(y) * image.width + x) * 4u;
        for (int c = 0; c < 4; ++c)
            if (std::abs(static_cast<int>(p[c]) - static_cast<int>(bg[c])) > tolerance) return true;
        return false;
    };
    int top = image.height, bottom = -1, left = image.width, right = -1;
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            if (!differs(x, y)) continue;
            top = std::min(top, y);
            bottom = std::max(bottom, y);
            left = std::min(left, x);
            right = std::max(right, x);
        }
    }
    if (bottom < 0) return image;  // 整张都是背景色
    top = std::max(0, top - margin);
    left = std::max(0, left - margin);
    bottom = std::min(image.height - 1, bottom + margin);
    right = std::min(image.width - 1, right + margin);
    RgbaImage out;
    out.width = right - left + 1;
    out.height = bottom - top + 1;
    out.pixels.reserve(static_cast<std::size_t>(out.width) * out.height * 4u);
    for (int y = top; y <= bottom; ++y) {
        const auto* row = image.pixels.data() + (static_cast<std::size_t>(y) * image.width + left) * 4u;
        out.pixels.insert(out.pixels.end(), row, row + static_cast<std::size_t>(out.width) * 4u);
    }
    return out;
}

bool is_blank_image(const RgbaImage& image, int tolerance) {
    if (image.pixels.size() < 4u) return true;
    const unsigned char* bg = image.pixels.data();
    for (std::size_t i = 4; i + 3 < image.pixels.size(); i += 4)
        for (int c = 0; c < 4; ++c)
            if (std::abs(static_cast<int>(image.pixels[i + c]) - static_cast<int>(bg[c])) > tolerance) return false;
    return true;
}

bool looks_photographic(const RgbaImage& image, std::size_t limit) {
    std::vector<bool> seen(32768, false);
    std::size_t distinct = 0;
    for (std::size_t i = 0; i + 3 < image.pixels.size(); i += 4) {
        const auto key = color_key(&image.pixels[i]);
        if (seen[key]) continue;
        seen[key] = true;
        if (++distinct > limit) return true;
    }
    return false;
}

std::string encode_palette_png(const RgbaImage& source, int max_colors) {
    if (source.width <= 0 || source.height <= 0 || max_colors < 2) return {};
    const auto image = flatten_on_white(source);
    std::vector<Bin> bins(32768);
    for (std::size_t i = 0; i + 3 < image.pixels.size(); i += 4) {
        auto& bin = bins[color_key(&image.pixels[i])];
        ++bin.count;
        for (int c = 0; c < 3; ++c) bin.sum[c] += image.pixels[i + c];
    }
    std::vector<Box> boxes(1);
    for (std::size_t key = 0; key < bins.size(); ++key) {
        if (!bins[key].count) continue;
        boxes[0].keys.push_back(key);
        boxes[0].weight += bins[key].count;
    }
    measure(boxes[0]);
    // 中位切分:每次切开「跨度 × 像素数」最大的一组,沿跨度最大的通道在加权中位处切。
    while (static_cast<int>(boxes.size()) < max_colors) {
        std::size_t pick = boxes.size();
        double best = 0;
        for (std::size_t i = 0; i < boxes.size(); ++i) {
            if (boxes[i].keys.size() < 2 || boxes[i].span <= 0) continue;
            const double score = static_cast<double>(boxes[i].span) * static_cast<double>(boxes[i].weight);
            if (score > best) {
                best = score;
                pick = i;
            }
        }
        if (pick == boxes.size()) break;
        auto& box = boxes[pick];
        const int axis = box.widest;
        std::sort(box.keys.begin(), box.keys.end(),
                  [axis](std::size_t a, std::size_t b) { return channel_of(a, axis) < channel_of(b, axis); });
        std::uint64_t half = box.weight / 2, run = 0;
        std::size_t cut = 1;
        for (; cut < box.keys.size(); ++cut) {
            run += bins[box.keys[cut - 1]].count;
            if (run >= half) break;
        }
        cut = std::clamp<std::size_t>(cut, 1, box.keys.size() - 1);
        Box upper;
        upper.keys.assign(box.keys.begin() + static_cast<std::ptrdiff_t>(cut), box.keys.end());
        box.keys.resize(cut);
        box.weight = 0;
        for (const auto key : box.keys) box.weight += bins[key].count;
        for (const auto key : upper.keys) upper.weight += bins[key].count;
        measure(box);
        measure(upper);
        boxes.push_back(std::move(upper));
    }
    std::string palette;
    std::vector<std::uint8_t> index_of(32768, 0);
    for (std::size_t b = 0; b < boxes.size(); ++b) {
        std::uint64_t sum[3] = {0, 0, 0}, count = 0;
        for (const auto key : boxes[b].keys) {
            for (int c = 0; c < 3; ++c) sum[c] += bins[key].sum[c];
            count += bins[key].count;
            index_of[key] = static_cast<std::uint8_t>(b);
        }
        for (int c = 0; c < 3; ++c) palette.push_back(static_cast<char>(count ? sum[c] / count : 0));
    }
    std::vector<unsigned char> raw;
    raw.reserve(static_cast<std::size_t>(image.height) * (image.width + 1));
    for (int y = 0; y < image.height; ++y) {
        raw.push_back(0);  // 调色板图用「不过滤」压得最好
        for (int x = 0; x < image.width; ++x)
            raw.push_back(index_of[color_key(&image.pixels[(static_cast<std::size_t>(y) * image.width + x) * 4u])]);
    }
    int zlen = 0;
    unsigned char* z = stbi_zlib_compress(raw.data(), static_cast<int>(raw.size()), &zlen, 8);
    if (!z) return {};
    std::string idat(reinterpret_cast<const char*>(z), static_cast<std::size_t>(zlen));
    std::free(z);
    std::string png("\x89PNG\r\n\x1a\n", 8);
    std::string ihdr;
    put_u32(ihdr, static_cast<std::uint32_t>(image.width));
    put_u32(ihdr, static_cast<std::uint32_t>(image.height));
    ihdr += std::string("\x08\x03\x00\x00\x00", 5);  // 8 位、调色板、默认压缩 / 过滤 / 不隔行
    put_chunk(png, "IHDR", ihdr);
    put_chunk(png, "PLTE", palette);
    put_chunk(png, "IDAT", idat);
    put_chunk(png, "IEND", {});
    return png;
}

ChannelImage fit_image_for_channel(std::string_view bytes, std::string_view mime_type,
                                   const ChannelImageOptions& options) {
    ChannelImage result;
    const auto limit = std::max(options.max_base64_bytes, kMinChannelImageBase64Bytes);
    const auto fits = [limit](const std::string& encoded) {
        return !encoded.empty() && base64_encoded_size(encoded.size()) <= limit;
    };
    const bool web_ready = mime_type == "image/png" || mime_type == "image/jpeg";
    if (web_ready && !options.trim_border && fits(std::string(bytes))) {
        result.ok = true;
        result.bytes = std::string(bytes);
        result.mime_type = std::string(mime_type);
        int w = 0, h = 0, n = 0;
        if (stbi_info_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size()), &w, &h, &n)) {
            result.width = w;
            result.height = h;
        }
        result.step = "original";
        return result;
    }
    int width = 0, height = 0, channels = 0;
    stbi_uc* decoded = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()),
                                             static_cast<int>(bytes.size()), &width, &height, &channels, 4);
    if (!decoded) {
        result.error = "图片无法解码";
        return result;
    }
    RgbaImage image;
    image.width = width;
    image.height = height;
    image.pixels.assign(decoded, decoded + static_cast<std::size_t>(width) * height * 4u);
    stbi_image_free(decoded);
    if (options.trim_border) {
        // 渲染出来的图整张是空白,说明浏览器没画出来:按失败处理,别把一张白图发出去。
        if (is_blank_image(image)) {
            result.error = "截出来是一张空白图";
            return result;
        }
        image = trim_uniform_border(image, options.border_margin);
    }

    const bool alpha = has_alpha(image);
    const bool photo = looks_photographic(image);
    const auto accept = [&](std::string encoded, const char* mime, const RgbaImage& at, std::string step) {
        if (!fits(encoded)) return false;
        result.ok = true;
        result.bytes = std::move(encoded);
        result.mime_type = mime;
        result.width = at.width;
        result.height = at.height;
        result.step = std::move(step);
        return true;
    };
    const auto try_size = [&](const RgbaImage& at, bool last) {
        // 截图类先保清晰(PNG → 减色),照片类先 JPEG;带透明度时只有 PNG 能保留它,放在最前。
        if (accept(encode_png_rgba(at), "image/png", at, "png")) return true;
        if (photo) {
            for (const int q : {85, 70})
                if (accept(encode_jpeg(at, q), "image/jpeg", at, "jpeg-" + std::to_string(q))) return true;
        }
        for (const int colors : {256, 64}) {
            if (alpha && colors == 256) continue;  // 透明图先降分辨率,不急着丢透明度
            if (accept(encode_palette_png(at, colors), "image/png", at, "palette-" + std::to_string(colors))) return true;
        }
        if (!photo) {
            for (const int q : {85, 70})
                if (accept(encode_jpeg(at, q), "image/jpeg", at, "jpeg-" + std::to_string(q))) return true;
        }
        if (!last) return false;
        if (accept(encode_palette_png(at, 16), "image/png", at, "palette-16")) return true;
        for (const int q : {50, 35})
            if (accept(encode_jpeg(at, q), "image/jpeg", at, "jpeg-" + std::to_string(q))) return true;
        return false;
    };

    // 尺寸序列:原尺寸 →(2 倍截图)回到 1 倍 → 每次 3/4,长边不小于 min_long_side。
    std::vector<std::pair<int, int>> sizes{{image.width, image.height}};
    const auto long_side = [](int w, int h) { return std::max(w, h); };
    double scale = 1.0;
    if (options.scale_hint > 1.0) {
        scale = 1.0 / options.scale_hint;
        sizes.emplace_back(std::max(1, static_cast<int>(image.width * scale)), std::max(1, static_cast<int>(image.height * scale)));
    }
    while (true) {
        const auto [w, h] = sizes.back();
        if (long_side(w, h) * 3 / 4 < options.min_long_side) break;
        scale *= 0.75;
        sizes.emplace_back(std::max(1, static_cast<int>(image.width * scale)), std::max(1, static_cast<int>(image.height * scale)));
    }
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        const auto [w, h] = sizes[i];
        const auto at = (w == image.width && h == image.height) ? image : resize(image, w, h);
        if (at.pixels.empty()) break;
        if (try_size(at, i + 1 == sizes.size())) return result;
    }
    result.error = "图片压到最小仍超过上限";
    return result;
}

} // namespace acecode::image
