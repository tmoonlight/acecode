import assert from 'node:assert/strict';
import {
  PANEL_WINDOW_STATE_EVENT,
  isPanelWindowCommand,
  normalizePanelWindowState,
  panelWindowChromePlatform,
  panelWindowDragArea,
  panelWindowNeedsOutline,
  panelWindowNativeMessage,
  postPanelWindowCommand,
} from './panelWindowChrome.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

// 触发场景:面板页面启动时判断「窗口有没有系统标题栏」。桌面壳把窗口建成无标题栏后才注入标记;
//           旧桌面壳、普通浏览器的弹出窗口没有这个标记。
// 期望行为:只认三个平台名;没有标记或是别的值都当作还带着系统标题栏。
// 回归表现:窗口上有系统标题栏,页面又画了一排自己的窗口按钮(双标题栏)。
run('只有桌面壳注入了标记才画自己的标题条', () => {
  assert.equal(panelWindowChromePlatform({ __ACECODE_PANEL_WINDOW_CHROME__: 'windows' }), 'windows');
  assert.equal(panelWindowChromePlatform({ __ACECODE_PANEL_WINDOW_CHROME__: 'macos' }), 'macos');
  assert.equal(panelWindowChromePlatform({ __ACECODE_PANEL_WINDOW_CHROME__: true }), '');
  assert.equal(panelWindowChromePlatform({ __ACECODE_PANEL_WINDOW_CHROME__: 'linux' }), 'linux');
  assert.equal(panelWindowChromePlatform({ __ACECODE_PANEL_WINDOW_CHROME__: 'bsd' }), '');
  // 桌面壳承接了面板窗口、但没有去掉系统标题栏(旧版本)。
  assert.equal(panelWindowChromePlatform({ __ACECODE_PANEL_WINDOW_NATIVE__: true }), '');
  assert.equal(panelWindowChromePlatform({}), '');
  assert.equal(panelWindowChromePlatform(undefined), '');
});

// 触发场景:标题条上的拖动、双击、窗口按钮、缩放把手要给桌面壳发窗口命令。
// 期望行为:只发约定的那几条;缩放带方向,方向只认八个写法。拼错的不发(原生那边也不认)。
run('窗口命令只认约定的写法', () => {
  for (const command of ['drag', 'minimize', 'toggle-maximize', 'state', 'resize:top', 'resize:bottom-right']) {
    assert.equal(isPanelWindowCommand(command), true, command);
    assert.equal(panelWindowNativeMessage(command), `acecode:panel-window:${command}:v1`);
  }
  for (const command of ['', 'close', 'maximize', 'Drag', 'resize', 'resize:', 'resize:Top', 'resize:caption', null, undefined]) {
    assert.equal(isPanelWindowCommand(command), false, String(command));
    assert.equal(panelWindowNativeMessage(command), '');
  }
});

// 触发场景:同一条命令在 Windows(WebView2)和 macOS(WKWebView)上走不同的通道。
// 期望行为:Windows 发带前缀和版本号的字符串,macOS 发命令本身;两条路都不通(普通浏览器)时
//           返回 false,不抛错;非法命令哪条路都不发。
run('窗口命令按平台各走各的通道', () => {
  const windows = [];
  const win = { chrome: { webview: { postMessage: (message) => windows.push(message) } } };
  assert.equal(postPanelWindowCommand('drag', win), true);
  assert.equal(postPanelWindowCommand('resize:top-left', win), true);
  assert.deepEqual(windows, ['acecode:panel-window:drag:v1', 'acecode:panel-window:resize:top-left:v1']);

  const mac = [];
  const macWin = { webkit: { messageHandlers: { acecodePanelWindow: { postMessage: (message) => mac.push(message) } } } };
  assert.equal(postPanelWindowCommand('toggle-maximize', macWin), true);
  assert.deepEqual(mac, ['toggle-maximize']);

  assert.equal(postPanelWindowCommand('drag', {}), false);
  assert.equal(postPanelWindowCommand('drag', undefined), false);
  assert.equal(postPanelWindowCommand('nonsense', win), false);
  assert.equal(windows.length, 2);
  // 通道自己抛错(页面正在卸载)也不往外抛。
  const broken = { chrome: { webview: { postMessage: () => { throw new Error('gone'); } } } };
  assert.equal(postPanelWindowCommand('drag', broken), false);
});

// 触发场景:Linux 桌面壳里鼠标移到面板窗口的标题条上(按下之前就要知道能不能拖)。
// 期望行为:标题条的空白处报出整条标题条;页签、按钮、标题条以外的地方不能拖。
// 回归表现:按住页签栏空白处拖不动窗口,或者点页签变成了拖窗口。
run('Linux 上鼠标移到标题条空白处就报出能拖的那一块', () => {
  const strip = { getBoundingClientRect: () => ({ left: 0, top: 0, width: 900, height: 36 }) };
  const inStrip = { closest: (selector) => (selector.includes('.ace-preview-details-tabs[data-window-chrome]') ? strip : null) };
  assert.deepEqual(panelWindowDragArea(inStrip), { left: 0, top: 0, width: 900, height: 36 });
  assert.equal(panelWindowDragArea(inStrip, true), null);
  assert.equal(panelWindowDragArea({ closest: () => null }), null);
  assert.equal(panelWindowDragArea({ closest: () => ({ getBoundingClientRect: () => ({ left: 0, top: 0, width: 0, height: 0 }) }) }), null);
  assert.equal(panelWindowDragArea(null), null);
});

// 触发场景:Linux 上有的系统会给没有标题栏的窗口画边框和阴影(Deepin、GNOME),有的不画。
// 期望行为:只有桌面壳说系统不画时页面才画边线。
// 回归表现:Deepin 上系统边框旁边又多一条线,圆角处还断开。
run('系统不画窗框时才画边线', () => {
  assert.equal(panelWindowNeedsOutline({ __ACECODE_PANEL_WINDOW_OUTLINE__: true }), true);
  assert.equal(panelWindowNeedsOutline({ __ACECODE_PANEL_WINDOW_CHROME__: 'linux' }), false);
  assert.equal(panelWindowNeedsOutline(undefined), false);
});

// 触发场景:桌面壳推来窗口状态(最大化 / 全屏)。
// 期望行为:只有明确的 true 才算;缺字段、别的类型一律当作 false(还原图标、缩放把手照常显示)。
run('窗口状态只认明确的布尔值', () => {
  assert.equal(PANEL_WINDOW_STATE_EVENT, 'acecode:panel-window-state');
  assert.deepEqual(normalizePanelWindowState({ maximized: true, fullscreen: false }), { maximized: true, fullscreen: false });
  assert.deepEqual(normalizePanelWindowState({ maximized: 1, fullscreen: 'true' }), { maximized: false, fullscreen: false });
  assert.deepEqual(normalizePanelWindowState(null), { maximized: false, fullscreen: false });
});
