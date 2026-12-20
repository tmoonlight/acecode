# Proposal

## Why

任务栏统计了「任务」列表中所有未读会话，但列表每次只展开一批。未读会话排到第 98 行时，用户在首屏看不到绿点，也不知道该继续展开哪一组。

## What Changes

- 「任务」标题行常显一个可操作的未读绿点，分区收起时仍可见，全部已读时消失。
- 激活绿点按显示顺序展开并定位未读行，保留当前聊天、排序和已读状态。

## Capabilities

### New Capabilities

### Modified Capabilities

- `sidebar-session-collapse` 增加无工作区任务的未读提示与定位行为。

## Impact

仅修改 Web 和桌面共享的侧栏及对应测试、翻译。沿用现有未读信息和分组接口，保留任务栏、工作区与置顶的行为。
