## Why

ACECode 已能显示已安装插件的图标，但官方目录的卡片始终显示插头，用户在安装前也无法通过图标辨认插件。

## What Changes

- 工坊从新旧插件包提供独立的位图资源，沿用插件的公开范围，工坊列表也显示图标。
- ACECode 主面板和设置里的官方插件卡片与详情按需加载图标，兼容旧工坊和没有图标的包。

## Capabilities

### New Capabilities

- `official-plugin-icons` 覆盖官方插件从上架到安装前后的图标显示。

### Modified Capabilities

## Impact

涉及官方工坊服务、daemon 的目录与图片接口、Web 插件管理、相关文档和测试。安装包格式和安装流程保持不变。
