#include "linux_native.hpp"
#include "image/channel_image.hpp"
#include "utils/base64.hpp"
#include "utils/generated_file_names.hpp"

#include <X11/Xutil.h>
#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/Xfixes.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

namespace acecode::computer_use::linux_x11 {
namespace {
constexpr std::size_t kMaxPngBytes = 16 * 1024 * 1024;

struct Pixels {
    int width = 0;
    int height = 0;
    std::vector<unsigned char> rgba;
};

unsigned extract_channel(unsigned long pixel, unsigned long mask) {
    if (!mask) return 0;
    const int shift = __builtin_ctzll(mask);
    const int bits = __builtin_popcountll(mask);
    const auto value = static_cast<unsigned>((pixel & mask) >> shift);
    if (bits >= 8) return (value >> (bits - 8)) & 0xff;
    return (value * 255u) / ((1u << bits) - 1u);
}

Pixels image_to_rgba(Display* display, XImage* image, bool* synthesized_masks = nullptr) {
    Pixels result;
    if (synthesized_masks) *synthesized_masks = false;
    if (!display || !image || image->width <= 0 || image->height <= 0) return result;
    const auto width = image->width;
    const auto height = image->height;
    unsigned long red_mask = image->red_mask;
    unsigned long green_mask = image->green_mask;
    unsigned long blue_mask = image->blue_mask;
    if ((red_mask | green_mask | blue_mask) == 0 && image->bits_per_pixel >= 24) {
        // Xwayland's Composite named pixmaps can report depth 32 with zeroed
        // channel masks while the pixel values are still packed ARGB/xRGB.
        red_mask = 0x00ff0000UL;
        green_mask = 0x0000ff00UL;
        blue_mask = 0x000000ffUL;
        if (synthesized_masks) *synthesized_masks = true;
    }
    result.width = width;
    result.height = height;
    result.rgba.resize(static_cast<std::size_t>(width) * height * 4);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const unsigned long pixel = XGetPixel(image, x, y);
            const auto offset = (static_cast<std::size_t>(y) * width + x) * 4;
            result.rgba[offset] = static_cast<unsigned char>(extract_channel(pixel, red_mask));
            result.rgba[offset + 1] = static_cast<unsigned char>(extract_channel(pixel, green_mask));
            result.rgba[offset + 2] = static_cast<unsigned char>(extract_channel(pixel, blue_mask));
            result.rgba[offset + 3] = 255;
        }
    }
    return result;
}

bool uniform_black(const Pixels& pixels) {
    for (std::size_t i = 0; i + 2 < pixels.rgba.size(); i += 4)
        if (pixels.rgba[i] || pixels.rgba[i + 1] || pixels.rgba[i + 2]) return false;
    return true;
}

bool capture_drawable(X11State& state, Drawable drawable, int width, int height, Pixels& out) {
    XImage* image = XGetImage(state.display, drawable, 0, 0, static_cast<unsigned>(width),
                              static_cast<unsigned>(height), AllPlanes, ZPixmap);
    if (!image) return false;
    out = image_to_rgba(state.display, image);
    XDestroyImage(image);
    return out.width == width && out.height == height;
}

Pixels resize_rgba(const Pixels& source, int width, int height) {
    if (source.width == width && source.height == height) return source;
    Pixels result;
    result.width = width;
    result.height = height;
    result.rgba.resize(static_cast<std::size_t>(width) * height * 4);
    if (source.width <= 0 || source.height <= 0 || width <= 0 || height <= 0) return result;
    for (int y = 0; y < height; ++y) {
        const double source_y = std::clamp((y + 0.5) * source.height / height - 0.5, 0.0, source.height - 1.0);
        const int y0 = static_cast<int>(std::floor(source_y));
        const int y1 = std::min(y0 + 1, source.height - 1);
        const double fy = source_y - y0;
        for (int x = 0; x < width; ++x) {
            const double source_x = std::clamp((x + 0.5) * source.width / width - 0.5, 0.0, source.width - 1.0);
            const int x0 = static_cast<int>(std::floor(source_x));
            const int x1 = std::min(x0 + 1, source.width - 1);
            const double fx = source_x - x0;
            const auto at = [&](int px, int py) -> const unsigned char* {
                return source.rgba.data() + (static_cast<std::size_t>(py) * source.width + px) * 4;
            };
            const auto* p00 = at(x0, y0);
            const auto* p10 = at(x1, y0);
            const auto* p01 = at(x0, y1);
            const auto* p11 = at(x1, y1);
            const auto destination = (static_cast<std::size_t>(y) * width + x) * 4;
            for (int channel = 0; channel < 4; ++channel) {
                const double top = p00[channel] * (1.0 - fx) + p10[channel] * fx;
                const double bottom = p01[channel] * (1.0 - fx) + p11[channel] * fx;
                result.rgba[destination + channel] = static_cast<unsigned char>(
                    std::clamp(std::lround(top * (1.0 - fy) + bottom * fy), 0L, 255L));
            }
        }
    }
    return result;
}

void blend_system_cursor(Pixels& pixels, const XFixesCursorImage* cursor, int pointer_x, int pointer_y) {
    if (!cursor || cursor->width <= 0 || cursor->height <= 0 ||
        cursor->width > 256 || cursor->height > 256 || !cursor->pixels) return;
    const int left = pointer_x - cursor->xhot;
    const int top = pointer_y - cursor->yhot;
    for (int row = 0; row < static_cast<int>(cursor->height); ++row) {
        const int y = top + row;
        if (y < 0 || y >= pixels.height) continue;
        for (int column = 0; column < static_cast<int>(cursor->width); ++column) {
            const int x = left + column;
            if (x < 0 || x >= pixels.width) continue;
            const unsigned long pixel = cursor->pixels[static_cast<std::size_t>(row) * cursor->width + column];
            const unsigned alpha = (pixel >> 24) & 0xff;
            if (!alpha) continue;
            const unsigned red = (pixel >> 16) & 0xff;
            const unsigned green = (pixel >> 8) & 0xff;
            const unsigned blue = pixel & 0xff;
            const auto offset = (static_cast<std::size_t>(y) * pixels.width + x) * 4;
            const unsigned inverse = 255 - alpha;
            const unsigned channels[4]{red, green, blue, 255};
            for (std::size_t c = 0; c < 4; ++c) {
                const unsigned blended = c == 3 ? 255u :
                    (channels[c] * alpha + pixels.rgba[offset + c] * inverse + 127) / 255;
                pixels.rgba[offset + c] = static_cast<unsigned char>(blended);
            }
        }
    }
}

CapturedSurface capture_impl(X11State& state, PointerOverlay& overlay, Surface& surface,
                             const std::string& observation_id, std::size_t index) {
    state.ensure_ok();
    const int native_width = rect_width(surface.window.rect);
    const int native_height = rect_height(surface.window.rect);
    if (native_width <= 0 || native_height <= 0 || native_width > 16384 || native_height > 16384)
        throw Error("capture_dimensions", "The target window has invalid capture dimensions.");
    const auto size = image_size(native_width, native_height);
    surface.width = size.first;
    surface.height = size.second;

    Pixels pixels;
    std::string method;
    std::string fallback_reason;
    if (state.has_composite) {
        const Pixmap pixmap = XCompositeNameWindowPixmap(state.display, surface.window.id);
        if (pixmap) {
            XImage* image = XGetImage(state.display, pixmap, 0, 0, static_cast<unsigned>(native_width),
                                      static_cast<unsigned>(native_height), AllPlanes, ZPixmap);
            XFreePixmap(state.display, pixmap);
            if (image) {
                pixels = image_to_rgba(state.display, image);
                XDestroyImage(image);
                if (pixels.width == native_width && pixels.height == native_height) method = "xcomposite";
            }
        }
        if (method.empty()) fallback_reason = "XComposite named pixmap capture was unavailable.";
    } else {
        fallback_reason = "This display server does not expose the Composite extension.";
    }
    // Some Xwayland/KWin setups return a black named pixmap even though the
    // window is visible. Prefer a direct window capture only in that case.
    if (method == "xcomposite" && uniform_black(pixels) &&
        unobstructed_visible(state, surface.window.id, surface.window.rect)) {
        Pixels direct;
        if (capture_drawable(state, surface.window.id, native_width, native_height, direct) &&
            !uniform_black(direct)) {
            pixels = std::move(direct);
            method = "x11_window";
            fallback_reason = "XComposite named pixmap was blank; captured the unobstructed X11 window directly.";
        }
    }
    if (method.empty()) {
        if (!unobstructed_visible(state, surface.window.id, surface.window.rect))
            throw Error("capture_unavailable", "XComposite is unavailable and the target window is not unobstructed on screen.");
        if (capture_drawable(state, surface.window.id, native_width, native_height, pixels)) {
            method = "x11_window";
        } else {
            XImage* image = XGetImage(state.display, state.root, surface.window.rect.left, surface.window.rect.top,
                                      static_cast<unsigned>(native_width), static_cast<unsigned>(native_height), AllPlanes, ZPixmap);
            if (!image) throw Error("capture_unavailable", "X11 root-window capture failed.");
            pixels = image_to_rgba(state.display, image);
            XDestroyImage(image);
            if (pixels.width != native_width || pixels.height != native_height)
                throw Error("capture_unavailable", "X11 root-window capture returned unexpected dimensions.");
            method = "x11_root";
        }
    }

    json cursor{{"visible", false}};
    const auto pointer = overlay.snapshot();
    if (pointer.visible) {
        const int pointer_x = pointer.x - surface.window.rect.left;
        const int pointer_y = pointer.y - surface.window.rect.top;
        bool owned = pointer_x >= 0 && pointer_y >= 0 && pointer_x < native_width && pointer_y < native_height;
        if (owned) {
            try { validate_hit(state, pointer.x, pointer.y, surface, Observation{}); }
            catch (const Error&) { owned = false; }
        }
        if (owned) {
            composite_pointer_rgba(pixels.rgba, pixels.width, pixels.height, pointer_x, pointer_y, pointer);
            const double scale_x = static_cast<double>(surface.width) / native_width;
            const double scale_y = static_cast<double>(surface.height) / native_height;
            cursor = {{"visible", true}, {"source", "agent"},
                {"x", pointer_x * scale_x}, {"y", pointer_y * scale_y},
                {"hotspot_x", pointer.hotspot_x * scale_x}, {"hotspot_y", pointer.hotspot_y * scale_y},
                {"width", pointer.width * scale_x}, {"height", pointer.height * scale_y}};
        }
    } else if (state.has_xfixes) {
        XFixesCursorImage* native_cursor = XFixesGetCursorImage(state.display);
        if (native_cursor) {
            const int pointer_x = native_cursor->x - surface.window.rect.left;
            const int pointer_y = native_cursor->y - surface.window.rect.top;
            const bool owned = pointer_x >= 0 && pointer_y >= 0 && pointer_x < native_width && pointer_y < native_height;
            if (owned) {
                try {
                    validate_hit(state, native_cursor->x, native_cursor->y, surface, Observation{});
                    if (native_cursor->width > 0 && native_cursor->height > 0) {
                        // Ignore a fully transparent placeholder cursor.
                        bool visible = false;
                        for (std::size_t i = 0; i < static_cast<std::size_t>(native_cursor->width) * native_cursor->height; ++i)
                            if ((native_cursor->pixels[i] >> 24) & 0xff) { visible = true; break; }
                        if (visible) {
                            blend_system_cursor(pixels, native_cursor, pointer_x, pointer_y);
                            const double scale_x = static_cast<double>(surface.width) / native_width;
                            const double scale_y = static_cast<double>(surface.height) / native_height;
                            cursor = {{"visible", true}, {"source", "system"},
                                {"x", pointer_x * scale_x}, {"y", pointer_y * scale_y},
                                {"hotspot_x", native_cursor->xhot * scale_x}, {"hotspot_y", native_cursor->yhot * scale_y},
                                {"width", native_cursor->width * scale_x}, {"height", native_cursor->height * scale_y}};
                        }
                    }
                } catch (const Error&) {
                    // The system cursor belongs to a covering window; do not paint it here.
                }
            }
            XFree(native_cursor);
        }
    }

    return encode_capture_rgba(surface, native_width, native_height, std::move(pixels.rgba),
                               method, cursor, observation_id, index, fallback_reason);
}
} // namespace

CapturedSurface encode_capture_rgba(Surface& surface, int native_width, int native_height,
                                    std::vector<unsigned char> rgba, const std::string& method,
                                    const json& cursor, const std::string& observation_id,
                                    std::size_t index, const std::string& fallback_reason) {
    if (native_width <= 0 || native_height <= 0 || native_width > 16384 || native_height > 16384)
        throw Error("capture_dimensions", "The target window has invalid capture dimensions.");
    if (rgba.size() < static_cast<std::size_t>(native_width) * native_height * 4)
        throw Error("capture_unavailable", "Captured pixel buffer has unexpected dimensions.");
    const auto size = image_size(native_width, native_height);
    surface.width = size.first;
    surface.height = size.second;
    Pixels pixels{native_width, native_height, std::move(rgba)};
    const auto final_pixels = resize_rgba(pixels, surface.width, surface.height);
    acecode::image::RgbaImage image;
    image.width = final_pixels.width;
    image.height = final_pixels.height;
    image.pixels = final_pixels.rgba;
    const auto png = acecode::image::encode_png_rgba(image);
    if (png.empty() || png.size() > kMaxPngBytes)
        throw Error("capture_encoding", "Could not encode screenshot within its byte limit.");
    surface.screenshot_id = observation_id + "-image-" + std::to_string(index);
    const auto geometry = geometry_json(surface);
    json descriptor{{"id", surface.screenshot_id}, {"observation_id", observation_id},
        {"width", surface.width}, {"height", surface.height},
        {"native_width", native_width}, {"native_height", native_height},
        {"capture_method", method}, {"cursor", cursor}, {"geometry", geometry}};
    if (!fallback_reason.empty()) descriptor["fallback_reason"] = fallback_reason;
    json attachment{{"name", generated_file_name("computer_use_" + observation_id + "_" + std::to_string(index) + ".png")},
        {"mime_type", "image/png"},
        {"data_url", "data:image/png;base64," + acecode::base64_encode(png)},
        {"metadata", {{"computer_use", {{"observation_id", observation_id}, {"screenshot_id", surface.screenshot_id},
            {"window", static_cast<unsigned long>(surface.window.id)}, {"geometry", geometry}, {"cursor", cursor}}}}}};
    return {std::move(descriptor), std::move(attachment)};
}

std::pair<int, int> image_size(int width, int height) {
    if (width <= 0 || height <= 0) return {0, 0};
    const double scale = std::min(1.0, 2560.0 / std::max(width, height));
    return {std::max(1, static_cast<int>(std::lround(width * scale))),
            std::max(1, static_cast<int>(std::lround(height * scale)))};
}

json geometry_json(const Surface& surface) {
    const auto native_width = rect_width(surface.window.rect);
    const auto native_height = rect_height(surface.window.rect);
    return {{"width", surface.width}, {"height", surface.height},
        {"native_width", native_width}, {"native_height", native_height},
        {"originX", surface.window.rect.left}, {"originY", surface.window.rect.top},
        {"desktop_coordinate_space", "screen_pixels"},
        {"scaleX", surface.width > 0 ? static_cast<double>(native_width) / surface.width : 0.0},
        {"scaleY", surface.height > 0 ? static_cast<double>(native_height) / surface.height : 0.0}};
}

json element_bounds_json(const Rect& rect, const Surface& surface) {
    const auto native_width = rect_width(surface.window.rect);
    const auto native_height = rect_height(surface.window.rect);
    if (native_width <= 0 || native_height <= 0) return {{"x", 0}, {"y", 0}, {"width", 0}, {"height", 0}};
    const auto scale_x = static_cast<double>(surface.width) / native_width;
    const auto scale_y = static_cast<double>(surface.height) / native_height;
    return {{"x", (rect.left - surface.window.rect.left) * scale_x},
        {"y", (rect.top - surface.window.rect.top) * scale_y},
        {"width", rect_width(rect) * scale_x}, {"height", rect_height(rect) * scale_y}};
}

CapturedSurface capture_surface(X11State& state, PointerOverlay& overlay, Surface& surface,
                                const std::string& observation_id, std::size_t index) {
    return capture_impl(state, overlay, surface, observation_id, index);
}
} // namespace acecode::computer_use::linux_x11
