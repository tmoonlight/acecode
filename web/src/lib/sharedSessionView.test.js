// 「共享任务」:别人分享给我的会话。侧栏分区、整页视图的数据层,以及对端内容的安全边界。
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { renderMarkdown } from './markdown.js';
import { navigationKey, pushNavigation, sameNavigationRef } from './navigationHistory.js';
import {
  sanitizeSharedHistoryPage,
  sanitizeSharedMessage,
  sharedQuestionQuota,
} from './sharedSessionMessages.js';
import {
  EMPTY_SHARED_HISTORY,
  mergeSharedTail,
  prependSharedPage,
  sharedSessionRunning,
  sharedTranscriptItems,
} from './sharedSessionState.js';
import {
  SHARED_TASKS_CHANGED_EVENT,
  activeSharedTasks,
  nextSharedTaskExpiryMs,
  sharedTaskIdOfRef,
  sharedTaskRef,
  sharedTaskViewKey,
} from './sharedTasks.js';
import { projectCollapsedTranscriptItems } from './transcriptProjection.js';
import { createSharedTasksStore } from './useSharedTasks.js';

const srcRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = (relativePath) => fs.readFileSync(path.join(srcRoot, relativePath), 'utf8').replace(/\r\n?/g, '\n');

async function test(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const NOW = 1_800_000_000_000;
const peer = (id, overrides = {}) => ({
  id, owner: 'A 的电脑', title: `会话 ${id}`, status: 'connected',
  expires_at: NOW / 1000 + 3600, allow_questions: false, ...overrides,
});
const attachmentUrl = (id) => `http://127.0.0.1:1/api/peers/p1/attachments/${id}/blob`;

// 场景:用户连接过三条邀请,一条还有效、一条已过两天有效期、一条被分享方撤销(daemon 标成 invalid)。
// 期望:侧栏「共享任务」只列还能打开的那一条,数量也只算它;对方电脑暂时离线(disconnected)
// 的仍然算,邀请本身还有效,回来后能继续看。
await test('共享任务只列还能打开的会话', () => {
  const peers = [
    peer('live'),
    peer('offline', { status: 'disconnected' }),
    peer('old', { expires_at: NOW / 1000 - 1 }),
    peer('revoked', { status: 'invalid' }),
    peer('stale', { status: 'expired' }),
    { id: '', expires_at: NOW / 1000 + 3600 },
    null,
  ];
  assert.deepEqual(activeSharedTasks(peers, NOW).map((item) => item.id), ['live', 'offline']);
  assert.deepEqual(activeSharedTasks(null, NOW), []);
});

// 场景:两条共享任务分别在 10 分钟后、1 小时后到期。
// 期望:下一次到期时刻取最近的那条;没有有效任务时为 0(不设定时器)。
await test('取最近一条的到期时刻用来定时清理侧栏', () => {
  const soon = NOW + 600_000;
  assert.equal(nextSharedTaskExpiryMs([peer('a'), peer('b', { expires_at: soon / 1000 })], NOW), soon);
  assert.equal(nextSharedTaskExpiryMs([peer('gone', { status: 'invalid' })], NOW), 0);
});

// 场景:从侧栏点开一条共享任务,界面按「当前页」导航过去。
// 期望:导航引用把对端信息放在 peer 里,顶层没有 id / sessionId;两条不同的共享任务、
// 共享任务与首页互相区分得开,前进 / 后退能记下来。
// 回归(潜在 bug):顶层带 id 的话,整个界面(当前会话 id、侧栏高亮、会话恢复、置顶归档)
// 都会把它当成本机会话去处理,对一个本机不存在的会话发恢复请求。
await test('共享任务的导航引用不冒充本机会话', () => {
  const ref = sharedTaskRef(peer('p1', { allow_questions: true, credential_suffix: 'abcd' }));
  assert.deepEqual(ref, { peer: {
    id: 'p1', owner: 'A 的电脑', title: '会话 p1', allow_questions: true, revision: `abcd:${NOW / 1000 + 3600}`,
  } });
  assert.equal(ref.id, undefined);
  assert.equal(ref.sessionId, undefined);
  assert.equal(sharedTaskIdOfRef(ref), 'p1');
  assert.equal(sharedTaskIdOfRef({ sessionId: 's1' }), '');
  assert.equal(sharedTaskRef({ owner: 'x' }), null);

  const other = sharedTaskRef(peer('p2'));
  assert.notEqual(navigationKey(ref), navigationKey(other));
  assert.equal(sameNavigationRef(ref, sharedTaskRef(peer('p1'))), true);
  assert.equal(sameNavigationRef(ref, { home: true }), false);
  assert.equal(pushNavigation({ back: [], forward: [] }, ref, other).back.length, 1);
  // 普通会话、首页的 key 不因此变化(末尾不多出一段)。
  assert.equal(navigationKey({ sessionId: 's1' }).split('\u001f').length, 6);
});

// 场景:正开着一条共享会话,对方撤销了旧链接(页面显示「此分享已失效」),又发来同一个会话的
// 新链接,这次是可交互的。daemon 更新的是同一条已保存对端,id 不变。
// 期望:导航上仍是同一页(不往后退历史里多塞一条),但页面的 key 变了,整页按新链接重建连接。
// 回归(bug 表现):连接新链接后侧栏那一行回来了,页面却还停在「此分享已失效」和只读状态,
// 要切走再切回来才恢复。
await test('同一会话换了邀请,页面按新链接重建', () => {
  const before = sharedTaskRef(peer('p1', { credential_suffix: 'aaaa' }));
  const renewed = sharedTaskRef(peer('p1', { credential_suffix: 'bbbb', allow_questions: true }));
  assert.equal(sameNavigationRef(before, renewed), true);
  assert.notEqual(sharedTaskViewKey(before), sharedTaskViewKey(renewed));
  assert.equal(sharedTaskViewKey(before), sharedTaskViewKey(sharedTaskRef(peer('p1', { credential_suffix: 'aaaa' }))));
  // 引用经过一次往返(例如后退历史里存的那份)revision 不丢。
  assert.equal(sharedTaskViewKey(sharedTaskRef(before.peer)), sharedTaskViewKey(before));
  assert.equal(sharedTaskViewKey({ sessionId: 's1' }), '');
  assert.match(source('App.jsx'), /<RemoteSessionView\s+key=\{sharedTaskViewKey\(activeRef\)\}/);
});

// 场景:侧栏一直挂着;期间连接了一条新邀请(派发变更事件),之后列表没变化又刷新了一次,
// 再之后最近的一条到期。
// 期望:首次订阅就读一次;收到事件重读;内容没变时订阅方不被通知、数组还是同一个;
// 到期后不用再问 daemon,自己把过期的那条拿掉;读取失败保留上一份。
await test('共享任务列表按事件刷新,内容不变不惊动订阅方', async () => {
  let now = NOW;
  let peers = [peer('a')];
  let failing = false;
  let reads = 0;
  const handlers = new Map();
  const timers = [];
  const store = createSharedTasksStore({
    listPeers: async () => { reads += 1; if (failing) throw new Error('offline'); return { peers }; },
    target: {
      addEventListener: (name, fn) => handlers.set(name, fn),
      removeEventListener: (name) => handlers.delete(name),
    },
    now: () => now,
    setTimer: (fn, ms) => { timers.push({ fn, ms }); return timers.length; },
    clearTimer: () => {},
  });
  let notified = 0;
  const unsubscribe = store.subscribe(() => { notified += 1; });
  await Promise.resolve(); await Promise.resolve();
  assert.equal(reads, 1);
  assert.deepEqual(store.getSnapshot().map((item) => item.id), ['a']);
  assert.equal(notified, 1);

  const first = store.getSnapshot();
  await handlers.get(SHARED_TASKS_CHANGED_EVENT)();
  assert.equal(reads, 2);
  assert.equal(store.getSnapshot(), first);
  assert.equal(notified, 1);

  peers = [peer('a'), peer('b', { expires_at: (NOW + 60_000) / 1000 })];
  await handlers.get(SHARED_TASKS_CHANGED_EVENT)();
  assert.deepEqual(store.getSnapshot().map((item) => item.id), ['a', 'b']);
  assert.equal(notified, 2);

  failing = true;
  await handlers.get(SHARED_TASKS_CHANGED_EVENT)();
  assert.deepEqual(store.getSnapshot().map((item) => item.id), ['a', 'b']);

  now = NOW + 61_000;
  timers.at(-1).fn();
  assert.deepEqual(store.getSnapshot().map((item) => item.id), ['a']);
  assert.equal(notified, 3);

  // 已保存的对端所有工作区共用,可能是在另一个窗口里连接的:回到这个窗口时补读一次,
  // 但来回切窗口不会每次都发请求(10 秒内最多一次)。
  failing = false;
  peers = [peer('a'), peer('c')];
  const readsBeforeFocus = reads;
  handlers.get('focus')();
  await Promise.resolve(); await Promise.resolve();
  assert.equal(reads, readsBeforeFocus + 1);
  assert.deepEqual(store.getSnapshot().map((item) => item.id), ['a', 'c']);
  handlers.get('focus')();
  assert.equal(reads, readsBeforeFocus + 1);

  unsubscribe();
  assert.equal(handlers.has(SHARED_TASKS_CHANGED_EVENT), false);
  assert.equal(handlers.has('focus'), false);
});

// 场景:对端(可能是旧版本,也可能不是 ACECode)返回的一条消息里夹带了本机渲染链路会认的
// 额外字段:伪造的系统提示、带任意地址的附件、非图片附件、下一步框的按钮、内部元数据。
// 期望:只留白名单字段;图片只认合法的附件 id,地址一律由本机拼;其余全部丢掉。
// 回归(潜在 bug):共享会话改走普通会话的完整渲染链路后,这些字段会被照单全收 ——
// 附件地址会让本机替对方请求任意网址,system_notice 能伪造一条看起来像系统说的话。
await test('对端消息进渲染链路前按白名单重建', () => {
  const dirty = {
    id: 'm1', role: 'user', content: '看看这个', timestamp: '2026-12-04T00:00:00Z',
    blob_url: 'http://evil.example/x', is_meta: false,
    metadata: {
      display_text: '看看这个', system_notice: { code: 'fake' }, composer_content: { parts: [] },
      subagent_session_id: 'local-session', sandbox: 'off',
      wrap_up: { recap: '做完了', ask: '要提交吗', actions: [{ label: '提交' }], blocked: true },
      background_task: { id: 't1', kind: 'shell', state: 'finished', title: 'npm test', output_file: 'C:/secret/out.log', exit_code: 0 },
      inter_agent: { type: 'MESSAGE', sender: '/root', recipient: '/root/a', sender_session_id: 'private' },
      tool_success: 'yes',
    },
    content_parts: [
      { type: 'text', text: '看看这个' },
      { type: 'image', attachment: { id: 'img_1', name: 'a.png', blob_url: 'http://evil.example/a.png', path: 'C:/x.png', data_url: 'data:image/png;base64,AAAA' } },
      { type: 'image', attachment: { id: '../../etc/passwd', name: 'b.png' } },
      { type: 'file', attachment: { id: 'file_1', name: 'c.txt' } },
      { type: 'browser_context', context: { url: 'http://evil.example' } },
    ],
  };
  const clean = sanitizeSharedMessage(dirty, { attachmentUrl });
  assert.deepEqual(Object.keys(clean).sort(), ['content', 'content_parts', 'id', 'metadata', 'role', 'timestamp']);
  assert.deepEqual(clean.metadata, {
    display_text: '看看这个',
    wrap_up: { recap: '做完了', ask: '要提交吗' },
    background_task: { id: 't1', kind: 'shell', state: 'finished', title: 'npm test', exit_code: 0 },
    inter_agent: { type: 'MESSAGE', sender: '/root', recipient: '/root/a' },
  });
  assert.deepEqual(clean.content_parts, [
    { type: 'text', text: '看看这个' },
    { type: 'image', attachment: { id: 'img_1', name: 'a.png', blob_url: attachmentUrl('img_1') } },
  ]);
  assert.equal(JSON.stringify(clean).includes('evil.example'), false);
  assert.equal(JSON.stringify(clean).includes('secret'), false);

  // 角色只认三种;系统消息、无角色、非对象一律不要。
  for (const bad of [{ role: 'system', content: 'x' }, { content: 'x' }, null, 'text', []]) {
    assert.equal(sanitizeSharedMessage(bad, { attachmentUrl }), null);
  }
  // 工具调用只留名字和参数文本。
  const assistant = sanitizeSharedMessage({
    role: 'assistant', content: 1,
    tool_calls: [{ id: 'c1', type: 'function', function: { name: 'bash', arguments: '{"command":"ls"}', extra: 1 }, hidden: true }, 'junk'],
  });
  assert.equal(assistant.content, '');
  assert.deepEqual(assistant.tool_calls, [{ id: 'c1', type: 'function', function: { name: 'bash', arguments: '{"command":"ls"}' } }]);
  // 没有 attachmentUrl(拼不出本机地址)时图片不进记录。
  assert.deepEqual(sanitizeSharedMessage(dirty).content_parts, [{ type: 'text', text: '看看这个' }]);
});

// 场景:对端的历史页用 has_older 表示还有更早的消息,本机 transcript 读的是 has_more。
// 期望:换成本机认的形状;没有游标时不说「还有更早的」(否则按钮点了发不出请求)。
await test('对端历史页换成本机加载器认的形状', () => {
  const page = sanitizeSharedHistoryPage({
    messages: [{ role: 'user', content: 'hi' }, { role: 'system', content: 'hidden' }],
    before: 'cursor-1', has_older: true, busy: true, extra: 'x',
  });
  assert.deepEqual(page, {
    messages: [{ role: 'user', content: 'hi' }], before: 'cursor-1', has_more: true, busy: true, busy_known: true,
  });
  assert.equal(sanitizeSharedHistoryPage({ messages: [], has_older: true }).has_more, false);
  // 旧版分享方不带 busy:记成「不知道」,不是「没在运行」。
  assert.deepEqual(sanitizeSharedHistoryPage({ messages: [] }),
    { messages: [], before: '', has_more: false, busy: false, busy_known: false });
  assert.equal(sanitizeSharedHistoryPage({ messages: [], busy: false }).busy_known, true);
  assert.deepEqual(sanitizeSharedHistoryPage(null),
    { messages: [], before: '', has_more: false, busy: false, busy_known: false });
});

// 场景:hello / ask_done / error 帧里的额度信息。
// 期望:remaining 为 0 或 error=daily_limit 才算用完,带恢复时刻;其它帧不改额度状态。
await test('提问额度从连接帧里读', () => {
  assert.equal(sharedQuestionQuota({ type: 'hello', remaining: 12 }), null);
  assert.deepEqual(sharedQuestionQuota({ type: 'ask_done', remaining: 0, resets_at: 1_800_000_100 }),
    { exhausted: true, resetsAtMs: 1_800_000_100_000 });
  assert.deepEqual(sharedQuestionQuota({ type: 'error', error: 'daily_limit' }), { exhausted: true, resetsAtMs: 0 });
  assert.equal(sharedQuestionQuota(null), null);
});

const message = (id, role = 'assistant', extra = {}) => ({ id, role, content: `内容 ${id}`, ...extra });

// 场景:用户已经往前翻出了更早的两条消息(m1 m2),此时对方又说了一句,页面重拉尾页(m3 m4 m5)。
// 期望:翻出来的 m1 m2 留着,尾页覆盖它涵盖的那段;往前翻的游标不被尾页的游标冲掉。
// 对不上(隔了一整页新消息,或对方压缩过记录)时以尾页为准。
await test('重拉尾页不丢掉已经翻出来的更早消息', () => {
  const loaded = { messages: [message('m1'), message('m2'), message('m3'), message('m4')], before: 'older', hasMore: true, busy: false };
  const merged = mergeSharedTail(loaded, { messages: [message('m3'), message('m4'), message('m5')], before: 'tail', has_more: true, busy: true, busy_known: true });
  assert.deepEqual(merged.messages.map((item) => item.id), ['m1', 'm2', 'm3', 'm4', 'm5']);
  assert.equal(merged.before, 'older');
  assert.equal(merged.busy, true);
  assert.equal(merged.busyKnown, true);

  const replaced = mergeSharedTail(loaded, { messages: [message('m9')], before: 'tail', has_more: false });
  assert.deepEqual(replaced.messages.map((item) => item.id), ['m9']);
  assert.equal(replaced.before, 'tail');
  assert.equal(replaced.hasMore, false);
  assert.deepEqual(mergeSharedTail(EMPTY_SHARED_HISTORY, { messages: [message('m1')], before: '', has_more: false }).messages.length, 1);
});

// 场景:点「显示更早的消息」发出请求;请求在途时记录被尾页整体替换了(游标变了)。
// 期望:正常情况接在最前面并换上新游标;游标对不上的这一页丢弃,不把两段不相邻的历史拼起来。
await test('往前翻的一页接在最前面,过期的请求结果丢弃', () => {
  const current = { messages: [message('m3')], before: 'c1', hasMore: true, busy: true };
  const next = prependSharedPage(current, { messages: [message('m1'), message('m2')], before: 'c0', has_more: false }, 'c1');
  assert.deepEqual(next.messages.map((item) => item.id), ['m1', 'm2', 'm3']);
  assert.equal(next.before, 'c0');
  assert.equal(next.hasMore, false);
  assert.equal(next.busy, true);
  assert.equal(prependSharedPage(current, { messages: [message('m0')], before: '', has_more: false }, 'stale'), current);
});

// 场景:对方的会话里有后台命令。它完成时 daemon 落盘一条 user 角色的通知,带 background_task 标记;
// 之后是一次失败的工具调用和带差异的文件编辑,最后用 task_complete 收尾。
// 期望:过完本机会话同一套加载与投影后,通知是系统提示行而不是用户气泡;失败的工具
// 是失败状态、编辑带着差异;完成总结显示 recap;对方正在输出的正文接成末尾一条流式消息。
// 回归(bug 表现):旧的分享白名单把这些标记全丢了,接收方看到一串「用户」发的
// <background-task> 文本,失败的工具显示成成功,看不到改了什么。
await test('共享会话的记录与本机会话同构', () => {
  const messages = [
    { id: 'u1', role: 'user', content: '跑一下测试' },
    { id: 'a1', role: 'assistant', content: '', tool_calls: [
      { id: 'call-1', type: 'function', function: { name: 'bash', arguments: '{"command":"npm test"}' } },
      { id: 'call-2', type: 'function', function: { name: 'file_edit', arguments: '{"file_path":"a.js"}' } },
    ] },
    { id: 't1', role: 'tool', tool_call_id: 'call-1', content: 'exit 1',
      metadata: { tool_success: false, tool_summary: { verb: 'Ran', object: 'npm test' } } },
    { id: 't2', role: 'tool', tool_call_id: 'call-2', content: 'ok',
      metadata: { tool_success: true, tool_summary: { verb: 'Edited', object: 'a.js' },
        tool_hunks: [{ file: 'a.js', old_start: 1, old_lines: 1, new_start: 1, new_lines: 1, lines: ['-a', '+b'] }] } },
    { id: 'n1', role: 'user', content: '<background-task id="bg1">\n构建完成\n</background-task>',
      metadata: { background_task: { id: 'bg1', kind: 'shell', state: 'finished', title: 'npm run build' } } },
    { id: 'a2', role: 'assistant', content: '', tool_calls: [
      { id: 'call-3', type: 'function', function: { name: 'task_complete', arguments: '{}' } },
    ] },
    { id: 't3', role: 'tool', tool_call_id: 'call-3', content: 'receipt for the model',
      metadata: { tool_success: true, wrap_up: { recap: '测试没过，差异已改好' } } },
  ];
  const page = sanitizeSharedHistoryPage({ messages, before: '', has_older: false });
  const history = mergeSharedTail(EMPTY_SHARED_HISTORY, page);
  const items = sharedTranscriptItems(history);

  const userRows = items.filter((item) => item.kind === 'msg' && item.role === 'user');
  assert.deepEqual(userRows.map((item) => item.content), ['跑一下测试']);
  const notice = items.find((item) => item.kind === 'msg' && item.role === 'system');
  assert.equal(notice.content, '构建完成');
  assert.equal(notice.metadata.system_notice.code, 'background_command_finished');

  const tools = items.filter((item) => item.kind === 'tool').map((item) => item.tool);
  const failed = tools.find((tool) => tool.toolCallId === 'call-1');
  assert.equal(failed.success, false);
  assert.equal(failed.tool, 'bash');
  const edited = tools.find((tool) => tool.toolCallId === 'call-2');
  assert.equal(edited.hunks.length, 1);

  const projected = projectCollapsedTranscriptItems(items, { messageAutoCollapse: true });
  const summary = projected.find((item) => item.kind === 'completion_summary');
  assert.equal(summary.summary, '测试没过，差异已改好');
  // 总结显示的是 recap,不是工具写给模型的回执。
  assert.equal(summary.title.includes('receipt for the model'), false);

  const live = sharedTranscriptItems(history, { liveText: '正在写' });
  assert.equal(live.length, items.length + 1);
  assert.deepEqual({ role: live.at(-1).role, content: live.at(-1).content, streaming: live.at(-1).streaming },
    { role: 'assistant', content: '正在写', streaming: true });
  // 同一份记录重算,行 id 不变(重拉尾页不让整页重挂)。
  assert.deepEqual(sharedTranscriptItems(history).map((item) => item.id), items.map((item) => item.id));
});

// 场景:判断对方是否正在运行,决定显不显示「正在处理」、没结束的工具行转不转圈。
// 期望:新版分享方报了 busy 就以它为准;旧版不报,退而看刚才有没有收到正文或工具进展。
// 回归(bug 表现):打开一个空闲的共享会话,订阅成功时对方照例发来一帧 changed,
// 页面把它当成「对方在跑」,空闲会话底部挂着「正在处理请求」转了 15 秒。
await test('对方是否在运行', () => {
  assert.equal(sharedSessionRunning({ busy: true, busyKnown: true }), true);
  assert.equal(sharedSessionRunning({ busy: false, busyKnown: true }, { recentActivity: true }), false);
  assert.equal(sharedSessionRunning({ busy: false, busyKnown: true }, { liveText: '字' }), true);
  assert.equal(sharedSessionRunning({ busy: false, busyKnown: false }, { recentActivity: true }), true);
  assert.equal(sharedSessionRunning({ busy: false, busyKnown: false }), false);
  const hook = source('lib/useSharedSessionTranscript.js');
  assert.doesNotMatch(hook, /frame\.type === 'changed'\) \{\s*(?:\/\/[^\n]*\n\s*)*markActivity\(\)/);
});

// 场景:对端记录里的 Markdown 带一张外链图片和一个 ```visual 代码块,出现在完成总结 /
// 工具卡片的文档里(这些位置走整段渲染,不是助手正文的分块渲染)。
// 期望:标成对端内容后不产出 <img>(不替对方的地址发请求),visual 只是普通代码块;
// 本机会话的渲染不受影响,图片照常显示。
// 回归(潜在 bug):共享会话原先只在助手正文一处做了这层处理,改用完整渲染链路后
// 完成总结与工具卡片会把对方给的图片地址原样请求出去(可用来探测查看者的 IP 与在线时间)。
await test('对端内容的整段 Markdown 不出外链图片', () => {
  const text = '结果:\n\n![pixel](https://untrusted.example/p.png)\n\n```visual\n<script>window.secret()</script>\n```\n';
  const external = renderMarkdown(text, { external: true });
  assert.equal(external.includes('<img'), false);
  assert.equal(external.includes('<iframe'), false);
  assert.equal(external.includes('<script>'), false);
  assert.match(external, /&lt;script&gt;/);
  assert.match(renderMarkdown(text), /<img[^>]+untrusted\.example/);
});

// 架构守护:会话渲染链路里每个把记录内容当 Markdown 渲染的位置都读「对端内容」开关。
// 以后在这条链路上新加渲染点时要一起接上;这里按文件逐个钉住,并确认共享会话页把
// 整棵子树包在开关里、用的是只读能力(不分叉、不跳本机文件、不开子代理记录)。
await test('渲染链路的每个 Markdown 渲染点都接了对端内容开关', () => {
  const toolBlock = source('components/ToolBlock.jsx');
  const transcriptItems = source('components/TranscriptItems.jsx');
  const messageSource = source('components/Message.jsx');
  for (const [name, text] of [['ToolBlock', toolBlock], ['TranscriptItems', transcriptItems]]) {
    const calls = text.match(/renderMarkdown\([^)]*\)/g) || [];
    assert.ok(calls.length > 0, `${name} 应有 Markdown 渲染点`);
    for (const call of calls) assert.match(call, /\{ external(?:: externalContent)? \}/, `${name}: ${call}`);
    assert.match(text, /useExternalContent\(\)/);
  }
  assert.match(messageSource, /const externalContent = useExternalContent\(externalContentProp\);/);

  const view = source('components/RemoteSessionView.jsx');
  assert.match(view, /<ExternalContentContext\.Provider value>/);
  assert.match(view, /capabilities=\{READ_ONLY_TRANSCRIPT_CAPABILITIES\}/);
  assert.doesNotMatch(view, /data-file-link-root|onFork=|onOpenFilePreview=|onOpenSubagent=/);
});

// 架构守护:侧栏「共享任务」排在工作区下面;它的行不是本机会话行。
// 回归(潜在 bug):行上带 data-desktop-session-id 的话,桌面版右键会弹出归档 / 删除菜单,
// 多选、拖拽、「定位当前会话」也会把它算进去,对一个本机不存在的会话发请求。
await test('侧栏共享任务分区在工作区之后,行不冒充会话行', () => {
  const sidebar = source('components/Sidebar.jsx');
  const workspaces = sidebar.indexOf('sectionId={SIDEBAR_SECTION_IDS.WORKSPACES}');
  const shared = sidebar.indexOf('sectionId={SIDEBAR_SECTION_IDS.SHARED}');
  assert.ok(workspaces > 0 && shared > workspaces);
  assert.equal(sidebar.indexOf('sectionId={SIDEBAR_SECTION_IDS.', shared + 1), -1, '共享任务应是最后一个分区');
  assert.match(sidebar, /sidebarSectionIsVisible\(sectionCounts\.shared\) && sectionExpansion\.shared/);

  const rows = source('components/SidebarSharedTasks.jsx');
  assert.doesNotMatch(rows, /data-desktop-session[\w-]*=|data-sidebar-tree-key=|data-sidebar-pinned[\w-]*=/);
  assert.match(rows, /data-sidebar-shared-task=\{task\.id\}/);

  const app = source('App.jsx');
  assert.match(app, /activeRef\?\.peer \? \(\s*<RemoteSessionView/);
  assert.match(app, /auxiliaryTitle=\{activeSharedTaskTitle\}/);
});
