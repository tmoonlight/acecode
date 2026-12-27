// 每轮回复末尾的「N Tokens + 模型」(仿 WorkBuddy)。
//
// daemon 在每个回合结束时给出 turn_usage:用户发起的回合挂在落盘的 turn_timing 记录上,
// 后台任务 / 目标 / 其它智能体叫醒的回合单独落一条 [Turn usage];实时另随 done 事件送达。
//
// 「一轮」= 一条用户提问到下一条提问之前的全部内容。被叫醒的回合、回合中途的插话都算在
// 上一条提问的这一轮里:它们的输出接在同一轮后面,只算第一个回合的话数字会偏小。
//
// 数字只算没有命中缓存的 token(未命中的输入 + 输出)。记录里的 total_tokens 仍是全部用量,
// 与 设置 > 使用情况 同口径,在这里减掉命中的部分,旧会话的数字也跟着变。

import { accountModelLabel } from './sessionModel.js';

const EMPTY_USAGE_MAP = new Map();

function tokenCount(value) {
  const count = Number(value);
  return Number.isFinite(count) && count > 0 ? Math.trunc(count) : 0;
}

function plainObject(value) {
  return value && typeof value === 'object' && !Array.isArray(value) ? value : null;
}

// 界面上是 user 角色、但不是一次新提问的消息:回合中途的插话、工具代发的提示词。
function continuesRound(metadata) {
  return metadata?.turn_steer === true || metadata?.synthetic_user_prompt === true;
}

function isRoundStartMessage(message) {
  const metadata = plainObject(message?.metadata);
  return message?.role === 'user' && !message.is_meta && !metadata?.hidden_goal_context
    && !metadata?.background_task && !metadata?.inter_agent && !continuesRound(metadata);
}

function turnModel(entry) {
  const name = String(entry?.name || entry?.model || '');
  const label = accountModelLabel(name);
  const managed = label !== name;
  return {
    label,
    provider: String(entry?.provider || ''),
    model: String(entry?.model || ''),
    managed,
    models_dev_provider_id: managed ? 'acemodel' : entry?.models_dev_provider_id,
  };
}

function normalizeTurnUsage(raw) {
  const source = plainObject(raw);
  const turnId = String(source?.turn_id || '');
  const totalTokens = tokenCount(source?.total_tokens);
  // 有没有用量看全部用量,不看减完的数:全部命中缓存的回合也要留着记录和模型。
  if (!turnId || !totalTokens) return null;
  return {
    // 同一条提问可以重试,回合 id 相同;加上结束时刻才能区分两次。
    key: `${turnId}:${tokenCount(source.completed_at_ms)}`,
    roundId: String(source.user_message_uuid || ''),
    uncachedTokens: Math.max(0, totalTokens - tokenCount(source.cache_read_tokens)),
    // 有任何一步模型服务没报用量,总数里就有估算的部分。
    estimated: source.has_data !== true,
    models: (Array.isArray(source.models) ? source.models : [])
      .map(turnModel)
      .filter((model) => model.label),
  };
}

function withoutKnown(usages, known) {
  const keys = new Set(known.map((usage) => usage.key));
  return usages.filter((usage) => !keys.has(usage.key));
}

// 按落盘顺序收集一段消息里的用量。roundId 是这段消息末尾所在的那一轮。
export function collectTurnUsages(messages, startRoundId = '') {
  const usages = [];
  let roundId = startRoundId;
  for (const message of Array.isArray(messages) ? messages : []) {
    if (isRoundStartMessage(message)) roundId = String(message.id || message.uuid || '');
    const usage = normalizeTurnUsage(message?.metadata?.turn_usage);
    if (!usage) continue;
    if (usage.roundId) roundId = usage.roundId;
    usages.push(usage.roundId ? usage : { ...usage, roundId });
  }
  return { usages, roundId };
}

export function appendTurnUsages(current, messages, startRoundId = '') {
  const added = withoutKnown(collectTurnUsages(messages, startRoundId).usages, current);
  return added.length === 0 ? current : [...current, ...added];
}

// 往上翻出更早的一页:这一页末尾那一轮,正是原先不知道属于谁的那几条的归属。
export function prependTurnUsages(current, messages) {
  const { usages, roundId } = collectTurnUsages(messages);
  const rest = current.map((usage) => (usage.roundId ? usage : { ...usage, roundId }));
  return [...withoutKnown(usages, rest), ...rest];
}

export function lastRoundId(items) {
  for (let index = items.length - 1; index >= 0; index -= 1) {
    const item = items[index];
    if (item?.kind === 'msg' && item.role === 'user' && !continuesRound(item.metadata)) {
      return String(item.messageId || '');
    }
  }
  return '';
}

export function addLiveTurnUsage(current, raw, items) {
  const usage = normalizeTurnUsage(raw);
  if (!usage || current.some((known) => known.key === usage.key)) return current;
  return [...current, usage.roundId ? usage : { ...usage, roundId: lastRoundId(items) }];
}

function userMessageIds(items) {
  return new Set(items
    .filter((item) => item?.kind === 'msg' && item.role === 'user')
    .map((item) => String(item.messageId || '')));
}

// 整份对话被替换(压缩)后,只留还在里面的那几轮。
export function retainTurnUsages(current, items) {
  const present = userMessageIds(items);
  return current.filter((usage) => present.has(usage.roundId));
}

// 编辑重发把尾部移出对话:那几轮的用量一起去掉。
export function dropTurnUsages(current, removedItems) {
  const removed = userMessageIds(removedItems);
  return current.filter((usage) => !removed.has(usage.roundId));
}

// 每一轮合计一次,顺序与对话一致。结果按 usages 缓存,流式输出时对象不变,
// 已经结束的消息不会跟着重渲染。
export function sumTurnUsages(usages) {
  const rounds = new Map();
  for (const usage of Array.isArray(usages) ? usages : []) {
    if (!usage.roundId) continue;
    const round = rounds.get(usage.roundId) || { uncachedTokens: 0, estimated: false, models: [] };
    round.uncachedTokens += usage.uncachedTokens;
    round.estimated = round.estimated || usage.estimated;
    for (const model of usage.models) {
      if (!round.models.some((item) => item.label === model.label && item.provider === model.provider)) {
        round.models.push(model);
      }
    }
    rounds.set(usage.roundId, round);
  }
  return rounds;
}

// 决定数字画在哪一行:一轮里最后一个显示末尾栏的条目。插话会把一轮切成几段、
// 每段都有自己的末尾栏,只有最后一段带数字,不会重复显示同一个总数。
export function turnUsageByItemId(items, directives, rounds) {
  if (!rounds?.size || !Array.isArray(items)) return EMPTY_USAGE_MAP;
  const startsRound = (item) => item?.kind === 'msg' && item.role === 'user'
    && (rounds.has(String(item.messageId || '')) || !continuesRound(item.metadata));
  const loaded = new Set(items.filter(startsRound).map((item) => String(item.messageId || '')));
  // 列表开头可能是某一轮的后半段,提问本身还在更早的历史里。
  let roundId = '';
  for (const id of rounds.keys()) {
    if (loaded.has(id)) break;
    roundId = id;
  }
  const owners = new Map();
  for (const item of items) {
    if (startsRound(item)) roundId = String(item.messageId || '');
    else if (directives.get(item?.id)?.showFooter === true) owners.set(roundId, item.id);
  }
  const result = new Map();
  for (const [id, itemId] of owners) {
    const round = rounds.get(id);
    if (round) result.set(itemId, round);
  }
  return result;
}
