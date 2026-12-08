import assert from 'node:assert/strict';
import { createSideChatSessionStore, sideChatSessionKey } from './sideChatSessions.js';
import {
  DEFAULT_SIDE_CHAT_RETENTION,
  normalizeSideChatRetention,
  SIDE_CHAT_RETENTION_OPTIONS,
  sideChatRetentionMilliseconds,
} from './sideChatRetention.js';

async function runAsync(name, fn) {
  await fn();
  console.log(`[pass] side chat retention: ${name}`);
}

function run(name, fn) {
  fn();
  console.log(`[pass] side chat retention: ${name}`);
}

function setup() {
  let time = 0;
  const requests = [];
  const store = createSideChatSessionStore({ now: () => time });
  const key = (id) => sideChatSessionKey({ port: 28080, workspaceHash: 'workspace', sessionId: id });
  const get = (id) => store.get(key(id), (options) => {
    const request = { ...options, stops: 0, disposals: 0 };
    requests.push(request);
    return { stop() { request.stops++; }, dispose() { request.disposals++; } };
  });
  return { get, requests, at(value) { time = value; } };
}

// 场景:设置里只有三档:半小时 / 一天 / 永久,值与 daemon 的 web_ui.side_chat_retention 相同。
// 期望:默认半小时;旧版本存的分钟数、不认识的值一律按半小时;永久是无穷长。
run('offers half an hour, one day and forever, defaulting to half an hour', () => {
  assert.equal(DEFAULT_SIDE_CHAT_RETENTION, '30m');
  assert.deepEqual(SIDE_CHAT_RETENTION_OPTIONS.map(({ key, label }) => [key, label]),
    [['30m', '半小时'], ['1d', '一天'], ['forever', '永久']]);
  assert.equal(sideChatRetentionMilliseconds('30m'), 30 * 60_000);
  assert.equal(sideChatRetentionMilliseconds('1d'), 24 * 60 * 60_000);
  assert.equal(sideChatRetentionMilliseconds('forever'), Infinity);
  for (const invalid of [undefined, null, '', '5', 30, 1, 'Forever', '1D', 'week']) {
    assert.equal(normalizeSideChatRetention(invalid), '30m');
    assert.equal(sideChatRetentionMilliseconds(invalid), 30 * 60_000);
  }
});

run('session identity includes daemon and workspace and excludes empty sessions', () => {
  const ref = { port: 1, workspaceHash: 'w', sessionId: 'same' };
  assert.notEqual(sideChatSessionKey(ref), sideChatSessionKey({ ...ref, port: 2 }));
  assert.notEqual(sideChatSessionKey(ref), sideChatSessionKey({ ...ref, workspaceHash: 'other' }));
  assert.equal(sideChatSessionKey(ref), sideChatSessionKey({ port: 1, workspace_hash: 'w', id: 'same' }));
  assert.equal(sideChatSessionKey({ workspaceHash: 'home' }), '');
  const store = createSideChatSessionStore();
  assert.notEqual(store.get('', () => {}), store.get('', () => {}));
});

run('switching and remounting restore open state, draft and follow-up history independently', () => {
  const { get, requests, at } = setup();
  const first = get('first');
  first.submit('first question');
  at(5_000);
  requests[0].onDone({ answer: 'first answer' });
  first.setDraft('unsent draft');
  const second = get('second');
  assert.equal(second.getSnapshot().open, false);
  assert.deepEqual(second.getSnapshot().turns, []);
  second.submit('second question');
  requests[1].onDone({ answer: 'second answer' });
  at(30 * 60_000 + 4_999);
  const restored = get('first');
  assert.equal(restored, first);
  assert.equal(restored.resume('30m'), false);
  assert.equal(restored.getSnapshot().open, true);
  assert.equal(restored.getSnapshot().draft, 'unsent draft');
  assert.equal(restored.getSnapshot().turns[0].answer, 'first answer');
  restored.submit();
  assert.deepEqual(requests[2].history, [
    { role: 'user', content: 'first question' },
    { role: 'assistant', content: 'first answer' },
  ]);
  assert.equal(second.getSnapshot().turns[0].answer, 'second answer');
});

run('expiry starts at completion, stays visible until return and includes the exact boundary', () => {
  const { get, requests, at } = setup();
  const chat = get('session');
  chat.submit('long answer');
  at(40 * 60_000);
  assert.equal(chat.resume('30m'), false, 'a generating request must not expire');
  requests[0].onDone({ answer: 'finished after forty minutes' });
  at(70 * 60_000 - 1);
  assert.equal(get('session').resume('30m'), false);
  at(70 * 60_000);
  assert.equal(chat.getSnapshot().turns.length, 1, 'no background timeout clears the visible chat');
  assert.equal(get('session').resume('30m'), true);
  assert.deepEqual(chat.getSnapshot(), { open: false, turns: [], draft: '', busy: false, stopping: false, queued: [], queuePaused: false, composerContent: null, attachments: [], inputHistory: [], modelName: '', reasoningEffort: null });
  chat.open();
  chat.submit('fresh question');
  assert.deepEqual(requests[1].history, []);
});

run('switches, reopening and editing do not extend the end time', () => {
  const { get, requests, at } = setup();
  const chat = get('session');
  chat.submit('question');
  requests[0].onDone({ answer: 'answer' });
  at(60_000);
  chat.close();
  chat.open();
  chat.setDraft('new draft');
  chat.resume('30m');
  at(30 * 60_000);
  assert.equal(chat.resume('30m'), true);
});

run('each new completion renews retention and active follow-ups never expire', () => {
  const { get, requests, at } = setup();
  const chat = get('session');
  chat.submit('first');
  requests[0].onDone({ answer: 'first answer' });
  at(29 * 60_000);
  chat.submit('second');
  at(45 * 60_000);
  assert.equal(chat.resume('30m'), false);
  requests[1].onDone({ answer: 'second answer' });
  at(75 * 60_000 - 1);
  assert.equal(chat.resume('30m'), false);
  at(75 * 60_000);
  assert.equal(chat.resume('30m'), true);
});

// 场景:侧边回答还在生成(已输出一段正文、一个工具在跑),用户切到另一个会话,
// 过了 40 分钟再切回来。
// 期望:请求既不停止也不释放;切走期间收到的正文、工具结果和最终答案都记在原会话上,
// 另一个会话的快照完全不变;还在生成的回答不判过期,存续时间从后台完成那一刻算起;
// 完成后的追问带上完整回答。
// 回归:切换会话会把侧边回答停在「已停止」,切回只剩切走前的半截内容。
run('leaving a streaming session keeps generating in the background', () => {
  const { get, requests, at } = setup();
  const first = get('first');
  first.submit('question');
  requests[0].onDelta('partial answer');
  requests[0].onTool({ callId: 'tool', name: 'grep', status: 'running' });
  const second = get('second');
  const before = second.getSnapshot();
  requests[0].onTool({ callId: 'tool', name: 'grep', status: 'success' });
  requests[0].onDelta(' and the rest');
  at(40 * 60_000);
  assert.equal(second.getSnapshot(), before, 'background callbacks stay in their own session');
  assert.equal(get('first'), first);
  assert.equal(first.resume('30m'), false, 'a generating request must not expire');
  assert.equal(requests[0].stops, 0);
  assert.equal(requests[0].disposals, 0);
  assert.equal(first.getSnapshot().busy, true);
  assert.equal(first.getSnapshot().turns[0].status, 'streaming');
  assert.equal(first.getSnapshot().turns[0].answer, 'partial answer and the rest');
  assert.equal(first.getSnapshot().turns[0].tools[0].status, 'success');
  requests[0].onDone({ answer: 'partial answer and the rest' });
  assert.equal(second.getSnapshot(), before);
  assert.equal(first.getSnapshot().busy, false);
  assert.equal(first.getSnapshot().turns[0].status, 'success');
  at(41 * 60_000);
  assert.equal(first.resume('30m'), false, 'retention starts when the background answer ends');
  first.submit('follow-up');
  assert.equal(requests[1].history[1].content, 'partial answer and the rest');
});

for (const ending of ['success', 'error', 'stop']) {
  run(`${ending} retention begins when the request ends`, () => {
    const { get, requests, at } = setup();
    const chat = get('session');
    chat.submit('question');
    chat.stop();
    at(10 * 60_000);
    if (ending === 'error') requests[0].onError({ message: 'model error' });
    else requests[0].onDone({ answer: 'answer', cancelled: ending === 'stop' });
    at(40 * 60_000 - 1);
    assert.equal(chat.resume('30m'), false);
    at(40 * 60_000);
    assert.equal(chat.resume('30m'), true);
  });
}

run('uses the newest retention setting without rewriting the last end time', () => {
  const { get, requests, at } = setup();
  const chat = get('session');
  chat.submit('question');
  requests[0].onDone({ answer: 'answer' });
  at(35 * 60_000);
  assert.equal(chat.resume('1d'), false);
  assert.equal(chat.resume('forever'), false);
  assert.equal(chat.resume('30m'), true);
});

// 场景:侧聊报错结束后,用户切到别的会话,隔了一整天(或更久)再切回来。
// 期望:选「一天」时满 24 小时才清空(差 1 毫秒不清);选「永久」时多久都不清,
// 报错的那一轮和草稿都还在。
// 回归:侧聊遇到异常后切走再回来就看不到了(只有固定的 30 分钟可选)。
run('one day expires at the exact boundary and forever never expires', () => {
  const { get, requests, at } = setup();
  const day = get('day');
  day.submit('question');
  requests[0].onError({ message: 'model error' });
  at(24 * 60 * 60_000 - 1);
  assert.equal(day.resume('1d'), false);
  at(24 * 60 * 60_000);
  assert.equal(day.resume('1d'), true);
  const kept = get('kept');
  kept.submit('question');
  requests[1].onError({ message: 'model error' });
  kept.setDraft('draft after error');
  at(365 * 24 * 60 * 60_000);
  assert.equal(kept.resume('forever'), false);
  assert.equal(kept.getSnapshot().turns[0].status, 'error');
  assert.equal(kept.getSnapshot().draft, 'draft after error');
});

run('invalid submissions do not renew the completed conversation', () => {
  const { get, requests, at } = setup();
  const chat = get('session');
  chat.submit('question');
  requests[0].onDone({ answer: 'answer' });
  at(29 * 60_000);
  assert.equal(chat.submit('x'.repeat(16001)), false);
  assert.equal(requests.length, 1);
  at(30 * 60_000);
  assert.equal(chat.resume('30m'), true);
});

run('minimized windows stay minimized and drafts without a completed chat have no expiry', () => {
  const { get, at } = setup();
  const chat = get('draft');
  chat.open();
  chat.setDraft('not sent');
  chat.close();
  at(100 * 60_000);
  assert.equal(get('draft').resume('30m'), false);
  assert.equal(chat.getSnapshot().open, false);
  assert.equal(chat.getSnapshot().draft, 'not sent');
});

run('clear resets the old clock and keeps other sessions intact', () => {
  const { get, requests, at } = setup();
  const chat = get('clear');
  chat.submit('old question');
  requests[0].onDone({ answer: 'old answer' });
  const other = get('other');
  other.setDraft('other draft');
  chat.clear();
  chat.setDraft('fresh draft');
  at(60 * 60_000);
  assert.equal(chat.resume('30m'), false);
  assert.equal(chat.getSnapshot().draft, 'fresh draft');
  assert.equal(other.getSnapshot().draft, 'other draft');
});

run('restoring a controller refreshes the transport delegate', () => {
  const store = createSideChatSessionStore();
  let oldCalls = 0;
  let newCalls = 0;
  const chat = store.get('same', () => { oldCalls++; });
  assert.equal(store.get('same', () => { newCalls++; }), chat);
  chat.submit('question');
  assert.equal(oldCalls, 0);
  assert.equal(newCalls, 1);
});

// 场景:会话 A 的侧边回答进行中又排了一条追问,用户切到会话 B,也发了侧边提问并排队。
// 期望:A 的回答在后台结束后,A 的追问自动发出并带上 A 的历史;B 的追问等 B 的回答结束
// 才发,带的是 B 的历史;两边的队列互不串,也不会被暂停。
// 回归:切换会话会暂停 A 的队列,切回去才发现追问一直没发。
await runAsync('queued follow-ups keep sending in the background and stay isolated per session', async () => {
  const { get, requests } = setup();
  const a = get('a');
  a.submit('a first');
  a.setDraft('a queued');
  a.submitDraft();
  const b = get('b');
  b.submit('b first');
  b.setDraft('b queued');
  b.submitDraft();
  requests[0].onDone({ answer: 'a answer' });
  await Promise.resolve();
  assert.equal(requests.length, 3);
  assert.equal(requests[2].question, 'a queued');
  assert.deepEqual(requests[2].history.map((message) => message.content), ['a first', 'a answer']);
  assert.equal(a.getSnapshot().queued.length, 0);
  assert.equal(a.getSnapshot().queuePaused, false);
  assert.equal(b.getSnapshot().queued[0].text, 'b queued');
  requests[1].onDone({ answer: 'b answer' });
  await Promise.resolve();
  assert.equal(requests.length, 4);
  assert.equal(requests[3].question, 'b queued');
  assert.deepEqual(requests[3].history.map((message) => message.content), ['b first', 'b answer']);
});

// 场景:同一会话的侧边对话在 API 地址 / 凭据变化后被重新取出,然后用户把回答
// 发到主会话。期望:用的是最新一次传入的发送函数,不会往旧 daemon 发。
await runAsync('restoring a controller refreshes the send-to-main delegate', async () => {
  const store = createSideChatSessionStore();
  const sentTo = [];
  const handle = { stop() {}, dispose() {} };
  store.get('same', () => handle, () => { sentTo.push('old'); return { delivery: 'started' }; });
  const chat = store.get('same', (options) => {
    options.onDone({ answer: 'answer', cancelled: false });
    return handle;
  }, () => { sentTo.push('new'); return { delivery: 'started' }; });
  chat.submit('question');
  const turnId = chat.getSnapshot().turns[0].id;
  assert.equal(chat.startSendToMain(turnId), true);
  chat.confirmSend(chat.getSnapshot().turns[0].sends[0].id);
  await new Promise((resolve) => setTimeout(resolve, 0));
  assert.deepEqual(sentTo, ['new']);
});
