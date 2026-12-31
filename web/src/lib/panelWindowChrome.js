// 面板窗口自己画标题条(桌面壳把它建成没有系统标题栏的窗口时)。
//
// 页面与桌面壳之间这一段的约定:
//   - 主页面打开面板窗口的地址多带 ace_panel_chrome=1:这份前端会自己画标题条。
//     旧前端不带,桌面壳就保留系统标题栏(否则窗口上没有任何按钮)。
//   - 桌面壳照做之后,在面板页面的每个文档里注入
//     window.__ACECODE_PANEL_WINDOW_CHROME__ = 'windows' | 'macos' | 'linux'。没有这个标记
//     (旧桌面壳、普通浏览器的弹出窗口)时窗口还带着系统标题栏,页面不画自己的。
//   - 面板页面 → 桌面壳的窗口命令:Windows 经 chrome.webview.postMessage 发
//     "acecode:panel-window:<命令>:v1",macOS 经 messageHandlers.acecodePanelWindow 发
//     "<命令>"。命令见 PANEL_WINDOW_COMMANDS;缩放是 "resize:<方向>"。Linux 与 Windows
//     相同(chrome.webview 由桌面壳提供),只是拖动不靠 drag:鼠标按下时指针已归浏览器所有,
//     所以页面在鼠标移上去时就报出能拖的那一块(panelWindowDragArea),窗口边缘的缩放由外壳接。
//   - 桌面壳 → 面板页面:窗口最大化 / 全屏状态变化、或页面发 state 询问时,派发
//     acecode:panel-window-state,detail = { maximized, fullscreen }。
//
// macOS 保留系统的红绿灯(页签栏左边给它留位),右边只有「放回主窗口」;Windows 和 Linux
// 右边是「放回主窗口」加最小化 / 最大化 / 关闭。原生一侧见 src/apps/desktop/panel_window_policy.hpp。

export const PANEL_WINDOW_CHROME_QUERY_KEY = 'ace_panel_chrome';
export const PANEL_WINDOW_STATE_EVENT = 'acecode:panel-window-state';
export const PANEL_WINDOW_MAC_HANDLER = 'acecodePanelWindow';

export const PANEL_WINDOW_COMMANDS = Object.freeze(['drag', 'minimize', 'toggle-maximize', 'state']);
export const PANEL_WINDOW_RESIZE_DIRECTIONS = Object.freeze([
  'top', 'bottom', 'left', 'right', 'top-left', 'top-right', 'bottom-left', 'bottom-right',
]);

// 桌面壳把这个面板窗口建成了无标题栏窗口:平台名;否则空串(页面不画标题条)。
export function panelWindowChromePlatform(win = typeof window !== 'undefined' ? window : undefined) {
  const platform = win?.__ACECODE_PANEL_WINDOW_CHROME__;
  return ['windows', 'macos', 'linux'].includes(platform) ? platform : '';
}

// Linux:鼠标停在 target 上时,从标题条的哪一块按下去能拖窗口;不能拖时返回 null。与按下时
// 的规则(页签栏空白处、垫底的标题条)是同一套,interactive 是调用方对 target 的判断。
export function panelWindowDragArea(target, interactive = false) {
  if (interactive) return null;
  const strip = target?.closest?.('.ace-preview-details-tabs[data-window-chrome],.ace-panel-window-titlestrip');
  const bounds = strip?.getBoundingClientRect();
  if (!bounds || !(bounds.width > 0) || !(bounds.height > 0)) return null;
  return { left: bounds.left, top: bounds.top, width: bounds.width, height: bounds.height };
}

// Linux 桌面壳:系统不给没有标题栏的窗口画边框和阴影(窗口管理器不支持,或者没用显卡合成),
// 页面自己画一条边线,不然盖在同色的主窗口上看不出边界。
export function panelWindowNeedsOutline(win = typeof window !== 'undefined' ? window : undefined) {
  return win?.__ACECODE_PANEL_WINDOW_OUTLINE__ === true;
}

// 命令是否合法:白名单里的,或 "resize:<方向>"。拼错的一律不发,原生那边也只认这些。
export function isPanelWindowCommand(command) {
  if (PANEL_WINDOW_COMMANDS.includes(command)) return true;
  const text = String(command || '');
  return text.startsWith('resize:') && PANEL_WINDOW_RESIZE_DIRECTIONS.includes(text.slice('resize:'.length));
}

export function panelWindowNativeMessage(command) {
  return isPanelWindowCommand(command) ? `acecode:panel-window:${command}:v1` : '';
}

// 发一条窗口命令给桌面壳;返回有没有发出去(不在桌面壳里时两条路都不通)。
export function postPanelWindowCommand(command, win = typeof window !== 'undefined' ? window : undefined) {
  const message = panelWindowNativeMessage(command);
  if (!message || !win) return false;
  let sent = false;
  try {
    const webview = win.chrome?.webview;
    if (typeof webview?.postMessage === 'function') {
      webview.postMessage(message);
      sent = true;
    }
  } catch { /* 不在 WebView2 里 */ }
  try {
    const handler = win.webkit?.messageHandlers?.[PANEL_WINDOW_MAC_HANDLER];
    if (typeof handler?.postMessage === 'function') {
      handler.postMessage(command);
      sent = true;
    }
  } catch { /* 不在 WKWebView 里 */ }
  return sent;
}

export function normalizePanelWindowState(detail) {
  return { maximized: detail?.maximized === true, fullscreen: detail?.fullscreen === true };
}
