# Proposal

## Why

消息通道现在把一轮里每一步的正文都发出去。多步任务会在聊天里留下一串「我先看看……」，真正的答复被淹没。用户希望默认只收到最后一条，需要时用一条命令改成每一步都发，像 hermes 与 OpenClaw 的 `/verbose`。

## What Changes

- 新增 IM 命令 `/verbose [on|off]`（简写 `/v`），只有机主能用，不需要已有会话。
- 默认改为每轮只发最后一条回复。**BREAKING**：以前默认每一步都发。
- 设置保存在 config.json 的 `channels.verbose`，对所有通道生效。设置 > 集成 > 消息通道新增「发送每一步的回复」开关，与命令读写同一个值并实时同步。

## Capabilities

### New Capabilities

- `channel-reply-verbosity` 规定两种回复发送方式、切换入口与持久化。

### Modified Capabilities

无。

## Impact

涉及通道投影、命令表、通道宿主、daemon 配置与本机设置接口、消息通道设置页和相关文档。插件协议版本不变，没有新增字段。
