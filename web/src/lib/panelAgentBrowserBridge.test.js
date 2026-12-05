import assert from 'node:assert/strict';
import {
  PANEL_AGENT_BROWSER_CALL,
  PANEL_AGENT_BROWSER_FUNCTIONS,
  PANEL_AGENT_BROWSER_MAC_HANDLER,
  PANEL_AGENT_BROWSER_REPLY,
  installPanelAgentBrowserBridge,
} from './panelAgentBrowserBridge.js';
import { hasNativeAgentBrowser } from './agentBrowser.js';

// 面板窗口里的内嵌浏览器转发(lib/panelAgentBrowserBridge.js)。消息格式与
// src/apps/desktop/panel_window_bindings.hpp 一致,原生一侧由 panel_window_bindings_test.cpp 覆盖。

function run(name, fn) {
  return Promise.resolve().then(fn).then(
    () => console.log(`[pass] ${name}`),
    (error) => {
      console.error(`[fail] ${name}`);
      throw error;
    },
  );
}

function fakeTimers() {
  const pending = new Map();
  let seq = 0;
  return {
    api: {
      set: (fn) => { seq += 1; pending.set(seq, fn); return seq; },
      clear: (id) => pending.delete(id),
    },
    fireAll() {
      const due = [...pending.values()];
      pending.clear();
      due.forEach((fn) => fn());
    },
    size: () => pending.size,
  };
}

// macOS:带回复的 messageHandlers,postMessage 返回 Promise。
function macWindow(answer) {
  const sent = [];
  return {
    sent,
    win: {
      __ACECODE_PANEL_AGENT_BROWSER__: true,
      __ACECODE_OS__: 'macos',
      webkit: {
        messageHandlers: {
          [PANEL_AGENT_BROWSER_MAC_HANDLER]: {
            postMessage(message) {
              const call = JSON.parse(message);
              sent.push(call);
              return answer(call);
            },
          },
        },
      },
    },
  };
}

// Windows:chrome.webview 的双向消息,回复以 message 事件回来。
function windowsWindow() {
  const sent = [];
  const listeners = [];
  return {
    sent,
    reply(raw) { listeners.forEach((listener) => listener({ data: raw })); },
    win: {
      __ACECODE_PANEL_AGENT_BROWSER__: true,
      __ACECODE_OS__: 'windows',
      chrome: {
        webview: {
          postMessage(message) { sent.push(JSON.parse(message)); },
          addEventListener(type, listener) { if (type === 'message') listeners.push(listener); },
        },
      },
    },
  };
}

// 场景:面板页面在桌面壳里(macOS),桌面壳注入了标记和带回复的消息通道。
// 期望:定义整组内嵌浏览器函数;调用按约定格式发出,拿到的是 binding 的返回值本身;
// 装上之后页面被认成拿得到内嵌浏览器;重复安装不重复定义。
await run('mac panel pages forward agent browser calls through the reply handler', async () => {
  const { win, sent } = macWindow((call) => Promise.resolve(JSON.stringify({
    type: PANEL_AGENT_BROWSER_REPLY,
    id: call.id,
    result: { ok: true, echoed: call.args },
  })));
  assert.equal(installPanelAgentBrowserBridge(win), true);
  for (const name of PANEL_AGENT_BROWSER_FUNCTIONS) assert.equal(typeof win[name], 'function', name);
  assert.equal(hasNativeAgentBrowser(win), true);

  const result = await win.aceDesktop_agentBrowserSetLayout({ page_id: 'p1', visible: true });
  assert.deepEqual(result, { ok: true, echoed: [{ page_id: 'p1', visible: true }] });
  assert.equal(sent[0].type, PANEL_AGENT_BROWSER_CALL);
  assert.equal(sent[0].name, 'aceDesktop_agentBrowserSetLayout');
  assert.match(sent[0].id, /^[A-Za-z0-9_-]{1,64}$/);

  const first = win.aceDesktop_agentBrowserGetState;
  assert.equal(installPanelAgentBrowserBridge(win), true);
  assert.equal(win.aceDesktop_agentBrowserGetState, first);
});

// 场景:回复不对(别的调用的编号、不是约定的类型、通道直接报错)。
// 期望:调用以失败结果结束,不抛异常(调用方都按 { ok:false } 处理)。
await run('mismatched or failing replies become failure results', async () => {
  const replies = [
    (call) => JSON.stringify({ type: PANEL_AGENT_BROWSER_REPLY, id: `${call.id}x`, result: { ok: true } }),
    () => 'not json',
    () => Promise.reject(new Error('handler gone')),
  ];
  for (const answer of replies) {
    const { win } = macWindow(answer);
    installPanelAgentBrowserBridge(win);
    const result = await win.aceDesktop_agentBrowserGetState('p1');
    assert.equal(result.ok, false);
    assert.equal(typeof result.error, 'string');
  }
});

// 场景:Windows 面板页面,回复经 PostWebMessageAsString 以 message 事件回来,顺序不一定
// 和调用顺序一致;中间夹着与本通道无关的消息。
// 期望:按编号对上各自的调用;无关消息不影响。
await run('windows panel pages match replies by id', async () => {
  const page = windowsWindow();
  assert.equal(installPanelAgentBrowserBridge(page.win), true);
  const first = page.win.aceDesktop_agentBrowserListPages('s1');
  const second = page.win.aceDesktop_agentBrowserGetState('p2');
  assert.equal(page.sent.length, 2);
  page.reply('acecode:panel-window:other');
  page.reply(JSON.stringify({ type: PANEL_AGENT_BROWSER_REPLY, id: page.sent[1].id, result: { ok: true, page_id: 'p2' } }));
  page.reply(JSON.stringify({ type: PANEL_AGENT_BROWSER_REPLY, id: page.sent[0].id, result: { ok: true, pages: [] } }));
  assert.deepEqual(await second, { ok: true, page_id: 'p2' });
  assert.deepEqual(await first, { ok: true, pages: [] });
});

// 场景:桌面壳一直不回(比如主窗口那边卡住)。
// 期望:到时间以失败结束,不让调用方一直等;回复晚到也不出错。
await run('calls give up after the timeout', async () => {
  const page = windowsWindow();
  const timers = fakeTimers();
  installPanelAgentBrowserBridge(page.win, { timers: timers.api, timeoutMs: 10 });
  const pending = page.win.aceDesktop_agentBrowserReload('p1');
  timers.fireAll();
  const result = await pending;
  assert.equal(result.ok, false);
  page.reply(JSON.stringify({ type: PANEL_AGENT_BROWSER_REPLY, id: page.sent[0].id, result: { ok: true } }));
  assert.equal(timers.size(), 0);
});

// 场景:普通浏览器打开的面板窗口、旧版桌面壳(没有标记或没有通道)、主窗口自己。
// 期望:什么都不装,页面照旧被认成没有内嵌浏览器(浏览器页签留在主窗口)。
await run('nothing is installed without the desktop marker and channel', () => {
  const noMarker = { __ACECODE_OS__: 'macos', webkit: macWindow(() => null).win.webkit };
  assert.equal(installPanelAgentBrowserBridge(noMarker), false);
  assert.equal(noMarker.aceDesktop_agentBrowserGetState, undefined);
  const noChannel = { __ACECODE_PANEL_AGENT_BROWSER__: true, __ACECODE_OS__: 'windows' };
  assert.equal(installPanelAgentBrowserBridge(noChannel), false);
  assert.equal(hasNativeAgentBrowser(noChannel), false);
  assert.equal(installPanelAgentBrowserBridge(undefined), false);
});
