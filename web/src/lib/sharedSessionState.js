// 共享会话页的记录状态(纯函数)。
//
// 对端只有两种数据:按页取的历史(尾页 + before 游标往前翻),和实时连接上的提示帧
// (changed = 记录变了去重拉尾页,token = 正在输出的正文)。这里把它们折成一份消息
// 列表,再交给普通会话的 transcript 加载器,出来的行与本机会话同构。

import { createTranscriptState, loadTranscriptHistory } from './sessionTranscript.js';

export const EMPTY_SHARED_HISTORY = Object.freeze({
  messages: Object.freeze([]),
  before: '',
  hasMore: false,
  busy: false,
  busyKnown: false,
});

function messageIdentity(message) {
  return (typeof message?.id === 'string' && message.id)
    || (typeof message?.uuid === 'string' && message.uuid)
    || '';
}

// 重拉到的尾页并进已有记录:已经往前翻出来的更早消息留着,尾页覆盖它涵盖的那一段。
// 对不上(隔了太多新消息、或对方压缩过记录)就以尾页为准。
export function mergeSharedTail(previous, page) {
  const current = previous || EMPTY_SHARED_HISTORY;
  const tail = Array.isArray(page?.messages) ? page.messages : [];
  const running = { busy: page?.busy === true, busyKnown: page?.busy_known === true };
  const tailIds = new Set(tail.map(messageIdentity).filter(Boolean));
  const overlap = current.messages.findIndex((message) => tailIds.has(messageIdentity(message)));
  if (overlap > 0) {
    return {
      messages: [...current.messages.slice(0, overlap), ...tail],
      before: current.before,
      hasMore: current.hasMore,
      ...running,
    };
  }
  return { messages: tail, before: page?.before || '', hasMore: page?.has_more === true, ...running };
}

// 往前翻出来的一页接在最前面。cursor 是发请求时用的游标:期间记录被尾页整体替换过
// (游标变了)就丢弃这一页,不把两段不相邻的历史拼在一起。
export function prependSharedPage(previous, page, cursor) {
  const current = previous || EMPTY_SHARED_HISTORY;
  if (current.before !== cursor) return current;
  const older = Array.isArray(page?.messages) ? page.messages : [];
  return {
    messages: [...older, ...current.messages],
    before: page?.before || '',
    hasMore: page?.has_more === true,
    busy: current.busy,
    busyKnown: current.busyKnown,
  };
}

// 消息列表 → 普通会话的 transcript 行。liveText 是对方正在输出、还没落进记录的正文,
// 接成末尾一条流式助手消息。
export function sharedTranscriptItems(history, { liveText = '' } = {}) {
  const current = history || EMPTY_SHARED_HISTORY;
  const { state } = loadTranscriptHistory(createTranscriptState(), {
    messages: current.messages,
    before: current.before,
    has_more: current.hasMore,
    busy: current.busy,
  });
  if (!liveText) return state.items;
  return [...state.items, {
    kind: 'msg',
    id: 'shared-live-text',
    role: 'assistant',
    content: liveText,
    streaming: true,
    ts: Date.now(),
  }];
}

// 对方是否正在跑。新版分享方在历史接口里报 busy,以它为准(每次记录变化都会重拉);
// 旧版不报,只能看刚才有没有收到正文 / 工具进展,所以长时间没有动静的工具会显示成停住。
export function sharedSessionRunning(history, { liveText = '', recentActivity = false } = {}) {
  if (liveText) return true;
  return history?.busyKnown === true ? history.busy === true : recentActivity === true;
}
