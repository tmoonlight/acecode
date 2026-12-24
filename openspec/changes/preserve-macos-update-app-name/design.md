## Context

见 proposal.md。自更新在旧进程仍存活时移动整个应用；桌面重启为后续单独操作。主应用 `CFBundleName` / `CFBundleDisplayName` 已为 ACECode，但更新备份的实际文件名包含 UUID。Apple 文档说明显示名称可能采用实际文件名，TCC 还依赖 responsible code 归属；这里确认了不合适的命名代码，尚未确认用户机器的具体 TCC 归属。

参考：[Apple Display Names](https://developer.apple.com/library/archive/documentation/MacOSX/Conceptual/BPFileSystem/Articles/DisplayNames.html)、[On File System Permissions](https://developer.apple.com/forums/thread/678819)。前者说明文件名与显示名称关系，不作为特定 TCC 弹窗已复现的证据。

## Goals / Non-Goals

目标是更新各阶段始终保持应用叶子目录名 `ACECode.app`，且完整保留签名与故障恢复。范围仅为内置 macOS 自更新，不扩展为权限管理或安装器重构，不改变重启时机。

## Decisions

- 单次更新创建同卷私有目录 `.acecode-update-<UUID>`，其中 `staging/ACECode.app`、`previous/ACECode.app` 和 `failed/ACECode.app` 分别承载三个阶段。随机标识只进入外层目录。
- 在已有 portable bundle 模块中封装目录所有权；根目录独占创建，POSIX 权限为 0700，已有目录或符号链接拒绝接管。析构只删除自己创建的空目录，任何仍含应用的目录必须保留。
- 原有复制、信任验证、两步移动与回滚顺序保持。成功备份仍由现有返回值和诊断日志公开实际路径。
- 安装位置校验拒绝 `.acecode-update-*` 下的副本，避免保持名称后把备份当作正式安装再次升级。
- 不直接修改运行中应用的 plist；这会破坏封装签名。单纯改 `CFBundleDisplayName` 也无法消除实际文件名的 UUID。

## Risks / Trade-offs

- [TCC 名称选择受 macOS 版本和启动方式影响] → 源码和文件操作测试只证明名称与恢复约束；系统弹窗列为 Mac 实机待验，不能声称通过。
- [旧版本仍按旧逻辑升级] → 新逻辑随新版本运行后生效，旧版本执行的那次更新仍可能留下旧名字；正常退出并重新打开正式安装可结束旧进程。
- [回滚失败] → 只清理空容器，备份及失败副本保留，错误继续给出可恢复路径。

## Migration Plan

随常规版本发布，不在本任务发布或提交。不重命名或删除历史 `.ACECode-<UUID>.previous.app`；文档记录新旧两类备份。Mac 验收覆盖更新完成但未重启时触发文件权限、重启后申请及回滚故障。

## 后续修订：Dock 与权限申请者

macOS 26.3 临时目录中对签名应用副本测试，整包搬移、整包交换及 Foundation 替换均使原书签标为 stale；只交换 Contents 时目录文件编号不变，原书签无需更新。该结果说明了固定项可能失效的机制，不能证明所有用户的 Dock 或权限弹窗表现。见 [Apple NSURL 书签](https://developer.apple.com/documentation/foundation/nsurl?language=objc)。旧代码曾将运行中的应用改名为含 UUID 的 .app。当前桌面托管 daemon 直接启动，辅助程序的实际权限归属仍由系统判定。

下列决定取代先前的两步移动和三个槽位设计，并扩展到图形安装器的替换操作。

- 正式 ACECode.app 的路径及目录文件编号始终不变。同卷私有目录的 previous/ACECode.app 先承载已复验的候选，使用 Darwin RENAME_SWAP 一次交换两份真实目录的完整 Contents，旧程序、签名、票据与资源一起进入具名备份。图形安装器使用自己的私有 ACECode.app，成功后按现有策略清理。禁止直接改写正在运行的可执行文件。
- 完成交换后再次校验。失败则反向交换；恢复也失败时，保留两份应用并报告旧版路径。交换不可用或无权修改时保持原装应用，提示手动安装。首次安装仍直接移动已验证的整包。
- 新包的 CFBundleName、CFBundleDisplayName、CFBundleExecutable 均须为 ACECode。旧版带随机名称的 .app 仍被识别为应用布局，由位置检查拒绝，避免进入平铺 CLI 路径。不修改签名、权限、系统数据库或用户旧备份。
- 保留原有重启流程，升级后从启动时记录的正式路径启动。旧版本执行的升级仍使用旧逻辑。已经指向备份的 Dock 项需重新固定一次。权限弹窗在独立账号或虚拟机验证，不重置用户权限。
