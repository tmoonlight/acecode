## Why

台湾、美国一些企业内网是全封闭环境，外网只能经公司统一的 HTTP 或 SOCKS 代理出去。这些公司多半不在每台电脑上手填代理地址，而是用 Windows 的「使用设置脚本」(PAC)或「自动检测设置」(WPAD)下发。

`respect-system-proxy` 当时为抓包场景(Fiddler / Charles 直接写静态代理)设计，明确把 PAC 推迟到「有真实需求时再做」,`socks=` 条目也被丢弃。结果在这类内网里，`network.proxy_mode = auto` 解析出「无代理」,网页搜索和模型请求直连失败。另外代理只能改 config.json 或在 TUI 里用 `/proxy`,Web / 桌面设置页没有入口。

## What Changes

- Windows `auto` 模式读取系统代理里的「自动检测设置」和「设置脚本地址」,按目标网址交给 WinHTTP(`WinHttpGetProxyForUrl`)求值。脚本返回 DIRECT 就直连，返回代理就用列表里的第一个。脚本取不到或求值失败时，退回系统里手填的代理，再退回注册表、环境变量，与 Chromium 相同。
- PAC 求值不占代理解析器的全局锁;失败结果缓存 5 分钟，避免每个请求都等脚本服务器超时。`/proxy refresh` 和设置变更会清掉缓存、重新下载脚本。
- 系统代理字符串里的 `socks=host:port` 按 Chromium 的规则处理：当作 SOCKS4,只给没有单独配置的协议兜底(优先级：同协议条目 > `socks=` > 其它 http / https 条目)。
- 新增 `GET/PUT /api/config/network`,设置 > 配置里加「网络代理」分组：跟随系统 / 手动 / 不使用代理、代理地址、不走代理的地址，以及一行检测结果。保存后当前 daemon 立即生效;同机其它 daemon 在下一次发消息前从 config.json 跟上。
- 代理设置保持全局一份(模型请求、网页搜索、升级检查等共用),不给网页搜索单独开一份。

## Capabilities

### Modified Capabilities
- `system-proxy-integration`:Windows 系统代理解析支持 PAC / WPAD 与 `socks=` 兜底;代理设置可在 Web 设置页修改并跨 daemon 生效。

## Impact

- 代理解析:`src/base/network/proxy_resolver.cpp`、`src/base/network/proxy_resolver_win.cpp`、`src/base/network/proxy_resolver_posix.cpp`。
- 配置：网络段的解析抽成 `src/base/config/network_config.cpp`,启动加载与运行期刷新共用。
- Daemon:新路由 `src/apps/web/routes/routes_network.cpp`,纯函数在 `src/apps/web/handlers/network_settings_handler.cpp`。
- 前端:`web/src/components/NetworkProxySettings.jsx`、`web/src/lib/networkProxySettings.js`。
- 不支持的情况(写进文档):PAC 里的 SOCKS 条目(WinHTTP 会当作直连)、`file://` 脚本地址、强制 PAC;需要域账号认证的代理(NTLM / Kerberos)另开 change;macOS 系统代理仍只读环境变量。
