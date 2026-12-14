# Proposal

## Why

一次发送 2000 条记录会让通道列表难以浏览。插件目前只能统一声明 `question`，无法分别声明单选与多选的渲染能力。

## What Changes

- 通道列表每页默认 100 条，文字、卡片和操作编号同步翻页。
- AskUserQuestion 允许插件按题声明 `question_single` 和 `question_multi`，保留旧版 `question` 和纯文字回退。
- 同步更新插件示例、协议文档和测试。

## Capabilities

### New Capabilities

- `channel-interactive-cards` 规定列表分页与提问卡片协商行为。

### Modified Capabilities

无。

## Impact

涉及 channels/core、IM 插件能力解析和 channel_lab。沿用协议版本 1、现有答题命令和卡片生命周期。
