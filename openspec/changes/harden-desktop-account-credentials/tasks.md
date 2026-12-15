# Tasks

## 1. 请求侧

- [x] 1.1 账号请求按尝试取令牌，401 后换新重发一次，账号服务不可达时按网络故障重试。
- [x] 1.2 账号地址的 429 使用 ACEModel 的重试上限。

## 2. 账号侧

- [x] 2.1 资料接口 401 先续期，续期被拒才结束登录；取令牌区分未登录与服务不可达。
- [x] 2.2 续期、登录、退出加跨进程锁并采用凭据库中的最新令牌，采用后确认账号归属。
- [x] 2.3 账号目录发布后重新解析使用账号模型的空闲会话。

## 3. 验证

- [x] 3.1 补充请求与账号的回归测试，Windows 构建并运行相关测试与静态检查。

## 2026-12-15 验证记录

- 请求侧用例在 `tests/provider/desktop_account_requests_test.cpp`，账号侧用例在 `tests/web/desktop_account_test.cpp`。假账号服务按正式规则轮换令牌并检测重放。
- 临时去掉「续期前采用凭据库令牌」和「资料接口 401 先续期」后重新构建，三条账号用例失败。恢复后通过。
- 复核后补充：资料接口对续期后的新令牌仍回 401 时不再结束登录；重试等待后的 401 可再更换一次令牌。对应用例 `ProfileRefusalNeverEndsTheLogin` 与 `RefusalAfterARetryWaitIsReplacedAgain`。
- Windows x64 Ninja Release 构建与相关 158 项测试的结果见 `fix-acemodel-prompt-cache-key` 的同日记录。
- 跨进程锁的非 Windows 实现未在本机编译。两个真实进程共用系统凭据库的场景只用进程内的两个账号对象模拟，没有用真实账号验证。
- 目录发布后重新解析会话所依赖的注册表行为由 `SessionResumedBeforeTheFirstSyncRecoversOnceTheCatalogIsPublished` 覆盖：恢复早于目录时模型不可用，目录发布后不重载仍不可用，重载后恢复。账号路由中发起重载的调用没有路由级测试。
- 生图取令牌未加入被拒后的更换，首次同步前使用账号模型新建会话仍会失败，均未在本次处理。
