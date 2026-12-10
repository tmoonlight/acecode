#import "panel_window_mac.hpp"

#ifdef __APPLE__
#if !__has_feature(objc_arc)
#error "panel_window_mac.mm must be compiled with -fobjc-arc"
#endif

#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>
#include <objc/runtime.h>

#include "external_url.hpp"
#include "panel_window_bindings.hpp"
#include "panel_window_bridge.hpp"
#include "panel_window_policy.hpp"
#include "panel_window_state.hpp"
#include "renderer_recovery.hpp"
#include "utils/logger.hpp"
#include "window_size.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

// 面板窗口的 macOS 实现。自成一体:除了 install / shutdown 两个入口,不与
// web_host.cpp 共享任何状态;全部对象只在主线程使用。
//
// 主 WKWebView 的 UIDelegate 属于 webview 库(运行期生成的 WebviewWKUIDelegate 类,
// 没有实现「新窗口」方法,所以原来 window.open 什么都不发生)。这里给那个类补上
// 该方法:面板窗口请求由我们自建窗口并返回 nil(页面里 window.open 得到 null),
// 其余请求照旧返回 nil(库将来若自己实现了该方法,则转调它的实现)。

@class ACECodePanelWindowController;

@interface ACECodePanelMainObserver : NSObject
- (instancetype)initWithView:(WKWebView*)view;
- (void)invalidate;
@end

// 本文件的 Objective-C 实现都在全局作用域,直接用 acecode::desktop 里的纯函数。
using namespace acecode::desktop;

namespace {

using CreateWebViewImp = WKWebView* (*)(id, SEL, WKWebView*, WKWebViewConfiguration*,
                                        WKNavigationAction*, WKWindowFeatures*);

__weak WKWebView* g_main_view = nil;
NSMutableDictionary<NSString*, ACECodePanelWindowController*>* g_panels = nil;
ACECodePanelMainObserver* g_main_observer = nil;
CreateWebViewImp g_original_create_web_view = nullptr;
bool g_quiet = false;  // 主窗口正在销毁:不再通知主页面
bool g_remembered_loaded = false;
std::optional<SavedDesktopWindowBounds> g_remembered;
std::optional<WindowBackgroundColor> g_page_background;  // 主页面推来的 --ace-bg
// 面板页面调用内嵌浏览器 binding 的接线(panel_window_bridge.hpp)。
acecode::desktop::detail::PanelWindowBridge g_bridge;

void* kPanelTitleContext = &kPanelTitleContext;
void* kMainURLContext = &kMainURLContext;

std::string utf8(NSString* text) {
    const char* raw = text.UTF8String;
    return raw ? std::string(raw) : std::string{};
}

NSString* ns_string(const std::string& text) {
    NSString* converted = [NSString stringWithUTF8String:text.c_str()];
    return converted ?: @"";
}

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// 主屏(菜单栏所在屏)的顶边:把 AppKit 的左下原点换成左上原点时用。
double primary_screen_top() {
    NSArray<NSScreen*>* screens = [NSScreen screens];
    return screens.count > 0 ? NSMaxY([screens[0] frame]) : 0.0;
}

WindowRect top_left_rect(NSRect frame, double primary_top) {
    return top_left_rect_from_cocoa_frame(
        {frame.origin.x, frame.origin.y, frame.size.width, frame.size.height}, primary_top);
}

// 脚本消息来自哪个源("scheme://host:port",与 web_origin 同一口径)。
std::string script_message_origin(WKScriptMessage* message) {
    WKSecurityOrigin* origin = message.frameInfo.securityOrigin;
    NSString* host = origin.host ?: @"";
    if ([host containsString:@":"] && ![host hasPrefix:@"["]) {
        host = [NSString stringWithFormat:@"[%@]", host];
    }
    NSString* source = origin.port > 0
        ? [NSString stringWithFormat:@"%@://%@:%ld/", origin.protocol, host,
                                     static_cast<long>(origin.port)]
        : [NSString stringWithFormat:@"%@://%@/", origin.protocol, host];
    return web_origin(utf8(source));
}

// WebKit 要求带回复的脚本消息恰好回复一次:没回复就被释放时(应用退出、调用被丢弃)
// 补一个失败回复。
struct MacScriptReply {
    explicit MacScriptReply(void (^reply)(id, NSString*)) : handler(reply) {}
    MacScriptReply(const MacScriptReply&) = delete;
    MacScriptReply& operator=(const MacScriptReply&) = delete;
    ~MacScriptReply() {
        if (handler) handler(nil, @"panel window bridge call was dropped");
    }
    void send(const std::string& json) {
        void (^reply)(id, NSString*) = handler;
        handler = nil;
        if (reply) reply(ns_string(json), nil);
    }
    void (^handler)(id, NSString*) = nil;
};

void notify_main_page_panel_closed(const std::string& panel_id) {
    if (g_quiet) return;
    WKWebView* main_view = g_main_view;
    const std::string script = panel_window_closed_script(panel_id);
    if (!main_view || script.empty()) return;
    [main_view evaluateJavaScript:ns_string(script) completionHandler:nil];
}

void open_http_url_externally(const std::string& url) {
    if (!is_safe_external_url(url)) return;
    const auto result = open_external_url(url);
    if (!result.ok) {
        LOG_WARN("[desktop] panel window failed to open a new-window URL in the system browser: " +
                 result.error);
    }
}

BOOL drag_has_file_urls(id<NSDraggingInfo> sender) {
    return [[sender draggingPasteboard]
        canReadObjectForClasses:@[ [NSURL class] ]
                        options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
}

PanelWindowPlacement compute_panel_placement(WKWindowFeatures* features,
                                             NSWindow* main_window,
                                             NSWindowStyleMask style,
                                             bool use_remembered) {
    if (!g_remembered_loaded) {
        g_remembered = read_panel_window_bounds();
        g_remembered_loaded = true;
    }
    const double primary_top = primary_screen_top();
    const auto number = [](NSNumber* value) -> std::optional<int> {
        if (!value) return std::nullopt;
        const double raw = value.doubleValue;
        if (!std::isfinite(raw) || std::fabs(raw) > 1.0e7) return std::nullopt;
        return static_cast<int>(std::lround(raw));
    };

    PanelWindowPlacementRequest request;
    request.features.width = number(features.width);
    request.features.height = number(features.height);
    request.features.left = number(features.x);
    request.features.top = number(features.y);
    // 带标题栏的窗口:外框只比内容区多出顶上的标题栏。
    const NSRect probe = [NSWindow frameRectForContentRect:NSMakeRect(0, 0, 400, 400)
                                                 styleMask:style];
    request.frame = {0, static_cast<int>(std::lround(probe.size.height - 400.0)),
                     static_cast<int>(std::lround(probe.size.width - 400.0)), 0};

    NSScreen* screen = [main_window screen] ?: [NSScreen mainScreen];
    const WindowRect work = screen ? top_left_rect([screen visibleFrame], primary_top)
                                   : WindowRect{0, 0, 1440, 900};
    const bool main_usable =
        main_window && [main_window isVisible] && ![main_window isMiniaturized];
    request.opener = main_usable ? top_left_rect([main_window frame], primary_top) : work;
    request.opener_monitor = {work, kLogicalDesktopWindowDpi};
    for (NSScreen* each in [NSScreen screens]) {
        request.monitors.push_back(
            {top_left_rect([each visibleFrame], primary_top), kLogicalDesktopWindowDpi});
    }
    if (use_remembered) request.remembered = g_remembered;
    request.open_panels = static_cast<int>(g_panels.count);
    return place_panel_window(request);
}

} // namespace

// 面板里的网页视图。web_host.cpp 的文件拖放接管改的是 WKWebView 类本身,会把拖进
// 任何 WKWebView 的文件都送进主页面的处理函数;面板窗口不收文件(拖进来不能把页面
// 导航走,也不该落到主页面),所以在子类里先拦下。
@interface ACECodePanelWebView : WKWebView
@end

@implementation ACECodePanelWebView

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    if (drag_has_file_urls(sender) || ![WKWebView instancesRespondToSelector:_cmd]) {
        return NSDragOperationNone;
    }
    return [super draggingEntered:sender];
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
    if (drag_has_file_urls(sender) || ![WKWebView instancesRespondToSelector:_cmd]) {
        return NSDragOperationNone;
    }
    return [super draggingUpdated:sender];
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    if (drag_has_file_urls(sender) || ![WKWebView instancesRespondToSelector:_cmd]) return NO;
    return [super performDragOperation:sender];
}

@end

@interface ACECodePanelWindowController
    : NSObject <NSWindowDelegate, WKNavigationDelegate, WKUIDelegate>
- (instancetype)initWithPanelID:(NSString*)panelID
                            url:(NSURL*)url
                       mainView:(WKWebView*)mainView
                       features:(WKWindowFeatures*)features;
- (void)showInFront;
- (void)closeNow;
- (void)applyFrameTheme;
- (void)handleCommand:(const acecode::desktop::PanelWindowMessage&)message
          fromOrigin:(const std::string&)origin;
- (BOOL)closesForMainNavigation:(const std::string&)target;
- (void)forwardBindingCall:(const std::string&)message
                fromOrigin:(const std::string&)origin
                     reply:(void (^)(id, NSString*))reply;
- (void)evaluateScript:(const std::string&)script;
@end

// WKUserContentController 强持有消息处理对象;用一个只弱引用窗口控制器的转发对象,
// 避免窗口控制器被网页视图的配置反过来持有。
@interface ACECodePanelScriptBridge : NSObject <WKScriptMessageHandler>
@property(nonatomic, weak) ACECodePanelWindowController* controller;
@end

@implementation ACECodePanelScriptBridge

- (void)userContentController:(WKUserContentController*)userContentController
      didReceiveScriptMessage:(WKScriptMessage*)message {
    (void)userContentController;
    ACECodePanelWindowController* controller = self.controller;
    if (!controller || ![message.body isKindOfClass:[NSString class]]) return;
    [controller handleCommand:parse_panel_window_mac_message(
                                  utf8(static_cast<NSString*>(message.body)))
                   fromOrigin:script_message_origin(message)];
}

@end

// 内嵌浏览器那一组 binding 的调用(panel_window_bindings.hpp):带回复的消息,只认顶层
// 文档。与上面一样只弱引用窗口控制器。
API_AVAILABLE(macos(11.0))
@interface ACECodePanelBindingBridge : NSObject <WKScriptMessageHandlerWithReply>
@property(nonatomic, weak) ACECodePanelWindowController* controller;
@end

@implementation ACECodePanelBindingBridge

- (void)userContentController:(WKUserContentController*)userContentController
      didReceiveScriptMessage:(WKScriptMessage*)message
                 replyHandler:(void (^)(id reply, NSString* errorMessage))replyHandler {
    (void)userContentController;
    ACECodePanelWindowController* controller = self.controller;
    if (!controller || !message.frameInfo.isMainFrame ||
        ![message.body isKindOfClass:[NSString class]]) {
        replyHandler(nil, @"rejected");
        return;
    }
    [controller forwardBindingCall:utf8(static_cast<NSString*>(message.body))
                        fromOrigin:script_message_origin(message)
                             reply:replyHandler];
}

@end

@implementation ACECodePanelWindowController {
    NSString* _panelID;
    std::string _origin;
    NSWindow* _window;
    ACECodePanelWebView* _webView;
    ACECodePanelScriptBridge* _bridge;
    id _bindingBridge;  // ACECodePanelBindingBridge(macOS 11+);不转接时为 nil
    BOOL _closing;
    BOOL _tornDown;
    BOOL _observingTitle;
    BOOL _startMaximized;
    // 页面自己画标题条:窗口没有系统标题栏,只留红绿灯(请求地址带 ace_panel_chrome=1 时)。
    BOOL _customChrome;
    BOOL _slideShow;  // 放映的观众窗口,不动记住的面板位置
    acecode::desktop::RendererRecoveryTracker _reloads;
}

- (instancetype)initWithPanelID:(NSString*)panelID
                            url:(NSURL*)url
                       mainView:(WKWebView*)mainView
                       features:(WKWindowFeatures*)features {
    self = [super init];
    if (!self) return nil;
    _panelID = [panelID copy];
    _origin = web_origin(utf8(url.absoluteString));

    // 新的 configuration(不用回调给的那份,它带着与主页面的关联),但数据仓库是
    // 主页面的同一个:BroadcastChannel / localStorage 相通。
    WKWebViewConfiguration* mainConfiguration = mainView.configuration;
    WKWebViewConfiguration* configuration = [[WKWebViewConfiguration alloc] init];
    configuration.websiteDataStore = mainConfiguration.websiteDataStore;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    // 旧系统上同一个进程池才共享会话级状态;新系统上这个属性已不起作用。
    configuration.processPool = mainConfiguration.processPool;
#pragma clang diagnostic pop
    // 与主页面一致的开关(webview 库在主页面上设的那几项)。
    for (NSString* key in @[
             @"developerExtrasEnabled", @"javaScriptCanAccessClipboard", @"DOMPasteAllowed",
             @"fullScreenEnabled"
         ]) {
        @try {
            id value = [mainConfiguration.preferences valueForKey:key];
            if (value) [configuration.preferences setValue:value forKey:key];
        } @catch (NSException* exception) {
            (void)exception;
        }
    }

    WKUserContentController* content = configuration.userContentController;
    [content addUserScript:[[WKUserScript alloc]
                               initWithSource:ns_string(kPanelWindowInitScript)
                                injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                             forMainFrameOnly:NO]];
    // 这份前端会自己画标题条(地址里声明了)才去掉系统标题栏;旧前端保留系统标题栏。
    _customChrome = panel_window_wants_custom_chrome(utf8(url.absoluteString)) ? YES : NO;
    _slideShow = panel_window_is_slide_show(utf8(url.absoluteString)) ? YES : NO;
    if (_customChrome) {
        [content addUserScript:[[WKUserScript alloc]
                                   initWithSource:ns_string(panel_window_chrome_init_script("macos"))
                                    injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                 forMainFrameOnly:YES]];
    }
    _bridge = [[ACECodePanelScriptBridge alloc] init];
    _bridge.controller = self;
    [content addScriptMessageHandler:_bridge name:ns_string(kPanelWindowMacMessageHandler)];
    if (!g_bridge.init_script.empty()) {
        if (@available(macOS 11.0, *)) {
            [content addUserScript:[[WKUserScript alloc]
                                       initWithSource:ns_string(g_bridge.init_script)
                                        injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                     forMainFrameOnly:YES]];
            ACECodePanelBindingBridge* bindingBridge = [[ACECodePanelBindingBridge alloc] init];
            bindingBridge.controller = self;
            [content addScriptMessageHandlerWithReply:bindingBridge
                                         contentWorld:[WKContentWorld pageWorld]
                                                 name:ns_string(kPanelBridgeMacMessageHandler)];
            _bindingBridge = bindingBridge;
        }
    }

    NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                              NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
    // 内容区铺到窗口顶边,标题栏透明、不显示标题,只留系统的红绿灯(与主窗口相同的做法)。
    if (_customChrome) style |= NSWindowStyleMaskFullSizeContentView;
    const PanelWindowPlacement placement =
        compute_panel_placement(features, mainView.window, style, _slideShow == NO);
    _startMaximized = placement.maximized ? YES : NO;
    const CocoaWindowFrame cocoa =
        cocoa_frame_from_top_left_rect(placement.rect, primary_screen_top());
    const NSRect frame = NSMakeRect(cocoa.x, cocoa.y, cocoa.width, cocoa.height);
    const NSRect contentRect = [NSWindow contentRectForFrameRect:frame styleMask:style];

    _window = [[NSWindow alloc] initWithContentRect:contentRect
                                          styleMask:style
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    // ARC 持有窗口;不设 NO 的话关窗时 AppKit 会再释放一次。
    _window.releasedWhenClosed = NO;
    _window.title = ns_string(kPanelWindowFallbackTitle);
    _window.contentMinSize =
        NSMakeSize(kMinimumPanelWindowWidthDip, kMinimumPanelWindowHeightDip);
    if (_customChrome) {
        _window.titleVisibility = NSWindowTitleHidden;
        _window.titlebarAppearsTransparent = YES;
        _window.movableByWindowBackground = NO;
    }
    _window.delegate = self;

    _webView = [[ACECodePanelWebView alloc]
        initWithFrame:NSMakeRect(0, 0, contentRect.size.width, contentRect.size.height)
        configuration:configuration];
    _webView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _webView.navigationDelegate = self;
    _webView.UIDelegate = self;
    if (@available(macOS 13.3, *)) {
        // 与主页面一致:能不能用 Safari 的网页检查器。
        @try {
            id inspectable = [mainView valueForKey:@"inspectable"];
            if (inspectable) [_webView setValue:inspectable forKey:@"inspectable"];
        } @catch (NSException* exception) {
            (void)exception;
        }
    }
    _window.contentView = _webView;
    [self applyFrameTheme];
    [_webView addObserver:self
               forKeyPath:@"title"
                  options:NSKeyValueObservingOptionNew
                  context:kPanelTitleContext];
    _observingTitle = YES;
    [_webView loadRequest:[NSURLRequest requestWithURL:url]];
    return self;
}

- (void)dealloc {
    // 正常路径在 tearDown 里已撤掉;这里只兜住没走到关窗就被释放的情况。
    if (_observingTitle) {
        @try {
            [_webView removeObserver:self forKeyPath:@"title" context:kPanelTitleContext];
        } @catch (NSException* exception) {
            (void)exception;
        }
    }
}

- (void)showInFront {
    if (_tornDown) return;
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    if ([_window isMiniaturized]) [_window deminiaturize:nil];
    [_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    if (_startMaximized) {
        _startMaximized = NO;
        if (![_window isZoomed]) [_window zoom:nil];
    }
}

// 标题栏跟随页面底色:透明标题栏露出窗口底色,明暗(标题文字、红绿灯)按底色深浅定。
// 否则应用是深色主题、系统是浅色时,深色页面上压着一条浅色标题栏。
- (void)applyFrameTheme {
    if (_tornDown || !g_page_background) return;
    const WindowBackgroundColor color = *g_page_background;
    _window.titlebarAppearsTransparent = YES;
    _window.backgroundColor = [NSColor colorWithSRGBRed:color.r / 255.0
                                                  green:color.g / 255.0
                                                   blue:color.b / 255.0
                                                  alpha:1.0];
    _window.appearance = [NSAppearance appearanceNamed:window_background_is_dark(color)
                                                           ? NSAppearanceNameDarkAqua
                                                           : NSAppearanceNameAqua];
}

// 无条件关窗(不再询问页面)。
- (void)closeNow {
    if (_tornDown) return;
    [_window close];
}

// 把最大化(缩放)/ 全屏状态告诉页面:全屏时红绿灯不在,页签栏左边不用给它留位。
- (void)pushWindowStateFullscreen:(BOOL)fullscreen {
    if (_tornDown || !_customChrome || !_webView) return;
    const bool zoomed = [_window isZoomed] == YES;
    [_webView evaluateJavaScript:ns_string(panel_window_state_script(zoomed, fullscreen == YES))
               completionHandler:nil];
}

- (BOOL)isFullscreen {
    return ([_window styleMask] & NSWindowStyleMaskFullScreen) != 0 ? YES : NO;
}

// 页面按在标题条空白处:交给系统的窗口拖动。脚本消息到达时鼠标按下事件已经过去,
// 用当前鼠标位置合成一个(与主窗口的 mac_perform_window_drag 相同)。
- (void)startWindowDrag {
    NSEvent* event = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown
                                        location:[_window mouseLocationOutsideOfEventStream]
                                   modifierFlags:0
                                       timestamp:[[NSProcessInfo processInfo] systemUptime]
                                    windowNumber:[_window windowNumber]
                                         context:nil
                                     eventNumber:0
                                      clickCount:1
                                        pressure:1.0];
    if (event) [_window performWindowDragWithEvent:event];
}

- (void)handleCommand:(const acecode::desktop::PanelWindowMessage&)message
          fromOrigin:(const std::string&)origin {
    if (_tornDown || origin != _origin) return;
    switch (message.command) {
    case PanelWindowCommand::Close: {
        // 不在脚本消息回调里拆网页视图,推迟到回调返回之后。
        __weak ACECodePanelWindowController* weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            [weakSelf closeNow];
        });
        break;
    }
    case PanelWindowCommand::Focus:
        [self showInFront];
        break;
    case PanelWindowCommand::Drag:
        // 全屏的窗口不能拖;窗口命令只在页面自己画标题条的窗口上有效。
        if (_customChrome && ![self isFullscreen]) [self startWindowDrag];
        break;
    case PanelWindowCommand::Minimize:
        if (_customChrome) [_window miniaturize:nil];
        break;
    case PanelWindowCommand::ToggleMaximize:
        if (_customChrome && ![self isFullscreen]) {
            [_window zoom:nil];
            [self pushWindowStateFullscreen:NO];
        }
        break;
    case PanelWindowCommand::QueryState:
        [self pushWindowStateFullscreen:[self isFullscreen]];
        break;
    case PanelWindowCommand::Resize:
        // 窗口边缘的缩放由系统处理,页面不会发这条。
    case PanelWindowCommand::None:
        break;
    }
}

- (BOOL)closesForMainNavigation:(const std::string&)target {
    return main_navigation_closes_panel(_origin, target) ? YES : NO;
}

- (void)forwardBindingCall:(const std::string&)message
                fromOrigin:(const std::string&)origin
                     reply:(void (^)(id, NSString*))reply {
    const auto call = parse_panel_bridge_call(message);
    const auto handler = g_bridge.call;
    if (_tornDown || origin != _origin || !call || !handler) {
        reply(nil, @"rejected");
        return;
    }
    auto once = std::make_shared<MacScriptReply>(reply);
    handler((__bridge void*)_window, call->name, call->args_json,
            [once, id = call->id](const std::string& result) {
                once->send(panel_bridge_reply(id, result));
            });
}

- (void)evaluateScript:(const std::string&)script {
    if (_tornDown || !_webView) return;
    [_webView evaluateJavaScript:ns_string(script) completionHandler:nil];
}

// 内嵌浏览器的原生视图挂在这个窗口里时搬回主窗口(agent_browser_surface_window.hpp)。
- (void)releaseSurfaces {
    const auto release = g_bridge.release;
    if (release && _window) release((__bridge void*)_window);
}

- (void)rememberFrame {
    if (_slideShow) return;
    if (!_window || ([_window styleMask] & NSWindowStyleMaskFullScreen) != 0) return;
    SavedDesktopWindowBounds bounds;
    bounds.dpi = kLogicalDesktopWindowDpi;
    bounds.maximized = [_window isZoomed] == YES;
    // 缩放状态下拿不到缩放前的外框:有上次记住的就沿用它,只更新「已缩放」。
    bounds.rect = bounds.maximized && g_remembered
        ? g_remembered->rect
        : top_left_rect([_window frame], primary_screen_top());
    if (bounds.rect.right <= bounds.rect.left || bounds.rect.bottom <= bounds.rect.top) return;
    g_remembered = bounds;
    g_remembered_loaded = true;
    write_panel_window_bounds(bounds);
}

- (void)tearDown {
    if (_tornDown) return;
    _tornDown = YES;
    ACECodePanelWindowController* keepAlive = self;
    [self releaseSurfaces];  // 网页视图还在:原生视图从它上面搬走
    [self rememberFrame];
    if (_observingTitle) {
        @try {
            [_webView removeObserver:self forKeyPath:@"title" context:kPanelTitleContext];
        } @catch (NSException* exception) {
            (void)exception;
        }
        _observingTitle = NO;
    }
    [_webView.configuration.userContentController
        removeScriptMessageHandlerForName:ns_string(kPanelWindowMacMessageHandler)];
    _bridge.controller = nil;
    if (@available(macOS 11.0, *)) {
        if (_bindingBridge) {
            [_webView.configuration.userContentController
                removeScriptMessageHandlerForName:ns_string(kPanelBridgeMacMessageHandler)
                                     contentWorld:[WKContentWorld pageWorld]];
            ACECodePanelBindingBridge* bindingBridge = _bindingBridge;
            bindingBridge.controller = nil;
            _bindingBridge = nil;
        }
    }
    _webView.navigationDelegate = nil;
    _webView.UIDelegate = nil;
    [_webView stopLoading];
    _window.delegate = nil;

    const std::string panelID = utf8(_panelID);
    [g_panels removeObjectForKey:_panelID];
    LOG_INFO("[desktop] panel window closed id=" + panelID);
    notify_main_page_panel_closed(panelID);
    // 此刻还在 AppKit 的关窗调用栈里:窗口和网页视图推迟到本轮事件之后再释放。
    dispatch_async(dispatch_get_main_queue(), ^{
        (void)keepAlive;
    });
}

// ── NSWindowDelegate ────────────────────────────────────────────────

// 用户点标题栏关闭按钮:先让页面知道,脚本回调后或约 100ms 后无条件关窗。
- (BOOL)windowShouldClose:(NSWindow*)sender {
    (void)sender;
    if (_closing || _tornDown || !_webView) return YES;
    _closing = YES;
    __weak ACECodePanelWindowController* weakSelf = self;
    [_webView evaluateJavaScript:ns_string(kPanelWindowClosingScript)
               completionHandler:^(id result, NSError* error) {
                   (void)result;
                   (void)error;
                   [weakSelf closeNow];
               }];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(100 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
                       [weakSelf closeNow];
                   });
    return NO;
}

- (void)windowWillClose:(NSNotification*)notification {
    (void)notification;
    [self tearDown];
}

// 进全屏时红绿灯收起,退出后回来:页面据此决定页签栏左边留不留位。
- (void)windowWillEnterFullScreen:(NSNotification*)notification {
    (void)notification;
    [self pushWindowStateFullscreen:YES];
}

- (void)windowDidFailToEnterFullScreen:(NSWindow*)window {
    (void)window;
    [self pushWindowStateFullscreen:NO];
}

- (void)windowDidExitFullScreen:(NSNotification*)notification {
    (void)notification;
    [self pushWindowStateFullscreen:NO];
}

// ── 标题跟随 document.title ─────────────────────────────────────────

- (void)observeValueForKeyPath:(NSString*)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id>*)change
                       context:(void*)context {
    if (context != kPanelTitleContext) {
        [super observeValueForKeyPath:keyPath ofObject:object change:change context:context];
        return;
    }
    if (_tornDown) return;
    _window.title = ns_string(panel_window_title(utf8(_webView.title)));
}

// ── WKNavigationDelegate ────────────────────────────────────────────

- (void)webView:(WKWebView*)webView
    decidePolicyForNavigationAction:(WKNavigationAction*)navigationAction
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
    (void)webView;
    const std::string target = utf8(navigationAction.request.URL.absoluteString);
    if (!navigationAction.targetFrame) {
        // 面板里再发起的新窗口:http(s) 交给系统浏览器,其余拒绝。
        open_http_url_externally(target);
        decisionHandler(WKNavigationActionPolicyCancel);
        return;
    }
    if (navigationAction.targetFrame.isMainFrame && !panel_window_may_navigate(_origin, target)) {
        LOG_WARN("[desktop] panel window blocked a navigation to another origin id=" +
                 utf8(_panelID));
        decisionHandler(WKNavigationActionPolicyCancel);
        return;
    }
    decisionHandler(WKNavigationActionPolicyAllow);
}

// 网页内容进程退出(内存耗尽、崩溃)后自己重新加载,按时间窗限次。
- (void)webViewWebContentProcessDidTerminate:(WKWebView*)webView {
    switch (_reloads.on_failure(RendererFailure::RenderProcessExited, now_ms())) {
    case RendererRecoveryAction::Reload:
        LOG_WARN("[desktop] panel window web content process exited; reloading id=" +
                 utf8(_panelID));
        [self releaseSurfaces];  // 新页面就绪后会重新要回
        [webView reload];
        break;
    case RendererRecoveryAction::GiveUp:
        LOG_ERROR("[desktop] panel window web content process exited again; automatic reload "
                  "limit reached id=" + utf8(_panelID));
        break;
    case RendererRecoveryAction::Ignore:
        break;
    }
}

// ── WKUIDelegate ────────────────────────────────────────────────────

- (WKWebView*)webView:(WKWebView*)webView
    createWebViewWithConfiguration:(WKWebViewConfiguration*)configuration
               forNavigationAction:(WKNavigationAction*)navigationAction
                    windowFeatures:(WKWindowFeatures*)windowFeatures {
    (void)webView;
    (void)configuration;
    (void)windowFeatures;
    // 正常情况下新窗口请求已在上面的导航策略里处理并取消;这里只是兜底。
    open_http_url_externally(utf8(navigationAction.request.URL.absoluteString));
    return nil;
}

// <input type=file>:与 webview 库给主页面的实现一致,弹系统的文件选择面板。
- (void)webView:(WKWebView*)webView
    runOpenPanelWithParameters:(WKOpenPanelParameters*)parameters
              initiatedByFrame:(WKFrameInfo*)frame
             completionHandler:(void (^)(NSArray<NSURL*>* URLs))completionHandler {
    (void)webView;
    (void)frame;
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.allowsMultipleSelection = parameters.allowsMultipleSelection;
    if (@available(macOS 10.13.4, *)) {
        panel.canChooseDirectories = parameters.allowsDirectories;
    }
    const NSModalResponse response = [panel runModal];
    completionHandler(response == NSModalResponseOK ? panel.URLs : nil);
}

@end

// 主页面的地址变了(整页跳到另一个 workspace 的端口):旧源的面板窗口跟着关。
@implementation ACECodePanelMainObserver {
    __weak WKWebView* _view;
    BOOL _observing;
}

- (instancetype)initWithView:(WKWebView*)view {
    self = [super init];
    if (self && view) {
        _view = view;
        [view addObserver:self
               forKeyPath:@"URL"
                  options:NSKeyValueObservingOptionNew
                  context:kMainURLContext];
        _observing = YES;
    }
    return self;
}

- (void)invalidate {
    WKWebView* view = _view;
    if (_observing && view) {
        @try {
            [view removeObserver:self forKeyPath:@"URL" context:kMainURLContext];
        } @catch (NSException* exception) {
            (void)exception;
        }
    }
    _observing = NO;
}

- (void)observeValueForKeyPath:(NSString*)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id>*)change
                       context:(void*)context {
    if (context != kMainURLContext) {
        [super observeValueForKeyPath:keyPath ofObject:object change:change context:context];
        return;
    }
    WKWebView* view = _view;
    if (!_observing || !view) return;
    const std::string target = utf8(view.URL.absoluteString);
    for (ACECodePanelWindowController* controller in [g_panels allValues]) {
        if (![controller closesForMainNavigation:target]) continue;
        // 不在 KVO 回调里拆窗口,推迟到回调返回之后。
        dispatch_async(dispatch_get_main_queue(), ^{
            [controller closeNow];
        });
    }
}

@end

namespace {

void open_or_focus_panel(const std::string& panel_id,
                         NSURL* url,
                         WKWebView* main_view,
                         WKWindowFeatures* features) {
    NSString* key = ns_string(panel_id);
    if (!g_panels) g_panels = [NSMutableDictionary dictionary];
    // 同一个 id 已经有窗口:恢复并提到前面,不建第二个。
    if (ACECodePanelWindowController* existing = g_panels[key]) {
        [existing showInFront];
        return;
    }
    ACECodePanelWindowController* controller =
        [[ACECodePanelWindowController alloc] initWithPanelID:key
                                                          url:url
                                                     mainView:main_view
                                                     features:features];
    if (!controller) {
        LOG_WARN("[desktop] panel window could not be created id=" + panel_id);
        notify_main_page_panel_closed(panel_id);
        return;
    }
    g_panels[key] = controller;
    [controller showInFront];
    LOG_INFO("[desktop] panel window opened id=" + panel_id);
}

// 补到主 WKWebView 的 UIDelegate 类上的方法实现。
WKWebView* acecode_main_create_web_view(id self,
                                        SEL command,
                                        WKWebView* web_view,
                                        WKWebViewConfiguration* configuration,
                                        WKNavigationAction* action,
                                        WKWindowFeatures* features) {
    NSURL* url = action.request.URL;
    const std::string request = utf8(url.absoluteString);
    const std::string opener = utf8(web_view.URL.absoluteString);
    if (const auto panel_id = panel_window_request_id(opener, request)) {
        open_or_focus_panel(*panel_id, url, web_view, features);
        return nil;  // 约定:页面里 window.open 得到 null
    }
    if (g_original_create_web_view) {
        return g_original_create_web_view(self, command, web_view, configuration, action,
                                          features);
    }
    return nil;  // 原来没有这个方法,等同于不开新窗口
}

} // namespace

namespace acecode::desktop::detail {

bool install_mac_panel_windows(WKWebView* main_view) {
    if (!main_view) return false;
    id delegate = main_view.UIDelegate;
    Class delegate_class = delegate ? object_getClass(delegate) : Nil;
    if (!delegate_class) {
        LOG_WARN("[desktop] panel windows unavailable: the main web view has no UI delegate");
        return false;
    }
    const SEL selector =
        @selector(webView:createWebViewWithConfiguration:forNavigationAction:windowFeatures:);
    const IMP replacement = reinterpret_cast<IMP>(acecode_main_create_web_view);
    if (Method existing = class_getInstanceMethod(delegate_class, selector)) {
        // 库自己实现了这个方法:换成我们的,非面板请求转调原实现。
        const IMP current = method_getImplementation(existing);
        if (current != replacement) {
            g_original_create_web_view = reinterpret_cast<CreateWebViewImp>(current);
            method_setImplementation(existing, replacement);
        }
    } else {
        const auto description =
            protocol_getMethodDescription(@protocol(WKUIDelegate), selector, NO, YES);
        if (!class_addMethod(delegate_class, selector, replacement,
                             description.types ? description.types : "@@:@@@@")) {
            LOG_WARN("[desktop] panel windows unavailable: could not extend the UI delegate");
            return false;
        }
    }
    // WebKit 只在 setUIDelegate: 里记录代理实现了哪些方法;补完方法必须重新赋值一次,
    // 否则新方法永远不会被调用。库自己强持有这个代理,UIDelegate 属性是弱引用。
    main_view.UIDelegate = nil;
    main_view.UIDelegate = delegate;

    g_main_view = main_view;
    g_quiet = false;
    [g_main_observer invalidate];
    g_main_observer = [[ACECodePanelMainObserver alloc] initWithView:main_view];
    LOG_INFO("[desktop] panel window host installed");
    return true;
}

void set_mac_panel_window_background(WindowBackgroundColor color) {
    g_page_background = color;
    for (ACECodePanelWindowController* controller in [g_panels allValues]) {
        [controller applyFrameTheme];
    }
}

void install_panel_window_bridge(PanelWindowBridge bridge) {
    g_bridge = std::move(bridge);
}

void eval_in_panel_windows(const std::string& js) {
    for (ACECodePanelWindowController* controller in [g_panels allValues]) {
        [controller evaluateScript:js];
    }
}

void shutdown_mac_panel_windows() {
    g_quiet = true;
    [g_main_observer invalidate];
    g_main_observer = nil;
    for (ACECodePanelWindowController* controller in [g_panels allValues]) {
        [controller closeNow];
    }
    [g_panels removeAllObjects];
    g_main_view = nil;
}

} // namespace acecode::desktop::detail
#endif
