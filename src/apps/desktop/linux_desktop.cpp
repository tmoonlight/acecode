#include "linux_desktop.hpp"

#include "application_icon.hpp"
#include "linux_webkit_lazy.hpp"
#include "microphone_permission.hpp"
#include "platform/linux_desktop_entry.hpp"
#include "platform/native_ui/strings.hpp"
#include "utils/logger.hpp"

#include <gtk/gtk.h>

#include <memory>
#include <vector>

// X11 头文件定义了 None / Status 等宏,放在所有 ACECode 头文件之后。
#ifdef GDK_WINDOWING_X11
#include <gdk/gdkx.h>
#endif

namespace acecode::desktop {
namespace {
constexpr const char* kTrustedOriginKey = "acecode-microphone-origin";

// 窗口管理器对 gtk_window_move 的理解不一:按 ICCCM 是框架左上角,也就是
// gtk_window_get_position 读回的值;WSLg 的 Weston XWM 却把客户区放在那里,框架
// 另带阴影偏移。首次摆放后看哪个读回值等于请求的位置,之后按同一口径记,
// 下次 move 才回到原处。
enum class LinuxWindowPositionSource { Frame, ClientOrigin };
// 摆放迟迟没生效(窗口管理器另行摆放或用户立刻拖动)时,超过这么多次采样就按框架口径记。
constexpr int kMaxPositionCalibrationSamples = 10;

bool linux_display_supports_window_position(GdkDisplay* display) {
#ifdef GDK_WINDOWING_X11
    return display && GDK_IS_X11_DISPLAY(display);
#else
    (void)display;
    return false;
#endif
}

LinuxWindowBoundsTracker g_main_window_bounds;

void move_linux_window(GtkWindow* window, WindowRect rect, bool center_hint) {
    gtk_window_resize(window, rect.right - rect.left, rect.bottom - rect.top);
    // Wayland's compositor owns placement; GTK's position hint remains useful
    // there, while X11/XWayland also supports exact work-area coordinates.
    if (center_hint) gtk_window_set_position(window, GTK_WIN_POS_CENTER);
    gtk_window_move(window, rect.left, rect.top);
}
} // namespace

// 只在 GTK 主线程读写;窗口销毁后 window 置空,保留最后一次记下的值。
struct LinuxWindowBoundsTracker::Memory {
    ~Memory() {
        if (window) g_signal_handlers_disconnect_by_data(window, this);
        if (sample_source) g_source_remove(sample_source);
    }

    // 返回 false 表示摆放还没生效,这次不记。
    bool calibrate(GdkWindow* gdk_window, int* x, int* y) {
        int frame_x = 0;
        int frame_y = 0;
        int origin_x = 0;
        int origin_y = 0;
        gtk_window_get_position(window, &frame_x, &frame_y);
        gdk_window_get_origin(gdk_window, &origin_x, &origin_y);
        if (requested) {
            const WindowRect target = *requested;
            if (frame_x == target.left && frame_y == target.top) {
                source = LinuxWindowPositionSource::Frame;
            } else if (origin_x == target.left && origin_y == target.top) {
                source = LinuxWindowPositionSource::ClientOrigin;
            } else if (++calibration_samples < kMaxPositionCalibrationSamples) {
                return false;
            }
            requested.reset();
        }
        const bool frame = source == LinuxWindowPositionSource::Frame;
        *x = frame ? frame_x : origin_x;
        *y = frame ? frame_y : origin_y;
        return true;
    }

    // 隐藏到托盘、最小化、全屏期间不记,保留之前的普通状态;最大化时只更新标记,
    // 普通状态的位置尺寸留给还原后用。贴边平铺按实际矩形记。
    void sample() {
        if (!window || !gtk_widget_get_visible(GTK_WIDGET(window))) return;
        GdkWindow* gdk_window = gtk_widget_get_window(GTK_WIDGET(window));
        if (!gdk_window) return;
        const GdkWindowState state = gdk_window_get_state(gdk_window);
        if (state & (GDK_WINDOW_STATE_WITHDRAWN | GDK_WINDOW_STATE_ICONIFIED |
                     GDK_WINDOW_STATE_FULLSCREEN)) {
            return;
        }
        maximized = (state & GDK_WINDOW_STATE_MAXIMIZED) != 0;
        if (maximized) return;
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
        if (positionable) {
            if (!calibrate(gdk_window, &x, &y)) return;
        } else {
            // Wayland 读回的位置恒为 (0, 0),沿用摆放时的位置,只更新尺寸。
            x = normal.left;
            y = normal.top;
        }
        gtk_window_get_size(window, &width, &height);
        if (width > 0 && height > 0) normal = WindowRect{x, y, x + width, y + height};
    }

    // configure-event 与 window-state-event 谁先到取决于窗口管理器,刚最大化时尺寸
    // 可能先到;合并到空闲时再按最新状态读一次。返回 FALSE,不拦 GTK 自己的处理。
    static gboolean schedule_sample(GtkWidget*, GdkEvent*, gpointer data) {
        auto* self = static_cast<Memory*>(data);
        if (!self->sample_source) {
            self->sample_source = g_idle_add(+[](gpointer data) -> gboolean {
                auto* self = static_cast<Memory*>(data);
                self->sample_source = 0;
                self->sample();
                return G_SOURCE_REMOVE;
            }, self);
        }
        return FALSE;
    }

    GtkWindow* window = nullptr;
    // 只有 X11(含 XWayland)能读写窗口位置;Wayland 由合成器摆放,只记尺寸。
    bool positionable = false;
    guint sample_source = 0;
    WindowRect normal;
    bool maximized = false;
    // 首次摆放请求的位置;口径定下来之前不采样,免得把摆放前的旧位置记下。
    std::optional<WindowRect> requested;
    int calibration_samples = 0;
    LinuxWindowPositionSource source = LinuxWindowPositionSource::Frame;
};

LinuxWindowBoundsTracker::LinuxWindowBoundsTracker() = default;
LinuxWindowBoundsTracker::~LinuxWindowBoundsTracker() = default;

void LinuxWindowBoundsTracker::start(void* native_window, WindowRect placed, bool maximized) {
    auto* window = GTK_WINDOW(native_window);
    if (!memory_) memory_ = std::make_unique<Memory>();
    auto& memory = *memory_;
    memory.normal = placed;
    memory.maximized = maximized;
    memory.positionable =
        linux_display_supports_window_position(gtk_widget_get_display(GTK_WIDGET(window)));
    memory.requested =
        memory.positionable ? std::optional<WindowRect>(placed) : std::nullopt;
    memory.calibration_samples = 0;
    if (memory.window == window) return;
    memory.window = window;
    g_signal_connect(window, "configure-event", G_CALLBACK(Memory::schedule_sample), &memory);
    g_signal_connect(window, "window-state-event", G_CALLBACK(Memory::schedule_sample), &memory);
    g_signal_connect(window, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer data) {
        auto* self = static_cast<Memory*>(data);
        if (self->sample_source) g_source_remove(self->sample_source);
        self->sample_source = 0;
        self->window = nullptr;
    }), &memory);
}

std::optional<SavedDesktopWindowBounds> LinuxWindowBoundsTracker::bounds() const {
    if (!memory_) return std::nullopt;
    SavedDesktopWindowBounds bounds;
    bounds.rect = memory_->normal;
    bounds.dpi = kLogicalDesktopWindowDpi;
    bounds.maximized = memory_->maximized;
    return bounds;
}

std::vector<DesktopWindowMonitor> linux_monitor_work_areas() {
    GdkDisplay* display = gdk_display_get_default();
    std::vector<DesktopWindowMonitor> monitors;
    const int count = display ? gdk_display_get_n_monitors(display) : 0;
    for (int i = 0; i < count; ++i) {
        GdkMonitor* monitor = gdk_display_get_monitor(display, i);
        if (!monitor) continue;
        GdkRectangle area{};
        gdk_monitor_get_workarea(monitor, &area);
        monitors.push_back({{area.x, area.y, area.x + area.width, area.y + area.height},
                            kLogicalDesktopWindowDpi});
    }
    return monitors;
}

void place_linux_window(void* window, WindowRect rect) {
    move_linux_window(GTK_WINDOW(window), rect, /*center_hint=*/false);
}

void configure_linux_application_identity() {
    // g_get_prgname() is the Wayland xdg_toplevel app_id; GTK also derives the
    // X11 WM_CLASS from the name captured at init. Both must equal the
    // installed desktop entry so compositors can associate the window with it.
    g_set_prgname(platform::kLinuxDesktopEntryId);
    g_set_application_name("ACECode");
}

void apply_linux_window_identity(void* window) {
    if (!window) return;
    // Wayland has no client window-icon protocol: compositors resolve the icon
    // from the window's application id and acecode.desktop. Keep an actual
    // window icon for X11/XWayland, preferring the packaged artwork.
    const auto icon_path = application_icon_path();
    if (!icon_path.empty() && set_linux_window_icon(window, icon_path)) return;
    GtkIconTheme* theme = gtk_icon_theme_get_default();
    if (theme && gtk_icon_theme_has_icon(theme, platform::kLinuxDesktopEntryId)) {
        gtk_window_set_icon_name(GTK_WINDOW(window), platform::kLinuxDesktopEntryId);
        return;
    }
    LOG_WARN("[desktop] could not load the Linux application window icon");
}

void configure_linux_native_services(void* webview_widget) {
    set_linux_folder_picker(pick_linux_folder);
    if (!webview_widget) return;
    // The widget owns this noncapturing callback. Only the page native code
    // navigated to may record audio, as on Windows and macOS; camera capture,
    // other local ports and external pages remain denied.
    g_signal_connect(webview_widget, "permission-request", G_CALLBACK(
        +[](WebKitWebView* view, WebKitPermissionRequest* request, gpointer) -> gboolean {
            LinuxMediaPermissionRequest kind;
            if (WEBKIT_IS_USER_MEDIA_PERMISSION_REQUEST(request)) {
                auto* media = WEBKIT_USER_MEDIA_PERMISSION_REQUEST(request);
                kind.user_media = true;
                kind.audio = webkit_user_media_permission_is_for_audio_device(media);
                kind.video = webkit_user_media_permission_is_for_video_device(media);
            }
            const auto* trusted = static_cast<const char*>(g_object_get_data(G_OBJECT(view), kTrustedOriginKey));
            const char* uri = webkit_web_view_get_uri(view);
            switch (decide_linux_media_permission(trusted ? trusted : "", uri ? uri : "", kind)) {
            case LinuxMediaPermissionDecision::Unhandled: return FALSE;
            case LinuxMediaPermissionDecision::Allow: webkit_permission_request_allow(request); return TRUE;
            case LinuxMediaPermissionDecision::Deny: webkit_permission_request_deny(request); return TRUE;
            }
            return FALSE;
        }), nullptr);
}

void set_linux_trusted_page_origin(void* webview_widget, const std::string& origin) {
    if (!webview_widget) return;
    g_object_set_data_full(G_OBJECT(webview_widget), kTrustedOriginKey, g_strdup(origin.c_str()), g_free);
}

WindowRect linux_active_work_area() {
    GdkDisplay* display = gdk_display_get_default();
    if (!display) return {};
    GdkMonitor* monitor = nullptr;
    GdkSeat* seat = gdk_display_get_default_seat(display);
    GdkDevice* pointer = seat ? gdk_seat_get_pointer(seat) : nullptr;
    if (pointer) {
        int x = 0;
        int y = 0;
        gdk_device_get_position(pointer, nullptr, &x, &y);
        monitor = gdk_display_get_monitor_at_point(display, x, y);
    }
    if (!monitor) monitor = gdk_display_get_primary_monitor(display);
    if (!monitor) monitor = gdk_display_get_monitor(display, 0);
    if (!monitor) return {};
    GdkRectangle area{};
    gdk_monitor_get_workarea(monitor, &area);
    return {area.x, area.y, area.x + area.width, area.y + area.height};
}

WindowRect center_linux_window(void* native_window, WindowRect work_area) {
    auto* window = GTK_WINDOW(native_window);
    int width = 1;
    int height = 1;
    gtk_window_get_size(window, &width, &height);
    const auto rect = fit_centered_desktop_window_rect_to_safe_work_area(
        {width, height}, work_area, 96);
    move_linux_window(window, rect, /*center_hint=*/true);
    return rect;
}

void conceal_linux_startup_window(void* window) {
    auto* widget = GTK_WIDGET(window);
    // X11 上保持映射、只设成全透明:网页加载时被取消映射的话,重新显示后不再重绘
    // (实测永久停在加载遮罩),窗口也不居中。Wayland 的 GDK 忽略顶层窗口透明度,
    // 只能真正隐藏;网页这时没有动画帧,由页面里的定时器报就绪。
    if (linux_display_supports_window_position(gtk_widget_get_display(widget))) {
        gtk_widget_set_opacity(widget, 0.0);
    } else {
        gtk_widget_hide(widget);
    }
}

void place_linux_window_on_first_show(void* native_window,
                                      const std::optional<SavedDesktopWindowBounds>& saved) {
    auto* window = GTK_WINDOW(native_window);
    GdkDisplay* display = gtk_widget_get_display(GTK_WIDGET(window));
    const bool positionable = linux_display_supports_window_position(display);
    WindowRect placed;
    if (saved) {
        const auto placement = place_saved_logical_desktop_window(
            *saved,
            positionable ? linux_monitor_work_areas()
                         : std::vector<DesktopWindowMonitor>{},
            linux_active_work_area());
        move_linux_window(window, placement.rect, /*center_hint=*/!placement.restored);
        placed = placement.rect;
        // 先摆好普通状态再最大化,还原时回到这里。
        if (saved->maximized) gtk_window_maximize(window);
    } else {
        placed = center_linux_window(window, linux_active_work_area());
    }

    // 最大化期间采样不更新普通状态,先用摆放结果填上,否则一直最大化到退出时什么也记不下。
    g_main_window_bounds.start(window, placed, saved && saved->maximized);
}

std::optional<SavedDesktopWindowBounds> linux_window_bounds() {
    return g_main_window_bounds.bounds();
}

FolderPickOutcome pick_linux_folder(void* parent) {
    const std::string title(native_string(DesktopStringId::FolderPickerTitle));
    const std::string prompt(native_string(DesktopStringId::FolderPickerPrompt));
    GtkFileChooserNative* chooser = gtk_file_chooser_native_new(
        title.c_str(), GTK_WINDOW(parent), GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        prompt.c_str(), nullptr);
    gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(chooser), TRUE);
    gtk_native_dialog_set_modal(GTK_NATIVE_DIALOG(chooser), TRUE);
    FolderPickOutcome outcome;
    if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
        if (char* path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser))) {
            outcome.path = path;
            g_free(path);
        }
    }
    gtk_native_dialog_destroy(GTK_NATIVE_DIALOG(chooser));
    g_object_unref(chooser);
    return outcome;
}

} // namespace acecode::desktop
