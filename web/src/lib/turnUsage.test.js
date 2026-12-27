import { providerLogoPath } from './providerLogos.js';
import assert from 'node:assert/strict';
import { buildAssistantRunDirectives } from './assistantRunDirectives.js';
import {
  createTranscriptState,
  loadTranscriptHistory,
  mergeTranscriptHistoryPage,
  reduceTranscriptEvent,
} from './sessionTranscript.js';
import { sumTurnUsages, turnUsageByItemId } from './turnUsage.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

function usage(turnId, totalTokens, { user = true, model = 'gpt-5.6', at = 1000, ...extra } = {}) {
  return {
    turn_id: turnId,
    ...(user ? { user_message_uuid: turnId } : {}),
    completed_at_ms: at,
    models: [{ provider: 'openai', model, name: model }],
    total_tokens: totalTokens,
    has_data: true,
    ...extra,
  };
}

const user = (id, metadata) => ({ id, role: 'user', content: `问题 ${id}`, ...(metadata ? { metadata } : {}) });
const reply = (id) => ({ id, role: 'assistant', content: `回复 ${id}` });
// 用户发起的回合:用量挂在 turn_timing 记录上。
const timing = (turnId, value) => ({
  id: `timing-${turnId}`,
  role: 'system',
  content: '[Turn timing]',
  metadata: {
    transcript_only: true,
    turn_timing: { user_message_uuid: turnId, started_at_ms: 1, completed_at_ms: 1000, duration_ms: 999, status: 'completed' },
    ...(value ? { turn_usage: value } : {}),
  },
});
// 被后台任务叫醒的回合:单独一条记录。
const wakeNotice = (id) => ({
  id, role: 'user', content: '<background-task>\n完成\n</background-task>',
  metadata: { background_task: { id: 't1', kind: 'shell', event: 'finished', state: 'completed', title: 'build' } },
});
const wakeUsage = (value) => ({
  id: `usage-${value.turn_id}`, role: 'system', content: '[Turn usage]',
  metadata: { transcript_only: true, turn_usage: value },
});

function load(messages, extra = {}) {
  return loadTranscriptHistory(createTranscriptState(), { messages, busy: false, ...extra }).state;
}

run('同一轮保留各模型的厂商标志，账号模型使用模型菜单的映射', () => {
  const models = [
    { provider: 'openai', model: 'aurora', name: '(acecode:1) aurora' },
    { provider: 'openai', model: 'gpt-5' },
    { provider: 'openai', model: 'aurora', name: '(acecode:1) aurora' },
  ];
  const state = load([user('u'), reply('a'), timing('u', usage('u', 70500, { models }))]);
  const round = sumTurnUsages(state.turnUsages).get('u');
  assert.deepEqual(round.models.map(providerLogoPath), ['/acemodel.svg', '/provider-logos/openai.svg']);
  assert.deepEqual(footers(state), [['回复 a', 70500, 'Aurora + gpt-5']]);
});

// 页面上每个末尾栏显示的内容:[所在回复的正文, 未命中缓存的 token 数, 模型]。
function footers(state) {
  const directives = buildAssistantRunDirectives(state.items, { deferLastFooter: state.busy });
  const shown = turnUsageByItemId(state.items, directives, sumTurnUsages(state.turnUsages));
  return state.items.filter((item) => shown.has(item.id)).map((item) => {
    const round = shown.get(item.id);
    return [item.content, round.uncachedTokens, round.models.map((model) => model.label).join(' + ')];
  });
}

run('历史记录:每轮回复末尾各显示自己的用量与模型,旧记录没有用量就不显示', () => {
  // 触发场景:一个会话里第一轮是旧版本留下的(没有用量),后两轮用了不同的模型。
  const state = load([
    user('u1'), reply('a1'), timing('u1'),
    user('u2'), reply('a2'), timing('u2', usage('u2', 1200)),
    user('u3'), reply('a3'), timing('u3', usage('u3', 3400, { model: 'claude-opus-5-5' })),
  ]);
  assert.deepEqual(footers(state), [
    ['回复 a2', 1200, 'gpt-5.6'],
    ['回复 a3', 3400, 'claude-opus-5-5'],
  ]);
});

run('数字只算没有命中缓存的 token,输出照算', () => {
  // 触发场景:输入 5000 里有 4000 命中缓存、输出 1234;叫醒的回合输入 3000 命中 2900、输出 50。
  // 期望行为:第一个回合算 2234,第二个算 150,合计 2384,命中的部分一点不计。
  const state = load([
    user('u1'), reply('a1'), timing('u1', usage('u1', 6234, { cache_read_tokens: 4000 })),
    wakeNotice('w1'), reply('a2'),
    wakeUsage(usage('w1', 3050, { user: false, at: 2000, cache_read_tokens: 2900 })),
  ]);
  assert.deepEqual(footers(state), [['回复 a2', 2384, 'gpt-5.6']]);
});

run('命中数等于或超过全部用量时显示 0,不出现负数,模型照常显示', () => {
  // 触发场景:有的中转报的输入不含命中部分,命中数会比全部用量还大。
  const state = load([
    user('u1'), reply('a1'), timing('u1', usage('u1', 800, { cache_read_tokens: 800 })),
    user('u2'), reply('a2'), timing('u2', usage('u2', 900, { cache_read_tokens: 5000 })),
  ]);
  assert.deepEqual(footers(state), [['回复 a1', 0, 'gpt-5.6'], ['回复 a2', 0, 'gpt-5.6']]);
});

run('后台任务叫醒的回合并进同一轮,单独那条用量记录不出现在对话里', () => {
  // 触发场景:回合结束后后台命令跑完,叫醒模型又说了一段。末尾栏随之移到最后一段。
  // 期望行为:显示两个回合之和;只取第一个回合会偏小。
  const state = load([
    user('u1'), reply('a1'), timing('u1', usage('u1', 1000)),
    wakeNotice('w1'), reply('a2'), wakeUsage(usage('w1', 500, { user: false, at: 2000 })),
  ]);
  assert.deepEqual(footers(state), [['回复 a2', 1500, 'gpt-5.6']]);
  assert.equal(state.items.some((item) => String(item.content).includes('[Turn usage]')), false);
});

run('回合中途插话:总数只显示在这一轮最后一段回复下面', () => {
  // 触发场景:模型回复到一半用户插话,同一回合继续回答;插话把回复切成两段,各有末尾栏。
  // 期望行为:只有最后一段带数字,前一段不重复显示同一个总数。
  const state = load([
    user('u1'), reply('a1'), user('s1', { turn_steer: true, turn_id: 'u1' }), reply('a2'),
    timing('u1', usage('u1', 2000)),
  ]);
  assert.deepEqual(footers(state), [['回复 a2', 2000, 'gpt-5.6']]);
});

run('实时:busy_changed 先把回合标记为结束,随后 done 带来的用量仍要显示', () => {
  // 触发场景:页面开着,回合正常结束。daemon 先发 busy_changed(false) 再发 done,turn_id 相同。
  // 回归:对话状态会把这个 done 当成重复的收尾丢掉,用量必须在丢掉之前取到。
  const ended = [
    { type: 'message', seq: 1, payload: user('u1') },
    { type: 'busy_changed', seq: 2, payload: { busy: true, turn_id: 'u1' } },
    { type: 'token', seq: 3, payload: { text: '回复 a1' } },
    { type: 'message', seq: 4, payload: reply('a1') },
    { type: 'busy_changed', seq: 5, payload: { busy: false, outcome: 'completed', turn_id: 'u1' } },
    { type: 'done', seq: 6, payload: { outcome: 'completed', turn_id: 'u1', turn_usage: usage('u1', 1000) } },
  ].reduce((state, event) => reduceTranscriptEvent(state, event).state,
    createTranscriptState({ loadState: 'loaded', isLive: true }));
  assert.deepEqual(footers(ended), [['回复 a1', 1000, 'gpt-5.6']]);

  // 断线重连后同一个 done 重放:不能加两遍。
  const replayed = reduceTranscriptEvent(ended,
    { type: 'done', payload: { outcome: 'completed', turn_id: 'u1', turn_usage: usage('u1', 1000) } }).state;
  assert.deepEqual(footers(replayed), [['回复 a1', 1000, 'gpt-5.6']]);

  // 页面还开着时被后台任务叫醒:这个回合的 done 没有提问编号,算到最后一条提问上。
  const woken = [
    { type: 'message', seq: 7, payload: wakeNotice('w1') },
    { type: 'busy_changed', seq: 8, payload: { busy: true, turn_id: 'w1' } },
    { type: 'message', seq: 9, payload: reply('a2') },
    { type: 'busy_changed', seq: 10, payload: { busy: false, outcome: 'completed', turn_id: 'w1' } },
    { type: 'done', seq: 11, payload: {
      outcome: 'completed', turn_id: 'w1', turn_usage: usage('w1', 500, { user: false, at: 2000 }),
    } },
  ].reduce((state, event) => reduceTranscriptEvent(state, event).state, ended);
  assert.deepEqual(footers(woken), [['回复 a2', 1500, 'gpt-5.6']]);
});

run('按页加载:提问还没加载时显示已知的整轮用量,翻出更早一页后不重复计算', () => {
  // 触发场景:一轮很长,打开会话只加载到它的后半段;往上翻出提问那一页。
  const tail = load([
    reply('a1'), timing('u1', usage('u1', 1000)),
    wakeNotice('w1'), reply('a2'), wakeUsage(usage('w1', 500, { user: false, at: 2000 })),
    user('u2'), reply('a3'), timing('u2', usage('u2', 70, { at: 3000 })),
  ], { before: 'cursor', has_more: true });
  const expected = [['回复 a2', 1500, 'gpt-5.6'], ['回复 a3', 70, 'gpt-5.6']];
  assert.deepEqual(footers(tail), expected);
  const full = mergeTranscriptHistoryPage(tail, { messages: [user('u0'), reply('a0'), user('u1')] });
  assert.deepEqual(footers(full), expected);
});

run('按页加载:只加载到叫醒回合时先不显示不完整的数字,翻出提问后补上', () => {
  // 触发场景:页的边界落在同一轮的两个回合之间,第一个回合的用量还在更早的一页。
  const tail = load([
    wakeNotice('w1'), reply('a2'), wakeUsage(usage('w1', 500, { user: false, at: 2000 })),
  ], { before: 'cursor', has_more: true });
  assert.deepEqual(footers(tail), []);
  const full = mergeTranscriptHistoryPage(tail, {
    messages: [user('u1'), reply('a1'), timing('u1', usage('u1', 1000))],
  });
  assert.deepEqual(footers(full), [['回复 a2', 1500, 'gpt-5.6']]);
});

run('编辑重发:移出对话的那一轮不再计入', () => {
  // 触发场景:编辑最后一条提问后重发,它和之后的内容移出对话。
  const state = load([
    user('u1'), reply('a1'), timing('u1', usage('u1', 1000)),
    user('u2'), reply('a2'), timing('u2', usage('u2', 900, { at: 2000 })),
  ]);
  const rewound = reduceTranscriptEvent(state,
    { type: 'transcript_rewound', payload: { user_message_id: 'u2' } }).state;
  assert.deepEqual(rewound.turnUsages.map((entry) => entry.roundId), ['u1']);
  assert.deepEqual(footers(rewound), [['回复 a1', 1000, 'gpt-5.6']]);
});

run('一轮里换过模型时按使用顺序列出;有估算的步骤时标记为约数', () => {
  const state = load([
    user('u1'), reply('a1'), timing('u1', usage('u1', 1000, {
      models: [{ provider: 'openai', model: 'gpt-5.6' }, { provider: 'openai', model: 'moonlight', name: '(acecode:1) moonlight' }],
      has_data: false,
    })),
  ]);
  assert.deepEqual(footers(state), [['回复 a1', 1000, 'gpt-5.6 + Moonlight']]);
  assert.equal([...sumTurnUsages(state.turnUsages).values()][0].estimated, true);
});

run('流式输出期间已结束那几轮的合计对象不变', () => {
  // 期望行为:同一份 turnUsages 得到同一批对象,已经画好的消息不会每个字都跟着重渲染。
  const state = load([user('u1'), reply('a1'), timing('u1', usage('u1', 1000))]);
  const next = reduceTranscriptEvent(state, { type: 'token', payload: { text: '新' } }).state;
  assert.equal(next.turnUsages, state.turnUsages);
});
