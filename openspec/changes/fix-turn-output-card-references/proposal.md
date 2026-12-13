# Proposal

## Why

助手在追问中引用旧文档时，聊天界面会再次展示文件卡片，容易让人误以为这一轮重新生成或修改了文件。

## What Changes

- 逐轮、逐文件核对工具记录，正文和完成总结里的引用保留为可点击链接。
- 保留本轮实际产物的卡片、排序、预览以及与变更列表的去重。
- 对实时对话和重新加载的历史记录应用相同规则。

## Capabilities

### New Capabilities

- `turn-output-cards` 规定聊天回合末尾哪些文件可以展示为卡片。

### Modified Capabilities

无。

## Impact

影响 Web 和桌面版共用的文件卡片收集逻辑、测试和文档。沿用现有会话数据和接口。
