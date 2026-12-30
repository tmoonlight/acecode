# Agent Browser（Windows / macOS / Linux Desktop）

ACECode Agent Browser 是一组由用户和 Agent 共享的可见浏览器页面。Windows
使用 WebView2；macOS 14+ 使用系统 WebKit 的 `WKWebView`。两个平台都为每个 Browser
页签创建独立页面，并让用户与 Agent 操作同一个可见页面。Agent 通过 Desktop 内部的
鉴权本地代理控制指定页面，不启动 Chrome/Chromium、不创建替代隐藏页，也不需要扩展、
外部调试端口、Safari Remote Inspector 或独立 host 进程。Linux 只有桌面壳用已安装的
Chromium 显示界面时才有，见「Linux」；用 WebKitGTK 时不启用。

```mermaid
flowchart LR
    UI["React 详情页签、地址栏"] -->|"布局和导航 bridge"| Host["Desktop AgentBrowserHost"]
    Host --> Widget["主窗口内容区中的原生页面宿主"]
    Widget --> View["page_id 对应的 WebView2 / WKWebView"]
    Tools["daemon 内置 browser_* 工具"] -->|"限权 manifest + 本地 IPC"| Proxy["Desktop 页面代理"]
    Proxy -->|"UI 线程 CDP / WKWebView API + 隔离脚本"| View
    View -->|"URL、标题、历史、加载状态"| Host
    Host -->|"acecode:agent-browser-state"| UI
```

## 用户体验

- 在任务详情页签栏右上角每点击一次地球图标，都会创建并聚焦一个新的
  `新标签页`。网页加载后，页签标题随该页的 `document.title` 更新；页面声明的
  favicon 也只显示在对应 `page_id` 页签上，无图标或图标加载失败时回退到 Browser
  地球图标。后台页面更新标题或图标不会抢占当前页签。每页有独立 URL、DOM、历史
  记录和加载状态。
- 新页内容区由 React 显示新标签页，不再向 WebView2 导航一张伪造的空白 HTML。
  版式照 Codex 桌面版的 New Tab（不做它最上方的「工具」区）：
  - **推荐**：常访问网站，一行最多 4 个（图标 + 标题，无标题显示主机名），点击在当前
    页打开；悬停出现 × 可移除，提示条里能「撤销」。数据来自 ACECode 自己记的访问：
    App 级记录器（`lib/agentBrowserTopSites.js`）在页面加载完成（`content_state=live`）
    时把访问报给 daemon，地址变化才计一次访问，刷新同一地址不计，标题 / 图标后到只做
    补充；前端加载前就已打开的页面先用 `aceDesktop_agentBrowserListPages` 打底，
    不会因刷新或切工作区重复计数。daemon 存在 `<data_dir>/agent_browser_top_sites.json`
    （Desktop 每次启动端口会变，localStorage 跨启动保不住），按「访问次数 × 最近访问
    时间分档权重」排序（Firefox frecency 的 4 / 14 / 31 / 90 天分档），接口只给本机直连。
  - **最近**：本会话改过的文件（与「会话变更」同一来源），每行「图标 + 文件名 + 类型 +
    时间」，最多显示 6 行，上下箭头整页滚动；点开后用文件预览替换这个空白页签。持久化的
    工具消息没有时间戳，历史改动显示所在回合用户消息的时间，实时改动显示工具事件时间。
  - 两块都为空时退回原来的 Browser welcome 提示。
  输入地址后，原生 controller 在加载期间保持隐藏，只有成功加载的真实网页才会覆盖到
  该内容区。
- 地址栏支持 `http://`、`https://`、`about:blank`；裸域名自动补
  `https://`；无 scheme 且包含空格的文本使用 Bing 搜索。
- 后退、前进、刷新和网页本身的导航只作用于当前页签绑定的 WebView2 页面。
- 地址栏右侧的“与智能体共享”按页控制 Agent 是否可以经 Desktop 代理访问该页。用户
  手工创建的新页默认不共享；`browser_open` 创建的新页默认共享。关闭共享后，Agent
  对该页的 claim、选择、关闭和 CDP 命令都会以 `page_not_shared_with_agent` 拒绝。
- 地址栏后的操作区可以把网页元素或当前页控制台日志添加到聊天（“引用元素”是
  独立按钮，控制台日志在最右侧「⋮」菜单里，同一菜单还有「保留 Cookie」与「清除浏览
  数据」，见「Cookie 存储」）。元素选择使用网页内
  高亮，单击选取元素，`Esc` 取消；Windows 还支持拖拽选取共同祖先，并返回 HTML path
  与计算样式。macOS 首版返回 URL、标题、元素名/属性、outer HTML、尺寸和可见文本，
  暂不做跨 closed shadow root 或拖拽共同祖先选择。控制台附件是点击当时的当前页快照。
  两者只进入 composer 上方与 Pin/批注相同的可移除引用区，不会自动发送消息，也不会
  混入 composer 底部的能力/文件控制行。
- 详情面板拉出成独立窗口时，浏览器页签和原生视图跟着去面板窗口，智能体新开的页
  也落在那边；批注的待发卡片和发送仍在主窗口的输入框那里，两边经面板窗口的通道转发；
  放回或关掉面板窗口后回到主窗口。原生视图挂在最后一个报了「显示」的窗口里，
  见 [docs/web-chat/panel-window.md](web-chat/panel-window.md) 的「浏览器页签跟着面板走」
  与 [docs/desktop-shell/multi-workspace.md](desktop-shell/multi-workspace.md) 的「面板窗口」。
- Windows 的“切换开发者工具”针对当前页调用 WebView2 Developer Tools。WebView2
  公开 API 只能打开或聚焦独立 DevTools 窗口，不能由宿主关闭已打开的窗口，因此关闭
  动作由该 DevTools 窗口自身完成。WKWebView 没有公开的宿主 Web Inspector API，macOS
  会返回明确的 unsupported 错误，不调用私有 selector。
- 网页内容区保留 WebView2 标准右键菜单（具体菜单项由 Runtime、页面元素和系统语言
  决定）；ACECode 主 UI 的自定义/屏蔽右键策略不会影响 Browser 页面。
- Browser 页签之间共享专用 Profile 的 Cookie/登录状态，行为与普通浏览器多个标签页
  一致；切换页签只显示对应 controller，关闭页签立即释放对应页面。
- macOS 页面保留系统 WKWebView 生成的平台和 WebKit UA 字段，并补齐当前系统 Safari
  的产品标识，避免网站因把 WKWebView 误判为不支持 HTTPS 的旧浏览器而进入降级循环。
- 切换到文件/变更页签、关闭浏览器页签、隐藏窗口或打开 ACECode 模态框时，
  native 页面会隐藏，避免覆盖主 WebView UI。
- Agent 正在调用浏览器工具时，网页内容区出现与 VS Code Browser View 相同
  色序和节奏的彩虹边框；系统开启“减少动态效果”时使用静态渐变。
- Agent 调用 `browser_click`、`browser_hover`、`browser_drag` 或 `browser_scroll` 时，
  网页会在实际 viewport 输入坐标显示带 `AI` 标识的临时鼠标指针。click 和 scroll
  显示落点反馈，hover 显示当前悬停点，drag 显示按下起点并移动到释放终点，随后自动
  淡出。`browser_evaluate` 仅在该次脚本实际派发合成鼠标、指针或滚轮事件时显示事件
  坐标；普通求值、DOM 聚焦和键盘激活不显示假鼠标。无坐标的 `.click()` 会回退到可见
  目标中心。“减少动态效果”下改为静态位置反馈。指针使用隔离样式且不接收输入，因此
  不会遮挡用户或网页的点击。macOS `native` 模式仍会移动真实系统指针，同时显示同坐标
  的 AI 标识；视觉指针失败不会阻断原有 Browser 动作或 JavaScript 求值。
- 断网、域名解析、证书、超时等导航失败，以及页面无响应、渲染进程退出和 OOM，
  统一显示使用 ACECode 主题 token 的极简状态页。状态页保留尝试的地址，提供“重试”，
  有历史时提供“返回上一页”；WebView2/Chromium 自带错误文档始终保持隐藏。

浏览器 Profile 与 ACECode 主 UI、Edge/Safari Profile 隔离并持久化：Windows 位于
`<acecode-dir>/agent_browser/webview2`；macOS 把固定 data-store UUID 保存在
`<acecode-dir>/agent_browser/macos_profile_id`，实际网页数据由系统 WebKit 对应的
identifier data store 管理。升级前已经存在 `agent-browser/` 目录的安装继续沿用连字符旧名
（见 [运行数据命名](runtime_file_naming.md)）。在 Browser 页签中完成的登录会在 Desktop 重启后保留。

## Agent 工具

Windows 和 macOS Desktop 默认注册以下结构化工具：

- 生命周期和导航：`browser_open`、`browser_navigate`、`browser_close`
- 页面理解：`browser_read_page`、`browser_wait`、`browser_evaluate`
- 输入与交互：`browser_click`、`browser_fill`、`browser_type`、
  `browser_press`、`browser_hover`、`browser_drag`、`browser_scroll`
- 视觉和弹窗：`browser_screenshot`、`browser_handle_dialog`

`browser_screenshot` 默认截取当前页面。制作独立图片时可传
`canvas_selector: "#theme-artwork"`，导出该可见 canvas 的原始像素 PNG，尺寸不受
CSS 缩放或 Browser 面板宽高影响，返回同样的图片附件与文件路径。该参数不能与
`full_page: true` 同用；选择器必须唯一命中已绘制的 canvas，尺寸每边最多 8192
像素、总计最多 32 兆像素、PNG 最多 16 MiB。无效、未就绪或不可见的画板会报错，
不会改用页面截图。

### Explicit full-page capture

`browser_screenshot(full_page: true)` uses the existing screenshot/attachment path.
At the authenticated native proxy boundary, send `Page.captureScreenshot` with
`{"fullPage":true}` (the existing `captureBeyondViewport:true` spelling is also
supported). Omitted/false flags retain the existing viewport behavior. Conflicting
flags, a crop/quality override, or a non-PNG full-page request are rejected rather
than silently downgraded. This adds no webpage messaging or conversation capability.

Windows uses CDP document CSS bounds and an explicit beyond-viewport clip, normalized
to one PNG pixel per CSS pixel without changing device emulation or viewport size.
macOS uses WebKit's full-document PDF capture boundary and rasterizes its single
complete page in memory, without resizing the view or scrolling/stitching viewport
snapshots. The original viewport snapshot path remains unchanged. WebKit PDF rendering
is not a promise to capture protected media or every accelerated/video surface.

Full-page success returns one base64 PNG, `fullPage:true`, `captureBeyondViewport:true`,
`width`, `height`, and an opaque `documentId`. Callers may supply that returned
`documentId` to reject a later capture of a replaced document; it is a capture-backend
token, not an annotation-runtime document identifier. The selected native page/view,
navigation, sharing permission, document identity and full bounds are checked across
capture. Changed documents/layouts fail instead of returning an image of another page.
The dimensions and PNG chunk integrity are checked before publishing success.

Limits are 32768 pixels per side, 32 Mi pixels total and 32 MiB encoded PNG (before
base64). Invalid bounds, resource exhaustion, missing/incomplete native output,
navigation/close, timeout or shutdown fail; no clipped/viewport substitute is returned.
Capture-operation errors carry `ok:false`, `recoverable:true`, `page_id`, and a
`capture_*` error (for example `capture_resource_limit`, `capture_document_changed`,
`capture_incomplete_image`, `capture_native_failed`, or `capture_timeout`). Existing
proxy authentication/page-resolution errors keep their existing response contract.
Keep the pending batch on failure and retry explicitly. Real Windows/macOS long-page
pixel acceptance remains a separate required check; automated contract tests alone
do not establish native rendering fidelity.

macOS 的交互工具（click/fill/type/press/hover/drag/scroll）额外暴露
`input_mode: "synthetic" | "native"`，由 Agent 按页面需要显式选择：

- `synthetic` 是默认值。它在命名 `WKContentWorld` 中定位 DOM，并通过 focus、value
  setter、`HTMLElement.click()` 与合成事件完成操作；不需要系统权限，但事件的
  `isTrusted` 为 `false`。普通表单、链接和多数 Web 应用优先使用这一模式。
- `native` 使用 `CGEvent` 向当前可见且激活的 ACECode 页面发送真实鼠标、键盘、文本和
  滚轮事件，适用于明确拒绝 untrusted event 的页面。它要求“系统设置 > 隐私与安全性 >
  辅助功能”授权，执行时会把 ACECode 窗口置前，也可能与用户同时移动鼠标产生干扰。
- Agent 应先尝试 `synthetic`，只有站点明确拒绝、拖拽/快捷键必须依赖 trusted event，
  或用户明确要求真实输入时才选 `native`。原生权限不足时返回稳定的
  `native_input_permission_required`，不会静默降级或偷偷请求别的浏览器。
- macOS 交互结果会回报实际的 `input_mode` 和 `input_trust`；Windows 继续使用 WebView2
  CDP 的既有参数与返回结构，不新增这两个 schema 参数。

典型流程是：

1. `browser_open` 总是创建新的 Browser 页签并打开可选 URL，结果返回稳定
   `page_id`。
2. `browser_read_page` 获取 URL、标题、正文、viewport、revision 和带角色/名称的
   `@eN` 元素引用。
3. 把 `@eN` 与同一次读取返回的 `revision` 一起传给点击、填写、输入、悬停或
   拖拽工具；页面变化后重新读取。缺少 revision 或引用过期会明确失败，不会猜测。
4. 需要视觉证据时调用 `browser_screenshot`；输出 PNG 同时作为会话附件返回。
5. 后续工具省略 `page_id` 时落到**本会话**的 Agent 默认目标页：`browser_open`
   创建的页或上一次显式选定的页；本会话从未开过页时新建一页，绝不会落到别的
   会话的页面或用户正在看的别的会话的页签。需要明确操作某页时传入
   `browser_open` 返回的 `page_id`；显式 `page_id` 可以指向任何共享给 Agent 的页，
   包括别的会话开的页，之后本会话的默认目标也随之钉到那一页。一次工具调用首次
   选定页面后保持锁定，用户在工具执行中切换页签不会改变该调用的目标。
6. `browser_close` 只关闭指定页（省略时关闭本会话的默认目标页）并同步移除对应
   详情页签，不会删除持久化 Profile，也不会影响其它 Browser 页面。

每个页面都归属于创建它的会话（见下面「页面归属」）。当前显示的会话有新页面
出现或 Agent 切换目标页时，Web UI 自动打开并激活对应页签；后台会话的页面只被
登记，用户切回那个会话时页签已经在那里。加载已有会话时不回放历史工具调用，
页签来自 Desktop 页面池的实时对账。

## 页面归属

页面属于哪个会话是 Desktop host 里的一等数据，不是前端从工具活动里推断出来的。
引入它之前，页签只在「当前渲染的会话 transcript 里恰好有一条正在执行的 browser_*
工具」那一瞬间被认领：用户在 `browser_open` 前的延迟里切走会话，事件无人接收，
页面成了孤儿，切回来时工具已结束、页签永远不出现（会话 20260915-120207-bdf9）。
同一个全局「活动页」还让后台会话的 `browser_open` 把用户正在看的页面挤成隐藏，
并让省略 `page_id` 的工具落到别的会话的页面上。

- **owner**：`{session_id, workspace_hash, root_session_id}`。`session_id` 是唯一的
  联结键，daemon 工具、Desktop host 与 Web UI 三方都用它对账；`workspace_hash` 只作
  跨工作区导航的附带信息（junction / no-workspace 会话下两侧形态未必一致，不参与
  匹配）；`root_session_id` 让子代理开的页面在父会话的页签里可见。daemon 从
  `ToolContext` 的会话身份推导 owner（`agent_browser_owner_from_context`），随每个
  代理请求发送；UI 点地球图标自建页时把当前会话作为 owner 传给
  `aceDesktop_agentBrowserCreatePage`。
- **显示页与 Agent 目标页是两个概念**（`AgentBrowserPageDirectory`）。显示页全局
  唯一，只由 Web UI 的 select 请求或关闭回退设置；带 owner 的 Agent 建页**不**改变
  它。Agent 默认目标按会话各存一份，`browser_open`、隐式 claim 与显式 select 会更新
  它；页面状态里的 `agent_target` 位（每会话至多一页为 true）就是它的镜像。
- **解析规则**：显式 `page_id` 原样使用；省略时，有 owner 的请求取本会话目标页 >
  当前显示页（仅当它也属于本会话，覆盖「用户手工开页并共享后让 AI 读这页」）>
  新建；没有 owner 的旧协议请求沿用「当前显示页 > 新建」。关闭显示页后优先切到
  同会话最近的一页。
- **Web UI**：`web/src/lib/agentBrowserPages.js` 是 App 级单写者登记表，挂载时安装
  `acecode:agent-browser-state` 监听并调 `aceDesktop_agentBrowserListPages` 全量对账，
  切会话时按会话再对账一次；ChatView 只从登记表派生浏览器页签
  （`syncBrowserTabsForSession`），本视图首次见到的页面自动打开并激活。页面刷新与
  切工作区后 native 页面池还在，对账即可找回页签；Desktop 重启后页面不存在，
  transcript 里的 `page_id` 只用于展示，不尝试复活。
- **新建任务页**：还没有会话时也能点地球图标。前端先预留一个会话 id
  （`reserveDraftBrowserSessionId`，形态同 daemon 生成的 id）存进草稿的 workbench，
  页面以它为 owner；发送首条消息时把它作为 `session_id` 交给建会话接口，daemon 沿用
  这个 id，页面因此直接归属新会话（Agent 能用、按会话 Cookie 档也落在新会话那份），
  `transferPreviewTabs(..., { browserPages: true })` 把页签随文件页签一起迁过去。
  预留 id 已被占用（`409 SESSION_ID_EXISTS`）时改由 daemon 生成 id，草稿里的浏览器页面
  随之关闭。Desktop 原生侧不需要任何「改归属」接口。
- **兼容**：协议版本升到 5，daemon 与 Desktop 版本不一致时 manifest 校验直接拒绝。
  状态事件不带 owner（旧 Desktop）时，前端退回按「当前会话有浏览器工具正在执行」
  本地认领，且不会抢走 native 已归属的页面。
- **已知限制**：非显示页面的 WebView2 处于隐藏状态，Chromium 会节流定时器；后台
  会话里的 `browser_screenshot` 是否总能出帧需要按站点实测。

## Cookie 存储

复刻 Claude 桌面版内置浏览器的「Keep cookies」（openspec
add-agent-browser-cookie-modes）。浏览器工具栏最右侧「⋮」菜单与「设置 > 工具 >
Agent 浏览器」都能切换三档，默认**共享**：

| 档位 | Windows（WebView2） | macOS（WKWebView） |
|---|---|---|
| 退出时清除 | 命名 InPrivate Profile `acecode-until-quit`，外加一个隐藏保活页 | 宿主持有的 `nonPersistentDataStore` |
| 共享（默认） | 默认 Profile（无选项建 controller，升级前的登录数据就在这里） | 固定 UUID 的 identifier store |
| 按会话 | 命名 Profile `s-<SHA-256(根会话 id) 前 24 位>` | 由根会话 id 派生 UUID 的 identifier store |

- 子代理用根会话（`owner.root_session_id`）那份；没有 owner 的页面一律用共享存储。
- 档位存在 `state.json` 的 `agent_browser` 段（`src/base/ipc/agent_browser_store_state.hpp`），
  只由 Desktop 写；daemon / TUI 只往里追加「待删除」「待复制」记录。
- **切档**：存储变了的已打开页面用原 page id、owner、共享标记在新存储里重建并导航回
  原地址（后退历史会丢）。切到退出时清除会立即清空共享存储（完成前挂着
  `shared_wipe_pending`，异常退出后下次启动补清），所有按会话存储打「待清空」标记：
  下次启动在建 environment 之前删目录，本次运行里若又被用到就先清空再用。共享与按会话
  互切不删任何数据。
- **清除浏览数据**：清当前页所用的那份存储（`ClearBrowsingDataAll` /
  `removeDataOfTypes`），完成后重新加载同一存储里的页面；同步 bridge 只返回「已开始」，
  结果经 `acecode:agent-browser-storage` 事件回报。
- **会话删除与分叉**：永久删除会话（归档不算）后 daemon / TUI 记待删除并经
  `drain_store_tasks` 提醒 Desktop；Desktop 关掉该根会话的页面，本次运行加载过的存储用
  `ICoreWebView2Profile8::Delete`（macOS `removeDataStoreForIdentifier:`），没加载过的
  直接删目录。分叉成功后记一条复制记录，子会话第一次打开浏览器时（按会话档）从父会话
  存储复制当时的全部 cookie，之后两边互不影响。Desktop 没开时这些都在下次启动处理。
- **实测的 WebView2 行为**（2026-10-21，`tests/desktop/helpers/agent_browser_cookie_smoke.cpp`）：
  命名 Profile 的目录是 `EBWebView/WV2Profile_<名字>`；InPrivate Profile 在最后一个页面
  关闭后就会丢数据，所以退出时清除档必须有保活页；没有过期时间的会话 cookie 在 Desktop
  重启后丢失（Claude 用的 Electron 同样 `persist_session_cookies = false`），网站登录时
  要勾「记住我」才能跨重启保持登录。
- 回归：`tests/desktop/agent_browser_cookie_jars_test.cpp`、
  `tests/ipc/agent_browser_store_state_test.cpp`、
  `tests/session_host/agent_browser_store_lifecycle_test.cpp`、
  `tests/session/session_fork_listener_test.cpp`、Windows 冒烟
  `agent_browser_cookie_smoke`（`SMOKE_COOKIE_MODES_OK`，需要能访问 example.com），前端
  `agentBrowserCookieMode.test.js`、`submenuPosition.test.js` 与
  `agentBrowserArchitecture.test.js` 的 cookie 一条。

## 运行时和安全边界

- Desktop 只创建本机 IPC；请求必须携带 manifest 中的随机令牌。Windows 使用随机命名
  管道，macOS 使用 `<acecode-dir>/run/agent-browser.sock`，socket 权限为 `0600`，并用
  `getpeereid` 拒绝非当前用户的 peer。两个平台都不开放远程调试 TCP 端口。
- 共享权限保存在每个 `page_id` 上，并在 Desktop 代理内执行，而不只是隐藏前端按钮。
  用户撤销共享后，已有 daemon client 也不能继续控制该页。
- Desktop 在独立 environment 与代理就绪后写
  `<acecode-dir>/run/agent-browser.json`。manifest 包含协议版本、Desktop pid、
  实例 id、专用 Profile 标识、本地 endpoint、随机令牌和就绪时间，并使用限权原子写入。
- daemon 校验协议、平台 endpoint、绝对 Profile 路径和 Desktop pid 存活状态。请求由
  Desktop 按 `page_id` 找到现有用户页面，再 dispatch 到 UI 线程；Windows 调用
  `CallDevToolsProtocolMethod`，macOS 映射到公开 WKWebView API 或命名 content world。
  一次工具调用首次选定页面后保持锁定，不会另建 target、误连其它浏览器或切页串页。
- 代理操作：`cdp`（默认）、`create_page`、`claim_page`、`select_page`、`close_page`，
  以及 `drain_store_tasks`。最后一个不带页面与参数，只是提醒 Desktop 处理 `state.json`
  里 daemon / TUI 记下的 cookie 存储待办（永久删除会话后删除它的按会话存储，见下文
  「Cookie 存储」）；成功回 `{"ok":true,"result":{}}`。旧版 Desktop 回复「operation is
  invalid」，daemon 只记 debug 日志，待办留到 Desktop 下次启动时处理。协议版本不变。
- Agent Browser 不注册 `aceDesktop_*` binding、host object 或 web-message
  handler。任意网页无法取得主 ACECode UI 的 daemon token、localStorage 或
  native bridge。
- 顶层地址允许 HTTP(S)、`about:blank`、`file:` URL，以及 POSIX、Windows 盘符和
  UNC 绝对路径。macOS 以 `/` 作为 WKWebView 本地读取根目录，Windows Agent Browser
  Profile 启用 file-origin 读取，因此本地页面可引用任意其它本地文件，不做工作区限制、
  白名单或确认。`javascript:`、`data:`、`edge:`、`devtools:` 及其它显式 scheme 仍会
  在 React 和 native 两层拒绝。
- `browser_evaluate` 能改变当前网页，因此仍应视为网页操作能力，而不是 ACECode
  本机代码执行能力。它没有主 UI 的特权上下文。
- 控制台按页保存最近 1000 条、每条最多 16 KiB，并在新的主文档导航时清空。Windows
  使用 WebView2 Runtime/Log 事件；macOS 使用只转发有界文本且不提供返回值或原生能力的
  console shim/message handler。页面加载错误不占用网页上方空间显示红色提示条。
- native 每页上报 `content_state`（`empty`、`loading`、`live`、
  `navigation_error`、`process_failed`）和稳定的 `failure_kind`。React 布局与 native
  controller 各自只在 `live` 时放行可见性，避免状态事件往返期间闪出内建错误页。
  GPU、utility、frame 等 WebView2 可自行恢复的辅助进程失败只进入控制台日志，不会
  替换仍可用的网页。
- native 在成功加载后以有界脚本读取文档 icon，只上报经过 HTTP(S)/data scheme 和大小
  校验的值。每次新导航清空旧 icon，generation 校验会丢弃上一文档迟到的异步结果。

## Linux

用已安装的 Chromium 显示界面时可用（[linux-chromium.md](desktop-shell/linux-chromium.md)），
界面与行为以 Windows 版为准。用 WebKitGTK 时没有入口，daemon 也不注册 `browser_*` 工具。

- **每一页是 Chromium 自己的一个窗口**，作为子窗口盖在界面之上，与界面在同一个浏览器进程、
  不同的身份目录（profile）里。菜单要露出来时在上面挖孔。控制全部走 DevTools 协议，与界面
  共用那条管道，不开端口。
- **加载状态靠协议事件推算**（`src/apps/desktop/agent_browser_page_load.cpp`，纯逻辑有单测）：
  没有 WebView2 那样的导航事件，而且不同版本的事件先后不同（失败的请求与错误页、load 与
  DOMContentLoaded）。网页有了内容（DOMContentLoaded）就显示，不等图片和脚本全部加载完，
  这一点比 Windows 早。
- 刚换文档的一小段时间里新版 Chromium 对页面命令报「Not attached to an active page」，所以
  新页等初始的空白页加载完才算就绪，查历史失败会重试。
- **标题**没有事件，由隔离世界里的脚本观察后经 `Runtime.addBinding` 回报，网页看不到它。
- **看不见的页面默认不画**，截图和点击会一直等不到画面（Chromium 111 / 127 实测）。智能体用着
  一页时让它照常画，最后一条命令 5 秒后停；从没显示过的页面按 1280×800 排版。
- **Cookie 存储 = 身份目录** `<用户数据目录>/acecode-browser-<shared|until-quit|s-哈希>-<序号>`
  （`src/apps/desktop/agent_browser_linux_profiles.cpp`）。「清空」是换一个序号更大的新目录再删旧的：协议的整体
  清除（`Storage.clearDataForOrigin` 的 `*`）新版已经不支持。删之前先改名，因为浏览器可能一边
  还在往里写；「退出时清除」的目录等浏览器进程退出后才删，启动时再补清一次。清空后用着它的
  页面会重新打开，后退历史会丢。
- 复制 Cookie（分叉会话）用 `Network.getAllCookies` / `Network.setCookies`。**不要**换成
  `Storage.getCookies` / `Storage.setCookies`：它们操作最近活动的那个身份，不是这一页的。
- 界面必须显式用 `Default` 身份启动，否则浏览器会沿用上次最后用过的那个，可能是网页的身份。
- 网页请求全屏时只铺满自己的区域（与 WebView2 相同）；界面自己请求全屏（幻灯片放映）时整个
  窗口全屏。
- 面板拉出成独立窗口时，页面的窗口直接挪到那边，网页不重新加载
  （[linux-chromium.md](desktop-shell/linux-chromium.md) 的「面板窗口」）。
- 开发者工具在单独的窗口里打开。协议命令 `Target.openDevTools` 较新，旧版由外壳向那一页的窗口
  发一个 F12。
- 代理是 `<acecode-dir>/run/agent-browser.sock`（`0600`，只接受当前用户的进程），服务端在
  `src/apps/desktop/agent_browser_proxy_socket.cpp`，daemon 端与 macOS 共用。
- daemon 注不注册工具看环境变量 `ACECODE_DESKTOP_AGENT_BROWSER`（桌面壳选定 Chromium 后设）或者
  有没有活着的 manifest：服务器、安卓和 WebKitGTK 上不给模型看用不了的工具。

与 Windows 不同的地方：

- `navigator.webdriver` 是 `true`（浏览器由管道控制时自己设的）。关掉它的启动参数会在界面顶部
  弹一条「不受支持的命令行标记」，所以没有用；个别会检查它的网站可能要求额外验证。
- 外部应用链接（`mailto:` 之外的）由 Chromium 自己弹确认框，不是静默交给系统。

## macOS 首版能力边界

- 只在 macOS 14+ 激活；更低系统版本或没有完整 Desktop bridge 时前端不会把它
  视为可用 backend。
- `browser_screenshot` 默认使用 `takeSnapshotWithConfiguration` 返回可见 viewport；
  显式整页请求使用上述 PDF 捕获/PNG 栅格化边界，失败时不降级为 viewport。
- 页面理解和 synthetic 输入依赖 DOM，可访问当前文档和同源 frame；跨源 iframe、浏览器
  原生弹层以及站点封闭的实现细节不保证可操作。遇到 trusted-event 检查可显式改用
  `native`，但 native 仍不能绕过网页权限、系统安全提示或不可见页面约束。
- JavaScript dialog 由 WKUIDelegate 接管并可用 `browser_handle_dialog` 响应；
  `target=_blank` 在发起页面内导航，不创建脱离 ACECode 管理的隐藏窗口。
- Web Content process 终止、导航失败和证书/网络错误会映射到稳定状态并隐藏 WKWebView；
  部分 WebKit 内部错误没有 WebView2/CDP 同等粒度，只能给出最接近的 `failure_kind`。

## 代码边界

- React 页签/工具栏：`web/src/components/AgentBrowserPanel.jsx`
- 浏览器聊天附件：`web/src/lib/agentBrowserChatContext.js`
- 页签生命周期：`web/src/lib/previewTabs.js`
- 活动态和 Desktop bridge：`web/src/lib/agentBrowser.js`
- 页面归属登记表（App 级 store）：`web/src/lib/agentBrowserPages.js`
- 页面归属与显示页 / 目标页簿记（两端 host 共用纯逻辑）：
  `src/apps/desktop/agent_browser_page_directory.{hpp,cpp}`
- welcome/加载/失败状态映射：`web/src/lib/agentBrowserSurface.js`
- 公共 native host API：`src/apps/desktop/agent_browser_host.hpp`
- 原生视图挂在哪个窗口（主窗口 / 面板窗口）：`src/apps/desktop/agent_browser_surface_window.{hpp,cpp}`；
  面板页面调用这组桥接：`src/apps/desktop/panel_window_bindings.{hpp,cpp}`、
  `src/apps/desktop/panel_agent_browser_bridge.{hpp,cpp}`、`web/src/lib/panelAgentBrowserBridge.js`
- Windows WebView2 host：`src/apps/desktop/agent_browser_host.cpp`
- macOS WKWebView host：`src/apps/desktop/agent_browser_host_mac.mm`
- Linux Chromium host：`src/apps/desktop/agent_browser_host_linux.{hpp,cpp}`（页面簿记）与同名的
  `_page.cpp`（视图、事件）、`_store.cpp`（Cookie 存储）、`_proxy.cpp`（智能体代理）；视图接口
  `src/apps/desktop/linux_chromium_view.hpp`
- Windows 与 Linux 共用的页面脚本（图标、选取元素）：`src/apps/desktop/agent_browser_page_scripts.cpp`
- runtime manifest 与 URL policy：`src/base/ipc/agent_browser_runtime.{hpp,cpp}`
- 鉴权代理 client：`src/adapters/tool/agent_browser/cdp_client.{hpp,cpp}`
- 工具 schema/动作：`src/adapters/tool/agent_browser/browser_tools.{hpp,cpp}`

## 构建与验证

Windows 和 macOS 原生 smoke 都使用隔离的临时用户目录，不会覆盖正在运行的 Desktop
manifest 或 Agent Browser Profile。Windows：

```powershell
cmake --build build --config Release --target agent_browser_host_smoke
.\build\tests\Release\agent_browser_host_smoke.exe
```

成功输出包含 `SMOKE_OK`、两个不同 page id/URL/网页标题、favicon 同步、控制台采集、元素选择、
关闭一页后的剩余页数、截图尺寸、`native_widget_top: true`，以及
`acecode_bindings: 0`；随后一行 `SMOKE_OWNERSHIP_OK` 验证带 owner 的建页不抢显示页、
省略 `page_id` 只落到本会话的页、按会话列页只返回该会话的页面。

macOS 14+：

```bash
cmake -S . -B build/macos-agent-browser \
  -G Ninja -DACECODE_BUILD_DESKTOP=ON -DBUILD_TESTING=ON \
  -DCMAKE_TOOLCHAIN_FILE=<vcpkg-root>/scripts/buildsystems/vcpkg.cmake
cmake --build build/macos-agent-browser \
  --target acecode-desktop agent_browser_host_mac_smoke
build/macos-agent-browser/tests/agent_browser_host_mac_smoke.app/Contents/MacOS/agent_browser_host_mac_smoke
```

成功输出包含 `SMOKE_OK`、稳定 page id、`pages=2`、`synthetic=true` 和
`screenshot=true`；该测试创建两个真实 WKWebView，验证独立生命周期/单页关闭，并通过
鉴权 Unix socket 对指定页完成 JS 执行、synthetic 文本输入与 PNG 截图。native
`CGEvent` 需要当前用户授予辅助功能权限，因此不在无人值守 smoke 中自动触发，需在签名
Desktop app 内手工验证。

```powershell
pnpm --dir web test
pnpm --dir web build
cmake -S . -B build -DACECODE_BUILD_DESKTOP=ON -DBUILD_TESTING=ON `
  -DCMAKE_TOOLCHAIN_FILE=<vcpkg-root>/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Release --target acecode acecode-desktop acecode_unit_tests
ctest --test-dir build -C Release --output-on-failure
```

手工验收至少覆盖：连续点击产生多个默认名为“新标签页”的独立 Browser 页签、逐页
网页标题/favicon 同步及缺失图标回退、地址栏/历史/刷新、网页标准右键菜单、
切换与单页/其它/右侧/全部关闭、窗口和详情栏 resize、DPI 切换、模态框遮挡、
登录态重启保留、Agent 自动激活且只有实际目标页显示彩虹状态、
逐页共享开关和撤销后的代理拒绝、元素/控制台引用卡片与 Pin/批注同区、Developer Tools、
`browser_read_page` 后真实点击/输入、截图附件，以及网页中
`typeof window.aceDesktop_agentBrowserGetState === "undefined"`。还要验证新标签页不显示
原生空白 WebView、导航失败不闪出 WebView2 错误文档、重试可恢复，以及模拟 OOM/
renderer failure 时显示对应 ACECode 状态并隐藏 controller。

## 网页描述批注（#194）

> 本节按各阶段的票据顺序记录实现,前面的段落描述的是当时的范围。当前行为以这几条为准:
>
> - 批注保存后进入输入框上方的待发卡片,可以编辑、删除(删除立即生效,5 秒内可撤销),
>   随下一条普通消息一起发送,走 `contexts` 里的 `page_annotations`
>   (字段见 [daemon-api.md](daemon-api.md) 的 Page annotation context)。
> - 服务端净化后把批注展开进给模型的正文:每条的 Description 是用户写的描述;
>   被批注元素的原文逐行带 `> ` 引用前缀,标题、地址、元素名、样式值里的换行折成空格。
>   网页因此伪造不出「另一条批注」。
> - 自动模式的裁决记录只取用户打的字和批注描述,不取网页原文。
> - 批注不拦截、不取消任何导航,也不弹离开确认;文档换了以后旧记录只是降级。
> - 保存后截的是视口图(缩略图 + 整屏图);一页的待发记录清空后整屏图随之释放。
> - 批注的全部界面(工具条、卡片、气泡、下拉、确认框)都画在**被批注的网页里**,见下一节
>   「批注界面画在网页里」。后文「宿主浮窗 / 可信浮窗 / PageAnnotationPopup」说的是旧做法。

### 批注界面画在网页里

以前工具条和卡片画在 ACECode 主界面上,再在原生浏览器窗口上挖洞露出来。窗口区域只有
「有 / 没有」两种状态,孔边是硬边,阴影和圆角外侧会露出一圈主界面的底色,看上去是网页上
多了个方框。批注的界面从不伸出网页区域,所以现在直接画成网页里的 div:

- 工具条、卡片等挂在批注层自己的 closed shadow root 里,由宿主在隔离世界中执行,
  网页脚本拿不到这些元素,网页的样式也进不来。代码在 `src/apps/desktop/`:
  `page_annotation_chrome_runtime.hpp`(工具条、确认框、事件)、
  `page_annotation_marks_runtime.hpp`(外框、信息卡、编号气泡和高亮)、
  `page_annotation_card_runtime.hpp`(卡片)、`page_annotation_chrome_styles.hpp`(样式)。
  `page_annotation_runtime.hpp` 只管选中了什么、存了什么,该画的东西由它的 `view()` 给出,自己不碰样子。
- **样子与主界面(文件、网页、幻灯片、Word、Excel 预览)的批注是同一份,不在这里另写**
  (2026-12-28 用户要求;以前各写各的,编号压着正文、图标是手画的细线、深色主题下信息卡还是白的):
  - 气泡的轮廓和落点是 [annotationBubble.js](../web/src/lib/annotationBubble.js),批注框、气泡、高亮是
    [annotations.css](../web/src/styles/annotations.css),浮动条和按钮是
    [slide-controls.css](../web/src/styles/slide-controls.css)。这三个文件编译时嵌进桌面壳
    (`cmake/acecode_layer_libraries.cmake` → [page_annotation_shared.cpp](../src/apps/desktop/page_annotation_shared.cpp)),
    改了它们要重新编译桌面壳。它们只能用 `--ace-*` 变量,新用到的变量要加进
    `pageAnnotationChrome.js::THEME_TOKENS`,否则网页里没有颜色。
  - 图标从主界面的图标表取(`pageAnnotationChrome.js::ICONS`),随 `chrome.icons` 送进去。**不要**在页内代码里画 SVG 图标。
  - 编号气泡**不接鼠标**(下面的网页照常能点),悬停说明是自己按坐标判断的;说明的文字随 `chrome.notes` 送进去。
  - 正在「调整」样式、或存下的批注改过样式时,高亮只留细框,不铺底色,否则看到的颜色不对。
- 文案、主题颜色、图标、字体、缩放由主界面随 `start` / `set_chrome` 的 `chrome` 字段送进去
  (`web/src/lib/pageAnnotationChrome.js`),只送变化的部分;换了文档整份重送。
  页内代码不写中文。只有命令带 `chrome` 时才附上这部分源码,轮询用的 `read` 不带。
- 页内界面没有通往主界面的消息通道。选区、撤销、隐藏标记、退出等在页内直接完成;
  保存、发送、全部丢弃要经过原生侧,页内把请求放进快照的 `intent`
  (`{seq, client, type, description?, send?}`),主界面下一次 `read` 时取走执行,再用
  `set_chrome` 的 `result` 告诉页内成败。`client` 是主界面这次挂载的编号,重载后的主界面
  不会重复执行旧请求;15 秒没有回音时页内自己恢复可操作。
- 批注界面里的键盘、鼠标事件在到达网页的监听之前就被截下。网页若在 window 的捕获阶段
  更早装了监听,仍能看到在描述框里的按键。
- 网页能用 `document.execCommand` 往当前光标处写字,closed shadow root 挡不住;描述会被当成
  用户的原话(也进自动模式的裁决记录),所以输入框只认先有可信 `beforeinput` 的改动,其它当场还原。
  页内新加输入框不用另写,在批注层里就受保护;**不要**去掉这一层。Windows(Chromium)已实测,
  macOS 的 WebKit 没有验证。脚本合成的点击、按键一律不认。
- 保存后要截一张不带界面的视口图,工具条等截图完成(或 2.5 秒)才重新出现。批注模式开着时
  Agent 自己截的图会带上工具条。
- 只有会伸出网页区域的主界面浮层(地址栏下拉、更多菜单、右键菜单、Toast 等)继续挖洞。
  **新加的、不会伸出网页区域的浮层照批注的做法画进网页,不要再挖洞。**

改这一块后跑 `pnpm --dir web test:annotations:browser`(真浏览器,不在 `pnpm test` 里)、
`tests/desktop/page_annotation_{lifecycle,text}_smoke.mjs <Chromium 路径>` 和
`PageAnnotationSessionTest.*`。

### 最初的单条批注（#194）

已加载网页的地址栏提供仅图标的批注入口。开启后点击一个元素，再点选框旁的 Annotate
按钮，在覆盖原生浏览器的宿主浮窗中填写描述并保存。关闭浮窗取消当前草稿；退出模式
隐藏选框和控制按钮，但保留已保存的编号图钉。底部显示待发送数量。保存记录不可编辑或
删除，编号持续递增；没有会话也可保存。此步骤只在当前 Desktop 运行期保留数据，
不会发送消息、写 HTML/CSS 文件或持久化记录。源码元素引用仍使用原有“引用元素”
入口，两种模式不共用事件或草稿。

### 实现与扩展接口

- `src/apps/desktop/page_annotation_bridge.{hpp,cpp}` 注册唯一的可信入口
  `aceDesktop_agentBrowserAnnotationCommand({page_id, command})`。安装返回的生命周期
  token 在 browser 析构前撤销。网页没有该 bridge。
- `AgentBrowserHost::annotation_command` 只接受 `start/read/exit/cancel/save`，由
  `PageAnnotationSession::prepare/complete/fail` 串行处理。命令必须带 `document_id`，
  首次 start 可传空字符串；save 还必须带当前 `target_id` 与有界 `description`。
  未知动作/字段、旧文档、旧回调和不匹配的目标被拒绝。
- `src/apps/desktop/page_annotation_runtime.hpp` 由宿主执行，Windows 使用主框架的
  CDP isolated world，macOS 使用 `WKContentWorld`。运行时保存精确 DOM 引用及
  document 身份，返回选框/卡片状态、目标摘要、视口和页内界面的请求（`intent`）。
- `PageAnnotationSession::snapshot()` 返回 `document_id/active/popup/target/viewport/records/
  pending_count/revision`；记录包含稳定 `id/number/page_id/document_id`、`description`、
  `targets`、`differences`、`region`、`status`、`valid`。描述批注的真实属性差异为
  空数组、region 为 null、status 为 pending。返回值是快照，不授予修改已保存记录的能力。
  文档替换使旧记录失效，不按 locator 重新匹配。
- `web/src/lib/pageAnnotations.js` 的 `createPageAnnotationController` 串行调用可信
  bridge，绑定入队时的文档/目标身份，丢弃旧 revision 和卸载后的结果。选择状态通过宿主
  发起的 read 读取，不接受网页主动发来的特权请求。

下面这几段讲的是主界面浮层（菜单、下拉）在原生浏览器窗口上挖的孔，批注界面已不走这条路。
被 Browser 边界裁掉的那一侧角落必须保持直角（`occlusion_rects[].square_corners`）：给裁切
边补圆角会在浮窗与网页交界处画出一段四分之一圆的接缝。

遮挡孔按浮窗自己的像素网格对齐：`CreateRoundRectRgn` 这类 native region 只能到整设备
像素，用 `Math.round` 取整会把浮窗边缘那一条（正好带 1px 外框线）整条丢掉，表现为右下
两边没有框线。所以孔的近边（左/上）取包住浮窗的像素，远边（右/下）再多留 1 个设备像素
（`HOLE_FAR_EDGE_GUARD`）。孔不再向外扩宽：多出来的每一像素都会把 WebUI 的底色漏在浮窗
外面，网页不是白底时就是一圈发白的锯齿。只有 `role="menu" | "listbox" | "tooltip"` 这类
隐式浮窗还保留 1px（`NATIVE_SURFACE_IMPLICIT_OVERLAY_BLEED`）给自己的投影。
需要显式控制的浮窗可写 `data-ace-native-overlay-bleed`，`"0"`
表示完全对齐 border box。

代价要说清楚：window region 是 1 bit 的，浮窗圆角在网页上永远是一条 1 设备像素的硬边，
做不到 CSS 那样的抗锯齿，这也是批注界面改画进网页的原因。

后续样式、文本、多目标/区域功能分别扩展上述运行时、原生草稿模型及可信浮窗，不要改走
`selected_element`（它仍会创建聊天上下文）。截图、批量发送及完整导航确认由其他票负责；
#194 未改动 `capture_screenshot`。

### #194 验证范围

自动化覆盖实际嵌入的 JavaScript 运行时选择/打开/取消/保存/退出、synthetic 输入拒绝、
DOM 原样保留、精确目标失效、文档重新绑定、宿主命令序列、迟到结果、不可变记录和编号，
以及原有源码选择回归。验证命令为 `node web/src/lib/pageAnnotations.test.js`、
`pnpm --dir web test`、`pnpm --dir web build` 和原生
`PageAnnotationSessionTest.*`。Windows 还单独编译了 host、main 和 annotation bridge
翻译单元；这不等于完整 Desktop 链接或运行验收。

2026-11-18 在 #194 独立工作树的结果：运行时/控制器定向测试通过，原生模型 6/6
通过，完整 `pnpm test`、`pnpm build`（含 regex compatibility 检查）通过，三个
Windows 翻译单元编译通过，`openspec validate add-html-page-annotations --strict`
和 `git diff --check` 通过。Web build 仍有大 chunk 提示；未因此更改无关打包策略。

**尚未执行：** Windows 真正 Desktop 中的浮窗重叠、点击穿透/焦点、缩放/DPR、切页和
进程故障交互；macOS 编译及同类真实交互；完整原生 CMake/ctest。两个平台的完整工作流
验收仍待 #201，不能用 Node 的模拟 DOM 或单文件编译代替。

### #195 样式扩展与验证范围

样式入口仍为可信浮窗，不复用源码选择。`page_annotation_style_runtime.hpp` 的
`kPageAnnotationStyleRuntime` 通过运行时第三参数注入，第二参数留给文本 helper。
接口为 `select/preview/describe/differences/save/cancel/setOriginal/dispose`；
`preview(target,id,styles,ratioLock?)` 接受 CSS 属性和值，`save()` 返回真实差异数组。
每个目标分别保留已保存声明、当前草稿、计算值基线和默认关闭的当前比例锁。
多目标接入时应保留各目标草稿，不沿用单目标选择入口的全局 cancel。

可信命令新增 `preview_style {target_id,styles,ratio_lock?}`、`original {enabled}`。
快照新增 `original/differences`，目标的 `style_preview` 包含
`values/styles/ratio_locked/ratio/errors`。控制器在入队时绑定目标和文档，浮窗保存前
刷新尚未失焦的编辑；失败保留输入以便重试。样式差异使用展开后的 CSS 属性与实际
计算值，原始输入的等价写法不形成差异。边框原为 none 时，宽度编辑派生 solid，
该真实变化也进入差异。没有 HTML/CSS 磁盘写入或页面可访问的会话 bridge。

样式层采用各 Document/ShadowRoot 的独立 constructed stylesheet，不改原行内声明；
取消仅撤当前草稿，模式退出保留已保存层。原始页面比较临时停用两层，保留图钉；
恢复时草稿与已保存预览重现。原页面长过渡在取消/比较时即时结算后恢复原声明。

**已批准的层叠行为：** 按 Codex 处理。预览写在未分层的作者样式表里，声明带
`!important`，不改原内联样式。内联 `!important` 或更具体的分层作者 `!important`
胜出时，不报错、不记录未生效差异、不上用户层扩展；`style_preview.errors` 保持空数组。
任务 2.1 仍未完成：这不是任意页面的完整层叠覆盖，Windows / macOS 桌面人工验收也未完成。

**批注卡片与工具栏：** 外观沿用主界面的批注框和浮动条（见上文「批注界面画在网页里」）。
开启批注后，悬停页面元素会显示虚线外框和包含标签、渲染尺寸、颜色、字体的信息卡；单击元素会立即打开批注卡片。
卡片宽 360px，展开「调整」后宽度不变。左下 `调整` 使用 `aria-expanded`，没有 `aria-pressed`。
描述框和底部操作区固定，属性编辑区最多滚动 240px；卡片内不再重复目标元素标签。
属性标签按文字内容左对齐，数值与单位分开，字体和字重提供下拉选择，已修改值提供恢复
按钮，任何有效修改都会实时预览。不透明度使用 `0..100%` 输入并夹取越界值。宽高及
上下/左右内、外边距的锁定按钮显示在上下两条 T 形连线之间；按钮有默认、悬停和锁定
状态，同组锁定会同步各自的成对值。折叠的内边距、外边距保留四个可编辑值。
属性值列 176px 宽（网页很窄时占六成），两个间隙值的 `px` 在未编辑与编辑后都留在输入框内；四联
内、外边距的每个输入框至少保留 45px，可用宽度不足时自动换行。比例锁使用居中的
链形图标，锁定时是主题色。颜色显示成十六进制，透明显示为带斜线的色块。

工具栏是跟随主题的浮动条：可拖动握把、`正在批注 · {count}`、隐藏标记、按住
查看原页面、丢弃全部、主题色 `发送`、退出。发送失败的原因和「请先选择对话」只显示一个。丢弃前询问
`丢弃所有待处理标注?`，正文为 `页面上的所有编辑都将被移除` 和
`放弃后所有标记和修改都被清空`，操作为 `取消` / `放弃。`。卡片或选区模式打开时
工具栏隐藏，退出批注后也不保留孤立发送按钮。点击卡片外会取消当前草稿但保留批注模式。
提交按钮的气泡说明是 `Enter 添加 · Ctrl+Enter 发送`。

发送时正文只保留用户输入，批注通过 `contexts[].type = "page_annotations"` 随消息
提交，并附每页截图。daemon 净化并展开为带来源标记的正文后送给模型；会话里保存
`page_annotations_context` 部件，只显示卡片，顶部是整页图裁切，下面是页面标题和
有内容的描述；多条才显示编号。
地址栏按钮与旁边的按钮同一样式，图标是「添加批注」那枚，开启后不追加“批注”文字，避免工具栏宽度变化。

新增验证：`pnpm --dir web test:annotations:browser` 启动独立临时 headless Chromium
profile，覆盖全部属性、简写展开、真实差异、比例锁、同目标保存/取消、原始比较、
过渡、克隆清理、ShadowRoot、trusted 鼠标输入与实际隔离运行时。可通过
`ACECODE_TEST_BROWSER` 指定 Chromium 可执行文件。页内卡片与工具条的
行为由同一命令里的 `pageAnnotationChrome.browser.test.js` 覆盖，原生模型测试为
`PageAnnotationSessionTest.*`。新增测试不使用共享原生 build 输出目录。

2026-11-19 在 #195 独立工作树：原生模型 10/10、运行时/控制器、浮窗 JSX 4 项、
真实 Chromium 样式/隔离运行时测试通过；完整 `pnpm --dir web test` 最终通过。
较早完整测试曾出现测试结束后的异步断言失败，未修改无关基线测试；带诊断监听的
完整重跑及最终 pnpm 重跑均通过。`pnpm --dir web build`（含 regex compatibility）、
`openspec validate add-html-page-annotations --strict` 与 `git diff --check` 通过。
构建仍有既有大 chunk 提示。原生测试直接编译到系统临时目录，只读借用已安装依赖，
未触及集成工作树、原始工作树或共享原生 build 的输出。

未执行真实 Windows/macOS Desktop 浮窗、焦点、遮挡和全部属性交互验收，未执行
macOS 编译、完整原生链接或 CTest；这些检查不能由 headless CSS 测试代替。

2026-11-19 交互对齐收尾：重新生成 i18n source catalog 后，完整
`pnpm --dir web test`、`pnpm --dir web build`（含 regex compatibility）、
`openspec validate add-html-page-annotations --strict` 与 `git diff --check`
通过。真实 Chrome headless 生命周期 smoke 报告
`PASS: exact DOM/shadow identity, queued removal, multi-target previews, regions
and root replacement`；重新链接独立 native driver 后，dedicated annotation
integration 全部通过，覆盖 trusted 输入、目标/区域保存、HTTP 序列化、队列回执、
租约释放、拒绝后重试和最终 DOM 差异。Windows 开发桌面人工检查确认 hover
外框与信息卡、单击开卡、卡片外取消、固定头尾、230px 滚动属性区、折叠四值、
展开锁定控件、工具栏隐藏和圆角卡片。完整 Windows 工作流与 macOS
原生/人工验收仍未完成。

2026-11-20 样式编辑现场复核：开发桌面中的两个间隙值在 `0px` 与编辑后出现恢复按钮的
两种状态下均完整显示单位；宽高比例锁在解锁与锁定状态的图标均居中可辨。浮窗 JSX
回归测试同时约束恢复区的默认/编辑态布局。

## 常见故障

- “Open ACECode Desktop”：工具运行在 daemon，但没有兼容的 Windows Desktop、
  macOS 14+ Desktop 或用 Chromium 显示界面的 Linux Desktop。
- “Agent Browser proxy is still starting”：native 页面环境或 Desktop 本地 endpoint
  正在初始化；工具会在有界时间内轮询，持续失败时检查 `[agent-browser]` 日志以及
  `<acecode-dir>/run/agent-browser.json`。macOS 还应确认 socket 路径没有超过系统 Unix
  socket 路径上限。
- `native_input_permission_required`：在 macOS 系统设置中授权 ACECode 的辅助功能权限，
  回到当前可见 Browser 页重试；若站点不要求 trusted event，也可改用 `synthetic`。
- `native_input_requires_visible_active_page`：先选中目标 Browser 页并确保窗口未最小化、
  未被 ACECode 模态层隐藏，再重试 native 输入。
- 页面引用过期：重新运行 `browser_read_page`，使用新 revision 和 `@eN`。
- 网页被 ACECode 弹窗盖住：native view 会主动隐藏；关闭弹窗后布局观察器会恢复。
- 地址栏和 Agent 截图正常但内容区纯白：检查窗口树中
  `ACECodeAgentBrowserWidget` 是否位于 `webview_widget` 上方；正常构建会在每次可见
  布局同步时重新钉住该 z-order。
