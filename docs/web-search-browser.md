# 网页搜索与内置浏览器

网页搜索(`web_search`)有两处会用到桌面版的内置浏览器:360 被拦时读结果,以及 `fetch_pages` 读结果页正文。两处都优先用**后台页**,用户看不到;只有 360 的人机验证必须由用户完成时,才打开一页给用户看。

## 后台页

`AgentBrowserCdpClient::create_page(..., background = true)` 建的页(`src/adapters/tool/agent_browser/cdp_client.hpp`):

- 桌面版(`src/apps/desktop/agent_browser_host.cpp`)把状态里的 `background` 置真,不显示、不当会话的默认目标页;
- 前端 `agentBrowserPagesForSession`(`web/src/lib/agentBrowserPages.js`)跳过它,不开页签;
- 页面照常加载、能执行脚本,只是 `document.visibilityState` 一直是 `hidden`;
- 用完由调用方关掉。

Windows 桌面版和用 Chromium 显示界面的 Linux 桌面版认这个参数。macOS 桌面版会把它当普通页显示出来,所以 `kAgentBrowserBackgroundPages` 为假时调用方跳过「后台读」这一步(360 直接给用户看,`fetch_pages` 不用浏览器兜底)。

## 360 被拦时

实现在 `src/adapters/tool/web_search/so360_browser.cpp`。

1. 国内线路同时问 AnySearch、百度、搜狗、360 和必应(见 [web-search-domestic.md](web-search-domestic.md));其中 360 拿到访问异常 / 验证页或认不出的非结果页时，只在本次搜索错误上标记 `so360_challenge`。其他来源、并发请求和处于冷却期的来源不会触发本次验证。
2. 这次搜索各家合起来一条结果都没有、且 360 被拦过,工具才进浏览器;只在有人能回答时进(headless、goal 无人值守、提问策略为拒绝直接跳过)。
3. 先建后台页打开同一个 360 搜索地址。浏览器带着 Cookie,360 常常直接给结果:读到就关页返回,用户什么都看不到。
4. 后台页也停在验证页或认不出的页面(标题带验证字样立即算,其它页面连续 3 次不变才算),才另开一页普通页给用户,前端自动切到它,用户完成验证后读回结果并关页。
5. 给用户的页加载完后 10 秒一次都没被看到(会话没开着,或窗口最小化),就不再等,**页面留着**,用户回来时能看到;同时进入冷却。
6. 等满 3 分钟、页面被关、或上面的「没人看」之后,同一会话 10 分钟内不再给用户开页;这段时间内仍允许后台读。搜索源本身另有短暂的[请求冷却](web-search-domestic.md#状态与冷却)，跳过 360 请求的搜索不会触发浏览器。

内网反馈过「每次搜索都弹浏览器」,不要改回一被拦就开页给用户。也不要把浏览器的 Cookie 搬回 HTTP 请求:360 放行认的是 Cookie、UA 还是 IP 没有验证过。

## 已知链接用 web_fetch

启用 `web_search.enabled` 后，模型可以用 `web_fetch({"url":"https://example.com/"})` 直接读一个公开网页。它只发 HTTP 请求，不经过搜索引擎，不打开登录过的桌面浏览器，不携带站点凭据。需要脚本渲染或登录的页面可能读不到。每次只返回标题和最多 3000 个 Unicode 码点的正文，截断时另加省略号。正文按不可信外部内容处理。

两种读页入口都识别公开的 GitHub 仓库、Issue 和 PR 链接。它们使用 GitHub 的匿名 REST API，受匿名访问额度限制，每个链接最多发起两次查询，共用 10 秒。

- 仓库页返回项目元数据和 README 开头。
- Issue 和 PR 返回状态、作者和正文。有评论时只请求最后一页（每页 30 条），优先展示仓库所有者、组织成员和协作者的回复，同组按新到旧排序，最多 3 条。`Comments 2/32` 表示展示了总共 32 条中的 2 条。PR 不含行级评审和代码差异。
- 第二次查询失败时保留已读信息，标记 README 或评论不可用。

## fetch_pages

实现在 `src/adapters/tool/web_search/page_reader.cpp`。`fetch_pages` 默认为 0，只返回搜索结果。设为 1 到 5 时，工具还会读取前几条结果的正文。附加的正文用搜索结果序号标记，避免重复标题和链接。

两种入口共用 HTTP 读取逻辑。

- 每页 10 秒，每个响应体最多 3 MiB，每次跳转都检查目标 URL，拒绝带凭据的地址。
- 本机、内网字面地址(127/8、10/8、172.16/12、192.168/16、169.254/16、100.64/10、IPv6 回环与私有段)和不带点的主机名不读;直连时在建立连接前再次检查解析出的 IP。使用代理时由代理控制远端 DNS 和目标访问策略。
- 字符集先看 Content-Type,再看文档开头的 `<meta>`;没声明又不是 UTF-8 时按 GBK 转(只有 Windows 能转,其它平台交给浏览器);
- 只有 `fetch_pages` 会在 HTML 正文不足 200 字、HTTP 403 或 5xx、网络失败、字符集转不了时用后台页逐个读。遇到 429、404、非网页文件、已识别的验证或登录页、非公网地址时跳过浏览器。
- 浏览器里读完再看一次最终地址,跳到非公网地址的内容不用。

正文提取(HTTP 与浏览器共用整理步骤):

1. 先整体去掉注释(菜鸟教程的模板在注释里写了 `</head>`,会让找结束标签提前停下);
2. 丢掉脚本、样式、导航、页眉页脚、侧栏、表单、按钮,以及 `role` 为 navigation / banner / contentinfo / complementary / search / menu / menubar 的区块;
3. 优先取最长的 `<article>`,其次 `<main>`,正文不足 200 字就取整个页面;
4. 按文字密度只留正文最集中的一段:像句子的行(20 字以上,或 8 字以上且以句末标点结尾)按字数加分,短行每行扣 6 分,取总分最高的连续段并带上紧挨着的一行标题;这一段不到全文句子的六成时不裁;
5. 普通段落折叠空白、去重复行。`<pre>` 和多行 `<code>` 单独提取，保留缩进、空行和重复行。纯文本响应也保留原布局。
6. HTTP 和浏览器结果都检查验证页和登录页。命中时报告原因，不算读到正文。

不按 class / id 删区块:`has-sidebar` 这类外层容器会把整篇正文一起删掉,菜单和目录交给第 4 步的密度裁剪。

## 测试

单测在 `tests/tool/web_search/so360_browser_test.cpp`、`tests/tool/web_search/page_reader_test.cpp` 和 `tests/tool/web_search/github_reader_test.cpp`,浏览器与网络都用桩函数。在线测试默认跳过:

- `ACECODE_WEB_FETCH_LIVE=1` 读取公开网页、GitHub README 和 Issue 评论。
- `ACECODE_PAGE_READER_LIVE=1`:真搜一次 360 读前 5 页并打印正文开头;公网地址 302 到本机地址时不跟过去;
- `ACECODE_SO360_BROWSER_LIVE=1` 且 `USERPROFILE` 指向正在运行的桌面版的配置目录:后台页静默读、被拦时给用户开页;再设 `ACECODE_SO360_WATCHED_SESSION` 为桌面版里开着的会话 id,验证有人看时页面可见、后台页一直隐藏。

验证「有人看」时两个前提:会话要有消息记录(空会话内容加载失败,右侧浏览器不工作),桌面版窗口不能被其它窗口完全挡住或最小化(WebView 判定被遮挡后页面报 `hidden`)。
