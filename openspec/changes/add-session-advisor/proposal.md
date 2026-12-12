# Proposal

## Why

复杂任务里，执行模型可能过早选定方案，并用同一组假设写测试。用户需要让独立模型在关键步骤复核证据，主模型继续负责执行。

## What Changes

- 增加会话级 /advisor，选择已保存的模型或关闭顾问，默认关闭。
- 开启时由主模型按需咨询无工具顾问，传递当前任务、工作记录及工具结果，支持精简和完整文本两种范围。
- 让用户看见数据流向、调用结果和用量。限制重复请求，隔离失败与取消。

## Capabilities

### New Capabilities

- `session-advisor` 管理会话级第二意见、数据范围、调用与返回。

### Modified Capabilities

无。

## Impact

涉及 TUI、Web / Desktop、daemon 内置命令、会话元数据、模型调用和工具链。沿用现有模型配置和命令 API。
