# 侧栏展开 / 收起的过渡

左侧会话栏里会展开、收起的内容都用同一个组件 `web/src/components/SidebarReveal.jsx`：四个分区（置顶、任务、工作区、共享任务）、每个工作区的会话列表、定时任务等分组的子行、「展开显示 / 折叠显示」。高度用 180 毫秒从旧值过渡到新值。

## 规则

- **取得慢时先展开一行「加载中」**，取到后从那个高度接着展开，中途不停顿。文字晚 100 毫秒才淡入，本机很快取回来时看不到它闪一下。「展开显示」按钮在 150 毫秒内没取回来时换成「加载中」。
- **只在用户展开、收起时过渡**。`contentKey` 变了才放：工作区和任务列表按批（5 行）算，所以归档一行再补一行、来了新会话都当场到位。改成按行数算会让归档时正在看的位置跟着晃。
- **只改高度，不改透明度**。半透明会让文字临时丢掉 ClearType，结束时能看到字变粗一下。
- **平时不裁切**，只有过渡途中带 `data-revealing` 时才裁，拖动插入线和树的连线要画到框外。裁切用 `overflow: clip`，`hidden` 会被滚动定位带着滚。
- 收起时保留最后的内容并设 `inert`，放完才卸载；要从页面上找会话行的代码得跳过 `[inert]` 里的。
- 展开途中列表还没有最终高度。滚动定位用 `lib/sidebarReveal.js` 的 `afterSidebarReveals`（等放完）或 `settleSidebarReveals`（当场收尾，「定位未读任务」在用）。
- 不理会系统的「减少动态效果」：远程桌面会话里它总是开着。

## 改后要跑

`web/src/lib/sidebarReveal.test.js`（随 `pnpm test`），以及 `web/scripts/test-sidebar-session-tree.mjs` 与 `web/scripts/test-session-archive.mjs`（真浏览器，不在 `pnpm test` 里）。前者逐帧核对高度只朝一个方向走。
