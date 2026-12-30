// 决定 transcript 中每条 assistant 消息的连续 run 边界和底部 footer。
//
// 规则:
// - 用户消息出现 → 重置 run
// - 同一 run 内的多条 assistant 消息(中间穿插 tool 行 / system 行 不影响),
//   只有第一条是非 continuation,其余为 continuation
// - 工具行(kind === 'tool')和折叠活动摘要不影响 run 状态
// - 空内容(trim 后为空)的 assistant 消息隐藏整行, 且不消耗
//   header 名额(避免 LLM 仅发起 tool_call 时, 头一个空气泡偷走 header)
// - 已结束 run 只有一个 footer owner:有 completion_summary 时归完成总结,
//   否则归最后一条可见 assistant 消息
// - 当前末尾 run 尚未结束时,通过 deferLastFooter 延迟整个 footer
// - termination_notice / error 是显式终止证据,即使 busy 状态滞后也立即结算;
//   合成终止行从同一 turn 最近的真实消息继承 fork messageId 和那条消息的条目 id
// - 落盘的错误自己有唯一 id:这一轮已经做过事时直接用它,后端保留到错误之前最后一步。
//   实时的工具行没有 messageId,继承的话会退到更早的回复,甚至提问本身

import { forkSourceItemId } from './sessionFork.js';
import { completionSummaryMarkdown } from './taskCompleteSummary.js';

function directForkTarget(item) {
  if (!item || (item.kind === 'msg' && item.role === 'error')) return null;
  const messageId = typeof item.messageId === 'string' ? item.messageId.trim() : '';
  return messageId ? { messageId, itemId: forkSourceItemId(item) } : null;
}

function isTurnStep(item) {
  if (item.kind === 'tool' || item.kind === 'completion_summary') return true;
  if (item.kind === 'msg') return item.role === 'assistant' && !!String(item.content || '').trim();
  return item.agents?.length > 0 || item.collapsedItems?.some((nested) => nested && isTurnStep(nested));
}

function errorForkTarget(item) {
  return item.role === 'error' && item.metadata?.transcript_only === true && item.messageId
    ? { messageId: item.messageId, itemId: forkSourceItemId(item) } : null;
}

function latestForkTarget(item) {
  const nestedLists = [item?.detailItems, item?.collapsedItems];
  for (const list of nestedLists) {
    if (!Array.isArray(list)) continue;
    for (let index = list.length - 1; index >= 0; index -= 1) {
      const nested = latestForkTarget(list[index]);
      if (nested) return nested;
    }
  }
  return directForkTarget(item);
}

export function buildAssistantRunDirectives(items, { deferLastFooter = false } = {}) {
  const directives = new Map();
  if (!Array.isArray(items)) return directives;
  let headerUsed = false;
  let visibleAssistantIds = [];
  let completionSummaryIds = [];
  let terminalIds = [];
  let latestTurnForkTarget = null;
  let turnHasSteps = false;
  let previousAssistantText = '';

  const finalizeRun = ({ settled = true } = {}) => {
    const footerId = terminalIds[terminalIds.length - 1]
      ?? completionSummaryIds[completionSummaryIds.length - 1]
      ?? visibleAssistantIds[visibleAssistantIds.length - 1];
    for (const id of visibleAssistantIds) {
      const directive = directives.get(id);
      if (directive) directive.showFooter = settled && id === footerId;
    }
    for (const id of completionSummaryIds) {
      const directive = directives.get(id);
      if (directive) directive.showFooter = settled && id === footerId;
    }
    for (const id of terminalIds) {
      const directive = directives.get(id);
      if (directive) directive.showFooter = settled && id === footerId;
    }
    visibleAssistantIds = [];
    completionSummaryIds = [];
    terminalIds = [];
    latestTurnForkTarget = null;
    turnHasSteps = false;
  };

  for (const it of items) {
    if (!it) continue;
    const isAssistant = it.kind === 'msg' && it.role === 'assistant';
    const precedingText = previousAssistantText;
    if (!isAssistant) previousAssistantText = '';
    if (it.kind === 'msg' && it.role === 'user') {
      finalizeRun();
      headerUsed = false;
      latestTurnForkTarget = latestForkTarget(it);
      continue;
    }

    latestTurnForkTarget = latestForkTarget(it) || latestTurnForkTarget;
    turnHasSteps ||= !!isTurnStep(it);

    const isTerminal = it.kind === 'termination_notice'
      || (it.kind === 'msg' && it.role === 'error');
    if (isTerminal) {
      const target = (turnHasSteps && errorForkTarget(it)) || latestTurnForkTarget;
      directives.set(it.id, {
        showFooter: false,
        forkMessageId: target?.messageId || '',
        forkItemId: target?.itemId ?? '',
      });
      terminalIds.push(it.id);
      continue;
    }
    if (it.kind === 'completion_summary') {
      const summary = completionSummaryMarkdown(it);
      directives.set(it.id, {
        showFooter: false,
        copyText: precedingText ? `${precedingText}\n\n${summary}` : summary,
      });
      completionSummaryIds.push(it.id);
      continue;
    }
    if (!isAssistant) continue;
    const content = typeof it.content === 'string' ? it.content : '';
    const isEmpty = !content.trim();
    if (isEmpty) {
      directives.set(it.id, { hide: true });
      continue;
    }
    previousAssistantText = content;
    directives.set(it.id, { showHeader: !headerUsed, showFooter: false });
    visibleAssistantIds.push(it.id);
    headerUsed = true;
  }
  finalizeRun({ settled: !deferLastFooter || terminalIds.length > 0 });
  return directives;
}
