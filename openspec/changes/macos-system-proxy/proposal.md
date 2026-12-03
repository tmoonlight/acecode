## Why

macOS 上 `network.proxy_mode = auto` 只读环境变量。桌面版从 Finder 或 Dock 启动时,进程拿不到用户在终端里设的 `HTTPS_PROXY`,所以即使浏览器经系统代理能上网(代理软件打开了「系统代理」,或公司下发了自动代理配置脚本),ACECode 的模型请求和网页搜索仍然直连。`enterprise-system-proxy` 只做了 Windows,明确把 macOS 留在范围之外。

## What Changes

- macOS `auto` 模式在环境变量之后读取「系统设置 > 网络 > 代理」:手填的 HTTP / HTTPS / SOCKS 代理、例外列表、「不包括简单主机名」。按目标协议选代理的规则与浏览器一致。
- 系统里的「自动代理配置」(PAC)和「自动发现代理」按目标网址交给系统求值器(CFNetwork)。求值最多等 8 秒;失败后退回手填代理并记住 5 分钟(沿用 Windows 已有的流程)。
- 系统代理设置变化时(用户改设置、代理软件开关「系统代理」、换网络)自动重新探测,不用重启或 `/proxy refresh`。
- 例外列表的匹配补上网段(`10.0.0.0/8`、`169.254/16`)和通配(`192.168.*`)两种写法。这一条对所有平台的例外列表和 `NO_PROXY` 都生效。
- 环境变量仍然优先于系统设置:已经靠环境变量工作的用户不受影响。

不做的事:系统设置里保存的代理账号不读(系统接口不给,浏览器也不读),需要登录的代理仍走已有的 407 登录弹窗;Windows 上「先用域账号自动认证」那一步 macOS 没有。

## Capabilities

### Modified Capabilities
- `system-proxy-integration`:macOS 的系统代理(手填代理、PAC、自动发现、例外列表)纳入 `auto` 模式;系统设置变化自动生效;例外列表支持网段与通配。

## Impact

- 代理解析:`src/base/network/proxy_resolver_mac.cpp`(新,只在 macOS 编译)、`src/base/network/mac_proxy_settings.cpp`(新,纯逻辑,各平台编译)、`src/base/network/proxy_resolver.cpp`、`src/base/network/local_address.cpp`;`src/base/network/proxy_resolver_posix.cpp` 改为只管 Linux 等其它平台。
- 构建:`acecode_base_host` 在 macOS 上链接 CoreFoundation、SystemConfiguration、CFNetwork 三个系统框架。
- 行为变化:macOS 上已经开着系统代理的用户,所有出站请求(模型、网页搜索、升级检查)从直连变成走系统代理;代理连不上时仍会退回直连。
