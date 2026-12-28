# ACECode Mobile · iPhone 远程会话

## Why

离开电脑后，用户希望在 iPhone 上接着处理正在执行的任务，读改动、回答问题、批准或停止操作。现有 Android 包在手机上运行 Linux daemon 和 WebView，现有局域网分享只授予访客权限。本人从手机接续电脑会话需要独立的原生客户端和设备授权。

## What Changes

- 手机配对后直达最近会话。选择已有会话即可接续，只有新建时才需要选择电脑和已授权的工作区。交互参考 [Claude Code 移动端](https://code.claude.com/docs/en/mobile) 和 [Remote Control](https://code.claude.com/docs/en/remote-control)。
- iPhone 使用 SwiftUI 和 UIKit。对话内查看工具进展、审批和提问，在回复下打开本轮改动。切应用或锁屏不取消电脑任务。
- 按功能组织页面、状态、组件和测试。由独立的 C++17 客户端核心统一处理同步、指令回执和兼容性。未来 Android 用 Kotlin 与 Jetpack Compose 接入，本期保留原 Android 项目。
- 电脑端复用同一个 daemon 的会话和执行环境。新增可选 C++ 连接模块与独立部署的 C++ 中继，双方主动出站、按设备和工作区授权。中继只路由密文。默认桌面包不带移动模块。
- 首次联调以 Mac 上的 daemon 和 iPhone 真机为目标。先跑通配对、接续和审批，再扩展新建、插话、停止、差异及通知。界面布局、文件归属和验收顺序见 [设计](design.md) 与 [任务](tasks.md)。

## Capabilities

### New Capabilities

- `iphone-remote-workspace` — 设备、会话、原生对话、交互请求、变更阅读与通知回跳。
- `mobile-session-core` — 跨端 C++ 状态、同步、协议兼容、命令去重和桥接生命周期。
- `mobile-host-connection` — 设备配对、主机授权、出站中继、同一 daemon 执行与构建隔离。

### Modified Capabilities

无。保留远程 Web、访客分享和桌面协议现有权限与行为。

## Impact

计划新增 `mobile/` 和 `services/acecode-relay/`，在 daemon 组合根按构建选项接入受限操作。复用 [SessionClient](../../../src/domain/session/session_client.hpp)、[会话事件与历史](../../../docs/daemon-api.md) 及回合差异记录。实施时同步文档、测试和构建边界。无需在手机安装 Agent、模型密钥、项目仓库或 Web 资源。

本提案不包含 Android 界面、独立 TUI 主会话接管、通用终端、桌面投屏、任意文件系统访问、云端执行、上架或生产部署。
