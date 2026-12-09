import assert from 'node:assert/strict';
import {
  QUEUED_INPUT_STATE,
  QUEUE_PAUSE_REASON,
  STEER_LANE,
  acceptedQueuedInputEvent,
  beginQueuedGuidance,
  buildQueuedMessageItems,
  cancelQueuedInput,
  cancelQueuedSteerSendNow,
  cancelSteersPromotedBy,
  completeQueuedInputForMessage,
  completeQueuedInputsForTranscript,
  createChatInputQueueState,
  enqueueQueuedInput,
  finishQueuedGuidance,
  isQueuedInputPaused,
  markQueuedGuidanceAccepted,
  markQueuedInputFailed,
  markQueuedInputSending,
  markQueuedSteerSendingNow,
  markSessionSteersPromoted,
  nextQueuedInput,
  pauseQueuedInput,
  queuedInputPause,
  queuedInputRequestPayload,
  queuedInputsForSession,
  releaseUndeliveredSteers,
  resumeQueuedInput,
  retryQueuedInput,
  shouldDrainQueuedInput,
  shouldPauseQueuedInputAfterAbort,
  steeredMessageItems,
  updateQueuedInputContent,
} from './chatInputQueue.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('enqueue 创建稳定本地消息并按 session 隔离', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'first', now: 100 });
  state = enqueueQueuedInput(state, { sessionId: 's2', text: 'second', now: 101 });

  const s1 = queuedInputsForSession(state, 's1');
  const s2 = queuedInputsForSession(state, 's2');
  assert.equal(s1.length, 1);
  assert.equal(s2.length, 1);
  assert.equal(s1[0].kind, 'msg');
  assert.equal(s1[0].role, 'user');
  assert.equal(s1[0].content, 'first');
  assert.equal(s1[0].queued.state, QUEUED_INPUT_STATE.QUEUED);
  // id 中间那段是本次页面加载独有的标识(见下一条测试),前后仍是会话与序号。
  assert.match(s1[0].queued.id, /^queued-s1-[a-z0-9]{6,}-1$/);
  assert.match(s2[0].queued.id, /^queued-s2-[a-z0-9]{6,}-2$/);
});

// 场景:排队消息的 id 就是发给服务端的 client_message_id,会落进会话记录;页面重载后
// 序号从 1 重数。
// 期望:id 里带一段本次加载独有的标识,同一次加载内保持不变;旧格式的 id(上一次加载
// 留在记录里的 queued-<会话>-<序号>)不会和新排队的消息相等。
// 回归:没有这一段时,重载后新排的第一条消息与记录里旧的 queued-s1-1 同名,按 id 认
// 「已送达」的逻辑会把新消息直接当成已发出而吞掉。
run('排队消息的 id 带本次加载的标识,不会和记录里旧消息的 id 相撞', () => {
  let state = enqueueQueuedInput(createChatInputQueueState(), { sessionId: 's1', text: 'a', now: 1 });
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'b', now: 2 });
  const [first, second] = state.items.map((item) => item.queued.id);
  const token = first.slice('queued-s1-'.length, first.lastIndexOf('-'));
  assert.ok(token.length >= 6);
  assert.equal(second, `queued-s1-${token}-2`);
  assert.notEqual(first, 'queued-s1-1');

  // 记录里有一条旧格式 id 的消息:新排队的这条不受影响。
  const untouched = completeQueuedInputForMessage(state, {
    sessionId: 's1', content: 'old message', clientMessageId: 'queued-s1-1', ts: 5,
  });
  assert.equal(untouched, state);
});

run('nextQueuedInput 保持 FIFO 且发送中时不取下一条', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'one', now: 100 });
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'two', now: 101 });
  const first = nextQueuedInput(state, 's1');
  assert.equal(first.content, 'one');

  state = markQueuedInputSending(state, first.queued.id, { now: 200 });
  assert.equal(nextQueuedInput(state, 's1'), null);
});

run('插话中项目同步暂停 FIFO，HTTP 接受后等待消息事件，失败恢复原状态', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'side question', now: 100 });
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'later question', now: 101 });
  const id = nextQueuedInput(state, 's1').queued.id;

  state = beginQueuedGuidance(state, id, { turnId: 'turn-1', now: 150 });
  assert.equal(queuedInputsForSession(state, 's1')[0].queued.state, QUEUED_INPUT_STATE.GUIDING);
  assert.equal(queuedInputsForSession(state, 's1')[0].queued.steerTurnId, 'turn-1');
  assert.equal(nextQueuedInput(state, 's1'), null);

  state = finishQueuedGuidance(state, id, { succeeded: false });
  assert.equal(queuedInputsForSession(state, 's1')[0].queued.state, QUEUED_INPUT_STATE.QUEUED);
  assert.equal(nextQueuedInput(state, 's1').queued.id, id);

  state = beginQueuedGuidance(state, id, { turnId: 'turn-1', now: 200 });
  const duplicateBegin = beginQueuedGuidance(state, id, { turnId: 'turn-1', now: 201 });
  assert.equal(duplicateBegin, state);
  state = markQueuedGuidanceAccepted(state, id, { turnId: 'turn-1', now: 220 });
  assert.equal(queuedInputsForSession(state, 's1').length, 2);
  assert.equal(queuedInputsForSession(state, 's1')[0].queued.acceptedAt, 220);
  assert.equal(nextQueuedInput(state, 's1'), null);
  state = completeQueuedInputForMessage(state, {
    sessionId: 's1',
    content: 'expanded guidance',
    clientMessageId: id,
    ts: 240,
  });
  assert.equal(queuedInputsForSession(state, 's1').length, 1);
  assert.equal(nextQueuedInput(state, 's1').content, 'later question');
});

run('引导只能按 client id 完成，不按相同文本误配', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'same', now: 100 });
  const id = nextQueuedInput(state, 's1').queued.id;
  state = beginQueuedGuidance(state, id, { turnId: 'turn-1' });
  const unchanged = completeQueuedInputForMessage(state, {
    sessionId: 's1',
    content: 'same',
    ts: 200,
  });
  assert.equal(
    queuedInputsForSession(unchanged, 's1')[0].queued.state,
    QUEUED_INPUT_STATE.GUIDING,
  );
});

run('附件 payload 可以在空文本时排队并保留发送体', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, {
    sessionId: 's1',
    payload: { text: '', attachments: [{ id: 'att_1' }], contexts: [] },
    now: 100,
  });
  const first = nextQueuedInput(state, 's1');
  assert.equal(first.content, '');
  assert.deepEqual(first.queued.payload.attachments, [{ id: 'att_1' }]);
});

run('排队提交复用稳定 id 作为请求关联键和接受后投影', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, {
    sessionId: 's1',
    payload: { text: '', attachments: [{ id: 'att_1' }], contexts: [] },
    now: 100,
  });
  const first = nextQueuedInput(state, 's1');

  assert.deepEqual(queuedInputRequestPayload(first), {
    text: '',
    attachments: [{ id: 'att_1' }],
    contexts: [],
    client_message_id: first.queued.id,
  });
  assert.deepEqual(acceptedQueuedInputEvent(first, { now: 250 }), {
    type: 'queued_input_accepted',
    payload: {
      client_message_id: first.queued.id,
      content: '附件消息',
    },
    timestamp_ms: 250,
  });
});

run('蜂群模式在排队、重试和请求重建时保持，普通消息不产生该字段', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, {
    sessionId: 's1',
    payload: {
      text: '并行检查实现和测试',
      attachments: [],
      contexts: [],
      swarm_mode: true,
    },
    now: 100,
  });
  const swarm = nextQueuedInput(state, 's1');
  assert.equal(swarm.queued.payload.swarm_mode, true);
  assert.equal(queuedInputRequestPayload(swarm).swarm_mode, true);

  state = markQueuedInputSending(state, swarm.queued.id, { now: 150 });
  state = markQueuedInputFailed(state, swarm.queued.id, 'network');
  state = retryQueuedInput(state, swarm.queued.id);
  const retried = nextQueuedInput(state, 's1');
  assert.equal(retried.queued.payload.swarm_mode, true);
  assert.equal(queuedInputRequestPayload(retried).swarm_mode, true);

  state = enqueueQueuedInput(state, {
    sessionId: 's2',
    payload: { text: '普通消息', attachments: [], contexts: [] },
    now: 200,
  });
  const ordinary = nextQueuedInput(state, 's2');
  assert.equal(Object.hasOwn(ordinary.queued.payload, 'swarm_mode'), false);
  assert.equal(Object.hasOwn(queuedInputRequestPayload(ordinary), 'swarm_mode'), false);
});

// 场景:蜂群模式升级为会话级的 off | star | mesh(add-mesh-swarm-mode),排队消息携带
// 要写给服务端的模式;关闭也是一次显式切换。
// 期望:三个字符串原样保留到请求里;无法识别的值丢弃,不把垃圾值发给服务端。
run('排队消息保留字符串形式的蜂群模式,未知值丢弃', () => {
  let state = createChatInputQueueState();
  for (const [index, mode] of ['mesh', 'off', 'grid'].entries()) {
    state = enqueueQueuedInput(state, {
      sessionId: `m${index}`,
      payload: { text: `模式 ${mode}`, attachments: [], contexts: [], swarm_mode: mode },
      now: 100 + index,
    });
  }
  assert.equal(queuedInputRequestPayload(nextQueuedInput(state, 'm0')).swarm_mode, 'mesh');
  assert.equal(queuedInputRequestPayload(nextQueuedInput(state, 'm1')).swarm_mode, 'off');
  assert.equal(Object.hasOwn(queuedInputRequestPayload(nextQueuedInput(state, 'm2')), 'swarm_mode'), false);
});

run('cancelled 项不会出现在可见队列也不会被发送', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'one' });
  const first = nextQueuedInput(state, 's1');
  state = cancelQueuedInput(state, first.queued.id);

  assert.equal(queuedInputsForSession(state, 's1').length, 0);
  assert.equal(nextQueuedInput(state, 's1'), null);
});

run('编辑排队项会更新可见文本和发送 payload，发送中不可改', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'plain', now: 90 });
  const textOnlyId = nextQueuedInput(state, 's1').queued.id;
  const emptyTextOnly = updateQueuedInputContent(state, textOnlyId, '   ', { now: 95 });
  assert.equal(emptyTextOnly, state);

  state = enqueueQueuedInput(state, {
    sessionId: 's1',
    payload: {
      text: 'old',
      attachments: [{ id: 'att_1' }],
      contexts: [],
      swarm_mode: true,
    },
    now: 100,
  });
  const id = queuedInputsForSession(state, 's1')[1].queued.id;

  state = updateQueuedInputContent(state, id, 'revised question', { now: 150 });
  const edited = queuedInputsForSession(state, 's1')[1];
  assert.equal(edited.content, 'revised question');
  assert.equal(edited.queued.payload.text, 'revised question');
  assert.deepEqual(edited.queued.payload.attachments, [{ id: 'att_1' }]);
  assert.equal(edited.queued.payload.swarm_mode, true);
  assert.equal(queuedInputRequestPayload(edited).text, 'revised question');

  state = updateQueuedInputContent(state, id, '   ', { now: 160 });
  assert.equal(queuedInputsForSession(state, 's1')[1].content, '   ');

  state = markQueuedInputSending(state, id, { now: 200 });
  const sendingUnchanged = updateQueuedInputContent(state, id, 'too late', { now: 210 });
  assert.equal(sendingUnchanged, state);
});

run('failed 项保留可见状态并可重试', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'one' });
  const first = nextQueuedInput(state, 's1');
  state = markQueuedInputSending(state, first.queued.id, { now: 200 });
  state = markQueuedInputFailed(state, first.queued.id, 'network');

  let visible = buildQueuedMessageItems(state, 's1');
  assert.equal(visible.length, 1);
  assert.equal(visible[0].queued.state, QUEUED_INPUT_STATE.FAILED);
  assert.equal(visible[0].queued.error, 'network');
  assert.equal(nextQueuedInput(state, 's1'), null);

  state = retryQueuedInput(state, first.queued.id);
  assert.equal(nextQueuedInput(state, 's1').content, 'one');
});

run('backend user message 到达后完成对应 sending 占位', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'same text', now: 100 });
  const first = nextQueuedInput(state, 's1');
  state = markQueuedInputSending(state, first.queued.id, { now: 200 });
  state = completeQueuedInputForMessage(state, { sessionId: 's1', content: 'same text', ts: 250 });

  assert.equal(queuedInputsForSession(state, 's1').length, 0);
  assert.equal(queuedInputsForSession(state, 's1', { includeDone: true })[0].queued.state, QUEUED_INPUT_STATE.COMPLETED);
});

run('backend user message 优先按 client id 完成而不是误配相同文本', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'same text', now: 100 });
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'same text', now: 101 });
  const [first, second] = queuedInputsForSession(state, 's1', { includeDone: true });
  state = markQueuedInputSending(state, first.queued.id, { now: 200 });

  const unchanged = completeQueuedInputForMessage(state, {
    sessionId: 's1',
    content: 'same text',
    ts: 250,
    clientMessageId: second.queued.id,
  });
  assert.equal(
    queuedInputsForSession(unchanged, 's1', { includeDone: true })[0].queued.state,
    QUEUED_INPUT_STATE.SENDING,
  );

  state = completeQueuedInputForMessage(state, {
    sessionId: 's1',
    content: 'expanded text can differ',
    ts: 250,
    clientMessageId: first.queued.id,
  });
  assert.equal(
    queuedInputsForSession(state, 's1', { includeDone: true })[0].queued.state,
    QUEUED_INPUT_STATE.COMPLETED,
  );
});

run('shouldDrainQueuedInput: 切会话 loading 期间禁止 drain', () => {
  assert.equal(shouldDrainQueuedInput({
    sessionId: 's1',
    busy: false,
    loadState: 'loading',
  }), false);
  assert.equal(shouldDrainQueuedInput({
    sessionId: 's1',
    busy: false,
    loadState: 'idle',
  }), false);
  assert.equal(shouldDrainQueuedInput({
    sessionId: 's1',
    busy: false,
    loadState: 'error',
  }), false);
});

run('shouldDrainQueuedInput: loaded 且非 busy 才允许 drain', () => {
  assert.equal(shouldDrainQueuedInput({
    sessionId: 's1',
    busy: false,
    loadState: 'loaded',
  }), true);
  assert.equal(shouldDrainQueuedInput({
    sessionId: 's1',
    busy: true,
    loadState: 'loaded',
  }), false);
  assert.equal(shouldDrainQueuedInput({
    sessionId: '',
    busy: false,
    loadState: 'loaded',
  }), false);
});

// ---- 队列暂停(用户中断回合) ------------------------------------------------
// 回归背景:用户排了一堆消息后点停止,busy 一翻 false 自动 drain 就把下一条排队
// 消息发了出去 —— 用户刚说「停」,界面却替他继续。修复后中断收尾 → 队列暂停,
// 只有用户明确操作(继续 / 再次发送 / 重试)才恢复。

// 触发场景:会话 s1 排了两条消息,回合被中断。
// 期望行为:pauseQueuedInput 记下 {reason, pausedAt};isQueuedInputPaused 为 true;
// shouldDrainQueuedInput 带 paused 时返回 false;resume 后恢复 drain 并保留全部卡片。
run('pauseQueuedInput / resumeQueuedInput:暂停期间禁止 drain,恢复后卡片仍在', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: '第一条', now: 100 });
  state = enqueueQueuedInput(state, { sessionId: 's1', text: '第二条', now: 101 });
  assert.equal(isQueuedInputPaused(state, 's1'), false);

  state = pauseQueuedInput(state, 's1', { now: 200 });
  assert.equal(isQueuedInputPaused(state, 's1'), true);
  assert.deepEqual(queuedInputPause(state, 's1'), {
    reason: QUEUE_PAUSE_REASON.INTERRUPTED,
    pausedAt: 200,
  });
  assert.equal(shouldDrainQueuedInput({
    sessionId: 's1', busy: false, loadState: 'loaded', paused: isQueuedInputPaused(state, 's1'),
  }), false, '暂停期间即使 idle + loaded 也不能自动出队');
  // 暂停不动卡片本身:两条仍是 QUEUED,nextQueuedInput 仍能取到第一条(由调用方决定不取)
  assert.deepEqual(queuedInputsForSession(state, 's1').map((item) => item.content), ['第一条', '第二条']);
  assert.equal(nextQueuedInput(state, 's1')?.content, '第一条');

  const resumed = resumeQueuedInput(state, 's1');
  assert.equal(isQueuedInputPaused(resumed, 's1'), false);
  assert.equal(queuedInputPause(resumed, 's1'), null);
  assert.equal(shouldDrainQueuedInput({
    sessionId: 's1', busy: false, loadState: 'loaded', paused: isQueuedInputPaused(resumed, 's1'),
  }), true);
  assert.deepEqual(queuedInputsForSession(resumed, 's1').map((item) => item.content), ['第一条', '第二条']);
});

// 触发场景:没有待发送消息的会话调用 pause;已暂停的会话再次 pause;
// 别的会话(s2)有排队消息但没被暂停。
// 期望行为:无卡片 → 返回原对象(store 不会触发多余渲染);重复 pause 保留首次的
// pausedAt;暂停按会话隔离,s2 不受影响。
run('pauseQueuedInput:无排队消息时是 no-op,重复暂停保留首次时间,按会话隔离', () => {
  const empty = createChatInputQueueState();
  assert.equal(pauseQueuedInput(empty, 's1'), empty, '没有卡片就没有可暂停的东西');
  assert.equal(resumeQueuedInput(empty, 's1'), empty, '本来就没暂停,resume 也是 no-op');

  let state = enqueueQueuedInput(empty, { sessionId: 's1', text: 'a', now: 1 });
  state = enqueueQueuedInput(state, { sessionId: 's2', text: 'b', now: 2 });
  const paused = pauseQueuedInput(state, 's1', { now: 10 });
  const pausedAgain = pauseQueuedInput(paused, 's1', { now: 20 });
  assert.equal(pausedAgain, paused, '重复暂停返回原对象');
  assert.equal(queuedInputPause(pausedAgain, 's1').pausedAt, 10);
  assert.equal(isQueuedInputPaused(pausedAgain, 's2'), false, '暂停只作用于中断的那个会话');
  assert.equal(shouldDrainQueuedInput({ sessionId: 's2', busy: false, loadState: 'loaded', paused: false }), true);
});

// 触发场景:队列暂停期间用户把卡片逐条删除。
// 期望行为:删到最后一条时暂停标记一并清除 —— 否则横幅因为没有卡片而消失,
// 一个看不见的暂停态却还在,之后(别的客户端启动回合、用户再排新消息)会被它卡住。
run('cancelQueuedInput:删掉最后一条待发送消息时顺带解除暂停', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'a', now: 1 });
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'b', now: 2 });
  state = pauseQueuedInput(state, 's1', { now: 3 });
  const [first, second] = queuedInputsForSession(state, 's1');

  state = cancelQueuedInput(state, first.queued.id);
  assert.equal(isQueuedInputPaused(state, 's1'), true, '还剩一条,暂停继续生效');
  state = cancelQueuedInput(state, second.queued.id);
  assert.equal(queuedInputsForSession(state, 's1').length, 0);
  assert.equal(isQueuedInputPaused(state, 's1'), false, '最后一条删掉后暂停标记清除');
});

// 触发场景:ChatView 的 drain effect 在 busy→false 那一帧拿到 transcript 的
// lastTurnOutcome 与队列状态,判断这次收尾要不要转入暂停。
// 期望行为:只有「中断收尾 + 有待发送消息 + 尚未暂停」三者同时成立才返回 true;
// 正常完成(completed)/ 出错(error)/ 没有卡片 / 已经暂停都返回 false。
// 回归:修复前根本没有这条判断,中断收尾与正常收尾一样直接 drain。
run('shouldPauseQueuedInputAfterAbort:只有中断收尾且有待发送消息才暂停', () => {
  let state = createChatInputQueueState();
  assert.equal(shouldPauseQueuedInputAfterAbort({ state, sessionId: 's1', lastTurnOutcome: 'aborted' }), false, '没有卡片');

  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'a', now: 1 });
  assert.equal(shouldPauseQueuedInputAfterAbort({ state, sessionId: 's1', lastTurnOutcome: 'aborted' }), true);
  assert.equal(shouldPauseQueuedInputAfterAbort({ state, sessionId: 's1', lastTurnOutcome: 'completed' }), false, '正常完成照常 drain');
  assert.equal(shouldPauseQueuedInputAfterAbort({ state, sessionId: 's1', lastTurnOutcome: 'error' }), false, '出错收尾沿用旧行为');
  assert.equal(shouldPauseQueuedInputAfterAbort({ state, sessionId: 's1', lastTurnOutcome: '' }), false);
  assert.equal(shouldPauseQueuedInputAfterAbort({ state, sessionId: '', lastTurnOutcome: 'aborted' }), false, '无会话');
  assert.equal(shouldPauseQueuedInputAfterAbort({ state, sessionId: 's2', lastTurnOutcome: 'aborted' }), false, '别的会话没有卡片');

  const paused = pauseQueuedInput(state, 's1');
  assert.equal(shouldPauseQueuedInputAfterAbort({ state: paused, sessionId: 's1', lastTurnOutcome: 'aborted' }), false, '已暂停不重复暂停');
});

// 触发场景:FAILED 卡片在暂停期间被点「重试」(ChatView 会顺带 resume);
// 这里只验证纯函数层:retry 不改暂停标记,由调用方决定是否 resume。
run('retryQueuedInput 不隐式改动暂停标记', () => {
  let state = createChatInputQueueState();
  state = enqueueQueuedInput(state, { sessionId: 's1', text: 'a', now: 1 });
  const id = queuedInputsForSession(state, 's1')[0].queued.id;
  state = markQueuedInputFailed(state, id, 'boom');
  state = pauseQueuedInput(state, 's1');
  const retried = retryQueuedInput(state, id);
  assert.equal(retried.items[0].queued.state, QUEUED_INPUT_STATE.QUEUED);
  assert.equal(isQueuedInputPaused(retried, 's1'), true);
});

// 场景:回复中按 Enter,消息作为软插话插进当前回合(插话通道),模型读到前画在对话末尾。
// 期望:插话条目不出现在输入框上方的排队卡片里,而在 steeredMessageItems 里;按 client id
// 收到正式消息后完成;服务端拒绝插话(回合不可插话等)时退回普通排队、回到卡片里。
run('回复中 Enter 的插话画在对话末尾,收到正式消息后完成,被拒时退回排队', () => {
  let state = enqueueQueuedInput(createChatInputQueueState(), { sessionId: 's1', text: 'use plan B', now: 100 });
  const id = state.items[0].queued.id;
  state = beginQueuedGuidance(state, id, { turnId: 'turn-1', lane: STEER_LANE, now: 110 });
  assert.equal(state.items[0].queued.steerMode, 'next');
  assert.deepEqual(buildQueuedMessageItems(state, 's1'), []);
  assert.deepEqual(steeredMessageItems(state, 's1').map((item) => item.queued.id), [id]);

  const rejected = finishQueuedGuidance(state, id, { succeeded: false });
  assert.equal(rejected.items[0].queued.state, QUEUED_INPUT_STATE.QUEUED);
  assert.equal(rejected.items[0].queued.lane, undefined);
  assert.deepEqual(buildQueuedMessageItems(rejected, 's1').map((item) => item.queued.id), [id]);
  assert.deepEqual(steeredMessageItems(rejected, 's1'), []);

  state = markQueuedGuidanceAccepted(state, id, { turnId: 'turn-1', now: 120 });
  state = completeQueuedInputForMessage(state, { sessionId: 's1', content: 'use plan B', clientMessageId: id, ts: 130 });
  assert.deepEqual(steeredMessageItems(state, 's1'), []);
  assert.equal(queuedInputsForSession(state, 's1').length, 0);
});

// 测试用:在 s1 上排几条消息并全部作为软插话插进 turnId 这个回合;accepted 里的序号
// 表示服务端已经回执接受的那几条。
function steeredState(texts, { turnId = 'turn-1', accepted = texts.map((_, index) => index) } = {}) {
  let state = createChatInputQueueState();
  for (const text of texts) state = enqueueQueuedInput(state, { sessionId: 's1', text, now: 100 });
  const ids = state.items.map((item) => item.queued.id);
  for (const id of ids) state = beginQueuedGuidance(state, id, { turnId, lane: STEER_LANE, now: 110 });
  for (const index of accepted) state = markQueuedGuidanceAccepted(state, ids[index], { turnId, now: 120 });
  return { state, ids };
}

function queuedById(state) {
  return Object.fromEntries(state.items.map((item) => [item.queued.id, item.queued]));
}

// 场景:插话已被服务端接受,但用户随后停止了回合(服务端中断收尾时丢弃没读到的插话)。
// 期望:回合结束时没读到的软插话转回排队(不丢消息,随队列暂停等用户决定);对话里已经
// 出现的那条直接算完成,不会再发一次;请求还没被接受的条目留给请求结果处理。
// 回归:没有这一步时被丢弃的插话一直停在 GUIDING,后面的排队消息也永远发不出去。
run('回合结束时没被读到的插话转回排队,已送达的算完成,请求在途的不动', () => {
  const { state, ids: [dropped, delivered, inFlight] } = steeredState(
    ['dropped', 'delivered', 'in flight'], { accepted: [0, 1] });

  const released = releaseUndeliveredSteers(state, 's1', new Set([delivered]));
  const byId = queuedById(released);
  assert.equal(byId[dropped].state, QUEUED_INPUT_STATE.QUEUED);
  assert.equal(byId[dropped].lane, undefined);
  assert.equal(byId[delivered].state, QUEUED_INPUT_STATE.COMPLETED);
  assert.equal(byId[inFlight].state, QUEUED_INPUT_STATE.GUIDING);
  // 亲眼看到回合结束:是否暂停由中断判断决定,这里不擅自暂停。
  assert.equal(isQueuedInputPaused(released, 's1'), false);
  assert.equal(releaseUndeliveredSteers(released, 's2', new Set()), released);
});

// 场景:两条插话 A、B 都已被服务端接受、模型还没读到,用户点 B 气泡上的「立即发送」。
// 服务端把 A、B 一并提成后续回合并打断当前回合,随后先后提交 A、B。
// 期望:A、B 都标成 now(B 的按钮变成等待态,A 也一样);被打断的回合结束时两条都不转回
// 排队;各自的正式消息到达后完成,排队卡片始终为空。
// 回归(用户反馈的现象):只标被点的 B 时,A 在回合结束时被转回排队,中断收尾又让队列
// 暂停;随后服务端照常提交 A,对话里出现 A、队列里还留着一张 A,点「继续」会再发一遍。
run('「立即发送」连带提走同一回合的其它插话,回合结束时它们不转回排队', () => {
  const { state: accepted, ids: [a, b] } = steeredState(['A', 'B']);

  let state = markQueuedSteerSendingNow(accepted, b, { now: 130 });
  assert.equal(queuedById(state)[a].steerMode, 'now');
  assert.equal(queuedById(state)[b].steerMode, 'now');
  assert.equal(markQueuedSteerSendingNow(state, b), state);

  state = releaseUndeliveredSteers(state, 's1', new Set());
  assert.deepEqual(buildQueuedMessageItems(state, 's1'), []);
  assert.deepEqual(steeredMessageItems(state, 's1').map((item) => item.queued.id), [a, b]);

  state = completeQueuedInputForMessage(state, { sessionId: 's1', content: 'A', clientMessageId: a, ts: 200 });
  state = completeQueuedInputForMessage(state, { sessionId: 's1', content: 'B', clientMessageId: b, ts: 210 });
  assert.equal(queuedInputsForSession(state, 's1').length, 0);

  // 「立即发送」请求失败(被点的那条其实已经被读到):这次标记的整批回到普通插话,
  // 之后仍可在回合结束时转回排队。
  const undone = cancelQueuedSteerSendNow(markQueuedSteerSendingNow(accepted, b), b);
  assert.equal(queuedById(undone)[a].steerMode, 'next');
  assert.equal(queuedById(undone)[b].steerMode, 'next');
  assert.equal(queuedById(undone)[a].promotedBy, undefined);
  assert.equal(cancelQueuedSteerSendNow(undone, b), undone);
  assert.equal(queuedById(releaseUndeliveredSteers(undone, 's1', new Set()))[a].state, QUEUED_INPUT_STATE.QUEUED);
});

// 场景:对话末尾有插话气泡时,用户改用排队卡片的「插入当前回合」或 /turn 命令打断回合
// (/turn/interrupt)。服务端同样把还没读到的软插话一并提成后续回合。
// 期望:发打断请求前按会话 + 回合把插话气泡标成 now,连请求还在途的那条也标(它若在
// 打断之前被服务端收下,同样会被提走);别的回合、别的会话的条目不动;打断请求失败时
// 按请求标识整批还原;在途的那条被拒时照常退回排队,不带着标记。
run('打断当前回合前把同一回合的插话气泡标成已提走,失败时整批还原', () => {
  const { state: base, ids: [accepted, inFlight] } = steeredState(['accepted', 'in flight'], { accepted: [0] });
  let state = enqueueQueuedInput(base, { sessionId: 's2', text: 'other session', now: 100 });
  const other = state.items[state.items.length - 1].queued.id;
  state = beginQueuedGuidance(state, other, { turnId: 'turn-1', lane: STEER_LANE, now: 110 });

  const promoted = markSessionSteersPromoted(state, 's1', { turnId: 'turn-1', by: 'card-9', now: 130 });
  assert.equal(queuedById(promoted)[accepted].steerMode, 'now');
  assert.equal(queuedById(promoted)[inFlight].steerMode, 'now');
  assert.equal(queuedById(promoted)[other].steerMode, 'next');
  assert.equal(markSessionSteersPromoted(promoted, 's1', { turnId: 'turn-1', by: 'card-9' }), promoted);
  assert.equal(markSessionSteersPromoted(state, 's1', { turnId: 'turn-2', by: 'card-9' }), state);

  const rejected = finishQueuedGuidance(promoted, inFlight, { succeeded: false });
  assert.equal(queuedById(rejected)[inFlight].state, QUEUED_INPUT_STATE.QUEUED);
  assert.equal(queuedById(rejected)[inFlight].promotedBy, undefined);
  assert.equal(queuedById(rejected)[inFlight].steerMode, undefined);

  const reverted = cancelSteersPromotedBy(promoted, 'card-9');
  assert.equal(queuedById(reverted)[accepted].steerMode, 'next');
  assert.equal(queuedById(reverted)[inFlight].steerMode, 'next');
  assert.equal(cancelSteersPromotedBy(promoted, 'someone-else'), promoted);
  assert.equal(cancelSteersPromotedBy(promoted, ''), promoted);
});

// 场景:在会话 A 里插话后切到别的会话,再切回来。切换时 A 的记录先被清空重新加载;
// 加载完成后 A 可能还在跑同一个回合,也可能已经换了回合 / 空闲。
// 期望:插话所属的回合还在跑(或回合号未知)时气泡原样保留,它仍在服务端等着被读;
// 回合已经不在了才转回排队;刚切回来这种没亲眼看到回合结束的情况下,转回排队的同时
// 暂停队列(原因 steer_unconfirmed),不自动重发;对话里找得到的那条任何时候都算完成。
// 回归(用户反馈的现象):旧实现在切会话清空记录的那一帧(busy 落回 false、消息为空)
// 就把气泡转回排队;切回来后记录里这条消息已经上屏,队列里还留着同一条,回合结束再发一遍。
run('插话所属的回合还在跑时不转回排队,切回会话发现回合已结束则转回并暂停', () => {
  const { state, ids: [pending, delivered] } = steeredState(['pending', 'delivered']);

  const sameTurn = releaseUndeliveredSteers(state, 's1', new Set(), { busy: true, activeTurnId: 'turn-1' });
  assert.equal(sameTurn, state);
  const unknownTurn = releaseUndeliveredSteers(state, 's1', new Set(), { busy: true, activeTurnId: '' });
  assert.equal(unknownTurn, state);

  // 回合还在跑,但其中一条已经在对话里:只完成那一条。
  const partly = releaseUndeliveredSteers(state, 's1', new Set([delivered]), {
    busy: true, activeTurnId: 'turn-1', unconfirmed: true,
  });
  assert.equal(queuedById(partly)[delivered].state, QUEUED_INPUT_STATE.COMPLETED);
  assert.equal(queuedById(partly)[pending].state, QUEUED_INPUT_STATE.GUIDING);
  assert.equal(isQueuedInputPaused(partly, 's1'), false);

  // 切回来时已经是另一个回合 / 已空闲:转回排队并暂停。
  for (const runtime of [{ busy: true, activeTurnId: 'turn-2' }, { busy: false, activeTurnId: '' }]) {
    const settled = releaseUndeliveredSteers(state, 's1', new Set([delivered]), { ...runtime, unconfirmed: true, now: 500 });
    assert.equal(queuedById(settled)[pending].state, QUEUED_INPUT_STATE.QUEUED);
    assert.equal(queuedById(settled)[delivered].state, QUEUED_INPUT_STATE.COMPLETED);
    assert.deepEqual(queuedInputPause(settled, 's1'), {
      reason: QUEUE_PAUSE_REASON.STEER_UNCONFIRMED, pausedAt: 500,
    });
    assert.equal(shouldDrainQueuedInput({
      sessionId: 's1', busy: false, loadState: 'loaded', paused: isQueuedInputPaused(settled, 's1'),
    }), false);
  }

  // 全部都已送达时没有东西转回排队,不暂停。
  const allDelivered = releaseUndeliveredSteers(state, 's1', new Set([pending, delivered]), { unconfirmed: true });
  assert.equal(isQueuedInputPaused(allDelivered, 's1'), false);
  assert.equal(queuedInputsForSession(allDelivered, 's1').length, 0);
});

// 场景:一条消息停在排队 / 失败状态,对话里却已经出现带同一个 client_message_id 的正式
// 消息。几种来路:插话请求在本端超时或断网而服务端其实收下了;别的客户端打断回合,把
// 这条插话连带提成了后续回合;重试前服务端已经处理了上一次请求。
// 期望:按 id 认定已送达,排队卡片消失,不会再发;最后一张卡片这样消掉时暂停标记一并
// 清掉;没带 id 的消息只按文本匹配发送中的条目,排队中的同文消息不受影响;没有命中时
// 原样返回同一个状态对象(调用方每次对话更新都整轮过一遍)。
// 回归(用户反馈的现象):旧实现只认发送中 / 插话中的条目,排队中的那张永远不会完成,
// 对话里一条、队列里一条,回合结束或点「继续」后同一句话再发一遍。
run('对话里已有同 id 的消息时,排队中或失败的条目也算已送达', () => {
  let state = createChatInputQueueState();
  for (const text of ['queued', 'failed', 'same text']) {
    state = enqueueQueuedInput(state, { sessionId: 's1', text, now: 100 });
  }
  const [queued, failed, sameText] = state.items.map((item) => item.queued.id);
  state = markQueuedInputFailed(state, failed, 'timeout');
  state = pauseQueuedInput(state, 's1');

  assert.equal(completeQueuedInputForMessage(state, { sessionId: 's1', content: 'same text', ts: 300 }), state);
  assert.equal(completeQueuedInputForMessage(state, {
    sessionId: 's1', content: 'queued', clientMessageId: 'input-s1-unrelated', ts: 300,
  }), state);
  assert.equal(completeQueuedInputForMessage(state, {
    sessionId: 's2', content: 'queued', clientMessageId: queued, ts: 300,
  }), state);

  state = completeQueuedInputForMessage(state, { sessionId: 's1', content: 'queued', clientMessageId: queued, ts: 300 });
  state = completeQueuedInputForMessage(state, { sessionId: 's1', content: 'failed', clientMessageId: failed, ts: 310 });
  assert.deepEqual(buildQueuedMessageItems(state, 's1').map((item) => item.queued.id), [sameText]);
  assert.equal(isQueuedInputPaused(state, 's1'), true);

  state = completeQueuedInputForMessage(state, { sessionId: 's1', content: 'same text', clientMessageId: sameText, ts: 320 });
  assert.deepEqual(buildQueuedMessageItems(state, 's1'), []);
  assert.equal(isQueuedInputPaused(state, 's1'), false);
});

// 场景:出队前、以及每次对话更新后,把对话里的用户消息整轮和排队项对一遍。
// 期望:只看用户消息(助手消息、工具行带同样的 id 也不算);命中的排队项完成;该会话
// 没有待处理的排队项、或一条都没命中时返回同一个状态对象,不触发多余的渲染。
run('整轮对账只认用户消息,没有变化时返回原状态', () => {
  let state = enqueueQueuedInput(createChatInputQueueState(), { sessionId: 's1', text: 'hello', now: 100 });
  const id = state.items[0].queued.id;
  const transcript = [
    { kind: 'msg', role: 'assistant', content: 'hello', metadata: { client_message_id: id } },
    { kind: 'tool', role: 'user', metadata: { client_message_id: id } },
    { kind: 'msg', role: 'user', content: 'earlier', metadata: {} },
  ];
  assert.equal(completeQueuedInputsForTranscript(state, 's1', transcript), state);
  assert.equal(completeQueuedInputsForTranscript(state, 's2', transcript), state);
  assert.equal(completeQueuedInputsForTranscript(state, 's1', null), state);

  const done = completeQueuedInputsForTranscript(state, 's1', [
    ...transcript,
    { kind: 'msg', role: 'user', content: 'hello', metadata: { client_message_id: id } },
  ]);
  assert.equal(queuedInputsForSession(done, 's1').length, 0);
  assert.equal(completeQueuedInputsForTranscript(done, 's1', transcript), done);
});
