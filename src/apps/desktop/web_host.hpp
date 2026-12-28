#pragma once

// 极薄 wrapper over webview/webview,集中库依赖,让 main.cpp 不直接 include
// webview.h(便于以后切换到原生 WebView2 SDK 或 wxWebView 时只动这一文件)。
//
// 多 workspace 模型新增 bind / eval / native_window:
//   - bind: 注册 JS 全局函数 window.aceDesktop_xxx,从前端调用返回 JSON 字符串
//   - eval: 主线程上注入 JS,用来推送"workspace 切换"等事件
//   - native_window: 取 HWND/NSWindow*/GtkWindow*,folder picker 当 parent 用
//
// 所有方法必须在主线程上调(WebHost::run 之前 bind 安全)。

#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <memory>
#include <vector>
#include "platform/clipboard.hpp"
#include "window_size.hpp"

namespace acecode::desktop {

struct TaskbarBadge;

inline constexpr int kDefaultDesktopWindowWidth = 1280;
inline constexpr int kDefaultDesktopWindowHeight = 820;
// Allow the responsive Web UI to collapse both sidebars for a narrow transcript.
inline constexpr int kMinimumDesktopWindowWidth = 480;

class WebHostInitializationError : public std::runtime_error {
public:
    explicit WebHostInitializationError(const std::string& message)
        : std::runtime_error(message) {}
};

class WebHost {
public:
    struct PointerEvent {
        int button = 1;
        int root_x = 0;
        int root_y = 0;
        unsigned int timestamp = 0;
        bool has_position = false;
    };

    enum class StartupWindowMode {
        DefaultVisible,
        OffscreenUntilReady,
    };

    // debug=true 时启用 WebView2 默认 DevTools 入口(F12 / 右键检查)。
    // ACECode 另行保留 F11/on-demand DevTools,用于 release desktop 诊断。
    explicit WebHost(bool debug = true,
                     StartupWindowMode startup_mode = StartupWindowMode::DefaultVisible);
    ~WebHost();

    WebHost(const WebHost&) = delete;
    WebHost& operator=(const WebHost&) = delete;

    void set_title(const std::string& title);
    void set_size(int width, int height);
    // 上次退出时的主窗口位置和尺寸。Windows / Linux 在首次 set_visible(true) 时套用;
    // macOS 的窗口在 set_size 里就已显示,在这里立即套用,须在 set_size 之后调用。
    void restore_window_bounds(std::optional<SavedDesktopWindowBounds> bounds);
    // 窗口销毁时记下的位置,run() 返回后读取;窗口从未显示过时为空。
    std::optional<SavedDesktopWindowBounds> last_window_bounds() const;
    void navigate(const std::string& url);

    // 显示/隐藏 native 窗口。注意:启动路径不要用 hide-before-navigate。
    // WebView2 controller 在 hidden parent 下可能暂停渲染,导致页面一直空白。
    void set_visible(bool visible);

    // Called once when a file drop is accepted, before asynchronous work.
    // Restore OS keyboard focus without the notification TOPMOST fallback.
    bool focus_after_file_drop();

    // Transfer keyboard focus inside the already-active window; never foreground it.
    bool focus_active_webview();
    acecode::ClipboardPathsReadResult read_clipboard_paths();

    // 注入一段 JS 在每次 navigate 前执行(`window.__ACECODE_INITIAL_*` 之类常量
    // 在这里塞)。在 navigate 之前调。
    void init_script(const std::string& js);

    // 当 webview run 中时,在主线程上 eval 一段 JS。线程安全(底层 webview_dispatch)。
    void eval(const std::string& js);
    // 同上,另外在每个面板窗口(详情面板拉出的独立窗口)的页面里也执行一次。
    void eval_all_pages(const std::string& js);

    // Marshal arbitrary native work onto the WebView/UI thread. The Agent
    // Browser proxy uses this to call CoreWebView2 CDP APIs from its pipe
    // worker without violating COM apartment affinity.
    void dispatch(std::function<void()> task);

    // 打开 WebView 开发者工具。Windows 会按需启用 DevTools;非 WebView2
    // 平台目前返回 false。
    bool open_dev_tools();

    // 设置窗口打底色(快速 resize 时新暴露区域的擦除色):host/webview_widget
    // 两层窗口类背景刷 + WebView2 DefaultBackgroundColor 一起换。入参
    // "#RRGGBB" / "RRGGBB",非法形态或非 Windows 平台返回 false(哨兵,不猜)。
    // 前端 ThemeProvider 在主题变化时经 aceDesktop_setWindowBackgroundColor
    // 推送,启动默认为浅色 body 底色(window_background.hpp)。GUI 主线程 only
    // (bind 回调天然满足)。
    bool set_background_color(const std::string& color_text);

    // 页面缩放(1.0 = 100%),由 DesktopZoom 经 aceDesktop_zoomFactor 调用;
    // 目前只有 Windows(WebView2 ZoomFactor)实现,其它平台返回 false。
    bool set_zoom_factor(double factor);

    // 主题异形窗口:chamfer=true 把窗口四角按 45° 切掉(与 HUD 外框斜边重合),
    // 并用分层窗口补画阴影;glow_rgb(0xRRGGBB)给阴影加一圈主题色辉光。
    // 只有当前主题声明了切角才会打开,false 恢复普通矩形窗口。只实现了
    // Windows,其它平台返回 false。GUI 主线程 only。
    bool set_window_shape(bool chamfer, std::optional<std::uint32_t> glow_rgb);

    bool set_taskbar_badge(const TaskbarBadge& badge);

    // Frameless desktop chrome helpers. Windows uses native non-client messages,
    // Linux uses GTK move/resize/window-state APIs, and macOS uses Cocoa window
    // operations.
    bool start_window_drag(const PointerEvent& event);
    // 从 JS 端发起原生 resize:WebView2 子窗口默认会吃掉 WM_NCHITTEST,导致
    // 父窗口在子窗口覆盖区域拿不到 resize 命中。前端在窗口边缘 strip 上 mousedown
    // 时调这个方法,内部 ReleaseCapture + WM_NCLBUTTONDOWN(HT*) 让 Windows
    // 进入和"鼠标真在 NC 区按下"等价的原生 resize 循环 — Aero snap / Win+方向键
    // 这些系统手势也跟着可用。direction 见 parse_resize_direction。最大化时拒绝
    // 调用并返回 false,避免 Windows 从屏幕边拉出诡异的还原行为。
    bool start_window_resize(const std::string& direction,
                             const PointerEvent& event);
    bool minimize_window();
    bool toggle_maximize_window();
    // 当前窗口是否处于最大化状态(IsZoomed / gtk maximized / NSWindow zoomed)。
    // 前端 TopBar 在 mount 时调一次拿初始态,之后靠 set_window_state_change_handler
    // 推送的变更事件维护。
    bool is_window_maximized() const;
    // macOS 原生全屏与 zoom/maximize 是两个独立状态。其它平台当前返回 false。
    bool is_window_fullscreen() const;

    struct WebCoreInfo {
        std::string backend;
        std::string name;
        std::string version;
        std::string detail;
        std::string runtime_path;
        std::string wrapper_name;
        std::string wrapper_version;
    };

    // 返回当前 desktop shell 使用的 Web 核心运行时信息。Windows 优先报告
    // 实际 WebView2/Edge runtime;Linux 报告 WebKitGTK 或 Chromium;macOS 报告 WKWebView/WebKit。
    WebCoreInfo web_core_info() const;

    // 注册"窗口最大化/还原状态变化" handler。WM_SIZE 时检测 IsZoomed 与上次缓存
    // 是否不同,不同才触发 — SIZE_MINIMIZED → SIZE_RESTORED 之类的中间过渡不会
    // 重复抛事件。非 Windows 平台为 stub。
    using WindowStateHandler = std::function<void(bool maximized)>;
    void set_window_state_change_handler(WindowStateHandler handler);

    // macOS 进入/退出原生全屏时通知前端,用于移除/恢复 traffic-light 避让区。
    // 非 macOS 平台为 stub。
    using WindowFullscreenHandler = std::function<void(bool fullscreen)>;
    void set_window_fullscreen_change_handler(WindowFullscreenHandler handler);

    // Windows host visibility changes include minimize/restore and native
    // hide/show transitions that do not change the maximized state.
    using WindowVisibilityHandler = std::function<void(bool visible)>;
    void set_window_visibility_handler(WindowVisibilityHandler handler);

    // Native activation is not guaranteed to surface as a DOM window.focus
    // event. Register a GUI-thread activation callback so the frontend can
    // explicitly restore the chat composer focus after the Desktop window returns.
    using WindowFocusHandler = std::function<void()>;
    void set_window_focus_handler(WindowFocusHandler handler);
    using ClipboardChangedHandler = std::function<void(bool foreground, const std::string& invitation)>;
    void set_clipboard_changed_handler(ClipboardChangedHandler handler);
    void check_clipboard_invitation();
    using OpenInviteHandler = std::function<void(const std::string&)>;
    void set_open_invite_handler(OpenInviteHandler handler);

    // 主 WebView 已失效(浏览器主进程退出)且用户回到了窗口前,或用户从原生入口
    // 主动要求时调用,GUI 线程。失效的控件无法就地修复,回调负责重启程序;
    // user_initiated 为 true 表示用户明确要求,不受自动重启的限次约束。
    // 探活、会话事件日志与页面级自动重载由 WebHost 自己完成(web_host_health.hpp)。
    // 只实现了 Windows,其它平台不会调用。
    using WebviewRecoveryHandler = std::function<void(bool user_initiated)>;
    void set_webview_recovery_handler(WebviewRecoveryHandler handler);

    // 不依赖页面的「重新加载界面」:控件还在就重新加载页面,已失效就走上面的恢复
    // 回调。返回是否已发起。GUI 线程;只实现了 Windows,其它平台返回 false。
    bool reload_page();

    // Invoked when a second Desktop process asks this singleton instance to
    // foreground itself. The callback runs on the GUI thread after the native
    // focus signal is received.
    using ExistingInstanceFocusHandler = std::function<void()>;
    void set_existing_instance_focus_handler(
        ExistingInstanceFocusHandler handler);

    // 关闭请求(× / Alt+F4 / aceDesktop_closeWindow)。会先派发到
    // close_request_handler;handler 返回 true 表示已消化(典型如"隐藏到托盘"),
    // 返回 false / 未注册 → 走原 DestroyWindow 退出路径。
    bool close_window();

    // 注册"关窗请求"拦截 handler。回调返回 true → 不 DestroyWindow,留住进程。
    // 见 openspec/changes/enhance-desktop-tray-menu(close_to_tray)。
    void set_close_request_handler(std::function<bool()> handler);

    // 真正退出请求 — 绕过 close_request_handler 直接 DestroyWindow + PostQuitMessage。
    // 用于托盘 "退出" 菜单等需要无条件退出的入口。
    void request_quit();

    // 注册「系统文件拖放」handler。Windows 经 WebMessage additional objects、
    // 旧 Runtime 的原生 OLE 接收层或 file:// 导航兜底回传路径；macOS 经
    // WKWebView 拖放回传。OLE 接收层和 macOS 附带 WebView bounds 内的
    // 归一化释放点。Linux/WebKitGTK 由前端直接读
    // text/uri-list,不调本 handler。必须在 run() 之前注册。
    struct FileDropLocation {
        double x_ratio = 0.0;
        double y_ratio = 0.0;
    };
    struct FileDropContext {
        std::optional<FileDropLocation> location;
        bool coordinate_required = false;
    };
    using FileDropHandler = std::function<void(
        std::vector<std::string> paths,
        FileDropContext context)>;
    void set_file_drop_handler(FileDropHandler handler);

    // 注册同步 binding。fn 接到的是 JSON array 字符串(JS 端调时传的实参打包),
    // 返回的字符串必须是合法 JSON value(对象/数组/字符串字面/数字/null)。
    using SyncHandler = std::function<std::string(const std::string& args_json)>;
    void bind(const std::string& name, SyncHandler fn);

    // 注册异步 binding:fn 在主线程上收到实参,可以把 reply 带到任意线程,完成后
    // 调用一次(参数同样是合法 JSON value)。WebHost 析构后 reply 自动作废。
    using BindingReply = std::function<void(const std::string& result_json)>;
    using AsyncHandler = std::function<void(const std::string& args_json, BindingReply reply)>;
    void bind_async(const std::string& name, AsyncHandler fn);

    // 面板窗口的页面调用主窗口 binding:只放行内嵌浏览器那一组(消息约定与白名单见
    // panel_window_bindings.hpp)。启用之后新开的面板窗口才拿到这组函数;调用期间
    // binding_caller() 返回发起调用的面板窗口(HWND / NSWindow*),主页面发起的调用
    // 返回 nullptr。只有 Windows / macOS 有面板窗口,其它平台什么都不做。
    struct PanelWindowEvents {
        // 面板窗口要没了(销毁之前),或它的网页内容进程退出、页面要重新加载。
        std::function<void(void* window)> released;
        // 面板窗口从最小化恢复(Windows)。
        std::function<void(void* window)> restored;
    };
    void enable_panel_window_bindings(PanelWindowEvents events);
    void* binding_caller() const;

    // 阻塞,直到窗口关闭。
    void run();

    // Windows: HWND;否则 nullptr。MVP 暴露给 folder picker。
    void* native_window() const;
    // AgentBrowserHost 的 parent_window,含义见 host_webview.hpp。
    void* agent_browser_parent() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace acecode::desktop
