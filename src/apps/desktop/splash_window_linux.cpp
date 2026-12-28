#include "splash_window_linux.hpp"

#include "linux_desktop.hpp"
#include "platform/linux_desktop_entry.hpp"
#include "splash_animation.hpp"
#include "splash_icon_painter_linux.hpp"
#include "splash_window_geometry.hpp"
#include "utils/encoding.hpp"
#include "utils/joining_thread.hpp"
#include "utils/logger.hpp"

#include <gtk/gtk.h>
#include <pango/pangocairo.h>
#include <xcb/shape.h>
#include <xcb/xcb.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

// X11 头文件定义了 None / Status 等宏,放在所有 ACECode 头文件之后。
#ifdef GDK_WINDOWING_X11
#include <gdk/gdkx.h>
#endif

namespace acecode::desktop {
namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kFrameInterval = std::chrono::microseconds(16667);
// 窗口真正上屏才开始计时,否则开场的头几帧看不到;一直等不到就照常播。
constexpr auto kMapTimeout = std::chrono::milliseconds(400);

struct FreeDeleter {
    void operator()(void* pointer) const { std::free(pointer); }
};
template <typename T>
using Reply = std::unique_ptr<T, FreeDeleter>;

struct ConnectionDeleter {
    void operator()(xcb_connection_t* connection) const { xcb_disconnect(connection); }
};
using Connection = std::unique_ptr<xcb_connection_t, ConnectionDeleter>;

struct SurfaceDeleter {
    void operator()(cairo_surface_t* surface) const { cairo_surface_destroy(surface); }
};
using Surface = std::unique_ptr<cairo_surface_t, SurfaceDeleter>;
struct ContextDeleter {
    void operator()(cairo_t* cr) const { cairo_destroy(cr); }
};
using Context = std::unique_ptr<cairo_t, ContextDeleter>;
struct ObjectDeleter {
    void operator()(gpointer object) const { g_object_unref(object); }
};
struct FontDeleter {
    void operator()(PangoFontDescription* font) const { pango_font_description_free(font); }
};

// 主线程在启动绘制线程之前读好的环境;绘制线程不碰 GTK / GDK。
struct SplashEnvironment {
    std::string display;       // 空 = 用 DISPLAY
    std::string font;          // 界面字体,只取字体名
    WindowRect area;           // 工作区,逻辑坐标
    std::optional<int> scale;  // GDK 走 X11 时的缩放;Wayland 会话里由绘制线程按 X 资源取
    // Wayland 会话里拿不到 X 坐标系下的工作区,不给位置,窗口管理器会把启动画面放中间。
    bool positionable = false;
    bool always_composited = false;
};

std::optional<SplashEnvironment> read_splash_environment() {
    GdkDisplay* display = gdk_display_get_default();
    if (!display) return std::nullopt;
    SplashEnvironment environment;
    std::string value;
    environment.always_composited = getenv_utf8("WAYLAND_DISPLAY", value) && !value.empty();
#ifdef GDK_WINDOWING_X11
    if (GDK_IS_X11_DISPLAY(display)) {
        GdkScreen* screen = gdk_display_get_default_screen(display);
        if (!screen || !gdk_screen_get_rgba_visual(screen)) return std::nullopt;
        environment.display = gdk_display_get_name(display);
        environment.scale = std::max(1, gdk_window_get_scale_factor(gdk_screen_get_root_window(screen)));
        environment.positionable = true;
    }
#endif
    if (!environment.positionable && (!getenv_utf8("DISPLAY", value) || value.empty())) {
        return std::nullopt;
    }
    environment.area = linux_active_work_area();
    gchar* font = nullptr;
    if (GtkSettings* settings = gtk_settings_get_default()) {
        g_object_get(settings, "gtk-font-name", &font, nullptr);
    }
    environment.font = font ? font : "sans-serif";
    g_free(font);
    return environment;
}

struct Atoms {
    xcb_atom_t utf8_string = 0;
    xcb_atom_t net_wm_name = 0;
    xcb_atom_t window_type = 0;
    xcb_atom_t window_type_splash = 0;
    xcb_atom_t window_state = 0;
    xcb_atom_t state_above = 0;
    xcb_atom_t state_skip_taskbar = 0;
    xcb_atom_t state_skip_pager = 0;
    xcb_atom_t motif_hints = 0;
    xcb_atom_t user_time = 0;
    xcb_atom_t compositor = 0;
};

// 绘制线程自己的窗口。所有成员只在绘制线程上访问。
class SplashSurface {
public:
    bool open(const SplashEnvironment& environment);
    void show(const splash_anim::Frame& first_frame);
    // 返回窗口是否已经上屏。
    bool poll_events();
    // 返回 false 表示和 X 服务器断开了。
    bool present(splash_anim::Frame frame);
    void set_status(const std::string& message);

private:
    bool find_visual();
    void intern_atoms(int screen_number);
    std::string read_x_resources();
    void create_window(const SplashEnvironment& environment);
    void set_window_properties(bool positionable);
    bool is_composited();
    void draw(std::vector<std::uint32_t>& pixels, const splash_anim::Frame& frame);
    void upload(SplashRows rows);
    void apply_shape(const splash_anim::Frame& frame, bool composited);

    Connection connection_;
    xcb_screen_t* screen_ = nullptr;
    xcb_visualid_t visual_ = 0;
    xcb_window_t window_ = 0;
    xcb_gcontext_t gc_ = 0;
    Atoms atoms_;
    SplashLayout layout_;
    double scale_ = 1.0;
    std::string font_;
    bool always_composited_ = false;
    bool mapped_ = false;
    std::vector<std::uint32_t> pixels_;
    std::vector<std::uint32_t> uploaded_;
    std::vector<std::uint32_t> silhouette_;
    std::optional<std::vector<SplashSpan>> shape_;
    Surface status_;
    int status_width_ = 0;
};

bool SplashSurface::open(const SplashEnvironment& environment) {
    int screen_number = 0;
    connection_.reset(xcb_connect(
        environment.display.empty() ? nullptr : environment.display.c_str(), &screen_number));
    if (xcb_connection_has_error(connection_.get())) return false;
    const xcb_setup_t* setup = xcb_get_setup(connection_.get());
    // 像素直接按本机字节序送出;字节序不同的远程服务器不画。
    if (setup->image_byte_order != XCB_IMAGE_ORDER_LSB_FIRST) return false;
    auto screens = xcb_setup_roots_iterator(setup);
    for (int i = 0; i < screen_number && screens.rem > 0; ++i) xcb_screen_next(&screens);
    screen_ = screens.rem > 0 ? screens.data : nullptr;
    if (!screen_ || !find_visual()) return false;
    const auto* shape = xcb_get_extension_data(connection_.get(), &xcb_shape_id);
    if (!shape || !shape->present) return false;

    intern_atoms(screen_number);
    always_composited_ = environment.always_composited;
    font_ = environment.font;
    scale_ = environment.scale ? *environment.scale
                               : splash_scale_from_x_resources(read_x_resources());
    layout_ = splash_layout(environment.area.right - environment.area.left,
                            environment.area.bottom - environment.area.top, scale_);
    create_window(environment);
    return xcb_connection_has_error(connection_.get()) == 0;
}

bool SplashSurface::find_visual() {
    for (auto depth = xcb_screen_allowed_depths_iterator(screen_); depth.rem;
         xcb_depth_next(&depth)) {
        if (depth.data->depth != 32) continue;
        for (auto visual = xcb_depth_visuals_iterator(depth.data); visual.rem;
             xcb_visualtype_next(&visual)) {
            if (visual.data->_class == XCB_VISUAL_CLASS_TRUE_COLOR &&
                visual.data->red_mask == 0xFF0000u && visual.data->blue_mask == 0xFFu) {
                visual_ = visual.data->visual_id;
                return true;
            }
        }
    }
    return false;
}

void SplashSurface::intern_atoms(int screen_number) {
    const std::string compositor = "_NET_WM_CM_S" + std::to_string(screen_number);
    const std::array<std::pair<xcb_atom_t*, const char*>, 11> names{{
        {&atoms_.utf8_string, "UTF8_STRING"},
        {&atoms_.net_wm_name, "_NET_WM_NAME"},
        {&atoms_.window_type, "_NET_WM_WINDOW_TYPE"},
        {&atoms_.window_type_splash, "_NET_WM_WINDOW_TYPE_SPLASH"},
        {&atoms_.window_state, "_NET_WM_STATE"},
        {&atoms_.state_above, "_NET_WM_STATE_ABOVE"},
        {&atoms_.state_skip_taskbar, "_NET_WM_STATE_SKIP_TASKBAR"},
        {&atoms_.state_skip_pager, "_NET_WM_STATE_SKIP_PAGER"},
        {&atoms_.motif_hints, "_MOTIF_WM_HINTS"},
        {&atoms_.user_time, "_NET_WM_USER_TIME"},
        {&atoms_.compositor, compositor.c_str()},
    }};
    std::array<xcb_intern_atom_cookie_t, names.size()> cookies{};
    for (std::size_t i = 0; i < names.size(); ++i) {
        const std::string name = names[i].second;
        cookies[i] = xcb_intern_atom(connection_.get(), 0,
                                     static_cast<std::uint16_t>(name.size()), name.c_str());
    }
    for (std::size_t i = 0; i < names.size(); ++i) {
        Reply<xcb_intern_atom_reply_t> reply(
            xcb_intern_atom_reply(connection_.get(), cookies[i], nullptr));
        if (reply) *names[i].first = reply->atom;
    }
}

std::string SplashSurface::read_x_resources() {
    constexpr std::uint32_t kMaxWords = 16 * 1024;
    Reply<xcb_get_property_reply_t> reply(xcb_get_property_reply(
        connection_.get(),
        xcb_get_property(connection_.get(), 0, screen_->root, XCB_ATOM_RESOURCE_MANAGER,
                         XCB_ATOM_STRING, 0, kMaxWords),
        nullptr));
    if (!reply) return {};
    return std::string(static_cast<const char*>(xcb_get_property_value(reply.get())),
                       static_cast<std::size_t>(xcb_get_property_value_length(reply.get())));
}

void SplashSurface::create_window(const SplashEnvironment& environment) {
    auto* connection = connection_.get();
    const xcb_colormap_t colormap = xcb_generate_id(connection);
    xcb_create_colormap(connection, XCB_COLORMAP_ALLOC_NONE, colormap, screen_->root, visual_);
    window_ = xcb_generate_id(connection);
    int x = 0;
    int y = 0;
    if (environment.positionable) {
        const auto& area = environment.area;
        x = static_cast<int>((area.left + area.right) * scale_ - layout_.window_width) / 2;
        y = static_cast<int>((area.top + area.bottom) * scale_ - layout_.window_height) / 2;
    }
    // 有合成器时背景涂 0 = 全透明,第一帧画上之前不闪黑块;没有合成器时 0 是黑色,而每次改
    // 形状都会先涂背景,整块会闪黑,所以不要背景。
    const std::uint32_t background = is_composited() ? XCB_CW_BACK_PIXEL : XCB_CW_BACK_PIXMAP;
    const std::uint32_t values[] = {
        0, 0, XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_STRUCTURE_NOTIFY, colormap};
    xcb_create_window(connection, 32, window_, screen_->root,
                      static_cast<std::int16_t>(x), static_cast<std::int16_t>(y),
                      static_cast<std::uint16_t>(layout_.window_width),
                      static_cast<std::uint16_t>(layout_.window_height), 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, visual_,
                      background | XCB_CW_BORDER_PIXEL | XCB_CW_EVENT_MASK | XCB_CW_COLORMAP,
                      values);
    gc_ = xcb_generate_id(connection);
    xcb_create_gc(connection, gc_, window_, 0, nullptr);
    set_window_properties(environment.positionable);
    // 输入区域为空:浮窗不挡鼠标,点击落到下面的窗口。
    xcb_shape_rectangles(connection, XCB_SHAPE_SO_SET, XCB_SHAPE_SK_INPUT,
                         XCB_CLIP_ORDERING_UNSORTED, window_, 0, 0, 0, nullptr);
}

void SplashSurface::set_window_properties(bool positionable) {
    const auto set32 = [connection = connection_.get(), window = window_](
                           xcb_atom_t property, xcb_atom_t type,
                           const std::vector<std::uint32_t>& values) {
        xcb_change_property(connection, XCB_PROP_MODE_REPLACE, window, property, type, 32,
                            static_cast<std::uint32_t>(values.size()), values.data());
    };
    const auto set8 = [connection = connection_.get(), window = window_](
                          xcb_atom_t property, xcb_atom_t type, const std::string& value) {
        xcb_change_property(connection, XCB_PROP_MODE_REPLACE, window, property, type, 8,
                            static_cast<std::uint32_t>(value.size()), value.data());
    };
    const std::string title = "ACECode";
    set8(XCB_ATOM_WM_NAME, XCB_ATOM_STRING, title);
    set8(atoms_.net_wm_name, atoms_.utf8_string, title);
    const std::string instance = platform::kLinuxDesktopEntryId;
    set8(XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, instance + '\0' + instance + '\0');
    set32(atoms_.window_type, XCB_ATOM_ATOM, {atoms_.window_type_splash});
    set32(atoms_.window_state, XCB_ATOM_ATOM,
          {atoms_.state_above, atoms_.state_skip_taskbar, atoms_.state_skip_pager});
    set32(atoms_.motif_hints, atoms_.motif_hints, {2, 0, 0, 0, 0});  // 不要标题栏和边框
    set32(XCB_ATOM_WM_HINTS, XCB_ATOM_WM_HINTS, {1, 0, 0, 0, 0, 0, 0, 0, 0});  // 不接受焦点
    set32(atoms_.user_time, XCB_ATOM_CARDINAL, {0});  // 显示时不抢焦点
    // WM_SIZE_HINTS:固定大小(PMinSize | PMaxSize),给了位置时再声明用这个位置。
    std::vector<std::uint32_t> size_hints(18, 0);
    size_hints[0] = (1u << 4u) | (1u << 5u) | (positionable ? (1u << 0u) | (1u << 2u) : 0u);
    size_hints[5] = size_hints[7] = static_cast<std::uint32_t>(layout_.window_width);
    size_hints[6] = size_hints[8] = static_cast<std::uint32_t>(layout_.window_height);
    set32(XCB_ATOM_WM_NORMAL_HINTS, XCB_ATOM_WM_SIZE_HINTS, size_hints);
}

// 每帧问一次:没有合成器时要按形状裁切;等这次应答也让慢的连接不会积压画面。
bool SplashSurface::is_composited() {
    Reply<xcb_get_selection_owner_reply_t> reply(xcb_get_selection_owner_reply(
        connection_.get(), xcb_get_selection_owner(connection_.get(), atoms_.compositor),
        nullptr));
    return always_composited_ || (reply && reply->owner != 0);
}

void SplashSurface::set_status(const std::string& message) {
    status_.reset();
    if (message.empty()) return;
    const auto px = [this](double logical) { return logical * scale_; };

    // 量文字用的临时画布;字体映射由 pangocairo 按线程各建一份。
    Surface probe(cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1));
    Context probe_context(cairo_create(probe.get()));
    std::unique_ptr<PangoLayout, ObjectDeleter> layout(
        pango_cairo_create_layout(probe_context.get()));
    std::unique_ptr<PangoFontDescription, FontDeleter> font(
        pango_font_description_from_string(font_.c_str()));
    pango_font_description_set_absolute_size(font.get(), px(13.0) * PANGO_SCALE);
    pango_layout_set_font_description(layout.get(), font.get());
    pango_layout_set_single_paragraph_mode(layout.get(), TRUE);
    pango_layout_set_text(layout.get(), message.data(), static_cast<int>(message.size()));
    int text_width = 0;
    int text_height = 0;
    pango_layout_get_pixel_size(layout.get(), &text_width, &text_height);
    const int available = layout_.window_width - static_cast<int>(px(20.0 + 32.0));
    if (text_width > available) {
        pango_layout_set_width(layout.get(), std::max(1, available) * PANGO_SCALE);
        pango_layout_set_ellipsize(layout.get(), PANGO_ELLIPSIZE_END);
        pango_layout_get_pixel_size(layout.get(), &text_width, &text_height);
    }

    const int width = std::max(static_cast<int>(px(120.0)), text_width + static_cast<int>(px(32.0)));
    const int height = std::min(
        std::max(static_cast<int>(px(34.0)), text_height + static_cast<int>(px(16.0))),
        layout_.window_height - layout_.status_top);
    Surface pill(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height));
    Context context(cairo_create(pill.get()));
    cairo_t* cr = context.get();
    const double r = std::min(px(12.0), height / 2.0);
    constexpr double kQuarter = 1.57079632679489661923;
    cairo_arc(cr, r, r, r, 2.0 * kQuarter, 3.0 * kQuarter);
    cairo_arc(cr, width - r, r, r, 3.0 * kQuarter, 4.0 * kQuarter);
    cairo_arc(cr, width - r, height - r, r, 0.0, kQuarter);
    cairo_arc(cr, r, height - r, r, kQuarter, 2.0 * kQuarter);
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 27.0 / 255.0, 24.0 / 255.0, 24.0 / 255.0, 180.0 / 255.0);
    cairo_fill(cr);
    // 透明底上不能用次像素抗锯齿,会带彩边。
    cairo_font_options_t* options = cairo_font_options_create();
    cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_GRAY);
    cairo_set_font_options(cr, options);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout.get()), options);
    cairo_font_options_destroy(options);
    pango_layout_context_changed(layout.get());
    cairo_set_source_rgb(cr, 245.0 / 255.0, 247.0 / 255.0, 250.0 / 255.0);
    cairo_move_to(cr, (width - text_width) / 2, (height - text_height) / 2);
    pango_cairo_show_layout(cr, layout.get());
    cairo_surface_flush(pill.get());
    status_ = std::move(pill);
    status_width_ = width;
}

void SplashSurface::draw(std::vector<std::uint32_t>& pixels, const splash_anim::Frame& frame) {
    const int width = layout_.window_width;
    const int height = layout_.window_height;
    pixels.assign(static_cast<std::size_t>(width) * height, 0u);
    paint_splash_icon(pixels.data(), width, height, (width - layout_.icon_size) / 2.0,
                      layout_.icon_top, layout_.icon_size, frame);
    Surface target(cairo_image_surface_create_for_data(
        reinterpret_cast<unsigned char*>(pixels.data()), CAIRO_FORMAT_ARGB32, width, height,
        width * 4));
    Context context(cairo_create(target.get()));
    if (status_ && frame.status_opacity > 0.0) {
        cairo_set_source_surface(context.get(), status_.get(), (width - status_width_) / 2,
                                 layout_.status_top);
        cairo_paint_with_alpha(context.get(), frame.status_opacity);
    }
    if (frame.window_opacity < 1.0) {
        cairo_set_operator(context.get(), CAIRO_OPERATOR_DEST_IN);
        cairo_set_source_rgba(context.get(), 0.0, 0.0, 0.0, std::max(0.0, frame.window_opacity));
        cairo_paint(context.get());
    }
    cairo_surface_flush(target.get());
}

void SplashSurface::apply_shape(const splash_anim::Frame& frame, bool composited) {
    std::vector<SplashSpan> spans;
    if (composited) {
        spans.push_back({0, 0, layout_.window_width, layout_.window_height});
    } else {
        // 只跟方砖和状态条走。'>' 从窗口右侧飞进来时不改形状,否则它经过的地方会在下面的
        // 窗口上留下残影,直到那个窗口自己重画。
        splash_anim::Frame silhouette;
        silhouette.tile_scale = frame.tile_scale;
        silhouette.tile_opacity = frame.tile_opacity;
        silhouette.status_opacity = frame.status_opacity;
        draw(silhouette_, silhouette);
        spans = splash_opaque_spans(silhouette_, layout_.window_width);
    }
    if (shape_ == spans) return;
    std::vector<xcb_rectangle_t> rectangles;
    rectangles.reserve(spans.size());
    for (const auto& span : spans) {
        rectangles.push_back({static_cast<std::int16_t>(span.x), static_cast<std::int16_t>(span.y),
                              static_cast<std::uint16_t>(span.width),
                              static_cast<std::uint16_t>(span.height)});
    }
    xcb_shape_rectangles(connection_.get(), XCB_SHAPE_SO_SET, XCB_SHAPE_SK_BOUNDING,
                         XCB_CLIP_ORDERING_UNSORTED, window_, 0, 0,
                         static_cast<std::uint32_t>(rectangles.size()), rectangles.data());
    shape_ = std::move(spans);
}

void SplashSurface::upload(SplashRows rows) {
    const auto width = static_cast<std::size_t>(layout_.window_width);
    // 请求长度以 4 字节计,正好一个像素;留出请求头。
    const std::size_t limit = xcb_get_maximum_request_length(connection_.get()) - 16;
    const int step = static_cast<int>(std::max<std::size_t>(1, limit / width));
    for (int y = rows.first; y < rows.last; y += step) {
        const int count = std::min(step, rows.last - y);
        xcb_put_image(connection_.get(), XCB_IMAGE_FORMAT_Z_PIXMAP, window_, gc_,
                      static_cast<std::uint16_t>(width), static_cast<std::uint16_t>(count), 0,
                      static_cast<std::int16_t>(y), 0, 32,
                      static_cast<std::uint32_t>(width * static_cast<std::size_t>(count) * 4),
                      reinterpret_cast<const std::uint8_t*>(
                          pixels_.data() + static_cast<std::size_t>(y) * width));
    }
}

void SplashSurface::show(const splash_anim::Frame& first_frame) {
    apply_shape(first_frame, is_composited());
    xcb_map_window(connection_.get(), window_);
    xcb_flush(connection_.get());
}

bool SplashSurface::poll_events() {
    while (Reply<xcb_generic_event_t> event{xcb_poll_for_event(connection_.get())}) {
        const auto type = event->response_type & 0x7Fu;
        if (type == XCB_MAP_NOTIFY) mapped_ = true;
        if (type == XCB_EXPOSE) uploaded_.clear();  // 内容丢了,下一帧整幅重送
    }
    return mapped_;
}

bool SplashSurface::present(splash_anim::Frame frame) {
    const bool composited = is_composited();
    if (!composited) {
        // 不能半透明就谈不上淡出,收尾播完直接消失;震动会让形状来回变,也不要。
        frame.window_opacity = 1.0;
        frame.shake_x = frame.shake_y = 0.0;
    }
    draw(pixels_, frame);
    apply_shape(frame, composited);
    upload(splash_changed_rows(uploaded_, pixels_, layout_.window_width));
    uploaded_ = pixels_;
    xcb_flush(connection_.get());
    return xcb_connection_has_error(connection_.get()) == 0;
}

double elapsed_ms(Clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}

}  // namespace

struct LinuxSplashWindow::Impl {
    explicit Impl(SplashEnvironment value) : environment(std::move(value)) {}

    const SplashEnvironment environment;

    // 主线程与绘制线程共享,受 mu 保护。
    std::mutex mu;
    std::string status;
    std::uint64_t status_revision = 0;
    bool running = true;
    bool finish_requested = false;
    std::function<void()> on_reveal;

    // 最后声明:析构时最先停下并等绘制线程退出,之后不会再有回调。
    JoiningThread worker;

    void run(const StopToken& stop) {
        try {
            SplashSurface surface;
            if (surface.open(environment)) {
                animate(surface, stop);
            } else {
                LOG_WARN("[desktop] startup animation unavailable: could not open an X11 window");
            }
        } catch (const std::exception& error) {
            LOG_WARN(std::string("[desktop] startup animation stopped: ") + error.what());
        }
        // 画不了,或者播到一半和 X 断开:首屏就绪时照样要交出主窗口。
        std::function<void()> pending;
        {
            std::lock_guard<std::mutex> lock(mu);
            running = false;
            pending = std::exchange(on_reveal, nullptr);
        }
        if (pending && !stop.stop_requested()) pending();
    }

    void animate(SplashSurface& surface, const StopToken& stop) {
        std::optional<std::uint64_t> drawn_revision;
        sync(surface, drawn_revision);  // 第一次排字要载入字体,放在上屏之前
        surface.show(splash_anim::frame_at(0.0, std::nullopt));
        const auto mapped_at = Clock::now();
        while (!surface.poll_events() && Clock::now() - mapped_at < kMapTimeout) {
            if (stop.wait_for(std::chrono::milliseconds(4))) return;
        }

        const auto started = Clock::now();
        std::optional<Clock::time_point> finish_started;
        auto next_frame = started;
        while (!stop.stop_requested()) {
            surface.poll_events();
            const bool finishing = sync(surface, drawn_revision);
            const auto now = Clock::now();
            if (finishing && !finish_started) finish_started = now;
            const auto frame = splash_anim::frame_at(
                elapsed_ms(now - started),
                finish_started ? std::optional<double>(elapsed_ms(now - *finish_started))
                               : std::nullopt);
            if (!surface.present(frame)) return;
            if (frame.reveal_main_window) reveal(stop);
            if (frame.done) return;
            next_frame = std::max(next_frame + kFrameInterval, Clock::now());
            stop.wait_for(next_frame - Clock::now());
        }
    }

    // 取最新的状态文字;返回是否该收尾了。
    bool sync(SplashSurface& surface, std::optional<std::uint64_t>& drawn_revision) {
        std::optional<std::string> message;
        bool finishing = false;
        {
            std::lock_guard<std::mutex> lock(mu);
            finishing = finish_requested;
            if (drawn_revision != status_revision) {
                message = status;
                drawn_revision = status_revision;
            }
        }
        if (message) surface.set_status(*message);
        return finishing;
    }

    void reveal(const StopToken& stop) {
        std::function<void()> callback;
        {
            std::lock_guard<std::mutex> lock(mu);
            callback = std::exchange(on_reveal, nullptr);
        }
        if (callback && !stop.stop_requested()) callback();
    }
};

LinuxSplashWindow::LinuxSplashWindow(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {
    impl_->worker = JoiningThread(
        [](const StopToken& stop, Impl* self) { self->run(stop); }, impl_.get());
}

LinuxSplashWindow::~LinuxSplashWindow() = default;

std::unique_ptr<LinuxSplashWindow> LinuxSplashWindow::create() {
    auto environment = read_splash_environment();
    if (!environment) return nullptr;
    return std::make_unique<LinuxSplashWindow>(std::make_unique<Impl>(std::move(*environment)));
}

void LinuxSplashWindow::set_status(const std::string& message) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->status = message;
    ++impl_->status_revision;
}

void LinuxSplashWindow::finish(std::function<void()> on_reveal) {
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->finish_requested) return;
        impl_->finish_requested = true;
        if (impl_->running) {
            impl_->on_reveal = std::move(on_reveal);
            return;
        }
    }
    if (on_reveal) on_reveal();
}

}  // namespace acecode::desktop
