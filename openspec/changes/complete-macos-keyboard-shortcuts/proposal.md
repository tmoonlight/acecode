# Proposal

## Why

ACECode 的 Mac 快捷键沿用 Windows 的部分固定 Ctrl 键位，下一步确认、编辑提示和快捷键录入也存在平台差异。用户需要能在设置里直接查找、修改和实际使用 Command 组合。

## What Changes

- 为 Mac 桌面端和浏览器提供符合平台习惯的应用与编辑按键，保留系统切窗、文本编辑和终端操作。
- 统一设置、菜单、实际分发和录入校验，补齐回复中切换发送方式、分叉发送和下一步确认的按键提示。
- 保护既有自定义绑定与 Windows/Linux 默认操作。

## Capabilities

### New Capabilities

- `keyboard-shortcuts` — 扩展同名未归档变更中的键盘目录与可编辑绑定，覆盖平台默认值、搜索和上下文动作。

### Modified Capabilities

无。

## Impact

涉及 web/src 快捷键逻辑、React 设置和操作提示、中英文本、测试及 Web 文档。沿用桌面壳注入的平台信息与本地偏好存储，无后端协议和依赖变更。
