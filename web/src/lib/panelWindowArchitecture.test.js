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
const hostHook = source('./usePanelWindowHost.js');
const chrome = source('../components/PanelWindowChrome.jsx');
const chromeProtocol = source('./panelWindowChrome.js');
const panelCss = source('../styles/panel-window.css');

// 场景:面板窗口加载应用入口。
// 期望:挂的是只有面板的小外壳,不是主界面换个模式 —— 主界面里有三十多个只该有一份的全局
// 副作用(通知、提示音、更新检查、权限请求、托盘…),在第二个窗口里再跑一遍就会重复。
run('the panel window mounts its own root instead of the main app', () => {
  assert.match(main, /const panelWindowHostId = showId \? '' : installPanelWindowFlag\(\);/);
  assert.match(main, /panelWindowHostId \? <PanelWindowApp hostId=\{panelWindowHostId\} \/> : <App \/>/);
  assert.doesNotMatch(root, /from '\.\/App\.jsx'/);
  assert.doesNotMatch(root, /<(TopBar|Sidebar|ConsoleDock|SettingsPage|SearchPalette)\b/);
  // 预测消息要调模型:第二个窗口不能再请求一遍。
  assert.match(root, /followUpPrompts=\{false\}/);
});

// 场景:先把详情面板拉出去,再开、关放映的观众窗口(桌面壳也用面板窗口的建法开它)。
// 期望:桌面壳报「某个窗口关了」时只认面板自己的编号,拉出去的面板不被当成没了收回主窗口。
run('closing another native window does not dock the panel', () => {
  const hook = source('./usePanelWindowHost.js');
  assert.match(hook, /const onClosed = \(event\) => \{ if \(!event\.detail\?\.id \|\| event\.detail\.id === hostId\) host\.notifyClosed\(\); \};/);
});

// 场景:面板窗口里的 ChatView。
// 期望:对话区不挂载(不是藏起来)。回归:藏起来的对话区量不到尺寸,切换会话时滚动跟随
// 反复改状态,React 报「Maximum update depth exceeded」,整个窗口变成出错页。
run('the panel window does not mount the chat column', () => {
  assert.match(chat, /\{panelWindowOnly \? null : children \|\| homeContent \? \(/);
  assert.match(chat, /const summaryAvailable = !children && !!sid && panelWindowRole !== 'panel';/);
});

// 场景:面板拉出后,两个窗口各显示哪些页签、谁管内嵌浏览器和模拟器的页签。
// 期望:页签按窗口分开(浏览器页签看商定结果);浏览器 / 模拟器页签记录只由主窗口对账
// (面板窗口按自己看到的列表对账会和主窗口互相改来改去);多个页签一起关时只关本窗口显示的。
run('tabs are split between the two windows and native tabs stay with the host', () => {
  assert.match(chat, /panelWindowTabs\(allPreviewTabs, panelWindowRole, \{ browser: panelWindowBrowser \}\)/);
  assert.match(chat, /const panelWindowBrowser = !!panelWindowRole && panelWindow\?\.browser === true;/);
  assert.match(chat, /panelWindowActiveTab\(previewTabs, sharedActivePreview, lastOwnActivePreviewKeyRef\.current\)/);
  assert.match(chat, /if \(!browserSessionId \|\| !browserTabSessionId \|\| hostOwnsNativeTabs\) return;/);
  assert.match(chat, /if \(panelWindowRole && kind !== 'one'\) \{\s+closed = affected\.reduce\(/);
  assert.deepEqual(
    /PANEL_WINDOW_HOST_TAB_TYPES = Object\.freeze\(\[([\s\S]*?)\]\)/.exec(panelWindow)[1].match(/PREVIEW_TAB_TYPES\.\w+/g),
    ['PREVIEW_TAB_TYPES.SIMULATOR', 'PREVIEW_TAB_TYPES.SIDE_CHAT'],
  );
  assert.match(panelWindow, /export const PANEL_WINDOW_BROWSER_TAB_TYPE = PREVIEW_TAB_TYPES\.BROWSER;/);
});

// 场景:浏览器页签跟着面板去了面板窗口。
// 期望:面板页面在挂载前装好内嵌浏览器转发,报到时报能力;重新接上时让浏览器页签把位置
// 再报一次(原生视图挂在最后报「显示」的窗口里);主窗口选中 Agent 新开的页时不展开自己的
// 右侧;批注的上报、发送、编辑都在两个窗口之间转(待发卡片和发送在主窗口,批注模式在面板
// 窗口的浏览器里)。
run('browser tabs follow the panel window when both pages have the native browser', () => {
  assert.match(main, /if \(panelWindowHostId\) installPanelAgentBrowserBridge\(\);/);
  assert.ok(main.indexOf('installPanelAgentBrowserBridge();') < main.indexOf('createRoot('));
  assert.match(root, /browserCapable: hasNativeAgentBrowser\(\),/);
  assert.match(root, /if \(welcome\.browser\) window\.dispatchEvent\(new Event\(NATIVE_SURFACE_RECLAIM_EVENT\)\);/);
  assert.match(root, /installAgentBrowserPageListener\(\);/);
  assert.match(source('./usePanelWindowHost.js'), /browserCapable: hasNativeAgentBrowser\(\),/);
  assert.match(source('../components/AgentBrowserPanel.jsx'),
    /window\.addEventListener\(NATIVE_SURFACE_RECLAIM_EVENT, onNativeSurfaceReclaim\);/);
  assert.match(chat, /if \(!\(panelWindowRoleRef\.current === 'host' && panelWindowRef\.current\?\.browser === true\)\) \{\s+onRevealPreviewPanel\?\.\(\);/);
  assert.match(chat, /registerAnnotationSubmitter\(sid, panelWindowRole === 'panel' \? submitAnnotationsInHost : submitWithAnnotations\)/);
  assert.match(chat, /sendIntent\?\.\('annotationObserve', \[sessionId, report\]\)/);
  assert.match(chat, /name === 'submitAnnotations' && typeof args\[0\] === 'string'\) return requestAnnotationSubmit\(args\[0\]\);/);
  assert.match(chat, /panelWindow\.requestIntent\('editAnnotation', \[record\]\)/);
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
  assert.equal(chat.split("if (panelWindowRoleRef.current === 'host') return;").length - 1, 5);
  assert.match(chat, /panelWindowTabs\(visiblePreviewTabs\(state, context\), 'host', \{ browser: panelWindowBrowser \}\)\.length === 0\) \{\s+panelWindow\.focus\(\);\s+return true;/);
  assert.match(app, /panelWindow=\{panelWindow\}/);
});

// 触发场景:面板拉出着,主窗口点开一个还要恢复运行时的会话;或者电脑睡眠后唤醒、主页面卡了一阵。
// 期望:面板始终只在一个地方。会话恢复期间它的面板仍归面板窗口(按页面是什么判,不按面板
// 窗口此刻显示不显示它);面板窗口还在不在按没人应的 ping 数判,不看主窗口自己的钟。
// 回归:两处任意一处改回去,主窗口右侧都会长出一份面板,而外面的面板窗口还开着。
run('the panel lives in exactly one window', () => {
  assert.match(hostHook, /const ownsPanel = panelWindowOwnsPanel\(activeRef\);/);
  assert.match(hostHook, /attached: status === 'attached' && ownsPanel,/);
  assert.doesNotMatch(hostHook, /attached: status === 'attached' && !!viewKey/);
  assert.match(panelWindow, /if \(unanswered >= PANEL_WINDOW_MISSED_PING_LIMIT\) \{/);
  assert.doesNotMatch(panelWindow, /Date\.now\(\)\s*-|timers\.now\(\)/);
  // 放弃一个面板窗口时先点名关掉它,再把面板接回来。
  assert.match(panelWindow, /dismiss\(panelId\);\s+dockNow\(\);/);
});

// 场景:按钮的位置。
// 期望:主窗口里在页签栏操作区第一个(最大化、隐藏、列表按钮的左边);面板窗口自己画标题条时由窗口外壳画在
// 最小化按钮左边,页签栏里不再出现;列表(文件树 / 变更列表)的头部没有这个按钮。
run('the pop-out button is first in the tab-bar actions, left of minimize in the panel window', () => {
  const actions = details.slice(details.indexOf('<div className="ace-preview-details-actions">'));
  const actionsBody = actions.indexOf('>') + 1;
  const button = actions.indexOf('<PanelWindowButton action={panelWindowAction}');
  assert.ok(button > actionsBody);
  // 这个按钮前面,操作区里没有别的按钮。
  assert.equal(actions.slice(actionsBody, button).split('<button').length - 1, 0);
  assert.doesNotMatch(side, /PanelWindowButton/);
  assert.match(chat, /panelWindowAction=\{panelWindowChrome \? null : panelWindowAction\}/);
  // 「放回主窗口」作为 WindowControls 的 children 传进去,WindowControls 把 children 画在最小化前面。
  assert.match(chrome, /<WindowControls[\s\S]*?>\s*<PanelWindowButton action=\{\{ kind: 'dock', onClick: onDock \}\}[^>]*\/>\s*<\/WindowControls>/);
  const windowControls = source('../components/WindowControls.jsx');
  const body = windowControls.slice(windowControls.indexOf('export function WindowControls('));
  assert.ok(body.indexOf('{children}') > 0 && body.indexOf('{children}') < body.indexOf('type="minimize"'));
});

// 场景:面板窗口右上角的窗口按钮与主窗口顶栏的长得不一样(曾是 46px 宽、贴满标题条高度的直角方块,
// 主窗口是 24px 高、圆角 7px 的小按钮),「放回主窗口」又是另一套样式。
// 期望:两边用同一个组件(WindowControls)、同一条样式(globals.css 的 .ace-window-control),
// 面板窗口的样式表只管位置,不再改按钮的尺寸、圆角、颜色;「放回主窗口」也套这条样式。
// 回归表现:浮窗的最小化 / 最大化 / 关闭是 Windows 原生标题栏那种大方块,和主窗口对不上。
run('the panel window reuses the main window controls instead of restyling them', () => {
  assert.match(chrome, /import \{ WindowControls, isInteractiveTarget \} from '\.\/WindowControls\.jsx';/);
  assert.doesNotMatch(chrome, /<WindowControl\s/);
  assert.match(chrome, /className="ace-window-control" size=\{14\}/);
  const panelRules = panelCss.replace(/\/\*[\s\S]*?\*\//g, '');
  assert.doesNotMatch(panelRules, /\.ace-window-control\b|\.ace-panel-window-control\b/);
  // 页签栏给按钮让的宽度跟着按钮的尺寸算,不手写像素。
  assert.match(panelCss, /--ace-panel-window-controls-width: calc\(var\(--ace-panel-window-control-count\) \* \(var\(--ace-topbar-control-size\) \* 1\.2 \+ 1px\)/);
});

// 场景:面板窗口没有系统标题栏(桌面壳按页面的要求建成无边框窗口),页签栏兼作标题条。
// 期望:
//   - 只有桌面壳注入了标记才画自己的窗口按钮(旧桌面壳、普通浏览器的弹出窗口还带着系统
//     标题栏,再画一份就成了双标题栏);打开窗口的地址带上「我会自己画」的标记,桌面壳据此
//     才去掉系统标题栏(旧前端不带,窗口上不会一个按钮都没有);
//   - 窗口按钮和没有页签栏时的拖动条挂在窗口外壳上:连接中、主窗口没开会话时没有页签栏,
//     窗口也得拖得动、关得掉;
//   - 页签栏右边留一段页签占不到的空隙拖动窗口,页签像浏览器那样一直压窄;
//   - 关闭按钮等同放回主窗口(与系统标题栏的关闭按钮一样),不直接销毁窗口。
// 回归表现:页签开多了铺满整条页签栏,窗口没有地方可以拖。
run('the frameless panel window draws its own title strip', () => {
  assert.match(chromeProtocol, /const platform = win\?\.__ACECODE_PANEL_WINDOW_CHROME__;/);
  assert.match(panelWindow, /\[PANEL_WINDOW_CHROME_QUERY_KEY\]: '1'/);
  assert.match(root, /<PanelWindowTitleStrip chrome=\{windowChrome\.chrome\} \/>/);
  assert.match(root, /<PanelWindowControls platform=\{windowChrome\.platform\} state=\{windowChrome\.state\} onDock=\{dockPanel\} \/>/);
  assert.match(chrome, /commands=\{\{ \.\.\.PANEL_WINDOW_COMMANDS, close: onDock \}\}/);
  assert.doesNotMatch(chrome, /closePanelWindow/);
  assert.match(details, /\{windowChrome && <div className="ace-preview-details-drag-gap" aria-hidden="true" \/>\}/);
  assert.match(details, /onMouseDown=\{windowChrome \? handleStripMouseDown : undefined\}/);
  assert.match(panelCss, /--ace-panel-window-drag-gap: 96px;/);
  assert.match(panelCss, /\.ace-panel-window-shell \.ace-preview-details-tab \{\s+min-width: 40px;/);
});

// 场景:开面板窗口的方式。
// 期望:新页面不和主页面共用渲染进程(noopener);主页面卡死或被恢复逻辑结束时面板窗口不受
// 牵连。桌面壳要自己声明支持才显示按钮(旧版桌面壳会把新窗口交给系统浏览器)。
run('the panel window is opened as an independent page', () => {
  assert.match(panelWindow, /const features = `popup=1,noopener=1,width=\$\{width\},height=\$\{height\}`;/);
  assert.match(panelWindow, /return `\$\{features\},left=/);
  assert.match(panelWindow, /if \(isDesktopShell\(win\)\) return win\.__ACECODE_PANEL_WINDOW_HOST__ === true;/);
  assert.doesNotMatch(panelWindow, /window\.opener|\.opener\b/);
});
