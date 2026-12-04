## 1. 代理解析

- [x] 1.1 纯逻辑 `mac_proxy_settings`:系统设置 → 代理、PAC 结果 → 代理、交给求值器的网址
- [x] 1.2 `proxy_resolver_mac.cpp`:读系统设置、PAC 求值(8 秒超时)、自动发现、变化通知;`proxy_resolver_posix.cpp` 改为不含 macOS
- [x] 1.3 环境变量读取抽成公用的 `proxy_from_environment`
- [x] 1.4 `ProxyResolver` 在系统设置变化后丢掉探测缓存、回退状态与 PAC 失败记忆
- [x] 1.5 例外列表支持网段与通配(`host_matches_cidr`、`host_matches_no_proxy`)
- [x] 1.6 CMake:macOS 链接 CoreFoundation / SystemConfiguration / CFNetwork

## 2. 测试

- [x] 2.1 各平台都跑的单测:`tests/network/mac_proxy_settings_test.cpp`
- [x] 2.2 只在 macOS 编译的真实接口用例:`tests/network/proxy_resolver_mac_test.cpp`
- [x] 2.3 macOS 上编译并跑通单测(手动触发的 macOS 构建;2026-12-03,macOS 15 arm64:全量执行 7328 个用例,代理 / 网络相关的全部通过;另在构建机上用 `networksetup` 配真实系统代理,验证了读取与变化通知)
- [ ] 2.4 Mac 实机验收(用户):代理软件开关「系统代理」、公司 PAC、例外列表、需要登录的代理

## 3. 文档

- [x] 3.1 `docs/daemon-api.md` 网络代理一节、CLAUDE.md 代理一行

## 4. 代理登录(Kerberos)

- [x] 4.1 macOS 版 curl 链接系统自带的 Kerberos 库:`ports/krb5` 占位端口 + `vcpkg.json` 的 `gssapi`(只在 osx)
- [x] 4.2 `apply_proxy_options`:macOS 上没有保存的账号时用当前登录的票据应答 Negotiate
- [x] 4.3 单测:`tests/network/proxy_auth_mac_test.cpp`(只在 macOS 编译)、`mac_proxy_settings_test.cpp` 补「只有 PAC、例外列表是 `*`」的形状
- [x] 4.4 诊断程序 `scripts/diagnostics/mac_proxy_probe.sh`
- [x] 4.5 Windows 预编译依赖包的比对忽略只给其它系统用的特性
- [ ] 4.6 域环境的 Mac 实机验收(用户)
