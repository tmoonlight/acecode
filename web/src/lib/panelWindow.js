// 右侧详情面板「拉出」成独立系统窗口。
//
// 面板窗口是同一个应用的另一个页面(地址带 ace_panel=<主窗口编号>),有自己的渲染进程:
// 主窗口卡住或被重载时它不受牵连。两个页面只靠同源广播通道说话,这里是通道上的约定和
// 两端的状态机;页签等状态的搬运在 workbenchReplica.js。细节见
// docs/web-chat/panel-window.md。

import { isDesktopShell } from './desktopShellMode.js';
import { isAndroidApp } from './mobileShell.js';
import { PANEL_WINDOW_CHROME_QUERY_KEY, PANEL_WINDOW_MAC_HANDLER } from './panelWindowChrome.js';
import { PREVIEW_TAB_TYPES } from './previewTabs.js';

export const PANEL_WINDOW_QUERY_KEY = 'ace_panel';
export const PANEL_WINDOW_STORAGE_KEY = 'ace.panelWindow';
export const PANEL_WINDOW_HOST_STORAGE_KEY = 'ace.panelWindowHost';
export const PANEL_WINDOW_SIZE_STORAGE_KEY = 'acecode.panelWindow.size.v1';
export const PANEL_WINDOW_CHANNEL = 'acecode.panel-window.v1';
// 桌面壳在面板窗口被关掉后发给主页面 / 关掉之前发给面板页面的事件。
export const PANEL_WINDOW_CLOSED_EVENT = 'acecode:panel-window-closed';
export const PANEL_WINDOW_CLOSING_EVENT = 'acecode:panel-window-closing';
// 面板页面发给桌面壳的消息(Windows / Linux 走 chrome.webview,macOS 走 messageHandlers)。
export const PANEL_WINDOW_NATIVE_CLOSE = 'acecode:panel-window:close:v1';
export const PANEL_WINDOW_NATIVE_FOCUS = 'acecode:panel-window:focus:v1';
export { PANEL_WINDOW_MAC_HANDLER };

export const PANEL_WINDOW_DEFAULT_SIZE = Object.freeze({ width: 980, height: 760 });
const MIN_SIZE = Object.freeze({ width: 420, height: 320 });
const ID_PATTERN = /^[A-Za-z0-9_-]{6,64}$/;

// 窗口没开出来(被浏览器拦了、桌面壳不支持)多久算失败。
export const PANEL_WINDOW_OPEN_TIMEOUT_MS = 12000;
// 主窗口每隔这么久问一次面板窗口还在不在;连续这么多次问了都没有任何回音才当它没了。
// 数的是「问出去没人应的次数」,不是主窗口自己的钟走了多久:主页面卡住、电脑睡眠、页面
// 隐藏后定时器被降频时,回调晚到不等于对面没回应(按钟算会在唤醒的那一下把还开着的面板
// 窗口当成没了,面板在主窗口里又长出来一份)。
export const PANEL_WINDOW_PING_INTERVAL_MS = 2000;
export const PANEL_WINDOW_MISSED_PING_LIMIT = 4;
// 点名关掉过的面板窗口最多记这么多个(一次拉出一个,够用)。
const DISMISSED_PANEL_LIMIT = 32;
// 主页面离开(重载、切换工作区)后,面板窗口等它回来的时间;等不到就自己关掉。
export const PANEL_WINDOW_ORPHAN_GRACE_MS = 8000;
const HELLO_RETRY_MS = 700;

// 这些页签的内容是主窗口里的原生视图或主页面里的对话,换不了窗口,留在主窗口。
export const PANEL_WINDOW_HOST_TAB_TYPES = Object.freeze([
  PREVIEW_TAB_TYPES.SIMULATOR,
  PREVIEW_TAB_TYPES.SIDE_CHAT,
]);
// 内嵌浏览器页签:两个页面都拿得到桌面壳的内嵌浏览器时跟着面板走(桌面壳把原生视图挂到
// 面板窗口里),否则留在主窗口(旧桌面壳、普通浏览器)。是否跟着走在接上时商定(hello /
// welcome 里的 browser)。
export const PANEL_WINDOW_BROWSER_TAB_TYPE = PREVIEW_TAB_TYPES.BROWSER;
// 请求式的跨窗口动作(发送批注、编辑批注)等对面回复的上限。
export const PANEL_WINDOW_INTENT_TIMEOUT_MS = 120000;

export function newPanelWindowId(random = globalThis.crypto) {
  const id = random?.randomUUID?.();
  if (id) return id.replace(/-/g, '').slice(0, 24);
  return `${Date.now().toString(36)}${Math.random().toString(36).slice(2, 12)}`.padEnd(12, '0');
}

export function panelWindowHostIdFromSearch(search = '') {
  let id = '';
  try { id = new URLSearchParams(search || '').get(PANEL_WINDOW_QUERY_KEY) || ''; } catch { id = ''; }
  return ID_PATTERN.test(id) ? id : '';
}

function safeSessionStorage(win) {
  try { return win?.sessionStorage || null; } catch { return null; }
}

// 启动时调用一次(main.jsx,React 挂载之前):本页面是面板窗口时返回主窗口编号。
// 页面里别处会改写地址栏,所以第一次见到参数就记进 sessionStorage。
export function installPanelWindowFlag(win = typeof window !== 'undefined' ? window : undefined) {
  if (!win) return '';
  const storage = safeSessionStorage(win);
  let id = panelWindowHostIdFromSearch(win.location?.search || '');
  try {
    if (id) storage?.setItem(PANEL_WINDOW_STORAGE_KEY, id);
    else id = storage?.getItem(PANEL_WINDOW_STORAGE_KEY) || '';
  } catch { /* 存不进去时本次加载仍然有效 */ }
  id = ID_PATTERN.test(id) ? id : '';
  if (id) win.__ACECODE_PANEL_WINDOW__ = id;
  return id;
}

export function panelWindowHostId(win = typeof window !== 'undefined' ? window : undefined) {
  return typeof win?.__ACECODE_PANEL_WINDOW__ === 'string' ? win.__ACECODE_PANEL_WINDOW__ : '';
}

export function isPanelWindow(win = typeof window !== 'undefined' ? window : undefined) {
  return !!panelWindowHostId(win);
}

// 主页面自己的编号:存在 sessionStorage 里,重载后还是同一个,面板窗口才认得回来。
export function ensurePanelWindowHostId(win = typeof window !== 'undefined' ? window : undefined) {
  const storage = safeSessionStorage(win);
  let id = '';
  try { id = storage?.getItem(PANEL_WINDOW_HOST_STORAGE_KEY) || ''; } catch { id = ''; }
  if (ID_PATTERN.test(id)) return id;
  id = newPanelWindowId(win?.crypto);
  try { storage?.setItem(PANEL_WINDOW_HOST_STORAGE_KEY, id); } catch { /* 只影响重载后的重新接上 */ }
  return id;
}

// compat:主窗口是桌面版(或它的兼容模式)时,面板页面按兼容模式跑(本机动作走 daemon)。
export function panelWindowUrl({ origin = '', pathname = '/', hostId = '', compat = false } = {}) {
  if (!ID_PATTERN.test(hostId)) return '';
  // ace_panel_chrome:这份前端会自己画标题条,桌面壳可以把窗口建成没有系统标题栏的
  // (lib/panelWindowChrome.js)。
  const query = new URLSearchParams({ [PANEL_WINDOW_QUERY_KEY]: hostId, [PANEL_WINDOW_CHROME_QUERY_KEY]: '1' });
  if (compat) query.set('ace_webapp', '1');
  return `${origin}${pathname || '/'}?${query.toString()}`;
}

function clampSize(value, min, fallback) {
  const number = Math.round(Number(value));
  return Number.isFinite(number) && number >= min ? number : fallback;
}

export function normalizePanelWindowSize(size) {
  return {
    width: clampSize(size?.width, MIN_SIZE.width, PANEL_WINDOW_DEFAULT_SIZE.width),
    height: clampSize(size?.height, MIN_SIZE.height, PANEL_WINDOW_DEFAULT_SIZE.height),
  };
}

// noopener:新页面不和主页面共用渲染进程,也拿不到主页面的 sessionStorage。
// position:{ left, top },新窗口左上角的屏幕坐标(把页签拖到窗口外松手时给);不给时由
// 浏览器 / 桌面壳按平时的规则摆放。
export function panelWindowFeatures(size, position = null) {
  const { width, height } = normalizePanelWindowSize(size);
  const features = `popup=1,noopener=1,width=${width},height=${height}`;
  const left = Number(position?.left);
  const top = Number(position?.top);
  if (position == null || !Number.isFinite(left) || !Number.isFinite(top)) return features;
  return `${features},left=${Math.round(left)},top=${Math.round(top)}`;
}

export function panelWindowTarget(hostId) {
  return `acecode-panel-${hostId}`;
}

// 桌面壳要自己声明「会把这种 window.open 承接成独立窗口」才算支持:旧版桌面壳会把新窗口
// 交给系统浏览器(那边和主窗口不是同一份浏览器数据,通道不通),Linux 桌面壳只在用
// Chromium 显示界面时承接。
// 安卓 App 只有一个全屏页面。普通浏览器直接用浏览器自己的弹出窗口。
export function canOpenPanelWindow(win = typeof window !== 'undefined' ? window : undefined) {
  if (!win || isPanelWindow(win)) return false;
  if (typeof win.BroadcastChannel !== 'function' || typeof win.open !== 'function') return false;
  if (isAndroidApp(win.navigator?.userAgent || '')) return false;
  if (isDesktopShell(win)) return win.__ACECODE_PANEL_WINDOW_HOST__ === true;
  return true;
}

// 只有会话页能拉出去:新建任务页的面板状态挂在本窗口私有的草稿身份上,发出首条消息时
// 还要整份移交给新会话。
const TRANSIENT_REF_KEYS = [
  'resumePending', 'resumeFailed', 'restored', 'initialDraftText', 'messageOrdinal',
  'messagePosition', 'composerFeedback', 'active',
];

// 面板拉出后,这个页面的面板是不是归面板窗口(主窗口这边不再显示它)。
// 会话还在恢复时也算:那一小段时间面板窗口里显示不了它(panelWindowView 给空),但主窗口
// 不能因此把面板在自己这边再摆一份。按「面板窗口此刻显示不显示它」来判的话,面板拉出后每
// 点开一个要恢复的会话,主窗口右侧都会闪出一份只有浏览器页签的面板,恢复完又消失。
// 恢复失败的会话不算:面板窗口一直显示不了它,面板留在主窗口里才看得到。
export function panelWindowOwnsPanel(ref) {
  const sessionId = ref?.sessionId || ref?.id || '';
  if (!sessionId || ref.resumeFailed) return false;
  return !(ref.peer || ref.loop || ref.plugins || ref.expertComponents);
}

export function panelWindowView(ref) {
  if (!panelWindowOwnsPanel(ref) || ref.resumePending) return null;
  let view;
  try { view = JSON.parse(JSON.stringify(ref)); } catch { return null; }
  for (const key of TRANSIENT_REF_KEYS) delete view[key];
  return view;
}

// 面板窗口的标题(原生窗口的标题栏、任务栏、Alt+Tab 用的都是 document.title):
// 「ACECode会话 - 会话标题」,还没显示会话时只有前半段。会话标题由调用方给
// (sessionDisplayTitle 那一份),这里不推。
export function panelWindowDocumentTitle(sessionTitle = '') {
  const prefix = 'ACECode会话';
  const title = String(sessionTitle || '').replace(/\s+/g, ' ').trim();
  return title ? `${prefix} - ${title}` : prefix;
}

// 面板拉出后留在主窗口的页签类型;browser:浏览器页签是否跟着面板走。
export function panelWindowHostTabTypes({ browser = false } = {}) {
  return browser
    ? PANEL_WINDOW_HOST_TAB_TYPES
    : [PANEL_WINDOW_BROWSER_TAB_TYPE, ...PANEL_WINDOW_HOST_TAB_TYPES];
}

// role:'host' = 主窗口且面板已拉出;'panel' = 面板窗口;其它 = 没拉出,全部页签都在这里。
export function panelWindowTabs(tabs, role, { browser = false } = {}) {
  const list = Array.isArray(tabs) ? tabs : [];
  const hostTypes = panelWindowHostTabTypes({ browser });
  if (role === 'host') return list.filter((tab) => hostTypes.includes(tab?.type));
  if (role === 'panel') return list.filter((tab) => !hostTypes.includes(tab?.type));
  return list;
}

// 「当前页签」两个窗口共用一个记录,但各自只显示一部分页签:记录指向别的窗口的页签时,
// 本窗口停在自己上次显示的那个上,不跟着跳。
export function panelWindowActiveTab(tabs, sharedActive, lastKey = '') {
  const list = Array.isArray(tabs) ? tabs : [];
  if (sharedActive && list.some((tab) => tab.key === sharedActive.key)) {
    return list.find((tab) => tab.key === sharedActive.key);
  }
  return list.find((tab) => tab.key === lastKey) || list[0] || null;
}

function envelope(hostId, from, panelId, type, time, payload) {
  return { v: 1, host: hostId, from, panel: panelId, type, time, ...payload };
}

const realTimers = {
  set: (fn, ms) => setTimeout(fn, ms),
  clear: (id) => clearTimeout(id),
};

// 结果要能过广播通道(结构化克隆):只留 JSON 能表达的部分。
function intentResultValue(value) {
  if (value === undefined) return null;
  try { return JSON.parse(JSON.stringify(value)); } catch { return null; }
}

// 对面发来的动作。带 id 的是请求,处理完(可以是 Promise)把结果回过去。
function answerIntent(post, message, handler) {
  let result;
  try {
    result = handler(message.name, Array.isArray(message.args) ? message.args : []);
  } catch (error) {
    result = { ok: false, error: String(error?.message || error || '') };
  }
  if (!message.id) return;
  Promise.resolve(result).then(
    (value) => post('intentResult', { id: message.id, result: intentResultValue(value) }),
    (error) => post('intentResult', {
      id: message.id,
      result: { ok: false, error: String(error?.message || error || '') },
    }),
  );
}

// 本端发出、等对面回复的请求。
function createIntentRequests(timers) {
  const pending = new Map();
  let next = 0;
  return {
    start(timeoutMs = PANEL_WINDOW_INTENT_TIMEOUT_MS) {
      next += 1;
      const id = next;
      let finish;
      const promise = new Promise((resolve) => { finish = resolve; });
      const timer = timers.set(() => {
        if (pending.delete(id)) finish({ ok: false, error: '另一个窗口没有回应' });
      }, timeoutMs);
      pending.set(id, (result) => {
        timers.clear(timer);
        finish(result);
      });
      return { id, promise };
    },
    settle(id, result) {
      const done = pending.get(id);
      if (!done) return;
      pending.delete(id);
      done(result ?? null);
    },
    failAll() {
      const waiting = [...pending.values()];
      pending.clear();
      waiting.forEach((done) => done({ ok: false, error: '面板窗口已断开' }));
    },
  };
}

// 主窗口一端。channel:{ post(message), onMessage(handler) };replica:workbenchReplica。
export function createPanelWindowHost({
  hostId,
  channel,
  replica,
  openWindow,
  getToken = () => '',
  getAppearance = () => null,
  // 主页面自己拿得到桌面壳的内嵌浏览器:浏览器页签能不能跟着面板走的一半条件。
  browserCapable = false,
  onChange = () => {},
  onOpenFailed = () => {},
  onIntent = () => {},
  timers = realTimers,
}) {
  let status = 'docked';
  let panelId = '';
  let view = null;
  let owner = '';
  let browser = false;
  // 问出去之后还没听到任何回音的 ping 数;面板窗口说任何一句话都清零。
  let unanswered = 0;
  let openTimer = null;
  let pingTimer = null;
  // 已经点名关掉的面板窗口。主窗口把面板接回来之后,这个窗口不能还留在外面等着哪天又被
  // 接上(那样面板一会儿在里面一会儿在外面):它之后再出声也不接,报到就再点名关一次。
  const dismissed = new Set();
  const requests = createIntentRequests(timers);
  const post = (type, payload = {}) => channel.post(envelope(hostId, 'host', panelId, type, replica.time(), payload));
  const dismiss = (id) => {
    if (!id) return;
    dismissed.delete(id);
    dismissed.add(id);
    if (dismissed.size > DISMISSED_PANEL_LIMIT) dismissed.delete(dismissed.values().next().value);
    channel.post(envelope(hostId, 'host', id, 'close', replica.time(), {}));
  };
  const setStatus = (next) => {
    if (status === next) return;
    status = next;
    onChange(status);
  };
  const stopTimers = () => {
    if (openTimer !== null) timers.clear(openTimer);
    if (pingTimer !== null) timers.clear(pingTimer);
    openTimer = pingTimer = null;
  };
  const dockNow = () => {
    stopTimers();
    panelId = '';
    browser = false;
    replica.setOwner('');
    requests.failAll();
    setStatus('docked');
  };
  const schedulePing = () => {
    pingTimer = timers.set(() => {
      pingTimer = null;
      if (status !== 'attached') return;
      if (unanswered >= PANEL_WINDOW_MISSED_PING_LIMIT) {
        // 真的没回应了。先点名让它关掉(它要是只是卡住了,醒来读到这句就自己关),再把面板
        // 接回来:不留一个还开着、又没人管的面板窗口。
        dismiss(panelId);
        dockNow();
        return;
      }
      unanswered += 1;
      post('ping');
      schedulePing();
    }, PANEL_WINDOW_PING_INTERVAL_MS);
  };
  const attach = (id, panelBrowser) => {
    stopTimers();
    panelId = id;
    unanswered = 0;
    const nextBrowser = browserCapable === true && panelBrowser === true;
    const browserChanged = browser !== nextBrowser;
    browser = nextBrowser;
    replica.setOwner(view ? owner : '');
    if (status === 'attached' && browserChanged) onChange(status);
    setStatus('attached');
    post('welcome', {
      token: getToken() || '',
      view,
      appearance: getAppearance(),
      browser,
      snapshot: replica.snapshot(),
    });
    schedulePing();
  };

  channel.onMessage((message) => {
    if (message?.v !== 1 || message.host !== hostId || message.from !== 'panel' || !message.panel) return;
    replica.observeTime(message.time);
    if (message.type === 'hello') {
      // 只认一个面板窗口:后来的那个让它自己关掉;点名关掉过的又来报到(没关成)也一样。
      if (dismissed.has(message.panel) || (status === 'attached' && panelId !== message.panel)) {
        dismiss(message.panel);
        return;
      }
      attach(message.panel, message.browser);
      return;
    }
    if (message.panel !== panelId || status !== 'attached') {
      // 主页面不认识的面板窗口有了动静(主页面被换掉过、它还以为自己接着):让它重新报到。
      // 点名关掉过的不叫回来。
      if (status === 'docked' && message.type !== 'bye' && !dismissed.has(message.panel)) post('hello');
      return;
    }
    unanswered = 0;
    if (message.type === 'units') replica.receive(message.batch);
    else if (message.type === 'intent') answerIntent(post, message, onIntent);
    else if (message.type === 'intentResult') requests.settle(message.id, message.result);
    else if (message.type === 'bye') dockNow();
  });

  return {
    status: () => status,
    // 浏览器页签此刻是不是在面板窗口里。
    browser: () => status === 'attached' && browser,
    // 页面加载完先喊一声:主页面重载前拉出去的面板窗口还开着的话,会重新报到。
    start() { post('hello'); },
    // position:新窗口左上角放在哪(拖出页签时的落点),可不给。
    open(size, position = null) {
      if (status === 'attached') { post('focus'); return true; }
      if (status === 'opening') return true;
      if (openWindow(size, position) === false) return false;
      setStatus('opening');
      openTimer = timers.set(() => {
        openTimer = null;
        if (status !== 'opening') return;
        setStatus('docked');
        onOpenFailed();
      }, PANEL_WINDOW_OPEN_TIMEOUT_MS);
      return true;
    },
    dock() {
      if (status === 'docked') return;
      dismiss(panelId);
      dockNow();
    },
    focus() { if (status === 'attached') post('focus'); },
    // 桌面壳告知面板窗口已被关掉,或面板页面自己说要走。
    notifyClosed() { if (status !== 'docked') dockNow(); },
    setView(nextView, nextOwner) {
      view = nextView || null;
      owner = view ? (nextOwner || '') : '';
      if (status !== 'attached') return;
      replica.setOwner(owner);
      post('view', { view, snapshot: replica.snapshot() });
    },
    sendBatch(batch) { if (status === 'attached') post('units', { batch }); },
    sendAppearance(appearance) { if (status === 'attached') post('appearance', { appearance }); },
    // 要在面板窗口里做的动作(比如编辑那边浏览器页签里的批注),等它的结果。
    requestIntent(name, args, timeoutMs) {
      if (status !== 'attached') return Promise.resolve({ ok: false, error: '面板窗口已断开' });
      const request = requests.start(timeoutMs);
      post('intent', { name, args, id: request.id });
      return request.promise;
    },
    // 主页面要离开了(重载、切换工作区、关闭)。面板窗口会等一会儿看它回不回来。
    leave() {
      stopTimers();
      requests.failAll();
      post('bye');
    },
  };
}

// 面板窗口一端。
export function createPanelWindowClient({
  hostId,
  panelId,
  channel,
  replica,
  closeWindow = () => {},
  focusWindow = () => {},
  // 本页面拿得到桌面壳的内嵌浏览器(lib/panelAgentBrowserBridge.js),报到时告诉主窗口。
  browserCapable = false,
  onWelcome = () => {},
  onView = () => {},
  onAppearance = () => {},
  onIntent = () => {},
  onChange = () => {},
  timers = realTimers,
}) {
  let status = 'connecting';
  let helloTimer = null;
  let orphanTimer = null;
  let left = false;
  const requests = createIntentRequests(timers);
  const post = (type, payload = {}) => channel.post(envelope(hostId, 'panel', panelId, type, replica.time(), payload));
  const setStatus = (next) => {
    if (status === next) return;
    status = next;
    onChange(status);
  };
  const clearOrphan = () => {
    if (orphanTimer !== null) timers.clear(orphanTimer);
    orphanTimer = null;
  };
  const hello = () => {
    if (helloTimer !== null) timers.clear(helloTimer);
    helloTimer = null;
    if (left || status === 'attached') return;
    post('hello', { browser: browserCapable === true });
    helloTimer = timers.set(hello, HELLO_RETRY_MS);
  };
  const waitForHost = () => {
    clearOrphan();
    orphanTimer = timers.set(() => {
      orphanTimer = null;
      if (!left) closeWindow();
    }, PANEL_WINDOW_ORPHAN_GRACE_MS);
  };
  const applyView = (message) => {
    replica.receive(message.snapshot);
    replica.setOwner(message.snapshot?.owner || '');
    onView(message.view || null);
  };

  channel.onMessage((message) => {
    if (message?.v !== 1 || message.host !== hostId || message.from !== 'host') return;
    replica.observeTime(message.time);
    // 发给别的面板窗口的话不听(主窗口只认一个,多出来的会被点名关掉)。
    if (message.panel && message.panel !== panelId) return;
    if (message.type === 'hello') {
      // 主页面(重新)加载好了:重新报到,由它把当前内容再发一遍。
      clearOrphan();
      setStatus('connecting');
      hello();
      return;
    }
    if (message.type === 'bye') {
      requests.failAll();
      setStatus('connecting');
      waitForHost();
      return;
    }
    if (!message.panel) return;
    clearOrphan();
    if (message.type === 'welcome') {
      if (helloTimer !== null) timers.clear(helloTimer);
      helloTimer = null;
      onWelcome({
        token: message.token || '',
        appearance: message.appearance || null,
        browser: message.browser === true,
      });
      applyView(message);
      setStatus('attached');
    } else if (message.type === 'view') applyView(message);
    else if (message.type === 'units') replica.receive(message.batch);
    else if (message.type === 'appearance') onAppearance(message.appearance || null);
    else if (message.type === 'ping') post('pong');
    else if (message.type === 'focus') focusWindow();
    else if (message.type === 'intent') answerIntent(post, message, onIntent);
    else if (message.type === 'intentResult') requests.settle(message.id, message.result);
    else if (message.type === 'close') {
      // 主窗口点名让本窗口关掉。照样说一声再见:主窗口这时要是还把本窗口当成接着的,
      // 立刻把面板接回去,不用等到问不出回音。
      const alreadyLeft = left;
      left = true;
      if (helloTimer !== null) timers.clear(helloTimer);
      helloTimer = null;
      clearOrphan();
      requests.failAll();
      if (!alreadyLeft) post('bye');
      closeWindow();
    }
  });

  return {
    status: () => status,
    start() { hello(); },
    sendBatch(batch) { if (status === 'attached') post('units', { batch }); },
    // 面板里做的、要落到主窗口输入框上的动作(引用、批注)。
    sendIntent(name, args) {
      if (status !== 'attached') return false;
      post('intent', { name, args });
      return true;
    },
    // 同上,但要主窗口的处理结果(比如发送批注成没成)。
    requestIntent(name, args, timeoutMs) {
      if (left || status !== 'attached') return Promise.resolve({ ok: false, error: '没有连上主窗口' });
      const request = requests.start(timeoutMs);
      post('intent', { name, args, id: request.id });
      return request.promise;
    },
    // 窗口要关了(用户点了关闭、点了「放回主窗口」、页面被卸载):告诉主窗口把面板接回去。
    leave() {
      if (left) return;
      left = true;
      if (helloTimer !== null) timers.clear(helloTimer);
      clearOrphan();
      requests.failAll();
      post('bye');
    },
    dock() {
      this.leave();
      closeWindow();
    },
    // 只停下本对象(页面还在,比如开发时组件被重新挂载),不通知主窗口。
    stop() {
      left = true;
      if (helloTimer !== null) timers.clear(helloTimer);
      helloTimer = null;
      clearOrphan();
      requests.failAll();
    },
  };
}

// 面板页面关掉自己的窗口:桌面壳里页面不是脚本打开的,window.close() 不一定管用,
// 所以同时告诉桌面壳。
export function closePanelWindow(win = typeof window !== 'undefined' ? window : undefined) {
  try { win?.chrome?.webview?.postMessage?.(PANEL_WINDOW_NATIVE_CLOSE); } catch { /* 不在 WebView2 里 */ }
  try { win?.webkit?.messageHandlers?.[PANEL_WINDOW_MAC_HANDLER]?.postMessage?.('close'); } catch { /* 不在 WKWebView 里 */ }
  try { win?.close?.(); } catch { /* 浏览器不让关时留着 */ }
}

export function focusPanelWindow(win = typeof window !== 'undefined' ? window : undefined) {
  try { win?.chrome?.webview?.postMessage?.(PANEL_WINDOW_NATIVE_FOCUS); } catch { /* 同上 */ }
  try { win?.webkit?.messageHandlers?.[PANEL_WINDOW_MAC_HANDLER]?.postMessage?.('focus'); } catch { /* 同上 */ }
  try { win?.focus?.(); } catch { /* 浏览器不让抢焦点时不管 */ }
}

// 同源广播通道的薄封装;两端的状态机只认 post / onMessage,测试里换成假的。
export function openPanelWindowChannel(win = typeof window !== 'undefined' ? window : undefined) {
  const channel = new win.BroadcastChannel(PANEL_WINDOW_CHANNEL);
  return {
    post(message) {
      // 内容克隆不了(混进了函数之类)时丢掉这一条,不让调用方的状态更新跟着抛错。
      try { channel.postMessage(message); } catch { /* 丢掉 */ }
    },
    onMessage(handler) { channel.onmessage = (event) => handler(event.data); },
    close() { channel.close(); },
  };
}

// 面板窗口上次的内容区大小:下次拉出时照这个大小开。位置由系统 / 桌面壳决定。
export function readPanelWindowSize(storage = globalThis.localStorage) {
  try { return normalizePanelWindowSize(JSON.parse(storage?.getItem(PANEL_WINDOW_SIZE_STORAGE_KEY) || 'null')); }
  catch { return { ...PANEL_WINDOW_DEFAULT_SIZE }; }
}

export function writePanelWindowSize(size, storage = globalThis.localStorage) {
  try { storage?.setItem(PANEL_WINDOW_SIZE_STORAGE_KEY, JSON.stringify(normalizePanelWindowSize(size))); }
  catch { /* 记不住时下次用默认大小 */ }
}
