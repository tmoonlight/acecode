# Linux 桌面壳:用已安装的 Chromium 显示界面

WebKitGTK 在 Linux 上画得慢。系统里装了合适的 Chromium 系浏览器(Chromium、Chrome、Edge、Brave、Vivaldi)时,桌面壳改用它来显示界面,不额外打包浏览器;没有合适的就照旧用 WebKitGTK。Windows / macOS 不受影响,仍是 webview 0.12.0。

## 选哪个内核

启动时在第一次用到 GTK 之前决定([linux_chromium_webview.cpp](../../src/apps/desktop/linux_chromium_webview.cpp) 的 `prepare_linux_web_engine`),日志里搜 `[desktop] using`。

| 设置 | 值 | 作用 |
| --- | --- | --- |
| `desktop.linux_web_engine`(config.json) | `auto`(默认) | 有合适的 Chromium 就用,否则 WebKitGTK |
| | `chromium` | 目前与 `auto` 相同;失败时一样退回,不会打不开 |
| | `webkitgtk` | 不找 Chromium |
| `ACECODE_LINUX_WEB_ENGINE` | 同上 | 盖过配置,排障用 |
| `WEBVIEW_CHROMIUM_EXECUTABLE` | 路径或命令名 | 只用指定的浏览器 |
| `WEBVIEW_CHROMIUM_ARGUMENTS` | 命令行参数 | 附加给浏览器 |

下面几种情况用 WebKitGTK:没装浏览器、浏览器启动不了(例如用 root 运行)、内核低于 111、没有 X11 / XWayland、`GDK_BACKEND` 排除了 x11。

- **最低 111**:前端用的 Tailwind v4 依赖 `@layer` 与 `color-mix`,更旧的内核上样式整套不生效。Deepin 20 自带浏览器是 93,所以那里默认仍是 WebKitGTK,另装新版 Chrome / Chromium 后自动切换。Deepin 25 的软件源里就有 139(x64 与 ARM64 都有),`sudo apt install chromium` 之后即可。
- 要启动浏览器才知道内核版本(约一秒)。太旧的按「路径 + 大小 + 修改时间」记在 state.json 的 `linux_chromium_too_old`,文件没变就不再试。snap / flatpak 的入口文件不随更新变化,不记。判断逻辑在 [linux_web_engine_policy.cpp](../../src/apps/desktop/linux_web_engine_policy.cpp)。
- Wayland 会话里走 XWayland,见下面的「Wayland」。

## 结构

- 底层是 webview 的 fork:`github.com/tmoonlight/webview` 的 `chromium-backend` 分支,提交钉在 [acecode_desktop.cmake](../../cmake/acecode_desktop.cmake) 的 `ACECODE_WEBVIEW_CHROMIUM_COMMIT`,只取头文件。浏览器用独立的用户数据目录(`~/.local/share/acecode/webview/`),经管道用 DevTools 协议控制,不开端口。
- 主程序还链着 webview 0.12.0,两份的类名相同、内容不同。只有 `linux_chromium_webview.cpp` 能包含 fork 的头文件,包含之前用宏把命名空间改名,**不要**在别的文件里包含它。
- [linux_webview.hpp](../../src/apps/desktop/linux_webview.hpp) 的 `LinuxWebview` 与 `webview::webview` 成员同名,`WebHost` 经 `HostWebview`([host_webview.hpp](../../src/apps/desktop/host_webview.hpp))使用,另外两个平台上它就是 `webview::webview`。
- WebKitGTK 不链接,真要用它显示界面时才加载([linux_webkit_lazy.hpp](../../src/apps/desktop/linux_webkit_lazy.hpp)),用到新的 `webkit_*` 函数要在那里加一行。为什么,以及内存实际花在哪里,见 [memory-usage.md](../memory-usage.md)。
- 窗口仍是我们自己的 GtkWindow,位置记忆、启动隐藏、图标、Deepin 圆角沿用原来的代码,浏览器窗口作为子窗口铺满它。

## Wayland

Wayland 会话里界面和内嵌浏览器都走 XWayland:别的进程的窗口只有 X11 放得进来。桌面壳让 GTK 用 X11,给浏览器带 `--ozone-platform=x11`(新版 Chromium 在 Wayland 会话里默认不用 X11),两者缺一不可。

- Deepin 23 / 25 的合成器(`deepin-kwin-wayland`,25 起还有 `treeland`)把 `xwayland` 列为必装依赖,会话也不设 `GDK_BACKEND`,所以这条路总是可用。真没有 XWayland 时退回 WebKitGTK,侧边栏浏览器随之没有。
- **缩放不是整数倍时**,看系统怎么对待 X11 程序:让程序自己缩放(`Xft.dpi` 随之改变)时清晰;由系统拉伸时文字发虚,这是 XWayland 的限制,介意的话选 `webkitgtk`。两种方式下位置和点击都对。
- 中文输入经 `GTK_IM_MODULE=fcitx` 和 D-Bus,与 X11 会话相同,候选窗跟着光标。和 Wayland 程序之间的复制粘贴由合成器转接。
- **窗框**:Deepin 的合成器用显卡合成时,给没有标题栏的 X11 窗口自动画圆角、边框和阴影,主窗口和面板窗口都有,不用我们做什么。DTK 的开关(`_DEEPIN_NO_TITLEBAR`)在 Wayland 会话里没人接(窗框插件登记它的时候 XWayland 还没起来),日志里是 `DTK frame effects enabled=0`,属于正常。合成器退回软件合成(QPainter,例如没有显卡驱动)时什么都不画,窗口是直角。

### 验收

[deepin_wayland_desktop_test.mjs](../../tests/scripts/deepin_wayland_desktop_test.mjs) 从官方源装一套 Deepin 25,在它自己的合成器里装上我们的 Deepin 包,用它的 Chromium 跑一遍界面、侧边栏网页、打字、面板窗口、最大化、退出;再换成走 OpenGL 的 Wayland 会话和 X11 会话,看两个窗口的圆角和阴影。手头没有 ARM 机器时,手动触发流水线 `deepin-wayland-check`:x64 与真 ARM64 各跑一次,截图和日志在产物里。

- **嵌在虚拟屏幕里的合成器只会用 QPainter,不画圆角和阴影**,看窗框要用 `--virtual` 加 OpenGL(软件模拟的显卡),画面向合成器自己要。曾经拿嵌套的截图得出「Wayland 上是直角」的错误结论。
- 合成器嵌在虚拟屏幕里运行,要关掉它的几个特效,否则任何程序一最大化它就退出;复制出来的合成器不能改文件名,它会检查。
- 同一个用户同时跑两份 ACECode 时,「再次启动唤回窗口」会送到先启动的那一份(地址只按用户区分),并行测试要避开。
- 用 root 起的 Chromium 若套了额外的沙箱外壳,输入法会连不上,先拿普通 Chromium 窗口对照。

## 改这一块之前要知道的

- **浏览器窗口必须在显示之前就收进来**,不能等窗口管理器接管之后再要回来。后一种做法在带合成的窗口管理器(GNOME)上约一半概率整窗空白:浏览器在正常画,画面却被扣在窗口管理器那边;读页面内容、发脚本都看不出来,所以验收必须截屏看颜色数。
- **GTK 窗口不能接受焦点**(`accept_focus` 恒为 FALSE,ICCCM 的 globally active)。接受了再转交的话,每次点击浏览器都会先失一次焦点,下拉菜单一打开就关。代价是 `gtk_window_present` 不会请求激活,要另外调 `activate()`。
- 焦点和拖放消息被 GDK 自己消化,`gdk_window_add_filter` 收不到,只能在 Xlib 解码时截(`XESetWireToEvent`)。
- **拖动窗口**:按下鼠标后指针归浏览器所有,来不及再叫窗口管理器接手。页面在鼠标移到标题栏时就报出能拖的矩形(`topBarWindowDrag.js::topBarWindowDragArea`),外壳在那里盖一层透明窗口接住按下。所以 `start_window_drag` / `start_window_resize` 在这个模式下什么都不做,收到的只是补发给页面的点击。
- **滚轮**:浏览器窗口外的容器用被动按钮抓取抢先拿到点击,抓取只覆盖 1-3 键。抓 `AnyButton` 会把 Xwayland 为每个滚轮档位模拟出的 ButtonPress 4/5 也抓走,同步抓取冻结指针后 Chromium 又丢弃回放的核心滚轮事件,鼠标滚轮就不再滚动;触摸板的小数滚动大部分不受影响,所以症状很像只坏了鼠标滚轮。[acecode_webview_chromium_patch.cmake](../../cmake/acecode_webview_chromium_patch.cmake) 在配置阶段修正 fork 的 `x11_container`;fork 自己发布同样修改后删掉这个补丁。
- **拖进来的文件**:Chromium 不给 `text/uri-list`。[注入脚本](../../src/apps/desktop/linux_chromium_page_script.hpp)先向外壳要路径,再补上 uri-list 重发一次 `drop`,前端原有的处理不用改。
- 跳转前要等浏览器确认注入脚本已登记,否则本机服务器响应太快时新页面会缺整套桥接(fork 里已处理)。
- 浏览器自己的快捷键(Ctrl+W、Ctrl+T 等)在页面没处理时一律拦下,隔离的 iframe 里也拦。翻译、保存密码的提示在新建用户数据目录时关掉。
- 窗口最小化或隐藏时页面的 `document.visibilityState` 变成 hidden。
- 麦克风只给原生代码打开的本机页面,摄像头拒绝;新窗口交给系统默认浏览器。

- **窗口管理器的角色由我们来做**:浏览器的窗口是子窗口,窗口管理器不认识它,它发出的请求没人理。隐藏状态、全屏都要由外壳回应;不回应全屏的话,Chromium 159 停在原来的窗口大小(1.0.64 的幻灯片放映就没有真正全屏),111 / 127 的内嵌页以为自己铺满了屏幕,退出全屏后画面错位或变空白。界面请求全屏时整个窗口全屏,内嵌网页请求时只铺满自己的区域。
- **网页打开的新窗口永远不能露面**:浏览器一定会先建出窗口,我们只能随后关掉。露面的那一下窗口管理器会切一次焦点,切回来时聊天框把光标抢走,用户正在地址栏里打的字就进了聊天框。所以这类窗口(角色是 `browser`,或 `WM_CLASS` 里带着打开它的那个窗口的编号)一创建就收走;开发者工具的窗口两条都不占,照常显示。
- 内嵌浏览器的每一页也是这样一个子窗口,全文见 [agent-browser.md](../agent-browser.md) 的「Linux」。

## 面板窗口

详情面板「在新窗口中打开」的规矩见 [panel-window.md](../web-chat/panel-window.md),这里只记 Linux 一侧([panel_window_linux.cpp](../../src/apps/desktop/panel_window_linux.cpp))。幻灯片放映的观众窗口走同一条路。

- **不让浏览器开那个窗口**。注入主页面的脚本把带 `ace_panel=` 的 `window.open` 改成调 `aceDesktop_openPanelWindow`。浏览器自己开的窗口只能事后关,那时里面的页面已经跑起来,会抢着向主页面报到。
- 窗口是另一个 GtkWindow,页面与内嵌浏览器的一页一样是浏览器的一个窗口,用默认的用户数据目录,所以和主页面共用数据、广播通道相通,渲染进程各自独立。按下按钮到窗口出现约 0.75 秒。多一个渲染进程,约 80 MB;关掉窗口后页面立刻就没了,进程由浏览器留着备用,半分钟内自己退出。
- 页面与外壳之间的消息用 Windows 那一套:外壳在面板页面里放一个同形的 `chrome.webview`,网页侧不用区分平台。
- 窗口大小要在 realize 之前定好,否则 mutter 给带标题栏的窗口留的是最小尺寸。
- 内嵌浏览器的画面在两个窗口之间搬(`LinuxChromiumView::move_to_window`),网页不重新加载。面板窗口没了时画面先搬回主窗口。
- 顶层跳转在协议里拦不下来,面板页面跳到别的源之后再拉回来,期间它发的消息不认。
- `GtkWindow` 要等页面关完才能销毁,浏览器的窗口还在里面。
- 系统不给窗口画边框和阴影时(KDE、Xfce,以及没用显卡合成的 Deepin),面板窗口自己画一条 1px 边线,不然盖在同色的主窗口上看不出边界。判断是 `linux_desktop_frames_borderless_windows`,Deepin 上每次开窗时向合成器问一次合成方式。会画的系统上**不要**再画,会叠成双线。
- Deepin 的 X11 会话里圆角和阴影还靠 DTK,每个窗口各挂一份,面板窗口的要先于主窗口的释放(Qt 的应用对象归主窗口那份所有)。

## 出故障时

- 退出时崩在 `LinuxChromiumWebview::resolve` / `eval`:引擎析构会把排着队的任务跑完,那时它自己和别的对象已经不在。`Impl::closing` 之后排队的任务和页面调用一律不执行,新加的回调照此经 `dispatch` / `bind` 走。
- 页面崩溃:自动重新加载,10 分钟内最多 3 次(与 Windows 共用 `RendererRecoveryTracker`)。
- 浏览器进程没了:保留 daemon、重启桌面壳(`make_webview_recovery_handler`),10 分钟内最多 2 次。

## 编译依赖

除了原来的 GTK / WebKitGTK 开发包,还要 XCB SHAPE:Debian / Ubuntu / Deepin 是 `libxcb-shape0-dev`。有静态库时静态链接这一小块,安装包不多依赖一个运行库。

## 还没做

- 没有在真实显卡、snap / flatpak 浏览器上实测过,`treeland` 也没有。已测(都是软件渲染):X11 下的 openbox、mutter、kwin、xfwm4,Wayland 下的 deepin-kwin、kwin、mutter、sway;Chromium 111 / 127 / 139 / 159;1、1.5、2 倍缩放。
