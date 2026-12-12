# Proposal

## Why

会话菜单中再次选择已勾选的 QQ 没有反应。只有一个通道时，用户需要能直接取消这个会话的远控，同时让 QQ 保持在线。

## What Changes

- 点击已勾选的平台解除该平台机主私聊与此会话的绑定，点击未勾选的平台仍可绑定或切换。
- 解除后停止向私聊转发该会话的输出，保留本地任务、通道连接和授权。菜单、侧栏和顶栏同步更新。

## Capabilities

### New Capabilities

- `im-channels` 扩展同名在途规范的会话菜单行为。

### Modified Capabilities

无。

## Impact

涉及通道宿主、本机 daemon 会话绑定接口、桌面右键菜单和相应的回归测试。
