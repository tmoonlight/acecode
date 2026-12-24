## Why

其他电脑安装 ACECode 后无法直接使用仓库里的发布技能。维护者需要能够只提交代码，或按要求推送、整合分支和发版。

## What Changes

- 随默认技能包交付 acecode-release 的指南、元数据、发布脚本和离线测试。
- 允许维护者在其他检出目录中单独提交或推送，保留正式发布、预览版和镜像同步流程。

## Capabilities

### Modified Capabilities

- `default-global-skills` 增加 ACECode 仓库维护技能，沿用默认技能的安装和升级规则。

## Impact

涉及默认技能清单、版本、启动安装、项目技能入口和回归测试。无需修改更新服务或用户的 Git 配置。
