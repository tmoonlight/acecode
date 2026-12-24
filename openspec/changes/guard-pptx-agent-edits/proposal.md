# 保护用户对 PPT 的修改

## Why

用户在 AI 推理或等待审批期间改过的页面可能被旧指令改回去。详情页已经带版本保存，对话工具却跳过了这一步，详情页延迟返回的文件内容也可能替换更新的本地草稿。

## What Changes

- **BREAKING** 修改已有文稿时，`pptx_edit` 必须使用本会话从 `pptx_read` 或上一次成功写入取得的版本。新建文稿仍只允许创建不存在的文件。
- 冲突时整批拒绝，提示重读、核对用户改动及页码，禁止自动套用旧指令。
- 编辑器丢弃过时的刷新结果，保存冲突保留本地草稿和现有合并、选择流程。

## Capabilities

### New Capabilities

- `presentation-edit-consistency` 约束对话工具与详情编辑器并发读写同一份 PPTX 时的版本校验和草稿保护。

### Modified Capabilities

无。

## Impact

涉及 PPT 工具、共享文件写入路径、详情页状态管理、测试与文档。不调整备注界面，不改变 Word、Excel 的工具协议和现有 HTTP 参数。
