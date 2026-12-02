# 网页搜索与内置浏览器

网页搜索(`web_search`)有两处会用到桌面版的内置浏览器:360 被拦时读结果,以及 `fetch_pages` 读结果页正文。两处都优先用**后台页**,用户看不到;只有 360 的人机验证必须由用户完成时,才打开一页给用户看。

## 后台页

`AgentBrowserCdpClient::create_page(..., background = true)` 建的页(`src/adapters/tool/agent_browser/cdp_client.hpp`):

- 桌面版(`src/apps/desktop/agent_browser_host.cpp`)把状态里的 `background` 置真,不显示、不当会话的默认目标页;
- 前端 `agentBrowserPagesForSession`(`web/src/lib/agentBrowserPages.js`)跳过它,不开页签;
- 页面照常加载、能执行脚本,只是 `document.visibilityState` 一直是 `hidden`;
- 用完由调用方关掉。

只有 Windows 桌面版认这个参数。macOS 桌面版会把它当普通页显示出来,所以 `kAgentBrowserBackgroundPages` 为假时调用方跳过「后台读」这一步(360 直接给用户看,`fetch_pages` 不用浏览器兜底)。

## 360 被拦时

实现在 `src/adapters/tool/web_search/so360_browser.cpp`。

1. 国内线路同时问 AnySearch、百度、搜狗、360 和必应(见 [web-search-domestic.md](web-search-domestic.md));其中 360 拿到访问异常 / 验证页或认不出的非结果页时计一次被拦(`so360_challenge_count`),别家被拦不计。
2. 这次搜索各家合起来一条结果都没有、且 360 被拦过,工具才进浏览器;只在有人能回答时进(headless、goal 无人值守、提问策略为拒绝直接跳过)。
3. 先建后台页打开同一个 360 搜索地址。浏览器带着 Cookie,360 常常直接给结果:读到就关页返回,用户什么都看不到。
4. 后台页也停在验证页或认不出的页面(标题带验证字样立即算,其它页面连续 3 次不变才算),才另开一页普通页给用户,前端自动切到它,用户完成验证后读回结果并关页。
5. 给用户的页加载完后 10 秒一次都没被看到(会话没开着,或窗口最小化),就不再等,**页面留着**,用户回来时能看到;同时进入冷却。
6. 等满 3 分钟、页面被关、或上面的「没人看」之后,同一会话 10 分钟内不再给用户开页;冷却期间后台页照样静默读,用户事后完成验证后搜索就恢复。

内网反馈过「每次搜索都弹浏览器」,不要改回一被拦就开页给用户。也不要把浏览器的 Cookie 搬回 HTTP 请求:360 放行认的是 Cookie、UA 还是 IP 没有验证过。

## fetch_pages

实现在 `src/adapters/tool/web_search/page_reader.cpp`。模型传 `fetch_pages`(0..5)时,工具搜完把前几条结果页的正文附在结果后面,省得模型再开浏览器一页页点。

读取:

- HTTP 并发读,每页 10 秒,经代理;不让 curl 自动跟随跳转,每一跳先确认还是公网地址再发请求;
- 本机、内网字面地址(127/8、10/8、172.16/12、192.168/16、169.254/16、100.64/10、IPv6 回环与私有段)和不带点的主机名不读;解析到内网的域名不在这层拦;
- 字符集先看 Content-Type,再看文档开头的 `<meta>`;没声明又不是 UTF-8 时按 GBK 转(只有 Windows 能转,其它平台交给浏览器);
- 正文不足 200 字、被拦(403 / 429 / 5xx)、网络失败、字符集转不了的,再用后台页逐个读;404 之类、不是网页的(PDF、压缩包,浏览器会当下载)、非公网地址不交给浏览器;
- 浏览器里读完再看一次最终地址,跳到非公网地址的内容不用。

正文提取(HTTP 与浏览器共用整理步骤):

1. 先整体去掉注释(菜鸟教程的模板在注释里写了 `</head>`,会让找结束标签提前停下);
2. 丢掉脚本、样式、导航、页眉页脚、侧栏、表单、按钮,以及 `role` 为 navigation / banner / contentinfo / complementary / search / menu / menubar 的区块;
3. 优先取最长的 `<article>`,其次 `<main>`,正文不足 200 字就取整个页面;
4. 按文字密度只留正文最集中的一段:像句子的行(20 字以上,或 8 字以上且以句末标点结尾)按字数加分,短行每行扣 6 分,取总分最高的连续段并带上紧挨着的一行标题;这一段不到全文句子的六成时不裁;
5. 折叠空白、去重复行,每页最多 3000 字。

不按 class / id 删区块:`has-sidebar` 这类外层容器会把整篇正文一起删掉,菜单和目录交给第 4 步的密度裁剪。

## 测试

单测在 `tests/tool/web_search/so360_browser_test.cpp` 与 `tests/tool/web_search/page_reader_test.cpp`,浏览器与网络都用桩函数。在线测试默认跳过:

- `ACECODE_PAGE_READER_LIVE=1`:真搜一次 360 读前 5 页并打印正文开头;公网地址 302 到本机地址时不跟过去;
- `ACECODE_SO360_BROWSER_LIVE=1` 且 `USERPROFILE` 指向正在运行的桌面版的配置目录:后台页静默读、被拦时给用户开页;再设 `ACECODE_SO360_WATCHED_SESSION` 为桌面版里开着的会话 id,验证有人看时页面可见、后台页一直隐藏。

验证「有人看」时两个前提:会话要有消息记录(空会话内容加载失败,右侧浏览器不工作),桌面版窗口不能被其它窗口完全挡住或最小化(WebView 判定被遮挡后页面报 `hidden`)。
