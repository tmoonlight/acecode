## Why

消息通道目前只能在绑定位置新建会话。想换到另一个工作区时，机主要先找到一条已有会话才能切过去，空工作区没有入口。

## What Changes

- 机主可以用 `/workspaces` 或 `/w` 查询、搜索、翻看桌面可见工作区。
- `/new` 和 `/n` 接受工作区编号或名称等参数。省略参数时继续沿用当前位置。
- 更新文字帮助、卡片和插件命令表，为目前唯一没有独立简写的 `/aq` 补上 `/q`。

## Capabilities

### New Capabilities

- `im-channels` 沿用 `add-desktop-im-channels` 中尚未归档的能力，补充工作区选择与命令简写要求。

### Modified Capabilities

无。

## Impact

影响消息通道命令解析、会话路由、daemon 工作区数据接入、C++ 测试和 `docs/channels.md`。无需变更 HTTP API 和绑定存储格式。
