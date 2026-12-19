#include "linux_native.hpp"
#include "config/vocab/pointer_appearance.hpp"

#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/extensions/shape.h>
#include <X11/keysym.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace acecode::computer_use::linux_x11 {
namespace {
constexpr int kSpriteWidth = 66;
constexpr int kSpriteHeight = 58;
constexpr int kHotspot = 18;
constexpr auto kPressDuration = std::chrono::milliseconds(250);

struct Point {
    double x;
    double y;
};
constexpr std::array<Point, 7> kArrow{{{0, 0}, {0, 26}, {7, 20}, {13, 31}, {19, 28}, {13, 18}, {24, 18}}};

bool inside_arrow(Point point) {
    bool inside = false;
    for (std::size_t i = 0, j = kArrow.size() - 1; i < kArrow.size(); j = i++) {
        const auto a = kArrow[i], b = kArrow[j];
        if ((a.y > point.y) != (b.y > point.y) &&
            point.x < (b.x - a.x) * (point.y - a.y) / (b.y - a.y) + a.x)
            inside = !inside;
    }
    return inside;
}

double edge_distance(Point point) {
    double result = 1e9;
    for (std::size_t i = 0, j = kArrow.size() - 1; i < kArrow.size(); j = i++) {
        const auto a = kArrow[i], b = kArrow[j];
        const double dx = b.x - a.x, dy = b.y - a.y;
        const double length = dx * dx + dy * dy;
        const double ratio = length <= 0 ? 0 : std::clamp(((point.x - a.x) * dx + (point.y - a.y) * dy) / length, 0.0, 1.0);
        result = std::min(result, std::hypot(point.x - a.x - ratio * dx, point.y - a.y - ratio * dy));
    }
    return result;
}

double badge_distance(Point point) {
    const double x = std::abs(point.x - 32.5) - 9.5;
    const double y = std::abs(point.y - 30.5) - 3.5;
    return std::hypot(std::max(x, 0.0), std::max(y, 0.0)) + std::min(std::max(x, y), 0.0) - 3.0;
}

bool badge_text(Point point) {
    constexpr std::array<std::array<unsigned, 7>, 3> letters{{
        {{0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}},
        {{0x0f, 0x10, 0x10, 0x10, 0x10, 0x10, 0x0f}},
        {{0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f}}
    }};
    const int x = static_cast<int>(std::floor(point.x - 24));
    const int y = static_cast<int>(std::floor(point.y - 27));
    if (x < 0 || y < 0 || x >= 17 || y >= 7 || x % 6 >= 5) return false;
    return (letters[static_cast<std::size_t>(x / 6)][static_cast<std::size_t>(y)] & (1U << (4 - x % 6))) != 0;
}

unsigned hex_digit(char ch) {
    return ch <= '9' ? static_cast<unsigned>(ch - '0') : static_cast<unsigned>(ch - 'a' + 10);
}

void draw_sprite_pass(std::vector<unsigned char>& rgba, const std::string& style, const std::string& color,
                      bool pressed, double press_progress) {
    const bool badge = style == "ace";
    const auto channel = [&](std::size_t index) -> double {
        return static_cast<double>(hex_digit(color[index]) * 16 + hex_digit(color[index + 1]));
    };
    const std::array<double, 4> fill{channel(1), channel(3), channel(5), 255};
    constexpr int samples = 2;
    std::fill(rgba.begin(), rgba.end(), 0);
    for (int y = 0; y < kSpriteHeight; ++y) {
        for (int x = 0; x < kSpriteWidth; ++x) {
            std::array<double, 4> pixel{};
            for (int sy = 0; sy < samples; ++sy) {
                for (int sx = 0; sx < samples; ++sx) {
                    const Point point{static_cast<double>(x) + (sx + 0.5) / samples - kHotspot,
                                      static_cast<double>(y) + (sy + 0.5) / samples - kHotspot};
                    std::array<double, 4> sample{};
                    if (pressed && press_progress >= 0) {
                        const double radius = 6.0 + 9.0 * press_progress;
                        const double distance = std::hypot(point.x, point.y);
                        const double alpha = std::abs(distance - radius) <= 1.5 ? 0.8 * (1.0 - press_progress) : 0.0;
                        for (std::size_t component = 0; component < sample.size(); ++component)
                            sample[component] = fill[component] * alpha;
                    }
                    const bool interior = inside_arrow(point);
                    const double edge = edge_distance(point);
                    if (interior || edge <= 1.05) {
                        if (!interior) sample = {24, 24, 24, 255};
                        else if (edge <= 0.85) sample = {255, 255, 255, 255};
                        else sample = fill;
                    }
                    if (badge) {
                        const auto distance = badge_distance(point);
                        if (distance <= 0.75) {
                            if (distance > 0) sample = {24, 24, 24, 255};
                            else if (distance >= -0.65 || badge_text(point)) sample = {255, 255, 255, 255};
                            else sample = fill;
                        }
                    }
                    for (std::size_t component = 0; component < pixel.size(); ++component)
                        pixel[component] += sample[component] / (samples * samples);
                }
            }
            const auto offset = (static_cast<std::size_t>(y) * kSpriteWidth + x) * 4;
            for (std::size_t component = 0; component < pixel.size(); ++component)
                rgba[offset + component] = static_cast<unsigned char>(std::clamp(std::lround(pixel[component]), 0L, 255L));
        }
    }
}

PointerSprite make_sprite(const std::string& style, const std::string& color, bool pressed, double press_progress) {
    PointerSprite sprite;
    sprite.width = kSpriteWidth;
    sprite.height = kSpriteHeight;
    sprite.hotspot_x = kHotspot;
    sprite.hotspot_y = kHotspot;
    sprite.pressed = pressed;
    sprite.rgba.resize(static_cast<std::size_t>(kSpriteWidth) * kSpriteHeight * 4);
    draw_sprite_pass(sprite.rgba, style, color, pressed, press_progress);
    return sprite;
}

} // namespace

void composite_pointer_rgba(std::vector<unsigned char>& image, int width, int height,
                            int pointer_x, int pointer_y, const PointerSprite& sprite) {
    if (!sprite.visible || width <= 0 || height <= 0 ||
        image.size() < static_cast<std::size_t>(width) * height * 4 ||
        sprite.rgba.size() != static_cast<std::size_t>(sprite.width) * sprite.height * 4) return;
    const int left = pointer_x - sprite.hotspot_x;
    const int top = pointer_y - sprite.hotspot_y;
    for (int row = 0; row < sprite.height; ++row) {
        const int y = top + row;
        if (y < 0 || y >= height) continue;
        for (int column = 0; column < sprite.width; ++column) {
            const int x = left + column;
            if (x < 0 || x >= width) continue;
            const auto source = (static_cast<std::size_t>(row) * sprite.width + column) * 4;
            const auto destination = (static_cast<std::size_t>(y) * width + x) * 4;
            const unsigned alpha = sprite.rgba[source + 3];
            if (!alpha && !sprite.rgba[source] && !sprite.rgba[source + 1] && !sprite.rgba[source + 2]) continue;
            const unsigned inverse = 255 - alpha;
            for (std::size_t channel = 0; channel < 4; ++channel) {
                const unsigned blended = sprite.rgba[source + channel] +
                    (static_cast<unsigned>(image[destination + channel]) * inverse + 127) / 255;
                image[destination + channel] = static_cast<unsigned char>(std::min(255U, blended));
            }
        }
    }
}
struct PointerOverlay::Impl {
    X11State& state;
    std::string style = pointer_appearance::kDefaultStyle;
    std::string color = pointer_appearance::kDefaultColor;
    bool visible = false;
    int x = 0, y = 0;
    Clock::time_point pressed_until{};
    bool drawn_pressed = false;
    int suppression = 0;
    Window window = 0;
    GC gc = nullptr;
    Colormap colormap = 0;
    Visual* visual = nullptr;
    bool can_show = false;

    explicit Impl(X11State& value) : state(value) {}
    ~Impl() { destroy(); }

    void destroy() {
        if (window && state.display) {
            XDestroyWindow(state.display, window);
            if (state.overlay_window == window) state.overlay_window = 0;
        }
        if (gc && state.display) XFreeGC(state.display, gc);
        if (colormap && state.display) XFreeColormap(state.display, colormap);
        window = 0;
        gc = nullptr;
        colormap = 0;
    }

    bool pressed_now() const { return Clock::now() < pressed_until; }

    bool ensure_window() {
        if (window) return gc != nullptr;
        if (!state.display || !state.has_xshape) return false;
        XVisualInfo info{};
        if (!XMatchVisualInfo(state.display, state.screen, 32, TrueColor, &info)) return false;
        visual = info.visual;
        colormap = XCreateColormap(state.display, state.root, visual, AllocNone);
        XSetWindowAttributes attributes{};
        attributes.override_redirect = True;
        attributes.background_pixel = 0;
        attributes.border_pixel = 0;
        attributes.colormap = colormap;
        attributes.event_mask = 0;
        window = XCreateWindow(state.display, state.root, 0, 0, kSpriteWidth, kSpriteHeight, 0, 32,
                               InputOutput, visual, CWOverrideRedirect | CWBackPixel | CWBorderPixel | CWColormap,
                               &attributes);
        if (!window) return false;
        state.overlay_window = window;
        gc = XCreateGC(state.display, window, 0, nullptr);
        if (!gc) {
            XDestroyWindow(state.display, window);
            if (state.overlay_window == window) state.overlay_window = 0;
            XFreeColormap(state.display, colormap);
            colormap = 0;
            window = 0;
            return false;
        }
        XShapeCombineMask(state.display, window, ShapeInput, 0, 0, None, ShapeSet);
        XWMHints hints{};
        hints.flags = InputHint;
        hints.input = False;
        XSetWMHints(state.display, window, &hints);
        const Atom type_atom = XInternAtom(state.display, "_NET_WM_WINDOW_TYPE", False);
        const Atom notification = XInternAtom(state.display, "_NET_WM_WINDOW_TYPE_NOTIFICATION", False);
        XChangeProperty(state.display, window, type_atom, XA_ATOM, 32, PropModeReplace,
            reinterpret_cast<const unsigned char*>(&notification), 1);
        return gc != nullptr;
    }

    void render(bool pressed) {
        if (!state.display) return;
        if (!can_show) return;
        if (!ensure_window()) { can_show = false; return; }
        const auto progress = pressed
            ? std::clamp(1.0 - std::chrono::duration<double>(pressed_until - Clock::now()).count() /
                  std::chrono::duration<double>(kPressDuration).count(), 0.0, 1.0)
            : -1.0;
        const auto sprite = make_sprite(style, color, pressed, progress);
        std::vector<unsigned char> bgra(sprite.rgba.size());
        const bool little_endian = ImageByteOrder(state.display) == LSBFirst;
        for (std::size_t i = 0; i + 3 < sprite.rgba.size(); i += 4) {
            if (little_endian) {
                bgra[i] = sprite.rgba[i + 2];
                bgra[i + 1] = sprite.rgba[i + 1];
                bgra[i + 2] = sprite.rgba[i];
                bgra[i + 3] = sprite.rgba[i + 3];
            } else {
                bgra[i] = sprite.rgba[i + 3];
                bgra[i + 1] = sprite.rgba[i];
                bgra[i + 2] = sprite.rgba[i + 1];
                bgra[i + 3] = sprite.rgba[i + 2];
            }
        }
        auto* data = static_cast<char*>(std::malloc(bgra.size()));
        if (!data) return;
        std::memcpy(data, bgra.data(), bgra.size());
        XImage* image = XCreateImage(state.display, visual, 32, ZPixmap, 0, data,
                                     kSpriteWidth, kSpriteHeight, 32, kSpriteWidth * 4);
        if (!image) { std::free(data); return; }
        XMoveWindow(state.display, window, x - kHotspot, y - kHotspot);
        XPutImage(state.display, window, gc, image, 0, 0, 0, 0, kSpriteWidth, kSpriteHeight);
        XDestroyImage(image);
        XRaiseWindow(state.display, window);
        XFlush(state.display);
        drawn_pressed = pressed;
    }

    void present() {
        if (!visible || suppression > 0) return;
        can_show = true;
        render(pressed_now());
        if (window) XMapRaised(state.display, window);
    }
};

PointerOverlay::PointerOverlay(X11State& state) : impl_(std::make_unique<Impl>(state)) {}
PointerOverlay::~PointerOverlay() = default;

void PointerOverlay::configure(const std::string& style, const std::string& color) {
    if (!pointer_appearance::valid_style(style) || !pointer_appearance::normalize_color(color)) return;
    if (impl_->style == style && impl_->color == color) return;
    impl_->style = style;
    impl_->color = color;
    if (impl_->visible && impl_->suppression == 0) impl_->present();
}

void PointerOverlay::show(int x, int y, bool pressed) {
    auto& state = *impl_;
    state.visible = true;
    state.x = x;
    state.y = y;
    state.pressed_until = pressed ? Clock::now() + kPressDuration : Clock::time_point{};
    state.present();
}

void PointerOverlay::hide() {
    auto& state = *impl_;
    state.visible = false;
    state.pressed_until = Clock::time_point{};
    state.drawn_pressed = false;
    if (state.window && state.state.display) {
        XUnmapWindow(state.state.display, state.window);
        XFlush(state.state.display);
    }
}

void PointerOverlay::suppress(bool suppressed) {
    auto& state = *impl_;
    if (suppressed) {
        if (++state.suppression != 1) return;
        if (state.window && state.state.display) {
            XUnmapWindow(state.state.display, state.window);
            XFlush(state.state.display);
        }
        return;
    }
    if (state.suppression == 0) return;
    if (--state.suppression != 0) return;
    if (state.visible) state.present();
}

void PointerOverlay::settle() {}

PointerSprite PointerOverlay::snapshot() const {
    const auto& state = *impl_;
    PointerSprite sprite;
    sprite.visible = state.visible;
    if (!sprite.visible) return sprite;
    sprite.x = state.x;
    sprite.y = state.y;
    const bool pressed = state.pressed_now();
    const auto progress = pressed
        ? std::clamp(1.0 - std::chrono::duration<double>(state.pressed_until - Clock::now()).count() /
              std::chrono::duration<double>(kPressDuration).count(), 0.0, 1.0)
        : -1.0;
    auto drawn = make_sprite(state.style, state.color, pressed, progress);
    drawn.visible = true;
    drawn.x = state.x;
    drawn.y = state.y;
    return drawn;
}

bool PointerOverlay::owns_window(Window window) const {
    return impl_->window && window == impl_->window;
}

void PointerOverlay::tick() {
    auto& state = *impl_;
    if (!state.visible || state.suppression > 0 || !state.window) return;
    const bool pressed = state.pressed_now();
    if (pressed == state.drawn_pressed) return;
    if (!pressed) state.pressed_until = Clock::time_point{};
    state.render(pressed);
    if (state.state.display) XMapRaised(state.state.display, state.window);
}
} // namespace acecode::computer_use::linux_x11
