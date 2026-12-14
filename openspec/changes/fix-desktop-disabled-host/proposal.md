# Windows 主窗口输入恢复

## Why

Windows 主窗口被禁用后，即使消息循环和 WebView2 仍有响应，用户也无法点击或输入。隔离实验中，另一个进程以主窗口为所有者打开保存对话框并异常退出后，主窗口仍被禁用，现有托盘重载无法清除该状态。

## What Changes

- 主窗口在原生模态操作结束后检查残留的禁用状态，确认后只恢复窗口输入。
- 保护正常的原生对话框、窗口操作和关停流程，记录禁用及恢复的诊断信息。
- 用真实 Windows 宿主验证，并保留原有页面故障恢复能力。

## Capabilities

### New Capabilities

- `desktop-host-input-recovery` 覆盖 Windows 主窗口残留禁用状态及其恢复条件。

### Modified Capabilities

无。

## Impact

仅涉及 Windows Desktop 主窗口、原生验证和桌面故障排查文档。无需更改前端、daemon 协议或配置。
