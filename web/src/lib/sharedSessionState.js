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

// 尾页接在已有记录的哪个位置:找一个下标,使已有记录从那里到末尾正好是尾页的开头一段。
// 不能只看「哪条消息的 id 出现在尾页里」:只有用户消息的 id 是唯一的,其它消息的 id 是
// 角色 + 正文 + 时间戳的哈希,同一秒内两条正文相同的工具结果 id 就一样。按 id 集合找,
// 会停在更早的一条同 id 消息上,它和真正的接合点之间那一段就丢了。
// 已有记录的最后一条允许对不上(对方那边这条消息后来被改写过),以尾页里的为准。
function tailJoinIndex(messages, tail) {
  const firstId = tail.length ? messageIdentity(tail[0]) : '';
  if (!firstId) return -1;
  for (let start = 0; start < messages.length; start += 1) {
    if (messageIdentity(messages[start]) !== firstId) continue;
    const span = messages.length - start;
    if (span > tail.length) continue;
    let aligned = true;
    for (let offset = 1; offset < span - 1 && aligned; offset += 1) {
      aligned = messageIdentity(messages[start + offset]) === messageIdentity(tail[offset]);
    }
    if (aligned) return start;
  }
  return -1;
}

// 重拉到的尾页并进已有记录:已经往前翻出来的更早消息留着,尾页覆盖它涵盖的那一段。
// 对不上(隔了太多新消息、或对方压缩过记录)就以尾页为准。
export function mergeSharedTail(previous, page) {
  const current = previous || EMPTY_SHARED_HISTORY;
  const tail = Array.isArray(page?.messages) ? page.messages : [];
  const running = { busy: page?.busy === true, busyKnown: page?.busy_known === true };
  const overlap = tailJoinIndex(current.messages, tail);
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

// 行 id 按消息身份取,不用加载器按顺序发的号。这份记录会从两头长:对方说了新的(尾部
// 追加),用户往前翻(头部前插)。顺序号在前插后整体后移,已展开的「已处理」会跑到别的
// 行上,所有行也跟着重新挂载。消息没带 id 时退回顺序号(只影响那一条)。
function withStableItemIds(items) {
  const seen = new Map();
  return items.map((item) => {
    const messageId = typeof item.messageId === 'string' ? item.messageId : '';
    if (!messageId) return { ...item, id: `shared:seq:${item.id}` };
    const base = `shared:${item.kind}:${messageId}`;
    const count = seen.get(base) || 0;
    seen.set(base, count + 1);
    return { ...item, id: count ? `${base}#${count}` : base };
  });
}

// 消息列表 → 普通会话的 transcript 行。
export function sharedTranscriptItems(history) {
  const current = history || EMPTY_SHARED_HISTORY;
  const { state } = loadTranscriptHistory(createTranscriptState(), {
    messages: current.messages,
    before: current.before,
    has_more: current.hasMore,
    busy: current.busy,
  });
  return withStableItemIds(state.items);
}

// 对方正在输出、还没落进记录的正文,接成末尾一条流式助手消息。历史行与它分开算:
// 每来一段正文只多拼一行,不把整份记录重新过一遍加载器。
export function withSharedLiveText(items, liveText = '') {
  if (!liveText) return items;
  return [...items, {
    kind: 'msg',
    id: 'shared-live-text',
    role: 'assistant',
    content: liveText,
    streaming: true,
  }];
}

// 对方是否正在跑。新版分享方在历史接口里报 busy,以它为准(每次记录变化都会重拉);
// 旧版不报,只能看刚才有没有收到正文 / 工具进展,所以长时间没有动静的工具会显示成停住。
export function sharedSessionRunning(history, { liveText = '', recentActivity = false } = {}) {
  if (liveText) return true;
  return history?.busyKnown === true ? history.busy === true : recentActivity === true;
}
