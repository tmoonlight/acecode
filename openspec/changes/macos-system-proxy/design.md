## Context

`network::ProxyResolver` 是进程级单例,所有出站请求经 `proxy_options_for(url)` 拿代理。`auto` 模式下各平台实现三个函数:`auto_detect`(系统里配了什么,结果进单槽缓存)、`evaluate_system_pac`(按网址求值 PAC,在解析器的锁外调用)、`reset_system_pac_state`。Windows 的实现在 `enterprise-system-proxy` 里完成;macOS 此前与 Linux 共用只读环境变量的实现。

## 业界做法(已读源码核实,Chromium main 分支 2026-12-03 前后)

- **读设置:**`net/proxy_resolution/proxy_config_service_mac.cc::GetCurrentProxyConfig` 用 `SCDynamicStoreCopyProxies(nullptr)`,读 HTTP / HTTPS / SOCKS 三组「开关 + 主机 + 端口」、PAC 开关与地址、自动发现开关、例外列表、「排除简单主机名」。HTTPS 那一项只给 https 网址用,SOCKS 给没有专属代理的协议兜底。代理账号密码完全不读。
- **例外列表:** Chromium 自己匹配,不交给系统;只对手填代理生效,不作用于 PAC 的结果。网段规则只在目标主机本身是 IP 字面量时命中,不做 DNS 解析。它把 `169.254/16` 这种省略写法解析成了 169.0.0.254/16(逐行推演得出,靠隐式规则兜住),这一点不照抄。
- **PAC:** 桌面版 Chrome 默认用自带的脚本解释器;交给系统求值是它的备用路径(`proxy_resolver_apple_request.cc`),调用 `CFNetworkExecuteProxyAutoConfigurationURL`,在调用线程上用私有模式跑 run loop,没有超时。源码注释里记的坑:每次求值前要先空调一次 `CFNetworkCopyProxiesForURL` 初始化 CFNetwork 内部状态(rdar://5530166);求值返回的 run loop source 会泄漏(FB12170226);系统求值器不认 ws / wss 网址。
- **结果类型:**`proxy_chain_util_apple.cc`:`kCFProxyTypeHTTPS` 仍当 HTTP 代理(指「给 https 网址用的代理」);SOCKS 一律当 SOCKS5;指向另一个 PAC 的条目丢弃。
- **变化通知:** 监听 `SCDynamicStoreKeyCreateProxies` 那一个键,收到后整份重读,不比较差异。
- **libcurl:**`lib/macos.c` 注释写明不支持系统代理(调用 `SCDynamicStoreCopyProxies` 只为触发别的副作用),只认环境变量。

## Decisions

1. **环境变量优先于系统设置。** 接入之前 macOS 只认环境变量,保持这个顺序,已经靠环境变量工作的用户(终端里跑 TUI / headless)行为不变。有环境变量时不读系统设置,也不求值 PAC。Windows 的顺序(系统设置在前)不动。
2. **手填代理按浏览器的规则选。** https / wss 目标只看「安全网页代理」,http / ws 只看「网页代理」,没有对应项时用 SOCKS。只勾了「网页代理」时 https 请求直连,不借用它。开关关着的项即使留着主机名也不用(系统在关掉开关后仍保留地址)。SOCKS 写成 `socks5h://`,域名交给代理解析。
3. **判断逻辑与系统接口分开。**「设置 → 用哪个代理」「PAC 结果 → 代理」「交给求值器的网址」是 `mac_proxy_settings.cpp` 里的纯函数,所有平台都编译并有单测;`proxy_resolver_mac.cpp` 只做系统接口的读取与类型转换。原因:本项目的开发机与日常 CI 都不编译 macOS 代码,能在别的平台测到的逻辑越多越好。
4. **PAC 交给系统求值,自己加超时。** 没有脚本引擎,只能走系统求值器。在调用线程上用私有模式跑 run loop,最多 8 秒(与 Windows 下载脚本的上限一致),到时让 source 失效并移除,回调不会再触发。同一时刻只有一个求值(沿用 `ProxyResolver::pac_mu_`),所以不需要 Chromium 那把防并发回调的全局锁。失败记忆 5 分钟沿用现有流程。
5. **交给求值器的网址只留 `协议://主机[:端口]/`。** 网页搜索的网址里带着搜索词,不交给代理脚本;PAC 脚本按主机做决定。ws / wss 换成 http / https。
6. **「自动发现代理」:** 系统设置里没有脚本地址时,用 `CFNetworkCopyProxiesForURL` 问系统它为这个网址找到的脚本,有就执行;没有就算求值失败,退回手填代理。
7. **变化通知只置一个原子量。** 系统通知的回调只把进程级原子量置位;`ProxyResolver` 每次解析时(持锁)查一下,置位就丢掉探测缓存、回退状态与 PAC 失败记忆。回调不碰任何对象,进程退出时没有需要先停掉的东西。监听在第一次读系统设置前注册一次,句柄和队列活到进程结束。不比较新旧设置:收到通知就重新探测,代价是一次设置读取加一次端口探测。会话级 `/proxy off` / `/proxy set` 生效期间不处理通知,留到 override 解除。
8. **例外列表补网段与通配,对所有平台生效。** 改的是公用的 `host_matches_no_proxy`:含 `/` 的条目按网段匹配 IP 字面量(IPv4 省略的段补 0),其它位置带 `*` 的条目按通配匹配整个主机名。这两类条目以前不会匹配任何主机,所以不改变已有配置的结果。
9. **不读系统里保存的代理账号。** 系统接口不返回密码,要取得自己读钥匙串并弹系统授权框。需要登录的代理走已有的 407 登录弹窗(凭据在 macOS 上存数据目录下的 0600 文件)。

## Risks

- **本机无法编译与实测。** 开发机是 Windows,日常 CI 不编译 macOS 代码。编译与单测靠手动触发的 macOS 构建;`proxy_resolver_mac_test.cpp` 在那台机器上用本地 PAC 服务真实调用系统求值器。真实系统代理、公司 PAC、代理软件开关下的行为需要在 Mac 上验收。
- **未验证:**「自动发现代理」在有 / 没有 WPAD 的网络里系统各返回什么;脚本下载失败时系统求值器是报错还是直接给直连(两种都能接受:前者退回手填代理,后者直连);PAC 脚本很慢时 8 秒超时后 CFNetwork 内部是否还有残留工作。
- **系统求值器的已知泄漏:** 每次 PAC 求值泄漏一个 run loop source(系统缺陷,Chromium 同样受影响)。只在系统配了 PAC 时发生,每个出站请求一次,量级是每次几百字节。
- **单槽缓存按第一次请求的协议定结果。**「网页代理」和「安全网页代理」填了不同地址时,进程里先发的是 http 还是 https 请求决定了缓存内容。这是各平台共有的既有简化(几乎所有请求都是 https),本 change 不改。
- **行为变化:** 已经开着系统代理的 macOS 用户升级后所有出站请求改走代理。代理连不上时已有的端口探测会退回直连。
