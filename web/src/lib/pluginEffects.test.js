import assert from 'node:assert/strict';
import {
  announceTurnCompleted,
  buildPluginEffectSrcdoc,
  createUserTurnTracker,
  effectsForEvent,
  noteUserTurnStarted,
  normalizeEffectList,
  PLUGIN_EFFECT_CSP,
  pluginEffectQuery,
  pluginEffectWorkspace,
} from './pluginEffects.js';

// 场景:用户发送后回合结束,两个 ChatView 实例都收到结束信号。
// 期望:只消费一次;没发过消息的会话(历史加载、断线补拉触发的结束信号)不播放。
{
  const tracker = createUserTurnTracker();
  tracker.noteStarted('s1');
  assert.equal(tracker.consumeCompleted('s1'), true);
  assert.equal(tracker.consumeCompleted('s1'), false, '第二个实例不应再播放');
  assert.equal(tracker.consumeCompleted('s2'), false, '没有用户回合的会话不播放');
}

// 场景:回合结束信号错过了(会话被切走),很久以后重新打开会话触发了历史加载的结束信号。
// 期望:超过 TTL 的标记被丢弃,不补放。
{
  let clock = 1000;
  const tracker = createUserTurnTracker({ now: () => clock, ttlMs: 100 });
  tracker.noteStarted('s1');
  clock += 101;
  assert.equal(tracker.consumeCompleted('s1'), false);
  assert.equal(tracker.size(), 0);
}

// 场景:发送失败后撤销标记。期望:之后的结束信号不播放。
{
  const tracker = createUserTurnTracker();
  tracker.noteStarted('s1');
  tracker.cancel('s1');
  assert.equal(tracker.consumeCompleted('s1'), false);
}

// 场景:服务端返回的特效列表含非法项、越界时长。期望:丢掉缺名字的项,时长夹到 500..15000。
{
  const effects = normalizeEffectList({
    effects: [
      { plugin: 'fireworks', name: 'fireworks', events: ['Stop'], durationMs: 99999 },
      { plugin: '', name: 'x', events: ['Stop'] },
      { plugin: 'p', name: 'quick', events: ['Other'], durationMs: 10 },
    ],
  });
  assert.equal(effects.length, 2);
  assert.equal(effects[0].durationMs, 15000);
  assert.equal(effects[1].durationMs, 500);
  assert.deepEqual(effectsForEvent(effects, 'Stop').map((e) => e.name), ['fireworks']);
}

// 场景:插件页面有 <head>、在 <head> 之前就写了脚本、只是片段三种写法。
// 期望:CSP 一律是整个文档的第一个元素,先于插件自己的任何内容(包括 head 之前的脚本)生效。
{
  const cases = [
    '<!DOCTYPE html><html><head><title>x</title></head><body></body></html>',
    '<script>fetch("http://127.0.0.1/")</script><html><head></head></html>',
    '<canvas></canvas>',
  ];
  for (const html of cases) {
    const doc = buildPluginEffectSrcdoc(html);
    assert.match(doc, /^<!doctype html><meta http-equiv="Content-Security-Policy"/);
    assert.ok(doc.indexOf(PLUGIN_EFFECT_CSP) < doc.indexOf(html.replace(/^<!DOCTYPE html>/, '').slice(0, 8)));
    assert.equal((doc.match(/<!doctype/gi) || []).length, 1, '只保留一个 doctype');
  }
  assert.match(PLUGIN_EFFECT_CSP, /default-src 'none'/);
  assert.doesNotMatch(PLUGIN_EFFECT_CSP, /connect-src/);
}

console.log('pluginEffects tests passed');

// 场景:用户在某个工作区的会话里发完一轮;会话引用带工作区 hash,或只是没有注册工作区的占位。
// 期望:特效事件带上工作区 hash(特效按该工作区的分层启用状态取);占位 '__local__' 当作没有工作区。
{
  const seen = [];
  const target = { dispatchEvent: (event) => seen.push(event.detail) };
  noteUserTurnStarted('ws-session');
  assert.equal(announceTurnCompleted('ws-session', pluginEffectWorkspace({ workspaceHash: 'abc123' }), target), true);
  assert.deepEqual(seen[0], { sessionId: 'ws-session', workspace: 'abc123', event: 'Stop' });
  assert.equal(pluginEffectWorkspace({ workspaceHash: '__local__' }), '');
  assert.equal(pluginEffectWorkspace({ workspace_hash: 'def' }), 'def');
  assert.equal(pluginEffectWorkspace(null), '');
}

// 场景:取特效时带上会话 id 与工作区 hash(两者可能缺一)。
// 期望:只拼有值的参数并做 URL 编码;都没有时不带问号(全局层)。
{
  assert.equal(pluginEffectQuery({ session: 's 1', workspace: 'abc' }), '?session=s+1&workspace=abc');
  assert.equal(pluginEffectQuery({ session: 's1' }), '?session=s1');
  assert.equal(pluginEffectQuery({}), '');
  assert.equal(pluginEffectQuery(), '');
}
