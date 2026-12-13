## Why

CSV 在详情中只能以文本打开。核对跨列数据需要 Excel 的行列网格，同时用户要能编辑原文并保留格式。

## What Changes

- CSV 默认使用现有只读 Excel 表格视图，可在同一页签切换到文本并返回。
- 两个视图共享当前文本草稿。文件行号链接打开原文。保留桌面端编辑权限和保存冲突检查。

## Capabilities

### New Capabilities

- `csv-file-preview`：CSV 网格预览与原文编辑。

### Modified Capabilities

无。

## Impact

仅影响 Web 和桌面共用的文件详情组件、表格适配器及相关测试。无协议和依赖变更。
