## Purpose
为桌面提供与官网账号绑定的可撤销登录、模型目录和生图服务，保护服务密钥并保持用户现有的自定义模型配置。

## ADDED Requirements
### Requirement: Desktop authentication
Desktop SHALL 仅在探针 200 时开放新登录，支持浏览器登录注册、自动续期与退出，不向前端返回令牌或永久 Key。
#### Scenario: Account menu
- **WHEN** 登录成功
- **THEN** 头像用户名取代齿轮，同一菜单显示余额、充值与用量、切换账号，底部显示退出登录，去掉三个重复导航项及退出应用
#### Scenario: Browser sign-in confirmation
- **WHEN** 本机回调确认登录成功
- **THEN** 浏览器显示登录成功及返回 ACECode 的提示，提供关闭当前页面的按钮，无法自动关闭时提示手动关闭
#### Scenario: Offline
- **WHEN** 官网不可用
- **THEN** 不阻塞本地模型使用，不因网络失败注销

### Requirement: Managed image tools
Desktop SHALL 自动接入账号的生成与编辑能力并保留用户选择与成本确认。
#### Scenario: Existing settings
- **WHEN** 用户明确关闭或配置生图
- **THEN** 登录不会覆盖设置
