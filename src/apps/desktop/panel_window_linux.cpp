#include "panel_window_linux.hpp"

#ifdef ACECODE_DEEPIN
#include "deepin_window_effects.hpp"
#endif
#include "external_url.hpp"
#include "linux_chromium_webview.hpp"
#include "linux_desktop.hpp"
#include "linux_webview_scale_policy.hpp"
#include "panel_window_bindings.hpp"
#include "panel_window_bridge.hpp"
#include "panel_window_policy.hpp"
#include "panel_window_state.hpp"
#include "renderer_recovery.hpp"

#include "utils/logger.hpp"

#include <gtk/gtk.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace acecode::desktop::detail {

namespace {

constexpr char kOpenBinding[] = "aceDesktop_openPanelWindow";
constexpr char kTitlePrefix[] = "acecode:panel-window:title:v1:";
// 用户点关闭按钮后,给页面处理 acecode:panel-window-closing 的时间(窗口当场就藏起来)。
constexpr guint kCloseDelayMs = 100;

// 主页面:面板窗口的 window.open 改为交给桌面壳。浏览器自己开的窗口只能事后再关,那个页面
// 已经跑起来、会抢着报到,所以从源头接过来。其余地址照旧。
constexpr char kOpenerScript[] = R"JS((function () {
  'use strict';
  var open = window.open;
  window.open = function (url) {
    var target;
    try { target = new URL(url, location.href); } catch (error) { target = null; }
    if (!target || target.origin !== location.origin || !target.searchParams.has('ace_panel')) {
      return open.apply(window, arguments);
    }
    // 页面缩放只影响页面里的长度,不影响屏幕坐标。
    var screenScale = innerWidth * devicePixelRatio / outerWidth;
    window.aceDesktop_openPanelWindow(target.href, String(arguments[2] || ''), devicePixelRatio, screenScale);
    return null;
  };
})();
)JS";

// 面板页面:与 WebView2 同形的消息通道,网页侧不用区分平台;窗口标题跟随 document.title。
constexpr char kPanelScript[] = R"JS((function () {
  'use strict';
  var post = window.__webview__.postMessage;
  var listeners = [];
  window.chrome = window.chrome || {};
  Object.defineProperty(window.chrome, 'webview', { value: {
    postMessage: function (message) { post(String(message)); },
    addEventListener: function (type, listener) { if (type === 'message') listeners.push(listener); },
  } });
  window.__acecodePanelReply = function (data) {
    listeners.forEach(function (listener) { listener({ data: data }); });
  };
  var title = null;
  function reportTitle() {
    if (document.title === title) return;
    title = document.title;
    post('acecode:panel-window:title:v1:' + title);
  }
  document.addEventListener('DOMContentLoaded', function () {
    reportTitle();
    new MutationObserver(reportTitle).observe(document.head,
      { childList: true, characterData: true, subtree: true });
  });
})();
)JS";

struct PanelWindow {
    ~PanelWindow() {
        if (window) gtk_widget_destroy(window);
    }

    std::uint64_t serial = 0;
    std::string id;
    std::string url;  // 含 token,不进日志
    std::string origin;
    GtkWidget* window = nullptr;
    // 页面自己画标题条:窗口没有系统标题栏(请求地址带 ace_panel_chrome=1 时)。
    bool custom_chrome = false;
    bool closing = false;
    // 页面跳到了别的源,正在拉回来:期间发来的消息不认。
    bool astray = false;
    bool maximized = false;
    bool fullscreen = false;
    int dpi = 96;
    LinuxWindowBoundsTracker bounds;
    RendererRecoveryTracker reloads;
    std::shared_ptr<LinuxChromiumWindow> page;
#ifdef ACECODE_DEEPIN
    std::unique_ptr<DeepinWindowEffects> effects;
#endif
};
using PanelPtr = std::shared_ptr<PanelWindow>;

struct PanelWindows {
    // 键是进程内递增的序号:回调只按值捕获它,窗口没了就查不到,什么都不做。
    std::map<std::uint64_t, PanelPtr> windows;
    std::uint64_t next_serial = 1;
    LinuxChromiumWebview* chromium = nullptr;
    GtkWidget* main_window = nullptr;
    std::string main_url;
    WindowBackgroundColor background = kDefaultWindowBackground;
    PanelWindowBridge bridge;
};

PanelWindows& panel_windows() {
    static PanelWindows state;
    return state;
}

PanelPtr find_panel(std::uint64_t serial) {
    const auto& windows = panel_windows().windows;
    const auto found = windows.find(serial);
    return found == windows.end() ? nullptr : found->second;
}

void run_later(guint delay_ms, std::function<void()> task) {
    using Task = std::function<void()>;
    g_timeout_add_full(G_PRIORITY_DEFAULT, delay_ms, +[](gpointer data) -> gboolean {
        (*static_cast<Task*>(data))();
        return G_SOURCE_REMOVE;
    }, std::make_unique<Task>(std::move(task)).release(), +[](gpointer data) {
        std::unique_ptr<Task>(static_cast<Task*>(data));
    });
}

std::uint32_t rgb_of(WindowBackgroundColor color) {
    return static_cast<std::uint32_t>(color.r) << 16U | static_cast<std::uint32_t>(color.g) << 8U |
           color.b;
}

void notify_main_page_panel_closed(const std::string& id) {
    auto* chromium = panel_windows().chromium;
    const auto script = panel_window_closed_script(id);
    if (chromium && !script.empty()) chromium->eval(script);
}

void remember_bounds(const PanelWindow& panel) {
    if (panel_window_is_slide_show(panel.url)) return;
    auto bounds = panel.bounds.bounds();
    if (!bounds) return;
    bounds->dpi = panel.dpi;
    write_panel_window_bounds(*bounds);
}

// 窗口当场消失,主页面当场知道;页面关完之后 GtkWindow 才销毁(浏览器的窗口还在里面)。
void close_panel(std::uint64_t serial) {
    auto& state = panel_windows();
    const auto panel = find_panel(serial);
    if (!panel) return;
    // 内嵌浏览器的视图挂在这个窗口上时搬回主窗口(agent_browser_surface_window.hpp)。
    if (state.bridge.release) state.bridge.release(panel->window);
    remember_bounds(*panel);
    state.windows.erase(serial);
    gtk_widget_hide(panel->window);
#ifdef ACECODE_DEEPIN
    panel->effects.reset();  // 必须早于主窗口的那一份:DApplication 归它所有
#endif
    if (panel->page) panel->page->close();
    LOG_INFO("[desktop] panel window closed id=" + panel->id);
    notify_main_page_panel_closed(panel->id);
}

// 关闭按钮 / Alt+F4:先让页面知道再关。
void request_user_close(const PanelPtr& panel) {
    if (std::exchange(panel->closing, true)) return;
    gtk_widget_hide(panel->window);
    if (panel->page) panel->page->eval(kPanelWindowClosingScript);
    run_later(kCloseDelayMs, [serial = panel->serial] { close_panel(serial); });
}

// 把最大化状态告诉页面(它据此画「还原」图标)。
void push_state(const PanelWindow& panel) {
    if (panel.custom_chrome && panel.page) {
        panel.page->eval(panel_window_state_script(panel.maximized, panel.fullscreen));
    }
}

void on_window_state(PanelWindow& panel, GdkWindowState state) {
    const bool maximized = (state & GDK_WINDOW_STATE_MAXIMIZED) != 0;
    const bool fullscreen = (state & GDK_WINDOW_STATE_FULLSCREEN) != 0;
    if (maximized == panel.maximized && fullscreen == panel.fullscreen) return;
    panel.maximized = maximized;
    panel.fullscreen = fullscreen;
    push_state(panel);
}

// 面板页面调用内嵌浏览器那一组 binding(panel_window_bindings.hpp)。
void forward_bridge_call(const PanelWindow& panel, const PanelBridgeCall& call) {
    PanelBridgeReply reply = [serial = panel.serial, id = call.id](const std::string& result) {
        const auto target = find_panel(serial);
        if (!target || !target->page) return;
        target->page->eval("window.__acecodePanelReply(" +
                           nlohmann::json(panel_bridge_reply(id, result)).dump() + ")");
    };
    const auto handler = panel_windows().bridge.call;
    if (!handler) {
        reply(R"({"ok":false,"error":"panel window bridge is unavailable"})");
        return;
    }
    handler(panel.window, call.name, call.args_json, std::move(reply));
}

void on_page_message(const PanelPtr& panel, const std::string& message) {
    if (panel->astray || panel->closing) return;
    if (message.rfind(kTitlePrefix, 0) == 0) {
        gtk_window_set_title(GTK_WINDOW(panel->window),
            panel_window_title(message.substr(sizeof(kTitlePrefix) - 1)).c_str());
        return;
    }
    if (const auto call = parse_panel_bridge_call(message)) {
        forward_bridge_call(*panel, *call);
        return;
    }
    const auto command = parse_panel_window_message(message).command;
    if (command == PanelWindowCommand::Close) {
        close_panel(panel->serial);
    } else if (command == PanelWindowCommand::Focus) {
        if (panel->page) panel->page->activate();
    } else if (panel->custom_chrome) {
        // 以下只在页面自己画标题条的窗口上有效。拖动和缩放由外壳直接接手,这里不用管。
        auto* window = GTK_WINDOW(panel->window);
        if (command == PanelWindowCommand::Minimize) {
            gtk_window_iconify(window);
        } else if (command == PanelWindowCommand::ToggleMaximize) {
            if (panel->maximized) gtk_window_unmaximize(window);
            else gtk_window_maximize(window);
        } else if (command == PanelWindowCommand::QueryState) {
            push_state(*panel);
        }
    }
}

void on_page_event(const PanelPtr& panel, const std::string& method, const std::string& params) {
    if (!panel->page) return;
    if (method == "Target.targetCrashed") {
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        const auto action =
            panel->reloads.on_failure(RendererFailure::RenderProcessExited, now);
        const bool reload = action == RendererRecoveryAction::Reload;
        LOG_WARN("[desktop] panel window page crashed id=" + panel->id +
                 (reload ? ", reloading" : ", too many reloads, giving up"));
        if (!reload) return;
        const auto release = panel_windows().bridge.release;
        if (release) release(panel->window);  // 新页面就绪后会重新要回
        panel->page->reload();
    } else if (method == "Page.frameNavigated") {
        // 顶层导航只能留在面板自己的源。协议里拦不下来,跳走了就拉回来。
        const auto frame = nlohmann::json::parse(params, nullptr, false).value(
            "frame", nlohmann::json::object());
        if (frame.contains("parentId")) return;
        panel->astray =
            !panel_window_may_navigate(panel->origin, frame.value("url", std::string{}));
        if (panel->astray) {
            LOG_WARN("[desktop] panel window left its origin, going back id=" + panel->id);
            panel->page->navigate(panel->url);
        }
    }
}

struct OpenerScale {
    // CSS 像素 → GTK 的长度单位;页面里的长度另外受页面缩放影响。
    double content = 1.0;
    double screen = 1.0;
};

PanelWindowPlacement compute_placement(const std::string& url, const PanelWindowFeatures& features,
                                       OpenerScale scale) {
    auto& state = panel_windows();
    PanelWindowPlacementRequest request;
    request.features = features;
    request.content_scale = scale.content;
    request.screen_scale = scale.screen;
    // 工作区本来就是 GTK 的单位;dpi 只用来把约定的尺寸换算过去。
    const int dpi = static_cast<int>(std::lround(96.0 * scale.screen));
    request.monitors = linux_monitor_work_areas();
    for (auto& monitor : request.monitors) monitor.dpi = dpi;
    auto opener = linux_active_work_area();
    request.opener_monitor = {opener, dpi};
    GdkWindow* native = gtk_widget_get_window(state.main_window);
    if (native && gtk_widget_get_visible(state.main_window) &&
        !(gdk_window_get_state(native) & GDK_WINDOW_STATE_ICONIFIED)) {
        auto* window = GTK_WINDOW(state.main_window);
        int width = 0;
        int height = 0;
        gtk_window_get_position(window, &opener.left, &opener.top);
        gtk_window_get_size(window, &width, &height);
        opener.right = opener.left + width;
        opener.bottom = opener.top + height;
        if (const auto monitor = desktop_monitor_for_rect(opener, request.monitors)) {
            request.opener_monitor = *monitor;
        }
    }
    request.opener = opener;
    if (!panel_window_is_slide_show(url)) request.remembered = read_panel_window_bounds();
    request.open_panels = static_cast<int>(state.windows.size());
    return place_panel_window(request);
}

// Deepin 的合成器现在怎么合成;问不到时返回空。
std::string kwin_compositing_type() {
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return {};
    constexpr int kTimeoutMs = 300;
    GVariant* reply = g_dbus_connection_call_sync(bus, "org.kde.KWin", "/Compositor",
        "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", "org.kde.kwin.Compositing", "compositingType"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, kTimeoutMs, nullptr, nullptr);
    g_object_unref(bus);
    if (!reply) return {};
    GVariant* value = nullptr;
    g_variant_get(reply, "(v)", &value);
    std::string type;
    if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING)) type = g_variant_get_string(value, nullptr);
    g_variant_unref(value);
    g_variant_unref(reply);
    return type;
}

bool desktop_draws_window_frames() {
    const char* names = std::getenv("XDG_CURRENT_DESKTOP");
    const std::string desktop = names ? names : "";
    return linux_desktop_frames_borderless_windows(
        desktop, is_deepin_desktop(desktop) ? kwin_compositing_type() : std::string{});
}

PanelPtr build_window(const std::string& url, const std::string& id,
                      const PanelWindowFeatures& features, OpenerScale scale) {
    auto& state = panel_windows();
    const auto placement = compute_placement(url, features, scale);
    auto panel = std::make_shared<PanelWindow>();
    panel->serial = state.next_serial++;
    panel->id = id;
    panel->url = url;
    panel->origin = web_origin(url);
    panel->custom_chrome = panel_window_wants_custom_chrome(url);
    panel->dpi = static_cast<int>(std::lround(96.0 * scale.screen));
    panel->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    auto* window = GTK_WINDOW(panel->window);
    gtk_window_set_title(window, kPanelWindowFallbackTitle);
    gtk_window_set_decorated(window, !panel->custom_chrome);
    gtk_window_set_accept_focus(window, FALSE);  // 焦点直接给页面
    gtk_widget_set_size_request(panel->window,
        static_cast<int>(std::lround(kMinimumPanelWindowWidthDip * scale.screen)),
        static_cast<int>(std::lround(kMinimumPanelWindowHeightDip * scale.screen)));
    apply_linux_window_identity(panel->window);
    // 先定好大小再 realize:先按最小尺寸建出来再改大的话,mutter 给带标题栏的窗口留的是最小尺寸。
    place_linux_window(panel->window, placement.rect);
    gtk_widget_realize(panel->window);
#ifdef ACECODE_DEEPIN
    if (panel->custom_chrome) {
        panel->effects = std::make_unique<DeepinWindowEffects>(panel->window);
    }
#endif
    panel->bounds.start(panel->window, placement.rect, placement.maximized);
    if (placement.maximized) gtk_window_maximize(window);
    const auto serial_data = GSIZE_TO_POINTER(static_cast<gsize>(panel->serial));
    g_signal_connect(window, "delete-event",
        G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer data) -> gboolean {
            if (const auto panel = find_panel(GPOINTER_TO_SIZE(data))) request_user_close(panel);
            return TRUE;
        }), serial_data);
    g_signal_connect(window, "window-state-event",
        G_CALLBACK(+[](GtkWidget*, GdkEventWindowState* event, gpointer data) -> gboolean {
            if (const auto panel = find_panel(GPOINTER_TO_SIZE(data))) {
                on_window_state(*panel, event->new_window_state);
            }
            return FALSE;
        }), serial_data);
    state.windows.emplace(panel->serial, panel);
    return panel;
}

void open_page(const PanelPtr& panel) {
    auto& state = panel_windows();
    LinuxChromiumWindowOptions options;
    options.window = panel->window;
    options.frameless = panel->custom_chrome;
    options.url = panel->url;
    options.scripts = {kPanelScript, kPanelWindowInitScript};
    if (panel->custom_chrome) {
        options.scripts.push_back(panel_window_chrome_init_script("linux"));
        if (!desktop_draws_window_frames()) {
            options.scripts.push_back(kPanelWindowOutlineInitScript);
        }
    }
    if (!state.bridge.init_script.empty()) options.scripts.push_back(state.bridge.init_script);

    LinuxChromiumWindowEvents events;
    const auto serial = panel->serial;
    events.message = [serial](const std::string& message) {
        if (const auto panel = find_panel(serial)) on_page_message(panel, message);
    };
    events.page_event = [serial](const std::string& method, const std::string& params) {
        if (const auto panel = find_panel(serial)) on_page_event(panel, method, params);
    };
    // 面板里再发起的新窗口:交给系统浏览器,绝不弹内嵌窗口。
    events.new_window = [](const std::string& url) {
        const auto opened = open_external_url(url);
        if (!opened.ok) LOG_WARN("[desktop] panel window could not open a URL: " + opened.error);
    };
    // 这个回调一直握着 panel,GtkWindow 因此活到页面关完。回调本身就存在页面对象里,所以
    // 先返回再放手。
    events.closed = [panel] {
        run_later(0, [panel] {
            close_panel(panel->serial);  // 页面自己关掉的;桌面壳关的已经不在表里
            panel->page.reset();
        });
    };
    state.chromium->create_window(options, std::move(events),
        [panel](std::shared_ptr<LinuxChromiumWindow> page) {
            auto& state = panel_windows();
            if (!page) {
                LOG_WARN("[desktop] panel window: the browser did not open a page id=" + panel->id);
                close_panel(panel->serial);
                return;
            }
            panel->page = std::move(page);
            if (!find_panel(panel->serial)) {
                panel->page->close();  // 页面还没建好就被关掉了
                return;
            }
            panel->page->set_background_color(rgb_of(state.background));
            gtk_widget_show(panel->window);
            panel->page->activate();
            LOG_INFO("[desktop] panel window opened id=" + panel->id);
        });
}

// aceDesktop_openPanelWindow(url, features, devicePixelRatio, screenScale)
void handle_open_request(const std::string& args_json) {
    auto& state = panel_windows();
    const auto args = nlohmann::json::parse(args_json, nullptr, false);
    if (!state.chromium || !args.is_array() || args.size() != 4 || !args[0].is_string() ||
        !args[1].is_string()) {
        return;
    }
    const auto url = args[0].get<std::string>();
    const auto id = panel_window_request_id(state.main_url, url);
    if (!id) return;
    for (const auto& [serial, panel] : state.windows) {
        if (panel->id != *id) continue;
        if (panel->page) panel->page->activate();
        return;
    }
    const int gtk_scale = gtk_widget_get_scale_factor(state.main_window);
    const auto scale_of = [gtk_scale](const nlohmann::json& value) {
        const double scale = value.is_number() ? value.get<double>() / gtk_scale : 0.0;
        return std::isfinite(scale) && scale > 0.0 ? scale : 1.0;
    };
    open_page(build_window(url, *id, parse_panel_window_features(args[1].get<std::string>()),
                           {scale_of(args[2]), scale_of(args[3])}));
}

} // namespace

void install_linux_panel_windows(LinuxChromiumWebview& chromium, void* main_window) {
    auto& state = panel_windows();
    state.chromium = &chromium;
    state.main_window = GTK_WIDGET(main_window);
    chromium.init(kPanelWindowHostInitScript);
    chromium.init(kOpenerScript);
    chromium.bind(kOpenBinding, [&chromium](const std::string& id, const std::string& args) {
        handle_open_request(args);
        chromium.resolve(id, 0, "null");
    });
    chromium.set_navigated_handler([](const std::string& url) {
        auto& state = panel_windows();
        state.main_url = url;
        // 主页面整页跳到别的源(切换 workspace 是换端口)时,旧源的面板窗口跟着关。
        const auto windows = state.windows;
        for (const auto& [serial, panel] : windows) {
            if (main_navigation_closes_panel(panel->origin, url)) close_panel(serial);
        }
    });
}

void set_linux_panel_window_background(WindowBackgroundColor color) {
    auto& state = panel_windows();
    state.background = color;
    for (const auto& [serial, panel] : state.windows) {
        if (panel->page) panel->page->set_background_color(rgb_of(color));
    }
}

void shutdown_linux_panel_windows() {
    auto& state = panel_windows();
    if (state.chromium) state.chromium->set_navigated_handler({});
    state.chromium = nullptr;  // 不再通知主页面
    const auto windows = state.windows;
    for (const auto& [serial, panel] : windows) close_panel(serial);
}

void install_panel_window_bridge(PanelWindowBridge bridge) {
    panel_windows().bridge = std::move(bridge);
}

void eval_in_panel_windows(const std::string& js) {
    for (const auto& [serial, panel] : panel_windows().windows) {
        if (panel->page) panel->page->eval(js);
    }
}

} // namespace acecode::desktop::detail
