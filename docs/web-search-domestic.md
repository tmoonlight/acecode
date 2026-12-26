# 国内线路的混合搜索

网页搜索(`web_search`)在国内或地区未知时走 `domestic` 线路(`src/adapters/tool/web_search/domestic_backend.cpp`)。企业内网里单个搜索源经常被网关拦、被验证码拦或超时,所以一次搜索同时问几家,哪家有结果用哪家。

## 来源

| 来源 | 请求 | 解析 |
| --- | --- | --- |
| AnySearch | `POST https://api.anysearch.com/v1/search`(JSON) | `data.results` |
| 百度 | `https://www.baidu.com/s?wd=<词>&ie=utf-8` | class 同时有 `result` 和 `c-container` 的块,地址取 `mu`,摘要取 `summary-text_*` |
| 搜狗 | `https://www.sogou.com/web?query=<词>` | `vrwrap` 块里有 `<h3>` 的;地址取标题链接,是 `/link` 跳转链时取 `data-url` |
| 360 | `https://www.so.com/s?q=<词>` | `res-list`(`src/adapters/tool/web_search/so360_parser.cpp`) |
| 必应国际版 | `https://cn.bing.com/search?q=<词>&ensearch=1` | `b_algo`,`bing.com/ck/a` 跳转链解出真实地址 |

百度、搜狗的解析在 `src/adapters/tool/web_search/engine_parsers.cpp`,与 360 共用 `src/adapters/tool/web_search/html_scan.cpp` 的标签扫描。百度、搜狗、必应用普通浏览器的 UA(百度对不像浏览器的请求只回一段把地址改成 http 的脚本);360 仍用 ACECode 自己的 UA,内网正在按它测 360 的拦截情况。

不接的:

- **神马**:对普通请求第一次就给滑块验证码(`_____tmd_____/punish`),拿不到结果页,也就没有可写可测的解析。不去绕验证码。
- **必应只补位**:匿名请求下必应常常只按第一个词匹配。实测 `rust tokio select macro` 返回 Rust 官网和同名游戏;`台积电 2nm 量产时间` 国际版返回台积电公司简介,中文版返回两岸新闻;先访问首页拿到 Cookie 再搜也一样。所以它的结果只在前四家凑不够条数时才用。

## 合并

1. 未处于冷却期的来源同时发出,共用一个截止时间(`web_search.timeout_ms`)。
2. 前四家合起来凑够条数后最多再等 1 秒,没回来的不再等(请求收到中止标志后结束);只有加上必应才凑够时等 3 秒,给慢一点的主要来源留机会。内网里被防火墙丢包的那家要等到超时,不能拖住每次搜索。
3. 按 AnySearch → 百度 → 搜狗 → 360 轮流各取一条,按地址去重;不够再从必应补。每条结果记来源(`Backend:`)。
4. 只有全部来源都没结果才报错,错误里逐个列出每家的原因;有结果时各家的问题不进结果文本,只写日志。

日志每次搜索一行,内网排查先看它:

```
[web_search] domestic: anysearch 5, baidu verification required (...), sogou 8, so360 10, bing 10 (1320 ms)
```

另外每家没有结果时各有一行 `[web_search] <来源> verification page: ...` 或 `page without results: ...`,带页面标题、大小和 Server / Via(看得出是不是公司网关拦的)。

## 状态与冷却

- TUI 的 `/websearch status`（也可用 `/websearch` 或 `/websearch show`）只读本进程的状态，列出用过的来源、最近一次耗时、状态和剩余冷却秒数。状态记录不含查询词、网址或响应正文，进程重启后清空。
- `/websearch check` 通过当前线路搜一次固定的 `Python documentation`，展示结果数和状态。它遵守当前代理和冷却限制，不会检查未选中的线路。没有定时探测，也不会把这些状态附到正常的搜索结果中。
- 国内五个来源、RSS 和 DuckDuckGo 分别记录状态。连续两次网络或解析失败暂停 30 秒，验证页暂停 60 秒。限流时优先采用 `Retry-After`（秒数或 HTTP 日期，上限一天），缺失时默认 60 秒。到期后的下一次搜索重新尝试，成功会清除失败计数。AnySearch 返回空数组或 360 返回可识别的空结果页时也会清除失败计数。取消、提前收齐结果和代理登录不算来源故障。
- `parallel` 线路在国内和海外遵循相同规则。地区搜索失败且 RSS 没有命中时返回失败。有可用结果时保留结果，并按原有规则附带失败后端的简短警告。

## 被拦与验证

- 标题带「安全验证」「人机验证」「访问异常」「验证码」等字样的页按验证页报;百度连续请求几次后就会回「百度安全验证」。
- 别的没有结果的页只报页面描述,不为没见过的拦截页猜字样。
- 只有本次请求的 360 拦截会设置 `so360_challenge`。各家都没结果、且本次 360 被拦时,工具才在内置浏览器里打开 360(见 [web-search-browser.md](web-search-browser.md)),百度被拦不会去弹 360 的页。

## 代理登录

代理带着用户保存的登录账号时(`proxy_options_with_sign_in(...).stored_credential`),先只发一个请求,回来后才并发其余几家;这一个请求被代理 407 拒绝时其余几家不再发。它最多用一半时间,卡住(不是被拒)时其余几家用剩下的时间照常发。错误的密码同时发出五遍会被连续拒绝,可能锁住域账号。没有保存的账号时(Windows 用当前登录的域账号,macOS 用系统里的 Kerberos 票据)直接并发。

## 测试

- `tests/tool/web_search/engine_parsers_test.cpp`:百度、搜狗、必应国际版的解析,夹具在 `tests/fixtures/web_search/`,由真实结果页裁剪而来(结果块原样保留,只删 script / style 的内容和百度的 s-data 注释)。页面改版时重新抓一页、照样裁剪替换。
- `tests/tool/web_search/domestic_backend_test.cpp`:并发、轮流合并、必应补位、全部失败的报错、凑够后不再等、中止、保存账号时先发一个。
- 在线测试默认跳过,设 `ACECODE_DOMESTIC_SEARCH_LIVE=1` 真搜一次,打印每条结果的来源。本机在台湾测得的拦截情况不代表大陆内网,内网的情况看上面那行日志。
