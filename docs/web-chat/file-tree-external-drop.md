# 从系统把文件拖进右侧文件树

桌面版里,可以把资源管理器、访达或 Linux 文件管理器里的文件和文件夹拖进详情面板「文件」页签的文件树,
把它们复制进工作区。交互照 VS Code 资源管理器的外部拖入
(VS Code 仓库里 `vs/workbench/contrib/files/browser/views/explorerViewer.ts` 的 `FileDragAndDrop`,
同目录上一级 `fileImportExport.ts` 的 `ExternalFileImport`)。

## 落点

- 落在文件夹行上:放进这个文件夹。
- 落在文件行上:放进它所在的文件夹。
- 落在展开文件夹里的提示行上(「(空目录)」「加载中…」):放进这个文件夹。
- 落在列表空白处:放进工作区根目录。
- 悬停时目标文件夹连同展开的子项整块淡底,落到根目录时整棵树描一圈内边。
- 停在收起的文件夹行上 500 毫秒自动展开,可以一路拖进深层目录。
- 离开后 100 毫秒才清掉高亮,在相邻两行之间移动不闪。

规则只有一份:`web/src/lib/fileTreeExternalDrop.js::fileTreeExternalDropTargetFrom`,三个平台都用它。
树容器带 `data-file-tree-external-drop="true"`,每个文件夹行和它的子项包在带
`data-file-tree-drop-dir="<相对路径>"` 的元素里。

## 复制

按本机路径由 daemon 复制(`POST /api/files/import`,见 [daemon-api.md](../daemon-api.md)),
不经过网页搬文件内容,大文件和文件夹都一样。逻辑在 `src/base/workspace/file_import.cpp`:

- 目标里已有同名项时先不写,弹框一次问清全部冲突:「保留两者」(默认,Enter)、「覆盖」、「取消」。
  覆盖文件夹是合并:同名文件替换,其余保留,不删除任何已有内容;一个是文件一个是文件夹时不覆盖。
- 同一批里两个源同名,后一个自动编号,不会互相覆盖。
- 把工作区里的文件从资源管理器拖回原目录:选「覆盖」什么都不做,选「保留两者」复制一份带编号的。
- 文件夹拖进它自己或它的子目录会被拒绝(否则无限递归)。
- 文件夹里的符号链接 / 联接点不跟进去:能建同样的链接就建,建不了就跳过。
- 只拖进来一个文件时复制完直接打开它(VS Code `explorer.autoOpenDroppedFile` 的默认行为)。
- 复制中树底部显示「正在复制…」;失败的项列在同一位置,点关闭收起。没有取消按钮,大文件夹会等比较久。

## 各平台怎么拿到路径

| 平台 | 收到拖放的是 | 路径怎么来 | 认领依据 |
| --- | --- | --- | --- |
| Windows,新版 WebView2 | 树的 DOM `drop` 事件(dragover 要 `preventDefault`) | `postWindowsNativeFilesystemDrop` 把 File 交给桌面壳,桌面壳经 `window.__aceFileTreeAcceptFileDrop(paths)` 送回 | drop 时记下的落点,1.5 秒内有效、只用一次 |
| Windows,旧版运行时 | 原生 OLE 接收层 | 带松手坐标调 `__aceRouteNativeFileDrop` | 坐标命中的元素 |
| macOS | WKWebView 原生拖放(网页不能取消 dragover,否则原生层拿不到) | 带松手坐标调 `__aceRouteNativeFileDrop` | 坐标命中的元素 |
| Linux | 树的 DOM `drop` 事件 | `text/uri-list` 里的 `file://` | 事件目标 |

- Windows 新版 WebView2 的路径送回时不带坐标。桌面壳(`main.cpp` 的无坐标分支)先问树,树认领了就返回,不再交给
  控制台和输入框:它们凭悬停记录判断,而拖过输入框再到树上松手时那份记录可能还没过期。树只凭 drop 时记下的落点认领;
  页面上任何一次 drop 都先在捕获阶段清掉树上的旧落点,所以落在输入框上的那一批不会被树接走。
- 树的悬停事件阻止冒泡,外层「拖到这里添加到对话」的遮罩不会亮;drop 事件照常冒到 window,输入框「拖动结束就复位」的
  兜底能清掉拖动途中经过对话栏留下的遮罩。
- Windows 旧版运行时由路由合成悬停事件(`__aceRouteNativeFileDrag`),树照常高亮;路由把合成事件发在命中的那一行上。
  合成的 dragleave 不带 dataTransfer,所以离开时看树自己有没有悬停状态,而不看事件。
- **macOS 没有悬停高亮,也不会悬停展开**:原生层收到文件拖动时直接返回 Copy,网页收不到悬停事件(与输入框相同,见
  [macos-file-drop.md](../desktop-shell/macos-file-drop.md))。松手的落点仍按坐标算,拖到哪一行就进哪个文件夹;
  要放进收起的深层目录,先把它展开。
- 拖进来的东西没有本机文件(压缩包里的项目、邮件附件这类虚拟文件,或页面里的图片)时,显示「拿不到这些文件在本机的位置」。

## 不开放的地方

- 普通浏览器(包括远程访问):拿不到本机路径,树不接收拖放。
- 拉出去的面板窗口:桌面壳只把路径送回主窗口,树不接收拖放。
- daemon 端另外要求桌面版托管且请求来自本机,远程客户端一律 403。

## 验证

- `web/src/lib/fileTreeExternalDrop.test.js`:落点规则、Windows 认领、坐标路由、结果整理。
- `tests/workspace/file_import_test.cpp`:冲突三种处理、拖进自己、同位置、文件对文件夹、同批同名、中文名、链接。
- 系统级拖放没法在浏览器面板里自动化;改了这条链路后在 Windows / macOS / Linux 桌面版各实拖一次:
  文件夹行、文件行、空白处、收起的文件夹悬停展开、重名三种选择、拖进自己。
