import assert from 'node:assert/strict';
import {
  PANEL_WINDOW_OPEN_TIMEOUT_MS,
  PANEL_WINDOW_INTENT_TIMEOUT_MS,
  PANEL_WINDOW_ORPHAN_GRACE_MS,
  PANEL_WINDOW_PING_INTERVAL_MS,
  PANEL_WINDOW_SILENCE_LIMIT_MS,
  canOpenPanelWindow,
  createPanelWindowClient,
  createPanelWindowHost,
  ensurePanelWindowHostId,
  installPanelWindowFlag,
  normalizePanelWindowSize,
  panelWindowActiveTab,
  panelWindowDocumentTitle,
  panelWindowFeatures,
  panelWindowHostIdFromSearch,
  panelWindowHostTabTypes,
  panelWindowTabs,
  panelWindowUrl,
  panelWindowView,
} from './panelWindow.js';
import { createSessionWorkbench } from './sessionWorkbench.js';
import { createWorkbenchReplica } from './workbenchReplica.js';

function memoryStorage(initial = {}) {
  const data = new Map(Object.entries(initial));
  return { getItem: (key) => (data.has(key) ? data.get(key) : null), setItem: (key, value) => data.set(key, String(value)) };
}

// ── 页面身份 ─────────────────────────────────────────────────────────────
// 场景:面板页面第一次加载时地址里带着主窗口编号;之后页面改写了地址栏再重载。
// 期望:第一次就记下来,地址里没有了也认得自己是面板窗口;编号不合规矩的不认。
{
  assert.equal(panelWindowHostIdFromSearch('?ace_panel=abc123XYZ_-'), 'abc123XYZ_-');
  assert.equal(panelWindowHostIdFromSearch('?ace_panel=ab'), '', '太短的编号不认');
  assert.equal(panelWindowHostIdFromSearch('?ace_panel=has space'), '');
  const sessionStorage = memoryStorage();
  const first = { location: { search: '?ace_panel=host000001&ace_webapp=1' }, sessionStorage };
  assert.equal(installPanelWindowFlag(first), 'host000001');
  const reloaded = { location: { search: '' }, sessionStorage };
  assert.equal(installPanelWindowFlag(reloaded), 'host000001');
  assert.equal(reloaded.__ACECODE_PANEL_WINDOW__, 'host000001');
  assert.equal(installPanelWindowFlag({ location: { search: '' }, sessionStorage: memoryStorage() }), '');
}

// 场景:主页面重载。期望:主窗口编号不变,还开着的面板窗口才能重新接上。
{
  const win = { sessionStorage: memoryStorage(), crypto: { randomUUID: () => '11111111-2222-3333-4444-555555555555' } };
  const id = ensurePanelWindowHostId(win);
  assert.match(id, /^[A-Za-z0-9_-]{6,64}$/);
  assert.equal(ensurePanelWindowHostId({ sessionStorage: win.sessionStorage, crypto: { randomUUID: () => 'other' } }), id);
}

// 场景:拼面板窗口的地址与窗口参数。
// 期望:同源、带编号和「自己画标题条」的标记;主窗口是桌面版时带兼容模式标记;尺寸不合理时退回默认值;
// 带 noopener(面板页面要有自己的渲染进程)。
{
  assert.equal(
    panelWindowUrl({ origin: 'http://127.0.0.1:5000', pathname: '/', hostId: 'host000001', compat: true }),
    'http://127.0.0.1:5000/?ace_panel=host000001&ace_panel_chrome=1&ace_webapp=1',
  );
  assert.equal(panelWindowUrl({ origin: 'http://h', hostId: 'host000001' }), 'http://h/?ace_panel=host000001&ace_panel_chrome=1');
  assert.equal(panelWindowUrl({ origin: 'http://h', hostId: 'x' }), '');
  assert.deepEqual(normalizePanelWindowSize({ width: 100, height: 'abc' }), { width: 980, height: 760 });
  assert.deepEqual(normalizePanelWindowSize({ width: 1200.4, height: 700 }), { width: 1200, height: 700 });
  assert.equal(panelWindowFeatures({ width: 1000, height: 600 }), 'popup=1,noopener=1,width=1000,height=600');
}

// 场景:哪些环境能拉出窗口。期望:面板窗口自己不能再拉;安卓 App 不能;桌面壳只有声明了
// 会承接面板窗口的才行(旧版桌面壳会把新窗口丢给系统浏览器,Linux 桌面壳不承接);
// 普通浏览器可以。
{
  const base = { BroadcastChannel: function BroadcastChannel() {}, open() {}, navigator: { userAgent: 'Mozilla' } };
  assert.equal(canOpenPanelWindow(base), true);
  assert.equal(canOpenPanelWindow({ ...base, __ACECODE_PANEL_WINDOW__: 'host000001' }), false);
  assert.equal(canOpenPanelWindow({ ...base, __ACECODE_DESKTOP_SHELL__: true, __ACECODE_OS__: 'linux' }), false);
  assert.equal(canOpenPanelWindow({ ...base, __ACECODE_DESKTOP_SHELL__: true, __ACECODE_OS__: 'windows' }), false);
  assert.equal(canOpenPanelWindow({
    ...base, __ACECODE_DESKTOP_SHELL__: true, __ACECODE_OS__: 'windows', __ACECODE_PANEL_WINDOW_HOST__: true,
  }), true);
  assert.equal(canOpenPanelWindow({ ...base, navigator: { userAgent: 'Mozilla ACECodeAndroid/1.0' } }), false);
  assert.equal(canOpenPanelWindow({ ...base, BroadcastChannel: undefined }), false);
}

// 场景:主窗口当前页面是什么时,面板窗口该显示什么。
// 期望:只有已经打开好的会话才给;会话还在恢复、新建任务页、共享任务页等都不给;
// 只在跳转那一下有用的字段不带过去。
{
  assert.equal(panelWindowView(null), null);
  assert.equal(panelWindowView({ workspaceHash: 'w' }), null, '新建任务页不拉出');
  assert.equal(panelWindowView({ sessionId: 's1', resumePending: true }), null);
  assert.equal(panelWindowView({ peer: { id: 'p' }, sessionId: 's1' }), null);
  assert.deepEqual(
    panelWindowView({ sessionId: 's1', workspaceHash: 'w', cwd: '/repo', messageOrdinal: 4, restored: true, worktree: { path: '/wt' } }),
    { sessionId: 's1', workspaceHash: 'w', cwd: '/repo', worktree: { path: '/wt' } },
  );
}

// 场景:面板窗口的标题(原生窗口的标题栏、任务栏都跟着它)。
// 期望:「ACECode会话 - 会话标题」;会话标题为空、全是空白时只显示「ACECode会话」;
// 标题里的换行、连续空白折成一个空格,不让标题栏出现断行。
{
  assert.equal(panelWindowDocumentTitle('修复登录页白屏'), 'ACECode会话 - 修复登录页白屏');
  assert.equal(panelWindowDocumentTitle(''), 'ACECode会话');
  assert.equal(panelWindowDocumentTitle('   '), 'ACECode会话');
  assert.equal(panelWindowDocumentTitle(undefined), 'ACECode会话');
  assert.equal(panelWindowDocumentTitle(['  两行', '  标题 '].join(String.fromCharCode(10))), 'ACECode会话 - 两行 标题');
}

// 场景:面板拉出后两个窗口各显示哪些页签。
// 期望:模拟器、侧边聊天留在主窗口;浏览器在两边都拿得到桌面壳的内嵌浏览器时跟去面板
// 窗口,否则(旧桌面壳、普通浏览器)留在主窗口;其余在面板窗口;没拉出时不分。
{
  const tabs = [
    { key: 'f', type: 'file' }, { key: 'b', type: 'browser' }, { key: 't', type: 'terminal' },
    { key: 's', type: 'side-chat' }, { key: 'i', type: 'ios-simulator' }, { key: 'g', type: 'git-changes' },
  ];
  assert.deepEqual(panelWindowTabs(tabs, 'host').map((tab) => tab.key), ['b', 's', 'i']);
  assert.deepEqual(panelWindowTabs(tabs, 'panel').map((tab) => tab.key), ['f', 't', 'g']);
  assert.deepEqual(panelWindowTabs(tabs, 'host', { browser: true }).map((tab) => tab.key), ['s', 'i']);
  assert.deepEqual(panelWindowTabs(tabs, 'panel', { browser: true }).map((tab) => tab.key), ['f', 'b', 't', 'g']);
  assert.deepEqual(panelWindowHostTabTypes({ browser: true }), ['ios-simulator', 'side-chat']);
  assert.ok(panelWindowHostTabTypes().includes('browser'));
  assert.equal(panelWindowTabs(tabs, '').length, 6);
  assert.equal(panelWindowTabs(tabs, '', { browser: true }).length, 6);
  // 共用的「当前页签」指向别的窗口的页签时,停在自己上次显示的那个。
  const panelTabs = panelWindowTabs(tabs, 'panel');
  assert.equal(panelWindowActiveTab(panelTabs, tabs[2], 'f').key, 't');
  assert.equal(panelWindowActiveTab(panelTabs, tabs[1], 'g').key, 'g');
  assert.equal(panelWindowActiveTab(panelTabs, tabs[1], 'gone').key, 'f');
  assert.equal(panelWindowActiveTab([], tabs[1], 'f'), null);
}

// ── 两端的状态机 ─────────────────────────────────────────────────────────
function fakeTimers() {
  let now = 0;
  let seq = 0;
  const pending = new Map();
  return {
    api: {
      set: (fn, ms) => { seq += 1; pending.set(seq, { fn, at: now + ms }); return seq; },
      clear: (id) => pending.delete(id),
      now: () => now,
    },
    // 一步一步走:每步只触发到点的定时器(定时器里再定的照常排队)。
    advance(ms, step = 100) {
      const end = now + ms;
      while (now < end) {
        now = Math.min(end, now + step);
        for (const [id, timer] of [...pending]) {
          if (timer.at <= now && pending.delete(id)) timer.fn();
        }
      }
    },
  };
}

// 同一个通道上的若干页面:post 立即送达除自己以外的所有人(BroadcastChannel 的语义)。
function fakeBus() {
  const pages = [];
  return {
    join() {
      const page = { handler: null, open: true };
      pages.push(page);
      return {
        post: (message) => {
          const copy = structuredClone(message);
          for (const other of pages) if (other !== page && other.open) other.handler?.(copy);
        },
        onMessage: (handler) => { page.handler = handler; },
        close: () => { page.open = false; },
      };
    },
  };
}

function scenario({ hostBrowser = false, panelBrowser = false, hostIntent = null, panelIntent = null } = {}) {
  const clock = fakeTimers();
  const bus = fakeBus();
  const log = {
    hostStatus: [], openFailed: 0, opened: 0, intents: [], panelIntents: [], views: [], closed: 0, focused: 0, welcome: [],
  };
  const hostStore = createSessionWorkbench({});
  const makeHost = (writer = 'host') => {
    const channel = bus.join();
    let host;
    const replica = createWorkbenchReplica({
      store: hostStore, writer, role: 'host', send: (batch) => host.sendBatch(batch),
    });
    host = createPanelWindowHost({
      hostId: 'host000001',
      channel,
      replica,
      openWindow: () => { log.opened += 1; },
      getToken: () => 'secret',
      getAppearance: () => ({ theme: 'dark' }),
      browserCapable: hostBrowser,
      onChange: (status) => log.hostStatus.push(status),
      onOpenFailed: () => { log.openFailed += 1; },
      onIntent: (name, args) => {
        log.intents.push([name, args]);
        return hostIntent?.(name, args);
      },
      timers: clock.api,
    });
    return { host, replica, channel };
  };
  const makePanel = (panelId = 'panel-1') => {
    const channel = bus.join();
    const store = createSessionWorkbench({});
    let client;
    const replica = createWorkbenchReplica({
      store, writer: panelId, role: 'panel', send: (batch) => client.sendBatch(batch),
    });
    client = createPanelWindowClient({
      hostId: 'host000001',
      panelId,
      channel,
      replica,
      closeWindow: () => { log.closed += 1; channel.close(); },
      focusWindow: () => { log.focused += 1; },
      browserCapable: panelBrowser,
      onWelcome: (welcome) => log.welcome.push(welcome),
      onView: (view) => log.views.push(view),
      onIntent: (name, args) => {
        log.panelIntents.push([name, args]);
        return panelIntent?.(name, args);
      },
      timers: clock.api,
    });
    return { client, store, replica, channel };
  };
  return { clock, log, hostStore, makeHost, makePanel };
}

const OWNER = 'session:s1';
const VIEW = { sessionId: 's1', workspaceHash: 'w' };

// 场景:主窗口点了拉出,新页面加载好后报到。
// 期望:主窗口变成「已拉出」;面板窗口拿到令牌、外观、当前会话和页签;之后两边的页签
// 状态互相同步。
{
  const { clock, log, hostStore, makeHost, makePanel } = scenario();
  const { host } = makeHost();
  hostStore.set(OWNER, 'previews', { fileTabsByView: { v: [{ key: 'f1' }] } });
  host.start();
  host.setView(VIEW, OWNER);
  assert.equal(host.open({ width: 900, height: 700 }), true);
  assert.equal(host.status(), 'opening');
  assert.equal(log.opened, 1);
  assert.equal(host.open(), true, '还在打开时再点一次不会开第二个窗口');
  assert.equal(log.opened, 1);

  const { client, store } = makePanel();
  client.start();
  assert.equal(host.status(), 'attached');
  assert.equal(client.status(), 'attached');
  assert.deepEqual(log.welcome, [{ token: 'secret', appearance: { theme: 'dark' }, browser: false }]);
  assert.equal(host.browser(), false, '默认浏览器页签留在主窗口');
  assert.deepEqual(log.views, [VIEW]);
  assert.deepEqual(store.get(OWNER, 'previews'), { fileTabsByView: { v: [{ key: 'f1' }] } });

  // 主窗口里打开文件 → 面板窗口出现;面板窗口里关掉 → 主窗口的记录跟着没。
  hostStore.set(OWNER, 'previews', (state) => ({ fileTabsByView: { v: [...state.fileTabsByView.v, { key: 'f2' }] } }));
  assert.equal(store.get(OWNER, 'previews').fileTabsByView.v.length, 2);
  store.set(OWNER, 'previews', () => ({ fileTabsByView: { v: [{ key: 'f2' }] } }));
  assert.deepEqual(hostStore.get(OWNER, 'previews').fileTabsByView.v, [{ key: 'f2' }]);

  // 已拉出时再点主窗口的按钮:把面板窗口提到前面,不再开新的。
  host.open();
  assert.equal(log.opened, 1);
  assert.equal(log.focused, 1);

  // 面板里引用选中文字 → 落到主窗口。
  assert.equal(client.sendIntent('pinSelectionContext', [{ text: 'hi' }]), true);
  assert.deepEqual(log.intents, [['pinSelectionContext', [{ text: 'hi' }]]]);

  // 主窗口切到另一个会话 → 面板窗口跟着切;切到没有面板的页面 → 面板窗口收到空视图。
  hostStore.set('session:s2', 'previews', { fileTabsByView: { v2: [{ key: 'x' }] } });
  host.setView({ sessionId: 's2' }, 'session:s2');
  assert.deepEqual(log.views.at(-1), { sessionId: 's2' });
  assert.deepEqual(store.get('session:s2', 'previews'), { fileTabsByView: { v2: [{ key: 'x' }] } });
  host.setView(null, '');
  assert.equal(log.views.at(-1), null);

  // 心跳照常时一直保持已拉出。
  clock.advance(PANEL_WINDOW_SILENCE_LIMIT_MS * 3);
  assert.equal(host.status(), 'attached');

  // 面板窗口里点「放回主窗口」→ 主窗口接回面板,窗口关掉。
  client.dock();
  assert.equal(host.status(), 'docked');
  assert.equal(log.closed, 1);
  // 放回之后主窗口的写入不再往外发(没有接收方)。
  hostStore.set(OWNER, 'previews', () => ({ fileTabsByView: { v: [] } }));
}

// 场景:窗口没开出来(被浏览器拦了)。期望:到时间后回到未拉出,并报告一次失败。
{
  const { clock, log, makeHost } = scenario();
  const { host } = makeHost();
  host.setView(VIEW, OWNER);
  host.open();
  clock.advance(PANEL_WINDOW_OPEN_TIMEOUT_MS + 200);
  assert.equal(host.status(), 'docked');
  assert.equal(log.openFailed, 1);
}

// 场景:主窗口点「放回」。期望:面板窗口被点名关掉,主窗口立刻回到未拉出。
{
  const { log, makeHost, makePanel } = scenario();
  const { host } = makeHost();
  host.setView(VIEW, OWNER);
  host.open();
  makePanel().client.start();
  host.dock();
  assert.equal(host.status(), 'docked');
  assert.equal(log.closed, 1);
}

// 触发场景:面板窗口被直接结束(没来得及说再见),主窗口还以为它在。
// 期望:连续一段时间没有回音后,主窗口自己把面板接回来,不会一直空着右侧。
{
  const { clock, makeHost, makePanel } = scenario();
  const { host } = makeHost();
  host.setView(VIEW, OWNER);
  host.open();
  const { channel } = makePanel();
  // 报到之后立刻消失。
  const panel = makePanel('panel-2');
  panel.channel.close();
  channel.close();
  assert.equal(host.status(), 'opening');
  const { client, channel: live } = makePanel('panel-3');
  client.start();
  assert.equal(host.status(), 'attached');
  live.close();
  clock.advance(PANEL_WINDOW_SILENCE_LIMIT_MS + PANEL_WINDOW_PING_INTERVAL_MS * 2);
  assert.equal(host.status(), 'docked');
}

// 场景:桌面壳直接告知面板窗口已关闭。期望:立即接回,不等心跳。
{
  const { makeHost, makePanel } = scenario();
  const { host } = makeHost();
  host.setView(VIEW, OWNER);
  host.open();
  makePanel().client.start();
  host.notifyClosed();
  assert.equal(host.status(), 'docked');
}

// 场景:已经有一个面板窗口,又来一个报到(比如用户手动复制了地址)。
// 期望:后来的被点名关掉,原来的不受影响。
{
  const { log, makeHost, makePanel } = scenario();
  const { host } = makeHost();
  host.setView(VIEW, OWNER);
  host.open();
  const first = makePanel('panel-1');
  first.client.start();
  const second = makePanel('panel-2');
  second.client.start();
  assert.equal(log.closed, 1);
  assert.equal(first.client.status(), 'attached');
  assert.equal(second.client.status(), 'connecting');
  assert.equal(host.status(), 'attached');
}

// 触发场景:主页面重载(自动恢复、用户刷新)。面板窗口有自己的渲染进程,还开着。
// 期望:主页面离开时面板窗口不立刻关;主页面回来喊一声,面板窗口重新报到,主窗口又回到
// 「已拉出」。
{
  const { clock, log, makeHost, makePanel } = scenario();
  const first = makeHost('host-a');
  first.host.setView(VIEW, OWNER);
  first.host.open();
  const { client } = makePanel();
  client.start();
  first.host.leave();
  first.channel.close();
  assert.equal(client.status(), 'connecting');
  clock.advance(PANEL_WINDOW_ORPHAN_GRACE_MS / 2);
  assert.equal(log.closed, 0);

  const second = makeHost('host-b');
  second.host.setView(VIEW, OWNER);
  second.host.start();
  assert.equal(second.host.status(), 'attached');
  assert.equal(client.status(), 'attached');
  clock.advance(PANEL_WINDOW_ORPHAN_GRACE_MS * 2);
  assert.equal(log.closed, 0, '主页面回来了,面板窗口不该再自己关掉');
}

// 触发场景:主页面跳去了另一个工作区(另一个端口),这个通道上再也不会有主窗口。
// 期望:面板窗口等一会儿没人回来就自己关掉,不留一个没人管的窗口。
{
  const { clock, log, makeHost, makePanel } = scenario();
  const { host, channel } = makeHost();
  host.setView(VIEW, OWNER);
  host.open();
  makePanel().client.start();
  host.leave();
  channel.close();
  clock.advance(PANEL_WINDOW_ORPHAN_GRACE_MS + 200);
  assert.equal(log.closed, 1);
}

// 场景:主窗口和面板页面都拿得到桌面壳的内嵌浏览器(桌面壳给面板页面装了转发)。
// 期望:接上时商定浏览器页签跟去面板窗口;任何一边拿不到时都留在主窗口;放回之后不再算。
{
  const both = scenario({ hostBrowser: true, panelBrowser: true });
  const { host } = both.makeHost();
  host.setView(VIEW, OWNER);
  host.open();
  both.makePanel().client.start();
  assert.equal(both.log.welcome[0].browser, true);
  assert.equal(host.browser(), true);
  host.dock();
  assert.equal(host.browser(), false);

  for (const options of [{ hostBrowser: true }, { panelBrowser: true }]) {
    const one = scenario(options);
    const side = one.makeHost();
    side.host.setView(VIEW, OWNER);
    side.host.open();
    one.makePanel().client.start();
    assert.equal(one.log.welcome[0].browser, false);
    assert.equal(side.host.browser(), false);
  }
}

// 触发场景:面板页面重新加载后换了能力(比如桌面壳升级后才有转发),又来报到。
// 期望:主窗口照新的能力重新商定,并通知一次变化(浏览器页签要换窗口显示)。
{
  const { log, makeHost, makePanel } = scenario({ hostBrowser: true });
  const { host } = makeHost();
  host.setView(VIEW, OWNER);
  host.open();
  const panel = makePanel();
  panel.client.start();
  assert.equal(host.browser(), false);
  const changes = log.hostStatus.length;
  const { client } = createReconnectingPanel(panel, true);
  client.start();
  assert.equal(host.browser(), true);
  assert.equal(log.hostStatus.length, changes + 1);
  assert.equal(log.hostStatus.at(-1), 'attached');
}

// 同一个面板编号、同一个通道上重新报到(页面重新加载)。
function createReconnectingPanel(previous, browserCapable) {
  previous.client.stop();
  const store = createSessionWorkbench({});
  let client;
  const replica = createWorkbenchReplica({
    store, writer: 'panel-1b', role: 'panel', send: (batch) => client.sendBatch(batch),
  });
  client = createPanelWindowClient({
    hostId: 'host000001',
    panelId: 'panel-1',
    channel: previous.channel,
    replica,
    browserCapable,
  });
  return { client };
}

// 场景:浏览器页签在面板窗口里,页内工具栏点了「发送批注」(发送在主窗口的输入框那里);
// 主窗口的待发卡片点了编辑(批注模式在面板窗口的浏览器里)。
// 期望:请求带着结果回来(也可以是 Promise);对面没有处理时回 null;对面断开时等着的
// 请求立刻以失败结束;对面一直不回时到时间结束。
{
  const { clock, makeHost, makePanel } = scenario({
    hostBrowser: true,
    panelBrowser: true,
    hostIntent: (name, args) => (name === 'submitAnnotations' ? Promise.resolve({ ok: true, annotations: args.length }) : undefined),
    panelIntent: (name) => {
      if (name === 'editAnnotation') return { ok: false, reason: 'missing_page', fn: () => {} };
      if (name === 'throws') throw new Error('boom');
      if (name === 'hang') return new Promise(() => {});
      return undefined;
    },
  });
  const { host } = makeHost();
  host.setView(VIEW, OWNER);
  host.open();
  const { client } = makePanel();
  client.start();

  const results = [];
  const submitted = client.requestIntent('submitAnnotations', ['s1']);
  const edited = host.requestIntent('editAnnotation', [{ id: 'r1' }]);
  const unhandled = host.requestIntent('nothing', []);
  const failed = host.requestIntent('throws', []);
  await Promise.all([submitted, edited, unhandled, failed].map((promise, index) => promise.then((value) => { results[index] = value; })));
  assert.deepEqual(results[0], { ok: true, annotations: 1 });
  assert.deepEqual(results[1], { ok: false, reason: 'missing_page' }, '结果只带得过 JSON 能表达的部分');
  assert.equal(results[2], null);
  assert.deepEqual(results[3], { ok: false, error: 'boom' });

  // 普通的 sendIntent 不等回复,也不会让对面回一条结果。
  assert.equal(client.sendIntent('pinSelectionContext', [{ text: 'x' }]), true);

  const hanging = host.requestIntent('hang', [], 1000);
  let timedOut = null;
  hanging.then((value) => { timedOut = value; });
  clock.advance(1200);
  await Promise.resolve();
  assert.equal(timedOut?.ok, false);

  const pending = host.requestIntent('hang', []);
  host.dock();
  assert.equal((await pending).ok, false, '放回主窗口后等着的请求立刻结束');
  assert.equal((await host.requestIntent('editAnnotation', [])).ok, false, '没接上时直接失败');
  assert.equal((await client.requestIntent('submitAnnotations', [])).ok, false);
  assert.ok(PANEL_WINDOW_INTENT_TIMEOUT_MS >= 60000);
}
