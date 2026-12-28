## Why

右键导出 Mermaid 图表后，页面只提示已导出和格式。隐藏链接发起下载后无法确认文件已写入，桌面用户也没有选择位置的机会。

## What Changes

- 桌面端用系统另存为对话框保存 PNG、SVG 或 Mermaid 源码，显示实际路径并提供定位操作。
- 浏览器优先选择保存位置。不支持时提示在浏览器下载列表查找文件，取消和失败都不触发第二次下载。

## Capabilities

### New Capabilities

- `mermaid-export-destination` 规定导出目的地选择和结果反馈。

### Modified Capabilities

无。

## Impact

对话和放大预览共享的导出逻辑、桌面右键菜单、daemon 本机保存接口、文案、测试及文档。
