import assert from 'node:assert/strict';
import {
  applyTranscriptReplayEvents,
  canLiveMonitorSession,
  createTranscriptState,
  lastAssistantText,
  loadTranscriptHistory,
  mergeTranscriptHistoryPage,
  normalizeTurnNetDiffRecord,
  isTranscriptActivelyRunning,
  preserveLiveAssistantTailOnLoad,
  preserveLiveRuntimeOnLoad,
  projectCompactTranscriptItems,
  reduceTranscriptEvent,
  replaySinceForLiveCatchup,
  transcriptDisplayTitle,
} from './sessionTranscript.js';
import { projectCollapsedTranscriptItems } from './transcriptProjection.js';
import { createdFileSource } from './createdFileSource.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

function reduceMany(events, initial = createTranscriptState()) {
  return events.reduce((state, event) => reduceTranscriptEvent(state, event).state, initial);
}

function persistedToolCall(id, name, argumentsText, index = undefined) {
  const call = {
    id,
    type: 'function',
    function: { name, arguments: argumentsText },
  };
  if (index != null) call.index = index;
  return call;
}

function projectLoadedItems(items) {
  return projectCollapsedTranscriptItems(items, { deferTrailingToolSummary: true });
}

function turnTimingMessage(userMessageUuid, durationMs, status = 'completed') {
  return {
    id: `timing-${userMessageUuid}`,
    role: 'system',
    content: '[Turn timing]',
    timestamp: '2026-06-04T00:00:05Z',
    metadata: {
      transcript_only: true,
      turn_timing: {
        user_message_uuid: userMessageUuid,
        started_at_ms: 1000,
        completed_at_ms: 1000 + durationMs,
        duration_ms: durationMs,
        status,
      },
    },
  };
}

run('history load 去重已持久化 replay message 并保留顺序', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'hello', ts: 1 },
      { id: 'a1', role: 'assistant', content: 'done', ts: 2 },
    ],
    events: [
      { type: 'token', payload: { text: 'do' }, seq: 3 },
      { type: 'message', payload: { id: 'a1', role: 'assistant', content: 'done' }, seq: 4 },
      { type: 'message', payload: { id: 'u2', role: 'user', content: 'next' }, seq: 5 },
    ],
  }).state;
  assert.equal(loaded.items.length, 3);
  assert.deepEqual(loaded.items.map((item) => item.content), ['hello', 'done', 'next']);
  assert.equal(loaded.lastSeq, 5);
});

run('history load 使用持久 timestamp 而不是页面加载时间', () => {
  const userTs = '2026-05-01T01:02:03Z';
  const assistantTs = '2026-05-01T01:02:05Z';
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'old prompt', timestamp: userTs },
      { id: 'a1', role: 'assistant', content: 'old answer', timestamp: assistantTs },
    ],
    events: [],
  }).state;

  assert.equal(loaded.items[0].ts, Date.parse(userTs));
  assert.equal(loaded.items[1].ts, Date.parse(assistantTs));
});

// 按真实落盘形状构造:user / system 行带 timestamp,assistant / tool 行没有(服务端
// 的消息 id 依赖空 timestamp,刻意不落)。
function persistedTurnWithoutAssistantTimestamps() {
  return [
    { id: 'u-1', role: 'user', content: 'do work', timestamp: '2026-06-01T08:00:00Z' },
    { id: 'cp-1', role: 'system', content: '[File checkpoint]', is_meta: true, timestamp: '2026-06-01T08:00:00Z' },
    { id: 'ctx-1', role: 'user', content: '<request-context-update>', is_meta: true },
    { id: 'a-1', role: 'assistant', content: '', tool_calls: [{ id: 'call-1', type: 'function', function: { name: 'file_read', arguments: '{}' } }] },
    { id: 'tool-1', role: 'tool', tool_call_id: 'call-1', content: 'read file', metadata: { tool_summary: { verb: 'Read', object: 'src/a.js', metrics: [] } } },
    { id: 'cp-2', role: 'system', content: '[File checkpoint]', is_meta: true, timestamp: '2026-06-01T08:00:20Z' },
    {
      id: 'done-1',
      role: 'tool',
      tool: 'task_complete',
      content: 'done',
      metadata: { tool_summary: { verb: 'complete', object: 'task', metrics: [{ label: 'summary', value: 'done' }] } },
    },
    { id: 'a-final', role: 'assistant', content: 'all done' },
    { ...turnTimingMessage('u-1', 30000), timestamp: '2026-06-01T08:00:30Z' },
  ];
}

// 触发场景:重开三天前的会话,历史里 assistant / tool 行没有 timestamp。
// 期望行为:最终回复与完成总结取同回合之后带时间的行([Turn timing] = 回合结束时刻),
// 不借下一回合 user 行的时间。
// 回归测试:曾经兜底成页面加载时刻,所有回复与「下一步」框都显示「刚刚」。
run('history load 给没有 timestamp 的 assistant / tool 行按同回合推断时间', () => {
  const turnEnd = Date.parse('2026-06-01T08:00:30Z');
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      ...persistedTurnWithoutAssistantTimestamps(),
      { id: 'u-2', role: 'user', content: 'three days later', timestamp: '2026-06-04T09:00:00Z' },
    ],
    events: [],
  }).state;

  const finalReply = loaded.items.find((item) => item.messageId === 'a-final');
  assert.equal(finalReply.ts, turnEnd);
  const toolRow = loaded.items.find((item) => item.messageId === 'tool-1');
  assert.equal(toolRow.ts, Date.parse('2026-06-01T08:00:20Z'));
  assert.equal(loaded.items.find((item) => item.messageId === 'u-2').ts, Date.parse('2026-06-04T09:00:00Z'));

  // 最后一个回合的 task_complete 单独投影成完成总结(「下一步」框),它的时间也来自回合结束。
  const lastTurn = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: persistedTurnWithoutAssistantTimestamps(),
    events: [],
  }).state;
  const completion = projectLoadedItems(lastTurn.items).find((item) => item.kind === 'completion_summary');
  assert.equal(completion.ts, turnEnd);
});

// 触发场景:回合还在跑(或这一页到头),assistant 行后面没有任何带时间的行。
// 期望行为:退回同回合前面最近一条带时间的行,而不是页面加载时刻。
run('history load 回合未结束时 assistant 行退回前一条带时间的消息', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: persistedTurnWithoutAssistantTimestamps().slice(0, 5),
    events: [],
  }).state;

  const toolRow = loaded.items.find((item) => item.messageId === 'tool-1');
  assert.equal(toolRow.ts, Date.parse('2026-06-01T08:00:00Z'));
});

// 触发场景:旧会话或被中断的回合没有 [Turn timing] 行,最终回复后面直接是三天后的下一条 user。
// 期望行为:回合边界不往后借时间,退回同回合前面最近的检查点,而不是显示成三天后。
run('history load 推断时间不跨过下一回合的 user 行', () => {
  const withoutTiming = persistedTurnWithoutAssistantTimestamps().slice(0, -1);
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      ...withoutTiming,
      { id: 'u-2', role: 'user', content: 'three days later', timestamp: '2026-06-04T09:00:00Z' },
    ],
    events: [],
  }).state;

  const finalReply = loaded.items.find((item) => item.messageId === 'a-final');
  assert.equal(finalReply.ts, Date.parse('2026-06-01T08:00:20Z'));
});

// 触发场景:向上翻页,较早一页与已加载的尾页拼接。
// 期望行为:翻页合并同样按页内推断,不出现页面加载时刻。
run('history 翻页合并的 assistant 行同样按同回合推断时间', () => {
  const tail = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [{ id: 'u-2', role: 'user', content: 'later', timestamp: '2026-06-04T09:00:00Z' }],
    events: [],
  }).state;
  const merged = mergeTranscriptHistoryPage(tail, {
    messages: persistedTurnWithoutAssistantTimestamps(),
    before: '',
    has_more: false,
  }, 'before');

  const finalReply = merged.items.find((item) => item.messageId === 'a-final');
  assert.equal(finalReply.ts, Date.parse('2026-06-01T08:00:30Z'));
});

run('history load 后完成的压缩通知恢复为一个折叠投影', () => {
  const operationId = '019f85aa-3a00-7000-8000-000000000003';
  const compactMessage = (id, stage, content, complete = false) => ({
    id,
    role: 'system',
    content,
    metadata: {
      transcript_only: true,
      compact_notice: true,
      compact_notice_id: operationId,
      compact_notice_stage: stage,
      compact_notice_complete: complete,
    },
  });
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      compactMessage('c1', 'progress', 'Compacting conversation...'),
      compactMessage('c2', 'summary', '[Conversation summary]\nlong summary'),
      compactMessage('c3', 'warning', 'Heads up', true),
    ],
    events: [],
  }).state;

  const projected = projectLoadedItems(loaded.items);
  assert.equal(projected.length, 1);
  assert.equal(projected[0].metadata.system_notice.code, 'context_compacted');
  assert.equal(projected[0].metadata.compact_notice_complete, true);
  assert.match(projected[0].content, /long summary/);
});

run('live compact 消息到达完成边界后合并为一个折叠投影', () => {
  const operationId = '019f85aa-3a00-7000-8000-000000000004';
  const event = (seq, stage, content, complete = false) => ({
    type: 'message',
    seq,
    payload: {
      id: `live-compact-${seq}`,
      role: 'system',
      content,
      metadata: {
        transcript_only: true,
        compact_notice: true,
        compact_notice_id: operationId,
        compact_notice_stage: stage,
        compact_notice_complete: complete,
      },
    },
  });
  const live = reduceMany([
    event(1, 'progress', 'Compacting conversation...'),
    event(2, 'summary', '[Conversation summary]\nlong summary'),
    event(3, 'warning', 'Heads up', true),
  ]);

  const projected = projectLoadedItems(live.items);
  assert.equal(projected.length, 1);
  assert.equal(projected[0].metadata.system_notice.code, 'context_compacted');
  assert.deepEqual(projected[0].coveredItemIds, [1, 2, 3]);
});

run('assistant token streaming 被 final message 替换', () => {
  const state = reduceMany([
    { type: 'token', payload: { text: 'hel' }, seq: 1 },
    { type: 'token', payload: { text: 'lo' }, seq: 2 },
    { type: 'message', payload: { id: 'a1', role: 'assistant', content: 'hello final' }, seq: 3 },
  ]);
  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].content, 'hello final');
  assert.equal(state.items[0].streaming, false);
  assert.equal(state.streamingId, null);
});

run('assistant final message 覆盖尾部已结束的 stream draft', () => {
  const draft = reduceMany([
    { type: 'token', payload: { text: '### 2直接挂\n```' }, seq: 1 },
    { type: 'done', payload: {}, seq: 2 },
  ]);
  assert.equal(draft.streamingId, null);
  assert.equal(draft.items[0].streamDraft, true);
  assert.equal(draft.items[0].streaming, false);

  const state = reduceTranscriptEvent(draft, {
    type: 'message',
    payload: {
      id: 'a1',
      role: 'assistant',
      content: '2. `mkdir && move` 一步执行直接挂\n\n```cmd\nmkdir docs && move file docs\n```',
    },
    seq: 3,
  }).state;

  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].messageId, 'a1');
  assert.equal(state.items[0].streamDraft, false);
  assert.equal(state.items[0].content, '2. `mkdir && move` 一步执行直接挂\n\n```cmd\nmkdir docs && move file docs\n```');
});

run('assistant final message 不跨 tool 边界替换旧 stream draft', () => {
  const state = reduceMany([
    { type: 'token', payload: { text: '先检查' }, seq: 1 },
    { type: 'tool_start', payload: { tool: 'bash', tool_call_id: 'call-1', args: { cmd: 'pwd' } }, seq: 2 },
    { type: 'message', payload: { id: 'a1', role: 'assistant', content: '最终答案' }, seq: 3 },
  ]);

  assert.equal(state.items.length, 3);
  assert.equal(state.items[0].content, '先检查');
  assert.equal(state.items[0].streaming, false);
  assert.equal(state.items[1].kind, 'tool');
  assert.equal(state.items[2].content, '最终答案');
});

run('重复 replay 的 token seq 不会重复追加 streaming 文本', () => {
  let state = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'work', ts: 1 },
    ],
    events: [
      { type: 'token', payload: { text: 'hel' }, seq: 2 },
      { type: 'token', payload: { text: 'lo' }, seq: 3 },
    ],
  }).state;

  state = reduceTranscriptEvent(state, { type: 'token', payload: { text: 'hel' }, seq: 2 }).state;
  state = reduceTranscriptEvent(state, { type: 'token', payload: { text: 'lo' }, seq: 3 }).state;
  state = reduceTranscriptEvent(state, { type: 'token', payload: { text: '!' }, seq: 4 }).state;

  assert.equal(state.lastSeq, 4);
  assert.deepEqual(state.items.map((item) => item.content), ['work', 'hello!']);
});

run('history load 不继承被旧快照覆盖的 live seq 水位', () => {
  const live = reduceMany([
    { type: 'message', payload: { id: 'u1', role: 'user', content: 'work' }, seq: 1 },
    { type: 'token', payload: { text: 'partial' }, seq: 2 },
  ]);

  const loaded = loadTranscriptHistory(live, {
    messages: [
      { id: 'u1', role: 'user', content: 'work', ts: 1 },
    ],
    events: [],
  }).state;

  assert.equal(loaded.lastSeq, 0);
  const final = reduceTranscriptEvent(loaded, {
    type: 'message',
    payload: { id: 'a1', role: 'assistant', content: 'final answer' },
    seq: 2,
  }).state;
  assert.deepEqual(final.items.map((item) => item.content), ['work', 'final answer']);
});

run('live 补拉只在必要时发生:busy 从 1 起、idle 完全跳过、有游标按游标续', () => {
  assert.equal(replaySinceForLiveCatchup({ isLive: false, loadedSeq: 0 }), null);
  assert.equal(replaySinceForLiveCatchup({ isLive: false, loadedSeq: 0, busy: true }), null);
  // idle 会话初始加载:磁盘历史已完整,since=1 会让 daemon 全量回放 1024 条
  // 事件环形缓冲、前端逐条 reduce —— 纯冗余,必须跳过。
  assert.equal(replaySinceForLiveCatchup({ isLive: true, loadedSeq: 0 }), null);
  assert.equal(replaySinceForLiveCatchup({ isLive: true, loadedSeq: 0, busy: false }), null);
  // busy 会话:进行中回合的流式草稿只存在于事件流里,必须从 1 全量补拉重建。
  assert.equal(replaySinceForLiveCatchup({ isLive: true, loadedSeq: 0, busy: true }), 1);
  // 已有事件游标(WS 重连场景):无论 busy 与否都从游标处续传。
  assert.equal(replaySinceForLiveCatchup({ isLive: true, loadedSeq: 42 }), 42);
  assert.equal(replaySinceForLiveCatchup({ isLive: true, loadedSeq: 42, busy: true }), 42);
});

run('live catch-up replay 丢弃已持久化 message 前的旧 token', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'work', ts: 1 },
      { id: 'a1', role: 'assistant', content: 'final persisted', ts: 2 },
    ],
    events: [],
  }).state;

  const replayed = applyTranscriptReplayEvents(loaded, [
    { type: 'token', payload: { text: 'partial stale ' }, seq: 2 },
    { type: 'message', payload: { id: 'a1', role: 'assistant', content: 'final persisted' }, seq: 3 },
  ]).state;

  assert.deepEqual(replayed.items.map((item) => item.content), ['work', 'final persisted']);
  assert.equal(replayed.lastSeq, 3);
});

// daemon 真实事件序:token… → usage(chat_stream 一返回就 emit)→ assistant message
//(execute_tool_calls / 文本回合收尾才发)。回放整个事件环时,usage 夹在两者之间。
function usageEvent(seq) {
  return {
    type: 'usage',
    payload: { prompt_tokens: 10, completion_tokens: 5, total_tokens: 15, has_data: true },
    seq,
    replayed: true,
  };
}

run('live catch-up replay:token 与已持久化 message 之间夹着 usage 也不把上一轮正文复制一份', () => {
  // 回归 bug(desktop 反馈):用户答完问题 / 发出新一轮消息后,AI 上一轮回答过的整段
  // 正文在用户消息后面又出现一次,切走再切回来才消失。
  // 触发场景:切进正在运行的会话 → REST 历史已含上一轮 [U1, A1, U2],busy 触发
  // since=1 全量回放;环里 A1 的 token 后面先是 usage 再是 A1 的 message 事件。
  // 旧实现遇到 usage 就把攒着的 token flush 成新草稿,紧接着那条按 id 判重的 message
  // 事件又走「草稿定稿」分支,把草稿变成 A1 的第二份。
  // 期望:token 一直攒到 message 事件,判重命中即整体丢弃;A1 只出现一次,
  // 且当前回合真正未落盘的流式草稿 A2 仍被重建出来。
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'hello', ts: 1 },
      { id: 'a1', role: 'assistant', content: 'A1 long answer', ts: 2 },
      { id: 'u2', role: 'user', content: 'my answer', ts: 3 },
    ],
    busy: true,
  }).state;

  const replayed = applyTranscriptReplayEvents(loaded, [
    { type: 'busy_changed', payload: { busy: true }, seq: 1, replayed: true },
    { type: 'message', payload: { id: 'u1', role: 'user', content: 'hello' }, seq: 2, replayed: true },
    { type: 'model_step_start', payload: { step_index: 1 }, seq: 3, replayed: true },
    { type: 'token', payload: { text: 'A1 long' }, seq: 4, replayed: true },
    { type: 'token', payload: { text: ' answer' }, seq: 5, replayed: true },
    usageEvent(6),
    { type: 'message', payload: { id: 'a1', role: 'assistant', content: 'A1 long answer' }, seq: 7, replayed: true },
    { type: 'model_step_finish', payload: { step_index: 1, reason: 'stop' }, seq: 8, replayed: true },
    { type: 'busy_changed', payload: { busy: false }, seq: 9, replayed: true },
    { type: 'done', payload: {}, seq: 10, replayed: true },
    { type: 'busy_changed', payload: { busy: true }, seq: 11, replayed: true },
    { type: 'message', payload: { id: 'u2', role: 'user', content: 'my answer' }, seq: 12, replayed: true },
    { type: 'model_step_start', payload: { step_index: 1 }, seq: 13, replayed: true },
    { type: 'token', payload: { text: 'A2 partial' }, seq: 14, replayed: true },
  ]).state;

  assert.deepEqual(
    replayed.items.map((item) => `${item.role}:${item.content}`),
    ['user:hello', 'assistant:A1 long answer', 'user:my answer', 'assistant:A2 partial'],
  );
  assert.equal(replayed.items.filter((item) => item.messageId === 'a1').length, 1);
  assert.equal(replayed.items[3].streaming, true);
  assert.equal(replayed.busy, true);
  assert.equal(replayed.tokenUsage.totalTokens, 15);
  assert.equal(replayed.lastSeq, 14);
});

run('live catch-up replay:工具回合里 token 后面的 tool_planning 进度事件同样不提前 flush', () => {
  // 触发场景:AskUserQuestion 等工具回合,模型先出正文再出工具调用增量,增量期间
  // 会 emit agent_progress(tool_planning),然后才是 assistant message → tool_start。
  // 期望:正文只出现一次,tool 条目仍排在正文之后(tool_start 仍会先 flush 草稿)。
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'hello', ts: 1 },
      {
        id: 'a1',
        role: 'assistant',
        content: 'let me ask',
        ts: 2,
        tool_calls: [persistedToolCall('call-1', 'AskUserQuestion', '{"questions":[]}')],
      },
    ],
    busy: true,
  }).state;

  const replayed = applyTranscriptReplayEvents(loaded, [
    { type: 'token', payload: { text: 'let me' }, seq: 2, replayed: true },
    { type: 'token', payload: { text: ' ask' }, seq: 3, replayed: true },
    { type: 'agent_progress', payload: { phase: 'tool_planning', label: '正在准备调用 AskUserQuestion' }, seq: 4, replayed: true },
    usageEvent(5),
    { type: 'message', payload: { id: 'a1', role: 'assistant', content: 'let me ask' }, seq: 6, replayed: true },
    { type: 'tool_start', payload: { tool: 'AskUserQuestion', tool_call_id: 'call-1', args: {} }, seq: 7, replayed: true },
    { type: 'question_request', payload: { request_id: 'q1', questions: [] }, seq: 8, replayed: true },
  ]).state;

  const assistantItems = replayed.items.filter((item) => item.kind === 'msg' && item.role === 'assistant');
  assert.equal(assistantItems.length, 1);
  assert.equal(assistantItems[0].content, 'let me ask');
  const toolIndex = replayed.items.findIndex((item) => item.kind === 'tool');
  assert.ok(toolIndex > replayed.items.indexOf(assistantItems[0]));
  assert.equal(replayed.items[toolIndex].tool.isDone, false);
});

run('history load 的事件回放:usage 不再把已持久化 message 的 token 提前 flush 成草稿', () => {
  // 与上面同根:loadTranscriptHistory 的事件循环只按 (role, content) 判重并跳过
  // message 事件;若 token 已被 usage 提前 flush,跳过后那条草稿永远留在末尾。
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'hello', ts: 1 },
      { id: 'a1', role: 'assistant', content: 'done', ts: 2 },
    ],
    events: [
      { type: 'token', payload: { text: 'do' }, seq: 3, replayed: true },
      { type: 'token', payload: { text: 'ne' }, seq: 4, replayed: true },
      usageEvent(5),
      { type: 'message', payload: { id: 'a1', role: 'assistant', content: 'done' }, seq: 6, replayed: true },
      { type: 'busy_changed', payload: { busy: false }, seq: 7, replayed: true },
    ],
  }).state;

  assert.deepEqual(loaded.items.map((item) => item.content), ['hello', 'done']);
  assert.equal(loaded.streamingId, null);
  assert.equal(loaded.tokenUsage.totalTokens, 15);
  assert.equal(loaded.lastSeq, 7);
});

run('回放时攒着的 token 仍在 busy_changed / turn_aborted 等收尾事件前 flush 成草稿', () => {
  // 边界:被中断的回合没有 assistant message 事件,已流出的正文只能靠 token 重建。
  // 不能因为「不再逢事件就 flush」把这段正文吞掉。
  const replayed = applyTranscriptReplayEvents(createTranscriptState(), [
    { type: 'busy_changed', payload: { busy: true }, seq: 1, replayed: true },
    { type: 'token', payload: { text: 'partial before abort' }, seq: 2, replayed: true },
    usageEvent(3),
    { type: 'turn_aborted', payload: { reason: '用户已终止本轮任务' }, seq: 4, replayed: true },
  ]).state;

  assert.deepEqual(
    replayed.items.map((item) => `${item.kind}:${item.content}`),
    ['msg:partial before abort', 'termination_notice:用户已终止本轮任务'],
  );
  assert.equal(replayed.items[0].streaming, false);
  // 推迟应用的 token(seq 2)不能被 usage(seq 3)推高的水位当成过期帧丢掉,
  // 而 flush 之后水位也不能倒退回 2。
  assert.equal(replayed.lastSeq, 4);
});

run('WS 旧游标回放:REST 已含的 assistant 被 replayed token+message 重放时不产生第二份', () => {
  // 触发场景:切走期间会话跑完一轮,切回来时 REST 历史先到、WS 再按 sessionStorage
  // 里的旧游标回放那一轮的 token 与 message(逐条走 reduceTranscriptEvent,没有
  // 批量回放的判重)。旧实现:token 流成新草稿,replayed message 把草稿定稿 → 两份。
  // 期望:replayed 的 message 命中已有条目时丢弃草稿、原位更新(吸收 metadata)。
  let state = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'hello', ts: 1 },
      { id: 'a1', role: 'assistant', content: 'A1 long answer', ts: 2 },
    ],
    events: [],
  }).state;
  assert.equal(state.lastSeq, 0);

  state = reduceMany([
    { type: 'busy_changed', payload: { busy: true }, seq: 1, replayed: true },
    { type: 'message', payload: { id: 'u1', role: 'user', content: 'hello' }, seq: 2, replayed: true },
    { type: 'token', payload: { text: 'A1 long' }, seq: 3, replayed: true },
    { type: 'token', payload: { text: ' answer' }, seq: 4, replayed: true },
    usageEvent(5),
    {
      type: 'message',
      payload: { id: 'a1', role: 'assistant', content: 'A1 long answer', metadata: { finish_reason: 'stop' } },
      seq: 6,
      replayed: true,
    },
    { type: 'busy_changed', payload: { busy: false }, seq: 7, replayed: true },
    { type: 'done', payload: {}, seq: 8, replayed: true },
  ], state);

  assert.deepEqual(state.items.map((item) => item.content), ['hello', 'A1 long answer']);
  assert.equal(state.items[1].messageId, 'a1');
  assert.deepEqual(state.items[1].metadata, { finish_reason: 'stop' });
  assert.equal(state.streamingId, null);
  assert.equal(state.busy, false);
});

run('live catch-up replay:本回合已落盘的工具结果(含答完的 AskUserQuestion)不再追加第二条工具项', () => {
  // 触发场景:用户答完 AskUserQuestion 后模型继续工作(仍 busy),此时切走再切回。
  // REST 历史已含落盘的 tool 结果(带 ask_user_question_result),since=1 回放又送来
  // 同一 call id 的 tool_start / tool_end。旧实现:tool_start 无条件追加新条目,
  // 问答卡片出现两张(多工具回合里每个已完成工具都翻倍)。
  // 期望:回放的 tool_start 绑到已有条目,tool_end 原位更新;工具项只有一条。
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'hello', ts: 1 },
      {
        id: 'a1',
        role: 'assistant',
        content: 'let me ask',
        ts: 2,
        tool_calls: [persistedToolCall('call-1', 'AskUserQuestion', '{"questions":[]}')],
      },
      {
        id: 't1',
        role: 'tool',
        tool_call_id: 'call-1',
        content: 'answered',
        ts: 3,
        metadata: {
          tool_success: true,
          ask_user_question_result: { items: [{ question: 'q', answer: 'yes' }] },
        },
      },
    ],
    busy: true,
  }).state;

  const replayed = applyTranscriptReplayEvents(loaded, [
    { type: 'token', payload: { text: 'let me ask' }, seq: 2, replayed: true },
    usageEvent(3),
    { type: 'message', payload: { id: 'a1', role: 'assistant', content: 'let me ask' }, seq: 4, replayed: true },
    { type: 'tool_start', payload: { tool: 'AskUserQuestion', tool_call_id: 'call-1', args: {} }, seq: 5, replayed: true },
    {
      type: 'tool_end',
      payload: {
        tool: 'AskUserQuestion',
        tool_call_id: 'call-1',
        success: true,
        elapsed_seconds: 12,
        metadata: { ask_user_question_result: { items: [{ question: 'q', answer: 'yes' }] } },
      },
      seq: 6,
      replayed: true,
    },
    { type: 'token', payload: { text: 'B partial' }, seq: 7, replayed: true },
  ]).state;

  const toolItems = replayed.items.filter((item) => item.kind === 'tool');
  assert.equal(toolItems.length, 1);
  assert.equal(toolItems[0].messageId, 't1');
  assert.equal(toolItems[0].tool.isDone, true);
  assert.equal(toolItems[0].tool.elapsed, 12);
  assert.deepEqual(toolItems[0].tool.askUserQuestionResult, {
    items: [{ question: 'q', answer: 'yes', multiSelect: false }],
  });
  assert.equal(replayed.toolMap.size, 0);
  const projected = projectLoadedItems(replayed.items);
  assert.equal(projected.filter((item) => item.kind === 'tool').length, 1);
  assert.deepEqual(
    replayed.items.filter((item) => item.kind === 'msg' && item.role === 'assistant').map((item) => item.content),
    ['let me ask', 'B partial'],
  );
});

run('实时帧里复用旧 call id 的 tool_start 仍是新调用,照常追加条目', () => {
  // 有的 provider 跨回合复用 call id(call_0 …);工具去重只认 replayed 帧,
  // 否则第二轮的同 id 调用会被误绑到上一轮已完成的条目上。
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'hello', ts: 1 },
      { id: 'a1', role: 'assistant', content: '', ts: 2, tool_calls: [persistedToolCall('call_0', 'bash', '{}')] },
      {
        id: 't1',
        role: 'tool',
        tool_call_id: 'call_0',
        content: 'ok',
        ts: 3,
        metadata: { tool_success: true, tool_summary: { verb: 'ran', object: 'ls', icon: '', metrics: [] } },
      },
      { id: 'u2', role: 'user', content: 'again', ts: 4 },
    ],
    events: [],
  }).state;

  const state = reduceMany([
    { type: 'busy_changed', payload: { busy: true }, seq: 1 },
    { type: 'tool_start', payload: { tool: 'bash', tool_call_id: 'call_0', args: { command: 'pwd' } }, seq: 2 },
  ], loaded);

  const toolItems = state.items.filter((item) => item.kind === 'tool');
  assert.equal(toolItems.length, 2);
  assert.equal(toolItems[1].tool.isDone, false);
  assert.equal(state.toolMap.get('call_0'), toolItems[1].id);
});

run('实时回合里模型说出与旧消息一字不差的新回复(内容哈希 id 相同)仍照常展示两条', () => {
  // 判重只对 replayed 帧生效的原因:assistant 消息 id = sha1(role + content),
  // 实时回合里「好的。」这种重复回复 id 也会撞上旧消息,但那是真的新回复。
  let state = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'hello', ts: 1 },
      { id: 'same', role: 'assistant', content: '好的。', ts: 2 },
      { id: 'u2', role: 'user', content: 'again', ts: 3 },
    ],
    events: [],
  }).state;

  state = reduceMany([
    { type: 'busy_changed', payload: { busy: true }, seq: 1 },
    { type: 'token', payload: { text: '好的。' }, seq: 2 },
    { type: 'message', payload: { id: 'same', role: 'assistant', content: '好的。' }, seq: 3 },
  ], state);

  assert.deepEqual(
    state.items.map((item) => `${item.role}:${item.content}`),
    ['user:hello', 'assistant:好的。', 'user:again', 'assistant:好的。'],
  );
  assert.equal(state.items[3].messageId, 'same');
  assert.equal(state.items[3].streaming, false);
});

run('home auto_start 竞争:快照已含的 user 消息再经 WS 事件到达不重复(按 id 幂等)', () => {
  // 回归 bug(dedupe-message-events-by-id):主页发起首条消息时,daemon 的
  // GET /messages 先收集事件回放、后读消息快照,而回合线程先 append 消息
  // (中间隔落盘 I/O)、后 emit 事件;交错时响应呈现「messages 已含 user
  // 消息、events 不含对应事件」,seq 水位未推进,随后该 message 事件经 WS
  // 送达 → 旧实现无条件追加,用户气泡出现两次。
  // 期望:按持久消息 id 命中快照条目,原位更新(吸收事件的 metadata),不追加。
  let state = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'hello', ts: 1 },
    ],
    events: [],
  }).state;
  // 竞争窗口的关键前提:快照未带事件,水位仍为 0,后到事件不会被 seq 拦截
  assert.equal(state.lastSeq, 0);

  state = reduceTranscriptEvent(state, {
    type: 'message',
    payload: { id: 'u1', role: 'user', content: 'hello', metadata: { display_text: 'hello' } },
    seq: 1,
  }).state;

  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].messageId, 'u1');
  assert.equal(state.items[0].content, 'hello');
  assert.deepEqual(state.items[0].metadata, { display_text: 'hello' });
});

run('排队消息 HTTP 接受后即使漏掉 WS 回显也留在当前 transcript', () => {
  const state = reduceTranscriptEvent(createTranscriptState(), {
    type: 'queued_input_accepted',
    payload: { client_message_id: 'queued-s1-1', content: '继续处理' },
    timestamp_ms: 100,
  }).state;

  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].role, 'user');
  assert.equal(state.items[0].content, '继续处理');
  assert.equal(state.items[0].messageId, '');
  assert.deepEqual(state.items[0].metadata, {
    client_message_id: 'queued-s1-1',
    optimistic_queued_input: true,
  });
});

run('排队消息先乐观上屏再收到 canonical 回显时原位替换且不重复', () => {
  let state = reduceTranscriptEvent(createTranscriptState(), {
    type: 'queued_input_accepted',
    payload: { client_message_id: 'queued-s1-1', content: '原始输入' },
    timestamp_ms: 100,
  }).state;
  const optimisticItemId = state.items[0].id;

  state = reduceTranscriptEvent(state, {
    type: 'message',
    payload: {
      id: 'persistent-u1',
      role: 'user',
      content: '展开后的输入',
      content_parts: [{ type: 'text', text: '展开后的输入' }],
      metadata: { client_message_id: 'queued-s1-1', display_text: '原始输入' },
    },
    seq: 1,
    timestamp_ms: 150,
  }).state;

  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].id, optimisticItemId);
  assert.equal(state.items[0].messageId, 'persistent-u1');
  assert.equal(state.items[0].content, '展开后的输入');
  assert.deepEqual(state.items[0].contentParts, [{ type: 'text', text: '展开后的输入' }]);
  assert.deepEqual(state.items[0].metadata, {
    client_message_id: 'queued-s1-1',
    display_text: '原始输入',
  });
});

run('canonical 回显先到时后续 HTTP 接受处理不追加乐观副本', () => {
  let state = reduceTranscriptEvent(createTranscriptState(), {
    type: 'message',
    payload: {
      id: 'persistent-u1',
      role: 'user',
      content: '继续处理',
      metadata: { client_message_id: 'queued-s1-1' },
    },
    seq: 1,
  }).state;
  state = reduceTranscriptEvent(state, {
    type: 'queued_input_accepted',
    payload: { client_message_id: 'queued-s1-1', content: '继续处理' },
  }).state;

  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].messageId, 'persistent-u1');
});

run('相同文本的排队消息按不同 client id 保留为两条', () => {
  let state = createTranscriptState();
  for (const clientMessageId of ['queued-s1-1', 'queued-s1-2']) {
    state = reduceTranscriptEvent(state, {
      type: 'queued_input_accepted',
      payload: { client_message_id: clientMessageId, content: '重复内容' },
    }).state;
  }

  assert.equal(state.items.length, 2);
  assert.deepEqual(
    state.items.map((item) => item.metadata.client_message_id),
    ['queued-s1-1', 'queued-s1-2'],
  );
});

run('不同 id 的相同文本消息仍是两条(用户故意连发不被误删)', () => {
  // 触发场景:用户连续发送两条一字不差的消息,daemon 为它们生成不同的
  // 持久 UUID。期望:id 不同就不去重,transcript 显示两条。
  const state = reduceMany([
    { type: 'message', payload: { id: 'u1', role: 'user', content: '重复内容' }, seq: 1 },
    { type: 'message', payload: { id: 'u2', role: 'user', content: '重复内容' }, seq: 2 },
  ]);
  assert.equal(state.items.length, 2);
  assert.deepEqual(state.items.map((item) => item.messageId), ['u1', 'u2']);
});

run('无 id 的 message 事件维持追加行为', () => {
  // 期望行为:本地合成 / 老协议的无 id 消息不参与按 id 去重,照常追加。
  const state = reduceMany([
    { type: 'message', payload: { role: 'system', content: 'a' }, seq: 1 },
    { type: 'message', payload: { role: 'system', content: 'a' }, seq: 2 },
  ]);
  assert.equal(state.items.length, 2);
});

run('无 seq 的本地 transcript 事件仍会正常应用', () => {
  let state = reduceMany([
    { type: 'token', payload: { text: 'hello' }, seq: 1 },
  ]);
  state = reduceTranscriptEvent(state, { type: 'busy_changed', payload: { busy: true } }).state;
  assert.equal(state.lastSeq, 1);
  assert.equal(state.busy, true);
  assert.equal(state.status, 'running');
});

run('空 token 不创建 assistant streaming 占位', () => {
  const state = reduceMany([
    { type: 'busy_changed', payload: { busy: true }, seq: 1 },
    { type: 'agent_progress', payload: { phase: 'model_waiting', label: '等待模型' }, seq: 2 },
    { type: 'token', payload: { text: '' }, seq: 3 },
    { type: 'token', payload: { text: '  \n' }, seq: 4 },
  ]);

  assert.equal(state.items.length, 0);
  assert.equal(state.streamingId, null);
  assert.equal(state.activity.phase, 'model_waiting');
});

run('已有可见 assistant stream 后继续保留空白 token', () => {
  const state = reduceMany([
    { type: 'token', payload: { text: 'hello' }, seq: 1 },
    { type: 'token', payload: { text: '\n\n' }, seq: 2 },
    { type: 'token', payload: { text: 'world' }, seq: 3 },
  ]);

  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].content, 'hello\n\nworld');
  assert.notEqual(state.streamingId, null);
});

run('busy done error 状态按事件更新', () => {
  let state = reduceMany([
    { type: 'busy_changed', payload: { busy: true }, seq: 1 },
    { type: 'busy_changed', payload: { busy: false }, seq: 2 },
  ]);
  assert.equal(state.busy, false);
  assert.equal(state.status, 'idle');
  assert.equal(state.turns, 1);

  state = reduceTranscriptEvent(state, { type: 'error', payload: { reason: 'boom' }, seq: 3 }).state;
  assert.equal(state.busy, false);
  assert.equal(state.status, 'error');
  assert.equal(state.error, 'boom');
  assert.equal(state.items.at(-1).kind, 'termination_notice');
  assert.equal(state.items.at(-1).content, '任务已终止：boom');
});

run('active turn id 随 busy 生命周期设置并在结束时清空', () => {
  let state = reduceTranscriptEvent(createTranscriptState(), {
    type: 'busy_changed',
    payload: { busy: true, turn_id: 'turn-1' },
    seq: 1,
  }).state;
  assert.equal(state.busy, true);
  assert.equal(state.activeTurnId, 'turn-1');

  state = reduceTranscriptEvent(state, {
    type: 'busy_changed',
    payload: { busy: false, turn_id: 'turn-1' },
    seq: 2,
  }).state;
  assert.equal(state.activeTurnId, '');
});

run('history runtime snapshot restores the active turn id only while busy', () => {
  const active = loadTranscriptHistory(createTranscriptState(), {
    messages: [],
    events: [],
    busy: true,
    active_turn_id: 'turn-history',
  }).state;
  assert.equal(active.activeTurnId, 'turn-history');

  const idle = loadTranscriptHistory(active, {
    messages: [],
    events: [],
    busy: false,
    active_turn_id: 'stale-turn',
  }).state;
  assert.equal(idle.activeTurnId, '');
});

run('完成通知只在 busy true→false 时发一次, trailing done 不重复', () => {
  let state = createTranscriptState();
  state = reduceTranscriptEvent(state, {
    type: 'busy_changed', payload: { busy: true }, seq: 1,
  }).state;
  state = reduceTranscriptEvent(state, {
    type: 'message',
    payload: { id: 'a-complete', role: 'assistant', content: '任务完成' },
    seq: 2,
  }).state;

  const completed = reduceTranscriptEvent(state, {
    type: 'busy_changed', payload: { busy: false, outcome: 'completed' }, seq: 3,
  });
  assert.equal(completed.effects.length, 1);
  assert.equal(completed.effects[0].type, 'turn_completed');
  assert.equal(completed.effects[0].payload.final_assistant_text, '任务完成');

  const trailingDone = reduceTranscriptEvent(completed.state, {
    type: 'done', payload: { outcome: 'completed' }, seq: 4,
  });
  assert.deepEqual(trailingDone.effects, []);
});

run('terminal outcome 为 error/aborted 时即使已有 assistant 文本也不发完成通知', () => {
  for (const outcome of ['error', 'aborted']) {
    let state = createTranscriptState();
    state = reduceTranscriptEvent(state, {
      type: 'busy_changed', payload: { busy: true }, seq: 1,
    }).state;
    state = reduceTranscriptEvent(state, {
      type: 'message',
      payload: { id: `a-${outcome}`, role: 'assistant', content: '工具前说明' },
      seq: 2,
    }).state;
    const terminal = reduceTranscriptEvent(state, {
      type: 'busy_changed', payload: { busy: false, outcome }, seq: 3,
    });
    assert.deepEqual(terminal.effects, []);
    const trailingDone = reduceTranscriptEvent(terminal.state, {
      type: 'done', payload: { outcome }, seq: 4,
    });
    assert.deepEqual(trailingDone.effects, []);
  }
});

run('legacy role=error 消息清除之前的 assistant 完成标记', () => {
  let state = createTranscriptState();
  state = reduceTranscriptEvent(state, {
    type: 'busy_changed', payload: { busy: true }, seq: 1,
  }).state;
  state = reduceTranscriptEvent(state, {
    type: 'message',
    payload: { id: 'a-before-error', role: 'assistant', content: '工具前说明' },
    seq: 2,
  }).state;
  state = reduceTranscriptEvent(state, {
    type: 'message',
    payload: { id: 'provider-error', role: 'error', content: 'provider failed' },
    seq: 3,
  }).state;
  const terminal = reduceTranscriptEvent(state, {
    type: 'busy_changed', payload: { busy: false }, seq: 4,
  });
  assert.deepEqual(terminal.effects, []);
});

run('error 和用户中断清除未完成文本且不发完成通知', () => {
  for (const terminal of [
    { type: 'error', payload: { reason: 'boom' } },
    { type: 'turn_aborted', payload: { reason: 'stop' } },
  ]) {
    let state = createTranscriptState();
    state = reduceTranscriptEvent(state, {
      type: 'busy_changed', payload: { busy: true }, seq: 1,
    }).state;
    state = reduceTranscriptEvent(state, {
      type: 'token', payload: { text: 'partial' }, seq: 2,
    }).state;
    const terminated = reduceTranscriptEvent(state, { ...terminal, seq: 3 });
    assert.equal(
      terminated.effects.some((effect) => effect.type === 'turn_completed'),
      false,
    );
    const trailingDone = reduceTranscriptEvent(terminated.state, {
      type: 'done', payload: {}, seq: 4,
    });
    assert.equal(
      trailingDone.effects.some((effect) => effect.type === 'turn_completed'),
      false,
    );
  }
});

// ---- 会话显示标题:单一来源 ---------------------------------------------------
// 顶部标题栏与侧栏必须显示同一个字段:服务端 title(用户改名 / 大模型生成)优先,
// 否则 summary(daemon 按显示文本截到 80 字节)。回归(bug 表现):会话
// 20260923-163126-e7e3 的首条 user 消息是 @session 引用展开后的 9k 字符长文,历史加载
// 把它整段当成顶部标题(长度不受限),侧栏却显示 80 字节的 summary,两处从此不一致。

// 触发场景:大模型标题就绪,daemon 推 session_updated{title,title_source}。
// 期望行为:title 与来源一起进 store,summary 不动。
run('session_updated 更新 transcript title 与 title_source', () => {
  const state = reduceTranscriptEvent(
    createTranscriptState({ title: 'Old title', summary: '旧摘要' }),
    {
      type: 'session_updated',
      payload: { title: 'New title', title_source: 'generated' },
      seq: 1,
    },
  ).state;
  assert.equal(state.title, 'New title');
  assert.equal(state.titleSource, 'generated');
  assert.equal(state.summary, '旧摘要');
});

// 触发场景:用户消息落盘,daemon 只推 session_updated{summary}。
// 期望行为:summary 刷新,已有的 title / title_source 保持。
run('title and summary order independently without replaying body events or stale swarm state', () => {
  let state = createTranscriptState({ lastSeq: 30, swarmMode: 'on' });
  state = reduceTranscriptEvent(state, { type: 'session_updated', seq: 20,
    payload: { title: '最新标题', title_source: 'generated' } }).state;
  state = reduceTranscriptEvent(state, { type: 'session_updated', seq: 19,
    payload: { title: '旧标题', summary: '首次到达的摘要', swarm_mode: 'off' } }).state;
  assert.equal(state.title, '最新标题');
  assert.equal(state.summary, '首次到达的摘要');
  assert.equal(state.swarmMode, 'on');
  assert.equal(state.lastSeq, 30);
  const staleBody = reduceTranscriptEvent(state, { type: 'token', seq: 29, payload: { text: 'duplicate' } }).state;
  assert.equal(staleBody, state);
  const duplicateTitle = reduceTranscriptEvent(state, { type: 'session_updated', seq: 20, payload: { title: '最新标题' } }).state;
  assert.equal(duplicateTitle, state);
});

run('late history preserves a concurrent explicit title clear and summary update', () => {
  const requestState = createTranscriptState({ title: '原来的标题' });
  const live = reduceTranscriptEvent(requestState, { type: 'session_updated', seq: 7,
    payload: { title: '', title_source: 'user-cleared', summary: '新摘要' } }).state;
  const loaded = loadTranscriptHistory(live, { messages: [], title: '原来的标题', summary: '旧摘要' }, requestState).state;
  assert.equal(loaded.title, '');
  assert.equal(loaded.titleSource, 'user-cleared');
  assert.equal(loaded.summary, '新摘要');
  assert.equal(transcriptDisplayTitle(loaded, {}), '新摘要');
  const fresh = loadTranscriptHistory(live, { title: '后来的快照', summary: '后来的摘要' }, live).state;
  assert.equal(fresh.title, '后来的快照', 'a request started after the update can still adopt a fresh snapshot');
});

run('session_updated 只带 summary 时刷新 summary,不动 title', () => {
  const state = reduceTranscriptEvent(
    createTranscriptState({ title: '生成的标题', titleSource: 'generated', summary: '旧摘要' }),
    { type: 'session_updated', payload: { summary: '新的用户请求...' }, seq: 1 },
  ).state;
  assert.equal(state.summary, '新的用户请求...');
  assert.equal(state.title, '生成的标题');
  assert.equal(state.titleSource, 'generated');
});

// 触发场景:切进会话加载历史,messages 快照带回标题三件套。
// 期望行为:标题取快照字段,绝不从消息正文推 —— 9k 字符的展开文本不能变成标题。
run('loadTranscriptHistory 采用快照里的 title / summary,不从消息正文推标题', () => {
  const expanded = 'Referenced ACECode session context follows. ' + 'x'.repeat(9000);
  const loaded = loadTranscriptHistory(createTranscriptState(), {
    messages: [
      { role: 'user', content: expanded, metadata: { display_text: '@规划 继续' } },
      { role: 'assistant', content: '好的' },
    ],
    title: '',
    title_source: '',
    summary: '@规划 继续',
  }).state;
  assert.equal(loaded.title, '');
  assert.equal(loaded.summary, '@规划 继续');
  const displayed = transcriptDisplayTitle(loaded, { sessionId: 's1', message_count: 2 });
  assert.equal(displayed, '@规划 继续');
  assert.ok(displayed.length < 100, '标题长度必须受服务端截断约束');
});

// 触发场景:快照没有标题字段(旧 daemon),但 store 已从侧栏 ref / 事件拿到过值。
// 期望行为:保留已有值,不被清空。
run('loadTranscriptHistory 在快照缺少标题字段时保留 store 里的值', () => {
  const loaded = loadTranscriptHistory(
    createTranscriptState({ title: '侧栏标题', titleSource: 'user', summary: '侧栏摘要' }),
    { messages: [{ role: 'user', content: '正文全文不该成为标题' }] },
  ).state;
  assert.equal(loaded.title, '侧栏标题');
  assert.equal(loaded.titleSource, 'user');
  assert.equal(loaded.summary, '侧栏摘要');
});

// 触发场景:transcript_replace(重试 / compact 后整份替换)。
// 期望行为:同样不从消息正文推标题。
run('transcript_replace 不从消息正文推标题', () => {
  const state = reduceTranscriptEvent(
    createTranscriptState({ title: '', summary: '摘要...' }),
    {
      type: 'transcript_replace',
      payload: { messages: [{ role: 'user', content: 'y'.repeat(5000) }] },
      seq: 1,
    },
  ).state;
  assert.equal(state.title, '');
  assert.equal(state.summary, '摘要...');
});

// 期望行为:顶部标题与侧栏走同一条派生规则 —— 生成标题压过 summary,generated 的
// "[Error]" 标题被忽略回退 summary,什么都没有时落到「新会话N」/ 计数兜底。
run('transcriptDisplayTitle 与侧栏 sessionDisplayTitle 同规则', () => {
  const ref = { sessionId: 's1', displayTitle: '新会话3' };
  assert.equal(transcriptDisplayTitle(createTranscriptState(), ref), '新会话3');
  assert.equal(
    transcriptDisplayTitle(createTranscriptState({ summary: '摘要...' }), ref),
    '摘要...',
  );
  assert.equal(
    transcriptDisplayTitle(
      createTranscriptState({ title: '生成标题', titleSource: 'generated', summary: '摘要...' }),
      ref,
    ),
    '生成标题',
  );
  assert.equal(
    transcriptDisplayTitle(
      createTranscriptState({ title: '[Error] 上游不可用', titleSource: 'generated', summary: '摘要...' }),
      ref,
    ),
    '摘要...',
  );
  // 侧栏 ref 自带的旧 title 不能压过 store 里被事件刷新后的空标题:store 是权威。
  assert.equal(
    transcriptDisplayTitle(
      createTranscriptState({ title: '', summary: '摘要...' }),
      { ...ref, title: '侧栏旧标题', summary: '侧栏旧摘要' },
    ),
    '摘要...',
  );
});

// ---- lastTurnOutcome:回合收尾方式 -------------------------------------------
// ChatView 的排队 drain effect 靠它区分「中断收尾」与「正常收尾」:中断收尾时排队
// 消息要暂停而不是自动发出。回归(bug 表现):用户排了一堆消息后点停止,下一条排队
// 消息立刻上屏 —— 修复前 reducer 里没有任何字段能说明这次 busy→false 是被打断的。

// 触发场景:本端点停止 → 前端先本地应用 turn_aborted,服务端随后补发
// busy_changed(false, outcome=aborted) 与 done(outcome=aborted)。
// 期望行为:turn_aborted 当帧就记成 'aborted'(drain effect 正是在这一帧决策);
// 后续两帧到达时 wasBusy 已是 false,不覆盖;下一回合开始(busy=true)才清空。
run('lastTurnOutcome:本端点停止在 turn_aborted 当帧记为 aborted,服务端补帧不覆盖', () => {
  assert.equal(createTranscriptState().lastTurnOutcome, '');
  let state = reduceMany([
    { type: 'busy_changed', payload: { busy: true, turn_id: 't1' }, seq: 1 },
    { type: 'token', payload: { text: 'partial' }, seq: 2 },
  ]);
  assert.equal(state.lastTurnOutcome, '', '回合进行中没有收尾方式');
  state = reduceTranscriptEvent(state, { type: 'turn_aborted', payload: { reason: 'stop' }, seq: 3 }).state;
  assert.equal(state.busy, false);
  assert.equal(state.lastTurnOutcome, 'aborted');
  state = reduceMany([
    { type: 'busy_changed', payload: { busy: false, outcome: 'aborted', turn_id: 't1' }, seq: 4 },
    { type: 'done', payload: { outcome: 'aborted' }, seq: 5 },
  ], state);
  assert.equal(state.lastTurnOutcome, 'aborted', '服务端补帧到达时仍是 aborted');
  state = reduceTranscriptEvent(state, { type: 'busy_changed', payload: { busy: true, turn_id: 't2' }, seq: 6 }).state;
  assert.equal(state.lastTurnOutcome, '', '新回合开始清空上一回合的收尾方式');
});

// 触发场景:中断来自 TUI / 另一个浏览器标签 / IM 通道 —— 本端没有 turn_aborted,
// 只收到服务端的 busy_changed(false, outcome=aborted)(或只有 done)。
// 期望行为:真正的 busy→false 转换上按 outcome 记为 'aborted',drain effect 同样能
// 识别并暂停队列;正常完成记 'completed'(无 outcome 字段视为 completed),出错记 'error'。
run('lastTurnOutcome:远端中断经 busy_changed / done 的 outcome 识别;完成与出错各记其名', () => {
  const remoteAbort = reduceMany([
    { type: 'busy_changed', payload: { busy: true, turn_id: 't1' }, seq: 1 },
    { type: 'busy_changed', payload: { busy: false, outcome: 'aborted', turn_id: 't1' }, seq: 2 },
  ]);
  assert.equal(remoteAbort.lastTurnOutcome, 'aborted');

  const remoteAbortDoneOnly = reduceMany([
    { type: 'busy_changed', payload: { busy: true, turn_id: 't1' }, seq: 1 },
    { type: 'done', payload: { outcome: 'aborted' }, seq: 2 },
  ]);
  assert.equal(remoteAbortDoneOnly.lastTurnOutcome, 'aborted', '只收到 done 也能识别');

  const completed = reduceMany([
    { type: 'busy_changed', payload: { busy: true, turn_id: 't1' }, seq: 1 },
    { type: 'busy_changed', payload: { busy: false, turn_id: 't1' }, seq: 2 },
    { type: 'done', payload: {}, seq: 3 },
  ]);
  assert.equal(completed.lastTurnOutcome, 'completed', '无 outcome 字段按 completed 处理');

  const errored = reduceMany([
    { type: 'busy_changed', payload: { busy: true, turn_id: 't1' }, seq: 1 },
    { type: 'error', payload: { reason: 'boom' }, seq: 2 },
    { type: 'busy_changed', payload: { busy: false, outcome: 'error', turn_id: 't1' }, seq: 3 },
  ]);
  assert.equal(errored.lastTurnOutcome, 'error');
});

run('用户主动终止追加独立红色提示项', () => {
  const state = reduceMany([
    { type: 'busy_changed', payload: { busy: true }, seq: 1 },
    { type: 'turn_aborted', payload: { reason: '用户已终止本轮任务' }, seq: 2 },
  ]);

  assert.equal(state.busy, false);
  assert.equal(state.status, 'idle');
  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].kind, 'termination_notice');
  assert.equal(state.items[0].content, '用户已终止本轮任务');
});

run('用户终止后的 abort 类服务端错误不重复追加终止提示', () => {
  const state = reduceMany([
    { type: 'turn_aborted', payload: { reason: '用户已终止本轮任务' }, seq: 1 },
    { type: 'error', payload: { reason: 'aborted by user' }, seq: 2 },
  ]);

  assert.equal(state.items.filter((item) => item.kind === 'termination_notice').length, 1);
  assert.equal(state.items[0].content, '用户已终止本轮任务');
});

run('provider JSON 错误 message 保留完整展示文本和 metadata', () => {
  const prettyJson = '{\n  "unexpected": {\n    "nested": true\n  }\n}';
  const state = reduceTranscriptEvent(createTranscriptState(), {
    type: 'message',
    payload: {
      id: 'e1',
      role: 'error',
      content: `[Error] HTTP 400 from openai model test\n${prettyJson}`,
      metadata: {
        provider_error: {
          kind: 'http',
          status_code: 400,
          body_is_json: true,
          raw_body: '{"unexpected":{"nested":true}}',
          pretty_json: prettyJson,
        },
      },
    },
    seq: 1,
  }).state;

  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].role, 'error');
  assert.match(state.items[0].content, /"nested": true/);
  assert.equal(state.items[0].metadata.provider_error.raw_body, '{"unexpected":{"nested":true}}');
});

run('provider 非 JSON 错误 message 保留原始文本', () => {
  const rawBody = 'gateway says nope';
  const state = reduceTranscriptEvent(createTranscriptState(), {
    type: 'message',
    payload: {
      id: 'e1',
      role: 'error',
      content: `[Error] HTTP 400 from openai model test\n${rawBody}`,
      metadata: {
        provider_error: {
          kind: 'http',
          status_code: 400,
          body_is_json: false,
          raw_body: rawBody,
        },
      },
    },
    seq: 1,
  }).state;

  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].role, 'error');
  assert.match(state.items[0].content, /gateway says nope/);
  assert.equal(state.items[0].metadata.provider_error.raw_body, rawBody);
});

run('持久错误切回会话和刷新后保留详情，历史与事件重叠不重复', () => {
  const error = {
    id: 'error-451-first', role: 'error', content: '[Error] HTTP 451 quota exhausted',
    timestamp: '2026-10-10T07:00:00Z',
    metadata: { transcript_only: true, provider_error: { status_code: 451, raw_body: 'quota exhausted' } },
  };
  const user = { id: 'quota-user', role: 'user', content: 'continue' };
  const ev = { type: 'message', seq: 2, payload: error };
  let state = loadTranscriptHistory(createTranscriptState(), { messages: [user, error], events: [ev] }).state;
  assert.deepEqual(state.items.map(item => item.messageId), ['quota-user', error.id]);
  assert.equal(state.items[1].metadata.provider_error.status_code, 451);
  state = applyTranscriptReplayEvents(state, [{ ...ev, seq: 3 }]).state;
  assert.equal(state.items.length, 2);
  state = reduceTranscriptEvent(state, { ...ev, seq: 4 }).state;
  assert.equal(state.items.length, 2);
  state = reduceTranscriptEvent(state, {
    type: 'transcript_replace', seq: 5, payload: { messages: [user, error] },
  }).state;
  assert.equal(state.items[1].role, 'error');
  const reloaded = loadTranscriptHistory(createTranscriptState(), { messages: [user, error], events: [], busy: false }).state;
  assert.equal(reloaded.items[1].content, error.content);
  assert.equal(reloaded.items[1].metadata.provider_error.raw_body, 'quota exhausted');
  const projected = projectCollapsedTranscriptItems(reloaded.items);
  assert.ok(projected.some(item => item.kind === 'msg' && item.role === 'error'));
});

run('持久错误按唯一 ID 保留相同正文的多次失败', () => {
  const first = { id: 'error-1', role: 'error', content: '[Error] HTTP 451 quota exhausted', metadata: { transcript_only: true } };
  const second = { ...first, id: 'error-2' };
  const events = [first, second].map((payload, index) => ({ type: 'message', seq: index + 1, payload }));
  const live = reduceMany(events);
  const fromHistory = loadTranscriptHistory(createTranscriptState(), { messages: [first, second], events }).state;
  const fromReplay = applyTranscriptReplayEvents(
    loadTranscriptHistory(createTranscriptState(), { messages: [first] }).state, events,
  ).state;
  const fromPartialHistory = loadTranscriptHistory(createTranscriptState(), { messages: [first], events }).state;
  for (const state of [live, fromHistory, fromReplay, fromPartialHistory]) {
    assert.deepEqual(state.items.map(item => item.messageId), ['error-1', 'error-2']);
  }
});

run('provider 错误 message 会结束已有 partial assistant streaming 状态', () => {
  const state = reduceMany([
    { type: 'token', payload: { text: 'partial' }, seq: 1 },
    {
      type: 'message',
      payload: {
        id: 'e1',
        role: 'error',
        content: '[Error] stream ended before done',
        metadata: { provider_error: { kind: 'malformed_sse' } },
      },
      seq: 2,
    },
  ]);

  assert.equal(state.streamingId, null);
  assert.equal(state.items[0].role, 'assistant');
  assert.equal(state.items[0].streaming, false);
  assert.equal(state.items[1].role, 'error');
});

function repeatedProviderErrorEvent(seq, timestampMs) {
  return {
    type: 'message',
    payload: {
      id: 'same-provider-error-id',
      role: 'error',
      content: '[Error] HTTP 400 from openai model test\nidentical provider body',
      metadata: {
        provider_error: {
          kind: 'http',
          status_code: 400,
          raw_body: 'identical provider body',
        },
      },
    },
    seq,
    timestamp_ms: timestampMs,
  };
}

function turnNetDiffPayload(userMessageUuid, overrides = {}) {
  return {
    user_message_uuid: userMessageUuid,
    complete: true,
    files: [{
      file: 'src/a.js',
      additions: 1,
      deletions: 1,
      hunks: [{
        old_start: 1,
        old_count: 1,
        new_start: 1,
        new_count: 1,
        lines: [
          { kind: 'removed', text: 'old', old_line_no: 1 },
          { kind: 'added', text: 'new', new_line_no: 1 },
        ],
      }],
    }],
    errors: [],
    ...overrides,
  };
}

function turnNetDiffMessage(userMessageUuid, overrides = {}) {
  return {
    id: `turn-diff-${userMessageUuid}`,
    role: 'system',
    content: '[Turn net diff]',
    is_meta: true,
    metadata: {
      transcript_only: true,
      turn_net_diff: turnNetDiffPayload(userMessageUuid, overrides),
    },
  };
}

run('不同回合的相同 provider 错误在实时事件中分别追加', () => {
  const firstError = repeatedProviderErrorEvent(2, 120);
  const secondError = repeatedProviderErrorEvent(5, 220);
  let state = reduceMany([
    { type: 'message', payload: { id: 'u1', role: 'user', content: 'first' }, seq: 1, timestamp_ms: 100 },
    firstError,
    { type: 'busy_changed', payload: { busy: false, outcome: 'error' }, seq: 3, timestamp_ms: 130 },
    { type: 'message', payload: { id: 'u2', role: 'user', content: 'second' }, seq: 4, timestamp_ms: 200 },
    secondError,
  ]);

  assert.deepEqual(state.items.map((item) => item.role), ['user', 'error', 'user', 'error']);
  assert.deepEqual(
    state.items.filter((item) => item.role === 'error').map((item) => item.ts),
    [120, 220],
  );

  state = reduceTranscriptEvent(state, secondError).state;
  assert.equal(state.items.filter((item) => item.role === 'error').length, 2);
});

run('WebSocket 补拉按不同 seq 保留相同 provider 错误', () => {
  const state = applyTranscriptReplayEvents(createTranscriptState(), [
    repeatedProviderErrorEvent(1, 100),
    { type: 'message', payload: { id: 'u2', role: 'user', content: 'second' }, seq: 2, timestamp_ms: 200 },
    repeatedProviderErrorEvent(3, 220),
  ]).state;

  assert.deepEqual(state.items.map((item) => item.role), ['error', 'user', 'error']);
  assert.deepEqual(
    state.items.filter((item) => item.role === 'error').map((item) => item.ts),
    [100, 220],
  );
});

run('首次历史加载按不同 seq 保留相同 provider 错误', () => {
  const state = loadTranscriptHistory(createTranscriptState(), {
    messages: [],
    events: [
      repeatedProviderErrorEvent(1, 100),
      { type: 'message', payload: { id: 'u2', role: 'user', content: 'second' }, seq: 2, timestamp_ms: 200 },
      repeatedProviderErrorEvent(3, 220),
    ],
  }).state;

  assert.deepEqual(state.items.map((item) => item.role), ['error', 'user', 'error']);
  assert.deepEqual(
    state.items.filter((item) => item.role === 'error').map((item) => item.ts),
    [100, 220],
  );
});

run('usage 事件更新 token usage 且不新增 transcript item', () => {
  const state = reduceMany([
    {
      type: 'usage',
      payload: { prompt_tokens: 8000, completion_tokens: 1200, total_tokens: 9200, has_data: true },
      timestamp_ms: 123,
      seq: 1,
    },
  ]);
  assert.equal(state.items.length, 0);
  assert.deepEqual(state.tokenUsage, {
    promptTokens: 8000,
    completionTokens: 1200,
    totalTokens: 9200,
    cacheReadTokens: 0,
    cacheWriteTokens: 0,
    hasData: true,
    timestampMs: 123,
  });
  assert.equal(state.lastSeq, 1);
});

run('usage 事件透传提示缓存计数', () => {
  const state = reduceMany([
    {
      type: 'usage',
      payload: {
        prompt_tokens: 20000,
        completion_tokens: 500,
        total_tokens: 20500,
        cache_read_tokens: 18000,
        cache_write_tokens: 1200,
        has_data: true,
      },
      timestamp_ms: 456,
      seq: 1,
    },
  ]);
  assert.equal(state.tokenUsage.cacheReadTokens, 18000);
  assert.equal(state.tokenUsage.cacheWriteTokens, 1200);
});

run('usage 事件保留上下文分类明细的独立副本', () => {
  const payload = {
    prompt_tokens: 8000,
    completion_tokens: 1200,
    total_tokens: 9200,
    has_data: true,
    context_breakdown: {
      system_prompt: 500,
      project_rules: 600,
      skills: 700,
      builtin_tools: 1200,
      mcp_tools: 500,
      conversation: 4000,
      dynamic_context: 500,
      has_data: true,
    },
  };
  const state = reduceMany([
    { type: 'usage', payload, timestamp_ms: 123, seq: 1 },
  ]);

  assert.deepEqual(state.tokenUsage.contextBreakdown, {
    systemPrompt: 500,
    projectRules: 600,
    skills: 700,
    builtinTools: 1200,
    mcpTools: 500,
    conversation: 4000,
    dynamicContext: 500,
    hasData: true,
  });

  payload.context_breakdown.conversation = 1;
  assert.equal(state.tokenUsage.contextBreakdown.conversation, 4000);
});

run('history replay 会恢复 usage 事件状态', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [{ id: 'u1', role: 'user', content: 'hello', ts: 1 }],
    events: [
      {
        type: 'usage',
        payload: { prompt_tokens: 64000, completion_tokens: 500, total_tokens: 64500, has_data: true },
        timestamp_ms: 456,
        seq: 2,
      },
    ],
  }).state;
  assert.equal(loaded.items.length, 1);
  assert.equal(loaded.tokenUsage.promptTokens, 64000);
  assert.equal(loaded.tokenUsage.completionTokens, 500);
  assert.equal(loaded.tokenUsage.totalTokens, 64500);
  assert.equal(loaded.tokenUsage.hasData, true);
  assert.equal(loaded.tokenUsage.timestampMs, 456);
  assert.equal(loaded.lastSeq, 2);
});

run('goal 事件更新和清理 transcript goal 状态', () => {
  const goal = {
    thread_id: 's1',
    goal_id: 'g1',
    objective: 'finish port',
    status: 'active',
    token_budget: 50000,
    tokens_used: 1200,
    remaining_tokens: 48800,
  };
  const state = reduceMany([
    { type: 'goal_updated', payload: { goal }, seq: 1 },
    { type: 'goal_cleared', payload: { session_id: 's1' }, seq: 2 },
  ]);

  assert.equal(state.items.length, 0);
  assert.equal(state.goal, null);
  assert.equal(state.lastSeq, 2);
});

run('history replay 恢复最近 goal 事件状态', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [],
    events: [
      {
        type: 'goal_updated',
        payload: {
          goal: {
            thread_id: 's1',
            goal_id: 'g1',
            objective: 'finish port',
            status: 'paused',
            tokens_used: 100,
          },
        },
        seq: 1,
      },
    ],
  }).state;

  assert.equal(loaded.goal.objective, 'finish port');
  assert.equal(loaded.goal.status, 'paused');
  assert.equal(loaded.lastSeq, 1);
});

run('todo_updated 事件更新 transcript checklist 状态', () => {
  const state = reduceTranscriptEvent(createTranscriptState(), {
    type: 'todo_updated',
    payload: {
      todos: [
        { id: '1', content: 'Inspect Hermes', status: 'completed' },
        { id: '2', content: 'Wire checklist UI', status: 'in_progress' },
      ],
      summary: { total: 2, completed: 1, in_progress: 1, pending: 0, cancelled: 0 },
    },
    seq: 1,
  }).state;

  assert.equal(state.todos.length, 2);
  assert.equal(state.todos[0].status, 'completed');
  assert.equal(state.todos[1].content, 'Wire checklist UI');
  assert.equal(state.todoSummary.total, 2);
  assert.equal(state.todoSummary.completed, 1);
});

run('history load 使用运行时快照恢复 todo checklist', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [],
    events: [],
    todos: [
      { id: '1', content: 'Done task', status: 'completed' },
      { id: '2', content: 'Next task', status: 'pending' },
    ],
    todo_summary: { total: 2, completed: 1, pending: 1 },
  }).state;

  assert.equal(loaded.todos.length, 2);
  assert.equal(loaded.todos[0].content, 'Done task');
  assert.equal(loaded.todoSummary.pending, 1);
});

run('history load 使用运行时快照恢复当前 goal 和 busy 状态', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [],
    events: [],
    goal: {
      thread_id: 's1',
      goal_id: 'g1',
      objective: 'finish port',
      status: 'active',
      tokens_used: 100,
    },
    busy: true,
  }).state;

  assert.equal(loaded.goal.objective, 'finish port');
  assert.equal(loaded.goal.status, 'active');
  assert.equal(loaded.busy, true);
  assert.equal(loaded.status, 'running');
});

run('history load 使用运行时快照恢复轮次和 token 状态', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [{ id: 'u1', role: 'user', content: 'hello', ts: 1 }],
    events: [],
    turn_count: 5,
    token_usage: {
      prompt_tokens: 32000,
      completion_tokens: 1200,
      total_tokens: 33200,
      has_data: true,
    },
  }).state;

  assert.equal(loaded.turns, 5);
  assert.equal(loaded.tokenUsage.promptTokens, 32000);
  assert.equal(loaded.tokenUsage.completionTokens, 1200);
  assert.equal(loaded.tokenUsage.totalTokens, 33200);
  assert.equal(loaded.tokenUsage.hasData, true);
});

run('history load 从运行时快照恢复上下文分类明细', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [],
    events: [],
    token_usage: {
      prompt_tokens: 32000,
      total_tokens: 33000,
      has_data: true,
      context_breakdown: {
        system_prompt: 2000,
        project_rules: 1000,
        skills: 2000,
        builtin_tools: 4000,
        mcp_tools: 3000,
        conversation: 18000,
        dynamic_context: 2000,
        has_data: true,
      },
    },
  }).state;

  assert.equal(loaded.tokenUsage.contextBreakdown.systemPrompt, 2000);
  assert.equal(loaded.tokenUsage.contextBreakdown.conversation, 18000);
  assert.equal(loaded.tokenUsage.contextBreakdown.hasData, true);
});

run('history load 的 idle 运行时快照不增加轮次', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1', turns: 3 }), {
    messages: [],
    events: [],
    busy: false,
  }).state;

  assert.equal(loaded.busy, false);
  assert.equal(loaded.status, 'idle');
  assert.equal(loaded.turns, 0);
});

run('history load 将带 tool_hunks metadata 的 tool message 恢复为 tool item', () => {
  const hunk = { old_start: 1, old_count: 1, new_start: 1, new_count: 2, lines: [] };
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'change file', ts: 1 },
      {
        id: 't1',
        role: 'tool',
        content: 'edited',
        ts: 2,
        metadata: {
          tool_summary: { verb: 'Edit', object: 'src/a.js', icon: 'edit', metrics: [['+', '2'], ['-', '1']] },
          tool_hunks: [hunk],
        },
      },
    ],
    events: [],
  }).state;
  assert.equal(loaded.items.length, 2);
  assert.equal(loaded.items[1].kind, 'tool');
  assert.equal(loaded.items[1].tool.summary.object, 'src/a.js');
  assert.deepEqual(loaded.items[1].tool.summary.metrics, [
    { label: '+', value: '2' },
    { label: '-', value: '1' },
  ]);
  assert.deepEqual(loaded.items[1].tool.hunks, [hunk]);
});

run('history load 后 Created tool result 从匹配调用恢复工具名并保留安全 hunk 源码', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'create file', ts: 1 },
      {
        id: 'a1',
        role: 'assistant',
        content: '',
        tool_calls: [persistedToolCall(
          'call-create',
          'file_write',
          '{"file_path":"src/index.html","content":"<h1>Hello</h1>"}',
          0,
        )],
        ts: 2,
      },
      {
        id: 't1',
        role: 'tool',
        content: 'Created file: src/index.html',
        tool_call_id: 'call-create',
        tool_index: 0,
        ts: 3,
        metadata: {
          tool_success: true,
          tool_summary: { verb: 'Created', object: 'src/index.html', metrics: [['+', '1']] },
          tool_hunks: [{
            old_start: 1,
            old_count: 0,
            new_start: 1,
            new_count: 1,
            lines: [{ kind: 'added', text: '<h1>Hello</h1>', new_line_no: 1 }],
          }],
        },
      },
    ],
    events: [],
  }).state;

  const projected = projectLoadedItems(loaded.items);
  const activity = projected.find((item) => item.kind === 'activity_summary');
  const tool = activity?.collapsedItems?.find((item) => item.kind === 'tool')?.tool;
  assert.ok(tool);
  assert.equal(tool.tool, 'file_write');
  assert.deepEqual(tool.args, { file_path: 'src/index.html', content: '<h1>Hello</h1>' });
  assert.equal(loaded.items.find(item => item.kind === 'tool').tool.args, null);
  assert.deepEqual(createdFileSource(tool), {
    path: 'src/index.html',
    content: '<h1>Hello</h1>',
  });
});

run('history load 从 tool_success 恢复失败状态', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      {
        id: 't1',
        role: 'tool',
        content: '[Error] glob failed',
        tool_call_id: 'call-glob',
        ts: 2,
        metadata: {
          tool_success: false,
          tool_summary: { verb: 'Glob', object: '*.cpp · C:/repo', icon: '*', metrics: [] },
        },
      },
    ],
    events: [],
  }).state;

  assert.equal(loaded.items.length, 1);
  assert.equal(loaded.items[0].kind, 'tool');
  assert.equal(loaded.items[0].tool.success, false);
  assert.equal(loaded.items[0].tool.summary.verb, 'Glob');
  assert.equal(loaded.items[0].tool.summary.object, '*.cpp · C:/repo');
});

run('history load 将 AskUserQuestion metadata 恢复为确认卡片工具项', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'confirm details', ts: 1 },
      {
        id: 't1',
        role: 'tool',
        content: 'User has answered your questions: "Q?"="A"',
        tool_call_id: 'call-ask',
        ts: 2,
        metadata: {
          ask_user_question_result: {
            items: [
              { question: '希望我直接修改还是先给出方案让你确认?', answer: '直接修改并补测试' },
            ],
          },
        },
      },
    ],
    events: [],
  }).state;
  assert.equal(loaded.items.length, 2);
  assert.equal(loaded.items[1].kind, 'tool');
  assert.equal(loaded.items[1].tool.toolCallId, 'call-ask');
  assert.deepEqual(loaded.items[1].tool.askUserQuestionResult.items, [
    { question: '希望我直接修改还是先给出方案让你确认?', answer: '直接修改并补测试', multiSelect: false },
  ]);
});

// 触发场景:用户在提问挂起时直接输入插话,daemon 落盘的工具消息没有问答项,
// 只有 interjected 标记,紧跟其后的是插话本身(user 消息)。
// 期望:历史加载仍把这条工具消息恢复成 tool item 并保留 interjected 标记
// (否则「已改为直接输入」卡在重载后消失,问题看起来像没有下文),插话 user
// 消息照常作为普通气泡出现在它之后。
run('history load 保留 AskUserQuestion 的 interjected 标记与其后的插话消息', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'pick a library', ts: 1 },
      {
        id: 't1',
        role: 'tool',
        content: '[User interjected] The user did not answer these questions.',
        tool_call_id: 'call-ask',
        success: true,
        ts: 2,
        metadata: {
          ask_user_question_result: { interjected: true, items: [] },
        },
      },
      {
        id: 'u2',
        role: 'user',
        content: '别问了,直接用 fetch',
        ts: 3,
        metadata: { turn_steer: true, question_interjection: true, question_request_id: 'rid-1' },
      },
    ],
    events: [],
  }).state;
  const toolItem = loaded.items.find((item) => item.kind === 'tool');
  assert.ok(toolItem, '插话结果必须恢复成 tool item');
  assert.equal(toolItem.tool.toolCallId, 'call-ask');
  assert.deepEqual(toolItem.tool.askUserQuestionResult, { interjected: true, items: [] });
  const userTexts = loaded.items
    .filter((item) => item.role === 'user' || item.kind === 'user')
    .map((item) => item.content);
  assert.ok(userTexts.includes('别问了,直接用 fetch'));
  assert.ok(
    loaded.items.indexOf(toolItem) <
      loaded.items.findIndex((item) => item.content === '别问了,直接用 fetch'),
    '插话消息要排在工具结果之后',
  );
});

run('history load 将带 output attachment 的 tool message 恢复为 tool item', () => {
  const attachment = {
    id: 'att-img',
    name: 'plot.png',
    kind: 'image',
    mime_type: 'image/png',
    blob_url: '/api/sessions/s1/attachments/att-img/blob',
  };
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'make plot', ts: 1 },
      {
        id: 't1',
        role: 'tool',
        content: 'created plot',
        tool_call_id: 'call-plot',
        content_parts: [{ type: 'image', attachment }],
        ts: 2,
      },
    ],
    events: [],
  }).state;
  assert.equal(loaded.items.length, 2);
  assert.equal(loaded.items[1].kind, 'tool');
  assert.equal(loaded.items[1].tool.toolCallId, 'call-plot');
  assert.deepEqual(loaded.items[1].tool.attachments, [{ ...attachment, type: 'image' }]);
});

run('history load 展开 persisted assistant.tool_calls 并匹配无 summary 工具返回', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'run date', ts: 1 },
      {
        id: 'a1',
        role: 'assistant',
        content: '',
        tool_calls: [persistedToolCall('call-date', 'shell_command', '{"command":"date"}', 0)],
        ts: 2,
      },
      {
        id: 't1',
        role: 'tool',
        content: 'Thu Jun  4 12:00:00 CST 2026',
        tool_call_id: 'call-date',
        tool_index: 0,
        ts: 3,
      },
    ],
    events: [],
  }).state;

  assert.deepEqual(loaded.items.map((item) => item.role), ['user', 'tool_call', 'tool']);
  assert.equal(loaded.items[1].messageId, 'a1:tool_call:call-date');
  assert.equal(loaded.items[1].content, '[Tool: shell_command] {"command":"date"}');
  assert.equal(loaded.items[1].tool_call_id, 'call-date');
  assert.equal(loaded.items[1].tool_index, 0);
  assert.equal(loaded.items[2].tool_call_id, 'call-date');
  assert.equal(loaded.items[2].tool_index, 0);

  const projected = projectLoadedItems(loaded.items);
  const serialized = JSON.stringify(projected);
  assert.equal(serialized.includes('请求未记录'), false);
  assert.equal(projected[1].kind, 'activity_summary');
  assert.equal(projected[1].mode, 'live');
  const tool = projected[1].collapsedItems[0].tool;
  assert.equal(tool.summary.verb, 'Shell_command');
  assert.equal(tool.summary.object, 'date');
  assert.equal(tool.summary.icon, '*');
  assert.match(tool.output, /\[Tool: shell_command\] \{"command":"date"\}/);
  assert.match(tool.output, /Thu Jun  4 12:00:00 CST 2026/);
});

run('transcript_replace 展开 persisted assistant.tool_calls 并匹配无 summary 工具返回', () => {
  const previous = reduceMany([
    { type: 'message', payload: { id: 'old', role: 'user', content: 'old prompt' }, seq: 1 },
    { type: 'token', payload: { text: 'partial' }, seq: 2 },
  ]);
  const state = reduceTranscriptEvent(previous, {
    type: 'transcript_replace',
    payload: {
      messages: [
        { id: 'u1', role: 'user', content: 'list files', ts: 1 },
        {
          id: 'a1',
          role: 'assistant',
          content: '',
          tool_calls: [persistedToolCall('call-ls', 'shell_command', '{"command":"dir"}', 0)],
          ts: 2,
        },
        { id: 't1', role: 'tool', content: 'README.md', tool_call_id: 'call-ls', tool_index: 0, ts: 3 },
      ],
    },
    seq: 3,
  }).state;

  assert.equal(state.streamingId, null);
  assert.deepEqual(state.items.map((item) => item.role), ['user', 'tool_call', 'tool']);
  assert.equal(state.items[1].content, '[Tool: shell_command] {"command":"dir"}');
  assert.equal(state.items[2].toolCallId, 'call-ls');
  assert.equal(JSON.stringify(projectLoadedItems(state.items)).includes('请求未记录'), false);
});

run('history load 保持 assistant 文本在多个 persisted tool_calls 前面', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'inspect both', ts: 1 },
      {
        id: 'a1',
        role: 'assistant',
        content: 'I will inspect both files.',
        tool_calls: [
          persistedToolCall('call-a', 'file_read', '{"path":"a.txt"}', 0),
          persistedToolCall('call-b', 'file_read', '{"path":"b.txt"}', 1),
        ],
        ts: 2,
      },
    ],
    events: [],
  }).state;

  assert.deepEqual(loaded.items.map((item) => item.role), ['user', 'assistant', 'tool_call', 'tool_call']);
  assert.deepEqual(loaded.items.map((item) => item.content), [
    'inspect both',
    'I will inspect both files.',
    '[Tool: file_read] {"path":"a.txt"}',
    '[Tool: file_read] {"path":"b.txt"}',
  ]);
  assert.deepEqual(loaded.items.slice(2).map((item) => item.tool_call_id), ['call-a', 'call-b']);
  assert.deepEqual(loaded.items.slice(2).map((item) => item.tool_index), [0, 1]);
});

run('history load 同名并行 persisted tool_calls 按 tool_call_id 匹配各自返回', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'grep both', ts: 1 },
      {
        id: 'a1',
        role: 'assistant',
        content: '',
        tool_calls: [
          persistedToolCall('call-a', 'grep', '{"q":"A"}', 0),
          persistedToolCall('call-b', 'grep', '{"q":"B"}', 1),
        ],
        ts: 2,
      },
      { id: 'tb', role: 'tool', content: 'B result', tool_call_id: 'call-b', tool_index: 1, ts: 3 },
      { id: 'ta', role: 'tool', content: 'A result', tool_call_id: 'call-a', tool_index: 0, ts: 4 },
      { id: 'a2', role: 'assistant', content: 'done', ts: 5 },
    ],
    events: [],
  }).state;

  const projected = projectLoadedItems(loaded.items);
  const summary = projected.find((item) => item.kind === 'activity_summary');
  assert.ok(summary);
  assert.equal(summary.collapsedItems.length, 2);
  assert.deepEqual(summary.collapsedItems.map((item) => item.tool.toolCallId), ['call-a', 'call-b']);
  assert.deepEqual(summary.collapsedItems.map((item) => item.tool.summary.object), ['A', 'B']);
  assert.match(summary.collapsedItems[0].tool.output, /\[Tool: grep\] \{"q":"A"\}/);
  assert.match(summary.collapsedItems[0].tool.output, /工具返回\nA result/);
  assert.match(summary.collapsedItems[1].tool.output, /\[Tool: grep\] \{"q":"B"\}/);
  assert.match(summary.collapsedItems[1].tool.output, /工具返回\nB result/);
  assert.equal(JSON.stringify(projected).includes('请求未记录'), false);
});

run('history load 跨回合复用 tool_call_id 时只绑定当前调用', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'run command', ts: 1 },
      {
        id: 'a1',
        role: 'assistant',
        content: '',
        tool_calls: [persistedToolCall('reused-call', 'shell_command', '{"command":"pwd"}', 0)],
        ts: 2,
      },
      { id: 't1', role: 'tool', content: 'C:/repo', tool_call_id: 'reused-call', ts: 3 },
      { id: 'u2', role: 'user', content: 'answer questions', ts: 4 },
      {
        id: 'a2',
        role: 'assistant',
        content: '',
        tool_calls: [persistedToolCall('reused-call', 'AskUserQuestion', '{}', 0)],
        ts: 5,
      },
      {
        id: 't2',
        role: 'tool',
        content: 'answered',
        tool_call_id: 'reused-call',
        ts: 6,
        metadata: {
          ask_user_question_result: { items: [{ question: 'Q?', answer: 'A' }] },
        },
      },
    ],
    events: [],
  }).state;

  assert.deepEqual(loaded.items
    .filter((item) => item.kind === 'tool' || item.role === 'tool')
    .map((item) => item.tool?.tool || item.tool_name), [
    'shell_command',
    'AskUserQuestion',
  ]);
});

run('history load 对未来才出现的 tool_call 不进行猜测匹配', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      {
        id: 't1',
        role: 'tool',
        content: 'answered',
        tool_call_id: 'future-call',
        ts: 1,
        metadata: {
          ask_user_question_result: { items: [{ question: 'Q?', answer: 'A' }] },
        },
      },
      {
        id: 'a1',
        role: 'assistant',
        content: '',
        tool_calls: [persistedToolCall('future-call', 'AskUserQuestion', '{}', 0)],
        ts: 2,
      },
    ],
    events: [],
  }).state;

  assert.equal(loaded.items[0].tool_name, undefined);
  assert.equal(loaded.items[0].tool?.tool, '');
});

run('history load 对确实缺少请求的 tool result 保留请求未记录 fallback', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'legacy result only', ts: 1 },
      { id: 't1', role: 'tool', content: '{"ok":true}', ts: 2 },
      { id: 'a1', role: 'assistant', content: 'continue', ts: 3 },
    ],
    events: [],
  }).state;

  const projected = projectLoadedItems(loaded.items);
  assert.match(JSON.stringify(projected), /请求未记录/);
  const summary = projected.find((item) => item.kind === 'activity_summary');
  assert.equal(summary.collapsedItems[0].kind, 'tool');
  assert.equal(summary.collapsedItems[0].tool.summary.verb, 'Tool');
  assert.equal(JSON.stringify(projected).includes('工具调用 / 返回'), false);
});

run('history load 消费 turn_timing 并用持久 duration 渲染 processed summary', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u-1', role: 'user', content: 'do work', timestamp: '2026-06-04T00:00:00Z' },
      { id: 'a-1', role: 'assistant', content: 'I will inspect first', timestamp: '2026-06-04T00:00:01Z' },
      {
        id: 'tool-1',
        role: 'tool',
        content: 'read file',
        timestamp: '2026-06-04T00:00:02Z',
        metadata: { tool_summary: { verb: 'Read', object: 'src/a.js', metrics: [] } },
      },
      {
        id: 'done-1',
        role: 'tool',
        tool: 'task_complete',
        content: 'done',
        timestamp: '2026-06-04T00:00:03Z',
        metadata: { tool_summary: { verb: 'complete', object: 'task', metrics: [{ label: 'summary', value: 'done' }] } },
      },
      turnTimingMessage('u-1', 65000),
    ],
    events: [],
  }).state;

  assert.equal(loaded.items.some((item) => item.content === '[Turn timing]'), false);
  const projected = projectLoadedItems(loaded.items);
  assert.equal(projected[1].kind, 'activity_summary');
  assert.equal(projected[1].mode, 'processed');
  assert.equal(projected[1].title, '已处理 1m 5s');
  assert.equal(projected[2].kind, 'completion_summary');
  assert.equal(projected[2].messageId, 'done-1');

  const reloaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u-1', role: 'user', content: 'do work', timestamp: '2026-06-04T00:00:00Z' },
      { id: 'a-1', role: 'assistant', content: 'I will inspect first', timestamp: '2026-06-04T00:00:01Z' },
      {
        id: 'tool-1',
        role: 'tool',
        content: 'read file',
        timestamp: '2026-06-04T00:00:02Z',
        metadata: { tool_summary: { verb: 'Read', object: 'src/a.js', metrics: [] } },
      },
      {
        id: 'done-1',
        role: 'tool',
        tool: 'task_complete',
        content: 'done',
        timestamp: '2026-06-04T00:00:03Z',
        metadata: { tool_summary: { verb: 'complete', object: 'task', metrics: [{ label: 'summary', value: 'done' }] } },
      },
      turnTimingMessage('u-1', 65000),
    ],
    events: [],
  }).state;
  assert.equal(projectLoadedItems(reloaded.items)[1].title, '已处理 1m 5s');
});

run('蜂群通知在实时完成、历史加载和 transcript_replace 中只生成一条持久耗时摘要', () => {
  const mail = (id, type, status = '') => ({
    id, role: 'user', content: `report ${id}`, timestamp: '2026-10-03T00:01:00Z',
    metadata: { inter_agent: { type, status, sender: `/root/${id}`, recipient: '/root' } },
  });
  const messages = [
    { id: 'u-mesh', role: 'user', content: 'review', timestamp: '2026-10-03T00:00:00Z' },
    { id: 'a-mesh-1', role: 'assistant', content: 'inspect', timestamp: '2026-10-03T00:00:01Z' },
    mail('security_review', 'MESSAGE'),
    { id: 'a-mesh-2', role: 'assistant', content: 'check findings', timestamp: '2026-10-03T00:02:00Z' },
    mail('delivery_review', 'FINAL_ANSWER', 'completed'),
    { id: 'a-mesh-3', role: 'assistant', content: 'verify', timestamp: '2026-10-03T00:03:00Z' },
    mail('ux_review', 'FINAL_ANSWER', 'errored'),
    { id: 'a-mesh-4', role: 'assistant', content: 'prepare summary', timestamp: '2026-10-03T00:04:00Z' },
    { id: 'a-mesh-final', role: 'assistant', content: 'final answer', timestamp: '2026-10-03T00:22:00Z' },
    turnTimingMessage('u-mesh', 1320000),
  ];
  const live = reduceMany(messages.map((payload) => ({ type: 'message', payload })));
  const history = loadTranscriptHistory(createTranscriptState(), { messages, events: [] }).state;
  const replaced = reduceTranscriptEvent(live, { type: 'transcript_replace', payload: { messages } }).state;
  for (const state of [live, history, replaced]) {
    const projected = projectCollapsedTranscriptItems(state.items);
    const summaries = projected.filter((item) => item.mode === 'processed');
    assert.equal(summaries.length, 1);
    assert.equal(summaries[0].title, '已处理 22m 0s');
    assert.deepEqual(summaries[0].collapsedItems.map((item) => item.content), ['inspect', 'check findings', 'verify', 'prepare summary']);
    assert.deepEqual(projected.filter((item) => item.metadata?.inter_agent).map((item) => [item.role, item.content]), [
      ['system', 'report security_review'], ['system', 'report delivery_review'], ['system', 'report ux_review'],
    ]);
    assert.equal(projected.filter((item) => item.role === 'user').length, 1);
    assert.equal(projected.at(-1).content, 'final answer');
  }
});

run('连续 AskUserQuestion 在实时完成、历史加载和 transcript_replace 中只显示一次持久耗时', () => {
  const user = { id: 'u-ask', role: 'user', content: '清理数据', ts: 1000 };
  const results = [
    { items: [{ question: '清理哪些数据?', answer: '只清理 SDK 数据', multiSelect: false }] },
    { cancelled: true, items: [] },
    { interjected: true, items: [] },
  ];
  for (const name of ['AskUserQuestion', 'renamed_question']) {
    const messages = [user];
    const events = [{ type: 'message', payload: user }];
    results.forEach((result, index) => {
      const callId = `ask-${index}`;
      const success = index === 0;
      const assistant = {
        id: `a-ask-${index}`, role: 'assistant', content: `处理阶段 ${index + 1}`,
        ts: 2000 + index * 2000,
        tool_calls: [persistedToolCall(callId, name, '{"questions":[]}')],
      };
      const metadata = { tool_success: success, ask_user_question_result: result };
      messages.push(assistant, {
        id: `q-ask-${index}`, role: 'tool', tool_call_id: callId,
        content: success ? 'answered' : 'cancelled', ts: 3000 + index * 2000, metadata,
      });
      events.push(
        { type: 'message', payload: assistant },
        { type: 'tool_start', payload: { tool: name, tool_call_id: callId, args: {} } },
        { type: 'tool_end', payload: { tool: name, tool_call_id: callId, success, output: '', metadata } },
      );
    });
    const final = { id: 'a-ask-final', role: 'assistant', content: 'SDK 数据已清除完毕', ts: 9000 };
    const timing = turnTimingMessage('u-ask', 54027000);
    messages.push(final, timing);
    events.push({ type: 'message', payload: final }, { type: 'message', payload: timing });
    const live = reduceMany(events);
    const history = loadTranscriptHistory(createTranscriptState(), { messages, events: [] }).state;
    const replaced = reduceTranscriptEvent(live, { type: 'transcript_replace', payload: { messages } }).state;
    for (const state of [live, history, replaced]) {
      const projected = projectCollapsedTranscriptItems(state.items);
      const summaries = projected.filter((item) => item.mode === 'processed');
      assert.equal(summaries.length, 1);
      assert.equal(summaries[0].title, '已处理 900m 27s');
      assert.deepEqual(summaries[0].collapsedItems.map((item) => item.content), ['处理阶段 1', '处理阶段 2', '处理阶段 3']);
      const questions = projected.filter((item) => item.kind === 'tool' && item.tool?.askUserQuestionResult);
      assert.deepEqual(questions.map((item) => item.tool.askUserQuestionResult), results);
      assert.equal(projected.filter((item) => item.role === 'user').length, 1);
      assert.equal(projected.at(-1).content, final.content);
    }
  }
});

run('history load 从 meta 消息恢复 turn_net_diff 并关联用户 item', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u-net', role: 'user', content: 'change it', timestamp: '2026-08-15T00:00:00Z' },
      { id: 'a-net', role: 'assistant', content: 'done', timestamp: '2026-08-15T00:00:01Z' },
      turnNetDiffMessage('u-net'),
    ],
    events: [],
  }).state;

  assert.equal(loaded.items.some((item) => item.content === '[Turn net diff]'), false);
  const user = loaded.items.find((item) => item.role === 'user');
  assert.equal(user.turnNetDiff.userMessageUuid, 'u-net');
  assert.equal(user.turnNetDiff.complete, true);
  assert.equal(user.turnNetDiff.files[0].file, 'src/a.js');
  assert.equal(loaded.turnNetDiffs.get('u-net').files[0].additions, 1);
});

run('live turn_diff 与 transcript_replace 都恢复到对应用户 item', () => {
  let state = reduceTranscriptEvent(createTranscriptState(), {
    type: 'message',
    seq: 1,
    payload: { id: 'u-live', role: 'user', content: 'live change' },
  }).state;
  state = reduceTranscriptEvent(state, {
    type: 'turn_diff',
    seq: 2,
    payload: turnNetDiffPayload('u-live'),
  }).state;
  assert.equal(state.items[0].turnNetDiff.files[0].file, 'src/a.js');

  state = reduceTranscriptEvent(state, {
    type: 'transcript_replace',
    seq: 3,
    payload: {
      messages: [
        { id: 'u-replaced', role: 'user', content: 'replacement' },
        turnNetDiffMessage('u-replaced', { files: [] }),
      ],
    },
  }).state;
  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].turnNetDiff.userMessageUuid, 'u-replaced');
  assert.deepEqual(state.items[0].turnNetDiff.files, []);
});

run('turn_net_diff 严格拒绝坏字段和坏 hunk', () => {
  assert.equal(normalizeTurnNetDiffRecord(turnNetDiffPayload('u-valid')).complete, true);
  assert.equal(normalizeTurnNetDiffRecord(turnNetDiffPayload('u-bad-count', {
    files: [{ file: 'a.js', additions: -1, deletions: 0, hunks: [] }],
  })), null);
  assert.equal(normalizeTurnNetDiffRecord(turnNetDiffPayload('u-unsafe-count', {
    files: [{ file: 'a.js', additions: Number.MAX_SAFE_INTEGER + 1, deletions: 0, hunks: [] }],
  })), null);
  assert.equal(normalizeTurnNetDiffRecord(turnNetDiffPayload('u-bad-hunk', {
    files: [{
      file: 'a.js', additions: 1, deletions: 0,
      hunks: [{ old_start: 0, old_count: 0, new_start: 1, new_count: 1,
        lines: [{ kind: 'mystery', text: 'x' }] }],
    }],
  })), null);
});

run('history load 没有 turn_timing 时保留 timestamp fallback', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u-1', role: 'user', content: 'do work', timestamp: '2026-06-04T00:00:00Z' },
      { id: 'a-1', role: 'assistant', content: 'I will inspect first', timestamp: '2026-06-04T00:00:01Z' },
      {
        id: 'tool-1',
        role: 'tool',
        content: 'read file',
        timestamp: '2026-06-04T00:00:02Z',
        metadata: { tool_summary: { verb: 'Read', object: 'src/a.js', metrics: [] } },
      },
      {
        id: 'done-1',
        role: 'tool',
        tool: 'task_complete',
        content: 'done',
        timestamp: '2026-06-04T00:00:03Z',
        metadata: { tool_summary: { verb: 'complete', object: 'task', metrics: [{ label: 'summary', value: 'done' }] } },
      },
    ],
    events: [],
  }).state;

  const projected = projectLoadedItems(loaded.items);
  assert.equal(projected[1].title, '已处理 2s');
});

run('history load error timing 不把 termination notice 折叠进 processed summary', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u-1', role: 'user', content: 'do work', timestamp: '2026-06-04T00:00:00Z' },
      { id: 'a-1', role: 'assistant', content: 'I will inspect first', timestamp: '2026-06-04T00:00:01Z' },
      {
        id: 'tool-1',
        role: 'tool',
        content: 'read file',
        timestamp: '2026-06-04T00:00:02Z',
        metadata: { tool_summary: { verb: 'Read', object: 'src/a.js', metrics: [] } },
      },
      { id: 'a-2', role: 'assistant', content: 'partial answer', timestamp: '2026-06-04T00:00:03Z' },
      turnTimingMessage('u-1', 3000, 'error'),
    ],
    events: [
      { type: 'error', payload: { reason: 'provider failed' }, seq: 1 },
    ],
  }).state;

  const projected = projectLoadedItems(loaded.items);
  const notice = projected.at(-1);
  assert.equal(notice.kind, 'termination_notice');
  assert.equal(notice.content, '任务已终止：provider failed');
  assert.equal(projected.some((item) => item.kind === 'activity_summary' && item.collapsedItems?.includes(notice)), false);
  assert.equal(projected.some((item) => item.content === '[Turn timing]'), false);
});

run('history load 不显示内部 meta 消息', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'm1', role: 'system', content: '[Compact boundary]', is_meta: true },
      { id: 's1', role: 'system', content: '[Conversation summary]\nold prompt summarized' },
      { id: 'u1', role: 'user', content: 'kept prompt' },
    ],
    events: [],
  }).state;
  assert.deepEqual(loaded.items.map((item) => item.content), [
    '[Conversation summary]\nold prompt summarized',
    'kept prompt',
  ]);
});

run('history load 不显示隐藏 goal context 消息', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'visible prompt' },
      {
        id: 'g1',
        role: 'user',
        content: '<goal_context>continue</goal_context>',
        metadata: { hidden_goal_context: true },
      },
      { id: 'a1', role: 'assistant', content: 'visible answer' },
    ],
    events: [],
  }).state;

  assert.deepEqual(loaded.items.map((item) => item.content), ['visible prompt', 'visible answer']);
});

run('history load 保留原始 message ordinal 供搜索结果定位', () => {
  const loaded = loadTranscriptHistory(createTranscriptState({ title: 's1' }), {
    messages: [
      { id: 'u1', role: 'user', content: 'first visible prompt' },
      {
        id: 'g1',
        role: 'user',
        content: '<goal_context>continue</goal_context>',
        metadata: { hidden_goal_context: true },
      },
      { id: 'u2', role: 'user', content: 'matched visible prompt' },
    ],
    events: [],
  }).state;

  assert.deepEqual(
    loaded.items.filter((item) => item.role === 'user').map((item) => item.messageOrdinal),
    [0, 2],
  );
});

run('新 transcript token usage 默认为 unknown 且不跨 session 继承', () => {
  const previous = reduceMany([
    { type: 'usage', payload: { prompt_tokens: 8000, completion_tokens: 1, total_tokens: 8001, has_data: true }, seq: 1 },
  ]);
  assert.equal(previous.tokenUsage.promptTokens, 8000);

  const fresh = createTranscriptState({ title: 'next' });
  assert.equal(fresh.tokenUsage, null);

  const loaded = loadTranscriptHistory(previous, { messages: [], events: [] }).state;
  assert.equal(loaded.tokenUsage, null);
});

run('tool lifecycle 保留进度、summary、失败输出、hunks 和附件', () => {
  const hunk = { file: 'a.txt', old_start: 1, old_lines: ['a'], new_start: 1, new_lines: ['b'] };
  const attachment = { id: 'att-img', name: 'screen.png', mime_type: 'image/png', kind: 'image' };
  const state = reduceMany([
    { type: 'tool_start', payload: { tool: 'file_edit', display_override: 'edit a.txt' }, seq: 1 },
    { type: 'tool_update', payload: { tool: 'file_edit', tail_lines: ['patching'], total_lines: 1, total_bytes: 8, elapsed_seconds: 2 }, seq: 2 },
    { type: 'tool_end', payload: { tool: 'file_edit', success: false, summary: { verb: 'Edit', object: 'a.txt' }, output: 'failed', hunks: [hunk], attachments: [attachment] }, seq: 3 },
  ]);
  assert.equal(state.items.length, 1);
  const tool = state.items[0].tool;
  assert.equal(tool.isDone, true);
  assert.equal(tool.success, false);
  assert.equal(tool.summary.object, 'a.txt');
  assert.equal(tool.output, 'failed');
  assert.deepEqual(tool.hunks, [hunk]);
  assert.deepEqual(tool.attachments, [attachment]);
});

run('旧 daemon 的无摘要 tool_end 使用 tool_start 参数生成通用摘要', () => {
  const state = reduceMany([
    {
      type: 'tool_start',
      payload: {
        tool: 'glob',
        tool_call_id: 'call-glob',
        args: { pattern: '**/*', path: 'C:/repo', options: { hidden: true } },
      },
      seq: 1,
    },
    {
      type: 'tool_end',
      payload: {
        tool: 'glob',
        tool_call_id: 'call-glob',
        success: true,
        output: 'matched files',
      },
      seq: 2,
    },
  ]);

  assert.equal(state.items.length, 1);
  assert.deepEqual(state.items[0].tool.summary, {
    verb: 'Glob',
    object: '**/* · C:/repo · {"hidden":true}',
    icon: '*',
    metrics: [],
  });
});

run('task_complete live tool_end 的持久消息 ID 进入完成总结投影', () => {
  const state = reduceMany([
    {
      type: 'tool_start',
      payload: {
        tool: 'task_complete',
        tool_call_id: 'call-done',
        is_task_complete: true,
        args: { summary: '## 完成\n- 已验证' },
      },
      seq: 1,
    },
    {
      type: 'tool_end',
      payload: {
        tool: 'task_complete',
        tool_call_id: 'call-done',
        success: true,
        message_id: 'done-live',
        summary: { verb: 'complete', object: 'task', metrics: [{ label: 'summary', value: '## 完成\n- 已验证' }] },
        output: '## 完成\n- 已验证',
      },
      seq: 2,
    },
  ]);

  assert.equal(state.items[0].messageId, 'done-live');
  const projected = projectLoadedItems(state.items);
  assert.equal(projected[0].kind, 'completion_summary');
  assert.equal(projected[0].messageId, 'done-live');
  assert.notEqual(projected[0].messageId, projected[0].id);
});

run('tool_start 保留原始 args 供工具块展开显示完整命令', () => {
  const command = 'cd C:\\Users\\shao\\acecode && git log --oneline --since="2026-01-01" | wc -l';
  const state = reduceMany([
    {
      type: 'tool_start',
      payload: {
        tool: 'bash',
        args: { command },
        display_override: 'bash  cd C:\\Users\\sh...',
        command_preview: 'cd C:\\Users\\sh...',
      },
      seq: 1,
    },
    {
      type: 'tool_end',
      payload: {
        tool: 'bash',
        success: false,
        summary: { verb: 'Ran', object: 'cd C:\\Users\\sh...' },
        output: "'wc' 不是内部或外部命令",
      },
      seq: 2,
    },
  ]);
  const tool = state.items[0].tool;
  assert.equal(tool.displayOverride, 'bash  cd C:\\Users\\sh...');
  assert.equal(tool.summary.object, 'cd C:\\Users\\sh...');
  assert.equal(tool.args.command, command);
});

run('tool lifecycle 保留 AskUserQuestion 确认结果 metadata', () => {
  const state = reduceMany([
    { type: 'tool_start', payload: { tool: 'AskUserQuestion', tool_call_id: 'call-ask' }, seq: 1 },
    {
      type: 'tool_end',
      payload: {
        tool: 'AskUserQuestion',
        tool_call_id: 'call-ask',
        success: true,
        metadata: {
          ask_user_question_result: {
            items: [
              { question: '是否直接修改?', answer: '直接修改并补测试' },
              { question: '清理时机?', answer: 'onBeforeUnmount' },
            ],
          },
        },
      },
      seq: 2,
    },
  ]);
  assert.equal(state.items.length, 1);
  const tool = state.items[0].tool;
  assert.equal(tool.isDone, true);
  assert.equal(tool.success, true);
  assert.equal(tool.askUserQuestionResult.items.length, 2);
  assert.equal(tool.askUserQuestionResult.items[1].answer, 'onBeforeUnmount');
});

run('agent_progress 更新活动状态且 busy 结束时清理', () => {
  const state = reduceMany([
    { type: 'busy_changed', payload: { busy: true }, seq: 1 },
    {
      type: 'agent_progress',
      payload: {
        phase: 'tool_planning',
        label: '正在准备调用 grep',
        detail: '参数 2 KB',
        tool: 'grep',
        tool_call_id: 'call-1',
        tool_index: 0,
        started_at_ms: 1000,
      },
      timestamp_ms: 1200,
      seq: 2,
    },
  ]);
  assert.equal(state.activity.phase, 'tool_planning');
  assert.equal(state.activity.tool, 'grep');
  assert.equal(state.activity.toolCallId, 'call-1');
  assert.equal(state.activity.startedAtMs, 1000);

  const cleared = reduceTranscriptEvent(state, { type: 'busy_changed', payload: { busy: false }, seq: 3 }).state;
  assert.equal(cleared.activity, null);
});

run('model_retry 活动状态保留无限重试元数据且不追加 transcript', () => {
  const before = reduceMany([
    { type: 'busy_changed', payload: { busy: true }, seq: 1 },
    { type: 'token', payload: { text: 'partial' }, seq: 2 },
  ]);
  const itemCountBefore = before.items.length;
  const next = reduceTranscriptEvent(before, {
    type: 'agent_progress',
    payload: {
      phase: 'model_retry',
      label: '网络暂时不可用，等待重试',
      detail: '第 12 次重试',
      started_at_ms: 1000,
      retry_attempt: 12,
      retry_delay_ms: 1200000,
      retry_at_ms: 1201000,
      retry_max_attempts: -1,
    },
    timestamp_ms: 1100,
    seq: 3,
  }).state;

  assert.equal(next.items.length, itemCountBefore);
  assert.equal(next.activity.phase, 'model_retry');
  assert.equal(next.activity.retryAttempt, 12);
  assert.equal(next.activity.retryDelayMs, 1200000);
  assert.equal(next.activity.retryAtMs, 1201000);
  assert.equal(next.activity.retryMaxAttempts, -1);
});

run('tool_call_id 优先关联并行同名工具', () => {
  const state = reduceMany([
    { type: 'tool_start', payload: { tool: 'grep', tool_call_id: 'call-a', tool_index: 0 }, seq: 1 },
    { type: 'tool_start', payload: { tool: 'grep', tool_call_id: 'call-b', tool_index: 1 }, seq: 2 },
    { type: 'tool_update', payload: { tool: 'grep', tool_call_id: 'call-b', tail_lines: ['B'], total_lines: 1 }, seq: 3 },
    { type: 'tool_end', payload: { tool: 'grep', tool_call_id: 'call-a', success: true }, seq: 4 },
    { type: 'tool_end', payload: { tool: 'grep', tool_call_id: 'call-b', success: false, output: 'bad' }, seq: 5 },
  ]);
  assert.equal(state.items.length, 2);
  const [a, b] = state.items.map((item) => item.tool);
  assert.equal(a.toolCallId, 'call-a');
  assert.equal(b.toolCallId, 'call-b');
  assert.equal(a.isDone, true);
  assert.equal(a.success, true);
  assert.deepEqual(b.tailLines, ['B']);
  assert.equal(b.success, false);
  assert.equal(b.output, 'bad');
});

run('reasoning 只进入 DeepSeek 轨迹 partial 且不追加到可见 assistant 消息', () => {
  const state = reduceMany([
    { type: 'busy_changed', payload: { busy: true, turn_id: 'turn-live' }, seq: 1 },
    { type: 'model_step_start', payload: { step_index: 2 }, seq: 2 },
    { type: 'reasoning', payload: { text: 'hidden ' }, seq: 3 },
    { type: 'reasoning', payload: { text: 'thought' }, seq: 4 },
    { type: 'token', payload: { text: 'visible' }, seq: 5 },
  ]);
  assert.equal(state.items.length, 1);
  assert.equal(state.items[0].role, 'assistant');
  assert.equal(state.items[0].content, 'visible');
  assert.deepEqual(state.trajectoryPartial, {
    turnId: 'turn-live',
    turn: 1,
    step: 2,
    blocks: [
      { kind: 'reasoning', text: 'hidden thought' },
      { kind: 'text', text: 'visible' },
    ],
  });

  const ended = reduceTranscriptEvent(state, {
    type: 'busy_changed', payload: { busy: false }, seq: 6,
  }).state;
  assert.equal(ended.trajectoryPartial, null);
});

run('busy 历史快照为缺少开始事件的轨迹流式回复恢复稳定回合身份', () => {
  const loaded = loadTranscriptHistory(createTranscriptState(), {
    messages: [], busy: true, active_turn_id: 'restored-turn', turn_count: 6,
    events: [
      { type: 'model_step_start', payload: { step_index: 1 }, seq: 1 },
      { type: 'token', payload: { text: 'seventh reply' }, seq: 2 },
    ],
  }).state;
  assert.equal(loaded.trajectoryPartial.turnId, 'restored-turn');
  assert.deepEqual(loaded.trajectoryPartial.blocks, [{ kind: 'text', text: 'seventh reply' }]);
});

run('transcript_replace 替换可见 transcript 并清理 token usage', () => {
  const previous = reduceMany([
    { type: 'message', payload: { id: 'u-old', role: 'user', content: 'old prompt' }, seq: 1 },
    { type: 'usage', payload: { prompt_tokens: 1000, total_tokens: 1000, has_data: true }, seq: 2 },
    { type: 'busy_changed', payload: { busy: true }, seq: 3 },
  ]);
  assert.equal(previous.items.length, 1);
  assert.equal(previous.tokenUsage.promptTokens, 1000);

  const state = reduceMany([
    {
      type: 'transcript_replace',
      payload: {
        messages: [
          { id: 'meta', role: 'system', content: '[Compact boundary]', is_meta: true },
          { id: 'summary', role: 'system', content: '[Conversation summary]\nold prompt summarized' },
          { id: 'u-keep', role: 'user', content: 'kept prompt' },
        ],
      },
      seq: 4,
    },
    {
      type: 'message',
      payload: { role: 'system', content: 'Compacted 2 messages, saved ~400 tokens.' },
      seq: 5,
    },
    { type: 'busy_changed', payload: { busy: false }, seq: 6 },
  ], previous);

  assert.deepEqual(state.items.map((item) => item.content), [
    '[Conversation summary]\nold prompt summarized',
    'kept prompt',
    'Compacted 2 messages, saved ~400 tokens.',
  ]);
  assert.equal(state.items.some((item) => item.content === 'old prompt'), false);
  assert.equal(state.tokenUsage, null);
  assert.equal(state.busy, false);
  assert.equal(state.status, 'idle');
});

run('compact marker 追加后保留旧消息', () => {
  const previous = reduceMany([
    { type: 'message', payload: { id: 'u-old', role: 'user', content: 'old prompt' }, seq: 1 },
    { type: 'message', payload: { id: 'a-old', role: 'assistant', content: 'old response' }, seq: 2 },
  ]);

  const state = reduceMany([
    {
      type: 'message',
      payload: {
        id: 'compact-marker',
        role: 'system',
        content: 'Compacted 2 messages, saved ~400 tokens.',
        metadata: { transcript_only: true },
      },
      seq: 3,
    },
  ], previous);

  assert.deepEqual(state.items.map((item) => item.content), [
    'old prompt',
    'old response',
    'Compacted 2 messages, saved ~400 tokens.',
  ]);
});

run('transcript_replace 清理正在流式输出和活动工具映射', () => {
  const previous = reduceMany([
    { type: 'token', payload: { text: 'partial' }, seq: 1 },
  ]);
  assert.notEqual(previous.streamingId, null);
  const withToolMap = {
    ...previous,
    toolMap: new Map([['call-1', 42]]),
  };

  const state = reduceTranscriptEvent(withToolMap, {
    type: 'transcript_replace',
    payload: { messages: [{ id: 'u1', role: 'user', content: 'after compact' }] },
    seq: 3,
  }).state;

  assert.equal(state.streamingId, null);
  assert.equal(state.toolMap.size, 0);
  assert.deepEqual(state.items.map((item) => item.content), ['after compact']);
});

run('timeout retry 的 transcript_replace 丢弃失败连接的 partial token', () => {
  const previous = reduceMany([
    { type: 'message', payload: { id: 'u1', role: 'user', content: 'work' }, seq: 1 },
    { type: 'token', payload: { text: 'partial from timed out stream' }, seq: 2 },
  ]);

  const reset = reduceTranscriptEvent(previous, {
    type: 'transcript_replace',
    payload: { messages: [{ id: 'u1', role: 'user', content: 'work' }] },
    seq: 3,
  }).state;
  const final = reduceMany([
    { type: 'token', payload: { text: 'final' }, seq: 4 },
    { type: 'message', payload: { id: 'a1', role: 'assistant', content: 'final' }, seq: 5 },
  ], reset);

  assert.equal(final.streamingId, null);
  assert.deepEqual(final.items.map((item) => item.content), ['work', 'final']);
});

run('新 session 不继承上一 session 活动状态', () => {
  const previous = reduceMany([
    { type: 'busy_changed', payload: { busy: true }, seq: 1 },
    { type: 'agent_progress', payload: { phase: 'model_waiting', label: '等待' }, seq: 2 },
  ]);
  assert.equal(previous.activity.phase, 'model_waiting');

  const fresh = createTranscriptState({ title: 'next' });
  assert.equal(fresh.activity, null);

  const loaded = loadTranscriptHistory(previous, { messages: [], events: [] }).state;
  assert.equal(loaded.activity, null);
});

run('compact projection 只取最近窗口且不改写 item 内容', () => {
  const items = Array.from({ length: 10 }, (_, index) => ({ kind: 'msg', id: index + 1, role: 'assistant', content: `m${index + 1}` }));
  const compact = projectCompactTranscriptItems(items, 4);
  assert.deepEqual(compact.map((item) => item.content), ['m7', 'm8', 'm9', 'm10']);
  assert.equal(compact[0], items[6]);
});

run('compact projection 将旧工具调用和返回统一为摘要工具项', () => {
  const compact = projectCompactTranscriptItems([
    { kind: 'msg', id: 1, role: 'user', content: 'find files' },
    {
      kind: 'msg',
      id: 2,
      role: 'tool_call',
      content: '[Tool: glob] {"pattern":"**/*","path":"C:/work"}',
      tool_call_id: 'call-glob',
    },
    {
      kind: 'msg',
      id: 3,
      role: 'tool_result',
      content: 'a.cpp',
      tool_call_id: 'call-glob',
    },
  ], 4);

  assert.equal(compact.length, 2);
  assert.equal(compact[1].kind, 'tool');
  assert.equal(compact[1].tool.summary.verb, 'Glob');
  assert.equal(compact[1].tool.summary.object, '**/* · C:/work');
  assert.equal(compact.some((item) => item.role === 'tool_call' || item.role === 'tool_result'), false);
});

run('live/static 判定区分 active running 与磁盘历史', () => {
  assert.equal(canLiveMonitorSession({ id: 's1', active: true }), true);
  assert.equal(canLiveMonitorSession({ id: 's1', status: 'running' }), true);
  assert.equal(canLiveMonitorSession({ id: 's1', status: 'idle', active: false }), false);
  assert.equal(canLiveMonitorSession({ id: 's1', active: true, resumePending: true }), false);
  assert.equal(canLiveMonitorSession({ id: 's1', active: true, resumePending: true }, true), false);
  assert.equal(canLiveMonitorSession({ id: 's1', active: false, resumeFailed: true }, true), false);
  assert.equal(canLiveMonitorSession({ id: 's1', active: true, resumeFailed: true }), false);
  assert.equal(canLiveMonitorSession({ id: 's1' }, true), true);
  assert.equal(canLiveMonitorSession({ id: 's1', active: true }, false), false);
});

// 回归: "desktop 消息显示不全" —— 实时 WS 已流式累积到完整 assistant 文本,
// 但晚解析的 REST 初始快照(messages 尚未含进行中的 assistant、events 只回放
// 了部分 token,seq 落后)会整体覆盖,把界面截断成半截;切会话(重新挂载
// 走完整 REST)才恢复。preserveLiveAssistantTailOnLoad 在快照比实时旧且实时
// 尾巴更完整时保留实时文本,杜绝这种回退。
run('防回退: 更旧的 REST 快照不得截断实时已累积的 assistant 尾巴', () => {
  // 实时态: WS 已收到完整文本,seq 推进到 12。
  const live = createTranscriptState({
    lastSeq: 12,
    streamingId: 7,
    items: [
      { kind: 'msg', id: 1, role: 'user', content: '问题', messageId: 'u1' },
      { kind: 'msg', id: 7, role: 'assistant', content: '我发现了根本差异：A 与 B 不同', streaming: true, streamDraft: true },
    ],
    nextItemId: 8,
  });
  // 快照: assistant 尚未落库(messages 无),events 只回放了 2 个 token,seq=2。
  const loaded = createTranscriptState({
    lastSeq: 2,
    streamingId: 99,
    items: [
      { kind: 'msg', id: 1, role: 'user', content: '问题', messageId: 'u1' },
      { kind: 'msg', id: 99, role: 'assistant', content: '我发', streaming: true, streamDraft: true },
    ],
    nextItemId: 100,
  });
  const merged = preserveLiveAssistantTailOnLoad(loaded, live);
  assert.equal(lastAssistantText(merged), '我发现了根本差异：A 与 B 不同', '应保留更完整的实时文本');
  assert.ok((merged.lastSeq || 0) >= 12, 'lastSeq 不得回退到快照的低水位');
});

run('防回退: 推入实时草稿后 streamingId 跟着走,后续 token 不另起一条气泡', () => {
  // 触发场景:切进正在流式输出的会话,REST 快照只到用户消息(assistant 尚未落盘),
  // WS 在快照返回前已收到一截草稿。旧实现把草稿推进快照末尾却不接管 streamingId,
  // 之后到达的 token 又新开一条草稿 → 同一段正文显示成「前半截 + 后半截」,
  // 最终 message 事件只替换后者,前半截永久留下。
  const live = createTranscriptState({
    lastSeq: 12,
    streamingId: 7,
    items: [
      { kind: 'msg', id: 7, role: 'assistant', content: '正在分析问题', streaming: true, streamDraft: true },
    ],
    nextItemId: 8,
  });
  const loaded = createTranscriptState({
    lastSeq: 0,
    items: [
      { kind: 'msg', id: 1, role: 'user', content: '问题', messageId: 'u1' },
      { kind: 'msg', id: 2, role: 'assistant', content: '', messageId: 'a0' },
      { kind: 'msg', id: 3, role: 'user', content: '继续', messageId: 'u2' },
    ],
    nextItemId: 4,
  });
  let state = preserveLiveAssistantTailOnLoad(loaded, live);
  assert.equal(state.streamingId, 4);
  state = reduceMany([
    { type: 'token', payload: { text: ',稍等' }, seq: 13 },
    { type: 'message', payload: { id: 'a1', role: 'assistant', content: '正在分析问题,稍等' }, seq: 14 },
  ], state);
  assert.deepEqual(
    state.items.map((item) => `${item.role}:${item.content}`),
    ['user:问题', 'assistant:', 'user:继续', 'assistant:正在分析问题,稍等'],
  );
  assert.equal(state.items[3].messageId, 'a1');
  assert.equal(state.streamingId, null);
});

run('防回退: 更旧的 REST 快照不得清除实时 busy、activity 和 active turn', () => {
  const live = reduceMany([
    {
      type: 'busy_changed',
      payload: { busy: true, turn_id: 'turn-live' },
      seq: 11,
    },
    {
      type: 'agent_progress',
      payload: {
        phase: 'model_waiting',
        label: '正在等待模型响应',
        started_at_ms: 1000,
      },
      seq: 12,
    },
  ]);
  const loaded = createTranscriptState({
    lastSeq: 3,
    busy: false,
    activeTurnId: '',
    status: 'idle',
    activity: null,
    loadState: 'loaded',
  });
  const guarded = preserveLiveRuntimeOnLoad(loaded, live);
  assert.equal(guarded.busy, true);
  assert.equal(guarded.activeTurnId, 'turn-live');
  assert.equal(guarded.status, 'running');
  assert.equal(guarded.activity?.phase, 'model_waiting');
  assert.equal(guarded.loadState, 'loaded');
  assert.equal(guarded.lastSeq, 3, '仍由 catch-up 从 REST 水位补齐其余事件');
});

run('防回退: REST 序列不旧时不保留 live runtime', () => {
  const live = createTranscriptState({
    lastSeq: 4,
    busy: true,
    activeTurnId: 'turn-live',
    status: 'running',
    activity: { phase: 'model_waiting' },
  });
  const loaded = createTranscriptState({ lastSeq: 5, busy: false, status: 'idle' });
  assert.equal(preserveLiveRuntimeOnLoad(loaded, live), loaded);
});

run('推理或 token 流把丢失的 busy 拉回 running', () => {
  let state = reduceTranscriptEvent(createTranscriptState(), {
    type: 'reasoning',
    payload: { text: '先核对文件栏怎么打开' },
    seq: 1,
  }).state;
  assert.equal(state.busy, true);
  assert.equal(state.status, 'running');
  assert.equal(isTranscriptActivelyRunning(state), true);

  state = reduceTranscriptEvent(createTranscriptState(), {
    type: 'token',
    payload: { text: '找到了现有的文件链接模块。' },
    seq: 1,
  }).state;
  assert.equal(state.busy, true);
  assert.equal(state.status, 'running');
  assert.notEqual(state.streamingId, null);
});

run('防回退: live 只有推理流时不得把 REST busy 快照冲成 idle', () => {
  const live = reduceTranscriptEvent(createTranscriptState({ lastSeq: 0 }), {
    type: 'reasoning',
    payload: { text: '先看现有的文件链接' },
    seq: 8,
  }).state;
  assert.equal(live.busy, true);

  const loaded = createTranscriptState({
    lastSeq: 3,
    busy: true,
    activeTurnId: 'turn-rest',
    status: 'running',
    loadState: 'loaded',
  });
  const liveWithoutBusyFlag = {
    ...live,
    busy: false,
    status: 'idle',
    activeTurnId: '',
  };
  const guarded = preserveLiveRuntimeOnLoad(loaded, liveWithoutBusyFlag);
  assert.equal(guarded.busy, true);
  assert.equal(guarded.status, 'running');
  assert.equal(guarded.activeTurnId, 'turn-rest');
  assert.ok(guarded.trajectoryPartial?.blocks?.length > 0);
});

run('进行中的流式草稿即使 busy 被清掉也仍视为 running', () => {
  assert.equal(isTranscriptActivelyRunning({
    busy: false,
    status: 'idle',
    streamingId: 7,
  }), true);
  assert.equal(isTranscriptActivelyRunning({
    busy: false,
    status: 'idle',
    trajectoryPartial: { blocks: [{ kind: 'reasoning', text: '思考中' }] },
  }), true);
  assert.equal(isTranscriptActivelyRunning({
    busy: false,
    status: 'idle',
  }), false);
});

// 场景: 快照不比实时旧(seq >= 实时)时直接采用快照,不做任何保留 —— 这是
// 已完成回合 / 首次加载的正常路径,快照才是权威。
run('防回退: 快照较新或首次加载时原样采用快照', () => {
  const liveEmpty = createTranscriptState();
  const loaded = createTranscriptState({
    lastSeq: 5,
    items: [{ kind: 'msg', id: 1, role: 'assistant', content: '完整内容', messageId: 'a1' }],
    nextItemId: 2,
  });
  // 首次加载: 实时态为空 → 原样返回快照对象。
  assert.equal(preserveLiveAssistantTailOnLoad(loaded, liveEmpty), loaded);

  // 实时 seq 不超过快照 → 用快照(快照含已落库的完整 assistant)。
  const liveBehind = createTranscriptState({
    lastSeq: 3,
    items: [{ kind: 'msg', id: 9, role: 'assistant', content: '半截', streamDraft: true }],
    nextItemId: 10,
  });
  assert.equal(preserveLiveAssistantTailOnLoad(loaded, liveBehind), loaded);
});

// 场景: 实时更长但快照同样更新(seq 更高)时不抢 —— 防止保护逻辑误伤
// 正常的快照权威路径(只在快照确实更旧时才介入)。
run('防回退: 快照 seq 更高时即便实时文本更长也以快照为准', () => {
  const live = createTranscriptState({
    lastSeq: 4,
    items: [{ kind: 'msg', id: 1, role: 'assistant', content: '很长很长的旧内容', streamDraft: true }],
    nextItemId: 2,
  });
  const loaded = createTranscriptState({
    lastSeq: 9,
    items: [{ kind: 'msg', id: 1, role: 'assistant', content: '短', messageId: 'a1' }],
    nextItemId: 2,
  });
  assert.equal(preserveLiveAssistantTailOnLoad(loaded, live), loaded);
});

// 架构守护: useSessionTranscript 的加载 effect 不得依赖 ref 的对象身份。
// App 侧 replaceActiveRef / 元数据更新会在 sid 不变时造出新 ref 对象;若
// deps 含 ref,每次都会把 transcript 重置回 loading + 全量重拉历史(可见
// 症状即 desktop 日志的 "tail shrank via catchup: lastSeq 0→NNNN")。
const transcriptSource = (await import('node:fs')).readFileSync(
  new URL('./sessionTranscript.js', import.meta.url),
  'utf8',
).replace(/\r\n?/g, '\n');
run('架构: 历史加载只依赖会话与连接身份，实时性单独更新', () => {
  assert.match(transcriptSource, /\}, \[api, sid\]\);/);
  assert.match(transcriptSource, /\}, \[isLive, store\]\);/);
  assert.doesNotMatch(transcriptSource, /\}, \[api, isLive, sid\]\);/);
  assert.doesNotMatch(transcriptSource, /\}, \[api, isLive, ref, sid\]\);/);
});

run('history load 未完成调用复用 ID 时使用最近一次调用名称', () => {
  for (const nextTurn of [false, true]) {
    const messages = [
      { id: 'u1', role: 'user', content: 'first' },
      { id: 'a1', role: 'assistant', tool_calls: [persistedToolCall('reused', 'bash', '{}')] },
      ...(nextTurn ? [{ id: 'u2', role: 'user', content: 'continue' }] : []),
      { id: 'a2', role: 'assistant', tool_calls: [persistedToolCall('reused', 'file_read', '{}')] },
      { id: 't2', role: 'tool', tool_call_id: 'reused', content: 'file contents' },
    ];
    const loaded = loadTranscriptHistory(createTranscriptState(), { messages, events: [] }).state;
    assert.equal(loaded.items.find((item) => item.messageId === 't2')?.tool_name, 'file_read');
  }
});

run('history load 不用上一用户回合未完成的调用给孤立结果补名', () => {
  const messages = [
    { id: 'u1', role: 'user', content: 'first' },
    { id: 'a1', role: 'assistant', tool_calls: [persistedToolCall('orphan', 'bash', '{}')] },
    { id: 'u2', role: 'user', content: 'continue' },
    { id: 't2', role: 'tool', tool_call_id: 'orphan', content: 'unmatched result' },
  ];
  const loaded = loadTranscriptHistory(createTranscriptState(), { messages, events: [] }).state;
  assert.equal(loaded.items.find((item) => item.messageId === 't2')?.tool_name, undefined);
});

run('history load 普通工具的 cancelled metadata 不生成问答结果', () => {
  const loaded = loadTranscriptHistory(createTranscriptState(), {
    messages: [{ id: 'other', role: 'tool', tool: 'bash', content: 'cancelled', metadata: { cancelled: true } }],
    events: [],
  }).state;
  assert.equal(loaded.items[0].kind, 'msg');
  assert.equal(loaded.items[0].tool_name, 'bash');
});

run('advisor selection follows the latest session event and off clears full text', () => {
  const chosen = reduceMany([
    { type: 'session_updated', seq: 7, payload: { advisor_model: 'Review model', advisor_full_text: true } },
    { type: 'session_updated', seq: 6, payload: { advisor_model: '' } },
  ]);
  assert.equal(chosen.advisorModel, 'Review model');
  assert.equal(chosen.advisorFullText, true);
  const disabled = reduceTranscriptEvent(chosen, {
    type: 'session_updated', seq: 8, payload: { advisor_model: '', advisor_full_text: false },
  }).state;
  assert.equal(disabled.advisorModel, '');
  assert.equal(disabled.advisorFullText, false);
});
