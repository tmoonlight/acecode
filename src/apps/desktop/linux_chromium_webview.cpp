#include "linux_chromium_webview.hpp"

#include "agent_browser_host.hpp"
#include "external_url.hpp"
#include "linux_chromium_page_script.hpp"
#include "linux_web_engine_policy.hpp"
#include "microphone_permission.hpp"
#include "renderer_recovery.hpp"
#include "window_background.hpp"

#include "ipc/agent_browser_runtime.hpp"
#include "utils/logger.hpp"
#include "utils/state_file.hpp"

#include <nlohmann/json.hpp>

#include <gtk/gtk.h>

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <map>
#include <optional>
#include <string_view>
#include <utility>

// 主程序还链着 webview 0.12.0(WebKitGTK 后端),类名相同而内容不同。给这一份换个命名空间,
// 否则两份内联函数会在链接时混用。
#define webview acecode_chromium_webview
#include "webview/detail/backends/linux_chromium.hh"

// X11 头文件定义了 None / Status 等宏,放在所有其它头文件之后。
#include <gdk/gdkx.h>
#include <X11/Xproto.h>

// 声明在 X11/Xlibint.h 里,那个头文件会带进 min / max 等宏,所以单独声明。
extern "C" {
using WireToEventHandler = Bool (*)(Display*, XEvent*, xEvent*);
WireToEventHandler XESetWireToEvent(Display*, int, WireToEventHandler);
}

namespace acecode::desktop {
namespace {

using Engine = acecode_chromium_webview::detail::chromium_engine;
namespace chromium = acecode_chromium_webview::detail::chromium;

bool g_try_chromium = false;

std::string environment_value(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

// 用户用 GDK_BACKEND 明确排除了 X11 时,强行要求 X11 会让 GTK 打不开。
bool gdk_backend_allows_x11(const std::string& value) {
    if (value.empty()) return true;
    std::string_view rest = value;
    while (!rest.empty()) {
        const auto end = std::min(rest.find(','), rest.size());
        const auto name = rest.substr(0, end);
        if (name == "x11" || name == "*") return true;
        rest.remove_prefix(std::min(end + 1, rest.size()));
    }
    return false;
}

// snap / flatpak 的入口文件不随浏览器更新而变,没法靠它判断版本变没变;它们自动更新,
// 也不会太旧,所以不记。
std::optional<ChromiumExecutable> describe_executable(const chromium::installation& browser) {
    if (browser.format != chromium::package_format::native) return std::nullopt;
    ChromiumExecutable executable;
    executable.path = chromium::get_real_path(browser.executable);
    struct stat info {};
    if (::stat(executable.path.c_str(), &info) != 0) return std::nullopt;
    executable.size = info.st_size;
    executable.modified_at = info.st_mtime;
    return executable;
}

bool is_usable(const nlohmann::json& state, const chromium::installation& browser) {
    const auto executable = describe_executable(browser);
    return !executable || !is_known_too_old_chromium(state, *executable);
}

std::int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// GDK 自己消化了拖放和焦点消息,不会交给 gdk_window_add_filter 的过滤函数,只能在 Xlib
// 解码时截下来。这几类消息本来就该由浏览器处理,GTK 不需要再看到。
//
// 只在 GTK 主线程读写;钩子装上后不拆(别的代码可能又接在它后面),没有目标时原样放行。
struct ClientMessageTap {
    using Target = std::function<void(const xcb_client_message_event_t&)>;

    WireToEventHandler previous = nullptr;
    Display* display = nullptr;
    // 我们的每个顶层窗口各把消息交给谁。
    std::map<Window, Target> targets;
    Engine* engine = nullptr;
    Atom protocols = 0;
    Atom take_focus = 0;
    std::array<Atom, 6> drag_and_drop{};
};
ClientMessageTap g_client_messages;

Bool tap_client_message(Display* display, XEvent* event, xEvent* wire) {
    auto& tap = g_client_messages;
    if (!tap.previous(display, event, wire)) return False;
    if (!tap.engine || display != tap.display || !tap.targets.count(event->xclient.window)) {
        return True;
    }
    const auto& message = event->xclient;
    const bool wanted = message.message_type == tap.protocols
        ? static_cast<Atom>(message.data.l[0]) == tap.take_focus
        : std::find(tap.drag_and_drop.begin(), tap.drag_and_drop.end(), message.message_type) !=
            tap.drag_and_drop.end();
    if (!wanted) return True;
    xcb_client_message_event_t copy{};
    copy.response_type = XCB_CLIENT_MESSAGE;
    copy.format = 32;
    copy.window = static_cast<xcb_window_t>(message.window);
    copy.type = static_cast<xcb_atom_t>(message.message_type);
    for (int i = 0; i < 5; ++i) {
        copy.data.data32[i] = static_cast<std::uint32_t>(message.data.l[i]);
    }
    // Xlib 正在解码,不能在这里再发请求。
    tap.engine->dispatch([copy] {
        const auto target = g_client_messages.targets.find(copy.window);
        if (target != g_client_messages.targets.end()) target->second(copy);
    });
    return False;
}

void watch_client_messages(GdkWindow* window, ClientMessageTap::Target target) {
    auto& tap = g_client_messages;
    Display* display = GDK_WINDOW_XDISPLAY(window);
    const auto atom = [display](const char* name) { return XInternAtom(display, name, False); };
    tap.targets[GDK_WINDOW_XID(window)] = std::move(target);
    tap.protocols = atom("WM_PROTOCOLS");
    tap.take_focus = atom("WM_TAKE_FOCUS");
    tap.drag_and_drop = {atom("XdndEnter"), atom("XdndPosition"), atom("XdndStatus"),
                         atom("XdndLeave"), atom("XdndDrop"), atom("XdndFinished")};
    if (tap.display == display) return;
    tap.display = display;
    tap.previous = XESetWireToEvent(display, ClientMessage, tap_client_message);
}

using NativeWindow = acecode_chromium_webview::detail::chromium_window;

// GtkWindow 交给浏览器用之前的准备。返回 0 表示它不是 X11 窗口。
xcb_window_t prepare_native_window(GtkWidget* window, ClientMessageTap::Target target) {
    GdkWindow* native = gtk_widget_get_window(window);
    if (!GDK_IS_X11_WINDOW(native)) return 0;
    watch_client_messages(native, std::move(target));
    // 浏览器用的是另一条 X11 连接,确保它看得到这个窗口。
    gdk_display_sync(gdk_window_get_display(native));
    return static_cast<xcb_window_t>(GDK_WINDOW_XID(native));
}

// 主窗口之外的窗口,按 GtkWindow 查。引擎没了之后 engine 为空。
struct ChromiumWindows {
    Engine* engine = nullptr;
    std::map<void*, std::weak_ptr<NativeWindow>> windows;
};

class ChromiumWindow final : public LinuxChromiumWindow {
public:
    explicit ChromiumWindow(std::shared_ptr<NativeWindow> window) : window_(std::move(window)) {}

    void navigate(const std::string& url) override { window_->navigate(url); }
    void reload() override { window_->send_cdp_command("Page.reload"); }
    void eval(const std::string& js) override { window_->eval(js); }
    void activate() override {
        window_->show();
        window_->focus();
    }
    void set_background_color(std::uint32_t rgb) override { window_->set_background_color(rgb); }
    void close() override { window_->close(); }

private:
    std::shared_ptr<NativeWindow> window_;
};

class ChromiumView final : public LinuxChromiumView {
public:
    using View = acecode_chromium_webview::detail::chromium_view;

    ChromiumView(std::shared_ptr<View> view, std::shared_ptr<ChromiumWindows> windows)
        : view_(std::move(view)), windows_(std::move(windows)) {}
    ~ChromiumView() override { close(); }

    void send_command(const std::string& method, const std::string& params_json,
                      CommandHandler handler) override {
        const auto sent = view_->send_cdp_command(method, params_json,
            [handler](const chromium::cdp_response& response) {
                if (handler) handler(response.ok, response.result);
            });
        if (!sent.ok() && handler) handler(false, "the page is closed");
    }
    void set_event_handler(
        std::function<void(const std::string&, const std::string&)> handler) override {
        view_->set_event_handler(std::move(handler));
    }
    void set_new_window_handler(std::function<void(const std::string&)> handler) override {
        view_->set_new_window_handler(std::move(handler));
    }
    void set_closed_handler(std::function<void()> handler) override {
        view_->set_closed_handler(std::move(handler));
    }
    void move_to_window(void* window) override {
        if (!windows_->engine) return;
        const auto found = windows_->windows.find(window);
        const auto target =
            found == windows_->windows.end() ? nullptr : found->second.lock();
        if (target) target->adopt_view(*view_);
        else windows_->engine->adopt_view(*view_);
    }
    void set_bounds(int x, int y, int width, int height) override {
        view_->set_bounds(x, y, width, height);
    }
    void set_occlusions(const std::vector<AgentBrowserOcclusionRect>& occlusions) override {
        std::vector<chromium::cutout> cutouts;
        for (const auto& rect : occlusions) {
            cutouts.push_back({{rect.x, rect.y, rect.width, rect.height}, rect.radius,
                               rect.square_corners});
        }
        view_->set_cutouts(cutouts);
    }
    void set_visible(bool visible) override { view_->set_visible(visible); }
    void set_drawing_while_hidden(bool enabled) override {
        view_->set_drawing_while_hidden(enabled);
    }
    void set_input_enabled(bool enabled) override { view_->set_input_enabled(enabled); }
    void focus() override { view_->focus(); }
    void open_developer_tools() override { view_->open_devtools(); }
    void close() override {
        if (std::exchange(closed_, true)) return;
        view_->set_event_handler({});
        view_->set_closed_handler({});
        view_->set_new_window_handler([](const std::string&) {});
        view_->set_visible(false);
        view_->close();
    }
    std::string target_id() const override { return view_->target_id(); }

private:
    std::shared_ptr<View> view_;
    std::shared_ptr<ChromiumWindows> windows_;
    bool closed_ = false;
};

} // namespace

struct LinuxChromiumWebview::Impl {
    ~Impl() {
        closing = true;
        g_client_messages.engine = nullptr;
        g_client_messages.targets.clear();
        windows->engine = nullptr;
        if (window) {
            gtk_widget_hide(window);
            gdk_display_flush(gtk_widget_get_display(window));
        }
        // 先等浏览器退出再销毁它所在的窗口。
        engine.reset();
        if (after_exit) after_exit();
        if (window) gtk_widget_destroy(window);
    }

    xcb_window_t create_window() {
        if (!window) {
            window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
            gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
            // 焦点要直接给浏览器的窗口(ICCCM 的 globally active)。给了 GTK 再转交的话,
            // 每次点击都会先失一次焦点,下拉菜单一打开就关。
            gtk_window_set_accept_focus(GTK_WINDOW(window), FALSE);
            gtk_widget_realize(window);
        }
        return prepare_native_window(window, [windows = windows](const auto& message) {
            if (windows->engine) windows->engine->handle_client_message(message);
        });
    }

    void on_page_event(const std::string& method, const std::string& params) {
        if (method == "Page.frameNavigated" && navigated) {
            const auto frame = nlohmann::json::parse(params, nullptr, false).value(
                "frame", nlohmann::json::object());
            if (!frame.contains("parentId")) navigated(frame.value("url", std::string{}));
        }
        if (method != "Inspector.targetCrashed") return;
        const auto action =
            recovery.on_failure(RendererFailure::RenderProcessExited, steady_now_ms());
        const bool reload = action == RendererRecoveryAction::Reload;
        LOG_WARN(std::string("[desktop] chromium page crashed, ") +
                 (reload ? "reloading" : "too many reloads, giving up"));
        if (reload) engine->send_cdp_command("Page.reload");
    }

    void set_permission(const std::string& origin, const char* name, const char* setting) {
        const nlohmann::json params{
            {"origin", origin}, {"permission", {{"name", name}}}, {"setting", setting}};
        engine->send_cdp_command("Browser.setPermission", params.dump(),
            [name = std::string(name)](const chromium::cdp_response& response) {
                if (!response.ok) {
                    LOG_WARN("[desktop] chromium permission " + name + ": " + response.result);
                }
            });
    }

    // 开始收尾了。引擎析构时会把排着队的任务跑完,那时 engine 已经置空,这些任务用到的别的
    // 对象也已经不在,所以都不再执行。
    bool closing = false;
    GtkWidget* window = nullptr;
    // 引擎持有的回调都借用这个 Impl;析构函数先放掉引擎,之后不会再有回调。
    std::unique_ptr<Engine> engine;
    std::shared_ptr<ChromiumWindows> windows = std::make_shared<ChromiumWindows>();
    std::function<void(const std::string&)> navigated;
    std::function<void()> browser_gone;
    std::function<void()> after_exit;
    RendererRecoveryTracker recovery;
};

void prepare_linux_web_engine(const std::string& configured_engine) {
    g_try_chromium = false;
    ::unsetenv(kAgentBrowserDesktopEnvironment);
    const auto wanted = effective_linux_web_engine(
        configured_engine, environment_value("ACECODE_LINUX_WEB_ENGINE"));
    const auto use_webkit = [](const std::string& reason) {
        LOG_INFO("[desktop] using WebKitGTK: " + reason);
    };
    if (wanted == LinuxWebEngine::WebKitGtk) return use_webkit("configured");
    if (!gdk_backend_allows_x11(environment_value("GDK_BACKEND"))) {
        return use_webkit("GDK_BACKEND excludes x11");
    }
    int screen = 0;
    xcb_connection_t* connection = xcb_connect(nullptr, &screen);
    const bool has_x11 = connection && !xcb_connection_has_error(connection);
    if (connection) xcb_disconnect(connection);
    if (!has_x11) return use_webkit("no X11 or XWayland display");
    const auto browsers = chromium::locate();
    const auto state = read_state_json();
    if (std::none_of(browsers.begin(), browsers.end(),
                     [&state](const auto& browser) { return is_usable(state, browser); })) {
        return use_webkit(browsers.empty() ? "no Chromium-based browser is installed"
                                           : "installed Chromium-based browsers are too old");
    }
    gdk_set_allowed_backends("x11");
    ::setenv(kAgentBrowserDesktopEnvironment, "1", 1);
    g_try_chromium = true;
}

LinuxChromiumWebview::LinuxChromiumWebview(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}
LinuxChromiumWebview::~LinuxChromiumWebview() = default;

std::unique_ptr<LinuxChromiumWebview> LinuxChromiumWebview::create(bool debug) {
    if (!g_try_chromium || !gtk_init_check(nullptr, nullptr)) return nullptr;
    auto impl = std::make_unique<Impl>();
    Impl* self = impl.get();
    acecode_chromium_webview::detail::chromium_options options;
    options.min_browser_version = kMinimumChromiumVersion;
    options.frameless = true;
    options.disable_browser_shortcuts = true;
    // 不需要浏览器自己的联网更新、同步和扩展。内嵌浏览器打开本机网页时,页面要能读它旁边的
    // 文件;界面是 http 页面,不受这一条影响。
    options.arguments = {"--disable-background-networking", "--disable-component-update",
                         "--disable-sync", "--disable-extensions", "--disable-default-apps",
                         "--allow-file-access-from-files",
                         "--disable-features=MediaRouter,OptimizationHints"};
    options.filter = [state = read_state_json()](const chromium::installation& browser) {
        return is_usable(state, browser);
    };
    options.on_too_old = [](const chromium::installation& browser, const std::string& version) {
        LOG_INFO("[desktop] " + browser.executable + " is too old (" + version + ")");
        const auto executable = describe_executable(browser);
        if (!executable) return;
        update_state_json([&executable, &version](nlohmann::json& state) {
            remember_too_old_chromium(state, *executable, version);
            return true;
        });
    };
    options.get_window = [self] { return self->create_window(); };
    const auto started = steady_now_ms();
    try {
        impl->engine = std::make_unique<Engine>(debug, nullptr, options);
    } catch (const std::exception& error) {
        LOG_WARN(std::string("[desktop] Chromium could not be used, falling back to WebKitGTK: ") +
                 error.what());
        return nullptr;
    }
    auto& engine = *impl->engine;
    g_client_messages.engine = &engine;
    impl->windows->engine = &engine;
    LOG_INFO("[desktop] using " + engine.browser_version() + " from " +
             engine.browser().executable + ", started in " +
             std::to_string(steady_now_ms() - started) + " ms");

    engine.set_new_window_handler([](const std::string& url) {
        const auto opened = open_external_url(url);
        if (!opened.ok) LOG_WARN("[desktop] could not open a new window: " + opened.error);
    });
    engine.set_cdp_event_handler([self](const std::string& method, const std::string& params) {
        self->on_page_event(method, params);
    });
    engine.set_browser_gone_handler([self] {
        LOG_ERROR("[desktop] the Chromium process is gone");
        if (self->browser_gone) self->browser_gone();
        else self->engine->terminate();
    });
    engine.send_cdp_command("Inspector.enable");
    engine.init(kLinuxChromiumPageScript);
    constexpr auto background = kDefaultWindowBackground;
    engine.set_background_color(background.r << 16U | background.g << 8U | background.b);
    // 排在 WebHost 的处理之后(它可以改成隐藏到托盘)。返回 TRUE:窗口要留到浏览器退出。
    g_signal_connect_after(impl->window, "delete-event",
        G_CALLBACK(+[](GtkWidget* window, GdkEvent*, gpointer data) -> gboolean {
            gtk_widget_hide(window);
            static_cast<Impl*>(data)->engine->terminate();
            return TRUE;
        }), self);
    return std::make_unique<LinuxChromiumWebview>(std::move(impl));
}

void* LinuxChromiumWebview::window() const { return impl_->window; }

void LinuxChromiumWebview::set_title(const std::string& title) {
    gtk_window_set_title(GTK_WINDOW(impl_->window), title.c_str());
}

void LinuxChromiumWebview::set_size(int width, int height) {
    gtk_window_resize(GTK_WINDOW(impl_->window), width, height);
    gtk_widget_show(impl_->window);
}

void LinuxChromiumWebview::navigate(const std::string& url) {
    // 与另外两个平台相同:只有原生代码打开的本机页面能用麦克风。
    const auto origin = desktop_microphone_origin(url);
    if (!origin.empty()) {
        impl_->set_permission(origin, "microphone", "granted");
        impl_->set_permission(origin, "camera", "denied");
        impl_->set_permission(origin, "clipboard-read", "granted");
        // 放映幻灯片时要知道第二块屏幕在哪。
        impl_->set_permission(origin, "window-management", "granted");
    }
    impl_->engine->navigate(url);
}

void LinuxChromiumWebview::init(const std::string& js) { impl_->engine->init(js); }
void LinuxChromiumWebview::eval(const std::string& js) { impl_->engine->eval(js); }
void LinuxChromiumWebview::dispatch(std::function<void()> task) {
    impl_->engine->dispatch([impl = impl_.get(), task = std::move(task)] {
        if (!impl->closing) task();
    });
}
void LinuxChromiumWebview::run() { impl_->engine->run(); }
void LinuxChromiumWebview::terminate() { impl_->engine->terminate(); }

void LinuxChromiumWebview::bind(const std::string& name, BindingHandler handler) {
    impl_->engine->bind(name, [impl = impl_.get(), handler = std::move(handler)](
                                  const std::string& id, const std::string& args, void*) {
        if (!impl->closing) handler(id, args);
    }, nullptr);
}

void LinuxChromiumWebview::resolve(const std::string& id, int status,
                                   const std::string& result_json) {
    impl_->engine->resolve(id, status, result_json);
}

bool LinuxChromiumWebview::focus_page() { return impl_->engine->focus().ok(); }

void LinuxChromiumWebview::activate() { impl_->engine->show(); }

void LinuxChromiumWebview::set_background_color(std::uint32_t rgb) {
    impl_->engine->set_background_color(rgb);
}

void LinuxChromiumWebview::set_browser_gone_handler(std::function<void()> handler) {
    impl_->browser_gone = std::move(handler);
}

void LinuxChromiumWebview::create_view(
    const std::string& profile,
    std::function<void(std::shared_ptr<LinuxChromiumView>)> handler) {
    acecode_chromium_webview::detail::chromium_view_options options;
    options.profile = profile;
    options.disable_browser_shortcuts = true;
    const auto created = impl_->engine->create_view(options,
        [handler, windows = impl_->windows](const std::shared_ptr<ChromiumView::View>& view) {
            if (view) view->set_visible(false);
            handler(view ? std::make_shared<ChromiumView>(view, windows) : nullptr);
        });
    if (!created.ok()) handler(nullptr);
}

void LinuxChromiumWebview::create_window(
    const LinuxChromiumWindowOptions& options, LinuxChromiumWindowEvents events,
    std::function<void(std::shared_ptr<LinuxChromiumWindow>)> handler) {
    // 窗口建好之前发来的消息没有人要;建好之后一定先于销毁 GtkWindow 收到 closed。
    const auto current = std::make_shared<std::weak_ptr<NativeWindow>>();
    acecode_chromium_webview::detail::chromium_window_options native;
    native.window = prepare_native_window(GTK_WIDGET(options.window),
        [current](const xcb_client_message_event_t& message) {
            if (const auto window = current->lock()) window->handle_client_message(message);
        });
    if (native.window == 0) return handler(nullptr);
    native.url = options.url;
    native.frameless = options.frameless;
    native.disable_browser_shortcuts = true;
    // 与另外两个平台一样,拖文件进来什么都不做(里面的网页视图照常接收)。
    native.accepts_drops = false;
    native.scripts = options.scripts;
    const auto forget = [gtk_window = options.window, id = native.window, windows = impl_->windows] {
        g_client_messages.targets.erase(id);
        windows->windows.erase(gtk_window);
    };
    const auto created = impl_->engine->create_window(native,
        [current, forget, handler, events = std::move(events), gtk_window = options.window,
         windows = impl_->windows](const std::shared_ptr<NativeWindow>& window) {
            if (!window) {
                forget();
                return handler(nullptr);
            }
            *current = window;
            windows->windows[gtk_window] = window;
            window->set_message_handler(events.message);
            window->set_new_window_handler(events.new_window);
            window->set_event_handler(events.page_event);
            window->set_closed_handler([forget, closed = events.closed] {
                forget();
                if (closed) closed();
            });
            // 关窗由 GTK 的 delete-event 通知,走不到这里。
            window->set_close_handler([] {});
            handler(std::make_shared<ChromiumWindow>(window));
        });
    if (!created.ok()) {
        forget();
        handler(nullptr);
    }
}

void LinuxChromiumWebview::set_navigated_handler(std::function<void(const std::string&)> handler) {
    impl_->navigated = std::move(handler);
}

std::string LinuxChromiumWebview::user_data_path() const {
    return impl_->engine->user_data_path();
}

void LinuxChromiumWebview::run_after_browser_exit(std::function<void()> task) {
    impl_->after_exit = std::move(task);
}

std::string LinuxChromiumWebview::browser_version() const {
    return impl_->engine->browser_version();
}

std::string LinuxChromiumWebview::browser_executable() const {
    return impl_->engine->browser().executable;
}

} // namespace acecode::desktop
