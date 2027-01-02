import { transcriptTimestampMs } from './timestamps.js';
import { formatCount } from './format.js';
import {
  fallbackToolSummary,
  inferLegacyToolSuccess,
  parseLegacyToolCall,
} from './toolSummaryFallback.js';
import { isImageAttachment, normalizeAttachmentList } from './messageAttachments.js';
import { questionFeedbackForItem } from './questionFeedback.js';
import { mergeLegacyGoalNotices } from './systemNotice.js';
import { interAgentEnvelope } from './interAgentMessage.js';
import { backgroundTaskNotice } from './backgroundTaskMessage.js';
import { wrapUpFromTool } from './nextStepBox.js';

function isUserMessage(item) {
  return item?.kind === 'msg' && item.role === 'user';
}

function isAssistantMessage(item) {
  return item?.kind === 'msg' && item.role === 'assistant';
}

function assistantHasText(item) {
  return isAssistantMessage(item) && String(item.content || '').trim().length > 0;
}

function isEmptyAssistantMessage(item) {
  return isAssistantMessage(item) && !assistantHasText(item);
}

function isStreamingAssistant(item) {
  return isAssistantMessage(item) && !!item.streaming;
}

function isToolItem(item) {
  return item?.kind === 'tool';
}

// 工具前言(add-tool-preamble):一个工具调用沿用的阶段前言。reducer 从
// tool_start.preamble 挂到 tool.preamble;历史里的工具项没有它(落定后不显示,
// 这是用户决定)。kind(read / write)只透传,给以后的效果留位。
function preambleOfItem(item) {
  if (!isToolItem(item)) return null;
  const p = item.tool?.preamble;
  if (!p || typeof p !== 'object') return null;
  const title = String(p.title || '').trim();
  return title
    ? { title, source: String(p.source || ''), kind: String(p.kind || '') }
    : null;
}

// 实时分组的前言 = 正在运行的最新一个工具的前言;工具都跑完(模型在想下一步)
// 时不沿用旧前言,让阶段文案接管。
function liveToolPreamble(items) {
  for (let i = items.length - 1; i >= 0; i -= 1) {
    const item = items[i];
    if (!isCollapsibleToolItem(item) || item.tool?.isDone === true) continue;
    const preamble = preambleOfItem(item);
    if (preamble) return preamble;
  }
  return null;
}

function isAskUserQuestionResultTool(item) {
  return questionFeedbackForItem(item) !== null;
}

function isAskUserQuestionTool(item) {
  if (!isToolItem(item)) return false;
  const name = normalizedToolName(item.tool).replace(/[_-]/g, '');
  return name === 'askuserquestion' || isAskUserQuestionResultTool(item);
}

function isToolTranscriptMessage(item) {
  if (item?.kind !== 'msg') return false;
  const role = String(item.role || '').toLowerCase();
  return role === 'tool_call' || role === 'tool_result' || role === 'tool';
}

function isToolCallTranscriptMessage(item) {
  return item?.kind === 'msg' && String(item.role || '').toLowerCase() === 'tool_call';
}

function transcriptToolName(item) {
  const direct = item?.tool || item?.tool_name || item?.name || item?.metadata?.tool || item?.metadata?.tool_name;
  if (direct) return String(direct).trim().toLowerCase();
  const content = String(item?.content || '');
  const match = content.match(/\[Tool:\s*([^\]\s]+)\s*\]/i);
  return match ? String(match[1] || '').trim().toLowerCase() : '';
}

function isTaskCompleteToolCallMessage(item) {
  if (!isToolTranscriptMessage(item)) return false;
  const role = String(item.role || '').toLowerCase();
  if (role !== 'tool_call') return false;
  const name = transcriptToolName(item);
  return name === 'task_complete' || name === 'complete';
}

function isToolTranscriptResultMessage(item) {
  if (item?.kind !== 'msg') return false;
  const role = String(item.role || '').toLowerCase();
  return role === 'tool_result' || role === 'tool';
}

function toolCallIdForItem(item) {
  const raw = item?.tool?.toolCallId
    ?? item?.tool?.tool_call_id
    ?? item?.toolCallId
    ?? item?.tool_call_id
    ?? item?.metadata?.toolCallId
    ?? item?.metadata?.tool_call_id;
  const id = String(raw || '').trim();
  return id || '';
}

export function isTaskCompleteTool(item) {
  const tool = item?.tool || {};
  if (!isToolItem(item)) return false;
  const name = normalizedToolName(tool);
  const verb = normalizedVerb(tool);
  const object = summaryObject(tool, '').toLowerCase();
  return tool.isTaskComplete
    || name === 'task_complete'
    || name === 'complete'
    || (verb === 'complete' && (object === 'task' || !!metricText(tool.summary?.metrics, 'summary')));
}

function isSuccessfulTaskComplete(item) {
  if (!isTaskCompleteTool(item)) return false;
  const tool = item.tool || {};
  return tool.isDone === true && tool.success !== false;
}

function isCompletedCollapsibleTool(item) {
  return isToolItem(item)
    && !isTaskCompleteTool(item)
    && !isAskUserQuestionTool(item)
    && item.tool?.isDone === true;
}

function isCollapsibleToolItem(item) {
  return isToolItem(item)
    && !isTaskCompleteTool(item)
    && !isAskUserQuestionTool(item);
}

function isActivityBufferItem(item) {
  return isCollapsibleToolItem(item)
    || isToolTranscriptMessage(item)
    || isEmptyAssistantMessage(item)
    || item?.kind === 'subagent_group';
}

function isProcessedActivityItem(item) {
  if (isStreamingAssistant(item)) return false;
  if (isTaskCompleteTool(item)) return false;
  if (isAssistantMessage(item)) return true;
  if (isToolTranscriptMessage(item)) return true;
  if (item?.kind === 'subagent_group') return true;
  return isCompletedCollapsibleTool(item);
}

function itemTimestamp(item) {
  return transcriptTimestampMs(item);
}

function formatDurationMs(durationMs) {
  if (!Number.isFinite(durationMs) || durationMs <= 0) return '';
  const seconds = Math.max(0, Math.round(durationMs / 1000));
  if (seconds < 60) return `${seconds}s`;
  const minutes = Math.floor(seconds / 60);
  const rest = seconds % 60;
  return `${minutes}m ${rest}s`;
}

function metricValue(metrics, label) {
  if (!Array.isArray(metrics)) return 0;
  for (const metric of metrics) {
    if (Array.isArray(metric) && String(metric[0] || '') === label) {
      const n = Number(metric[1]);
      return Number.isFinite(n) ? n : 0;
    }
    if (metric && typeof metric === 'object' && String(metric.label || '') === label) {
      const n = Number(metric.value);
      return Number.isFinite(n) ? n : 0;
    }
  }
  return 0;
}

function metricText(metrics, label) {
  if (!Array.isArray(metrics)) return '';
  const wanted = String(label || '').toLowerCase();
  for (const metric of metrics) {
    if (Array.isArray(metric) && String(metric[0] || '').toLowerCase() === wanted) {
      return cleanSummaryText(metric[1]);
    }
    if (metric && typeof metric === 'object') {
      const key = String(metric.label || metric.key || metric.name || '').toLowerCase();
      if (key === wanted) return cleanSummaryText(metric.value);
    }
  }
  return '';
}

function cleanSummaryText(value) {
  return String(value ?? '').replace(/\s+/g, ' ').trim();
}

function rawSummaryText(value) {
  return String(value ?? '').trim();
}

function metricMarkdownText(metrics, label) {
  if (!Array.isArray(metrics)) return '';
  const wanted = String(label || '').toLowerCase();
  for (const metric of metrics) {
    if (Array.isArray(metric) && String(metric[0] || '').toLowerCase() === wanted) {
      return rawSummaryText(metric[1]);
    }
    if (metric && typeof metric === 'object') {
      const key = String(metric.label || metric.key || metric.name || '').toLowerCase();
      if (key === wanted) return rawSummaryText(metric.value);
    }
  }
  return '';
}

function normalizedVerb(tool) {
  return String(tool?.summary?.verb || '').trim().toLowerCase();
}

function normalizedToolName(tool) {
  return String(tool?.tool || '').trim().toLowerCase();
}

function summaryObject(tool, fallback) {
  const object = String(tool?.summary?.object || '').trim();
  return object || fallback;
}

function countObject(set, fallbackPrefix, index, object) {
  set.add(object || `${fallbackPrefix}:${index}`);
}

function countTranscriptOnlyTools(items) {
  const resultRows = items.filter((item) => isToolTranscriptResultMessage(item)).length;
  if (resultRows > 0) return resultRows;
  return items.filter((item) => isToolTranscriptMessage(item)).length;
}

const FILE_READERS = new Set(['file_read', 'pptx_read', 'docx_read', 'xlsx_read']);
const FILE_EDITORS = new Set(['file_edit', 'apply_patch', 'pptx_edit', 'docx_edit', 'xlsx_edit']);

function isFileToolName(name) {
  return name === 'file_write' || FILE_READERS.has(name) || FILE_EDITORS.has(name);
}

function summarizeToolItems(items) {
  const created = new Set();
  const edited = new Set();
  const read = new Set();
  let commands = 0;
  let nonFileTools = 0;
  let agents = 0;

  items.forEach((item, index) => {
    if (item?.kind === 'subagent_group') {
      agents += Math.max(1, Array.isArray(item.agents) ? item.agents.length : 0);
      return;
    }
    if (!isToolItem(item) || isTaskCompleteTool(item)) return;
    const tool = item.tool || {};
    const verb = normalizedVerb(tool);
    const name = normalizedToolName(tool);
    const object = summaryObject(tool, String(item.id || index));
    const mayDescribeFile = !name || isFileToolName(name);
    let countedAsFile = false;

    if (mayDescribeFile && verb === 'created') {
      countObject(created, 'created', index, object);
      countedAsFile = true;
    } else if (mayDescribeFile && (verb === 'wrote' || verb === 'edited' || verb === 'edit'
      || verb === 'patched' || verb === 'deleted')) {
      // patched / deleted 是 apply_patch 的动词:多文件补丁的 object 是
      // "N files",按一条"已编辑"计;单文件删除同样归入编辑。
      countObject(edited, 'edited', index, object);
      countedAsFile = true;
    } else if (mayDescribeFile && verb === 'read') {
      countObject(read, 'read', index, object);
      countedAsFile = true;
    } else if (verb === 'ran' || name === 'bash') {
      commands += 1;
    } else if (name === 'file_write') {
      const additions = metricValue(tool.summary?.metrics, '+');
      if (additions > 0 && metricValue(tool.summary?.metrics, '-') === 0) {
        countObject(created, 'created', index, object);
      } else {
        countObject(edited, 'edited', index, object);
      }
      countedAsFile = true;
    } else if (FILE_EDITORS.has(name)) {
      countObject(edited, 'edited', index, object);
      countedAsFile = true;
    } else if (FILE_READERS.has(name)) {
      countObject(read, 'read', index, object);
      countedAsFile = true;
    }

    if (!countedAsFile && !isFileToolName(name)) {
      nonFileTools += 1;
    }
  });

  if (nonFileTools === 0 && created.size === 0 && edited.size === 0 && read.size === 0 && commands === 0) {
    nonFileTools = countTranscriptOnlyTools(items);
  }

  const parts = [];
  if (created.size > 0) parts.push(`已创建 ${formatCount(created.size, 'files')}`);
  if (edited.size > 0) parts.push(`已编辑 ${formatCount(edited.size, 'files')}`);
  if (read.size > 0) parts.push(`读取 ${formatCount(read.size, 'files')}`);
  if (commands > 0) parts.push(formatCount(commands, 'commandsRun'));
  if (nonFileTools > 0) parts.push(formatCount(nonFileTools, 'toolsCalled'));
  if (agents > 0) parts.push(`调用了 ${agents} 个智能体`);
  return parts.length > 0 ? parts.join('，') : '已调用工具';
}

function hasCollapsibleToolActivity(items) {
  return items.some(isActivityBufferItem);
}

function coveredIdsForItem(item) {
  if (Array.isArray(item?.coveredItemIds)) {
    return item.coveredItemIds.filter((id) => id !== undefined && id !== null);
  }
  return item?.id !== undefined && item?.id !== null ? [item.id] : [];
}

function coveredIds(items) {
  return items.flatMap(coveredIdsForItem);
}

function collapsedId(mode, items) {
  const ids = coveredIds(items);
  const first = ids.length ? ids[0] : 'start';
  const last = ids.length ? ids[ids.length - 1] : 'end';
  return mode === 'processed'
    ? `activity:${mode}:${first}:${last}`
    : `activity:${mode}:${first}`;
}

function activitySegmentId(items, options = {}, segmentIndex = 0) {
  const liveTurnId = String(options.liveTurnId || '').trim();
  return liveTurnId
    ? `activity:turn:${liveTurnId}:${segmentIndex}`
    : collapsedId('tools', items);
}

function collapsedTimestamps(items, fallbackEndItem) {
  const stamps = items.map(itemTimestamp).filter(Boolean);
  const fallbackEnd = itemTimestamp(fallbackEndItem);
  const startTs = stamps.length ? stamps[0] : 0;
  const endTs = fallbackEnd || (stamps.length ? stamps[stamps.length - 1] : 0);
  return { startTs, endTs };
}

function formatPersistedDurationMs(durationMs) {
  if (!Number.isFinite(durationMs) || durationMs < 0) return '';
  const seconds = Math.max(0, Math.round(durationMs / 1000));
  if (seconds < 60) return `${seconds}s`;
  const minutes = Math.floor(seconds / 60);
  const rest = seconds % 60;
  return `${minutes}m ${rest}s`;
}

function persistedTurnDurationMs(items) {
  for (const item of items || []) {
    const direct = Number(item?.turnDurationMs);
    if (Number.isFinite(direct) && direct >= 0) return direct;
    const nested = Number(item?.turnTiming?.durationMs ?? item?.metadata?.turnTiming?.durationMs);
    if (Number.isFinite(nested) && nested >= 0) return nested;
  }
  return null;
}

function runningToolCount(items) {
  return items.reduce((count, item) => {
    if (isCollapsibleToolItem(item)) {
      return count + (item.tool?.isDone === true ? 0 : 1);
    }
    if (item?.kind === 'subagent_group') {
      return count + (Array.isArray(item.agents)
        ? item.agents.filter((agent) => !agent?.done).length
        : 0);
    }
    return count;
  }, 0);
}

function toolActivityLabel(item) {
  if (item?.kind === 'subagent_group') {
    const count = Array.isArray(item.agents) ? item.agents.length : 0;
    return count > 0 ? `正在运行 ${count} 个智能体` : '正在运行智能体';
  }
  const tool = item?.tool || {};
  // 工具前言优先:正在运行的工具有前言时实时标题就是那句话;跑完的工具不再
  // 沿用前言,免得模型思考下一步时活动行还挂着上一步的文案。
  const preamble = preambleOfItem(item);
  if (preamble && item.tool?.isDone !== true) return preamble.title;
  const direct = cleanSummaryText(tool.title || tool.displayOverride);
  if (direct) return direct;
  const verb = cleanSummaryText(tool.summary?.verb);
  const object = cleanSummaryText(tool.summary?.object);
  const summary = [verb, object].filter(Boolean).join(' · ');
  return summary || cleanSummaryText(tool.tool) || '正在执行工具';
}

function liveToolActivityTitle(items) {
  const runningCount = runningToolCount(items);
  if (runningCount > 1) return `正在运行 ${runningCount} 个工具`;

  const activityItems = items.filter((item) => (
    isCollapsibleToolItem(item) || item?.kind === 'subagent_group'
  ));
  if (runningCount === 1) {
    const running = [...activityItems].reverse().find((item) => (
      item?.kind === 'subagent_group'
        ? item.agents?.some((agent) => !agent?.done)
        : item.tool?.isDone !== true
    ));
    if (running) return toolActivityLabel(running);
  }

  const latest = activityItems[activityItems.length - 1];
  return latest ? toolActivityLabel(latest) : '正在处理请求';
}

function makeToolSummaryItem(items, options = {}) {
  const { startTs, endTs } = collapsedTimestamps(items);
  const live = options.live === true;
  // 工具前言只影响实时行:正在运行的工具有前言时,活动行标题就是它(并行计数与
  // 阶段文案退到 detail);落定后的汇总仍是按工具统计的模板文案。
  const preamble = live ? liveToolPreamble(items) : null;
  return {
    kind: 'activity_summary',
    mode: live ? 'live' : 'tools',
    id: options.id || collapsedId('tools', items),
    title: preamble
      ? preamble.title
      : (live ? liveToolActivityTitle(items) : summarizeToolItems(items)),
    ...(preamble ? { preamble } : {}),
    live,
    runningToolCount: runningToolCount(items),
    collapsedItems: items.slice(),
    coveredItemIds: coveredIds(items),
    ts: startTs || endTs || Date.now(),
  };
}

function makeProcessedDetailItems(items) {
  if (!Array.isArray(items) || items.length === 0) return [];
  return projectGenericTurn(items, { deferTrailingToolSummary: false });
}

function makeProcessedItem(items, endItem) {
  const { startTs, endTs } = collapsedTimestamps(items, endItem);
  const persistedDuration = persistedTurnDurationMs(items);
  const duration = persistedDuration != null
    ? formatPersistedDurationMs(persistedDuration)
    : (startTs && endTs ? formatDurationMs(endTs - startTs) : '');
  return {
    kind: 'activity_summary',
    mode: 'processed',
    id: collapsedId('processed', items),
    title: duration ? `已处理 ${duration}` : '已处理',
    collapsedItems: items.slice(),
    detailItems: makeProcessedDetailItems(items),
    coveredItemIds: coveredIds(items),
    ts: startTs || endTs || Date.now(),
  };
}

function taskCompleteSummaryText(item) {
  return cleanSummaryText(taskCompleteSummaryMarkdownText(item)) || '已完成';
}

export function taskCompleteSummaryMarkdownText(item) {
  const tool = item?.tool || {};
  const summary = tool.summary || {};
  const metricSummary = metricMarkdownText(summary.metrics, 'summary');
  if (metricSummary) return metricSummary;

  const object = rawSummaryText(summary.object);
  if (object && cleanSummaryText(object).toLowerCase() !== 'task') return object;

  // 新版 task_complete 的输出是写给模型的回执,recap 在 metadata.wrap_up 里。
  const recap = rawSummaryText(tool.metadata?.wrap_up?.recap);
  if (recap) return recap;
  if (tool.metadata?.wrap_up) return '已完成';

  const output = rawSummaryText(tool.output);
  if (output) return output;

  const title = rawSummaryText(tool.title || tool.displayOverride);
  if (title && cleanSummaryText(title).toLowerCase() !== 'task_complete') return title;

  return '已完成';
}

function makeCompletionSummaryItem(item) {
  const summary = taskCompleteSummaryMarkdownText(item);
  const titleSummary = cleanSummaryText(summary) || '已完成';
  const id = item?.id ?? (itemTimestamp(item) || 'unknown');
  return {
    kind: 'completion_summary',
    id: `completion:${id}`,
    messageId: item?.messageId || '',
    title: `总结：${titleSummary}`,
    summary,
    wrapUp: wrapUpFromTool(item?.tool),
    sourceItem: item,
    coveredItemIds: coveredIds([item]),
    ts: itemTimestamp(item) || Date.now(),
  };
}

function nearestStructuredToolIndex(indexes, fromIndex) {
  let best = -1;
  let bestDistance = Number.POSITIVE_INFINITY;
  for (const index of indexes || []) {
    const distance = Math.abs(index - fromIndex);
    if (distance < bestDistance) {
      best = index;
      bestDistance = distance;
    }
  }
  return best;
}

function nearbyNonEmptyIndex(items, fromIndex, step) {
  for (let i = fromIndex; i >= 0 && i < items.length; i += step) {
    if (isEmptyAssistantMessage(items[i])) continue;
    return i;
  }
  return -1;
}

function sameOrMissingCallId(a, b) {
  const aId = toolCallIdForItem(a);
  const bId = toolCallIdForItem(b);
  return !aId || !bId || aId === bId;
}

function collectCoveredIds(items) {
  const ids = [];
  const seen = new Set();
  for (const item of items) {
    for (const id of coveredIdsForItem(item)) {
      if (seen.has(id)) continue;
      seen.add(id);
      ids.push(id);
    }
  }
  return ids;
}

function attachCoveredItems(item, extras) {
  const coveredItemIds = collectCoveredIds([
    ...(Array.isArray(extras) ? extras : []),
    item,
  ].sort((a, b) => itemTimestamp(a) - itemTimestamp(b)));
  if (coveredItemIds.length <= coveredIdsForItem(item).length) return item;
  return { ...item, coveredItemIds };
}

function objectMetadata(item) {
  const metadata = item?.metadata;
  return metadata && typeof metadata === 'object' && !Array.isArray(metadata) ? metadata : {};
}

function compactNoticeId(item) {
  if (item?.kind !== 'msg') return '';
  const metadata = objectMetadata(item);
  if (metadata.compact_notice !== true) return '';
  return typeof metadata.compact_notice_id === 'string'
    ? metadata.compact_notice_id.trim()
    : '';
}

function collapseCompletedCompactNoticeGroups(items) {
  const groups = new Map();
  items.forEach((item, index) => {
    const id = compactNoticeId(item);
    if (!id) return;
    const group = groups.get(id) || {
      id,
      indexes: [],
      items: [],
      complete: false,
    };
    group.indexes.push(index);
    group.items.push(item);
    group.complete = group.complete
      || objectMetadata(item).compact_notice_complete === true;
    groups.set(id, group);
  });

  const replacements = new Map();
  const removed = new Set();
  for (const group of groups.values()) {
    if (!group.complete || group.indexes.length === 0) continue;
    const first = group.items[0];
    const syntheticId = `compact-notice:${group.id}`;
    replacements.set(group.indexes[0], {
      ...first,
      kind: 'msg',
      id: syntheticId,
      messageId: syntheticId,
      role: 'system',
      content: group.items.map((item) => String(item?.content ?? '')).join('\n\n'),
      contentParts: [],
      metadata: {
        ...objectMetadata(first),
        compact_notice: true,
        compact_notice_id: group.id,
        compact_notice_stage: 'complete',
        compact_notice_complete: true,
        system_notice: {
          version: 1,
          code: 'context_compacted',
          params: { entries: group.items.map(({ content, metadata }) => ({ content, metadata })) },
        },
      },
      coveredItemIds: collectCoveredIds(group.items),
      ts: itemTimestamp(first) || Date.now(),
    });
    group.indexes.forEach((index) => removed.add(index));
  }

  const out = [];
  items.forEach((item, index) => {
    if (replacements.has(index)) out.push(replacements.get(index));
    else if (!removed.has(index)) out.push(item);
  });
  return out;
}

function suppressStructuredToolWrappers(items) {
  const structuredById = new Map();
  const structuredIndexes = [];
  items.forEach((item, index) => {
    if (!isToolItem(item)) return;
    structuredIndexes.push(index);
    const id = toolCallIdForItem(item);
    if (!id) return;
    const indexes = structuredById.get(id) || [];
    indexes.push(index);
    structuredById.set(id, indexes);
  });

  const hiddenIndexes = new Set();
  const coveredExtras = new Map();
  const hideWrapperForTool = (wrapperIndex, toolIndex) => {
    if (wrapperIndex < 0 || toolIndex < 0 || hiddenIndexes.has(wrapperIndex)) return;
    hiddenIndexes.add(wrapperIndex);
    const extras = coveredExtras.get(toolIndex) || [];
    extras.push(items[wrapperIndex]);
    coveredExtras.set(toolIndex, extras);
  };

  items.forEach((item, index) => {
    if (!isToolTranscriptMessage(item)) return;
    const id = toolCallIdForItem(item);
    if (!id || !structuredById.has(id)) return;
    hideWrapperForTool(index, nearestStructuredToolIndex(structuredById.get(id), index));
  });

  items.forEach((item, index) => {
    if (!isToolItem(item)) return;

    const previousIndex = nearbyNonEmptyIndex(items, index - 1, -1);
    const previous = previousIndex >= 0 ? items[previousIndex] : null;
    if (
      isToolCallTranscriptMessage(previous)
      && !toolCallIdForItem(previous)
      && sameOrMissingCallId(previous, item)
    ) {
      hideWrapperForTool(previousIndex, index);
    }

    const nextIndex = nearbyNonEmptyIndex(items, index + 1, 1);
    const next = nextIndex >= 0 ? items[nextIndex] : null;
    if (
      isToolTranscriptResultMessage(next)
      && !toolCallIdForItem(next)
      && sameOrMissingCallId(item, next)
    ) {
      hideWrapperForTool(nextIndex, index);
    }
  });

  const claimStructuredTool = (usedIndexes, name) => {
    const wanted = String(name || '').trim().toLowerCase();
    const fallback = [];
    for (const index of structuredIndexes) {
      if (usedIndexes.has(index)) continue;
      const toolName = normalizedToolName(items[index]?.tool);
      if (wanted && toolName === wanted) return index;
      if (!wanted || !toolName) fallback.push(index);
    }
    return fallback.length > 0 ? fallback[0] : -1;
  };

  if (structuredIndexes.length > 0) {
    const usedCallTools = new Set();
    const matchedCallTools = [];
    items.forEach((item, index) => {
      if (!isToolCallTranscriptMessage(item) || toolCallIdForItem(item)) return;
      const toolIndex = claimStructuredTool(usedCallTools, transcriptToolName(item));
      if (toolIndex < 0) return;
      usedCallTools.add(toolIndex);
      matchedCallTools.push(toolIndex);
      hideWrapperForTool(index, toolIndex);
    });

    let resultOrdinal = 0;
    items.forEach((item, index) => {
      if (!isToolTranscriptResultMessage(item) || toolCallIdForItem(item)) return;
      if (resultOrdinal >= matchedCallTools.length) return;
      hideWrapperForTool(index, matchedCallTools[resultOrdinal]);
      resultOrdinal += 1;
    });
  }

  if (hiddenIndexes.size === 0 && coveredExtras.size === 0) return items;

  return items
    .map((item, index) => {
      if (hiddenIndexes.has(index)) return null;
      const extras = coveredExtras.get(index);
      if (!extras) return item;
      const call = extras.find(isToolCallTranscriptMessage);
      const invocation = call ? parseLegacyToolCall(call.content, transcriptToolName(call)) : null;
      // 历史结构化结果没有 args，配对后恢复工具身份和参数，再移除调用包装。
      // 已有实时参数优先，且不修改原始消息或其它工具的专用展示。
      const restored = invocation
        ? { ...item, tool: {
            ...item.tool,
            tool: item.tool.tool || invocation.toolName,
            args: item.tool.args ?? (invocation.malformed ? null : invocation.args),
          } }
        : item;
      return attachCoveredItems(restored, extras);
    })
    .filter(Boolean);
}

function missingToolRequestText() {
  return '请求未记录（旧记录未保存工具调用参数）';
}

function missingToolResultText() {
  return '结果未记录（旧记录未保存工具返回内容）';
}

function legacyRequestText(call, result) {
  const content = String(call?.content || '').trim();
  if (content) return content;
  const name = transcriptToolName(result);
  const missingText = missingToolRequestText();
  return name ? `[Tool: ${name}] ${missingText}` : missingText;
}

function legacyResultText(result) {
  if (!result) return missingToolResultText();
  const content = String(result?.content || '').trim();
  return content || '空内容';
}

function legacyInvocationContent(call, result) {
  return [
    '工具调用',
    legacyRequestText(call, result),
    '',
    '工具返回',
    legacyResultText(result),
  ].join('\n');
}

function makeLegacyInvocationItem(call, result, betweenItems) {
  const coveredItems = [call, ...(betweenItems || []), result].filter(Boolean);
  const fallbackName = transcriptToolName(call) || transcriptToolName(result);
  const invocation = parseLegacyToolCall(call?.content, fallbackName);
  const toolName = invocation.toolName || fallbackName;
  const summary = call
    ? invocation.summary
    : fallbackToolSummary(toolName, null);
  const metadata = {
    ...objectMetadata(result),
    legacy_tool_invocation: true,
    legacy_arguments_malformed: invocation.malformed,
  };
  const toolCallId = toolCallIdForItem(call) || toolCallIdForItem(result);
  const toolIndex = call?.toolIndex ?? call?.tool_index
    ?? result?.toolIndex ?? result?.tool_index ?? null;
  const ts = itemTimestamp(call) || itemTimestamp(result);
  return {
    kind: 'tool',
    id: result?.id ?? call?.id ?? `legacy-tool-${toolCallId || ts || 'unknown'}`,
    messageId: result?.messageId || call?.messageId || '',
    coveredItemIds: collectCoveredIds(coveredItems),
    ts,
    tool: {
      isTaskComplete: false,
      isDone: true,
      success: result ? inferLegacyToolSuccess(result) : true,
      tool: toolName,
      toolCallId,
      toolIndex,
      args: invocation.args,
      startedAtMs: ts,
      displayOverride: '',
      title: summary.object || summary.verb,
      tailLines: [],
      currentPartial: '',
      totalLines: 0,
      totalBytes: 0,
      elapsed: 0,
      summary,
      output: legacyInvocationContent(call, result),
      ...(!invocation.malformed
        ? { resultOutput: legacyResultText(result) } : {}),
      hunks: [],
      attachments: [],
      metadata,
      askUserQuestionResult: null,
    },
  };
}

function coalesceAdjacentLegacyWrappers(items) {
  const out = [];
  for (let i = 0; i < items.length; i += 1) {
    const item = items[i];
    if (!isToolCallTranscriptMessage(item) || isTaskCompleteToolCallMessage(item)) {
      out.push(item);
      continue;
    }

    const betweenItems = [];
    let resultIndex = i + 1;
    while (resultIndex < items.length && isEmptyAssistantMessage(items[resultIndex])) {
      betweenItems.push(items[resultIndex]);
      resultIndex += 1;
    }

    const result = items[resultIndex];
    if (
      resultIndex < items.length
      && isToolTranscriptResultMessage(result)
      && sameOrMissingCallId(item, result)
    ) {
      out.push(makeLegacyInvocationItem(item, result, betweenItems));
      i = resultIndex;
      continue;
    }

    out.push(item);
  }
  return out;
}

function coalesceIdMatchedLegacyWrappers(items) {
  const resultIndexesById = new Map();
  items.forEach((item, index) => {
    if (!isToolTranscriptResultMessage(item)) return;
    const id = toolCallIdForItem(item);
    if (!id) return;
    const indexes = resultIndexesById.get(id) || [];
    indexes.push(index);
    resultIndexesById.set(id, indexes);
  });
  if (resultIndexesById.size === 0) return items;

  const usedResultIndexes = new Set();
  const out = [];
  for (let i = 0; i < items.length; i += 1) {
    if (usedResultIndexes.has(i)) continue;
    const item = items[i];
    if (!isToolCallTranscriptMessage(item) || isTaskCompleteToolCallMessage(item)) {
      out.push(item);
      continue;
    }

    const id = toolCallIdForItem(item);
    if (!id) {
      out.push(item);
      continue;
    }

    const resultIndex = (resultIndexesById.get(id) || []).find((index) => index > i && !usedResultIndexes.has(index));
    if (resultIndex == null) {
      out.push(item);
      continue;
    }

    out.push(makeLegacyInvocationItem(item, items[resultIndex], []));
    usedResultIndexes.add(resultIndex);
  }
  return out;
}

function coalesceResultOnlyLegacyWrappers(items) {
  return items.map((item) => {
    if (!isToolTranscriptResultMessage(item)) return item;
    return makeLegacyInvocationItem(null, item, []);
  });
}

function coalesceCallOnlyLegacyWrappers(items) {
  return items.map((item) => {
    if (!isToolCallTranscriptMessage(item)) return item;
    if (isTaskCompleteToolCallMessage(item)) return item;
    return makeLegacyInvocationItem(item, null, []);
  });
}

export function normalizeToolInvocationItems(items) {
  if (!Array.isArray(items) || items.length === 0) return [];
  return coalesceCallOnlyLegacyWrappers(
    coalesceResultOnlyLegacyWrappers(
      coalesceAdjacentLegacyWrappers(
        coalesceIdMatchedLegacyWrappers(suppressStructuredToolWrappers(items)),
      ),
    ),
  );
}

function isFinalCollapseSkippable(item) {
  return isEmptyAssistantMessage(item)
    || isToolTranscriptMessage(item)
    || isTaskCompleteToolCallMessage(item);
}

function findLastSignificantIndex(items) {
  for (let i = items.length - 1; i >= 0; i -= 1) {
    if (isFinalCollapseSkippable(items[i])) continue;
    return i;
  }
  return -1;
}

function findPreviousSignificantIndex(items, beforeIndex) {
  for (let i = beforeIndex - 1; i >= 0; i -= 1) {
    if (isFinalCollapseSkippable(items[i])) continue;
    return i;
  }
  return -1;
}

function preservedTurnPrefix(items) {
  return items.filter((item) => isUserMessage(item));
}

function appendProcessedItems(out, items, endItem) {
  const processed = [];
  let summaryIndex = -1;
  const flushProcessed = () => {
    if (summaryIndex < 0) return;
    out[summaryIndex] = makeProcessedItem(processed, endItem);
    processed.length = 0;
    summaryIndex = -1;
  };

  for (const item of items) {
    if (isProcessedActivityItem(item)) {
      if (summaryIndex < 0) {
        summaryIndex = out.length;
        out.push(null);
      }
      processed.push(item);
    } else {
      // 问答卡片与跨 agent 通知保留为独立行,但不切断已处理活动。
      // 摘要锚定首个活动,避免每次提问或通知都重复显示整回合耗时。
      const interAgentNotice = item?.kind === 'msg' && item.role === 'system'
        && (interAgentEnvelope(item.metadata) !== null || backgroundTaskNotice(item.metadata) !== null);
      if (!interAgentNotice && !isAskUserQuestionTool(item)) flushProcessed();
      out.push(item);
    }
  }

  flushProcessed();
}

function appendFinalProcessedItems(out, items, beforeIndex, endItem) {
  const activityItems = items.slice(0, beforeIndex).filter((item) => (
    !isUserMessage(item)
    && !isEmptyAssistantMessage(item)
    && !isTaskCompleteTool(item)
    && !isTaskCompleteToolCallMessage(item)
  ));
  appendProcessedItems(out, activityItems, endItem);
}

function projectFinalCollapsedTurn(items, options = {}) {
  const lastIndex = findLastSignificantIndex(items);
  if (lastIndex < 0) return null;

  const last = items[lastIndex];
  if (isSuccessfulTaskComplete(last)) {
    const out = preservedTurnPrefix(items);
    const previousIndex = findPreviousSignificantIndex(items, lastIndex);
    const previous = previousIndex >= 0 ? items[previousIndex] : null;
    if (assistantHasText(previous)) {
      appendFinalProcessedItems(out, items, previousIndex, last);
      out.push(previous);
    } else {
      appendFinalProcessedItems(out, items, lastIndex, last);
    }
    out.push(makeCompletionSummaryItem(last));
    return out;
  }

  if (!options.deferTrailingToolSummary && assistantHasText(last) && !isStreamingAssistant(last)) {
    const out = preservedTurnPrefix(items);
    appendFinalProcessedItems(out, items, lastIndex, last);
    out.push(last);
    return out;
  }

  return null;
}

function flushToolBuffer(out, buffer, { live = false, id = '' } = {}) {
  if (buffer.length === 0) return false;
  if (hasCollapsibleToolActivity(buffer)) {
    out.push(makeToolSummaryItem(buffer, { live, id }));
  } else {
    out.push(...buffer);
  }
  buffer.length = 0;
  return true;
}

function projectGenericTurn(items, options = {}) {
  const out = [];
  const tools = [];
  let suppressTaskCompleteResult = false;
  let activitySegmentIndex = 0;
  let reachedTerminalTool = false;

  const flushActivity = ({ live = false } = {}) => {
    if (tools.length === 0) return false;
    const id = activitySegmentId(tools, options, activitySegmentIndex);
    const flushed = flushToolBuffer(out, tools, { live, id });
    if (flushed) activitySegmentIndex += 1;
    return flushed;
  };

  for (const item of items) {
    if (suppressTaskCompleteResult) {
      if (isToolTranscriptResultMessage(item) || isEmptyAssistantMessage(item)) {
        if (isToolTranscriptResultMessage(item)) suppressTaskCompleteResult = false;
        continue;
      }
      suppressTaskCompleteResult = false;
    }

    if (isTaskCompleteToolCallMessage(item)) {
      continue;
    }

    if (isTaskCompleteTool(item)) {
      flushActivity();
      out.push(makeCompletionSummaryItem(item));
      suppressTaskCompleteResult = true;
      reachedTerminalTool = true;
      continue;
    }

    if (options.messageAutoCollapse !== false && isActivityBufferItem(item)) {
      tools.push(item);
      continue;
    }

    flushActivity();
    out.push(item);
  }

  const flushedTrailingActivity = flushActivity({ live: !!options.deferTrailingToolSummary });
  if (
    !flushedTrailingActivity
    && !reachedTerminalTool
    && options.ensureLiveActivity
    && options.deferTrailingToolSummary
  ) {
    out.push(makeToolSummaryItem([], {
      live: true,
      id: activitySegmentId([], options, activitySegmentIndex),
    }));
  }
  return out;
}

function findFinalAssistantIndexBeforeTask(items, taskIndex) {
  for (let i = taskIndex - 1; i >= 0; i -= 1) {
    const item = items[i];
    if (isEmptyAssistantMessage(item) || isToolTranscriptMessage(item)) continue;
    if (assistantHasText(item) && !item.streaming) return i;
    return -1;
  }
  return -1;
}

function projectCompletionTurn(items, options = {}) {
  const taskIndex = items.findIndex(isSuccessfulTaskComplete);
  if (taskIndex < 0) return projectGenericTurn(items, options);

  const finalAssistantIndex = findFinalAssistantIndexBeforeTask(items, taskIndex);
  if (finalAssistantIndex < 0) return projectGenericTurn(items, options);

  const out = [];
  appendProcessedItems(out, items.slice(0, finalAssistantIndex), items[taskIndex]);
  out.push(items[finalAssistantIndex]);

  const tools = [];
  let suppressTaskCompleteResult = false;
  let reachedTerminalTool = false;
  for (let i = finalAssistantIndex + 1; i < items.length; i += 1) {
    const item = items[i];
    if (suppressTaskCompleteResult) {
      if (isToolTranscriptResultMessage(item) || isEmptyAssistantMessage(item)) {
        if (isToolTranscriptResultMessage(item)) suppressTaskCompleteResult = false;
        continue;
      }
      suppressTaskCompleteResult = false;
    }

    if (isTaskCompleteToolCallMessage(item)) {
      continue;
    }

    if (isTaskCompleteTool(item)) {
      flushToolBuffer(out, tools);
      out.push(makeCompletionSummaryItem(item));
      suppressTaskCompleteResult = true;
      reachedTerminalTool = true;
      continue;
    }
    if (isActivityBufferItem(item)) {
      tools.push(item);
      continue;
    }
    flushToolBuffer(out, tools);
    out.push(item);
  }
  const flushedTrailingActivity = flushToolBuffer(out, tools, {
    live: !!options.deferTrailingToolSummary,
  });
  if (
    !flushedTrailingActivity
    && !reachedTerminalTool
    && options.ensureLiveActivity
    && options.deferTrailingToolSummary
  ) {
    out.push(makeToolSummaryItem([], {
      live: true,
      id: activitySegmentId([], options, 0),
    }));
  }

  return out;
}

// ── 子代理调用分组(spawn_subagent / wait_subagent) ──────────────────
//
// 把同一活动段里的子代理工具项合并成一个 subagent_group 详情项。它会进入
// 外层稳定 activity_summary(不提到顶层,实时段的行 key 才不会在同段再来工具时换掉)。
// 外层只包着这一个分组时,展开外层直接列出智能体(soleSubagentGroupOfActivity);
// 混合段(还有别的工具)展开后才是可继续展开的「调用了 N 个智能体」一行。
//
// 关键:按子会话 id(subagent_session_id)去重 —— fan-out 场景里
// spawn A/B/C + wait A/B/C 共 6 个工具项只对应 3 个子会话。wait_subagent
// 作为管道细节被折叠进来,不单独展示。

const SUBAGENT_TOOL_NAMES = new Set(['spawn_subagent', 'wait_subagent']);

function subagentSessionIdOfItem(item) {
  const tool = item?.tool || {};
  const fromMeta = tool.metadata && typeof tool.metadata === 'object'
    ? tool.metadata.subagent_session_id
    : '';
  const fromArgs = tool.args && typeof tool.args === 'object'
    ? tool.args.session_id
    : '';
  return String(fromMeta || fromArgs || '').trim();
}

// 识别子代理工具项。工具名兜底给实时事件(tool_start/tool_end 带 tool 名);
// metadata.subagent_session_id 兜底给 reload —— 持久化的 tool_result 消息不带
// 工具名字段(重建出 tool.tool=''),但子会话 id 一直落在 metadata 里。
function isSubagentToolItem(item) {
  if (!isToolItem(item)) return false;
  if (SUBAGENT_TOOL_NAMES.has(normalizedToolName(item.tool))) return true;
  return !!subagentSessionIdOfItem(item);
}

function subagentPromptOfItem(item) {
  const tool = item?.tool || {};
  const fromArgs = tool.args && typeof tool.args === 'object' ? tool.args.prompt : '';
  const fromSummary = tool.summary?.object;
  return String(fromArgs || fromSummary || tool.displayOverride || '').trim();
}

function makeSubagentGroupItem(run) {
  const agents = [];
  const seenBySession = new Map();
  run.forEach((item) => {
    const sessionId = subagentSessionIdOfItem(item);
    const prompt = subagentPromptOfItem(item);
    const done = item.tool?.isDone === true;
    if (sessionId && seenBySession.has(sessionId)) {
      const agent = agents[seenBySession.get(sessionId)];
      if (prompt && !agent.prompt) agent.prompt = prompt;
      if (done) agent.done = true;
      return;
    }
    const agent = { sessionId, prompt, itemId: item.id, done };
    if (sessionId) seenBySession.set(sessionId, agents.length);
    agents.push(agent);
  });
  const stamps = run.map(itemTimestamp).filter(Boolean);
  return {
    kind: 'subagent_group',
    id: collapsedId('subagents', run),
    agents,
    coveredItemIds: coveredIds(run),
    ts: stamps.length ? stamps[0] : Date.now(),
  };
}

// 工具汇总行(实时的「正在运行 N 个智能体」或落定的「调用了 N 个智能体」)里除了一个子代理
// 分组,只剩画出来为空的助手消息(带工具调用、没有正文,嵌套渲染时被隐藏)时返回那个分组,
// 否则返回 null。渲染层据此展开外层就直接列智能体,不在里面再画一行同样的「调用了 N 个
// 智能体」让人再点一次。「已处理」不算:它的标题是耗时,里面那行汇总会自己拍平。
export function soleSubagentGroupOfActivity(item) {
  if (item?.kind !== 'activity_summary' || item.mode === 'processed') return null;
  const details = item.detailItems || item.collapsedItems;
  if (!Array.isArray(details)) return null;
  let group = null;
  for (const detail of details) {
    if (isEmptyAssistantMessage(detail)) continue;
    if (detail?.kind !== 'subagent_group' || group) return null;
    group = detail;
  }
  return group && Array.isArray(group.agents) && group.agents.length > 0 ? group : null;
}

function groupSubagentToolsInSegment(items) {
  if (!Array.isArray(items) || items.length === 0) return items;
  const subagentIndices = [];
  items.forEach((item, i) => { if (isSubagentToolItem(item)) subagentIndices.push(i); });
  if (subagentIndices.length === 0) return items;

  const subagentItems = subagentIndices.map((i) => items[i]);
  // 全部还没拿到任一子会话 id(如唯一一次 spawn 仍在运行 / 失败)→ 不分组,
  // 原样渲染,避免出现「调用了 0 个智能体」;等 id 就绪后再分组。
  if (!subagentItems.some((it) => subagentSessionIdOfItem(it))) return items;

  const groupItem = makeSubagentGroupItem(subagentItems);
  const firstIndex = subagentIndices[0];
  const removed = new Set(subagentIndices);
  const out = [];
  items.forEach((item, i) => {
    if (i === firstIndex) out.push(groupItem);
    else if (!removed.has(i)) out.push(item);
  });
  return out;
}

// assistant 可见文本是活动段边界。边界前后的子代理调用不能被重新并到同一行，
// 否则已经稳定下来的上一段会在后续工具到达时再次换 key/换内容。
function groupSubagentTools(items) {
  if (!Array.isArray(items) || items.length === 0) return items;
  const out = [];
  let segment = [];
  const flushSegment = () => {
    if (segment.length > 0) out.push(...groupSubagentToolsInSegment(segment));
    segment = [];
  };

  for (const item of items) {
    if (isActivityBufferItem(item) || isSubagentToolItem(item)) {
      segment.push(item);
      continue;
    }
    flushSegment();
    out.push(item);
  }
  flushSegment();
  return out;
}

// ── 图像工具分组(不被活动折叠吞掉) ──────────────────────
//
// 一个回合里连续调 7 个工具、第 4 个产出图片时,旧行为把 7 个全塞进同一条
// activity_summary,图片要展开两级才看得到。现在把「结果带图片附件」的工具
// 项在分桶之前就抽成独立的 media_group 顶层项:1-3 先 flush 成折叠行,图像行
// 常驻(默认展开、用户可收起),5-7 重开一段。
//
// 判定是数据驱动的(只看 tool.attachments 里有没有可渲染的 image),所以
// show_image / 浏览器截图 / MCP 返回图 / 读图的 file_read 全都自动命中,新增
// 产图工具不用改这里。media_group 不属于任何分桶谓词(isActivityBufferItem /
// isProcessedActivityItem 对它均为 false),因此四条折叠路径——实时段、完成回合、
// 历史「已处理 Xs」、嵌套详情——都会自然把它当成段落断点推到顶层。

const MEDIA_GROUP_KIND = 'media_group';

function attachmentPreviewUrl(attachment) {
  return String(
    attachment?.blob_url || attachment?.preview_url || attachment?.url || '',
  ).trim();
}

// 只有真能画出来的图才值得从折叠里提出来 —— 没有 URL 的附件提出来只会
// 是一条空行,那种情况继续留在折叠摘要里。
export function renderableImageAttachments(item) {
  if (!isToolItem(item)) return [];
  if (isTaskCompleteTool(item) || isAskUserQuestionTool(item)) return [];
  return normalizeAttachmentList(item.tool?.attachments)
    .filter((attachment) => isImageAttachment(attachment) && attachmentPreviewUrl(attachment));
}

function isMediaToolItem(item) {
  return renderableImageAttachments(item).length > 0;
}

// 历史行优先用持久化 messageId 做 key:用户手动收起后发生 transcript_replace
// 时,reducer 会重发 item id,只用 item id 会把已收起的行又弹开。
// 还要带上 tool call id:工具结果没有时间戳,messageId 只剩正文的哈希,同一张图读两次
// 就是同一个值。两行 key 相同时 React 会把前一行漏在页面上,从那行点开的图片层再也
// 关不掉(scripts/test-image-preview-duplicates.mjs)。
function mediaGroupId(items) {
  const messageId = String(items[0]?.messageId || '').trim();
  const callId = String(items[0]?.tool?.toolCallId || '').trim();
  if (messageId) return `media:message:${messageId}${callId ? `:${callId}` : ''}`;
  const ids = coveredIds(items);
  return `media:item:${ids.length ? ids[0] : 'start'}`;
}

function makeMediaGroupItem(items) {
  const attachments = items.flatMap(renderableImageAttachments);
  const { startTs, endTs } = collapsedTimestamps(items);
  return {
    kind: MEDIA_GROUP_KIND,
    id: mediaGroupId(items),
    title: `已查看 ${attachments.length} 张图像`,
    attachments,
    imageCount: attachments.length,
    collapsedItems: items.slice(),
    coveredItemIds: coveredIds(items),
    ts: startTs || endTs || Date.now(),
  };
}

// 只合并严格相邻的图像工具(并行截图、连续读图就是这个形态);中间隔了
// 任何其它项就分成两行,避免把时间上隔得很远的两张图拼成一行。
function groupMediaTools(items) {
  if (!Array.isArray(items) || items.length === 0) return items;
  const out = [];
  let run = [];
  const flushRun = () => {
    if (run.length === 0) return;
    out.push(makeMediaGroupItem(run));
    run = [];
  };

  for (const item of items) {
    if (isMediaToolItem(item)) {
      run.push(item);
      continue;
    }
    flushRun();
    out.push(item);
  }
  flushRun();
  return out;
}

function projectTurn(items, options = {}) {
  if (!Array.isArray(items) || items.length === 0) return [];
  const normalized = normalizeToolInvocationItems(items);
  const visibleItems = typeof options.filterNormalizedItem === 'function'
    ? normalized.filter(options.filterNormalizedItem)
    : normalized;
  const normalizedItems = groupMediaTools(
    groupSubagentTools(visibleItems),
  );
  if (options.messageAutoCollapse === false) {
    return projectGenericTurn(normalizedItems, options);
  }
  const finalCollapsed = projectFinalCollapsedTurn(normalizedItems, options);
  if (finalCollapsed) return finalCollapsed;
  return projectCompletionTurn(normalizedItems, options);
}

function isBackgroundNoticeRow(item) {
  return item?.kind === 'msg' && item.role === 'system' && backgroundTaskNotice(item.metadata) !== null;
}

// 后台任务通知在会话空闲时会唤醒一个新回合。前一回合已经收尾(task_complete 成功,
// 或最后是助手正文)时,通知行开始新回合,前一回合照常折叠并保留它的总结;
// 回合进行中在模型边界插入的通知(前面是工具结果)不切分回合。
function turnHasEnded(turn) {
  for (let i = turn.length - 1; i >= 0; i -= 1) {
    const item = turn[i];
    if (isFinalCollapseSkippable(item)) continue;
    if (item?.kind === 'msg' && item.role === 'system' && !isBackgroundNoticeRow(item)) continue;
    return isSuccessfulTaskComplete(item) || (assistantHasText(item) && !isStreamingAssistant(item));
  }
  return false;
}

// 「展示思考过程」(web_ui.show_thinking):一个回合的思考汇成一个区域,放在用户消息后面。
// 思考挂在条目的 reasoning 上(lib/sessionTranscript.js),这里按回合原始条目的顺序收集,
// 所以折叠、分组、去掉工具伪行都不影响它;正在进行的这一步还没挂上的部分由调用方经
// pendingReasoning 传进来,只接到最后一个回合。没有思考文本的回合不画。
function turnReasoningSegments(turn, pendingReasoning = '') {
  const segments = [];
  for (const item of turn) {
    const text = typeof item?.reasoning === 'string' ? item.reasoning.trim() : '';
    if (text) segments.push(text);
  }
  const pending = String(pendingReasoning || '').trim();
  if (pending) segments.push(pending);
  return segments;
}

function withReasoningBlock(projected, turn, { live = false, pendingReasoning = '' } = {}) {
  const segments = turnReasoningSegments(turn, live ? pendingReasoning : '');
  if (segments.length === 0) return projected;
  const anchor = turn.find(isUserMessage) || turn[0];
  const block = {
    kind: 'reasoning_block',
    id: `reasoning:${anchor?.id ?? ''}`,
    segments,
    live,
    thinking: live && String(pendingReasoning || '').trim().length > 0,
  };
  let at = 0;
  while (at < projected.length && isUserMessage(projected[at])) at += 1;
  return [...projected.slice(0, at), block, ...projected.slice(at)];
}

export function projectCollapsedTranscriptItems(items, options = {}) {
  const raw = Array.isArray(items) ? items : [];
  const source = collapseCompletedCompactNoticeGroups(mergeLegacyGoalNotices(raw));
  if (source.length === 0) {
    return options.ensureLiveActivity && options.deferTrailingToolSummary
      ? [makeToolSummaryItem([], {
          live: true,
          id: activitySegmentId([], options, 0),
        })]
      : [];
  }

  const out = [];
  let turn = [];

  const flushTurn = (turnOptions = {}) => {
    if (turn.length > 0) {
      // 后台任务通知(「后台命令已完成」等)只用来切分被它唤醒的新回合,不画进对话:
      // 结果在摘要面板和详情栏的后台任务里看。刚被唤醒、还没有别的内容的回合只留实时活动行。
      const visible = turn.filter((item) => !isBackgroundNoticeRow(item));
      if (visible.length > 0) {
        const projected = projectTurn(visible, {
          ...turnOptions,
          filterNormalizedItem: options.filterNormalizedItem,
          messageAutoCollapse: options.messageAutoCollapse,
        });
        out.push(...(options.showThinking === true
          ? withReasoningBlock(projected, visible, {
              live: !!turnOptions.deferTrailingToolSummary,
              pendingReasoning: turnOptions.pendingReasoning,
            })
          : projected));
      } else if (turnOptions.ensureLiveActivity && turnOptions.deferTrailingToolSummary) {
        out.push(makeToolSummaryItem([], { live: true, id: activitySegmentId([], options, out.length) }));
      }
      turn = [];
    }
  };

  for (const item of source) {
    if (isUserMessage(item) || (isBackgroundNoticeRow(item) && turnHasEnded(turn))) {
      flushTurn({ deferTrailingToolSummary: false });
      turn.push(item);
    } else {
      turn.push(item);
    }
  }
  flushTurn({
    deferTrailingToolSummary: !!options.deferTrailingToolSummary,
    ensureLiveActivity: !!options.ensureLiveActivity,
    liveTurnId: options.liveTurnId,
    pendingReasoning: options.pendingReasoning,
  });

  return out;
}

export const __test__ = {
  isCompletedCollapsibleTool,
  isEmptyAssistantMessage,
  isToolTranscriptMessage,
  isTaskCompleteTool,
  isSuccessfulTaskComplete,
  normalizeToolInvocationItems,
  summarizeToolItems,
  formatDurationMs,
  taskCompleteSummaryText,
  isSubagentToolItem,
  groupSubagentTools,
  groupMediaTools,
  isMediaToolItem,
  collapseCompletedCompactNoticeGroups,
  preambleOfItem,
  liveToolPreamble,
};
