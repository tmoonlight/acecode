#include "panel_window_win.hpp"

#ifdef _WIN32
#include "external_url.hpp"
#include "host_window_icons_win.hpp"
#include "microphone_permission.hpp"
#include "panel_window_bindings.hpp"
#include "panel_window_bridge.hpp"
#include "panel_window_chrome_win.hpp"
#include "panel_window_policy.hpp"
#include "panel_window_state.hpp"
#include "renderer_recovery.hpp"
#include "web_host_browser_win.hpp"
#include "web_host_chrome_win.hpp"
#include "window_foreground.hpp"
#include "window_fullscreen_win.hpp"
#include "window_placement_win.hpp"

#include "utils/encoding.hpp"
#include "utils/logger.hpp"

#include <dwmapi.h>
#include <wrl.h>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace acecode::desktop::detail {

namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

constexpr wchar_t kPanelWindowClassName[] = L"ACECodePanelWindow";
constexpr DWORD kPanelWindowStyle = WS_OVERLAPPEDWINDOW;
constexpr DWORD kPanelWindowExStyle = WS_EX_APPWINDOW;
// 私有消息:WebView2 事件回调里不直接销毁 / 激活 / 重载,投递到回调返回之后再做,
// 避免在控件自己的回调栈里关掉它。
constexpr UINT kPanelDestroyMessage = WM_APP + 0x31;
constexpr UINT kPanelFocusMessage = WM_APP + 0x32;
constexpr UINT kPanelReloadMessage = WM_APP + 0x33;
// 页面自己画标题条时发来的窗口命令(panel_window_policy.hpp);拖动 / 缩放会进系统的模态
// 循环,同样投递到回调返回之后。kPanelResizeMessage 的 wParam 是 FramelessHitTestArea。
constexpr UINT kPanelDragMessage = WM_APP + 0x34;
constexpr UINT kPanelResizeMessage = WM_APP + 0x35;
constexpr UINT kPanelMinimizeMessage = WM_APP + 0x36;
constexpr UINT kPanelToggleMaximizeMessage = WM_APP + 0x37;
constexpr UINT kPanelStateMessage = WM_APP + 0x38;
// 用户点关闭按钮后,等页面处理 acecode:panel-window-closing 的上限。
constexpr UINT_PTR kPanelCloseTimer = 0xACE5;
constexpr UINT kPanelCloseTimeoutMs = 100;
constexpr DWORD kDwmUseImmersiveDarkMode = 20;  // DWMWA_USE_IMMERSIVE_DARK_MODE

struct PanelWindow {
    std::uint64_t serial = 0;
    std::string id;
    std::string url;     // 含 token,不进日志
    std::string origin;
    HWND hwnd = nullptr;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webview;
    // 建窗口时从主 WebView 读来的开关,控件就绪后照样设上。
    BOOL dev_tools = FALSE;
    BOOL context_menus = TRUE;
    BOOL accelerator_keys = TRUE;
    bool closing = false;
    bool minimized = false;
    // 页面自己画标题条:窗口没有系统标题栏(请求地址带 ace_panel_chrome=1 时)。
    bool custom_chrome = false;
    bool maximized = false;  // 上次告诉页面的最大化状态
    RendererRecoveryTracker reloads;
};

struct PanelWindows {
    // 键是进程内递增的序号:回调只按值捕获它,窗口没了就查不到,什么都不做。
    std::map<std::uint64_t, std::unique_ptr<PanelWindow>> windows;
    std::uint64_t next_serial = 1;
    HWND main_window = nullptr;
    double zoom = 1.0;
    bool quiet = false;  // 主窗口正在销毁:不再通知主页面
    bool remembered_loaded = false;
    std::optional<SavedDesktopWindowBounds> remembered;
    PanelWindowBridge bridge;  // 面板页面调用内嵌浏览器 binding 的接线
};

PanelWindows& panel_windows() {
    static PanelWindows state;
    return state;
}

PanelWindow* find_panel(std::uint64_t serial) {
    auto& windows = panel_windows().windows;
    const auto it = windows.find(serial);
    return it == windows.end() ? nullptr : it->second.get();
}

PanelWindow* panel_of(HWND hwnd) {
    return find_panel(static_cast<std::uint64_t>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA)));
}

PanelWindow* find_panel_by_id(const std::string& id) {
    for (const auto& entry : panel_windows().windows) {
        if (entry.second->id == id) return entry.second.get();
    }
    return nullptr;
}

void post_to_panel(std::uint64_t serial, UINT message) {
    if (PanelWindow* panel = find_panel(serial)) {
        ::PostMessageW(panel->hwnd, message, 0, 0);
    }
}

// 取走 WebView2 返回的字符串并释放。
std::string take_string(LPWSTR raw) {
    std::string text = raw ? wide_to_utf8(raw) : std::string{};
    ::CoTaskMemFree(raw);
    return text;
}

// 内嵌浏览器的原生视图挂在这个面板窗口上时搬回主窗口(agent_browser_surface_window.hpp)。
// 必须早于销毁窗口:子窗口会连同全部页面一起被销毁。
void release_panel_surfaces(HWND hwnd) {
    const auto release = panel_windows().bridge.release;
    if (release) release(hwnd);
}

void destroy_panel(HWND hwnd) {
    release_panel_surfaces(hwnd);
    ::DestroyWindow(hwnd);
}

// 面板页面调用内嵌浏览器那一组 binding(panel_window_bindings.hpp)。
void forward_bridge_call(const PanelWindow& panel, const PanelBridgeCall& call) {
    const std::uint64_t serial = panel.serial;
    PanelBridgeReply reply = [serial, id = call.id](const std::string& result) {
        PanelWindow* target = find_panel(serial);
        if (!target || !target->webview) return;
        target->webview->PostWebMessageAsString(
            utf8_to_wide(panel_bridge_reply(id, result)).c_str());
    };
    const auto handler = panel_windows().bridge.call;
    if (!handler) {
        reply(R"({"ok":false,"error":"panel window bridge is unavailable"})");
        return;
    }
    handler(panel.hwnd, call.name, call.args_json, std::move(reply));
}

void notify_main_page_panel_closed(const std::string& id) {
    const std::wstring script = utf8_to_wide(panel_window_closed_script(id));
    if (script.empty()) return;
    // 主 WebView 已不在(WebHost 析构、主窗口已销毁)时这里什么都不做。
    with_main_webview_core([&script](ICoreWebView2& core) {
        core.ExecuteScript(script.c_str(), nullptr);
    });
}

void resize_panel_webview(PanelWindow& panel) {
    if (!panel.controller) return;
    RECT bounds{};
    if (::GetClientRect(panel.hwnd, &bounds)) panel.controller->put_Bounds(bounds);
}

// 系统标题栏的明暗跟随页面底色(前端推来的 --ace-bg),否则深色主题下是一条白标题栏。
void apply_panel_frame_theme(HWND hwnd) {
    const BOOL dark = window_background_is_dark(g_top_border_background) ? TRUE : FALSE;
    ::DwmSetWindowAttribute(hwnd, kDwmUseImmersiveDarkMode, &dark, sizeof(dark));
}

// 把最大化状态告诉页面(它据此画「还原」图标、收起顶边的缩放把手)。
void push_panel_window_state(PanelWindow& panel) {
    if (!panel.custom_chrome || !panel.webview) return;
    panel.maximized = ::IsZoomed(panel.hwnd) != FALSE;
    panel.webview->ExecuteScript(
        utf8_to_wide(panel_window_state_script(panel.maximized, false)).c_str(), nullptr);
}

void focus_panel_window(HWND hwnd) {
    show_window_in_foreground(hwnd, [hwnd] {
        ::ShowWindow(hwnd, ::IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
    });
}

// 标题栏关闭按钮 / Alt+F4:先让页面知道,脚本回调后或超时后无条件销毁。
void request_user_close(HWND hwnd, PanelWindow* panel) {
    if (!panel || !panel->webview || panel->closing) {
        destroy_panel(hwnd);
        return;
    }
    panel->closing = true;
    ::SetTimer(hwnd, kPanelCloseTimer, kPanelCloseTimeoutMs, nullptr);
    const std::uint64_t serial = panel->serial;
    const HRESULT hr = panel->webview->ExecuteScript(
        utf8_to_wide(kPanelWindowClosingScript).c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [serial](HRESULT, LPCWSTR) -> HRESULT {
                post_to_panel(serial, kPanelDestroyMessage);
                return S_OK;
            }).Get());
    if (FAILED(hr)) destroy_panel(hwnd);
}

void on_panel_destroyed(HWND hwnd) {
    ::KillTimer(hwnd, kPanelCloseTimer);
    release_panel_surfaces(hwnd);  // 兜底:销毁路径都已先搬过,这里通常什么都不做
    auto& state = panel_windows();
    const auto serial =
        static_cast<std::uint64_t>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    const auto it = state.windows.find(serial);
    if (it == state.windows.end()) return;
    const std::unique_ptr<PanelWindow> panel = std::move(it->second);
    state.windows.erase(it);

    const bool remembers = !panel_window_is_slide_show(panel->url);
    if (const auto bounds = remembers ? capture_plain_window_bounds(hwnd) : std::nullopt) {
        state.remembered = bounds;
        state.remembered_loaded = true;
        write_panel_window_bounds(*bounds);
    }
    forget_window_fullscreen(hwnd);
    if (panel->controller) panel->controller->Close();
    panel->webview.Reset();
    panel->controller.Reset();
    LOG_INFO("[desktop] panel window closed id=" + panel->id);
    if (!state.quiet) notify_main_page_panel_closed(panel->id);
}

LRESULT CALLBACK panel_window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    // 建窗口期间(序号还没挂上)和销毁之后都查不到,下面各分支都要容忍空指针。
    PanelWindow* panel = panel_of(hwnd);
    switch (msg) {
    case WM_ERASEBKGND: {
        // 控件还没出画面、或快速缩放露出新区域时,用页面底色打底。
        RECT client{};
        ::GetClientRect(hwnd, &client);
        const WindowBackgroundColor color = g_top_border_background;
        if (HBRUSH brush = ::CreateSolidBrush(RGB(color.r, color.g, color.b))) {
            ::FillRect(reinterpret_cast<HDC>(wparam), &client, brush);
            ::DeleteObject(brush);
        }
        return 1;
    }
    case WM_NCCALCSIZE:
        if (panel && panel->custom_chrome) return panel_frameless_nc_calc(hwnd, wparam, lparam);
        break;
    case WM_NCHITTEST:
        if (panel && panel->custom_chrome) return panel_frameless_hit_test(hwnd, lparam);
        break;
    case WM_SIZE:
        if (panel && wparam != SIZE_MINIMIZED) resize_panel_webview(*panel);
        if (panel && panel->custom_chrome && wparam != SIZE_MINIMIZED &&
            panel->maximized != (wparam == SIZE_MAXIMIZED)) {
            push_panel_window_state(*panel);
        }
        if (panel && panel->minimized != (wparam == SIZE_MINIMIZED)) {
            panel->minimized = wparam == SIZE_MINIMIZED;
            // 最小化期间送来的布局把浏览器藏了,恢复后按最后一份布局重新摆放。
            const auto restored = panel_windows().bridge.restored;
            if (!panel->minimized && restored) restored(hwnd);
        }
        return 0;
    case WM_MOVE:
    case WM_MOVING:
        if (panel && panel->controller) panel->controller->NotifyParentWindowPositionChanged();
        break;
    case WM_ACTIVATE:
        if (LOWORD(wparam) != WA_INACTIVE) apply_panel_frame_theme(hwnd);
        break;
    case WM_SETFOCUS:
        if (panel && panel->controller) {
            panel->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        }
        return 0;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        UINT dpi = ::GetDpiForWindow(hwnd);
        if (dpi == 0) dpi = 96;
        info->ptMinTrackSize.x =
            window_dip_to_pixels(kMinimumPanelWindowWidthDip, static_cast<int>(dpi));
        info->ptMinTrackSize.y =
            window_dip_to_pixels(kMinimumPanelWindowHeightDip, static_cast<int>(dpi));
        return 0;
    }
    case WM_DPICHANGED:
        if (lparam) {
            const auto* suggested = reinterpret_cast<const RECT*>(lparam);
            ::SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                           suggested->right - suggested->left,
                           suggested->bottom - suggested->top,
                           SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    case WM_CLOSE:
        request_user_close(hwnd, panel);
        return 0;
    case WM_TIMER:
        if (wparam == kPanelCloseTimer) {
            ::KillTimer(hwnd, kPanelCloseTimer);
            destroy_panel(hwnd);
            return 0;
        }
        break;
    case WM_DESTROY:
        // 这里绝不能 PostQuitMessage:面板窗口关掉不等于退出程序。
        on_panel_destroyed(hwnd);
        return 0;
    default:
        if (msg == kPanelDestroyMessage) {
            destroy_panel(hwnd);
            return 0;
        }
        if (msg == kPanelFocusMessage) {
            focus_panel_window(hwnd);
            return 0;
        }
        if (msg == kPanelDragMessage) {
            start_panel_window_drag(hwnd);
            return 0;
        }
        if (msg == kPanelResizeMessage) {
            start_panel_window_resize(hwnd, static_cast<FramelessHitTestArea>(wparam));
            return 0;
        }
        if (msg == kPanelMinimizeMessage) {
            minimize_panel_window(hwnd);
            return 0;
        }
        if (msg == kPanelToggleMaximizeMessage) {
            toggle_panel_window_maximized(hwnd);
            return 0;
        }
        if (msg == kPanelStateMessage) {
            if (panel) push_panel_window_state(*panel);
            return 0;
        }
        if (msg == kPanelReloadMessage) {
            if (panel && panel->webview) {
                release_panel_surfaces(hwnd);  // 新页面就绪后会重新要回
                const HRESULT hr = panel->webview->Reload();
                if (FAILED(hr)) log_webview_setting_failure("panel window Reload", hr);
            }
            return 0;
        }
        break;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

bool ensure_panel_window_class() {
    static bool registered = false;
    if (registered) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = kPanelWindowClassName;
    wc.lpfnWndProc = panel_window_proc;
    wc.hCursor = ::LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
    // 会话图标:任务栏缩略图、Alt+Tab、标题栏里和主窗口分得开。
    wc.hIcon = session_window_icons().large_icon;
    wc.hIconSm = session_window_icons().small_icon;
    registered = ::RegisterClassExW(&wc) != 0 ||
                 ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    return registered;
}

BOOL CALLBACK collect_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM lparam) {
    auto* monitors = reinterpret_cast<std::vector<DesktopWindowMonitor>*>(lparam);
    const RECT work = monitor_work_rect(monitor);
    monitors->push_back({{work.left, work.top, work.right, work.bottom},
                         static_cast<int>(monitor_dpi(monitor))});
    return TRUE;
}

// 主窗口当前的页面缩放;读不到时用上次同步到的值。
double current_main_zoom() {
    auto& state = panel_windows();
    main_webview_health().view.with([&state](webview::webview& host) {
        auto controller_result = host.browser_controller();
        if (!controller_result.ok() || !controller_result.value()) return;
        auto* controller = static_cast<ICoreWebView2Controller*>(controller_result.value());
        double factor = 1.0;
        if (SUCCEEDED(controller->get_ZoomFactor(&factor)) && factor > 0.0) state.zoom = factor;
    });
    return state.zoom;
}

// window.open 的 features 由 WebView2 解析好了,这里只取数值(CSS 像素)。
PanelWindowFeatures read_window_features(ICoreWebView2NewWindowRequestedEventArgs* args) {
    PanelWindowFeatures features;
    ComPtr<ICoreWebView2WindowFeatures> native;
    if (FAILED(args->get_WindowFeatures(&native)) || !native) return features;
    // 接口用无符号数返回;副屏在主屏左侧 / 上方时坐标是负数,按有符号数读回来。
    const auto as_int = [](UINT32 value) {
        return static_cast<int>(static_cast<std::int32_t>(value));
    };
    BOOL has_size = FALSE;
    BOOL has_position = FALSE;
    native->get_HasSize(&has_size);
    native->get_HasPosition(&has_position);
    UINT32 value = 0;
    if (has_size) {
        if (SUCCEEDED(native->get_Width(&value))) features.width = as_int(value);
        if (SUCCEEDED(native->get_Height(&value))) features.height = as_int(value);
    }
    if (has_position) {
        if (SUCCEEDED(native->get_Left(&value))) features.left = as_int(value);
        if (SUCCEEDED(native->get_Top(&value))) features.top = as_int(value);
    }
    return features;
}

PanelWindowPlacement compute_panel_placement(const PanelWindowFeatures& features,
                                             bool custom_chrome, bool use_remembered) {
    auto& state = panel_windows();
    if (!state.remembered_loaded) {
        state.remembered = read_panel_window_bounds();
        state.remembered_loaded = true;
    }
    const HWND main_window =
        state.main_window && ::IsWindow(state.main_window) ? state.main_window : nullptr;
    const HMONITOR monitor = main_window
        ? ::MonitorFromWindow(main_window, MONITOR_DEFAULTTONEAREST)
        : ::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    const UINT dpi = monitor_dpi(monitor);
    const RECT work = monitor_work_rect(monitor);

    PanelWindowPlacementRequest request;
    request.features = features;
    request.screen_scale = static_cast<double>(dpi) / 96.0;
    request.content_scale = request.screen_scale * current_main_zoom();
    RECT frame{};
    if (custom_chrome) {
        // 没有系统标题栏:外框只比内容区多出左 / 右 / 下三条缩放边。
        request.frame = panel_frameless_frame(dpi);
    } else if (::AdjustWindowRectExForDpi(&frame, kPanelWindowStyle, FALSE, kPanelWindowExStyle,
                                          dpi)) {
        request.frame = {-frame.left, -frame.top, frame.right, frame.bottom};
    }
    request.invisible_frame = invisible_resize_frame(dpi);
    // 主窗口隐藏在托盘或最小化时拿不到有意义的位置,退回它所在显示器的工作区。
    RECT opener = work;
    if (main_window && ::IsWindowVisible(main_window) && !::IsIconic(main_window)) {
        ::GetWindowRect(main_window, &opener);
    }
    request.opener = {opener.left, opener.top, opener.right, opener.bottom};
    request.opener_monitor = {{work.left, work.top, work.right, work.bottom},
                              static_cast<int>(dpi)};
    ::EnumDisplayMonitors(nullptr, nullptr, collect_monitor,
                          reinterpret_cast<LPARAM>(&request.monitors));
    if (use_remembered) request.remembered = state.remembered;
    request.open_panels = static_cast<int>(state.windows.size());
    return place_panel_window(request);
}

// 与主 WebView 保持一致的开关:建窗口时读主 WebView 的当前值。
void read_opener_settings(ICoreWebView2& opener, PanelWindow& panel) {
    ComPtr<ICoreWebView2Settings> settings;
    if (FAILED(opener.get_Settings(&settings)) || !settings) return;
    settings->get_AreDevToolsEnabled(&panel.dev_tools);
    settings->get_AreDefaultContextMenusEnabled(&panel.context_menus);
    ComPtr<ICoreWebView2Settings3> settings3;
    if (SUCCEEDED(settings.As(&settings3)) && settings3) {
        settings3->get_AreBrowserAcceleratorKeysEnabled(&panel.accelerator_keys);
    }
}

void configure_panel_controller(PanelWindow& panel) {
    resize_panel_webview(panel);
    HRESULT hr = panel.controller->put_IsVisible(TRUE);
    if (FAILED(hr)) log_webview_setting_failure("panel window put_IsVisible", hr);
    hr = panel.controller->put_ZoomFactor(current_main_zoom());
    if (FAILED(hr)) log_webview_setting_failure("panel window put_ZoomFactor", hr);

    ComPtr<ICoreWebView2Controller2> controller2;
    if (SUCCEEDED(panel.controller.As(&controller2)) && controller2) {
        const WindowBackgroundColor color = g_top_border_background;
        controller2->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR{255, color.r, color.g, color.b});
    }
    // 拖文件进来不能把页面导航走。旧运行时没有这个开关时,file: 导航仍会被
    // 下面的跨源导航拦截挡住。
    ComPtr<ICoreWebView2Controller4> controller4;
    if (SUCCEEDED(panel.controller.As(&controller4)) && controller4) {
        hr = controller4->put_AllowExternalDrop(FALSE);
        if (FAILED(hr)) log_webview_setting_failure("panel window put_AllowExternalDrop", hr);
    } else {
        LOG_WARN("[desktop] panel window: AllowExternalDrop is unavailable on this WebView2 runtime");
    }
    install_dev_tools_shortcut(panel.controller.Get());
    if (::GetForegroundWindow() == panel.hwnd) {
        panel.controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    }
}

void configure_panel_settings(PanelWindow& panel) {
    ComPtr<ICoreWebView2Settings> settings;
    const HRESULT hr = panel.webview->get_Settings(&settings);
    if (FAILED(hr) || !settings) {
        log_webview_setting_failure("panel window get_Settings", hr);
        return;
    }
    settings->put_AreDevToolsEnabled(panel.dev_tools);
    settings->put_AreDefaultContextMenusEnabled(panel.context_menus);
    settings->put_IsStatusBarEnabled(FALSE);
    // 以下三项与主 WebView 的 configure_browser_defaults 相同。
    settings->put_IsZoomControlEnabled(FALSE);
    ComPtr<ICoreWebView2Settings3> settings3;
    if (SUCCEEDED(settings.As(&settings3)) && settings3) {
        settings3->put_AreBrowserAcceleratorKeysEnabled(panel.accelerator_keys);
    }
    ComPtr<ICoreWebView2Settings5> settings5;
    if (SUCCEEDED(settings.As(&settings5)) && settings5) {
        settings5->put_IsPinchZoomEnabled(FALSE);
    }
    ComPtr<ICoreWebView2Settings6> settings6;
    if (SUCCEEDED(settings.As(&settings6)) && settings6) {
        settings6->put_IsSwipeNavigationEnabled(FALSE);
    }
}

// 页面里的元素进出全屏(放映幻灯片)时,整个窗口跟着进出。
void follow_element_fullscreen(ICoreWebView2* core, HWND window) {
    EventRegistrationToken token{};
    const HRESULT hr = core->add_ContainsFullScreenElementChanged(
        Callback<ICoreWebView2ContainsFullScreenElementChangedEventHandler>(
            [window](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                BOOL fullscreen = FALSE;
                if (sender && SUCCEEDED(sender->get_ContainsFullScreenElement(&fullscreen))) {
                    set_window_fullscreen(window, fullscreen != FALSE);
                }
                return S_OK;
            }).Get(),
        &token);
    if (FAILED(hr)) log_webview_setting_failure("add_ContainsFullScreenElementChanged", hr);
}

void install_panel_handlers(PanelWindow& panel) {
    const std::uint64_t serial = panel.serial;
    ICoreWebView2* core = panel.webview.Get();
    EventRegistrationToken token{};
    follow_element_fullscreen(core, panel.hwnd);

    // 页面 → 原生:关闭 / 提到前台,以及内嵌浏览器那一组 binding 的调用。只认面板
    // 自己的源发来的字符串;WebMessageReceived 只收顶层文档的消息。
    core->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [serial](ICoreWebView2*,
                     ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                PanelWindow* panel = find_panel(serial);
                if (!panel || !args) return S_OK;
                LPWSTR raw_source = nullptr;
                const HRESULT source_hr = args->get_Source(&raw_source);
                const std::string source = take_string(raw_source);
                if (FAILED(source_hr) || web_origin(source) != panel->origin) return S_OK;
                LPWSTR raw_message = nullptr;
                const HRESULT message_hr = args->TryGetWebMessageAsString(&raw_message);
                const std::string message = take_string(raw_message);
                if (FAILED(message_hr)) return S_OK;
                if (const auto call = parse_panel_bridge_call(message)) {
                    forward_bridge_call(*panel, *call);
                    return S_OK;
                }
                const PanelWindowMessage command = parse_panel_window_message(message);
                UINT posted = 0;
                switch (command.command) {
                case PanelWindowCommand::Close: posted = kPanelDestroyMessage; break;
                case PanelWindowCommand::Focus: posted = kPanelFocusMessage; break;
                case PanelWindowCommand::Drag: posted = kPanelDragMessage; break;
                case PanelWindowCommand::Resize: posted = kPanelResizeMessage; break;
                case PanelWindowCommand::Minimize: posted = kPanelMinimizeMessage; break;
                case PanelWindowCommand::ToggleMaximize: posted = kPanelToggleMaximizeMessage; break;
                case PanelWindowCommand::QueryState: posted = kPanelStateMessage; break;
                case PanelWindowCommand::None: break;
                }
                // 窗口命令只在页面自己画标题条的窗口上有效。
                const bool chrome_command = posted != 0 && posted != kPanelDestroyMessage &&
                                            posted != kPanelFocusMessage;
                if (posted != 0 && (!chrome_command || panel->custom_chrome)) {
                    ::PostMessageW(panel->hwnd, posted, static_cast<WPARAM>(command.resize), 0);
                }
                return S_OK;
            }).Get(),
        &token);

    // 页面 window.close()。
    core->add_WindowCloseRequested(
        Callback<ICoreWebView2WindowCloseRequestedEventHandler>(
            [serial](ICoreWebView2*, IUnknown*) -> HRESULT {
                post_to_panel(serial, kPanelDestroyMessage);
                return S_OK;
            }).Get(),
        &token);

    core->add_DocumentTitleChanged(
        Callback<ICoreWebView2DocumentTitleChangedEventHandler>(
            [serial](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                PanelWindow* panel = find_panel(serial);
                if (!panel || !sender) return S_OK;
                LPWSTR raw_title = nullptr;
                const HRESULT hr = sender->get_DocumentTitle(&raw_title);
                const std::string title = take_string(raw_title);
                if (FAILED(hr)) return S_OK;
                ::SetWindowTextW(panel->hwnd,
                                 utf8_to_wide(panel_window_title(title)).c_str());
                return S_OK;
            }).Get(),
        &token);

    // 面板里再发起的新窗口:http(s) 交给系统浏览器,其余拒绝;绝不弹内嵌窗口。
    core->add_NewWindowRequested(
        Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                if (!args) return S_OK;
                args->put_Handled(TRUE);
                LPWSTR raw_uri = nullptr;
                const HRESULT hr = args->get_Uri(&raw_uri);
                const std::string external_url = take_string(raw_uri);
                if (FAILED(hr) || !is_safe_external_url(external_url)) return S_OK;
                const auto result = open_external_url(external_url);
                if (!result.ok) {
                    LOG_WARN("[desktop] panel window failed to open a new-window URL in the "
                             "system browser: " + result.error);
                }
                return S_OK;
            }).Get(),
        &token);

    // 顶层导航只能留在面板自己的源。
    core->add_NavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>(
            [serial](ICoreWebView2*,
                     ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                if (!args) return S_OK;
                LPWSTR raw_uri = nullptr;
                const HRESULT hr = args->get_Uri(&raw_uri);
                const std::string target = take_string(raw_uri);
                const PanelWindow* panel = find_panel(serial);
                if (FAILED(hr) || !panel || !panel_window_may_navigate(panel->origin, target)) {
                    args->put_Cancel(TRUE);
                    if (panel) {
                        LOG_WARN("[desktop] panel window blocked a navigation to another origin id=" +
                                 panel->id);
                    }
                }
                return S_OK;
            }).Get(),
        &token);

    // 剪贴板读取(终端页签右键粘贴):面板自己的源自动允许。profile 与主页面共用,
    // 不把这次放行存进 profile。
    core->add_PermissionRequested(
        Callback<ICoreWebView2PermissionRequestedEventHandler>(
            [serial](ICoreWebView2* sender,
                     ICoreWebView2PermissionRequestedEventArgs* args) -> HRESULT {
                const PanelWindow* panel = find_panel(serial);
                if (!panel || !sender || !args) return S_OK;
                COREWEBVIEW2_PERMISSION_KIND kind{};
                if (FAILED(args->get_PermissionKind(&kind)) ||
                    kind != COREWEBVIEW2_PERMISSION_KIND_CLIPBOARD_READ) return S_OK;
                LPWSTR raw_request = nullptr;
                LPWSTR raw_current = nullptr;
                const HRESULT request_hr = args->get_Uri(&raw_request);
                const HRESULT current_hr = sender->get_Source(&raw_current);
                const std::string request = take_string(raw_request);
                const std::string current = take_string(raw_current);
                if (FAILED(request_hr) || FAILED(current_hr) ||
                    web_origin(request) != panel->origin ||
                    web_origin(current) != panel->origin) return S_OK;
                ComPtr<ICoreWebView2PermissionRequestedEventArgs3> args3;
                if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(&args3))) && args3) {
                    args3->put_SavesInProfile(FALSE);
                }
                return args->put_State(COREWEBVIEW2_PERMISSION_STATE_ALLOW);
            }).Get(),
        &token);
    // 麦克风与主 WebView 同一套判定(只认本机回环源)。
    const HRESULT microphone_hr = install_microphone_permission_handler(
        core, std::make_shared<std::string>(desktop_microphone_origin(panel.url)));
    if (FAILED(microphone_hr)) {
        log_webview_setting_failure("panel window add_PermissionRequested", microphone_hr);
    }

    // 主页面的恢复逻辑会结束这个 environment 里的全部渲染进程(web_host_health.hpp),
    // 面板的也在其中:渲染进程退出后自己重新加载,按时间窗限次。浏览器主进程退出时
    // 控件已失效,关掉窗口。
    core->add_ProcessFailed(
        Callback<ICoreWebView2ProcessFailedEventHandler>(
            [serial](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                PanelWindow* panel = find_panel(serial);
                if (!panel || !args) return S_OK;
                COREWEBVIEW2_PROCESS_FAILED_KIND kind =
                    COREWEBVIEW2_PROCESS_FAILED_KIND_UNKNOWN_PROCESS_EXITED;
                args->get_ProcessFailedKind(&kind);
                const RendererFailure failure = classify_webview2_process_failure(kind);
                if (failure == RendererFailure::BrowserProcessExited) {
                    LOG_WARN("[desktop] panel window lost its browser process; closing id=" +
                             panel->id);
                    ::PostMessageW(panel->hwnd, kPanelDestroyMessage, 0, 0);
                    return S_OK;
                }
                switch (panel->reloads.on_failure(failure, health_now_ms())) {
                case RendererRecoveryAction::Reload:
                    LOG_WARN("[desktop] panel window render process exited; reloading id=" +
                             panel->id);
                    ::PostMessageW(panel->hwnd, kPanelReloadMessage, 0, 0);
                    break;
                case RendererRecoveryAction::GiveUp:
                    LOG_ERROR("[desktop] panel window render process exited again; automatic "
                              "reload limit reached id=" + panel->id);
                    break;
                case RendererRecoveryAction::Ignore:
                    break;
                }
                return S_OK;
            }).Get(),
        &token);
}

void navigate_panel(PanelWindow& panel) {
    const HRESULT hr = panel.webview->Navigate(utf8_to_wide(panel.url).c_str());
    if (FAILED(hr)) {
        log_webview_setting_failure("panel window Navigate", hr);
        ::PostMessageW(panel.hwnd, kPanelDestroyMessage, 0, 0);
    }
}

// 注入脚本登记完成后再导航,保证第一个文档就带着 __ACECODE_PANEL_WINDOW_NATIVE__
// (以及内嵌浏览器可用时 panel_agent_browser_init_script 的标记)。
void start_panel_navigation(PanelWindow& panel) {
    const std::uint64_t serial = panel.serial;
    std::string init_script = kPanelWindowInitScript;
    if (panel.custom_chrome) init_script += "\n" + panel_window_chrome_init_script("windows");
    if (const auto& extra = panel_windows().bridge.init_script; !extra.empty()) {
        init_script += "\n" + extra;
    }
    const HRESULT hr = panel.webview->AddScriptToExecuteOnDocumentCreated(
        utf8_to_wide(init_script).c_str(),
        Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
            [serial](HRESULT error, LPCWSTR) -> HRESULT {
                PanelWindow* panel = find_panel(serial);
                if (!panel || !panel->webview) return S_OK;
                if (FAILED(error)) {
                    log_webview_setting_failure("panel window init script", error);
                }
                navigate_panel(*panel);
                return S_OK;
            }).Get());
    if (FAILED(hr)) {
        log_webview_setting_failure("panel window AddScriptToExecuteOnDocumentCreated", hr);
        navigate_panel(panel);
    }
}

void on_panel_controller_created(std::uint64_t serial,
                                 HRESULT result,
                                 ICoreWebView2Controller* controller) {
    PanelWindow* panel = find_panel(serial);
    if (!panel) {
        // 控件还没建好窗口就被关掉了。
        if (controller) controller->Close();
        return;
    }
    ComPtr<ICoreWebView2> webview;
    if (FAILED(result) || !controller || FAILED(controller->get_CoreWebView2(&webview)) ||
        !webview) {
        LOG_WARN("[desktop] panel window WebView creation failed id=" + panel->id +
                 ", hr=" + std::to_string(static_cast<long>(result)));
        if (controller) controller->Close();
        ::PostMessageW(panel->hwnd, kPanelDestroyMessage, 0, 0);
        return;
    }
    panel->controller = controller;
    panel->webview = webview;
    configure_panel_controller(*panel);
    configure_panel_settings(*panel);
    install_panel_handlers(*panel);
    start_panel_navigation(*panel);
}

// 建窗口并发起控件创建。返回 false 表示窗口没建起来(调用方负责通知主页面);
// 窗口建起来之后的失败都走 WM_DESTROY,由那里通知。
bool open_panel_window(ICoreWebView2& opener,
                       ICoreWebView2NewWindowRequestedEventArgs* args,
                       const std::string& url,
                       const std::string& id) {
    ComPtr<ICoreWebView2_2> opener2;
    ComPtr<ICoreWebView2Environment> environment;
    if (FAILED(opener.QueryInterface(IID_PPV_ARGS(&opener2))) || !opener2 ||
        FAILED(opener2->get_Environment(&environment)) || !environment) {
        LOG_WARN("[desktop] panel window: the main WebView environment is unavailable id=" + id);
        return false;
    }
    if (!ensure_panel_window_class()) {
        LOG_WARN("[desktop] panel window: window class registration failed, last_error=" +
                 std::to_string(::GetLastError()));
        return false;
    }

    auto& state = panel_windows();
    // 这份前端会自己画标题条(地址里声明了)才去掉系统标题栏;旧前端保留系统标题栏。
    const bool custom_chrome = panel_window_wants_custom_chrome(url);
    const PanelWindowPlacement placement = compute_panel_placement(
        read_window_features(args), custom_chrome, !panel_window_is_slide_show(url));
    auto panel = std::make_unique<PanelWindow>();
    panel->serial = state.next_serial++;
    panel->id = id;
    panel->url = url;
    panel->origin = web_origin(url);
    panel->custom_chrome = custom_chrome;
    read_opener_settings(opener, *panel);

    const HWND hwnd = ::CreateWindowExW(
        kPanelWindowExStyle, kPanelWindowClassName,
        utf8_to_wide(kPanelWindowFallbackTitle).c_str(), kPanelWindowStyle,
        placement.rect.left, placement.rect.top,
        normalized_window_extent(placement.rect.left, placement.rect.right),
        normalized_window_extent(placement.rect.top, placement.rect.bottom),
        nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) {
        LOG_WARN("[desktop] panel window: CreateWindowEx failed, last_error=" +
                 std::to_string(::GetLastError()));
        return false;
    }
    panel->hwnd = hwnd;
    const std::uint64_t serial = panel->serial;
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, static_cast<LONG_PTR>(serial));
    state.windows.emplace(serial, std::move(panel));
    // 建窗口时序号还没挂上,第一次算外框走的是默认处理:挂上之后让系统重新算一次。
    if (custom_chrome) refresh_panel_frame(hwnd);
    apply_panel_frame_theme(hwnd);
    ::ShowWindow(hwnd, placement.maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
    ::SetForegroundWindow(hwnd);
    LOG_INFO("[desktop] panel window opened id=" + id);

    const HRESULT hr = environment->CreateCoreWebView2Controller(
        hwnd,
        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [serial](HRESULT result, ICoreWebView2Controller* controller) -> HRESULT {
                on_panel_controller_created(serial, result, controller);
                return S_OK;
            }).Get());
    if (FAILED(hr)) {
        log_webview_setting_failure("panel window CreateCoreWebView2Controller", hr);
        destroy_panel(hwnd);
    }
    return true;
}

} // namespace

bool handle_panel_window_request(ICoreWebView2* opener,
                                 ICoreWebView2NewWindowRequestedEventArgs* args,
                                 const std::string& request_url) {
    if (!opener || !args) return false;
    LPWSTR raw_source = nullptr;
    const HRESULT source_hr = opener->get_Source(&raw_source);
    const std::string source = take_string(raw_source);
    if (FAILED(source_hr)) return false;
    const auto id = panel_window_request_id(source, request_url);
    if (!id) return false;

    args->put_Handled(TRUE);
    if (const PanelWindow* existing = find_panel_by_id(*id)) {
        ::PostMessageW(existing->hwnd, kPanelFocusMessage, 0, 0);
        return true;
    }
    if (!open_panel_window(*opener, args, request_url, *id)) {
        notify_main_page_panel_closed(*id);
    }
    return true;
}

void install_panel_window_host(ICoreWebView2Controller* controller, ICoreWebView2* core) {
    if (!controller || !core) return;
    auto& state = panel_windows();
    state.quiet = false;
    HWND parent = nullptr;
    if (SUCCEEDED(controller->get_ParentWindow(&parent)) && parent) {
        state.main_window = ::GetAncestor(parent, GA_ROOT);
        follow_element_fullscreen(core, state.main_window);
    }
    double zoom = 1.0;
    if (SUCCEEDED(controller->get_ZoomFactor(&zoom)) && zoom > 0.0) state.zoom = zoom;

    // 告诉主页面「这个桌面壳会承接面板窗口」。调用方已经装好 NewWindowRequested,
    // 登记请求按先后顺序完成,早于之后才发起的首次导航。
    const HRESULT script_hr = core->AddScriptToExecuteOnDocumentCreated(
        utf8_to_wide(kPanelWindowHostInitScript).c_str(),
        Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
            [](HRESULT error, LPCWSTR) -> HRESULT {
                if (FAILED(error)) {
                    log_webview_setting_failure("panel window host marker script", error);
                }
                return S_OK;
            }).Get());
    if (FAILED(script_hr)) {
        log_webview_setting_failure("AddScriptToExecuteOnDocumentCreated for panel window host",
                                    script_hr);
    }

    // 主窗口的页面缩放变了,开着的面板窗口跟着变。
    EventRegistrationToken zoom_token{};
    controller->add_ZoomFactorChanged(
        Callback<ICoreWebView2ZoomFactorChangedEventHandler>(
            [](ICoreWebView2Controller* sender, IUnknown*) -> HRESULT {
                double factor = 1.0;
                if (!sender || FAILED(sender->get_ZoomFactor(&factor)) || !(factor > 0.0)) {
                    return S_OK;
                }
                auto& state = panel_windows();
                state.zoom = factor;
                for (const auto& entry : state.windows) {
                    if (entry.second->controller) entry.second->controller->put_ZoomFactor(factor);
                }
                return S_OK;
            }).Get(),
        &zoom_token);

    // 主页面整页跳到别的源(切换 workspace 是换端口)时,旧源的面板窗口跟着关。
    EventRegistrationToken navigation_token{};
    core->add_NavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                if (!args) return S_OK;
                LPWSTR raw_uri = nullptr;
                const HRESULT hr = args->get_Uri(&raw_uri);
                const std::string target = take_string(raw_uri);
                if (FAILED(hr)) return S_OK;
                for (const auto& entry : panel_windows().windows) {
                    if (main_navigation_closes_panel(entry.second->origin, target)) {
                        ::PostMessageW(entry.second->hwnd, kPanelDestroyMessage, 0, 0);
                    }
                }
                return S_OK;
            }).Get(),
        &navigation_token);
}

void close_all_panel_windows() {
    auto& state = panel_windows();
    state.quiet = true;
    std::vector<HWND> windows;
    windows.reserve(state.windows.size());
    for (const auto& entry : state.windows) windows.push_back(entry.second->hwnd);
    for (const HWND hwnd : windows) {
        if (hwnd && ::IsWindow(hwnd)) destroy_panel(hwnd);
    }
    // 兜底:窗口已不在但条目还留着的,也要在 COM 套间退出前把控件关掉。
    for (const auto& entry : state.windows) {
        if (entry.second->controller) entry.second->controller->Close();
    }
    state.windows.clear();
}

void install_panel_window_bridge(PanelWindowBridge bridge) {
    panel_windows().bridge = std::move(bridge);
}

void eval_in_panel_windows(const std::string& js) {
    const std::wstring script = utf8_to_wide(js);
    for (const auto& entry : panel_windows().windows) {
        if (entry.second->webview) entry.second->webview->ExecuteScript(script.c_str(), nullptr);
    }
}

} // namespace acecode::desktop::detail
#endif
