// 面板窗口里的内嵌浏览器桥。
//
// 详情面板拉出成面板窗口后,浏览器页签跟着过去(docs/web-chat/panel-window.md)。面板页面
// 没有桌面壳的完整 bridge:桌面壳只给它注入 __ACECODE_PANEL_AGENT_BROWSER__ 标记和一条
// 消息通道,这里把内嵌浏览器那一组 window.aceDesktop_agentBrowser* 定义成同名的转发
// 函数,其它代码照旧按主页面的方式调用。桌面壳把调用交给主窗口注册的同名 binding,并记下
// 调用来自哪个窗口:原生视图挂到最后一个要求显示它的窗口里。
// 消息约定见 src/apps/desktop/panel_window_bindings.hpp。

export const PANEL_AGENT_BROWSER_FLAG = '__ACECODE_PANEL_AGENT_BROWSER__';
export const PANEL_AGENT_BROWSER_CALL = 'acecode:panel-agent-browser:call:v1';
export const PANEL_AGENT_BROWSER_REPLY = 'acecode:panel-agent-browser:reply:v1';
export const PANEL_AGENT_BROWSER_MAC_HANDLER = 'acecodePanelAgentBrowser';
// 桌面壳没回音时放弃等待的上限;正常调用都在几毫秒内回来。
export const PANEL_AGENT_BROWSER_CALL_TIMEOUT_MS = 60000;

export const PANEL_AGENT_BROWSER_FUNCTIONS = Object.freeze([
  'aceDesktop_agentBrowserGetState',
  'aceDesktop_agentBrowserCreatePage',
  'aceDesktop_agentBrowserListPages',
  'aceDesktop_agentBrowserSelectPage',
  'aceDesktop_agentBrowserClosePage',
  'aceDesktop_agentBrowserSetLayout',
  'aceDesktop_agentBrowserNavigate',
  'aceDesktop_agentBrowserSetShared',
  'aceDesktop_agentBrowserGetConsoleLogs',
  'aceDesktop_agentBrowserGoBack',
  'aceDesktop_agentBrowserGoForward',
  'aceDesktop_agentBrowserReload',
  'aceDesktop_agentBrowserFocus',
  'aceDesktop_agentBrowserToggleElementSelection',
  'aceDesktop_agentBrowserToggleDevTools',
  'aceDesktop_agentBrowserHide',
  'aceDesktop_agentBrowserGetCookieMode',
  'aceDesktop_agentBrowserSetCookieMode',
  'aceDesktop_agentBrowserClearBrowsingData',
  'aceDesktop_agentBrowserAnnotationCommand',
  'aceDesktop_agentBrowserAnnotationScreenshot',
]);

function parseReply(raw) {
  if (raw && typeof raw === 'object') return raw;
  try { return JSON.parse(String(raw)); } catch { return null; }
}

// 各平台的通道:Windows / Linux 是 chrome.webview 的双向消息,macOS 是带回复的 messageHandlers。
function panelTransport(win) {
  const mac = win?.webkit?.messageHandlers?.[PANEL_AGENT_BROWSER_MAC_HANDLER];
  if (typeof mac?.postMessage === 'function') {
    return {
      send: (message) => Promise.resolve(mac.postMessage(message)).then(parseReply),
    };
  }
  const webview = win?.chrome?.webview;
  if (typeof webview?.postMessage === 'function' && typeof webview?.addEventListener === 'function') {
    const pending = new Map();
    webview.addEventListener('message', (event) => {
      const reply = parseReply(event?.data);
      if (reply?.type !== PANEL_AGENT_BROWSER_REPLY || !pending.has(reply.id)) return;
      const resolve = pending.get(reply.id);
      pending.delete(reply.id);
      resolve(reply);
    });
    return {
      send: (message, id) => new Promise((resolve) => {
        pending.set(id, resolve);
        webview.postMessage(message);
      }),
      forget: (id) => pending.delete(id),
    };
  }
  return null;
}

// 本页面是面板窗口、桌面壳给了标记与通道时,定义那组函数并返回 true。重复调用无副作用。
export function installPanelAgentBrowserBridge(win = globalThis.window, {
  timeoutMs = PANEL_AGENT_BROWSER_CALL_TIMEOUT_MS,
  timers = { set: (fn, ms) => setTimeout(fn, ms), clear: (id) => clearTimeout(id) },
} = {}) {
  if (!win || win[PANEL_AGENT_BROWSER_FLAG] !== true) return false;
  if (win.__aceAgentBrowserPanelBridgeInstalled) return true;
  const transport = panelTransport(win);
  if (!transport) return false;
  let nextId = 0;
  const call = (name, args) => {
    nextId += 1;
    const id = `b${nextId.toString(36)}`;
    const message = JSON.stringify({ type: PANEL_AGENT_BROWSER_CALL, id, name, args });
    let timer = null;
    const timeout = new Promise((resolve) => {
      timer = timers.set(() => {
        transport.forget?.(id);
        resolve({ ok: false, error: 'Agent Browser 桌面桥没有回应' });
      }, timeoutMs);
    });
    const reply = transport.send(message, id).then(
      (value) => (value?.type === PANEL_AGENT_BROWSER_REPLY && value.id === id
        ? value.result
        : { ok: false, error: 'Agent Browser 桌面桥回复无效' }),
      (error) => ({ ok: false, error: String(error?.message || error || 'Agent Browser 桌面桥不可用') }),
    );
    return Promise.race([reply, timeout]).finally(() => timers.clear(timer));
  };
  for (const name of PANEL_AGENT_BROWSER_FUNCTIONS) {
    win[name] = (...args) => call(name, args);
  }
  win.__aceAgentBrowserPanelBridgeInstalled = true;
  return true;
}
