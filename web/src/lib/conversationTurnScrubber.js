import { compactOneLinePreview } from './compactMessagePreview.js';
import { completionSummaryMarkdown } from './taskCompleteSummary.js';
import { stripTextPreambleTags } from './toolPreamble.js';

export const MIN_CONVERSATION_TURN_SCRUBBER_TURNS = 5;
export const MAX_CONVERSATION_TURN_SCRUBBER_MARKERS = 20;

export function runningAnswerPreview() {
  return '正在回答...';
}

function emptyAnswerPreview() {
  return '暂无回答';
}

function attachmentQuestionPreview() {
  return '附件消息';
}

function compactPreview(value, limit, fallback) {
  const text = String(value ?? '').trim();
  if (!text) return fallback;
  return compactOneLinePreview(text, limit);
}

function questionText(item) {
  const displayText = item?.metadata?.display_text;
  if (typeof displayText === 'string' && displayText.trim()) {
    return displayText;
  }
  if (typeof item?.content === 'string' && item.content.trim()) {
    return item.content;
  }
  if (Array.isArray(item?.contentParts) && item.contentParts.length > 0) {
    return attachmentQuestionPreview();
  }
  return '';
}

function stableTurnId(item, index) {
  return String(item?.id || item?.messageId || `conversation-turn-${index}`);
}

function itemPosition(item) {
  return item?.messagePosition == null ? '' : String(item.messagePosition);
}

const QUESTION_PREVIEW_LIMIT = 120;
const ANSWER_PREVIEW_LIMIT = 240;

// 已加载的提问是哪些:往前翻页、编辑重发、整页重载都会变,流式输出不会变。
// 圆点只在它变化时重算,不跟着每个 token 走。
export function conversationTurnsKey(items) {
  if (!Array.isArray(items)) return '';
  let first = '';
  let last = '';
  let count = 0;
  items.forEach((item, index) => {
    if (item?.kind !== 'msg' || item.role !== 'user') return;
    last = String(item.messageId || item.id || index);
    if (count === 0) first = last;
    count += 1;
  });
  return count === 0 ? '' : `${count}:${first}:${last}`;
}

// 已加载的记录从文件的哪个位置开始;一条带位置的都没有时为空串。
export function firstLoadedHistoryPosition(items) {
  if (!Array.isArray(items)) return '';
  return itemPosition(items.find((item) => itemPosition(item)));
}

export function buildConversationTurnPreviews(
  items,
  {
    busy = false,
    questionLimit = QUESTION_PREVIEW_LIMIT,
    answerLimit = ANSWER_PREVIEW_LIMIT,
  } = {},
) {
  if (!Array.isArray(items) || items.length === 0) return [];

  const turns = [];
  let currentTurn = null;

  items.forEach((item, itemIndex) => {
    if (item?.kind === 'msg' && item.role === 'user') {
      currentTurn = {
        itemId: stableTurnId(item, itemIndex),
        messageId: String(item.messageId || ''),
        position: itemPosition(item),
        messageOrdinal: turns.length + 1,
        question: compactPreview(
          questionText(item),
          questionLimit,
          attachmentQuestionPreview(),
        ),
        assistantAnswer: '',
        completionAnswer: '',
      };
      turns.push(currentTurn);
      return;
    }

    if (!currentTurn) return;
    if (item?.kind === 'msg' && item.role === 'assistant') {
      const answer = compactPreview(item.content, answerLimit, '');
      if (answer && item.streaming !== true) {
        currentTurn.assistantAnswer = answer;
      }
      return;
    }
    if (item?.kind === 'completion_summary') {
      currentTurn.completionAnswer = compactPreview(
        completionSummaryMarkdown(item, ''),
        answerLimit,
        '',
      );
    }
  });

  return turns.map((turn, index) => {
    const isRunningTurn = busy && index === turns.length - 1;
    return {
      itemId: turn.itemId,
      messageId: turn.messageId,
      position: turn.position,
      messageOrdinal: turn.messageOrdinal,
      question: turn.question,
      answer: turn.completionAnswer
        || turn.assistantAnswer
        || (isRunningTurn ? runningAnswerPreview() : emptyAnswerPreview()),
      running: isRunningTurn && !turn.completionAnswer && !turn.assistantAnswer,
    };
  });
}

// GET /api/sessions/:id/turns 的响应;旧版 daemon 没有这个接口,形状不对就当没有。
export function normalizeConversationTurnIndex(data) {
  if (!data || !Array.isArray(data.turns)) return null;
  const turns = data.turns
    .filter((turn) => turn && Number.isFinite(Number(turn.message_position)) && turn.message_position !== '')
    .map((turn) => ({
      position: String(turn.message_position),
      messageId: String(turn.message_id || ''),
      question: String(turn.question || ''),
      answer: stripTextPreambleTags(String(turn.answer || '')),
    }));
  return {
    turns,
    total: Math.max(turns.length, Math.floor(Number(data.total) || 0)),
    covered: Number(data.covered_position) || 0,
  };
}

// 目录读到的位置早于已加载的第一条记录时,两者之间的提问谁都没有,得重新取。
export function conversationTurnIndexCovers(index, firstPosition) {
  if (!index) return false;
  return firstPosition === '' || index.covered >= Number(firstPosition);
}

// 把目录里还没加载的提问补到已加载的前面。以已加载的第一条记录为界,界内一律用
// 已加载的(回答摘要是实时的,也不会同一轮出现两次)。
export function mergeConversationTurnIndex(loadedTurns, index, firstPosition = '') {
  const loaded = Array.isArray(loadedTurns) ? loadedTurns : [];
  if (!index || index.turns.length === 0) return loaded;
  let earlier;
  if (firstPosition !== '') {
    if (!conversationTurnIndexCovers(index, firstPosition)) return loaded;
    const boundary = Number(firstPosition);
    earlier = index.turns.filter((turn) => Number(turn.position) < boundary);
  } else {
    // 重试时整份重建过的对话没有位置信息,退回按消息 id 找分界;找不到就不补。
    const at = index.turns.findIndex((turn) => (
      turn.messageId && turn.messageId === loaded[0]?.messageId
    ));
    if (at < 0) return loaded;
    earlier = index.turns.slice(0, at);
  }
  // 目录只带最近的若干轮,序号仍按整个会话算;已加载的可能比目录带的还早。
  const skipped = index.total - index.turns.length;
  const beforeIndex = loaded.filter((turn) => (
    turn.position && Number(turn.position) < Number(index.turns[0].position)
  )).length;
  const offset = Math.max(0, skipped + earlier.length - beforeIndex);
  if (offset === 0) return loaded;
  return [
    ...earlier.map((turn, at) => ({
      itemId: `history:${turn.position}`,
      messageId: turn.messageId,
      position: turn.position,
      messageOrdinal: skipped + at + 1,
      question: compactPreview(turn.question, QUESTION_PREVIEW_LIMIT, attachmentQuestionPreview()),
      answer: compactPreview(turn.answer, ANSWER_PREVIEW_LIMIT, emptyAnswerPreview()),
      running: false,
      unloaded: true,
    })),
    ...loaded.map((turn) => ({ ...turn, messageOrdinal: turn.messageOrdinal + offset })),
  ];
}

export function shouldShowConversationTurnScrubber(
  turns,
  minimumTurns = MIN_CONVERSATION_TURN_SCRUBBER_TURNS,
) {
  return Array.isArray(turns) && turns.length >= Math.max(1, Number(minimumTurns) || 1);
}

export function conversationTurnWindow(
  totalTurns,
  requestedStart = 0,
  windowSize = MAX_CONVERSATION_TURN_SCRUBBER_MARKERS,
) {
  const total = Math.max(0, Math.floor(Number(totalTurns) || 0));
  const size = Math.max(1, Math.floor(Number(windowSize) || 0));
  const visibleCount = Math.min(total, size);
  const maximumStart = Math.max(0, total - visibleCount);
  const numericStart = Number(requestedStart);
  const start = Math.min(
    maximumStart,
    Math.max(0, Math.floor(Number.isFinite(numericStart) ? numericStart : 0)),
  );
  const end = start + visibleCount;
  return {
    start,
    end,
    visibleCount,
    hasPrevious: start > 0,
    hasNext: end < total,
    paginated: total > size,
  };
}

export function conversationTurnSteppedWindowStart(
  currentStart,
  direction,
  totalTurns,
  windowSize = MAX_CONVERSATION_TURN_SCRUBBER_MARKERS,
) {
  const current = conversationTurnWindow(
    totalTurns,
    currentStart,
    windowSize,
  );
  const numericDirection = Number(direction);
  const step = Number.isFinite(numericDirection)
    ? Math.sign(numericDirection)
    : 0;
  return conversationTurnWindow(
    totalTurns,
    current.start + step,
    windowSize,
  ).start;
}

export function conversationTurnWheelDirection(deltaY, deltaX = 0) {
  const vertical = Number(deltaY);
  const horizontal = Number(deltaX);
  if (!Number.isFinite(vertical) || !Number.isFinite(horizontal)) return 0;
  const dominant = Math.abs(horizontal) > Math.abs(vertical)
    ? horizontal
    : vertical;
  return Math.sign(dominant);
}

export function conversationTurnWheelImpulse(
  deltaY,
  deltaX = 0,
  deltaMode = 0,
  pageSize = 0,
  {
    linePixels = 40,
    notchPixels = 120,
    maximumImpulse = 1.5,
  } = {},
) {
  const vertical = Number(deltaY);
  const horizontal = Number(deltaX);
  if (!Number.isFinite(vertical) || !Number.isFinite(horizontal)) return 0;

  let dominant = Math.abs(horizontal) > Math.abs(vertical)
    ? horizontal
    : vertical;
  if (dominant === 0) return 0;

  const mode = Math.floor(Number(deltaMode) || 0);
  if (mode === 1) {
    dominant *= Math.max(1, Number(linePixels) || 0);
  } else if (mode === 2) {
    dominant *= Math.max(1, Number(pageSize) || 0);
  }

  const scale = Math.max(1, Number(notchPixels) || 0);
  const limit = Math.max(0, Number(maximumImpulse) || 0);
  return Math.min(limit, Math.max(-limit, dominant / scale));
}

export function nextConversationTurnHoldInterval(
  currentInterval,
  {
    minimumInterval = 72,
    acceleration = 0.86,
  } = {},
) {
  const minimum = Math.max(0, Number(minimumInterval) || 0);
  const current = Math.max(minimum, Number(currentInterval) || 0);
  const factor = Math.min(1, Math.max(0, Number(acceleration) || 0));
  return Math.max(minimum, current * factor);
}

export function centeredConversationTurnWindowStart(
  turnIndex,
  totalTurns,
  windowSize = MAX_CONVERSATION_TURN_SCRUBBER_MARKERS,
) {
  const total = Math.max(0, Math.floor(Number(totalTurns) || 0));
  const index = Math.floor(Number(turnIndex));
  if (!Number.isFinite(index) || index < 0 || index >= total) return 0;

  const visibleCount = Math.min(
    total,
    Math.max(1, Math.floor(Number(windowSize) || 0)),
  );
  const middleOffset = Math.floor((visibleCount - 1) / 2);
  return conversationTurnWindow(
    total,
    index - middleOffset,
    windowSize,
  ).start;
}

export function conversationTurnWindowStartContainingIndex(
  currentStart,
  turnIndex,
  totalTurns,
  windowSize = MAX_CONVERSATION_TURN_SCRUBBER_MARKERS,
) {
  const current = conversationTurnWindow(
    totalTurns,
    currentStart,
    windowSize,
  );
  const index = Math.floor(Number(turnIndex));
  if (
    Number.isFinite(index)
    && index >= current.start
    && index < current.end
  ) {
    return current.start;
  }
  return centeredConversationTurnWindowStart(
    index,
    totalTurns,
    windowSize,
  );
}

export function conversationTurnMarkerLayout(
  count,
  availableHeight,
  {
    idealGap = 18,
    edgePadding = 12,
    minimumHitHeight = 12,
  } = {},
) {
  const markerCount = Math.max(0, Math.floor(Number(count) || 0));
  const height = Math.max(0, Number(availableHeight) || 0);
  if (markerCount === 0 || height === 0) return [];

  const padding = Math.min(
    Math.max(0, Number(edgePadding) || 0),
    height / 2,
  );
  if (markerCount === 1) {
    return [{
      index: 0,
      centerY: height / 2,
      zoneTop: 0,
      zoneHeight: height,
    }];
  }

  const usableHeight = Math.max(0, height - padding * 2);
  const span = Math.min(
    Math.max(0, (markerCount - 1) * Math.max(0, Number(idealGap) || 0)),
    usableHeight,
  );
  const gap = markerCount > 1 ? span / (markerCount - 1) : 0;
  const startY = (height - span) / 2;
  const centers = Array.from(
    { length: markerCount },
    (_, index) => startY + gap * index,
  );
  const hitHeight = Math.max(
    Math.max(0, Number(minimumHitHeight) || 0),
    gap || usableHeight,
  );

  return centers.map((centerY, index) => {
    const previousBoundary = index === 0
      ? centerY - hitHeight / 2
      : (centers[index - 1] + centerY) / 2;
    const nextBoundary = index === markerCount - 1
      ? centerY + hitHeight / 2
      : (centerY + centers[index + 1]) / 2;
    const zoneTop = Math.max(0, previousBoundary);
    const zoneBottom = Math.min(height, nextBoundary);
    return {
      index,
      centerY,
      zoneTop,
      zoneHeight: Math.max(1, zoneBottom - zoneTop),
    };
  });
}

export function conversationTurnPageControlTop(
  markerCenterY,
  direction,
  availableHeight,
  {
    controlSize = 20,
    centerOffset = 28,
  } = {},
) {
  const height = Math.max(0, Number(availableHeight) || 0);
  const markerCenter = Number(markerCenterY);
  const directionValue = Number(direction);
  if (
    height === 0
    || !Number.isFinite(markerCenter)
    || !Number.isFinite(directionValue)
    || directionValue === 0
  ) {
    return 0;
  }

  const size = Math.min(
    height,
    Math.max(0, Number(controlSize) || 0),
  );
  const offset = Math.max(0, Number(centerOffset) || 0);
  const controlCenter = markerCenter
    + (directionValue < 0 ? -offset : offset);
  return Math.min(
    Math.max(0, controlCenter - size / 2),
    Math.max(0, height - size),
  );
}

export function nearestConversationTurnIndex(
  pointerY,
  layout,
  maximumDistance = Number.POSITIVE_INFINITY,
) {
  if (!Array.isArray(layout) || layout.length === 0) return -1;
  const y = Number(pointerY);
  if (!Number.isFinite(y)) return -1;

  let nearest = null;
  layout.forEach((marker) => {
    const distance = Math.abs(y - marker.centerY);
    if (!nearest || distance < nearest.distance) {
      nearest = { index: marker.index, distance };
    }
  });
  return nearest && nearest.distance <= maximumDistance ? nearest.index : -1;
}

export function conversationTurnMarkerDisplacement(
  markerIndex,
  expandedIndex,
  markerCount,
  { outwardOffset = 8 } = {},
) {
  const count = Math.max(0, Math.floor(Number(markerCount) || 0));
  const marker = Math.floor(Number(markerIndex));
  const expanded = Math.floor(Number(expandedIndex));
  if (
    count === 0
    || !Number.isFinite(marker)
    || !Number.isFinite(expanded)
    || marker < 0
    || marker >= count
    || expanded < 0
    || expanded >= count
    || marker === expanded
  ) {
    return 0;
  }

  const offset = Math.max(0, Number(outwardOffset) || 0);
  return marker < expanded ? -offset : offset;
}

export function activeConversationTurnIndex(
  turns,
  rowMetrics,
  scrollTop,
  { probeOffset = 48 } = {},
) {
  if (!Array.isArray(turns) || turns.length === 0) return -1;
  if (!Array.isArray(rowMetrics) || rowMetrics.length === 0) return -1;

  const metricById = new Map(
    rowMetrics.map((metric) => [String(metric?.id || ''), metric]),
  );
  // 刚翻出来的轮次在圆点重算之前还是「未加载」的身份,只能按记录位置对上。
  const metricByPosition = new Map(
    rowMetrics.filter((metric) => metric?.position)
      .map((metric) => [String(metric.position), metric]),
  );
  const probeY = Math.max(0, Number(scrollTop) || 0)
    + Math.max(0, Number(probeOffset) || 0);
  let activeIndex = -1;
  let firstMeasuredIndex = -1;
  let firstMeasured = null;

  turns.forEach((turn, index) => {
    const metric = metricById.get(String(turn?.itemId || ''))
      || (turn?.position ? metricByPosition.get(String(turn.position)) : null);
    if (!metric) return;
    if (firstMeasuredIndex < 0) {
      firstMeasuredIndex = index;
      firstMeasured = metric;
    }
    if (Number(metric.top) <= probeY) activeIndex = index;
  });

  if (activeIndex >= 0) return activeIndex;
  // 画出来的行总是一直连到对话末尾:里面一条提问都没有,就都属于最后一轮;
  // 第一条提问前面还有行,那些行属于它的上一轮(提问本身在窗口外或还没加载)。
  if (firstMeasuredIndex < 0) return turns.length - 1;
  return rowMetrics[0] === firstMeasured
    ? firstMeasuredIndex
    : Math.max(0, firstMeasuredIndex - 1);
}

// 激活记录 / 圆点指的是不是同一条提问:翻出来之后 itemId 会换,记录位置不变。
function sameConversationTurn(turn, { itemId = '', position = '' } = {}) {
  if (!turn) return false;
  if (itemId && String(turn.itemId || '') === String(itemId)) return true;
  return !!position && String(turn.position || '') === String(position);
}

// 圆点对应的用户消息行;还没加载或在窗口外时返回 null。
export function conversationTurnRow(rows, turn) {
  const list = Array.from(rows || []);
  const itemId = String(turn?.itemId || '');
  const position = String(turn?.position || '');
  return list.find((row) => itemId && row.getAttribute('data-chat-item-id') === itemId)
    || (position && list.find((row) => (
      row.getAttribute('data-chat-user-message') === 'true'
      && row.getAttribute('data-chat-message-position') === position
    )))
    || null;
}

export function activatedConversationTurnIndex(
  turns,
  activation,
  scrollTop,
  { scrollTolerance = 0.75 } = {},
) {
  if (!Array.isArray(turns) || turns.length === 0) return -1;

  const itemId = String(activation?.itemId || '');
  const activatedScrollTop = Number(activation?.scrollTop);
  const currentScrollTop = Number(scrollTop);
  if (
    !itemId
    || !Number.isFinite(activatedScrollTop)
    || !Number.isFinite(currentScrollTop)
  ) {
    return -1;
  }

  // pending:正在取那一轮的记录,还没跳过去,期间滚动位置变了也算数。
  const tolerance = Math.max(0, Number(scrollTolerance) || 0);
  if (!activation.pending && Math.abs(currentScrollTop - activatedScrollTop) > tolerance) {
    return -1;
  }

  return turns.findIndex((turn) => sameConversationTurn(turn, {
    itemId,
    position: activation?.position,
  }));
}

export function conversationTurnPreviewTop(
  markerCenterY,
  railHeight,
  cardHeight,
  margin = 8,
) {
  const height = Math.max(0, Number(railHeight) || 0);
  const previewHeight = Math.max(0, Number(cardHeight) || 0);
  const edge = Math.max(0, Number(margin) || 0);
  const preferred = (Number(markerCenterY) || 0) - previewHeight / 2;
  return Math.min(
    Math.max(edge, preferred),
    Math.max(edge, height - previewHeight - edge),
  );
}
