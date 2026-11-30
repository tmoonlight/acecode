## Context

`network::ProxyResolver` 是进程级单例，所有 cpr 调用点经 `proxy_options_for(url)` 拿代理。`auto` 模式下 Windows 的探测链是 WinHTTP IE 配置 → 注册表 → 环境变量，结果放在单槽缓存 `auto_cache_` 里，所有网址共用。`options_for` 每次在锁内对解析出的代理做 TCP 探测，连不上就进程级改直连(`auto-fallback`)。

## 业界做法(已读源码核实)

- Chromium `net/proxy_resolution/win/proxy_config_service_win.cc` 从 `WinHttpGetIEProxyConfigForCurrentUser` 读出 `fAutoDetect`、`lpszAutoConfigUrl`、`lpszProxy` 三项。
- Chromium `configured_proxy_resolution_service.cc::OnInitProxyResolverComplete`:PAC 初始化失败且不是强制 PAC 时，`ClearAutomaticSettings()` 后用手动代理;没有手动代理就直连。
- Chromium `proxy_config.cc::ProxyRules::ParseFromString`:`socks=` 进 `fallback_proxies`,默认 SOCKS4;`MapUrlSchemeToProxyList` 先找同协议条目，找不到才用 `fallback_proxies`。
- Chromium 更新器 `components/winhttp/proxy_configuration.cc` 直接用 `WinHttpGetProxyForUrl`(`AUTO_DETECT | CONFIG_URL`,`DHCP | DNS_A`)。

## 本机实测(2026-11-30,Windows 11)

- 「自动检测设置」关闭时强制自动检测，返回 12180(检测失败)只用 6 毫秒，之后 0 毫秒(系统 WinHTTP 自动代理服务缓存了结果)。
- 本地 PAC:第一次求值 117 毫秒(下载 + 编译),同一会话句柄上之后 0 毫秒。`PROXY a; PROXY b; DIRECT` 返回 `access=NAMED_PROXY`、`lpszProxy="a;b"`;`DIRECT` 返回 `access=NO_PROXY`。
- PAC 里的 `SOCKS` / `SOCKS5` 条目被 WinHTTP 丢掉，整条结果变成 `NO_PROXY`。
- 脚本服务器不在：约 2 秒后 12167;`file://` 地址立刻 12006。

## Decisions

1. **PAC 交给 WinHTTP 求值。** 不自带 JS 引擎;与 Chromium 更新器同一条路。进程内一个 WinHTTP 会话句柄(脚本按句柄缓存),超时 resolve / connect / send 3 秒、receive 5 秒，`fAutoLogonIfChallenged = TRUE`。
2. **优先级与 Chromium 一致：** 自动检测 → 脚本地址(WinHTTP 两个标志同时给时自己按这个顺序试)→ 失败时退回手动代理 → 注册表 → 环境变量。PAC 返回 DIRECT 就是直连，不再往下退。
3. **结果按网址求值，不进单槽缓存。** `auto_cache_` 只存「系统里配了什么」(手动代理、绕过列表、是否有 PAC);PAC 结果每次求值(WinHTTP 已缓存脚本，热路径 0 毫秒)。失败按 (自动检测, 脚本地址) 缓存 5 分钟，期间直接走手动代理。
4. **求值不占 `ProxyResolver::mu_`。** 锁内判断会话覆盖、模式、绕过列表，拿到「要求值 PAC」的快照后放锁，求值完再加锁做 TCP 探测。PAC 求值本身用独立的锁串行(首个请求顺带完成脚本下载，其余请求排队等它)。
5. **绕过列表：** ACECode 自己的 `proxy_no_proxy` 和环境变量 `NO_PROXY` 在 PAC 之前生效;系统设置里的「不走代理的地址」只作用于手动代理(PAC 自己决定直连)。
6. **启动探测跳过 PAC。** PAC 结果因网址而异，启动时不知道探哪个;每次使用前的探测照旧作用在 PAC 返回的代理上。
7. **`socks=` → `socks4://`,只作兜底。** 已经写了 scheme(`socks=socks5://h:p`)就按写的来。保留旧行为：没有同协议条目也没有 `socks=` 时，https 网址仍可用 `http=` 条目。
8. **设置页只改全局一份。** PUT 是 patch 语义;`manual` 必须带可解析的地址(与启动校验一致，避免写出启动即失败的配置)。GET 返回的地址把密码换成 `***`,PUT 收到与脱敏结果相同的值时保留原值。保存后 `ProxyResolver::reconfigure` 立即生效(保留 TUI 会话覆盖、清缓存与回退状态)。
9. **跨 daemon:** 运行期刷新(`refresh_model_config_if_changed`)顺带读 `network` 段，调用方在 apps 层对比前后，变了就 `reconfigure`。config 层不依赖 network 层(layers.tsv 只许向下)。

## Risks

- 企业 PAC 脚本服务器慢：会话句柄超时约束脚本下载(解析 / 连接 / 发送 3 秒、接收 5 秒),失败后 5 分钟内不再尝试。**未验证:**`WinHttpSetTimeouts` 能否约束 DHCP / DNS 自动检测阶段;「自动检测设置」开着而网络里没有 WPAD 时首个请求与 5 分钟后重试的实际耗时(本机只量过检测关闭时强制检测，6 毫秒，单一数据点)。这一项列为用户实测第一项。
- 进程级「代理连不上改直连」(proxy-fallback-on-unreachable 的既有行为):daemon / 桌面版里只有改网络设置或重启才会重新判断，没有 `/proxy refresh` 的对应接口，封闭内网里改直连等于不通。已知缺口，本 change 未处理。
- WPAD 本身有被劫持风险，与 Chromium / Edge 默认行为相同，只在用户系统设置里打开「自动检测设置」时才用。
- PAC 只给 SOCKS 的内网仍然直连失败。提示用户在设置页手动填 `socks5://`。

## 代理登录(407,2026-11-30 内网实测后追加)

内网实测:PAC 已正确解析出公司代理，但代理要求账号(`CONNECT tunnel failed, response 407`)。决定:

1. **先自动、后弹窗。** 没有保存的凭据时，Windows 上用当前登录账号回应 NTLM / Negotiate(libcurl SSPI,等同 `curl --proxy-ntlm -U :`),与浏览器对公司代理的默认行为一致;代理只接受 Basic 或域账号不对时仍是 407,才弹窗。
2. **凭据存系统凭据管理器。** 用户明确要求不在设置页输入、永久保存。Windows `CredWriteW`(当前用户，本机),目标名 `ACECode/proxy/<host:port>`;其它平台退到数据目录 0600 文件。不进 config.json、日志、聊天记录(不走 AskUserQuestion,那会进对话)。
3. **认证方式交给 libcurl 协商。** cpr 不设 `CURLOPT_PROXYAUTH`(libcurl 默认只 Basic),网页搜索的请求改用 `cpr::Session` 并经 `apply_proxy_options` 设置;有凭据时 `CURLAUTH_ANY`。其它 cpr 调用点只经 `options_for` 带上保存的凭据(Basic)，本次不改。
4. **防锁号。** 保存的账号一旦被代理拒绝立即删除并重新弹窗(预填用户名);保存时只发一次验证请求，被拒同样删除。一次搜索会并发 3~4 个请求，留着错误密码会很快触发 AD 锁定。
5. **推送与等待。** 407 时经 `broadcast_local_event` 推给本机直连页面(远程 Web 不推，不接受远程提交);同一代理只推一次，取消后 10 分钟内不再推。网页搜索在推送已送达时最多等 120 秒，登录后重搜一次;没有页面时直接把原因告诉模型。

验证:本机起只认 Basic 的代理 + 假模型 + 隔离 daemon 跑通「407 → 推送 → 错误密码被拒并删除 → 正确密码 → 自动重搜成功」;NTLM / Negotiate 与真实公司代理只能内网实测。
