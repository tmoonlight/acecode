#include "splash_icon_painter_linux.hpp"

#ifdef ACECODE_SPLASH_CAIRO
#include <cairo.h>

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

namespace acecode::desktop {
namespace {

constexpr double kPi = 3.14159265358979323846;

struct Color {
    int r, g, b;
};
struct GradientStop {
    double offset;
    Color color;
};

// 方砖、'A'、'>' 的渐变,逐字取自 assets/branding/acecode-icon.svg。
constexpr std::array<GradientStop, 4> kTileStops{{
    {0.0, {0x38, 0xD5, 0xF7}},
    {0.38, {0x16, 0x87, 0xDA}},
    {0.7, {0x25, 0x63, 0xEB}},
    {1.0, {0x08, 0x2A, 0x52}},
}};
constexpr std::array<GradientStop, 2> kLetterStops{{
    {0.0, {0xFF, 0xFF, 0xFF}},
    {1.0, {0xE0, 0xF2, 0xFE}},
}};
constexpr std::array<GradientStop, 2> kPromptStops{{
    {0.0, {0xCF, 0xFA, 0xFE}},
    {1.0, {0x67, 0xE8, 0xF9}},
}};
constexpr Color kGlow{0x67, 0xE8, 0xF9};
constexpr Color kWaveInk{0x02, 0x06, 0x17};
constexpr Color kWhite{0xFF, 0xFF, 0xFF};

constexpr double kChevronStroke = 38.0;
// 波浪最高点约在 y=330;把它推到画布底边以下,整段波浪就都在方砖外。
constexpr double kWaveCrestY = 330.0;

struct Point {
    double x, y;
};

struct SurfaceDeleter {
    void operator()(cairo_surface_t* surface) const { cairo_surface_destroy(surface); }
};
struct ContextDeleter {
    void operator()(cairo_t* cr) const { cairo_destroy(cr); }
};
struct PatternDeleter {
    void operator()(cairo_pattern_t* pattern) const { cairo_pattern_destroy(pattern); }
};
using Pattern = std::unique_ptr<cairo_pattern_t, PatternDeleter>;

double clamp01(double value) { return std::clamp(value, 0.0, 1.0); }

void use_color(cairo_t* cr, Color color, double opacity) {
    cairo_set_source_rgba(cr, color.r / 255.0, color.g / 255.0, color.b / 255.0, clamp01(opacity));
}

void add_stop(cairo_pattern_t* pattern, double offset, Color color, double opacity) {
    cairo_pattern_add_color_stop_rgba(pattern, offset, color.r / 255.0, color.g / 255.0,
                                      color.b / 255.0, clamp01(opacity));
}

// cairo 的线性渐变默认在端点外取端点色,与 SVG 相同。
template <std::size_t N>
void use_gradient(cairo_t* cr, Point from, Point to,
                  const std::array<GradientStop, N>& stops, double opacity) {
    Pattern pattern(cairo_pattern_create_linear(from.x, from.y, to.x, to.y));
    for (const auto& stop : stops) add_stop(pattern.get(), stop.offset, stop.color, opacity);
    cairo_set_source(cr, pattern.get());
}

void tile_path(cairo_t* cr) {
    const double left = splash_anim::kTileX;
    const double top = splash_anim::kTileY;
    const double right = left + splash_anim::kTileSize;
    const double bottom = top + splash_anim::kTileSize;
    const double r = splash_anim::kTileRadius;
    cairo_new_path(cr);
    cairo_arc(cr, left + r, top + r, r, kPi, 1.5 * kPi);
    cairo_arc(cr, right - r, top + r, r, 1.5 * kPi, 2.0 * kPi);
    cairo_arc(cr, right - r, bottom - r, r, 0.0, 0.5 * kPi);
    cairo_arc(cr, left + r, bottom - r, r, 0.5 * kPi, kPi);
    cairo_close_path(cr);
}

// 几何字母 A(evenodd),路径取自 acecode-icon.svg。
void letter_path(cairo_t* cr) {
    cairo_new_path(cr);
    cairo_move_to(cr, 73.0, 384.0);
    cairo_line_to(cr, 164.5, 139.5);
    cairo_curve_to(cr, 169.1, 127.2, 178.3, 121.0, 192.0, 121.0);
    cairo_line_to(cr, 210.0, 121.0);
    cairo_curve_to(cr, 223.7, 121.0, 232.9, 127.2, 237.5, 139.5);
    cairo_line_to(cr, 329.0, 384.0);
    cairo_line_to(cr, 265.0, 384.0);
    cairo_line_to(cr, 245.7, 326.0);
    cairo_line_to(cr, 154.3, 326.0);
    cairo_line_to(cr, 135.0, 384.0);
    cairo_close_path(cr);
    cairo_move_to(cr, 174.7, 266.0);
    cairo_line_to(cr, 225.3, 266.0);
    cairo_line_to(cr, 200.3, 190.8);
    cairo_close_path(cr);
}

void wave_path(cairo_t* cr, const splash_anim::Frame& frame) {
    constexpr int kSamples = 64;
    const double left = splash_anim::kTileX;
    const double right = splash_anim::kTileX + splash_anim::kTileSize;
    // 升起时整段波浪从方砖底边下方往上推(左右平移会在波浪端头留一条竖直硬边)。
    const double dy = (512.0 - kWaveCrestY) * (1.0 - frame.wave_rise);
    const double bottom = 512.0 + std::max(0.0, dy);
    cairo_new_path(cr);
    for (int i = 0; i <= kSamples; ++i) {
        const double x = left + (right - left) * i / kSamples;
        cairo_line_to(cr, x, splash_anim::wave_y(x, frame.wave_phase, frame.wave_morph) + dy);
    }
    cairo_line_to(cr, right, bottom);
    cairo_line_to(cr, left, bottom);
    cairo_close_path(cr);
}

// '>' 已描出的那一段折线(随 chevron_offset 向右平移)。
std::vector<Point> chevron_polyline(const splash_anim::Frame& frame) {
    std::vector<Point> points;
    if (frame.chevron_draw <= 0.001) return points;
    const double dx = frame.chevron_offset;
    points.push_back({348.0 + dx, 203.0});
    if (frame.chevron_draw > 0.5) points.push_back({431.0 + dx, 256.0});
    const auto tip = splash_anim::chevron_point_at(frame.chevron_draw);
    points.push_back({tip[0] + dx, tip[1]});
    return points;
}

void stroke_polyline(cairo_t* cr, const std::vector<Point>& points, double width) {
    cairo_new_path(cr);
    for (const auto& point : points) cairo_line_to(cr, point.x, point.y);
    cairo_set_line_width(cr, width);
    cairo_stroke(cr);
}

void paint_chevron_glow(cairo_t* cr, const splash_anim::Frame& frame,
                        const std::vector<Point>& chevron) {
    if (frame.chevron_glow <= 0.0) return;
    // 以 '>' 外接框中心为心的径向柔光,对应宣传片落地时的径向闪光。
    const double cx = 394.0 + frame.chevron_offset;
    constexpr double kRadius = 150.0;
    Pattern radial(cairo_pattern_create_radial(cx, 256.0, 0.0, cx, 256.0, kRadius));
    add_stop(radial.get(), 0.0, kGlow, 0.5 * frame.chevron_glow);
    add_stop(radial.get(), 1.0, kGlow, 0.0);
    cairo_new_path(cr);
    cairo_arc(cr, cx, 256.0, kRadius, 0.0, 2.0 * kPi);
    cairo_set_source(cr, radial.get());
    cairo_fill(cr);

    // 描边外再叠几层逐渐变宽、变淡的笔画,近似模糊辉光。
    if (chevron.size() < 2) return;
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    for (int layer = 1; layer <= 4; ++layer) {
        use_color(cr, kGlow, frame.chevron_glow * 0.22 / layer);
        stroke_polyline(cr, chevron, kChevronStroke + 14.0 * layer);
    }
}

}  // namespace

bool paint_splash_icon(std::uint32_t* pixels,
                       int width,
                       int height,
                       double origin_x,
                       double origin_y,
                       double size,
                       const splash_anim::Frame& frame) {
    if (!pixels || width <= 0 || height <= 0 || size <= 0.0) return false;
    // 32 位像素宽度的行距天然满足 cairo 的对齐要求。
    std::unique_ptr<cairo_surface_t, SurfaceDeleter> surface(cairo_image_surface_create_for_data(
        reinterpret_cast<unsigned char*>(pixels), CAIRO_FORMAT_ARGB32, width, height, width * 4));
    std::unique_ptr<cairo_t, ContextDeleter> context(cairo_create(surface.get()));
    cairo_t* cr = context.get();
    if (cairo_status(cr) != CAIRO_STATUS_SUCCESS) return false;

    // 视口 → 像素:定位、震动、以砖心缩放。
    cairo_translate(cr, origin_x, origin_y);
    cairo_scale(cr, size / 512.0, size / 512.0);
    cairo_translate(cr, frame.shake_x, frame.shake_y);
    cairo_translate(cr, splash_anim::kTileCenter, splash_anim::kTileCenter);
    cairo_scale(cr, frame.tile_scale, frame.tile_scale);
    cairo_translate(cr, -splash_anim::kTileCenter, -splash_anim::kTileCenter);

    tile_path(cr);
    use_gradient(cr, {74.0, 38.0}, {438.0, 476.0}, kTileStops, frame.tile_opacity);
    cairo_fill(cr);

    // 波浪:裁在圆角砖内。
    if (frame.wave_rise > 0.0) {
        cairo_save(cr);
        tile_path(cr);
        cairo_clip(cr);
        wave_path(cr, frame);
        use_color(cr, kWaveInk, frame.wave_opacity * frame.tile_opacity);
        cairo_fill(cr);
        cairo_restore(cr);
    }

    if (frame.a_reveal > 0.0) {
        cairo_save(cr);
        if (frame.a_reveal < 1.0) {
            const double top = splash_anim::a_clip_top(frame.a_reveal);
            cairo_new_path(cr);
            cairo_rectangle(cr, 0.0, top, 512.0, 512.0 - top);
            cairo_clip(cr);
        }
        letter_path(cr);
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
        use_gradient(cr, {92.0, 126.0}, {314.0, 388.0}, kLetterStops, frame.tile_opacity);
        cairo_fill(cr);
        cairo_restore(cr);
    }

    if (frame.heat > 0.0) {
        tile_path(cr);
        use_color(cr, kWhite, frame.heat * 0.75);
        cairo_fill(cr);
    }

    const auto chevron = chevron_polyline(frame);
    paint_chevron_glow(cr, frame, chevron);
    if (chevron.size() >= 2) {
        const double dx = frame.chevron_offset;
        use_gradient(cr, {345.0 + dx, 199.0}, {432.0 + dx, 313.0}, kPromptStops,
                     frame.tile_opacity);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_SQUARE);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
        cairo_set_miter_limit(cr, 4.0);
        stroke_polyline(cr, chevron, kChevronStroke);
    }
    cairo_surface_flush(surface.get());
    return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

}  // namespace acecode::desktop

#endif
