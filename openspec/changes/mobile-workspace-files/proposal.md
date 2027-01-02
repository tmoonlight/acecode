## Why

手机能看产物和单轮差异，但无法从会话直接浏览整个项目或检查暂存区。需要给当前会话的工作树增加只读入口。

## What Changes

- 从会话的文件与更改两个入口打开同一面板，支持目录树、跨目录搜索、预览、分享和最近查看。
- 在未提交、未暂存、已暂存、分支、最近一轮之间切换，按文件查看差异。
- 为受信任的手机扩展现有 desk 查询，保持旧客户端行为。

## Capabilities

### New Capabilities

- `mobile-workspace-files` 描述手机在当前会话工作树中浏览和审阅的行为。

### Modified Capabilities

无。

## Impact

ACECode 的移动桥、Git 只读查询和测试。配套客户端与协议文档在移动端仓库维护。
