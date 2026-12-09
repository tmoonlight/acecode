import { normalizeComposerContent, composerContentAttachments } from './composerContent.js';

export const QUEUED_INPUT_STATE = Object.freeze({
  QUEUED: 'queued',
  SENDING: 'sending',
  FAILED: 'failed',
  GUIDING: 'guiding',
  COMPLETED: 'completed',
  CANCELLED: 'cancelled',
});

// 队列暂停原因。目前只有一种:用户(或其它客户端)中断了正在进行的回合。
// 中断意味着「停下来」,此时把排队消息自动发出去等于替用户做了决定,
// 所以队列改为暂停,等用户点「继续」或再次主动发送。
export const QUEUE_PAUSE_REASON = Object.freeze({
  INTERRUPTED: 'interrupted',
  // 切回会话时发现插话所属的回合已经不在了,对话里又找不到这条消息:它可能随中断被
  // 丢弃,也可能早就被读到、只是不在已加载的这一页里。不替用户重发,等用户决定。
  STEER_UNCONFIRMED: 'steer_unconfirmed',
});

function normalizeSessionId(sessionId) {
  return String(sessionId || '');
}

function normalizeText(text) {
  return String(text ?? '');
}

function normalizePayload({ text, payload } = {}) {
  if (payload && typeof payload === 'object' && !Array.isArray(payload)) {
    const normalized = {
      text: normalizeText(payload.text),
      attachments: Array.isArray(payload.attachments) ? payload.attachments : [],
      contexts: Array.isArray(payload.contexts) ? payload.contexts : [],
    };
    // 会话级蜂群模式随这条消息写给服务端:'star' | 'mesh' | 'off';旧排队项的 true = 星型。
    if (payload.swarm_mode === true || ['star', 'mesh', 'off'].includes(payload.swarm_mode)) {
      normalized.swarm_mode = payload.swarm_mode;
    }
    const content = normalizeComposerContent(payload.composer_content);
    if (content) normalized.composer_content = content;
    if (Array.isArray(payload.session_references)) normalized.session_references = payload.session_references;
    return normalized;
  }
  return {
    text: normalizeText(text),
    attachments: [],
    contexts: [],
  };
}

function cloneItems(state) {
  return Array.isArray(state?.items) ? state.items : [];
}

// paused: { [sessionId]: { reason, pausedAt } },按会话记录暂停态。
function clonePaused(state) {
  const paused = state?.paused;
  return paused && typeof paused === 'object' && !Array.isArray(paused) ? paused : {};
}

function nextSequence(state) {
  const next = Number(state?.nextLocalId || 1);
  return Number.isFinite(next) && next > 0 ? next : 1;
}

// 排队消息的 id 同时是发给服务端的 client_message_id,会落进会话记录,前端靠它认
// 「这条消息已经在对话里」。序号每次页面加载都从 1 重数,所以 id 里要带一段本次加载
// 独有的标识:否则重载后的新消息会和记录里上一次加载留下的旧消息撞 id,被当成已送达。
function createQueueInstanceId() {
  const uuid = globalThis.crypto?.randomUUID?.();
  if (uuid) return uuid.replace(/-/g, '').slice(0, 10);
  return `${Date.now().toString(36)}${Math.random().toString(36).slice(2, 8)}`;
}

const QUEUE_INSTANCE_ID = createQueueInstanceId();

function buildQueuedId(sessionId, sequence) {
  const sid = normalizeSessionId(sessionId).replace(/[^a-zA-Z0-9_-]+/g, '-');
  return `queued-${sid || 'session'}-${QUEUE_INSTANCE_ID}-${sequence}`;
}

export function createChatInputQueueState(overrides = {}) {
  return {
    nextLocalId: nextSequence(overrides),
    items: cloneItems(overrides),
    paused: clonePaused(overrides),
    resumedAbortTurns: overrides?.resumedAbortTurns || {},
  };
}

export function enqueueQueuedInput(state, { sessionId, text, payload, now = Date.now() } = {}) {
  const sid = normalizeSessionId(sessionId);
  const queuedPayload = normalizePayload({ text, payload });
  const content = queuedPayload.text;
  const hasExtras = queuedPayload.attachments.length > 0 || queuedPayload.contexts.length > 0;
  if (!sid || (content.trim().length === 0 && !hasExtras)) return state || createChatInputQueueState();

  const current = createChatInputQueueState(state);
  const sequence = nextSequence(current);
  const id = buildQueuedId(sid, sequence);
  const item = {
    kind: 'msg',
    id,
    messageId: '',
    role: 'user',
    content,
    ...(queuedPayload.composer_content ? { composerContent: queuedPayload.composer_content } : {}),
    ts: now,
    queued: {
      id,
      sessionId: sid,
      state: QUEUED_INPUT_STATE.QUEUED,
      createdAt: now,
      updatedAt: now,
      error: '',
      payload: queuedPayload,
    },
  };

  return {
    ...current,
    nextLocalId: sequence + 1,
    items: [...current.items, item],
  };
}

function updateQueuedInput(state, id, updater) {
  const current = createChatInputQueueState(state);
  let changed = false;
  const items = current.items.map((item) => {
    if (item?.queued?.id !== id) return item;
    const nextItem = updater(item);
    if (nextItem !== item) changed = true;
    return nextItem;
  });
  if (changed) return { ...current, items };
  return state && typeof state === 'object' ? state : current;
}

function setQueuedInputState(state, id, nextState, extraQueued = {}) {
  const now = Date.now();
  return updateQueuedInput(state, id, (item) => ({
    ...item,
    queued: {
      ...item.queued,
      state: nextState,
      updatedAt: now,
      ...extraQueued,
    },
  }));
}

export function cancelQueuedInput(state, id) {
  const before = createChatInputQueueState(state);
  const cancelled = before.items.find((item) => item?.queued?.id === id);
  const next = setQueuedInputState(state, id, QUEUED_INPUT_STATE.CANCELLED);
  // 暂停态只对「还有待发送消息」有意义:最后一条被删掉后顺手清掉暂停标记,
  // 否则之后(比如别的客户端启动回合、用户又排了新消息)会被一个看不见的
  // 暂停态卡住,横幅却因为没有卡片而不显示。
  const sid = normalizeSessionId(cancelled?.queued?.sessionId);
  if (sid && next !== state && queuedInputsForSession(next, sid).length === 0) {
    return resumeQueuedInput(next, sid);
  }
  return next;
}

// 插话的三种送法(对应 Claude 的 next / now / later 里的前两档):
//   - STEER_LANE 条目由回复中按 Enter 产生:软插话(/turn/steer),模型在下一步读到,
//     读到之前画在对话末尾,可以「立即发送」或撤回;
//   - 排队卡片的「插入当前回合」仍走 /turn/interrupt(steerMode 'now')。
export const STEER_LANE = 'steer';

export function beginQueuedGuidance(
  state,
  id,
  { turnId = '', now = Date.now(), lane = '' } = {},
) {
  return updateQueuedInput(state, id, (item) => {
    const currentState = item?.queued?.state;
    if (currentState !== QUEUED_INPUT_STATE.QUEUED &&
        currentState !== QUEUED_INPUT_STATE.FAILED) return item;
    return {
      ...item,
      queued: {
        ...item.queued,
        state: QUEUED_INPUT_STATE.GUIDING,
        guidancePreviousState: currentState,
        steerTurnId: normalizeText(turnId),
        ...(lane === STEER_LANE ? { lane: STEER_LANE, steerMode: 'next' } : {}),
        acceptedAt: 0,
        error: '',
        updatedAt: now,
      },
    };
  });
}

export function markQueuedGuidanceAccepted(
  state,
  id,
  { turnId = '', now = Date.now() } = {},
) {
  return updateQueuedInput(state, id, (item) => {
    if (item?.queued?.state !== QUEUED_INPUT_STATE.GUIDING) return item;
    return {
      ...item,
      queued: {
        ...item.queued,
        steerTurnId: normalizeText(turnId) || item.queued.steerTurnId || '',
        acceptedAt: now,
        updatedAt: now,
        error: '',
      },
    };
  });
}

export function finishQueuedGuidance(state, id, { succeeded = false } = {}) {
  if (succeeded) return markQueuedGuidanceAccepted(state, id);
  return updateQueuedInput(state, id, (item) => {
    if (item?.queued?.state !== QUEUED_INPUT_STATE.GUIDING) return item;
    const previous = item.queued.guidancePreviousState === QUEUED_INPUT_STATE.FAILED
      ? QUEUED_INPUT_STATE.FAILED
      : QUEUED_INPUT_STATE.QUEUED;
    const queued = { ...item.queued, state: previous, updatedAt: Date.now() };
    delete queued.guidancePreviousState;
    delete queued.steerTurnId;
    delete queued.acceptedAt;
    delete queued.lane;
    delete queued.steerMode;
    delete queued.sendNowAt;
    delete queued.promotedBy;
    return { ...item, queued };
  });
}

function isSoftSteer(item, sessionId) {
  const queued = item?.queued;
  return queued?.sessionId === sessionId && queued.state === QUEUED_INPUT_STATE.GUIDING
    && queued.lane === STEER_LANE;
}

// 打断式送达(插话气泡上的「立即发送」、排队卡片的「插入当前回合」、/turn 命令)一旦被
// 服务端接受,这个回合里所有还没读到的软插话会一并提成后续回合、随后各自提交
// (ActiveTurnGate::promise_pending_and_abort_locked),不只是被点的那一条。所以同一回合
// 的插话气泡都要标成 now:它们没有被丢弃,回合以中断收尾时不能转回排队。
// 回归:只标被点的那条时,其余气泡在回合结束时被转回排队(中断收尾还会让队列暂停),
// 随后服务端照常把它们提交,对话里出现一条、队列里又留着同一条,点「继续」还会再发一遍。
// by 记下是哪次请求标的,请求失败时按它整批还原(cancelSteersPromotedBy)。
export function markSessionSteersPromoted(
  state,
  sessionId,
  { turnId = '', by = '', only = '', now = Date.now() } = {},
) {
  const sid = normalizeSessionId(sessionId);
  const turn = normalizeText(turnId);
  const owner = normalizeText(by);
  const current = createChatInputQueueState(state);
  let changed = false;
  const items = current.items.map((item) => {
    if (!isSoftSteer(item, sid) || item.queued.steerMode !== 'next') return item;
    const sameTurn = !!turn && item.queued.steerTurnId === turn;
    if (!sameTurn && item.queued.id !== only) return item;
    changed = true;
    return {
      ...item,
      queued: { ...item.queued, steerMode: 'now', sendNowAt: now, promotedBy: owner, updatedAt: now },
    };
  });
  if (!changed) return state && typeof state === 'object' ? state : current;
  return { ...current, items };
}

// 打断式送达的请求失败:这次请求标成 now 的插话回到普通插话状态,由消息事件完成,
// 或在回合结束时转回排队。
export function cancelSteersPromotedBy(state, by) {
  const owner = normalizeText(by);
  const current = createChatInputQueueState(state);
  if (!owner) return state && typeof state === 'object' ? state : current;
  let changed = false;
  const items = current.items.map((item) => {
    const queued = item?.queued;
    if (queued?.state !== QUEUED_INPUT_STATE.GUIDING || queued.lane !== STEER_LANE
        || queued.steerMode !== 'now' || queued.promotedBy !== owner) return item;
    changed = true;
    const next = { ...queued, steerMode: 'next', updatedAt: Date.now() };
    delete next.sendNowAt;
    delete next.promotedBy;
    return { ...item, queued: next };
  });
  if (!changed) return state && typeof state === 'object' ? state : current;
  return { ...current, items };
}

// 插话气泡上的「立即发送」:这条和同一回合里其余还没读到的插话一起改成打断送达
// (steerMode 'now')。回合随后以中断收尾,它们由替换回合提交,不能再被
// releaseUndeliveredSteers 转回排队。
export function markQueuedSteerSendingNow(state, id, { now = Date.now() } = {}) {
  const target = cloneItems(state).find((item) => item?.queued?.id === id);
  const queued = target?.queued;
  if (queued?.state !== QUEUED_INPUT_STATE.GUIDING || queued.lane !== STEER_LANE
      || queued.steerMode === 'now') return state;
  return markSessionSteersPromoted(state, queued.sessionId, {
    turnId: queued.steerTurnId, by: id, only: id, now,
  });
}

// 「立即发送」请求失败(插话已被读到或已不在服务端队列):这次标记的插话回到普通
// 插话状态,由消息事件完成它,或在回合结束时转回排队。
export function cancelQueuedSteerSendNow(state, id) {
  return cancelSteersPromotedBy(state, id);
}

// 回合结束时还没被模型读到的软插话(服务端在中断 / 出错收尾时会丢弃它们):转回普通排队,
// 由排队逻辑决定何时发(用户停止回合后队列暂停,等用户点「继续」)。
// deliveredIds:对话里已出现的 client_message_id,防止「消息已到、完成标记还没写」时重复发送。
// busy / activeTurnId:调用方看到的会话现状(必须来自已加载完成的记录)。插话所属的回合
// 还在跑时它仍在服务端等着被读,不动;回合号未知时按「还在跑」处理。
// unconfirmed:调用方没有亲眼看到回合结束(切走又切回来,记录是重新加载的)。这时转回
// 排队的插话不能自动发出去,队列一并暂停,等用户决定。
// 回归:切会话时记录先被清空(busy 落回 false、消息为空),旧实现把这一帧当成回合结束,
// 把仍在服务端等待、甚至已经被读到的插话转回排队,对话里和队列里各有一条。
export function releaseUndeliveredSteers(
  state,
  sessionId,
  deliveredIds = new Set(),
  { busy = false, activeTurnId = '', unconfirmed = false, now = Date.now() } = {},
) {
  const sid = normalizeSessionId(sessionId);
  const activeTurn = normalizeText(activeTurnId);
  const current = createChatInputQueueState(state);
  let changed = false;
  let released = false;
  const items = current.items.map((item) => {
    const queued = item?.queued;
    if (!isSoftSteer(item, sid) || queued.steerMode !== 'next') return item;
    // 请求还没被服务端接受的,由请求结果处理(失败会自己退回排队)。
    if (!queued.acceptedAt) return item;
    if (deliveredIds.has(queued.id)) {
      changed = true;
      return { ...item, queued: { ...queued, state: QUEUED_INPUT_STATE.COMPLETED, updatedAt: now } };
    }
    if (busy && (!activeTurn || activeTurn === queued.steerTurnId)) return item;
    changed = true;
    released = true;
    const next = { ...queued, state: QUEUED_INPUT_STATE.QUEUED, updatedAt: now };
    delete next.guidancePreviousState;
    delete next.steerTurnId;
    delete next.acceptedAt;
    delete next.lane;
    delete next.steerMode;
    delete next.sendNowAt;
    delete next.promotedBy;
    return { ...item, queued: next };
  });
  if (!changed) return state && typeof state === 'object' ? state : current;
  const next = { ...current, items };
  return released && unconfirmed
    ? pauseQueuedInput(next, sid, { reason: QUEUE_PAUSE_REASON.STEER_UNCONFIRMED, now })
    : next;
}

// 对话末尾的插话气泡:回复中按 Enter 插进当前回合、模型还没读到的消息。
export function steeredMessageItems(state, sessionId) {
  return queuedInputsForSession(state, sessionId)
    .filter((item) => item.queued?.lane === STEER_LANE && item.queued.state === QUEUED_INPUT_STATE.GUIDING)
    .map((item) => ({ ...item }));
}

export function markQueuedInputSending(state, id, { now = Date.now() } = {}) {
  return setQueuedInputState(state, id, QUEUED_INPUT_STATE.SENDING, {
    sentAt: now,
    updatedAt: now,
    error: '',
  });
}

export function markQueuedInputFailed(state, id, error = '') {
  return setQueuedInputState(state, id, QUEUED_INPUT_STATE.FAILED, {
    error: String(error || '发送失败'),
  });
}

export function markQueuedInputCompleted(state, id) {
  return setQueuedInputState(state, id, QUEUED_INPUT_STATE.COMPLETED, { error: '' });
}

export function queuedInputRequestPayload(item) {
  const clientMessageId = normalizeText(item?.queued?.id).trim();
  if (!clientMessageId) return null;
  const payload = normalizePayload({
    text: item?.content,
    payload: item?.queued?.payload,
  });
  return {
    ...payload,
    client_message_id: clientMessageId,
  };
}

export function acceptedQueuedInputEvent(item, { now = Date.now() } = {}) {
  const clientMessageId = normalizeText(item?.queued?.id).trim();
  if (!clientMessageId) return null;
  const payload = normalizePayload({
    text: item?.content,
    payload: item?.queued?.payload,
  });
  return acceptedUserInputEvent({ ...payload, client_message_id: clientMessageId }, { now });
}

export function acceptedUserInputEvent(payload, { now = Date.now() } = {}) {
  const clientMessageId = normalizeText(payload?.client_message_id).trim();
  if (!clientMessageId) return null;
  const content = payload.text || (payload.attachments?.length > 0 ? '附件消息' : '上下文消息');
  return {
    type: 'queued_input_accepted',
    payload: {
      client_message_id: clientMessageId,
      content,
      ...(payload.composer_content ? { composer_content: payload.composer_content } : {}),
    },
    timestamp_ms: now,
  };
}

export function retryQueuedInput(state, id) {
  return setQueuedInputState(state, id, QUEUED_INPUT_STATE.QUEUED, { error: '' });
}

export function updateQueuedInputContent(state, id, text, { now = Date.now(), composerContent } = {}) {
  const nextText = normalizeText(text);
  return updateQueuedInput(state, id, (item) => {
    const currentState = item?.queued?.state;
    if (currentState !== QUEUED_INPUT_STATE.QUEUED &&
        currentState !== QUEUED_INPUT_STATE.FAILED) return item;
    const payload = normalizePayload({
      payload: {
        ...(item.queued.payload || {}),
        text: nextText,
        ...(composerContent !== undefined ? { composer_content: composerContent }
          : item.content !== nextText ? { composer_content: null } : {}),
      },
    });
    if (composerContent !== undefined && payload.composer_content) {
      payload.attachments = composerContentAttachments(payload.composer_content).filter((attachment) => attachment.id).map(({ id }) => ({ id }));
    }
    const hasExtras = payload.attachments.length > 0 || payload.contexts.length > 0;
    if (nextText.trim().length === 0 && !hasExtras) return item;
    if (composerContent === undefined && item.content === nextText && item.queued.payload?.text === nextText) return item;
    return {
      ...item,
      content: nextText,
      composerContent: payload.composer_content || null,
      queued: {
        ...item.queued,
        payload,
        updatedAt: now,
      },
    };
  });
}

export function queuedInputsForSession(state, sessionId, { includeDone = false } = {}) {
  const sid = normalizeSessionId(sessionId);
  const doneStates = new Set([
    QUEUED_INPUT_STATE.COMPLETED,
    QUEUED_INPUT_STATE.CANCELLED,
  ]);
  return cloneItems(state).filter((item) => {
    if (item?.queued?.sessionId !== sid) return false;
    if (includeDone) return true;
    return !doneStates.has(item.queued.state);
  });
}

export function hasSendingQueuedInput(state, sessionId) {
  return queuedInputsForSession(state, sessionId, { includeDone: true })
    .some((item) => item.queued?.state === QUEUED_INPUT_STATE.SENDING);
}

export function nextQueuedInput(state, sessionId) {
  const items = queuedInputsForSession(state, sessionId, { includeDone: true });
  if (items.some((item) => (
    item.queued?.state === QUEUED_INPUT_STATE.SENDING ||
    item.queued?.state === QUEUED_INPUT_STATE.GUIDING
  ))) return null;
  return items.find((item) => item.queued?.state === QUEUED_INPUT_STATE.QUEUED) || null;
}

export function completeQueuedInputForMessage(
  state,
  { sessionId, content, ts, clientMessageId } = {},
) {
  const sid = normalizeSessionId(sessionId);
  const text = normalizeText(content);
  const correlationId = normalizeText(clientMessageId).trim();
  const current = createChatInputQueueState(state);
  const matched = current.items.find((item) => {
    if (item?.queued?.sessionId !== sid) return false;
    const queueState = item.queued.state;
    if (queueState === QUEUED_INPUT_STATE.COMPLETED ||
        queueState === QUEUED_INPUT_STATE.CANCELLED) return false;
    // 对话里已经有带这个 id 的消息 = 这条已经送达,不管它此刻停在哪个状态。排队中 /
    // 失败的也算:请求在本端失败或超时而服务端其实收下了、插话被别的客户端的打断连带
    // 提成了后续回合,都会走到这里。留着不管的话对话里一条、队列里一条,还会再发一遍。
    if (correlationId) return item.queued.id === correlationId;
    if (queueState !== QUEUED_INPUT_STATE.SENDING) return false;
    if (normalizeText(item.content) !== text) return false;
    const sentAt = Number(item.queued.sentAt || 0);
    const messageTs = Number(ts || 0);
    return !messageTs || !sentAt || messageTs >= sentAt - 2000;
  });
  // 没有命中时原样返回:调用方每次对话更新都会整轮过一遍,不能每次都换一份新状态。
  if (!matched) return state && typeof state === 'object' ? state : current;
  const waiting = matched.queued.state === QUEUED_INPUT_STATE.QUEUED ||
    matched.queued.state === QUEUED_INPUT_STATE.FAILED;
  const next = markQueuedInputCompleted(current, matched.queued.id);
  // 与 cancelQueuedInput 同理:最后一张卡片就这样消掉时,暂停标记跟着清掉。
  return waiting && queuedInputsForSession(next, sid).length === 0
    ? resumeQueuedInput(next, sid)
    : next;
}

// 把对话里的用户消息整轮对一遍,见 completeQueuedInputForMessage。没有变化时原样返回。
export function completeQueuedInputsForTranscript(state, sessionId, transcriptItems = []) {
  if (queuedInputsForSession(state, sessionId).length === 0) return state;
  let next = state;
  for (const item of Array.isArray(transcriptItems) ? transcriptItems : []) {
    if (item?.kind !== 'msg' || item.role !== 'user') continue;
    next = completeQueuedInputForMessage(next, {
      sessionId,
      content: item.content || '',
      ts: item.ts,
      clientMessageId: item.metadata?.client_message_id,
    });
  }
  return next;
}

// 输入框上方的排队卡片;插话气泡(STEER_LANE)画在对话末尾,不在这里。
export function buildQueuedMessageItems(state, sessionId) {
  return queuedInputsForSession(state, sessionId)
    .filter((item) => !(item.queued?.lane === STEER_LANE && item.queued.state === QUEUED_INPUT_STATE.GUIDING))
    .map((item) => ({ ...item }));
}

// ---- 队列暂停 ----------------------------------------------------------
// 用户中断回合后队列进入暂停:不自动 drain,卡片栈顶部显示「队列已暂停 / 继续」。
// 解除方式只有用户的明确动作:点「继续」、在空输入框上按发送、再次发送 /
// 排队一条新消息、重试某条失败消息。

export function queuedInputPause(state, sessionId) {
  const sid = normalizeSessionId(sessionId);
  if (!sid) return null;
  const entry = clonePaused(state)[sid];
  return entry && typeof entry === 'object' ? entry : null;
}

export function isQueuedInputPaused(state, sessionId) {
  return queuedInputPause(state, sessionId) !== null;
}

export function pauseQueuedInput(
  state,
  sessionId,
  { reason = QUEUE_PAUSE_REASON.INTERRUPTED, now = Date.now() } = {},
) {
  const sid = normalizeSessionId(sessionId);
  const current = createChatInputQueueState(state);
  if (current.resumedAbortTurns[sid]) {
    const resumedAbortTurns = { ...current.resumedAbortTurns };
    delete resumedAbortTurns[sid];
    state = { ...current, resumedAbortTurns };
    current.resumedAbortTurns = resumedAbortTurns;
  }
  // 没有待发送消息就没有可暂停的东西;已暂停则保持首次暂停的时间与原因。
  if (!sid || queuedInputsForSession(current, sid).length === 0) {
    return state && typeof state === 'object' ? state : current;
  }
  if (current.paused[sid]) return state && typeof state === 'object' ? state : current;
  return {
    ...current,
    paused: { ...current.paused, [sid]: { reason: normalizeText(reason) || QUEUE_PAUSE_REASON.INTERRUPTED, pausedAt: now } },
  };
}

export function resumeQueuedInput(state, sessionId, { afterAbortTurnId = '' } = {}) {
  const sid = normalizeSessionId(sessionId);
  const current = createChatInputQueueState(state);
  if (!sid || (!current.paused[sid] && !afterAbortTurnId)) return state && typeof state === 'object' ? state : current;
  const paused = { ...current.paused };
  delete paused[sid];
  return {
    ...current, paused,
    resumedAbortTurns: afterAbortTurnId
      ? { ...current.resumedAbortTurns, [sid]: afterAbortTurnId }
      : current.resumedAbortTurns,
  };
}

// 回合以「中断」收尾时队列是否应该转入暂停。
// 回归(bug 表现):用户排了一堆消息后点停止,busy 一翻 false 自动 drain 就把
// 下一条排队消息发了出去 —— 用户刚说「停」,界面却替他继续。
// lastTurnOutcome 来自 transcript reducer:本端点停止(turn_aborted)与远端中断
// (busy_changed / done 携带 outcome=aborted)都会置成 'aborted'。
export function shouldPauseQueuedInputAfterAbort({
  state,
  sessionId = '',
  lastTurnOutcome = '',
  turnId = '',
} = {}) {
  const sid = normalizeSessionId(sessionId);
  if (!sid || lastTurnOutcome !== 'aborted') return false;
  if (state?.resumedAbortTurns?.[sid] === (turnId || 'pending-stop')) return false;
  if (isQueuedInputPaused(state, sid)) return false;
  return queuedInputsForSession(state, sid).length > 0;
}

// 是否允许自动 drain 排队消息。
// 切会话时 useSessionTranscript 会先把 busy 置 false、loadState=loading,
// 若此时 drain 会把仍在等待的排队卡片立刻发出/消掉。必须等 transcript
// 真正 loaded 后再根据 busy 决定是否 drain。
// paused:用户中断回合后的暂停态,同样禁止自动 drain。
export function shouldDrainQueuedInput({
  sessionId = '',
  busy = false,
  loadState = 'loaded',
  paused = false,
} = {}) {
  if (!String(sessionId || '').trim()) return false;
  if (busy) return false;
  if (loadState && loadState !== 'loaded') return false;
  if (paused) return false;
  return true;
}
