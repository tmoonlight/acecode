import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

// 详情面板拉出成独立窗口:几条容易被后来的改动悄悄改坏的结构约束。
// 行为本身由 panelWindow.test.js / workbenchReplica.test.js 和
// scripts/test-panel-window.mjs(真浏览器,两个页面)覆盖。

function source(relativePath) {
  return readFileSync(new URL(relativePath, import.meta.url), 'utf8').replace(/\r\n/g, '\n');
}

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const main = source('../main.jsx');
const root = source('../PanelWindowApp.jsx');
const app = source('../App.jsx');
const chat = source('../components/ChatView.jsx');
const details = source('../components/PreviewDetailsPanel.jsx');
const side = source('../components/SidePanel.jsx');
const panelWindow = source('./panelWindow.js');

// 场景:面板窗口加载应用入口。
// 期望:挂的是只有面板的小外壳,不是主界面换个模式 —— 主界面里有三十多个只该有一份的全局
// 副作用(通知、提示音、更新检查、权限请求、托盘…),在第二个窗口里再跑一遍就会重复。
run('the panel window mounts its own root instead of the main app', () => {
  assert.match(main, /const panelWindowHostId = installPanelWindowFlag\(\);/);
  assert.match(main, /panelWindowHostId \? <PanelWindowApp hostId=\{panelWindowHostId\} \/> : <App \/>/);
  assert.doesNotMatch(root, /from '\.\/App\.jsx'/);
  assert.doesNotMatch(root, /<(TopBar|Sidebar|ConsoleDock|SettingsPage|SearchPalette)\b/);
  // 预测消息要调模型:第二个窗口不能再请求一遍。
  assert.match(root, /followUpPrompts=\{false\}/);
});

// 场景:面板窗口里的 ChatView。
// 期望:对话区不挂载(不是藏起来)。回归:藏起来的对话区量不到尺寸,切换会话时滚动跟随
// 反复改状态,React 报「Maximum update depth exceeded」,整个窗口变成出错页。
run('the panel window does not mount the chat column', () => {
  assert.match(chat, /\{panelWindowOnly \? null : children \|\| homeContent \? \(/);
  assert.match(chat, /const summaryAvailable = !children && !!sid && panelWindowRole !== 'panel';/);
});

// 场景:面板拉出后,两个窗口各显示哪些页签、谁管内嵌浏览器和模拟器的页签。
// 期望:页签按窗口分开;面板窗口不对账浏览器 / 模拟器页签(它没有那些原生视图,按「一个都
// 没有」对账会把主窗口的页签清掉);多个页签一起关时只关本窗口显示的。
run('tabs are split between the two windows and native tabs stay with the host', () => {
  assert.match(chat, /panelWindowTabs\(allPreviewTabs, panelWindowRole\)/);
  assert.match(chat, /panelWindowActiveTab\(previewTabs, sharedActivePreview, lastOwnActivePreviewKeyRef\.current\)/);
  assert.match(chat, /if \(!browserSessionId \|\| !browserTabSessionId \|\| hostOwnsNativeTabs\) return;/);
  assert.match(chat, /if \(panelWindowRole && kind !== 'one'\) \{\s+return affected\.reduce\(/);
  assert.deepEqual(
    /PANEL_WINDOW_HOST_TAB_TYPES = Object\.freeze\(\[([\s\S]*?)\]\)/.exec(panelWindow)[1].match(/PREVIEW_TAB_TYPES\.\w+/g),
    ['PREVIEW_TAB_TYPES.BROWSER', 'PREVIEW_TAB_TYPES.SIMULATOR', 'PREVIEW_TAB_TYPES.SIDE_CHAT'],
  );
});

// 场景:面板拉出时终端页签换了窗口。
// 期望:主窗口断开自己留着的终端实例(只断连接,不结束终端)。回归:同一个终端两处各连
// 一次,互相抢窗口尺寸。
run('the host disconnects its terminal instances when the panel moves out', () => {
  assert.match(chat, /if \(panelWindowRole !== 'host'\) return;\s+for \(const tab of allPreviewTabs\) \{\s+if \(tab\.type === PREVIEW_TAB_TYPES\.TERMINAL && tab\.ptyId\) disposePreviewTerminal\(tab\.ptyId\);/);
});

// 场景:面板窗口里做的、要落到主窗口输入框上的动作(引用选中文字、加上下文、发到侧边聊天)。
// 期望:转给主窗口,而不是写进面板窗口里那个没有挂载的输入框。
run('composer-bound actions in the panel window are forwarded to the host', () => {
  assert.match(chat, /if \(panelWindowRoleRef\.current === 'panel'\) return panelWindowRef\.current\.sendIntent\('addBrowserContext', \[context\]\);/);
  assert.match(chat, /panelWindowRef\.current\.sendIntent\('pinSelectionContext', \[context\]\)/);
  assert.match(chat, /panelWindow\.sendIntent\('quoteIntoSideChat', \[text\]\)/);
  assert.match(chat, /setPanelWindowIntentHandler\?\.\(handlePanelWindowIntent\)/);
});

// 场景:主窗口里点文件链接时面板在别的窗口。
// 期望:主窗口这边不展开右侧(页签出现在那个窗口里);顶栏的右侧面板按钮改为把那个窗口
// 提到前面。
run('the host does not reveal its own panel for tabs that live in the panel window', () => {
  assert.equal(chat.split("if (panelWindowRoleRef.current === 'host') return;").length - 1, 4);
  assert.match(chat, /panelWindowTabs\(visiblePreviewTabs\(state, context\), 'host'\)\.length === 0\) \{\s+panelWindow\.focus\(\);\s+return true;/);
  assert.match(app, /const rightPanelPrefs = panelWindow\.attached \? \{ \.\.\.uiPrefs, sidePanelListCollapsed: true \} : uiPrefs;/);
  assert.match(app, /panelWindow=\{panelWindow\}/);
});

// 场景:按钮的位置。
// 期望:在列表按钮左边 —— 列表展开时在列表标题行上,列表收起时在详情面板的操作区里。
run('the pop-out button sits immediately left of the list toggle', () => {
  const sideButton = side.indexOf('<PanelWindowButton action={panelWindowAction}');
  const sideToggle = side.indexOf('className="ace-side-panel-collapse-btn ace-list-panel-toggle"');
  assert.ok(sideButton > 0 && sideButton < sideToggle);
  // 两者之间只有列表按钮自己的开头标签,没有别的按钮。
  assert.equal(side.slice(sideButton, sideToggle).split('<button').length - 1, 1);
  const detailsButton = details.indexOf('<PanelWindowButton action={panelWindowAction}');
  const detailsToggle = details.indexOf('className="ace-preview-details-action ace-list-panel-toggle"');
  assert.ok(detailsButton > 0 && detailsButton < detailsToggle);
  assert.equal(details.slice(detailsButton, detailsToggle).split('<button').length - 1, 1);
  // 列表展开时按钮只在列表标题行上出现一次。
  assert.match(chat, /panelWindowAction=\{sidePanelNavigationCollapsed \? panelWindowAction : null\}/);
});

// 场景:开面板窗口的方式。
// 期望:新页面不和主页面共用渲染进程(noopener);主页面卡死或被恢复逻辑结束时面板窗口不受
// 牵连。桌面壳要自己声明支持才显示按钮(旧版桌面壳会把新窗口交给系统浏览器)。
run('the panel window is opened as an independent page', () => {
  assert.match(panelWindow, /return `popup=1,noopener=1,width=\$\{width\},height=\$\{height\}`;/);
  assert.match(panelWindow, /if \(isDesktopShell\(win\)\) return win\.__ACECODE_PANEL_WINDOW_HOST__ === true;/);
  assert.doesNotMatch(panelWindow, /window\.opener|\.opener\b/);
});
