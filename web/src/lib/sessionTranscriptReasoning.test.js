import assert from 'node:assert/strict';
import {
  applyTranscriptReplayEvents,
  createTranscriptState,
  loadTranscriptHistory,
  reduceTranscriptEvent,
} from './sessionTranscript.js';
import { projectCollapsedTranscriptItems } from './transcriptProjection.js';

// 「展示思考过程」(web_ui.show_thinking):思考挂在条目上,投影层按回合汇成一个 reasoning_block。
// 这里的四个场景对应思考可能重复显示的四条路:实时、重载、回合中途打开会话(REST + 回放)、
// WS 带旧游标重连。每个场景都断言每段思考只出现一次。

let seq = 0;
function ev(type, payload = {}, extra = {}) {
  seq += 1;
  return { type, seq, payload, ts: 1_000 + seq, ...extra };
}

function reduceAll(state, events) {
  return events.reduce((current, event) => reduceTranscriptEvent(current, event).state, state);
}

function reasoningBlocks(items, options = {}) {
  return projectCollapsedTranscriptItems(items, { showThinking: true, ...options })
    .filter((item) => item.kind === 'reasoning_block');
}

const toolMetadata = { tool_summary: { icon: '*', verb: 'Ran', object: 'ls', metrics: [] } };

// 场景:实时看完一个两步回合(第一步只想 + 调工具,第二步想 + 回答)。
// 期望:第一步的思考挂在工具行上,第二步的挂在回答上;打开开关时用户消息后面只有一个
// 思考区域,按步骤顺序列两段;回合进行中、第二步还没出正文时,暂存的思考也画进这个区域。
{
  seq = 0;
  let state = createTranscriptState({ isLive: true });
  state = reduceAll(state, [
    ev('busy_changed', { busy: true, turn_id: 't1' }),
    ev('message', { role: 'user', content: '列一下文件', id: 'u1' }),
    ev('model_step_start', { step_index: 1 }),
    ev('reasoning', { text: '先看看' }),
    ev('reasoning', { text: '目录。' }),
    ev('tool_start', { tool: 'bash', tool_call_id: 'c1', args: { command: 'ls' } }),
    ev('tool_end', { tool: 'bash', tool_call_id: 'c1', success: true, output: 'a.txt' }),
    ev('model_step_start', { step_index: 2 }),
    ev('reasoning', { text: '只有一个文件。' }),
  ]);
  assert.equal(state.pendingReasoning, '只有一个文件。');
  const toolItem = state.items.find((item) => item.kind === 'tool');
  assert.equal(toolItem.reasoning, '先看看目录。');

  const live = reasoningBlocks(state.items, {
    deferTrailingToolSummary: true,
    ensureLiveActivity: true,
    pendingReasoning: state.pendingReasoning,
  });
  assert.equal(live.length, 1);
  assert.deepEqual(live[0].segments, ['先看看目录。', '只有一个文件。']);
  assert.equal(live[0].live, true);
  assert.equal(live[0].thinking, true);

  state = reduceAll(state, [
    ev('token', { text: '只有 a.txt。' }),
    ev('message', { role: 'assistant', content: '只有 a.txt。', id: 'a1' }),
    ev('done', { turn_id: 't1', outcome: 'completed' }),
  ]);
  assert.equal(state.pendingReasoning, '');
  const answer = state.items.find((item) => item.kind === 'msg' && item.role === 'assistant');
  assert.equal(answer.reasoning, '只有一个文件。');

  const projected = projectCollapsedTranscriptItems(state.items, { showThinking: true });
  const blocks = projected.filter((item) => item.kind === 'reasoning_block');
  assert.equal(blocks.length, 1);
  assert.deepEqual(blocks[0].segments, ['先看看目录。', '只有一个文件。']);
  assert.equal(blocks[0].live, false);
  // 区域紧跟在用户消息后面。
  assert.equal(projected[0].role, 'user');
  assert.equal(projected[1].kind, 'reasoning_block');

  // 开关关着时投影与加开关之前完全一样,不出现思考区域。
  assert.deepEqual(
    projectCollapsedTranscriptItems(state.items, {}).map((item) => item.kind),
    projected.filter((item) => item.kind !== 'reasoning_block').map((item) => item.kind),
  );
}

// 场景:重新打开一个已结束的会话,历史里 assistant 消息带 reasoning_content;
// 第一步同时调了两个工具、正文为空。
// 期望:思考只挂在那条消息的第一个条目上(两个工具伪行不能各带一份),两步各一段。
{
  seq = 0;
  const { state } = loadTranscriptHistory(createTranscriptState(), {
    messages: [
      { role: 'user', content: '看看两个目录', uuid: 'u1', id: 'u1' },
      {
        role: 'assistant', content: '', id: 'a-step1', reasoning_content: '两个目录都要看。',
        tool_calls: [
          { id: 'c1', type: 'function', function: { name: 'bash', arguments: '{"command":"ls a"}' } },
          { id: 'c2', type: 'function', function: { name: 'bash', arguments: '{"command":"ls b"}' } },
        ],
      },
      { role: 'tool', content: 'x', tool_call_id: 'c1', id: 'r1', metadata: toolMetadata },
      { role: 'tool', content: 'y', tool_call_id: 'c2', id: 'r2', metadata: toolMetadata },
      { role: 'assistant', content: 'a 里有 x,b 里有 y。', id: 'a-step2', reasoning_content: '\n汇总一下。\n' },
    ],
  });
  assert.equal(state.items.filter((item) => item.reasoning).length, 2);
  const blocks = reasoningBlocks(state.items);
  assert.equal(blocks.length, 1);
  assert.deepEqual(blocks[0].segments, ['两个目录都要看。', '汇总一下。']);
}

// 场景:回合进行到第二步时打开会话:REST 历史已有第一步(带思考),busy 会话从 seq 1 补拉,
// 回放里又出现第一步的思考片段和那次工具调用。
// 期望:第一步的思考只出现一次(回放到已落盘的工具时,暂存的副本被丢掉);第二步还没
// 落盘的思考来自回放,作为暂存内容画进同一个区域。
{
  seq = 0;
  const loaded = loadTranscriptHistory(createTranscriptState({ isLive: true }), {
    busy: true,
    messages: [
      { role: 'user', content: '列一下文件', uuid: 'u1', id: 'u1' },
      {
        role: 'assistant', content: '', id: 'a-step1', reasoning_content: '先看看目录。',
        tool_calls: [{ id: 'c1', type: 'function', function: { name: 'bash', arguments: '{"command":"ls"}' } }],
      },
      { role: 'tool', content: 'a.txt', tool_call_id: 'c1', id: 'r1', metadata: toolMetadata },
    ],
  }).state;
  const replay = [
    ev('busy_changed', { busy: true, turn_id: 't1' }, { replayed: true }),
    ev('message', { role: 'user', content: '列一下文件', id: 'u1' }, { replayed: true }),
    ev('model_step_start', { step_index: 1 }, { replayed: true }),
    ev('reasoning', { text: '先看看目录。' }, { replayed: true }),
    ev('tool_start', { tool: 'bash', tool_call_id: 'c1', args: { command: 'ls' } }, { replayed: true }),
    ev('tool_end', { tool: 'bash', tool_call_id: 'c1', success: true, output: 'a.txt' }, { replayed: true }),
    ev('model_step_start', { step_index: 2 }, { replayed: true }),
    ev('reasoning', { text: '只有一个文件。' }, { replayed: true }),
  ];
  const state = applyTranscriptReplayEvents(loaded, replay).state;
  assert.equal(state.pendingReasoning, '只有一个文件。');
  const blocks = reasoningBlocks(state.items, {
    deferTrailingToolSummary: true,
    ensureLiveActivity: true,
    pendingReasoning: state.pendingReasoning,
  });
  assert.equal(blocks.length, 1);
  assert.deepEqual(blocks[0].segments, ['先看看目录。', '只有一个文件。']);
}

// 场景:同一步并行调了两个工具,第一个已跑完落盘、第二个还在跑时打开会话。回放里这一步的
// 思考片段之后先是已落盘的 c1,再是还没落盘的 c2。
// 期望:回放到 c1 时暂存的思考副本就丢掉,不会挂到新建的 c2 工具行上再显示一份。
{
  seq = 0;
  const loaded = loadTranscriptHistory(createTranscriptState({ isLive: true }), {
    busy: true,
    messages: [
      { role: 'user', content: '看看两个目录', uuid: 'u1', id: 'u1' },
      {
        role: 'assistant', content: '', id: 'a-step1', reasoning_content: '两个目录都要看。',
        tool_calls: [
          { id: 'c1', type: 'function', function: { name: 'bash', arguments: '{"command":"ls a"}' } },
          { id: 'c2', type: 'function', function: { name: 'bash', arguments: '{"command":"ls b"}' } },
        ],
      },
      { role: 'tool', content: 'x', tool_call_id: 'c1', id: 'r1', metadata: toolMetadata },
    ],
  }).state;
  const state = applyTranscriptReplayEvents(loaded, [
    ev('busy_changed', { busy: true, turn_id: 't1' }, { replayed: true }),
    ev('model_step_start', { step_index: 1 }, { replayed: true }),
    ev('reasoning', { text: '两个目录都要看。' }, { replayed: true }),
    ev('tool_start', { tool: 'bash', tool_call_id: 'c1', args: { command: 'ls a' } }, { replayed: true }),
    ev('tool_end', { tool: 'bash', tool_call_id: 'c1', success: true, output: 'x' }, { replayed: true }),
    ev('tool_start', { tool: 'bash', tool_call_id: 'c2', args: { command: 'ls b' } }, { replayed: true }),
  ]).state;
  const blocks = reasoningBlocks(state.items, { deferTrailingToolSummary: true, ensureLiveActivity: true });
  assert.equal(blocks.length, 1);
  assert.deepEqual(blocks[0].segments, ['两个目录都要看。']);
}

// 场景:工具还在跑时 WS 带旧游标重连(逐帧处理,不走整批补拉)。真实 daemon 的顺序是
// 思考片段 → 工具调用伪行(message, role tool_call)→ tool_start;历史里已有这一步的
// assistant 消息(思考挂在 tool_call 伪行上),但工具结果还没落盘。
// 期望:伪行命中历史时暂存的思考副本就丢掉,随后新建的运行中工具行不再挂一份。
// 回归防护:只在「命中已落盘的工具结果」时清暂存的写法,这里会把同一段思考显示两次。
{
  seq = 0;
  const loaded = loadTranscriptHistory(createTranscriptState({ isLive: true }), {
    busy: true,
    messages: [
      { role: 'user', content: '跑个慢命令', uuid: 'u1', id: 'u1' },
      {
        role: 'assistant', content: '', id: 'a-step1', reasoning_content: '用循环等它结束。',
        tool_calls: [{ id: 'c9', type: 'function', function: { name: 'bash', arguments: '{"command":"wait"}' } }],
      },
    ],
  }).state;
  const state = reduceAll(loaded, [
    ev('busy_changed', { busy: true, turn_id: 't1' }, { replayed: true }),
    ev('model_step_start', { step_index: 1 }, { replayed: true }),
    ev('reasoning', { text: '用循环等它结束。' }, { replayed: true }),
    ev('message', { role: 'tool_call', content: '[Tool: bash] wait', metadata: { tool_call_id: 'c9' } }, { replayed: true }),
    ev('tool_start', { tool: 'bash', tool_call_id: 'c9', args: { command: 'wait' } }, { replayed: true }),
  ]);
  assert.equal(state.pendingReasoning, '');
  const blocks = reasoningBlocks(state.items, { deferTrailingToolSummary: true, ensureLiveActivity: true });
  assert.equal(blocks.length, 1);
  assert.deepEqual(blocks[0].segments, ['用循环等它结束。']);
}

// 场景:WS 带旧游标重连,已在 REST 历史里的回答被回放的 token 重新流成草稿,再由回放的
// message 定稿(草稿按原有规则丢弃)。
// 期望:草稿上挂的思考跟着草稿一起丢,历史那份保留,区域里这段思考只有一份,回答也只有一条。
{
  seq = 0;
  const loaded = loadTranscriptHistory(createTranscriptState({ isLive: true }), {
    messages: [
      { role: 'user', content: '1+1', uuid: 'u1', id: 'u1' },
      { role: 'assistant', content: '2', id: 'a1', reasoning_content: '简单加法。' },
    ],
  }).state;
  const state = reduceAll(loaded, [
    ev('model_step_start', { step_index: 1 }, { replayed: true }),
    ev('reasoning', { text: '简单加法。' }, { replayed: true }),
    ev('token', { text: '2' }, { replayed: true }),
    ev('message', { role: 'assistant', content: '2', id: 'a1' }, { replayed: true }),
  ]);
  assert.equal(state.items.filter((item) => item.kind === 'msg' && item.role === 'assistant').length, 1);
  const blocks = reasoningBlocks(state.items);
  assert.equal(blocks.length, 1);
  assert.deepEqual(blocks[0].segments, ['简单加法。']);
}

// 场景:模型不返回思考(或思考为空白)。
// 期望:打开开关也不画思考区域。
{
  seq = 0;
  const { state } = loadTranscriptHistory(createTranscriptState(), {
    messages: [
      { role: 'user', content: 'hi', uuid: 'u1', id: 'u1' },
      { role: 'assistant', content: 'hello', id: 'a1', reasoning_content: '   ' },
    ],
  });
  assert.equal(reasoningBlocks(state.items).length, 0);
}

console.log('sessionTranscriptReasoning tests passed');
