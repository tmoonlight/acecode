#pragma once

// 面板窗口(右侧详情面板「拉出」成独立系统窗口)的纯判断逻辑,不依赖任何平台 API。
//
// 网页与原生之间的约定:
//   - 主页面 window.open(url, target, "popup=1,width=..,height=..[,left=..,top=..]"),
//     url 与主页面同源且 query 带 ace_panel=<id>;原生接管成独立顶层窗口,页面里
//     window.open 得到 null。
//   - 面板页面 → 原生:Windows 经 chrome.webview.postMessage 发下面两个字符串,
//     macOS 经 webkit.messageHandlers.acecodePanelWindow 发 'close' / 'focus'。
//     Linux(用 Chromium 显示界面时)由桌面壳在面板页面里提供同名同形的
//     chrome.webview,消息与 Windows 相同。
//   - 原生 → 面板页面:每个文档先注入 kPanelWindowInitScript;用户点标题栏关闭
//     按钮时先派发 acecode:panel-window-closing,随后无条件销毁窗口。
//   - 原生 → 主页面:每个文档先注入 kPanelWindowHostInitScript;面板窗口销毁后派发
//     acecode:panel-window-closed,detail.id 为 ace_panel 的 id。
//
// 自己画标题条(网页侧 web/src/lib/panelWindowChrome.js):
//   - 请求地址的 query 带 ace_panel_chrome=1 表示这份前端会自己画标题条,原生才把窗口
//     建成没有系统标题栏的(旧前端不带,窗口保留系统标题栏,否则上面一个按钮都没有);
//   - 建成之后每个文档多注入 panel_window_chrome_init_script(os),页面看到标记才画;
//   - 面板页面 → 原生的窗口命令:Windows / Linux 是 "acecode:panel-window:<命令>:v1",macOS
//     是 "<命令>";命令有 drag / minimize / toggle-maximize / state / resize:<方向>。
//     Linux 不用 drag 和 resize:指针在按下时已归浏览器所有,页面改为在鼠标移上去时报出
//     能拖的那一块(window.__webview__.getDragArea),窗口边缘由外壳自己接;
//   - 原生 → 面板页面:最大化 / 全屏状态变化、或页面发 state 询问时,执行
//     panel_window_state_script(派发 acecode:panel-window-state)。
//
// 平台实现见 panel_window_win.cpp、panel_window_mac.mm 与 panel_window_linux.cpp。

#include "window_background.hpp"
#include "window_chrome.hpp"
#include "window_size.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace acecode::desktop {

inline constexpr int kMinimumPanelWindowWidthDip = 420;
inline constexpr int kMinimumPanelWindowHeightDip = 320;
// 网页没给尺寸、也没有记住的尺寸时的内容区大小(与网页侧的默认值相同)。
inline constexpr int kDefaultPanelWindowWidthDip = 980;
inline constexpr int kDefaultPanelWindowHeightDip = 760;
// 没有指定位置时,相对主窗口(以及已打开的面板窗口)错开的步长。
inline constexpr int kPanelWindowCascadeStepDip = 32;

inline constexpr char kPanelWindowCloseMessage[] = "acecode:panel-window:close:v1";
inline constexpr char kPanelWindowFocusMessage[] = "acecode:panel-window:focus:v1";
inline constexpr char kPanelWindowMacMessageHandler[] = "acecodePanelWindow";
// 面板页面每个文档创建时注入:本页面在桌面壳自建的面板窗口里。
inline constexpr char kPanelWindowInitScript[] =
    "window.__ACECODE_PANEL_WINDOW_NATIVE__ = true;";
// 主页面每个文档创建时注入:本桌面壳会把同源 ace_panel= 的 window.open 承接成
// 独立窗口。网页没看到它就不显示「拉出」按钮(旧桌面壳、用 WebKitGTK 的 Linux)。只在
// 新窗口钩子装上之后才注入。
inline constexpr char kPanelWindowHostInitScript[] =
    "window.__ACECODE_PANEL_WINDOW_HOST__ = true;";
inline constexpr char kPanelWindowClosingScript[] =
    "window.dispatchEvent(new CustomEvent('acecode:panel-window-closing'))";
inline constexpr char kPanelWindowFallbackTitle[] = "ACECode";

// ace_panel 的 id:[A-Za-z0-9_-]{6,64}。
bool is_valid_panel_window_id(std::string_view id);

// http(s) 地址的源,规范成 "scheme://host:port"(小写,端口补默认值)。
// 其它协议、带用户名口令、含空白 / 控制字符 / 反斜杠、端口非法 → 空串。
std::string web_origin(std::string_view url);

// request_url 是不是 opener_url 那个页面发起的面板窗口请求:两者同源,且
// request_url 的 query 里第一个 ace_panel 参数是合法 id。是则返回该 id。
std::optional<std::string> panel_window_request_id(std::string_view opener_url,
                                                   std::string_view request_url);

enum class PanelWindowCommand {
    None,
    Close,
    Focus,
    // 以下是自己画标题条时的窗口命令。
    Drag,            // 按在标题条空白处:开始拖动窗口
    Minimize,
    ToggleMaximize,  // 最大化 / 还原(macOS 是缩放)
    QueryState,      // 页面询问当前的最大化 / 全屏状态
    Resize,          // 从某条边或某个角开始缩放,方向见 PanelWindowMessage::resize
};

struct PanelWindowMessage {
    PanelWindowCommand command = PanelWindowCommand::None;
    // 只在 command == Resize 时有意义;一定是八个缩放方向之一。
    FramelessHitTestArea resize = FramelessHitTestArea::Client;
};

// Windows / Linux:chrome.webview.postMessage 的字符串。认不出的(包括方向拼错的 resize)一律 None。
PanelWindowMessage parse_panel_window_message(std::string_view message);
// macOS:messageHandlers.acecodePanelWindow.postMessage 的字符串。
PanelWindowMessage parse_panel_window_mac_message(std::string_view body);

// 请求地址有没有声明「这份前端会自己画标题条」(query 里第一个 ace_panel_chrome 是 1)。
bool panel_window_wants_custom_chrome(std::string_view request_url);

// 放映幻灯片的观众窗口(query 里第一个 ace_show 是 1):借用面板窗口的建法,但每次按网页给的
// 位置和大小摆,也不改记住的面板位置。
bool panel_window_is_slide_show(std::string_view request_url);

// 注入面板页面的标记脚本;os 只认 "windows" / "macos" / "linux",其它返回空串。
std::string panel_window_chrome_init_script(std::string_view os);

// Linux:系统会不会给没有标题栏的窗口画边框和阴影,画的话页面就不用自己画边线。
// desktop_names 是 XDG_CURRENT_DESKTOP;kwin_compositing 是 Deepin 的合成器报的合成方式
// (gl2、qpainter、none……),问不到时为空。
bool linux_desktop_frames_borderless_windows(std::string_view desktop_names,
                                             std::string_view kwin_compositing);
// 系统不画时注入面板页面的标记脚本。
inline constexpr char kPanelWindowOutlineInitScript[] =
    "window.__ACECODE_PANEL_WINDOW_OUTLINE__ = true;";

// 在面板页面执行的状态通知脚本。
std::string panel_window_state_script(bool maximized, bool fullscreen);

// 面板页面的顶层导航:只允许留在自己的源。
bool panel_window_may_navigate(std::string_view panel_origin, std::string_view target_url);

// 主页面开始导航到 target_url 时这个面板要不要关:只在目标是另一个 http(s) 源时关
// (切换 workspace 是整页跳到另一个端口)。同源重载、被宿主取消的 file: 拖放兜底、
// mailto: 之类不离开页面的导航都不关。
bool main_navigation_closes_panel(std::string_view panel_origin, std::string_view target_url);

// 窗口标题跟随 document.title;空白标题用 "ACECode"。
std::string panel_window_title(std::string_view document_title);

// 在主页面执行的通知脚本;id 不合法时返回空串(不拼进脚本)。
std::string panel_window_closed_script(std::string_view id);

// 系统标题栏是否该用深色:按页面底色的亮度判断。
bool window_background_is_dark(WindowBackgroundColor color);

// window.open 的 features,单位是 CSS 像素;没给或不是正常数值的项为空。
struct PanelWindowFeatures {
    std::optional<int> left;
    std::optional<int> top;
    std::optional<int> width;
    std::optional<int> height;
};

// 解析 window.open 第三个参数的原文(Linux;另外两个平台由系统解析好)。
PanelWindowFeatures parse_panel_window_features(std::string_view features);

struct PanelWindowPlacementRequest {
    PanelWindowFeatures features;
    // CSS 像素 → 屏幕单位。内容区尺寸要乘页面缩放(Windows:DPI/96 × ZoomFactor),
    // 屏幕坐标不受页面缩放影响(Windows:DPI/96)。macOS 两者都是 1。
    double content_scale = 1.0;
    double screen_scale = 1.0;
    // 外框比内容区多出的部分(标题栏与边框),屏幕单位。
    WindowFrameInsets frame;
    // 外框里用户看不见的缩放边(Windows 左 / 右 / 下各一条)。
    WindowFrameInsets invisible_frame;
    // 主窗口外框与它所在的显示器。
    WindowRect opener;
    DesktopWindowMonitor opener_monitor;
    // 全部显示器的工作区,用来校验给定 / 记住的位置。
    std::vector<DesktopWindowMonitor> monitors;
    // 上次关闭面板窗口时的外框。
    std::optional<SavedDesktopWindowBounds> remembered;
    // 此刻已经开着的面板窗口个数,用来错开新窗口。
    int open_panels = 0;
};

struct PanelWindowPlacement {
    WindowRect rect;  // 外框,屏幕单位
    bool maximized = false;
};

// 新面板窗口摆在哪。优先级:
//   1. features 同时给了 left / top:按给定位置(尺寸取 features,其次记住的,再次默认);
//   2. 记住的外框仍完整落在某个显示器的工作区内、且该显示器 DPI 没变:原样恢复;
//   3. 否则放在主窗口所在显示器上、相对主窗口错开一点(尺寸取记住的,其次
//      features,再次默认)。
// 结果总会收进目标显示器的工作区,且不小于最小尺寸(工作区放不下时以工作区为准)。
PanelWindowPlacement place_panel_window(const PanelWindowPlacementRequest& request);

} // namespace acecode::desktop
