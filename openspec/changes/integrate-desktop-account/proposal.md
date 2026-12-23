# Proposal

## Why

桌面用户需要在网页注册或登录后直接选择模型、生成图像，不必在模型设置中维护服务密钥。

## What Changes

- 同步启动可达性检测，支持系统浏览器授权、本机自动登录、切换与注销。
- 登录后头像替换快捷菜单齿轮，合并余额与充值操作，移除三个重复导航入口，底部改为退出登录。
- 账号模型动态下发，显示输入倍率。自定义模型保持独立，图像生成自动配置。
- 登录和恢复账号时等待输入框加载可选模型，避免已显示余额却仍提示未配置模型。

## Capabilities

### New Capabilities
- `desktop-account`：桌面登录与账号功能。

### Modified Capabilities
- `model-selection`：允许桌面使用受管模型，保存的本地模型规则不变。

## Impact

Desktop、daemon、模型适配与图像工具、Web UI、API 文档。配套官网与 ACEProxy 在各自项目实施。
