# Proposal

## Why

主面板和设置分别组装插件页。设置只能管理已安装插件，用户要离开设置才能上传、导入或从官方目录安装。

## What Changes

- 两个入口共用插件管理界面，在当前页面提供添加菜单、官方目录、搜索及详情。
- 设置继续提供工作区配置范围、分层启用和旧式集成。

## Capabilities

### New Capabilities

- `web-plugin-management` 覆盖两个 Web 插件入口的安装与管理交互。

### Modified Capabilities

## Impact

影响 Web 插件组件、设置与新任务之间的导航、前端交互测试和插件使用文档。沿用现有 daemon API。
