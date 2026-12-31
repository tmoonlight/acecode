// 场景:右侧详情面板「拉出」成独立系统窗口。主页面 window.open 一个同源、带
// ace_panel=<id> 的地址,桌面壳接管成自己的顶层窗口。这里覆盖不依赖平台 API 的
// 判断:哪些地址算面板窗口请求、页面发来的消息、导航限制、窗口摆在哪、位置记忆。
#include <gtest/gtest.h>
#include "desktop/panel_window_policy.hpp"
#include "desktop/panel_window_state.hpp"
#include "test_support/utils/state_file_fixture.hpp"
#include "utils/state_file.hpp"

#include <nlohmann/json.hpp>

#include <string>

namespace {

using acecode::desktop::DesktopWindowMonitor;
using acecode::desktop::FramelessHitTestArea;
using acecode::desktop::PanelWindowCommand;
using acecode::desktop::PanelWindowPlacement;
using acecode::desktop::PanelWindowPlacementRequest;
using acecode::desktop::SavedDesktopWindowBounds;
using acecode::desktop::WindowRect;
using acecode::desktop::is_valid_panel_window_id;
using acecode::desktop::main_navigation_closes_panel;
using acecode::desktop::panel_window_chrome_init_script;
using acecode::desktop::panel_window_closed_script;
using acecode::desktop::panel_window_may_navigate;
using acecode::desktop::panel_window_request_id;
using acecode::desktop::panel_window_state_script;
using acecode::desktop::panel_window_title;
using acecode::desktop::panel_window_is_slide_show;
using acecode::desktop::panel_window_wants_custom_chrome;
using acecode::desktop::parse_panel_window_features;
using acecode::desktop::parse_panel_window_mac_message;
using acecode::desktop::parse_panel_window_message;
using acecode::desktop::place_panel_window;
using acecode::desktop::read_panel_window_bounds;
using acecode::desktop::web_origin;
using acecode::desktop::window_background_is_dark;
using acecode::desktop::write_panel_window_bounds;
using acecode::test_support::write_raw;

const char kMain[] = "http://127.0.0.1:38211/?token=abc";

int width_of(const WindowRect& rect) { return rect.right - rect.left; }
int height_of(const WindowRect& rect) { return rect.bottom - rect.top; }

// 一块 1920x1040 工作区的主屏(96 DPI),主窗口在 (200,100)-(1480,920)。
// 外框比内容区多:左右下各 8、上 31;其中左右下的 7 像素是看不见的缩放边。
PanelWindowPlacementRequest single_monitor_request() {
    PanelWindowPlacementRequest request;
    request.frame = {8, 31, 8, 8};
    request.invisible_frame = {7, 0, 7, 7};
    request.opener = {200, 100, 1480, 920};
    request.opener_monitor = {{0, 0, 1920, 1040}, 96};
    request.monitors = {request.opener_monitor};
    return request;
}

// 场景:网页生成的面板编号进了地址栏,原生要先确认它只含约定的字符和长度。
// 期望:6 到 64 位的字母、数字、下划线、连字符通过;过短、过长、含其它字符的拒绝。
TEST(PanelWindowIdTest, AcceptsOnlyTheAgreedAlphabetAndLength) {
    EXPECT_TRUE(is_valid_panel_window_id("abc123"));
    EXPECT_TRUE(is_valid_panel_window_id("A_b-9zZ0"));
    EXPECT_TRUE(is_valid_panel_window_id(std::string(64, 'a')));

    EXPECT_FALSE(is_valid_panel_window_id(""));
    EXPECT_FALSE(is_valid_panel_window_id("abc12"));
    EXPECT_FALSE(is_valid_panel_window_id(std::string(65, 'a')));
    EXPECT_FALSE(is_valid_panel_window_id("abc 123"));
    EXPECT_FALSE(is_valid_panel_window_id("abc'123"));
    EXPECT_FALSE(is_valid_panel_window_id("abc%2F123"));
    EXPECT_FALSE(is_valid_panel_window_id("面板窗口编号"));
}

// 场景:判断两个地址是不是同源,要先把地址规范成「协议 + 主机 + 端口」。
// 期望:大小写、路径、查询、片段都不影响;没写端口时补默认端口;IPv6 主机保留方括号。
TEST(PanelWindowOriginTest, NormalizesSchemeHostAndPort) {
    EXPECT_EQ(web_origin("http://127.0.0.1:38211/?token=abc#x"), "http://127.0.0.1:38211");
    EXPECT_EQ(web_origin("HTTP://LocalHost:8080/a/b"), "http://localhost:8080");
    EXPECT_EQ(web_origin("http://example.com"), "http://example.com:80");
    EXPECT_EQ(web_origin("https://example.com/path"), "https://example.com:443");
    EXPECT_EQ(web_origin("http://[::1]:9000/"), "http://[::1]:9000");
    EXPECT_EQ(web_origin("http://host?x=1"), "http://host:80");
}

// 场景:地址不是普通的 http(s) 地址,或者写法可疑(带用户名、端口非法、夹着空白)。
// 期望:一律算不出源(空串),调用方因此不会把它当成同源。
TEST(PanelWindowOriginTest, RejectsNonHttpAndSuspiciousUrls) {
    EXPECT_EQ(web_origin(""), "");
    EXPECT_EQ(web_origin("about:blank"), "");
    EXPECT_EQ(web_origin("file:///C:/a.html"), "");
    EXPECT_EQ(web_origin("javascript:alert(1)"), "");
    EXPECT_EQ(web_origin("blob:http://127.0.0.1:38211/uuid"), "");
    EXPECT_EQ(web_origin("http:///path"), "");
    // 前半段看着像本机地址,真正的主机是 @ 后面那个。
    EXPECT_EQ(web_origin("http://127.0.0.1:38211@evil.example/"), "");
    EXPECT_EQ(web_origin("http://user:pw@127.0.0.1:38211/"), "");
    EXPECT_EQ(web_origin("http://127.0.0.1:0/"), "");
    EXPECT_EQ(web_origin("http://127.0.0.1:65536/"), "");
    EXPECT_EQ(web_origin("http://127.0.0.1:80a/"), "");
    EXPECT_EQ(web_origin("http://127.0.0.1:/"), "");
    EXPECT_EQ(web_origin("http://[::1/"), "");
    EXPECT_EQ(web_origin("http://127.0.0.1 :80/"), "");
    EXPECT_EQ(web_origin("http://127.0.0.1\\@evil/"), "");
}

// 场景:主页面按约定打开面板窗口,地址同源且带 ace_panel(通常还带 ace_webapp=1)。
// 期望:认出这是面板窗口请求并取出编号;参数的先后顺序、有没有片段都不影响。
TEST(PanelWindowRequestTest, RecognizesSameOriginRequestsCarryingAnId) {
    EXPECT_EQ(panel_window_request_id(kMain, "http://127.0.0.1:38211/?ace_panel=host01&ace_webapp=1"),
              "host01");
    EXPECT_EQ(panel_window_request_id(kMain, "http://127.0.0.1:38211/app/?ace_webapp=1&ace_panel=Ab_-0123456789"),
              "Ab_-0123456789");
    EXPECT_EQ(panel_window_request_id(kMain, "HTTP://127.0.0.1:38211/?ace_panel=host01#tab"),
              "host01");
}

// 场景:主页面里点开的普通外链、别的端口上的页面(另一个 workspace)、别的站点
// 伪造的带 ace_panel 的地址。
// 期望:都不算面板窗口请求,照原有逻辑处理(外链交给系统浏览器)。
TEST(PanelWindowRequestTest, IgnoresOtherOriginsAndPlainLinks) {
    EXPECT_FALSE(panel_window_request_id(kMain, "http://127.0.0.1:38211/").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, "http://127.0.0.1:38211/?token=abc").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, "http://127.0.0.1:38212/?ace_panel=host01").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, "https://127.0.0.1:38211/?ace_panel=host01").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, "http://localhost:38211/?ace_panel=host01").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, "https://example.com/?ace_panel=host01").has_value());
    EXPECT_FALSE(
        panel_window_request_id(kMain, "http://127.0.0.1:38211@evil.example/?ace_panel=host01")
            .has_value());
    // 主页面还停在引导页(about:blank)时没有可比较的源。
    EXPECT_FALSE(
        panel_window_request_id("about:blank", "http://127.0.0.1:38211/?ace_panel=host01")
            .has_value());
}

// 场景:地址同源,但 ace_panel 参数写得不对:名字只是相似、编号不合约定、
// 放在了片段里而不是查询里、重复出现且第一个是坏的。
// 期望:都不算面板窗口请求;重复时与 URLSearchParams.get 一样只认第一个。
TEST(PanelWindowRequestTest, RejectsMalformedPanelParameters) {
    const std::string base = "http://127.0.0.1:38211/";
    EXPECT_FALSE(panel_window_request_id(kMain, base + "?xace_panel=host01").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, base + "?ace_panel_id=host01").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, base + "?ace_panel").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, base + "?ace_panel=").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, base + "?ace_panel=abc").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, base + "?ace_panel=" + std::string(65, 'a')).has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, base + "?ace_panel=host%2701").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, base + "#?ace_panel=host01").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, base + "?a=1#ace_panel=host01").has_value());
    EXPECT_FALSE(panel_window_request_id(kMain, base + "?ace_panel=bad&ace_panel=host01").has_value());
    EXPECT_EQ(panel_window_request_id(kMain, base + "?ace_panel=host01&ace_panel=host02"), "host01");
}

// 场景:面板页面要原生关掉 / 提前自己的窗口。Windows 发带版本号的字符串,
// macOS 发 'close' / 'focus'。
// 期望:只认约定的字符串,别的(包括文件拖放那条消息、大小写不同的)一律忽略。
TEST(PanelWindowMessageTest, ParsesOnlyTheAgreedCommands) {
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:close:v1").command, PanelWindowCommand::Close);
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:focus:v1").command, PanelWindowCommand::Focus);
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:close:v2").command, PanelWindowCommand::None);
    EXPECT_EQ(parse_panel_window_message("acecode:native-filesystem-drop:v1").command, PanelWindowCommand::None);
    EXPECT_EQ(parse_panel_window_message("close").command, PanelWindowCommand::None);
    EXPECT_EQ(parse_panel_window_message("").command, PanelWindowCommand::None);
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window::v1").command, PanelWindowCommand::None);
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:v1").command, PanelWindowCommand::None);

    EXPECT_EQ(parse_panel_window_mac_message("close").command, PanelWindowCommand::Close);
    EXPECT_EQ(parse_panel_window_mac_message("focus").command, PanelWindowCommand::Focus);
    EXPECT_EQ(parse_panel_window_mac_message("Close").command, PanelWindowCommand::None);
    EXPECT_EQ(parse_panel_window_mac_message("acecode:panel-window:close:v1").command, PanelWindowCommand::None);
}

// 场景:面板窗口没有系统标题栏,标题条由页面自己画:按在空白处拖动窗口、双击最大化、
// 点自己画的最小化按钮、从顶边或角上缩放,页面把这些发给原生。
// 期望:两个平台各自的写法都能认出命令;缩放带着方向,方向只认八个约定的写法;
//       拼错的(大小写、多余的字段、不存在的方向)一律不执行,而不是猜成别的动作。
// 回归表现:方向拼错时被当成拖动,用户以为在拉边框,窗口却被拖走了。
TEST(PanelWindowMessageTest, ParsesWindowChromeCommands) {
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:drag:v1").command, PanelWindowCommand::Drag);
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:minimize:v1").command, PanelWindowCommand::Minimize);
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:toggle-maximize:v1").command,
              PanelWindowCommand::ToggleMaximize);
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:state:v1").command, PanelWindowCommand::QueryState);
    EXPECT_EQ(parse_panel_window_mac_message("drag").command, PanelWindowCommand::Drag);
    EXPECT_EQ(parse_panel_window_mac_message("toggle-maximize").command, PanelWindowCommand::ToggleMaximize);
    EXPECT_EQ(parse_panel_window_mac_message("state").command, PanelWindowCommand::QueryState);

    const auto top_left = parse_panel_window_message("acecode:panel-window:resize:top-left:v1");
    EXPECT_EQ(top_left.command, PanelWindowCommand::Resize);
    EXPECT_EQ(top_left.resize, FramelessHitTestArea::TopLeft);
    const auto bottom = parse_panel_window_mac_message("resize:bottom");
    EXPECT_EQ(bottom.command, PanelWindowCommand::Resize);
    EXPECT_EQ(bottom.resize, FramelessHitTestArea::Bottom);

    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:resize:v1").command, PanelWindowCommand::None);
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:resize:Top:v1").command, PanelWindowCommand::None);
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:resize:caption:v1").command, PanelWindowCommand::None);
    EXPECT_EQ(parse_panel_window_message("acecode:panel-window:Drag:v1").command, PanelWindowCommand::None);
    EXPECT_EQ(parse_panel_window_mac_message("resize:").command, PanelWindowCommand::None);
    EXPECT_EQ(parse_panel_window_mac_message("maximize").command, PanelWindowCommand::None);
}

// 场景:放映幻灯片的观众窗口借用面板窗口的建法,地址多带 ace_show=1。
// 期望:只有明确声明的才算;它仍然是合法的面板窗口请求,只是不用、也不改记住的面板位置。
TEST(PanelWindowRequestTest, SlideShowWindowsAreRecognised) {
    const std::string base = "http://127.0.0.1:38211/";
    EXPECT_TRUE(panel_window_is_slide_show(base + "?ace_panel=host01&ace_show=1"));
    EXPECT_FALSE(panel_window_is_slide_show(base + "?ace_panel=host01&ace_show=0"));
    EXPECT_FALSE(panel_window_is_slide_show(base + "?ace_panel=host01&x_ace_show=1"));
    EXPECT_EQ(panel_window_request_id(kMain, base + "?ace_panel=host01&ace_show=1"), "host01");
}

// 场景:新旧前端与新旧桌面壳会错开(用户把前端目录指到开发中的构建)。新前端打开面板窗口的
// 地址带 ace_panel_chrome=1,表示它会自己画标题条。
// 期望:只有明确声明了的请求才去掉系统标题栏;没带、值不是 1、只是别的参数名里含这串字的
//       都保留系统标题栏。
// 回归表现:旧前端配新桌面壳时面板窗口没有标题栏,上面也没有任何按钮,关不掉也拖不动。
TEST(PanelWindowChromeTest, OnlyAnExplicitRequestRemovesTheSystemTitleBar) {
    const std::string base = "http://127.0.0.1:38211/";
    EXPECT_TRUE(panel_window_wants_custom_chrome(base + "?ace_panel=host01&ace_panel_chrome=1"));
    EXPECT_TRUE(panel_window_wants_custom_chrome(base + "?ace_panel_chrome=1&ace_webapp=1#top"));
    EXPECT_FALSE(panel_window_wants_custom_chrome(base + "?ace_panel=host01"));
    EXPECT_FALSE(panel_window_wants_custom_chrome(base + "?ace_panel=host01&ace_panel_chrome=0"));
    EXPECT_FALSE(panel_window_wants_custom_chrome(base + "?ace_panel=host01&ace_panel_chrome"));
    EXPECT_FALSE(panel_window_wants_custom_chrome(base + "?ace_panel_chrome=0&ace_panel_chrome=1"));
    EXPECT_FALSE(panel_window_wants_custom_chrome(base + "?x_ace_panel_chrome=1"));
    EXPECT_FALSE(panel_window_wants_custom_chrome(base + "#ace_panel_chrome=1"));
    EXPECT_FALSE(panel_window_wants_custom_chrome(base));
    // ace_panel 的解析不受新参数影响。
    EXPECT_EQ(panel_window_request_id(kMain, base + "?ace_panel=host01&ace_panel_chrome=1"), "host01");
}

// 场景:Linux 上 window.open 的第三个参数由桌面壳自己解析(把页签拖出窗口时带 left / top)。
// 期望:取出四个数,允许负坐标和空格;认不出的项、不是整数的值当作没给。
TEST(PanelWindowFeaturesTest, ParsesTheFeatureString) {
    const auto features =
        parse_panel_window_features("popup=1,noopener=1,width=980,height=760,left=-1200,top=40");
    EXPECT_EQ(features.width, 980);
    EXPECT_EQ(features.height, 760);
    EXPECT_EQ(features.left, -1200);
    EXPECT_EQ(features.top, 40);

    const auto spaced = parse_panel_window_features(" width = 300 , height=12px, top=, left");
    EXPECT_EQ(spaced.width, 300);
    EXPECT_FALSE(spaced.height);
    EXPECT_FALSE(spaced.top);
    EXPECT_FALSE(spaced.left);

    EXPECT_FALSE(parse_panel_window_features("").width);
    EXPECT_FALSE(parse_panel_window_features("width=99999999999999999999").width);
}

// 场景:窗口建成没有标题栏之后,原生告诉页面「可以画自己的标题条」以及窗口当前的状态。
// 期望:标记脚本只认三个平台名(别的不注入,页面就不画);状态脚本带着最大化 / 全屏两个布尔值。
TEST(PanelWindowChromeTest, BuildsTheMarkerAndStateScripts) {
    EXPECT_EQ(panel_window_chrome_init_script("windows"),
              "window.__ACECODE_PANEL_WINDOW_CHROME__ = 'windows';");
    EXPECT_EQ(panel_window_chrome_init_script("macos"),
              "window.__ACECODE_PANEL_WINDOW_CHROME__ = 'macos';");
    EXPECT_EQ(panel_window_chrome_init_script("linux"),
              "window.__ACECODE_PANEL_WINDOW_CHROME__ = 'linux';");
    EXPECT_TRUE(panel_window_chrome_init_script("bsd").empty());
    EXPECT_TRUE(panel_window_chrome_init_script("';alert(1);'").empty());

    EXPECT_EQ(panel_window_state_script(true, false),
              "window.dispatchEvent(new CustomEvent('acecode:panel-window-state',"
              "{detail:{maximized:true,fullscreen:false}}))");
    EXPECT_EQ(panel_window_state_script(false, true),
              "window.dispatchEvent(new CustomEvent('acecode:panel-window-state',"
              "{detail:{maximized:false,fullscreen:true}}))");
}

// 场景:Linux 上没有标题栏的窗口,边框和阴影由谁画。Deepin 的合成器用显卡合成时自动画,
// 退回软件合成或关掉特效时不画;GNOME 会画;KDE 不画,Xfce 只有很淡的阴影,都当作不画。
// 期望:系统会画的不再自己画边线(否则叠成双线);问不到合成方式时当作会画。
TEST(PanelWindowChromeTest, KnowsWhichLinuxDesktopsDrawFrames) {
    using acecode::desktop::linux_desktop_frames_borderless_windows;
    EXPECT_TRUE(linux_desktop_frames_borderless_windows("DDE", "gl2"));
    EXPECT_TRUE(linux_desktop_frames_borderless_windows("Deepin", "gles"));
    EXPECT_TRUE(linux_desktop_frames_borderless_windows("DDE", ""));
    EXPECT_FALSE(linux_desktop_frames_borderless_windows("DDE", "qpainter"));
    EXPECT_FALSE(linux_desktop_frames_borderless_windows("DDE", "none"));
    EXPECT_TRUE(linux_desktop_frames_borderless_windows("ubuntu:GNOME", ""));
    EXPECT_FALSE(linux_desktop_frames_borderless_windows("KDE", ""));
    EXPECT_FALSE(linux_desktop_frames_borderless_windows("XFCE", ""));
    EXPECT_FALSE(linux_desktop_frames_borderless_windows("", ""));
}

// 场景:面板页面的顶层导航。页面自己重载、在同源内跳转是正常的;被拖进来的文件、
// 外链、别的端口都不该把面板页面带走。
// 期望:只有同源地址放行。
TEST(PanelWindowNavigationTest, PanelStaysOnItsOwnOrigin) {
    const std::string origin = web_origin(kMain);
    EXPECT_TRUE(panel_window_may_navigate(origin, "http://127.0.0.1:38211/?ace_panel=host01"));
    EXPECT_TRUE(panel_window_may_navigate(origin, "http://127.0.0.1:38211/other#x"));

    EXPECT_FALSE(panel_window_may_navigate(origin, "http://127.0.0.1:38212/"));
    EXPECT_FALSE(panel_window_may_navigate(origin, "https://example.com/"));
    EXPECT_FALSE(panel_window_may_navigate(origin, "file:///C:/dropped.txt"));
    EXPECT_FALSE(panel_window_may_navigate(origin, "about:blank"));
    // 面板的源算不出来时什么都不放行。
    EXPECT_FALSE(panel_window_may_navigate("", "http://127.0.0.1:38211/"));
}

// 场景:主页面开始一次顶层导航。切换 workspace 是整页跳到另一个端口,旧源的面板
// 窗口要跟着关;同源重载不关;文件拖放兜底的 file: 导航(会被宿主取消)、mailto:
// 这类不离开页面的导航也不关。
// 期望:只有目标是另一个 http(s) 源时才关。
TEST(PanelWindowNavigationTest, MainNavigationClosesPanelsOnlyForAnotherWebOrigin) {
    const std::string origin = web_origin(kMain);
    EXPECT_TRUE(main_navigation_closes_panel(origin, "http://127.0.0.1:40001/?token=xyz"));
    EXPECT_TRUE(main_navigation_closes_panel(origin, "https://example.com/"));

    EXPECT_FALSE(main_navigation_closes_panel(origin, "http://127.0.0.1:38211/?token=abc"));
    EXPECT_FALSE(main_navigation_closes_panel(origin, "http://127.0.0.1:38211/session/1"));
    EXPECT_FALSE(main_navigation_closes_panel(origin, "file:///C:/dropped.txt"));
    EXPECT_FALSE(main_navigation_closes_panel(origin, "mailto:someone@example.com"));
    EXPECT_FALSE(main_navigation_closes_panel(origin, "about:blank"));
}

// 场景:窗口标题跟随页面的 document.title;页面还没设标题或设成空白。
// 期望:有内容就原样用(含中文),空白时用 "ACECode"。
TEST(PanelWindowTitleTest, FallsBackWhenTheDocumentTitleIsBlank) {
    EXPECT_EQ(panel_window_title("详情面板 - ACECode"), "详情面板 - ACECode");
    EXPECT_EQ(panel_window_title(""), "ACECode");
    EXPECT_EQ(panel_window_title("  \t\n"), "ACECode");
}

// 场景:面板窗口销毁后,原生在主页面里派发 acecode:panel-window-closed 并带上编号。
// 期望:脚本里是约定的事件名和编号;编号不合约定时不生成脚本(不把它拼进脚本)。
TEST(PanelWindowScriptTest, ClosedScriptCarriesOnlyValidIds) {
    const std::string script = panel_window_closed_script("host01");
    EXPECT_NE(script.find("'acecode:panel-window-closed'"), std::string::npos);
    EXPECT_NE(script.find("{detail:{id:'host01'}}"), std::string::npos);

    EXPECT_EQ(panel_window_closed_script("x'});alert(1);//"), "");
    EXPECT_EQ(panel_window_closed_script(""), "");
}

// 场景:面板窗口用系统标题栏,明暗要跟页面主题走。
// 期望:默认浅色底色算浅色,常见深色底色算深色。
TEST(PanelWindowThemeTest, DarkTitleBarFollowsThePageBackground) {
    EXPECT_FALSE(window_background_is_dark(acecode::desktop::kDefaultWindowBackground));
    EXPECT_FALSE(window_background_is_dark({0xFF, 0xFF, 0xFF}));
    EXPECT_TRUE(window_background_is_dark({0x1E, 0x1E, 0x1E}));
    EXPECT_TRUE(window_background_is_dark({0x00, 0x00, 0x00}));
}

// 场景:第一次拉出面板:网页只给了内容区大小(980x760 CSS 像素),没给位置,
// 也没有记住的位置;显示器 150% 缩放、页面缩放 100%。
// 期望:内容区按 DPI 换算成 1470x1140 再加上边框;窗口放在主窗口所在显示器上,
// 相对主窗口向右下错开一步(32 DIP = 48 像素),不最大化。
TEST(PanelWindowPlacementTest, FirstOpenUsesFeatureSizeAndCascadesFromTheMainWindow) {
    PanelWindowPlacementRequest request = single_monitor_request();
    request.opener_monitor = {{0, 0, 3840, 2080}, 144};
    request.monitors = {request.opener_monitor};
    request.frame = {12, 46, 12, 12};
    request.invisible_frame = {11, 0, 11, 11};
    request.features.width = 980;
    request.features.height = 760;
    request.content_scale = 1.5;
    request.screen_scale = 1.5;

    const PanelWindowPlacement placement = place_panel_window(request);
    EXPECT_EQ(width_of(placement.rect), 1470 + 24);
    EXPECT_EQ(height_of(placement.rect), 1140 + 58);
    EXPECT_EQ(placement.rect.left, 200 + 48);
    EXPECT_EQ(placement.rect.top, 100 + 48);
    EXPECT_FALSE(placement.maximized);
}

// 场景:主窗口的页面缩放是 125%,面板页面沿用同样的缩放;网页给的宽高是缩放后的
// CSS 像素。
// 期望:内容区的屏幕尺寸要再乘页面缩放,弹出的窗口里面板看起来和原来一样大。
TEST(PanelWindowPlacementTest, FeatureSizeIncludesThePageZoom) {
    PanelWindowPlacementRequest request = single_monitor_request();
    request.features.width = 800;
    request.features.height = 600;
    request.content_scale = 1.25;

    const PanelWindowPlacement placement = place_panel_window(request);
    EXPECT_EQ(width_of(placement.rect), 1000 + 16);
    EXPECT_EQ(height_of(placement.rect), 750 + 39);
}

// 场景:网页什么尺寸都没给(或给的是 0 / 负数 / 离谱的大数),也没有记住的位置。
// 期望:用默认内容区大小 980x760,不把坏数据交给系统窗口接口。
TEST(PanelWindowPlacementTest, MissingOrBogusFeatureSizeFallsBackToTheDefault) {
    PanelWindowPlacementRequest request = single_monitor_request();
    const PanelWindowPlacement defaults = place_panel_window(request);
    EXPECT_EQ(width_of(defaults.rect), 980 + 16);
    EXPECT_EQ(height_of(defaults.rect), 760 + 39);

    request.features.width = 0;
    request.features.height = -40;
    EXPECT_EQ(width_of(place_panel_window(request).rect), 980 + 16);

    request.features.width = 2'000'000'000;
    request.features.height = 600;
    const PanelWindowPlacement bogus = place_panel_window(request);
    EXPECT_EQ(width_of(bogus.rect), 980 + 16);
    EXPECT_EQ(height_of(bogus.rect), 760 + 39);
}

// 场景:网页同时给了 left / top(比如把页签拖出主窗口时的落点),位置在右侧的副屏上;
// 同时还有上次记住的位置。
// 期望:明确给出的位置优先于记住的;看得见的窗口左边缘落在给定的 x 上(外框要再
// 让出看不见的缩放边),并留在那块副屏的工作区里。
TEST(PanelWindowPlacementTest, ExplicitPositionWinsOverTheRememberedOne) {
    PanelWindowPlacementRequest request = single_monitor_request();
    const DesktopWindowMonitor right_monitor{{1920, 0, 3840, 1040}, 96};
    request.monitors.push_back(right_monitor);
    request.features.left = 2100;
    request.features.top = 150;
    request.features.width = 600;
    request.features.height = 500;
    SavedDesktopWindowBounds remembered;
    remembered.rect = {300, 300, 1100, 900};
    remembered.dpi = 96;
    request.remembered = remembered;

    const PanelWindowPlacement placement = place_panel_window(request);
    EXPECT_EQ(placement.rect.left, 2100 - 7);
    EXPECT_EQ(placement.rect.top, 150);
    EXPECT_EQ(width_of(placement.rect), 600 + 16);
    EXPECT_EQ(height_of(placement.rect), 500 + 39);
    EXPECT_FALSE(placement.maximized);
}

// 场景:网页给的位置落在所有显示器之外(显示器布局变了,或数值本身不对)。
// 期望:窗口被收回主窗口所在显示器的工作区,用户一定看得见、够得着标题栏。
TEST(PanelWindowPlacementTest, ExplicitPositionOffScreenIsPulledBackIntoTheWorkArea) {
    PanelWindowPlacementRequest request = single_monitor_request();
    request.features.left = 9000;
    request.features.top = -5000;
    request.features.width = 600;
    request.features.height = 500;

    const PanelWindowPlacement placement = place_panel_window(request);
    EXPECT_GE(placement.rect.left, 0 - 7);
    EXPECT_GE(placement.rect.top, 0);
    EXPECT_LE(placement.rect.right, 1920 + 7);
    EXPECT_LE(placement.rect.bottom, 1040 + 7);
    EXPECT_EQ(width_of(placement.rect), 600 + 16);
}

// 场景:用户上次把面板窗口拖到了左侧的副屏并最大化,这次再拉出;网页只给了尺寸。
// 期望:原样回到上次的位置和大小(副屏在主屏左边,坐标是负数),并恢复最大化;
// 网页给的尺寸不覆盖记住的。
TEST(PanelWindowPlacementTest, RestoresTheRememberedPlacementWhenStillVisible) {
    PanelWindowPlacementRequest request = single_monitor_request();
    request.monitors.push_back({{-1920, 0, 0, 1040}, 96});
    request.features.width = 500;
    request.features.height = 400;
    SavedDesktopWindowBounds remembered;
    remembered.rect = {-1500, 120, -500, 900};
    remembered.dpi = 96;
    remembered.maximized = true;
    request.remembered = remembered;

    const PanelWindowPlacement placement = place_panel_window(request);
    EXPECT_EQ(placement.rect.left, -1500);
    EXPECT_EQ(placement.rect.top, 120);
    EXPECT_EQ(placement.rect.right, -500);
    EXPECT_EQ(placement.rect.bottom, 900);
    EXPECT_TRUE(placement.maximized);
}

// 场景:贴着屏幕左边缘分屏的窗口,外框会伸出工作区 7 像素(看不见的缩放边)。
// 期望:这仍算「完整落在工作区内」,原样恢复,不被当成超出屏幕而挪走。
TEST(PanelWindowPlacementTest, SnappedWindowWithInvisibleBordersCountsAsVisible) {
    PanelWindowPlacementRequest request = single_monitor_request();
    SavedDesktopWindowBounds remembered;
    remembered.rect = {-7, 0, 967, 1047};
    remembered.dpi = 96;
    request.remembered = remembered;

    const PanelWindowPlacement placement = place_panel_window(request);
    EXPECT_EQ(placement.rect.left, -7);
    EXPECT_EQ(placement.rect.top, 0);
    EXPECT_EQ(placement.rect.right, 967);
    EXPECT_EQ(placement.rect.bottom, 1047);
}

// 场景:记住的位置所在的副屏已经拔掉了(不在任何显示器的工作区里)。
// 期望:不再用那个位置;沿用记住的大小,放回主窗口所在显示器并相对主窗口错开。
TEST(PanelWindowPlacementTest, RememberedPositionOnAMissingMonitorKeepsOnlyTheSize) {
    PanelWindowPlacementRequest request = single_monitor_request();
    request.features.width = 500;
    request.features.height = 400;
    SavedDesktopWindowBounds remembered;
    remembered.rect = {2500, 200, 3300, 800};
    remembered.dpi = 96;
    request.remembered = remembered;

    const PanelWindowPlacement placement = place_panel_window(request);
    EXPECT_EQ(placement.rect.left, 200 + 32);
    EXPECT_EQ(placement.rect.top, 100 + 32);
    EXPECT_EQ(width_of(placement.rect), 800);
    EXPECT_EQ(height_of(placement.rect), 600);
}

// 场景:记住位置之后用户把那块显示器的缩放从 100% 改成了 150%。
// 期望:旧的像素坐标不再可信,不原样恢复;尺寸按新的 DPI 换算(800x600 → 1200x900)。
TEST(PanelWindowPlacementTest, RememberedPlacementIsRescaledAfterADpiChange) {
    PanelWindowPlacementRequest request = single_monitor_request();
    request.opener_monitor = {{0, 0, 2880, 1560}, 144};
    request.monitors = {request.opener_monitor};
    SavedDesktopWindowBounds remembered;
    remembered.rect = {300, 200, 1100, 800};
    remembered.dpi = 96;
    request.remembered = remembered;

    const PanelWindowPlacement placement = place_panel_window(request);
    EXPECT_EQ(width_of(placement.rect), 1200);
    EXPECT_EQ(height_of(placement.rect), 900);
    EXPECT_EQ(placement.rect.left, 200 + 48);
    EXPECT_EQ(placement.rect.top, 100 + 48);
}

// 场景:已经开着一个面板窗口时又开第二个(另一个主页面编号),两者记住的是同一个位置。
// 期望:第二个相对记住的位置再错开一步,不和第一个完全叠在一起。
TEST(PanelWindowPlacementTest, AdditionalPanelsAreCascaded) {
    PanelWindowPlacementRequest request = single_monitor_request();
    SavedDesktopWindowBounds remembered;
    remembered.rect = {300, 200, 1100, 800};
    remembered.dpi = 96;
    request.remembered = remembered;
    request.open_panels = 1;

    const PanelWindowPlacement second = place_panel_window(request);
    EXPECT_EQ(second.rect.left, 300 + 32);
    EXPECT_EQ(second.rect.top, 200 + 32);
    EXPECT_EQ(width_of(second.rect), 800);

    request.remembered.reset();
    const PanelWindowPlacement cascaded = place_panel_window(request);
    EXPECT_EQ(cascaded.rect.left, 200 + 64);
    EXPECT_EQ(cascaded.rect.top, 100 + 64);
}

// 场景:主窗口贴着屏幕右下角,错开后的面板窗口会伸出屏幕;或者网页要的窗口比
// 整个工作区还大。
// 期望:窗口整体挪回工作区内;太大的收到工作区大小(外框可以伸出看不见的缩放边)。
TEST(PanelWindowPlacementTest, ResultAlwaysFitsTheWorkArea) {
    PanelWindowPlacementRequest request = single_monitor_request();
    request.opener = {1500, 800, 1920, 1040};
    request.features.width = 600;
    request.features.height = 500;
    const PanelWindowPlacement shifted = place_panel_window(request);
    EXPECT_EQ(shifted.rect.right, 1920 + 7);
    EXPECT_EQ(shifted.rect.bottom, 1040 + 7);
    EXPECT_EQ(width_of(shifted.rect), 600 + 16);

    request.features.width = 5000;
    request.features.height = 4000;
    const PanelWindowPlacement huge = place_panel_window(request);
    EXPECT_EQ(huge.rect.left, -7);
    EXPECT_EQ(huge.rect.top, 0);
    EXPECT_EQ(huge.rect.right, 1920 + 7);
    EXPECT_EQ(huge.rect.bottom, 1040 + 7);
}

// 场景:网页要的面板窗口很小(比如 200x150)。
// 期望:不小于约定的最小尺寸 420x320(按显示器 DPI 换算),否则页面排不下。
TEST(PanelWindowPlacementTest, RequestedSizeIsRaisedToTheMinimum) {
    PanelWindowPlacementRequest request = single_monitor_request();
    request.features.width = 200;
    request.features.height = 150;
    const PanelWindowPlacement placement = place_panel_window(request);
    EXPECT_EQ(width_of(placement.rect), 420);
    EXPECT_EQ(height_of(placement.rect), 320);

    request.opener_monitor = {{0, 0, 3840, 2080}, 192};
    request.monitors = {request.opener_monitor};
    request.content_scale = 2.0;
    const PanelWindowPlacement scaled = place_panel_window(request);
    EXPECT_EQ(width_of(scaled.rect), 840);
    EXPECT_EQ(height_of(scaled.rect), 640);
}

class PanelWindowStateTest : public acecode::test_support::StateFileTest {};

// 场景:关闭面板窗口时记下位置,下次启动桌面版再拉出时读回。
// 期望:四条边、DPI、最大化标记逐项一致;与主窗口的 desktop_window 互不覆盖。
TEST_F(PanelWindowStateTest, RoundTripsBesideTheMainWindowBounds) {
    write_raw(path_, R"({"desktop_window": {"left": 1, "top": 2, "right": 900, "bottom": 700,
                         "dpi": 96, "maximized": false}})");
    SavedDesktopWindowBounds bounds;
    bounds.rect = {-1500, 120, -500, 900};
    bounds.dpi = 120;
    bounds.maximized = true;
    write_panel_window_bounds(bounds);

    const auto loaded = read_panel_window_bounds();
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->rect.left, -1500);
    EXPECT_EQ(loaded->rect.top, 120);
    EXPECT_EQ(loaded->rect.right, -500);
    EXPECT_EQ(loaded->rect.bottom, 900);
    EXPECT_EQ(loaded->dpi, 120);
    EXPECT_TRUE(loaded->maximized);

    const nlohmann::json state = acecode::read_state_json();
    ASSERT_TRUE(state.contains("desktop_window"));
    EXPECT_EQ(state["desktop_window"]["right"], 900);
}

// 场景:从没拉出过面板,或 state.json 里那一段是坏数据(矩形退化)。
// 期望:读出空值,走「第一次拉出」的摆放逻辑。
TEST_F(PanelWindowStateTest, MissingOrMalformedSectionReadsEmpty) {
    write_raw(path_, R"({"desktop_window": {"left": 1, "top": 2, "right": 900, "bottom": 700,
                         "dpi": 96}})");
    EXPECT_FALSE(read_panel_window_bounds().has_value());

    write_raw(path_, R"({"desktop_panel_window": {"left": 500, "top": 2, "right": 100,
                         "bottom": 700, "dpi": 96}})");
    EXPECT_FALSE(read_panel_window_bounds().has_value());
}

} // namespace
