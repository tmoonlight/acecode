// 共享会话(别人分享给我的会话)的记录,在进入本机渲染链路之前再裁一遍。
//
// 分享方发出前已经按白名单投影并脱敏(src/domain/share/share_projection.cpp),但本机
// daemon 是原样转发的:对端可以是旧版本,也可以根本不是 ACECode。共享会话现在走的是
// 普通会话那套完整的渲染链路,它认的字段比旧的弹窗多得多,所以这里按同一份白名单
// 重建每条消息,其余字段一律不要 —— 尤其是任何地址:图片只认附件 id,地址由本机用
// attachmentUrl(id) 拼,指向本机 daemon 的转发接口。

const MESSAGE_ROLES = new Set(['user', 'assistant', 'tool']);
const ATTACHMENT_ID = /^[A-Za-z0-9_-]{1,128}$/;
const MAX_DEPTH = 12;

function text(value) {
  return typeof value === 'string' ? value : '';
}

function plainObject(value) {
  return value && typeof value === 'object' && !Array.isArray(value) ? value : null;
}

// 只留 JSON 能表达的值;深度有上限,防对端用超深嵌套拖慢渲染。
function plainJson(value, depth = 0) {
  if (value == null || typeof value === 'string' || typeof value === 'boolean') return value ?? null;
  if (typeof value === 'number') return Number.isFinite(value) ? value : null;
  if (depth >= MAX_DEPTH || typeof value !== 'object') return null;
  if (Array.isArray(value)) return value.map((item) => plainJson(item, depth + 1));
  const out = {};
  for (const [key, item] of Object.entries(value)) out[key] = plainJson(item, depth + 1);
  return out;
}

function pickStrings(source, keys) {
  const out = {};
  for (const key of keys) if (typeof source[key] === 'string') out[key] = source[key];
  return out;
}

function sanitizeToolCalls(value) {
  if (!Array.isArray(value)) return null;
  const calls = [];
  for (const call of value) {
    const source = plainObject(call);
    if (!source) continue;
    const projected = pickStrings(source, ['id', 'type', 'name']);
    const fn = plainObject(source.function);
    if (fn) projected.function = { name: text(fn.name), arguments: text(fn.arguments) };
    calls.push(projected);
  }
  return calls;
}

function sanitizeMetadata(value) {
  const meta = plainObject(value);
  if (!meta) return null;
  const out = pickStrings(meta, ['display_text', 'tool_name', 'status']);
  if (typeof meta.tool_success === 'boolean') out.tool_success = meta.tool_success;
  for (const key of ['duration_ms', 'exit_code']) {
    if (Number.isFinite(meta[key])) out[key] = meta[key];
  }
  const summary = plainObject(meta.tool_summary);
  if (summary) out.tool_summary = plainJson(summary);
  if (Array.isArray(meta.tool_hunks)) {
    out.tool_hunks = meta.tool_hunks.filter(plainObject).map((hunk) => plainJson(hunk));
  }
  // 下一步框的按钮是分享者自己回答用的,这里只留文字。
  const wrapUp = plainObject(meta.wrap_up);
  if (wrapUp) out.wrap_up = pickStrings(wrapUp, ['recap', 'ask']);
  const asked = plainObject(meta.ask_user_question_result);
  if (asked) out.ask_user_question_result = plainJson(asked);
  // 这两个标记把落盘为 user 角色的通知还原成系统提示行;本机文件路径不带过来。
  const task = plainObject(meta.background_task);
  if (task) {
    out.background_task = pickStrings(task, ['id', 'kind', 'event', 'state', 'title', 'command']);
    if (Number.isFinite(task.exit_code)) out.background_task.exit_code = task.exit_code;
  }
  const envelope = plainObject(meta.inter_agent);
  if (envelope) out.inter_agent = pickStrings(envelope, ['type', 'sender', 'recipient', 'status']);
  return Object.keys(out).length > 0 ? out : null;
}

function sanitizeContentParts(value, attachmentUrl) {
  if (!Array.isArray(value)) return null;
  const parts = [];
  for (const part of value) {
    const source = plainObject(part);
    if (!source) continue;
    if (source.type === 'text') {
      parts.push({ type: 'text', text: text(source.text) });
      continue;
    }
    const attachment = source.type === 'image' ? plainObject(source.attachment) : null;
    if (!attachment || typeof attachment.id !== 'string' || !ATTACHMENT_ID.test(attachment.id)) continue;
    const url = typeof attachmentUrl === 'function' ? attachmentUrl(attachment.id) : '';
    if (!url) continue;
    parts.push({
      type: 'image',
      attachment: { id: attachment.id, name: text(attachment.name), blob_url: url },
    });
  }
  return parts;
}

// 旧版分享方不转发 background_task / inter_agent 标记,这两类通知会被当成用户说的话
// (一个子代理多的会话里能冒出几十个假的用户气泡)。它们的正文外壳是 daemon 生成的固定
// 格式,标记缺失时从外壳里认出来。只用来决定「画成通知行」,认错的代价是一条用户消息
// 显示成可展开的提示行,正文仍然完整可见。
const BACKGROUND_TASK_SHELL = /^<background-task\b([^>]*)>[\s\S]*<\/background-task>\s*$/;
const INTER_AGENT_SHELL = /^<inter_agent_message>\nMessage Type: (NEW_TASK|MESSAGE|FINAL_ANSWER)\nTask name: ([^\n]*)\nSender: ([^\n]*)\nPayload:\n[\s\S]*<\/inter_agent_message>\s*$/;

function shellAttribute(attributes, name) {
  const match = new RegExp(`\\b${name}="([^"]*)"`).exec(attributes);
  return match ? match[1] : '';
}

function recoverNoticeMarkers(content, metadata) {
  if (metadata?.background_task || metadata?.inter_agent) return metadata;
  const task = BACKGROUND_TASK_SHELL.exec(content);
  if (task) {
    const title = /^(?:Command|Task): ([^\n]*)$/m.exec(content);
    return {
      ...metadata,
      background_task: {
        id: shellAttribute(task[1], 'id'),
        kind: shellAttribute(task[1], 'kind') === 'agent' ? 'agent' : 'shell',
        event: shellAttribute(task[1], 'event') || 'finished',
        state: shellAttribute(task[1], 'status'),
        title: title ? title[1] : '',
      },
    };
  }
  const envelope = INTER_AGENT_SHELL.exec(content);
  if (envelope) {
    return { ...metadata, inter_agent: { type: envelope[1], recipient: envelope[2], sender: envelope[3] } };
  }
  return metadata;
}

export function sanitizeSharedMessage(message, { attachmentUrl } = {}) {
  const source = plainObject(message);
  if (!source || !MESSAGE_ROLES.has(source.role)) return null;
  const out = { role: source.role, content: text(source.content) };
  for (const key of ['id', 'uuid', 'tool_call_id', 'subtype']) {
    if (typeof source[key] === 'string') out[key] = source[key];
  }
  if (typeof source.timestamp === 'string' || Number.isFinite(source.timestamp)) out.timestamp = source.timestamp;
  if (typeof source.reasoning_content === 'string') out.reasoning_content = source.reasoning_content;
  const toolCalls = sanitizeToolCalls(source.tool_calls);
  if (toolCalls) out.tool_calls = toolCalls;
  const sanitized = sanitizeMetadata(source.metadata);
  const metadata = source.role === 'user' ? recoverNoticeMarkers(out.content, sanitized) : sanitized;
  if (metadata) out.metadata = metadata;
  const contentParts = sanitizeContentParts(source.content_parts, attachmentUrl);
  if (contentParts) out.content_parts = contentParts;
  return out;
}

// 对端的历史页 → 本机 transcript 加载器认的形状(对端用 has_older,本机读 has_more)。
// busy 是对方会话是否正在运行;旧版分享方不带这个字段(busy_known 为假),
// 页面只能靠实时连接上的动静猜。
export function sanitizeSharedHistoryPage(page, options = {}) {
  const source = plainObject(page) || {};
  const messages = Array.isArray(source.messages) ? source.messages : [];
  return {
    messages: messages.map((message) => sanitizeSharedMessage(message, options)).filter(Boolean),
    before: text(source.before),
    has_more: source.has_older === true && text(source.before) !== '',
    busy: source.busy === true,
    busy_known: typeof source.busy === 'boolean',
  };
}

// 提问额度:hello / ask_done / error 帧都可能带 remaining 与 resets_at(Unix 秒)。
// 返回 null 表示这一帧没说额度用完。
export function sharedQuestionQuota(frame) {
  const source = plainObject(frame);
  if (!source) return null;
  if (source.remaining !== 0 && source.error !== 'daily_limit') return null;
  const resetsAtMs = Number(source.resets_at) * 1000;
  return { exhausted: true, resetsAtMs: Number.isFinite(resetsAtMs) && resetsAtMs > 0 ? resetsAtMs : 0 };
}
