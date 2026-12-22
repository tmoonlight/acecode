import assert from 'node:assert/strict';
import {
  MAX_CONVERSATION_TURN_SCRUBBER_MARKERS,
  runningAnswerPreview,
  activeConversationTurnIndex,
  activatedConversationTurnIndex,
  buildConversationTurnPreviews,
  centeredConversationTurnWindowStart,
  conversationTurnMarkerDisplacement,
  conversationTurnMarkerLayout,
  conversationTurnPageControlTop,
  conversationTurnPreviewTop,
  conversationTurnIndexCovers,
  conversationTurnRow,
  conversationTurnsKey,
  conversationTurnSteppedWindowStart,
  conversationTurnWheelDirection,
  conversationTurnWheelImpulse,
  conversationTurnWindow,
  conversationTurnWindowStartContainingIndex,
  firstLoadedHistoryPosition,
  mergeConversationTurnIndex,
  nearestConversationTurnIndex,
  nextConversationTurnHoldInterval,
  normalizeConversationTurnIndex,
  shouldShowConversationTurnScrubber,
} from './conversationTurnScrubber.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

function user(id, content, extras = {}) {
  return {
    kind: 'msg',
    id,
    messageId: `user-${id}`,
    role: 'user',
    content,
    ...extras,
  };
}

function assistant(id, content) {
  return {
    kind: 'msg',
    id,
    messageId: `assistant-${id}`,
    role: 'assistant',
    content,
  };
}

run('turn scrubber appears only from the fifth user question', () => {
  const fourTurns = Array.from({ length: 4 }, (_, index) => ({ itemId: String(index) }));
  const fiveTurns = Array.from({ length: 5 }, (_, index) => ({ itemId: String(index) }));
  assert.equal(shouldShowConversationTurnScrubber(fourTurns), false);
  assert.equal(shouldShowConversationTurnScrubber(fiveTurns), true);
});

run('turn window shows at most twenty markers and paginates only beyond the cap', () => {
  assert.equal(MAX_CONVERSATION_TURN_SCRUBBER_MARKERS, 20);
  assert.deepEqual(
    conversationTurnWindow(20, 7),
    {
      start: 0,
      end: 20,
      visibleCount: 20,
      hasPrevious: false,
      hasNext: false,
      paginated: false,
    },
  );
  assert.deepEqual(
    conversationTurnWindow(21, 0),
    {
      start: 0,
      end: 20,
      visibleCount: 20,
      hasPrevious: false,
      hasNext: true,
      paginated: true,
    },
  );
});

run('turn window arrows move exactly one turn and clamp at both boundaries', () => {
  assert.equal(conversationTurnSteppedWindowStart(0, 1, 40), 1);
  assert.equal(conversationTurnSteppedWindowStart(10, -1, 40), 9);
  assert.equal(conversationTurnSteppedWindowStart(0, -1, 40), 0);
  assert.equal(conversationTurnSteppedWindowStart(20, 1, 40), 20);
});

run('dominant wheel axis matches the paging arrows', () => {
  assert.equal(conversationTurnWheelDirection(-120), -1);
  assert.equal(conversationTurnWheelDirection(120), 1);
  assert.equal(conversationTurnWheelDirection(0), 0);
  assert.equal(conversationTurnWheelDirection(8, 16), 1);
  assert.equal(conversationTurnWheelDirection(-8, -16), -1);
  assert.equal(conversationTurnWheelDirection(Number.NaN), 0);
});

run('wheel impulse normalizes mouse, side-scroll, line, and page deltas', () => {
  assert.equal(conversationTurnWheelImpulse(120), 1);
  assert.equal(conversationTurnWheelImpulse(0, -60), -0.5);
  assert.equal(conversationTurnWheelImpulse(3, 0, 1), 1);
  assert.equal(conversationTurnWheelImpulse(1, 0, 2, 600), 1.5);
  assert.equal(conversationTurnWheelImpulse(0, 0), 0);
});

run('arrow hold interval accelerates to a bounded minimum', () => {
  assert.equal(Math.round(nextConversationTurnHoldInterval(140)), 120);
  assert.equal(nextConversationTurnHoldInterval(75), 72);
  assert.equal(nextConversationTurnHoldInterval(72), 72);
});

run('upper and lower selections recenter near the middle with edge clamping', () => {
  assert.equal(centeredConversationTurnWindowStart(23, 60), 14);
  assert.equal(centeredConversationTurnWindowStart(36, 60), 27);
  assert.equal(centeredConversationTurnWindowStart(1, 60), 0);
  assert.equal(centeredConversationTurnWindowStart(58, 60), 40);
});

run('active containment keeps an in-window turn and recenters an escaped turn', () => {
  assert.equal(conversationTurnWindowStartContainingIndex(20, 39, 60), 20);
  assert.equal(conversationTurnWindowStartContainingIndex(20, 41, 60), 32);
  assert.equal(conversationTurnWindowStartContainingIndex(20, 2, 60), 0);
});

run('turn projection ignores non-user rows and keeps attachment-only questions jumpable', () => {
  const turns = buildConversationTurnPreviews([
    { kind: 'tool', id: 'tool-1', role: 'tool', content: 'ignored' },
    user(1, '', { contentParts: [{ type: 'file', attachment: { name: 'brief.md' } }] }),
    { kind: 'activity_summary', id: 'activity-1', title: 'ignored' },
    assistant(2, '已查看附件。'),
  ]);
  assert.equal(turns.length, 1);
  assert.equal(turns[0].itemId, '1');
  assert.equal(turns[0].question, '附件消息');
  assert.equal(turns[0].answer, '已查看附件。');
});

run('turn projection prefers a completion summary over the latest assistant message', () => {
  const turns = buildConversationTurnPreviews([
    user(1, '帮我修复这个问题'),
    assistant(2, '我正在检查。'),
    assistant(3, '已经找到原因。'),
    {
      kind: 'completion_summary',
      id: 'completion-1',
      title: '总结：修复完成',
      summary: '**已完成**\n\n- 修复滚动问题',
    },
  ]);
  assert.equal(turns[0].question, '帮我修复这个问题');
  assert.equal(turns[0].answer, '**已完成** - 修复滚动问题');
});

run('running fallback is limited to the current unanswered turn', () => {
  const turns = buildConversationTurnPreviews([
    user(1, '第一个问题'),
    user(2, '第二个问题'),
    { ...assistant(3, '还在流式输出'), streaming: true },
  ], { busy: true });
  assert.equal(turns[0].answer, '暂无回答');
  assert.equal(turns[1].answer, runningAnswerPreview());
  assert.equal(turns[1].running, true);
});

run('marker layout keeps equal ordering gaps and compresses into short rails', () => {
  const spacious = conversationTurnMarkerLayout(5, 120);
  assert.deepEqual(
    spacious.map((marker) => marker.centerY),
    [24, 42, 60, 78, 96],
  );

  const dense = conversationTurnMarkerLayout(5, 48);
  assert.deepEqual(
    dense.map((marker) => marker.centerY),
    [12, 18, 24, 30, 36],
  );
  assert.ok(dense.every((marker) => marker.zoneHeight > 0));
});

run('paging arrows stay immediately outside the marker stack endpoints', () => {
  const spacious = conversationTurnMarkerLayout(
    20,
    520,
    { edgePadding: 34 },
  );
  assert.equal(spacious[0].centerY, 89);
  assert.equal(spacious[spacious.length - 1].centerY, 431);
  assert.equal(
    conversationTurnPageControlTop(spacious[0].centerY, -1, 520),
    51,
  );
  assert.equal(
    conversationTurnPageControlTop(
      spacious[spacious.length - 1].centerY,
      1,
      520,
    ),
    449,
  );
  assert.equal(
    conversationTurnPageControlTop(
      spacious[0].centerY,
      -1,
      520,
      { centerOffset: 20 },
    ) - conversationTurnPageControlTop(spacious[0].centerY, -1, 520),
    8,
  );
  assert.equal(
    conversationTurnPageControlTop(
      spacious[spacious.length - 1].centerY,
      1,
      520,
    ) - conversationTurnPageControlTop(
      spacious[spacious.length - 1].centerY,
      1,
      520,
      { centerOffset: 20 },
    ),
    8,
  );

  const compressed = conversationTurnMarkerLayout(
    20,
    84,
    { edgePadding: 42 },
  );
  assert.equal(
    conversationTurnPageControlTop(compressed[0].centerY, -1, 84),
    4,
  );
  assert.equal(
    conversationTurnPageControlTop(
      compressed[compressed.length - 1].centerY,
      1,
      84,
    ),
    60,
  );
});

run('paging arrow positions clamp inside the rail', () => {
  assert.equal(conversationTurnPageControlTop(5, -1, 100), 0);
  assert.equal(conversationTurnPageControlTop(95, 1, 100), 80);
});

run('nearest hit resolves a marker only inside the allowed distance', () => {
  const layout = conversationTurnMarkerLayout(5, 120);
  assert.equal(nearestConversationTurnIndex(44, layout, 9), 1);
  assert.equal(nearestConversationTurnIndex(5, layout, 9), -1);
});

run('expanded marker pushes every marker above and below outward as ordered groups', () => {
  assert.deepEqual(
    Array.from(
      { length: 7 },
      (_, index) => conversationTurnMarkerDisplacement(index, 3, 7),
    ),
    [-8, -8, -8, 0, 8, 8, 8],
  );
});

run('marker displacement is zero at rest and for invalid indices', () => {
  assert.equal(conversationTurnMarkerDisplacement(2, -1, 5), 0);
  assert.equal(conversationTurnMarkerDisplacement(6, 2, 5), 0);
  assert.equal(conversationTurnMarkerDisplacement(2, 2, 5), 0);
});

run('outward group displacement preserves order in a densely compressed rail', () => {
  const layout = conversationTurnMarkerLayout(40, 48);
  const expandedIndex = 20;
  const shiftedCenters = layout.map((marker) => (
    marker.centerY + conversationTurnMarkerDisplacement(
      marker.index,
      expandedIndex,
      layout.length,
    )
  ));
  assert.ok(
    shiftedCenters.every((center, index) => (
      index === 0 || center >= shiftedCenters[index - 1]
    )),
  );
  assert.ok(
    shiftedCenters[expandedIndex] - shiftedCenters[expandedIndex - 1] > 8,
  );
  assert.ok(
    shiftedCenters[expandedIndex + 1] - shiftedCenters[expandedIndex] > 8,
  );
});

run('active turn follows the latest user row above the scroll probe', () => {
  const turns = [
    { itemId: 'user-1' },
    { itemId: 'user-2' },
    { itemId: 'user-3' },
  ];
  const rows = [
    { id: 'user-1', top: 10, bottom: 80 },
    { id: 'user-2', top: 240, bottom: 320 },
    { id: 'user-3', top: 470, bottom: 550 },
  ];
  assert.equal(activeConversationTurnIndex(turns, rows, 230), 1);
  assert.equal(activeConversationTurnIndex(turns, rows, 0), 0);
});

run('clicked near-tail turn stays active while a clamped jump cannot move farther', () => {
  const turns = Array.from(
    { length: 5 },
    (_, index) => ({ itemId: `user-${index + 1}` }),
  );
  const rows = [
    { id: 'user-1', top: 10, bottom: 60 },
    { id: 'user-2', top: 90, bottom: 140 },
    { id: 'user-3', top: 170, bottom: 220 },
    { id: 'user-4', top: 520, bottom: 570 },
    { id: 'user-5', top: 840, bottom: 890 },
  ];
  const clampedScrollTop = 200;

  assert.equal(activeConversationTurnIndex(turns, rows, clampedScrollTop), 2);
  assert.equal(activatedConversationTurnIndex(
    turns,
    { itemId: 'user-5', scrollTop: clampedScrollTop },
    clampedScrollTop,
  ), 4);
});

run('clicked turn activation releases after the scroll position actually changes', () => {
  const turns = [
    { itemId: 'user-1' },
    { itemId: 'user-2' },
  ];
  const activation = { itemId: 'user-2', scrollTop: 200 };

  assert.equal(activatedConversationTurnIndex(turns, activation, 200.5), 1);
  assert.equal(activatedConversationTurnIndex(turns, activation, 180), -1);
  assert.equal(activatedConversationTurnIndex(
    turns,
    { itemId: 'missing', scrollTop: 200 },
    200,
  ), -1);
});

run('preview card top stays clamped inside the rail', () => {
  assert.equal(conversationTurnPreviewTop(10, 300, 100), 8);
  assert.equal(conversationTurnPreviewTop(290, 300, 100), 192);
});

// 86 轮的会话只加载最近一页(最后 3 轮)时的目录;每轮占 100 字节。
function turnIndex(count, { total = count, first = 0 } = {}) {
  return normalizeConversationTurnIndex({
    turns: Array.from({ length: count }, (_, at) => ({
      message_position: String((first + at) * 100),
      message_id: `uuid-${first + at}`,
      question: `第 ${first + at} 问`,
      answer: `第 ${first + at} 答`,
    })),
    total,
    covered_position: String((first + count) * 100),
  });
}

function loadedTurns(from, to) {
  return buildConversationTurnPreviews(Array.from({ length: to - from }, (_, at) => user(
    `item-${from + at}`, `第 ${from + at} 问`, { messageId: `uuid-${from + at}`, messagePosition: String((from + at) * 100) },
  )));
}

// 触发场景:长会话打开时只加载了最近一页记录。
// 期望行为:没加载的轮次从目录补在前面,数量等于整个会话的轮数,序号连续。
// 回归表现:用户反馈「圆点数量经常不对」,86 轮的会话只画 3 个。
run('unloaded turns from the session index complete the loaded tail', () => {
  const merged = mergeConversationTurnIndex(loadedTurns(83, 86), turnIndex(86), '8300');
  assert.equal(merged.length, 86);
  assert.deepEqual(merged.map((turn) => turn.messageOrdinal), Array.from({ length: 86 }, (_, i) => i + 1));
  assert.equal(new Set(merged.map((turn) => turn.itemId)).size, 86);
  assert.equal(merged[82].unloaded, true);
  assert.equal(merged[82].question, '第 82 问');
  assert.equal(merged[82].answer, '第 82 答');
  assert.equal(merged[83].itemId, 'item-83');
  assert.equal(merged[83].unloaded, undefined);
});

// 触发场景:用户往上翻,又加载了一段更早的记录。
// 期望行为:总数不变,同一轮不会既有目录那份又有已加载那份。
run('loading earlier pages keeps the total and never duplicates a turn', () => {
  const index = turnIndex(86);
  for (const from of [83, 40, 1]) {
    const merged = mergeConversationTurnIndex(loadedTurns(from, 86), index, String(from * 100));
    assert.equal(merged.length, 86);
    assert.equal(new Set(merged.map((turn) => turn.position)).size, 86);
  }
});

// 触发场景:目录取回之后又问了新问题(新提问没有位置信息,目录里也没有)。
// 期望行为:新提问照常排在最后,序号接着数。
run('questions asked after the index was read stay at the end', () => {
  const live = buildConversationTurnPreviews([
    user('item-85', '第 85 问', { messageId: 'uuid-85', messagePosition: '8500' }),
    user('live', '刚问的'),
  ]);
  const merged = mergeConversationTurnIndex(live, turnIndex(86), '8500');
  assert.equal(merged.length, 87);
  assert.equal(merged[86].itemId, 'live');
  assert.equal(merged[86].messageOrdinal, 87);
});

// 触发场景:一轮特别长,最近一页里一条提问都没有。
// 期望行为:轮次全部来自目录(以前整列圆点都不出现)。
run('a page without any question still shows every indexed turn', () => {
  const merged = mergeConversationTurnIndex([], turnIndex(9), '850');
  assert.equal(merged.length, 9);
  assert.equal(shouldShowConversationTurnScrubber(merged), true);
});

// 触发场景:目录只带最近 1000 轮,而会话更长;或已加载的比目录带的还早。
// 期望行为:序号仍按整个会话算。
run('ordinals count the whole session when the index is capped', () => {
  const index = turnIndex(1000, { first: 200, total: 1200 });
  const tail = mergeConversationTurnIndex(loadedTurns(1190, 1200), index, '119000');
  assert.equal(tail.length, 1000);
  assert.equal(tail[0].messageOrdinal, 201);
  assert.equal(tail.at(-1).messageOrdinal, 1200);
  const beyond = mergeConversationTurnIndex(loadedTurns(150, 1200), index, '15000');
  assert.equal(beyond[0].messageOrdinal, 151);
  assert.equal(beyond.at(-1).messageOrdinal, 1200);
});

// 触发场景:旧版 daemon 没有这个接口、返回形状不对,或目录读得比已加载的起点还旧。
// 期望行为:退回只数已加载的,不留缺口也不报错。
run('missing or stale index falls back to the loaded turns', () => {
  const loaded = loadedTurns(83, 86);
  assert.equal(normalizeConversationTurnIndex({}), null);
  assert.equal(normalizeConversationTurnIndex(null), null);
  assert.deepEqual(mergeConversationTurnIndex(loaded, null, '8300'), loaded);
  const stale = turnIndex(50);
  assert.equal(conversationTurnIndexCovers(stale, '8300'), false);
  assert.deepEqual(mergeConversationTurnIndex(loaded, stale, '8300'), loaded);
});

// 触发场景:重试时整份重建过对话,消息没有位置信息。
// 期望行为:按消息 id 找分界;找不到就只数已加载的。
run('rebuilt transcripts without positions align by message id', () => {
  const rebuilt = buildConversationTurnPreviews([user('x', '第 84 问', { messageId: 'uuid-84' })]);
  assert.equal(mergeConversationTurnIndex(rebuilt, turnIndex(86), '').length, 85);
  const unknown = buildConversationTurnPreviews([user('x', '别的', { messageId: 'other' })]);
  assert.equal(mergeConversationTurnIndex(unknown, turnIndex(86), '').length, 1);
});

// 触发场景:翻页前插、编辑重发、流式输出。
// 期望行为:提问集合变了键就变,只是回复变长时键不变(不随每个 token 重算)。
// 回归表现:以前只看最后一条提问,往上翻出来的轮次一直没有圆点。
run('turn key changes with the loaded questions, not with streamed answers', () => {
  const base = [user('b', '二'), assistant('b1', '答')];
  const key = conversationTurnsKey(base);
  assert.notEqual(conversationTurnsKey([user('a', '一'), assistant('a1', '答'), ...base]), key);
  assert.notEqual(conversationTurnsKey([user('c', '改过的'), base[1]]), key);
  assert.equal(conversationTurnsKey([base[0], assistant('b1', '答更长了')]), key);
  assert.equal(conversationTurnsKey([]), '');
  assert.equal(firstLoadedHistoryPosition([user('n', '新'), user('p', '旧', { messagePosition: '42' })]), '42');
  assert.equal(firstLoadedHistoryPosition(base), '');
});

// 触发场景:最后一轮很长,画出来的行从这一轮中间开始;或第一条提问上面还有上一轮的回复。
// 期望行为:高亮视口所在的那一轮。
// 回归表现:以前一律退回第 1 个圆点,停在末尾时亮的却是最上面那个。
run('viewport above the first rendered question belongs to the previous turn', () => {
  const turns = Array.from({ length: 6 }, (_, i) => ({ itemId: `user-${i}`, position: String(i * 100) }));
  const answers = [{ id: 'a-1', top: 0 }, { id: 'a-2', top: 400 }];
  assert.equal(activeConversationTurnIndex(turns, answers, 100), 5);
  assert.equal(activeConversationTurnIndex(turns, [...answers, { id: 'user-4', top: 900 }], 100), 3);
  assert.equal(activeConversationTurnIndex(turns, [{ id: 'user-4', top: 90 }], 0), 4);
});

// 触发场景:点了还没加载的圆点,正在取记录,补进来的行让滚动位置变了。
// 期望行为:跳过去之前一直亮着点中的那个;跳完之后(不再 pending)滚动照常让位。
// 回归表现:等记录的几帧里高亮先弹回末尾那一轮,再跳到点中的那一轮。
run('a pending marker activation survives scroll changes while records load', () => {
  const turns = [{ itemId: 'history:0', position: '0', unloaded: true }, { itemId: 'user-1', position: '100' }];
  const activation = { itemId: 'history:0', position: '0', scrollTop: 20 };
  assert.equal(activatedConversationTurnIndex(turns, { ...activation, pending: true }, 900), 0);
  assert.equal(activatedConversationTurnIndex(turns, activation, 900), -1);
});

// 触发场景:刚翻出来的一轮,圆点还没重算(仍是未加载的身份)。
// 期望行为:按记录位置认出同一轮,高亮和跳转都不落空。
run('freshly loaded turns resolve by history position before markers refresh', () => {
  const turns = [{ itemId: 'history:0', position: '0', unloaded: true }, { itemId: 'user-1', position: '100' }];
  const rows = [{ id: '901', position: '0', top: 0 }, { id: 'user-1', position: '100', top: 500 }];
  assert.equal(activeConversationTurnIndex(turns, rows, 0), 0);
  const refreshed = [{ itemId: '901', position: '0' }, turns[1]];
  assert.equal(activatedConversationTurnIndex(
    refreshed, { itemId: 'history:0', position: '0', scrollTop: 20 }, 20,
  ), 0);
  const row = (attributes) => ({ getAttribute: (name) => attributes[name] ?? null });
  const userRow = row({ 'data-chat-item-id': '901', 'data-chat-user-message': 'true', 'data-chat-message-position': '0' });
  const otherRow = row({ 'data-chat-item-id': '902', 'data-chat-message-position': '0' });
  assert.equal(conversationTurnRow([otherRow, userRow], turns[0]), userRow);
  assert.equal(conversationTurnRow([otherRow], turns[0]), null);
});
