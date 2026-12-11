import assert from 'node:assert/strict';
import { composerContentFromText, composerContentText } from './composerContent.js';
import {
  editableMessageDraft,
  lastEditableMessageId,
  messageEditCanSave,
  messageEditErrorText,
  messageEditPayload,
  restorableFileCount,
} from './messageEdit.js';
import { createTranscriptState, reduceTranscriptEvent } from './sessionTranscript.js';

function run(name, fn) {
  fn();
  console.log('[pass] ' + name);
}

const user = (messageId, content, extra = {}) => ({ id: `i-${messageId}`, kind: 'msg', role: 'user', messageId, content, ...extra });
const reply = (messageId, content) => ({ id: `i-${messageId}`, kind: 'msg', role: 'assistant', messageId, content });
const idle = (items, extra = {}) => ({ sessionId: 's1', loadState: 'loaded', items, ...extra });
const withText = (draft, text) => composerContentFromText(text, draft.attachments);

// 场景:对话有多条用户消息,最后一条后面还跟着回复和系统提示。
// 期望:只有最后一条用户消息可编辑;回合进行中、停止中、没加载完、只读时都没有。
run('只有空闲会话的最后一条用户消息可编辑', () => {
  const items = [user('u1', 'first'), reply('a1', 'one'), user('u2', 'second'), reply('a2', 'two'),
    { id: 'n', kind: 'msg', role: 'system', content: 'note' }];
  assert.equal(lastEditableMessageId(idle(items)), 'u2');
  for (const blocked of [{ busy: true }, { status: 'running' }, { abortPending: true }, { streamingId: 'x' },
    { loadState: 'loading' }, { disabled: true }, { sessionId: '' }]) {
    assert.equal(lastEditableMessageId(idle(items, blocked)), '', JSON.stringify(blocked));
  }
  assert.equal(lastEditableMessageId(idle([])), '');
  assert.equal(lastEditableMessageId(idle([user('', 'no id yet')])), '');
});

// 场景:最后一条用户消息没法原样还原(选区、网页批注、旧的会话引用、工具代发、内置命令、超长正文)。
// 选区按服务端真实的落盘形状写:只有 selected_text(截断过),没有 text。
// 期望:不给编辑入口,也不会退而去编辑更早的一条。
run('还原不出原样的消息没有编辑入口', () => {
  const blocked = [
    user('u2', '<expanded>', {
      metadata: { display_text: 'why', selection_context_expanded: true },
      contentParts: [{ type: 'selection_context', context: { type: 'selection', id: 'sel', selected_text: 'const a = 1;', source: { path: 'a.js' } } }],
    }),
    user('u2', 'look', { contentParts: [{ type: 'page_annotations_context', context: { type: 'page_annotations' } }] }),
    user('u2', 'see @old', { metadata: { session_references: [{ session_id: 's0' }] } }),
    user('u2', 'from a tool', { metadata: { source_tool: 'create_session' } }),
    user('u2', '<expanded>', { metadata: { display_text: '/init' } }),
    user('u2', 'x'.repeat(30000)),
    user('u2', 'queued', { queued: { id: 'q' } }),
  ];
  for (const item of blocked) {
    assert.equal(editableMessageDraft(item), null);
    assert.equal(lastEditableMessageId(idle([user('u1', 'first'), item])), '');
  }
});

// 场景:消息是 /技能 调用,正文已展开成给模型看的提示,原文在 display_text。
// 期望:编辑的是用户打的原文。
run('编辑的是用户原文而不是展开后的提示', () => {
  const draft = editableMessageDraft(user('u1', 'expanded skill prompt', { metadata: { display_text: '/review the parser' } }));
  assert.equal(composerContentText(draft.content), '/review the parser');
});

// 场景:消息带一张图片、一个粘贴块和一个文件路径引用。
// 期望:只改文字,提交里附件 id、粘贴块正文、路径引用都还在。
run('改文字不会丢附件、粘贴块和引用', () => {
  const item = user('u1', 'ignored', {
    contentParts: [
      { type: 'image', attachment: { id: 'att-1', name: 'shot.png', kind: 'image', mime_type: 'image/png' } },
    ],
    composerContent: {
      version: 1,
      parts: [
        { type: 'attachment', key: 'att-1', id: 'att-1', name: 'shot.png', kind: 'image', mime_type: 'image/png' },
        { type: 'text', text: 'explain ' },
        { type: 'path', path: 'src/a.js', token: '@src/a.js' },
        { type: 'pasted_text', key: 'p1', text: 'long log' },
      ],
    },
  });
  const draft = editableMessageDraft(item);
  const edited = {
    ...draft.content,
    parts: draft.content.parts.map((part) => (part.type === 'text' ? { ...part, text: 'describe ' } : part)),
  };
  const payload = messageEditPayload(draft, edited);
  assert.equal(payload.text, 'describe @src/a.js\n\nlong log');
  assert.deepEqual(payload.attachments, [{ id: 'att-1' }]);
  assert.deepEqual(payload.composer_content.parts.map((part) => part.type), ['attachment', 'text', 'path', 'pasted_text']);
});

// 场景:打开编辑后什么都没改、改了又改回去、清空。
// 期望:都不能保存;有实际改动才能保存;只剩图片时也能保存。
run('没有改动或内容为空时不能保存', () => {
  const draft = editableMessageDraft(user('u1', 'hello'));
  assert.equal(messageEditCanSave(draft, draft.content), false);
  assert.equal(messageEditCanSave(draft, withText(draft, 'hello')), false);
  assert.equal(messageEditCanSave(draft, withText(draft, '   ')), false);
  assert.equal(messageEditCanSave(draft, withText(draft, 'hello!')), true);
  const image = editableMessageDraft(user('u2', 'hello', {
    contentParts: [{ type: 'image', attachment: { id: 'att', name: 'a.png', kind: 'image', mime_type: 'image/png' } }],
  }));
  assert.equal(messageEditCanSave(image, withText(image, '')), true);
});

run('可还原的文件数来自这一轮的净变更', () => {
  assert.equal(restorableFileCount(user('u1', 'x')), 0);
  assert.equal(restorableFileCount(user('u1', 'x', { turnNetDiff: { files: [{ file: 'a' }, { file: 'b' }] } })), 2);
});

run('失败提示按错误码区分,并带上还原失败的原因', () => {
  assert.match(messageEditErrorText({ code: 'MESSAGE_NOT_LATEST' }), /不是最后一条/);
  assert.match(messageEditErrorText({ code: 'SESSION_BUSY' }), /正在处理/);
  assert.match(messageEditErrorText({ code: 'FILES_NOT_RESTORED', body: { message: 'Backup missing' } }), /对话未改动:Backup missing/);
  assert.match(messageEditErrorText(new Error('offline')), /编辑失败:offline/);
});

// 场景:编辑被受理,服务端先推 transcript_rewound 再推新的用户消息。
// 期望:只裁掉那条消息及之后的内容,前面的条目保持原来的 id(不重建整页);
// 按新记录加载完又收到同一事件(重连补发)时什么都不动。
run('transcript_rewound 只裁尾部,找不到目标时不动', () => {
  const kept = [user('u1', 'first'), reply('a1', 'one')];
  const state = createTranscriptState({
    loadState: 'loaded',
    items: [...kept, user('u2', 'typo'), reply('a2', 'two')],
    turnTimings: new Map([['u1', {}], ['u2', {}]]),
    lastTurnOutcome: 'completed',
    tokenUsage: { total_tokens: 5 },
  });
  const rewound = reduceTranscriptEvent(state, { type: 'transcript_rewound', seq: 9, payload: { user_message_id: 'u2' } }).state;
  assert.deepEqual(rewound.items.map((item) => item.id), ['i-u1', 'i-a1']);
  assert.deepEqual([...rewound.turnTimings.keys()], ['u1']);
  assert.equal(rewound.lastTurnOutcome, '');
  const sent = reduceTranscriptEvent(rewound, {
    type: 'message', seq: 10, payload: { role: 'user', id: 'u3', content: 'fixed' },
  }).state;
  assert.deepEqual(sent.items.map((item) => item.content), ['first', 'one', 'fixed']);
  const replayed = reduceTranscriptEvent(sent, { type: 'transcript_rewound', seq: 11, payload: { user_message_id: 'u2' } }).state;
  assert.deepEqual(replayed.items.map((item) => item.content), ['first', 'one', 'fixed']);
});
