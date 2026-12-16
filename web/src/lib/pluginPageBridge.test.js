import assert from 'node:assert/strict';
import vm from 'node:vm';
import {
  buildPluginPageSrcdoc,
  parsePluginPageMessage,
  PLUGIN_PAGE_CSP,
  pluginPageBridgeScript,
  pluginPageInvokableAction,
  pluginPageNotice,
  pluginPageOptionsSnapshot,
  pluginPageUrlDecision,
} from './pluginPageBridge.js';
import { normalizePlugin } from './plugins.js';

// 插件网页配置页的隔离框与宿主转交接口(openspec add-plugin-settings-actions D10)。

// 场景:插件页面自带 doctype、在 <head> 里写了自己的脚本。
// 期望:CSP 是整份文档的第一个元素(禁一切网络,form-action 也禁),桥接脚本紧跟其后,
// 插件自己的 doctype 被去掉;注入脚本里没有中文字面量(要被序列化进隔离框)。
{
  const doc = buildPluginPageSrcdoc('<!DOCTYPE html><html><head><script>go()</script></head></html>', 'page-1');
  assert.ok(doc.startsWith('<!doctype html><meta http-equiv="Content-Security-Policy"'));
  assert.ok(PLUGIN_PAGE_CSP.includes("default-src 'none'"));
  assert.ok(PLUGIN_PAGE_CSP.includes("form-action 'none'"));
  assert.ok(!PLUGIN_PAGE_CSP.includes('connect-src'));
  assert.ok(doc.indexOf('acecodePluginPage') < doc.indexOf('go()'));
  assert.equal((doc.match(/<!doctype/gi) || []).length, 1);
  assert.doesNotMatch(pluginPageBridgeScript('x'), /[\u4e00-\u9fff]/);
}

// 场景:在模拟的隔离框里真正运行注入的桥接脚本,页面依次调 getOptions / setOptions,
// 宿主推一次选项变化,用户在页面里按 Esc,页面试图改写 window.acecode。
// 期望:每次调用带通道与编号发给父页面;宿主按编号回复后 Promise 兑现或拒绝;不是父页面发来的、
// 别的通道的消息不理;选项变化交给 onOptionsChanged 的回调;Esc 发 close;window.acecode 改不掉。
{
  const posted = [];
  const listeners = {};
  const parent = { postMessage: (message) => posted.push(message) };
  const windowObject = {
    addEventListener: (type, fn) => { (listeners[type] ||= []).push(fn); },
  };
  const context = vm.createContext({ window: windowObject, parent, Promise, Object, Error, String });
  const script = pluginPageBridgeScript('chan-7').replace(/^<script>/, '').replace(/<\/script>$/, '');
  vm.runInContext(script, context);
  const api = windowObject.acecode.plugin;
  const dispatch = (data, source = parent) => listeners.message.forEach((fn) => fn({ source, data }));

  const getting = api.getOptions();
  // 隔离框里的对象来自另一个 realm,按 JSON 比较。
  assert.deepEqual(JSON.parse(JSON.stringify(posted[0])), { acecodePluginPage: 'chan-7', id: 1, method: 'getOptions', params: null });
  dispatch({ acecodePluginPage: 'other', id: 1, ok: true, result: 'wrong' });
  dispatch({ acecodePluginPage: 'chan-7', id: 1, ok: true, result: 'spoofed' }, {});
  dispatch({ acecodePluginPage: 'chan-7', id: 1, ok: true, result: { values: { region: 'cn' } } });
  const options = await getting;
  assert.equal(options.values.region, 'cn');

  const setting = api.setOptions({ token: 'x' });
  assert.equal(posted[1].method, 'setOptions');
  dispatch({ acecodePluginPage: 'chan-7', id: 2, ok: false, error: 'option nope is unknown' });
  await assert.rejects(setting, /unknown/);

  const seen = [];
  const off = api.onOptionsChanged((payload) => seen.push(payload));
  dispatch({ acecodePluginPage: 'chan-7', event: 'options', payload: { changed: ['region'] } });
  off();
  dispatch({ acecodePluginPage: 'chan-7', event: 'options', payload: { changed: ['again'] } });
  assert.deepEqual(seen, [{ changed: ['region'] }]);

  listeners.keydown.forEach((fn) => fn({ key: 'Escape', defaultPrevented: false }));
  assert.equal(posted.at(-1).method, 'close');
  listeners.keydown.forEach((fn) => fn({ key: 'Escape', defaultPrevented: true }));
  assert.equal(posted.filter((m) => m.method === 'close').length, 1);

  assert.throws(() => { windowObject.acecode = null; });
  assert.ok(windowObject.acecode.plugin);
}

// 场景:隔离框发来的各种消息。
// 期望:只认本通道、编号是正整数、不是宿主推送的事件;不认识的方法标 invalid(宿主回失败)。
{
  assert.deepEqual(parsePluginPageMessage({ acecodePluginPage: 'c', id: 3, method: 'notify', params: { text: 'hi' } }, 'c'),
    { id: 3, method: 'notify', params: { text: 'hi' } });
  assert.equal(parsePluginPageMessage({ acecodePluginPage: 'x', id: 3, method: 'notify' }, 'c'), null);
  assert.equal(parsePluginPageMessage({ acecodePluginPage: 'c', id: 0, method: 'notify' }, 'c'), null);
  assert.equal(parsePluginPageMessage({ acecodePluginPage: 'c', event: 'options' }, 'c'), null);
  assert.equal(parsePluginPageMessage({ acecodePluginPage: 'c', id: 4, method: 'readToken' }, 'c').invalid, true);
}

// 场景:页面读选项;页面请宿主打开网址;页面发提示;页面调用本插件的动作。
// 期望:敏感选项只说填没填、永远不给值;网址只收 http(s),清单 externalOrigins 里的来源直接开、别的先问;
// 提示截到 500 字;invoke 只能调本插件声明过的 command / connector(含 hidden),不能调 page / url。
{
  const plugin = normalizePlugin({
    name: 'chat',
    optionsRevision: 3,
    options: [
      { key: 'region', type: 'string', value: 'cn' },
      { key: 'token', type: 'string', sensitive: true, hasValue: true, value: 'should-not-leak' },
    ],
    actions: [
      { id: 'probe', kind: 'command', hidden: true, command: 'bin/x' },
      { id: 'login', kind: 'connector', action: 'login', title: '登录' },
      { id: 'setup', kind: 'page', page: 'ui/a.html', title: '配置' },
      { id: 'site', kind: 'url', url: 'https://x.example', title: '后台' },
    ],
  });
  const snapshot = pluginPageOptionsSnapshot(plugin, ['region']);
  assert.deepEqual(snapshot, { values: { region: 'cn' }, hasValue: { token: true }, changed: ['region'], revision: 3 });
  assert.ok(!JSON.stringify(snapshot).includes('should-not-leak'));

  assert.equal(pluginPageUrlDecision('javascript:alert(1)'), 'reject');
  assert.equal(pluginPageUrlDecision('file:///C:/x'), 'reject');
  assert.equal(pluginPageUrlDecision('https://sso.example.com/login?a=1', ['https://sso.example.com']), 'open');
  assert.equal(pluginPageUrlDecision('https://evil.example.com/', ['https://sso.example.com']), 'confirm');

  assert.equal(pluginPageNotice({ text: 'x'.repeat(900), level: 'error' }).text.length, 500);
  assert.equal(pluginPageNotice({ text: 'ok', level: 'ok' }).kind, 'ok');

  assert.equal(pluginPageInvokableAction(plugin, 'probe')?.id, 'probe');
  assert.equal(pluginPageInvokableAction(plugin, 'login')?.id, 'login');
  assert.equal(pluginPageInvokableAction(plugin, 'setup'), null);
  assert.equal(pluginPageInvokableAction(plugin, 'site'), null);
  assert.equal(pluginPageInvokableAction(plugin, 'other'), null);
}

console.log('pluginPageBridge tests passed');
