## ADDED Requirements

### Requirement: macOS update copies preserve the application name

macOS 自更新 SHALL 在暂存、备份及失败隔离阶段保持应用文件名 `ACECode.app`，唯一编号 SHALL 仅放在外层目录。系统 SHALL 保留原有签名验证和失败回滚能力，不更改应用签名内容。

#### Scenario: Update completes before the old process exits
- **WHEN** 自更新替换完成但旧应用仍在运行
- **THEN** 旧应用所在的备份 bundle 仍名为 `ACECode.app`
- **AND** 返回的备份路径指向可恢复的旧应用

#### Scenario: Replacement fails and rollback succeeds
- **WHEN** 安装失败但可恢复原应用
- **THEN** 原应用恢复到正式安装路径，当前更新的空容器被清理

#### Scenario: Rollback cannot restore the original
- **WHEN** 安装和回滚均失败
- **THEN** 仍含旧应用或失败应用的容器被保留，不因清理操作丢失副本

#### Scenario: Update directory already exists
- **WHEN** 本次更新选定的私有根路径已经存在，包括符号链接
- **THEN** 更新拒绝接管该目录，且不删除或覆盖其内容

#### Scenario: Backup copy attempts self-update
- **WHEN** 运行于更新私有目录中的应用尝试自更新
- **THEN** 安装位置校验拒绝该副本作为正式安装目标

### Requirement: Preserve the installed application directory across upgrades

内置更新与 DMG 覆盖安装 SHALL 保持正式 ACECode.app 的路径与目录文件编号，校验候选应用名称和主程序名称，保留签名与回滚保障。系统 SHALL NOT 改写 Dock 或用户隐私设置。

#### Scenario: A pinned application is updated repeatedly
- **WHEN** 同一应用连续完成覆盖升级
- **THEN** 升级前的目录书签仍指向原位置且未过期，完整 Contents 来自新版本
- **AND** 正式及备份应用均名为 ACECode.app，候选的应用名称、显示名称和主程序名均为 ACECode

#### Scenario: Exchange or final validation fails
- **WHEN** 交换无法完成或正式位置复验失败
- **THEN** 保持原应用或反向交换恢复原内容，恢复失败时保留可恢复副本并报告其路径

#### Scenario: An old renamed backup starts an update
- **WHEN** 旧备份中运行的 daemon 所在 .app 名称包含旧版更新编号
- **THEN** 按应用安装位置校验拒绝更新，不向 Contents/MacOS 写入平铺 CLI 包
