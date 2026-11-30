## 1. 代理解析

- [x] 1.1 网络段解析抽到 `network_config.cpp`,启动加载与运行期刷新共用;`NetworkConfig` 加相等比较
- [x] 1.2 `parse_winhttp_proxy_string` 支持 `socks=` 兜底(默认 socks4),新增 `parse_pac_proxy_list`
- [x] 1.3 Windows 读取自动检测 / 脚本地址，经 WinHTTP 按网址求值，失败缓存 5 分钟后退回手动代理
- [x] 1.4 `ProxyResolver` 放锁求值 PAC;启动探测跳过 PAC;`refresh` / `reconfigure` 清 PAC 状态
- [ ] 1.5 (已写未跑,PAC 部分交用户单独测) 单测：注入假 PAC 求值器覆盖优先级、DIRECT、失败退回、绕过列表、锁外求值;Windows 用本地 HTTP 服务跑真实 WinHTTP

## 2. 设置入口

- [x] 2.1 `GET/PUT /api/config/network` 纯函数 + 路由，凭据脱敏，保存后立即生效
- [x] 2.2 跨 daemon:运行期刷新读到 `network` 变化后 `reconfigure`
- [x] 2.3 设置 > 配置「网络代理」分组 + 搜索索引 + i18n
- [x] 2.4 前端纯函数测试

## 3. 文档与验证

- [x] 3.1 `docs/daemon-api.md`、帮助文档网络页、CLAUDE.md 代理一行
- [ ] 3.2 (静态闸门与非 PAC 单测已过;真实 daemon 接口验收待做) 静态闸门、单测、真实 daemon 接口验收

## 4. 代理登录(407,内网实测后追加)

- [x] 4.1 `proxy_auth`:凭据存 Windows 凭据管理器(其它平台 0600 文件),按代理 host:port 区分;407 识别(含 CONNECT 被拒)
- [x] 4.2 网页搜索请求统一经 `apply_proxy_options`:有凭据 `CURLAUTH_ANY`,没有时 Windows 先用当前域账号 NTLM / Negotiate
- [x] 4.3 407 后推 `proxy_auth_required` 给本机页面弹登录框;保存时验证一次;保存的账号被拒立即删除(防锁域账号)
- [x] 4.4 网页搜索撞到 407 且弹窗已送达时等最多 120 秒,登录后自动重搜一次
- [ ] 4.5 内网实测(用户)
