# Desktop multi-workspace 备忘

> 配套 change: `openspec/changes/add-desktop-multi-workspace/`、`openspec/changes/share-daemon-across-workspaces/`

## 关键模型

```
acecode-desktop.exe / ACECode.app (父)
  ├── WebHost (webview, 主窗口)
  ├── WorkspaceRegistry  ← .acecode/projects/<hash>/workspace.json
  └── DaemonPool
    └── Slot[__shared_daemon__/default]
      └── DaemonSupervisor → acecode.exe / Contents/MacOS/acecode-daemon daemon (shared port/token)
```

所有 workspace / session / conversation 共享同一个 daemon 子进程。workspace
身份通过 HTTP API 和 `SessionOptions{cwd, workspace_hash}` 传入 session 层,
每个 session 的 `AgentLoop`、`SessionManager`、tool context 都使用自身 cwd。
磁盘布局仍然是 `.acecode/projects/<cwd_hash>/`,兼容旧 session。

## 启动顺序

1. desktop 扫 `.acecode/projects/*` → `WorkspaceRegistry`
2. 读 `state.json::last_active_workspace_hash`;没有显式打开请求且 `state.json::last_session` 可恢复时,它所在的工作区优先(见「回到上次会话」)
3. `pick_active(last_active, current_path, registry)` → active hash
4. registry 空 + 进程 cwd 非空 → 自动 `register_new(cwd)`(首次安装兜底)
5. 注册 4 个 webview bridge:`aceDesktop_listWorkspaces / activateWorkspace / renameWorkspace / addWorkspace`
6. `pool.activate(__shared_daemon__/default)` → 拿到 `{port, token}` → `host.navigate("http://127.0.0.1:port/?token=...")`
7. 主窗口 `host.run()`

主窗口首次就绪后，桌面壳在后台检查旧版 `projects/<hash>/run` 子目录，只记录日志。工作区选择和窗口显示都无需等待这轮检查。退出时可以中止，旧目录保留原状。

## 回到上次会话

启动时直接打开上次停留的会话,实现在 [last_session.cpp](../../src/apps/desktop/last_session.cpp) 与 [lastSessionMemory.js](../../web/src/lib/lastSessionMemory.js):

- **记**:前端在当前会话变化时调 `aceDesktop_setLastSession({session_id, workspace_hash?, no_workspace?, read_only?})`,停在首页 / 定时任务 / 专家组件页时传 `null`,桌面壳写进 `state.json::last_session`(内容没变不落盘)。启动跳转落定之前不上报 —— 那时 `activeRef` 还是空的,会把上次的记录清掉。
- **恢复**时，桌面壳通过 `restorable_last_session(registry)` 读回记录。有工作区的会话要求工作区仍已登记且目录存在，启动时优先激活该工作区。导航 URL 携带 `open`、`workspace`（或 `no_workspace=1`）和 `restore=1`。
- 认证成功后优先请求自动恢复，等待时只在会话区显示进度，顶栏和侧栏可用。取消快捷键（默认 Esc）、超时或恢复失败会静默回到首页。用户改选后，旧请求返回也不会把页面切回去。显式跳转仍显示全屏遮罩。
- TUI 的 `--open-session` / 邀请链接等显式打开请求优先,此时不恢复。
- 记录只由桌面壳读写:端口每次启动都变,浏览器本地存储留不住;浏览器直连 daemon 与 webapp 兼容模式没有 bridge,不记也不恢复。

在 `web/` 中先运行 `pnpm build`，将 `ACE_DAEMON_BINARY` 指向当前工作树编译出的 `acecode`，再运行 `node scripts/test-startup-restore.mjs`。脚本使用临时用户目录和 Playwright，延迟恢复响应，检查等待时改选、快捷键、迟到响应、静默回退及显式跳转。可通过 `ACE_PLAYWRIGHT_MODULE`、`ACE_CHROMIUM_EXECUTABLE` 指定本地浏览器工具。

## 升级后重启

`aceDesktop_restartApp` 只做预检并请求退出;真正拉起新进程在 `host.run()` 返回、托盘与 daemon 全部收尾之后([desktop_restart.cpp](../../src/apps/desktop/desktop_restart.cpp))。那一刻旧进程的窗口早已销毁,它不再是前台程序,新进程因此拿不到前台权 —— 窗口会出现在别的窗口后面。处理分两头:

- **旧进程**:拉起时带 `--relaunched-after-update`。Windows 上顺手 `AllowSetForegroundWindow(新进程)`(只在自己仍有前台权时生效);macOS 上已安装的 `.app` 改经 LaunchServices 重启(`/usr/bin/open -n <bundle> --args …`),由系统激活新实例,`open` 失败、裸二进制(开发构建)或进程带着 `ACECODE_*` 环境变量(LaunchServices 不继承)时仍直接 exec。
- **新进程**:带该参数、或这是本版本装好后的第一次启动(`state.json::desktop_last_launch_version` 与当前版本不同;旧版本拉起新版本时不会带参数,靠这条兜住)时,首次显示主窗口走 [window_foreground.cpp](../../src/apps/desktop/window_foreground.cpp):临时并入当前前台线程的输入队列再激活(前台程序无响应时不并入),仍被拒绝就用一次置顶脉冲把窗口抬到最上层后立刻撤销。平时的启动不走这条路,用户启动后切去别的程序时不抢焦点。

macOS 的修复由旧进程执行,所以要到「装了这一版之后的下一次升级」才生效。

## 切换 workspace

前端 Sidebar 优先调用共享 daemon:
1. `GET /api/workspaces` 拉 workspace 列表。
2. `GET /api/workspaces/:hash/sessions` 按 workspace 拉 session。
3. 点击 workspace 只更新前端 active workspace,不切端口、不派生新 daemon。
4. 恢复 inactive conversation 时调用 `POST /api/workspaces/:hash/sessions/:id/resume`。

`aceDesktop_activateWorkspace(hash)` 仍保留为 bridge fallback:它只确保共享
daemon slot 已启动,并向 daemon `POST /api/workspaces` 注册 cwd,返回同一组
`{port, token}`。

## 添加 workspace

`+` 按钮 → `aceDesktop_addWorkspace()`:
1. desktop 端 `pick_folder` 弹 `IFileOpenDialog`(`FOS_PICKFOLDERS`)
2. 用户选目录 → `registry.register_new(cwd)` 写 `workspace.json`
3. 返回 `{hash, cwd, name}`
4. sidebar 调共享 daemon `POST /api/workspaces` 注册 cwd,然后把该 hash 设为 active

## 行内重命名

铅笔按钮 → input 替换 name 文本 → Enter / blur 提交 → `aceDesktop_renameWorkspace(hash, name)` → `set_name` 原子写盘 → sidebar 显示新名。Esc 取消复原。空名 / 未知 hash / 写盘失败均拒绝。

## 退出

- WebView 窗口关闭 → `host.run()` 返回
- 写 `last_active_workspace_hash` 到 `state.json`
- `pool.stop_all()` 停掉共享 daemon slot
- `Job Object KILL_ON_JOB_CLOSE` 是兜底:即使 desktop 进程被外部 kill,daemon 也会跟着死(参见 `add-desktop-shell` 的 design)

## 打开文件夹 / 在资源管理器中显示

桌面版及兼容模式点击对话中的文件链接时，能预览的文件在详情中打开，目录仍在文件树定位。压缩包、安装包等不支持的文件以及超过预览大小限制的文件会在系统文件管理器中选中，当前详情页签和草稿保持不变。普通浏览器不调用本机文件管理器。

原则:**尽量打开点什么,打不开要说清为什么,没打开绝不说「已打开」。** 右键菜单、文件链接、设置页和终端里的所有入口都落到同一个函数 `open_path_in_file_manager`([open_in_explorer.cpp](../../src/base/platform/native_ui/open_in_explorer.cpp)):桌面版主窗口经异步 bridge `aceDesktop_openInExplorer([path])`([open_in_explorer_bridge.cpp](../../src/apps/desktop/open_in_explorer_bridge.cpp)),面板窗口和兼容模式经 `POST /api/open-in-explorer`,终端直接调用。网页侧只许用 `openTargetInExplorer`(`openFolder.test.js` 守着),bridge 自己出错时改走接口。

**先定位置**(`resolve_open_in_explorer_target`,各平台共用):

- 认得出常见写法:外层引号、`file://` 地址、`~/`、Git Bash / WSL / Cygwin 的 `/c/…`、`/mnt/c/…`、`/cygdrive/c/…`,末尾的 `:12`、`#L12`(原样找不到时才去掉)。
- 目标不在(删除、移动、改名、worktree 已移除)就打开最近的、还在的上级文件夹,回复带 `fallback: "missing"`。不会退到盘符根目录,除非目标本来就在根目录下。
- 没有权限看里面的目录改为在上级文件夹里选中它(直接打开只会弹「拒绝访问」);Windows 路径太长(Shell 接口只到 259 个字符,先试 8.3 短名)同样退到上级。两种都带 `fallback: "unsupported"`。
- 规范化(`weakly_canonical`)失败不算失败,用原路径打开;失效的联接在它所在的文件夹里选中。
- 连不上的网络位置一次访问能卡 27 秒,所以整个过程放在单独的线程上,15 秒后回复 `timeout`;页面 2.5 秒没结果时先提示正在等。

**再打开**(Windows 实现 [open_in_explorer_win.cpp](../../src/base/platform/native_ui/open_in_explorer_win.cpp)):

- 目录按 PIDL 打开,**不要**把路径文本交给 `ShellExecute`:旁边有同名的 `tool.bat` / `tool.exe` 时,`open "…\tool"` 会运行那个程序,而路径可能是模型写的。
- 文件走 `SHOpenFolderAndSelectItems`(Chromium / Electron 的 showItemInFolder 同款),直接交给正在运行的资源管理器,文件夹已开着就复用那个窗口。**不要改回 `explorer.exe /select`**:它会让 COM 另起一个 `explorer.exe /factory,{75dff2b7…} -Embedding` 宿主进程来放窗口,实测约 1 秒,窗口关掉后宿主进程也不退出;现在只在 Shell 接口都失败时兜底用它,并写全路径。
- **窗口真的出来才算成功**:资源管理器可能回答成功却什么都不显示(刚关掉这个文件夹的窗口就再打开时能复现)。等 2 秒(已经建出窗口、只是还没显示时等到 6 秒),没有就再请求一次,还没有就回复 `no_window`。换过默认文件管理器时没有资源管理器窗口,有新窗口拿到前台、或前台换了人就算打开。
- Shell 接口要求 STA,调用方线程的 COM 状态不确定,所以每次起一个干净的 STA 线程执行。
- 前台:打开前 `AllowSetForegroundWindow(ASFW_ANY)`(窗口可能落在任意一个 explorer.exe,拿不到 PID);`IShellWindows::FindWindowSW` 在 Windows 11 上找不到资源管理器窗口,所以逐个窗口比对当前文件夹。前台还停在发起方就拉起来,用户已经切到别的程序就不抢(`decide_file_manager_window_action`)。没有前台权时(daemon / TUI)用 TOPMOST 脉冲抬 z 序并立即撤销;已经被用户设成置顶的窗口不碰,免得撤掉用户的置顶。

macOS 用 `open`,`.app` 这类包只在上级文件夹里选中(直接 `open` 会运行它);Linux 用 `xdg-open` 打开所在目录。两边都会看打开器是不是马上失败。

失败和退到上级文件夹都写日志,搜 `[open-folder]`(桌面版主窗口在 `desktop_*.log`,面板窗口与兼容模式在 `daemon_*.log`)。改了这一块在 Windows 上编 `open_in_explorer_smoke` 跑一遍(约 15 秒,会弹出并关掉真实的资源管理器窗口,不在 ctest 里)。

## 面板窗口

右侧面板「拉出」成独立系统窗口时,网页侧的约定与状态同步见 [docs/web-chat/panel-window.md](../web-chat/panel-window.md),这里只记桌面壳一侧。纯判断逻辑(哪些地址算面板窗口请求、消息解析、导航限制、窗口摆在哪)在 [panel_window_policy.cpp](../../src/apps/desktop/panel_window_policy.cpp),不依赖平台 API,单测 [panel_window_policy_test.cpp](../../tests/desktop/panel_window_policy_test.cpp)。

- **接管条件**:主页面 `window.open` 的地址与主页面**同源**,且 query 里第一个 `ace_panel` 是合法 id(`[A-Za-z0-9_-]{6,64}`)。其余新窗口请求照旧(file: 拦下交给拖放处理,http(s) 交给系统浏览器)。同一个 id 已经有窗口时只把它提到前面。
- **Windows**([panel_window_win.cpp](../../src/apps/desktop/panel_window_win.cpp)):主 WebView 的 `NewWindowRequested` 里 `put_Handled(TRUE)`(页面里 `window.open` 得到 null),自建普通边框的顶层窗口(有任务栏按钮,最小 420×320;图标是会话专用的,exe 资源 2,原稿 `assets/branding/acecode-session-icon.svg`,用 `scripts/regenerate_session_window_icon.py` 重新生成 `assets/windows/acecode_session.ico`,资源缺失时退回应用图标),用主 WebView 的**同一个 environment** 建新的 controller —— 同一份浏览器数据,`BroadcastChannel` / `localStorage` 相通,但不保留 opener、主页面卡死或被结束时不受牵连。开发者工具、默认右键菜单、浏览器快捷键与主 WebView 一致;关掉外部拖放(拖文件进来不会把页面导航走);顶层导航只许留在自己的源;里面再开的新窗口一律交给系统浏览器;剪贴板读取对自己的源自动放行(终端页签右键粘贴);页面缩放跟随主窗口;系统标题栏的明暗按页面底色决定。渲染进程退出后自己重载(与主页面同一套限次),浏览器主进程退出时直接关窗。
- **macOS**([panel_window_mac.mm](../../src/apps/desktop/panel_window_mac.mm),ARC):webview 库给主 WKWebView 的 UIDelegate 没有实现「新窗口」方法,运行期给那个类补上 `webView:createWebViewWithConfiguration:forNavigationAction:windowFeatures:`(库将来自己实现了就转调原实现),补完后要把 UIDelegate 重新赋值一次 WebKit 才会认。面板是新建的 NSWindow + WKWebView:新的 configuration,但 `websiteDataStore` 用主页面那一个。页面 → 原生走 `window.webkit.messageHandlers.acecodePanelWindow.postMessage('close' | 'focus')`。面板里的 WKWebView 是子类,拦下文件拖放(主页面的拖放接管改的是 WKWebView 类本身,否则拖进面板的文件会落到主页面)。标题栏透明、露出窗口底色,底色取主页面经 `aceDesktop_setWindowBackgroundColor` 推来的 `--ace-bg`,明暗(`DarkAqua` / `Aqua`)按它的深浅定 —— 与 Windows 一样,否则应用深色主题、系统浅色时深色页面上压着一条浅色标题栏;主窗口自己不用这个颜色。已在 Mac 上实机走过:拉出、面板里开终端并输入、面板里「放回主窗口」、点红色关闭按钮、位置记忆、深色主题标题栏。
- **Linux**([panel_window_linux.cpp](../../src/apps/desktop/panel_window_linux.cpp)):只有用 Chromium 显示界面时才有,做法见 [linux-chromium.md](linux-chromium.md) 的「面板窗口」。
- **标记**:主页面每个文档注入 `window.__ACECODE_PANEL_WINDOW_HOST__ = true`(钩子装上之后才注入,网页据此显示「拉出」按钮。macOS 上必须经 webview 库的 `init()` 注入,**不能**直接往主 WKWebView 的 userContentController 里 `addUserScript`:库每次 `bind()` 都 `removeAllUserScripts`,只补回它自己记着的脚本,直接加的标记在绑定 `aceDesktop_*` 时就被清掉,按钮永远不出现);面板页面注入 `window.__ACECODE_PANEL_WINDOW_NATIVE__ = true`,不注入 `__ACECODE_DESKTOP_SHELL__` 和任何 `aceDesktop_*`;内嵌浏览器可用时另外注入 `__ACECODE_PANEL_AGENT_BROWSER__ = true` 与 `__ACECODE_OS__`(见下一条)。
- **内嵌浏览器**(浏览器页签跟着面板走):面板页面不拿完整的桥接,只能调用 `aceDesktop_agentBrowser*` 这一组。消息格式、白名单与调用登记表在 [panel_window_bindings.cpp](../../src/apps/desktop/panel_window_bindings.cpp)(纯逻辑,单测 [panel_window_bindings_test.cpp](../../tests/desktop/panel_window_bindings_test.cpp)):Windows 走 `chrome.webview.postMessage`,回复用 `PostWebMessageAsString`;macOS 走带回复的 `messageHandlers.acecodePanelAgentBrowser`(macOS 11+,只认顶层文档);两边都只认面板自己的源。`WebHost::bind` / `bind_async` 注册的这一组函数同时登记进面板可调用的表,调用期间 `WebHost::binding_caller()` 返回发起调用的面板窗口,main.cpp 据此给布局填 `surface_window`、给隐藏填调用方。原生视图挂在哪个窗口由 [agent_browser_surface_window.cpp](../../src/apps/desktop/agent_browser_surface_window.cpp) 决定(单测 [agent_browser_surface_window_test.cpp](../../tests/desktop/agent_browser_surface_window_test.cpp)):最后一个送来「显示」布局的窗口拿到全部页面的视图,别的窗口送来的隐藏和不显示的布局不生效,布局修订号只在同一个窗口送来的布局之间比较;Windows 把整个 `ACECodeAgentBrowserWidget` 子窗口 `SetParent` 过去,macOS 把每页的 surface NSView 加进那个窗口的 contentView,换窗口前先全部隐藏,由新窗口的布局重新显示。面板窗口销毁前(任何关法)、它的网页内容进程退出要重载前,视图先收回主窗口(隐藏着)再销毁,Windows 另在 `WM_DESTROY` 兜底;主窗口最小化 / 关到托盘只在视图挂在主窗口时影响它们;Windows 面板窗口从最小化恢复时重新应用一次布局。内嵌浏览器的状态事件经 `WebHost::eval_all_pages` 同时发到所有面板窗口。接线在 [panel_agent_browser_bridge.cpp](../../src/apps/desktop/panel_agent_browser_bridge.cpp)。
- **没有系统标题栏**(页面自己画标题条,网页侧见 [panel-window.md](../web-chat/panel-window.md) 的「标题条」):请求地址的 query 带 `ace_panel_chrome=1` 时才把窗口建成没有系统标题栏的,并多注入 `window.__ACECODE_PANEL_WINDOW_CHROME__ = 'windows' | 'macos' | 'linux'`;不带(旧前端)就保留系统标题栏,否则窗口上一个按钮都没有。面板页面发来的窗口命令(`drag` / `minimize` / `toggle-maximize` / `state` / `resize:<方向>`)与两个平台各自的包装在 `panel_window_policy` 里解析,方向拼错一律不执行;状态用 `panel_window_state_script` 推给页面(`acecode:panel-window-state`)。
  - Windows([panel_window_chrome_win.cpp](../../src/apps/desktop/panel_window_chrome_win.cpp)):做法与主窗口相同。保留 `WS_OVERLAPPEDWINDOW`,在 `WM_NCCALCSIZE` 里把客户区扩到顶边,左 / 右 / 下三条看不见的缩放边留给系统;**非最大化时顶边的非客户区必须为 0**(否则系统把原生标题栏画回来),最大化时顶上让出一圈边框(窗口四周超出屏幕)。建窗口时序号还没挂上,第一次算外框走的是默认处理,挂上之后要补一次 `SWP_FRAMECHANGED`。网页控件盖住整个客户区,标题条的拖动、顶边和角上的缩放由页面发消息,原生投递到控件回调返回之后再 `ReleaseCapture` + `WM_NCLBUTTONDOWN`,进系统自己的移动 / 缩放循环(贴边分屏、拖到屏幕顶端最大化照常可用)。摆放窗口时外框只比内容区多出左 / 右 / 下三条缩放边。Win10 顶边那条 1px 边框线没有补画(主窗口是自己画的),面板窗口在 Win10 上顶边没有这条线。
  - macOS:窗口样式加 `NSWindowStyleMaskFullSizeContentView`,标题栏透明、不显示标题,保留系统的红绿灯(位置用系统默认的);拖动用合成的鼠标按下事件调 `performWindowDragWithEvent:`,双击标题条是缩放;进出全屏时把状态推给页面(全屏时红绿灯不在,页签栏左边不留位);窗口边缘的缩放由系统处理。
- **关窗**:点标题栏关闭按钮时先在面板页面派发 `acecode:panel-window-closing`,脚本回调后或最多 100 毫秒后无条件销毁;页面 `window.close()` 或发 `acecode:panel-window:close:v1` 直接销毁。窗口销毁后(任何原因)在主页面派发 `acecode:panel-window-closed`(`detail.id` 为面板 id),主页面据此立即把面板接回。主页面整页跳到别的源时关掉旧源的面板窗口;主窗口销毁、WebHost 析构时全部关掉且不再通知(必须早于 COM 套间退出)。关到托盘时面板窗口不动。
- **位置记忆**:`state.json::desktop_panel_window` 存上次关闭时的外框与是否最大化,所有面板窗口共用一份([panel_window_state.cpp](../../src/apps/desktop/panel_window_state.cpp),格式同 `desktop_window`)。网页给了 left / top 就按给定位置;否则记住的位置仍完整落在某块显示器上且 DPI 没变就原样恢复;再否则放在主窗口所在显示器上、相对主窗口错开一点。结果总会收进工作区。

## 关键文件

邀请桥接由 [invite_controller.cpp](../../src/apps/desktop/invite_controller.cpp) 管理：

- `aceDesktop_getInviteClipboardPreference()` 读取当前原生识别开关。
- `aceDesktop_applyInviteClipboardPreference(enabled)` 应用已由 daemon 保存的开关，不另写配置文件。
- `aceDesktop_markInviteSeen(link)` 抑制应用自己复制的邀请。
- `acecode:open-invite` 事件携带 `{link}`；页面未就绪时在内存中排队。
- `--open-invite` 与工作区/会话打开请求互斥，第二实例交接后退出。


| 路径 | 作用 |
|---|---|
| `src/base/workspace/workspace_registry.{hpp,cpp}` | 扫盘 / 读写 `workspace.json` / 默认命名 |
| `src/apps/desktop/daemon_pool.{hpp,cpp}` | 通用进程池;Desktop 当前只使用 `__shared_daemon__/default` slot |
| `src/apps/desktop/daemon_supervisor.{hpp,cpp}` | 单 daemon 子进程托管(spawn / probe / stop / Job Object)。提了 `IDaemonSupervisor` 虚基类便于单测 mock |
| `src/base/platform/native_ui/folder_picker_win.cpp` | `IFileOpenDialog` 包装 |
| `src/apps/desktop/pick_active.{hpp,cpp}` | 启动时挑哪个 workspace 当 active 的纯函数 |
| `src/apps/desktop/web_host.{hpp,cpp}` | webview/webview wrapper,暴露 `bind` / `eval` / `native_window` |
| `src/apps/desktop/main.cpp` | wWinMain 入口,串起所有 |
| `src/base/utils/cwd_hash.{hpp,cpp}` | desktop 与 SessionStorage 共享的 hash 算法(FNV-1a 64bit) |
| `src/host/session_host/session_registry.{hpp,cpp}` | workspace-aware session create/resume/list |
| `src/apps/web/server.{hpp,cpp}` | `/api/workspaces` 与 workspace-scoped session routes |
| `web/src/components/Sidebar.jsx` | workspace 分组渲染 + workspace-scoped session 选择 |
| `web/src/lib/api.js` | workspace-scoped list/create/resume helper |

## 后续 issue

参见 `tasks.md` 第 13 节:
- shared daemon 内的 per-workspace provider/model override
- shared daemon 旧 per-workspace run 目录诊断/清理
- 历史 hash 目录 backfill `workspace.json`
- 折叠状态持久化
- 跨 workspace 全局搜索
- 设置面板 workspace 管理
- POSIX folder picker
