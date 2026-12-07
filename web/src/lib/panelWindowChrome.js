// 面板窗口自己画标题条(桌面壳把它建成没有系统标题栏的窗口时)。
//
// 页面与桌面壳之间这一段的约定:
//   - 主页面打开面板窗口的地址多带 ace_panel_chrome=1:这份前端会自己画标题条。
//     旧前端不带,桌面壳就保留系统标题栏(否则窗口上没有任何按钮)。
//   - 桌面壳照做之后,在面板页面的每个文档里注入
//     window.__ACECODE_PANEL_WINDOW_CHROME__ = 'windows' | 'macos'。没有这个标记
//     (旧桌面壳、普通浏览器的弹出窗口)时窗口还带着系统标题栏,页面不画自己的。
//   - 面板页面 → 桌面壳的窗口命令:Windows 经 chrome.webview.postMessage 发
//     "acecode:panel-window:<命令>:v1",macOS 经 messageHandlers.acecodePanelWindow 发
//     "<命令>"。命令见 PANEL_WINDOW_COMMANDS;缩放是 "resize:<方向>"。
//   - 桌面壳 → 面板页面:窗口最大化 / 全屏状态变化、或页面发 state 询问时,派发
//     acecode:panel-window-state,detail = { maximized, fullscreen }。
//
// macOS 保留系统的红绿灯(页签栏左边给它留位),右边只有「放回主窗口」;Windows 右边是
// 「放回主窗口」加最小化 / 最大化 / 关闭。原生一侧见 src/apps/desktop/panel_window_policy.hpp。

export const PANEL_WINDOW_CHROME_QUERY_KEY = 'ace_panel_chrome';
export const PANEL_WINDOW_STATE_EVENT = 'acecode:panel-window-state';
export const PANEL_WINDOW_MAC_HANDLER = 'acecodePanelWindow';

export const PANEL_WINDOW_COMMANDS = Object.freeze(['drag', 'minimize', 'toggle-maximize', 'state']);
export const PANEL_WINDOW_RESIZE_DIRECTIONS = Object.freeze([
  'top', 'bottom', 'left', 'right', 'top-left', 'top-right', 'bottom-left', 'bottom-right',
]);

// 桌面壳把这个面板窗口建成了无标题栏窗口:'windows' | 'macos';否则空串(页面不画标题条)。
export function panelWindowChromePlatform(win = typeof window !== 'undefined' ? window : undefined) {
  const platform = win?.__ACECODE_PANEL_WINDOW_CHROME__;
  return platform === 'windows' || platform === 'macos' ? platform : '';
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
