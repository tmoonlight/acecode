// 分叉响应里待回填输入框的提示词。
//
// 后端只在分叉点命中 user 提示词时返回 `restored_prompt`:此时这条提示词
// 已从新会话历史中剔除,需要回填让用户改后重发。分叉点命中 assistant 消息
// 时没有该字段,输入框保持原样。空串视同没有。
export function forkRestoredPrompt(response) {
  const text = response?.restored_prompt;
  return typeof text === 'string' && text ? text : '';
}

// 助手回复和工具结果的 id 是正文的哈希,正文相同就是同一个 id(每一轮「总结」的工具结果
// 都是同一句回执);用户消息和错误的 id 是唯一的 uuid。
const CONTENT_HASH_ID = /^[0-9a-f]{40}$/;

// 投影出来的行对应原始记录里的哪一条:完成总结包着原来的工具条目,其它行沿用原 id。
export function forkSourceItemId(item) {
  return item?.sourceItem?.id ?? item?.id ?? '';
}

// 分叉请求里的位置:点的是前后两条用户消息之间、从后往前数第几条相同 id 的消息。
// 服务端只凭 id 会落到更早的那条。itemId 是原始条目的 id,items 是没有折叠过的原始条目。
// id 本身唯一,或找不到被点的条目时返回 null,请求里就不带位置。
export function forkMessagePosition(items, itemId, messageId) {
  if (!Array.isArray(items) || !CONTENT_HASH_ID.test(messageId || '')) return null;
  const at = items.findIndex((item) => String(item?.id) === String(itemId) && item.messageId === messageId);
  if (at < 0) return null;
  const isAnchor = (item) => item?.kind === 'msg' && item.role === 'user'
    && !!item.messageId && !CONTENT_HASH_ID.test(item.messageId);
  // 不用 findLast:旧版 macOS 的 WebKit 没有。
  const after = items.slice(0, at).reverse().find(isAnchor);
  const rest = items.slice(at + 1);
  const next = rest.findIndex(isAnchor);
  const range = next < 0 ? rest : rest.slice(0, next);
  return {
    after_user_message_id: after?.messageId || '',
    before_user_message_id: next < 0 ? '' : rest[next].messageId,
    same_id_after: range.filter((item) => item?.messageId === messageId).length,
  };
}
