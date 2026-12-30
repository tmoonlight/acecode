import assert from 'node:assert/strict';
import {
  DEFAULT_TRANSCRIPT_CAPABILITIES,
  READ_ONLY_TRANSCRIPT_CAPABILITIES,
  normalizeTranscriptCapabilities,
  transcriptItemRole,
  transcriptMessageContextAttrs,
  transcriptRenderKind,
  transcriptRowAttrs,
  transcriptRowClassName,
  uniqueListKeys,
} from './transcriptItemPresentation.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('default and read-only transcript capabilities have explicit interaction boundaries', () => {
  assert.equal(DEFAULT_TRANSCRIPT_CAPABILITIES.forkMessages, true);
  assert.equal(DEFAULT_TRANSCRIPT_CAPABILITIES.showMessageFooters, true);
  assert.equal(DEFAULT_TRANSCRIPT_CAPABILITIES.navigateFiles, true);
  assert.equal(DEFAULT_TRANSCRIPT_CAPABILITIES.showSelectionAnnotations, true);
  assert.equal(READ_ONLY_TRANSCRIPT_CAPABILITIES.forkMessages, false);
  assert.equal(READ_ONLY_TRANSCRIPT_CAPABILITIES.showMessageFooters, false);
  assert.equal(READ_ONLY_TRANSCRIPT_CAPABILITIES.navigateFiles, false);
  assert.equal(READ_ONLY_TRANSCRIPT_CAPABILITIES.showSelectionAnnotations, false);
  assert.equal(READ_ONLY_TRANSCRIPT_CAPABILITIES.openSubagentTranscripts, false);
  assert.equal(normalizeTranscriptCapabilities({ forkMessages: false }).forkMessages, false);
  assert.equal(normalizeTranscriptCapabilities({ forkMessages: false }).navigateFiles, true);
});

run('render kind covers every projected transcript item and safely falls back to message', () => {
  for (const kind of [
    'activity_summary',
    'completion_summary',
    'media_group',
    'subagent_group',
    'termination_notice',
    'tool',
  ]) {
    assert.equal(transcriptRenderKind({ kind }), kind);
  }
  assert.equal(transcriptRenderKind({ kind: 'msg' }), 'message');
  assert.equal(transcriptRenderKind({ kind: 'future_item' }), 'message');
});

run('top-level row attributes preserve the main transcript DOM contract', () => {
  const item = {
    kind: 'msg',
    id: 42,
    messageId: 'message-42',
    messageOrdinal: 7,
    role: 'user',
    content: 'normalized',
    metadata: { display_text: 'original' },
  };
  assert.equal(transcriptItemRole(item), 'user');
  assert.equal(transcriptRowClassName(item), 'ace-chat-row flex flex-col');
  assert.deepEqual(transcriptRowAttrs(item, { continuation: true }), {
    'data-chat-row': 'true',
    'data-chat-item-id': '42',
    'data-chat-kind': 'msg',
    'data-chat-role': 'user',
    'data-desktop-message-id': 'message-42',
    'data-desktop-message-item-id': '42',
    'data-desktop-message-role': 'user',
    'data-desktop-message-text': 'original',
    'data-desktop-message-can-fork': 'true',
    'data-chat-user-message': 'true',
    'data-chat-message-ordinal': '7',
    'data-chat-assistant-continuation': 'true',
  });
});

run('system rows keep the assistant gutter and nested rows do not claim top-level identity', () => {
  const item = { kind: 'msg', id: 'system-1', role: 'system', content: 'working' };
  assert.equal(
    transcriptRowClassName(item),
    'ace-chat-row flex flex-col ace-chat-row-assistant-gutter',
  );
  assert.equal(transcriptRowClassName(item, { nested: true }), 'flex flex-col');
  const attrs = transcriptRowAttrs(item, { nested: true, canFork: false });
  assert.equal(attrs['data-chat-kind'], 'msg');
  assert.equal(attrs['data-chat-role'], 'system');
  assert.equal(attrs['data-chat-row'], undefined);
  assert.equal(attrs['data-chat-item-id'], undefined);
  assert.equal(attrs['data-desktop-message-can-fork'], undefined);
});

run('completion summary exposes assistant desktop context while respecting read-only fork state', () => {
  const item = {
    kind: 'completion_summary',
    id: 'completion:7',
    messageId: 'done-1',
    sourceItem: { kind: 'tool', id: 7 },
    summary: 'all done',
  };
  assert.deepEqual(transcriptMessageContextAttrs(item, { canFork: false }), {
    'data-desktop-message-id': 'done-1',
    'data-desktop-message-item-id': '7',
    'data-desktop-message-role': 'assistant',
    'data-desktop-message-text': 'all done',
    'data-desktop-message-can-fork': undefined,
  });
});

run('列表 key 在同一层里不重复', () => {
  // 触发场景:列表里出现 id 相同的行(内容哈希撞上、模型重复使用同一个 tool call id)。
  // 期望行为:第一个保持原样,后面的加序号;数字和同值字符串对 React 是同一个 key,也算重复。
  // 回归表现:重复 key 的旧行被漏在页面上,从它点开的图片层点什么都没反应。
  assert.deepEqual(uniqueListKeys([1, 2, 'media:a']), ['1', '2', 'media:a']);
  assert.deepEqual(uniqueListKeys(['a', 'b', 'a', 'a']), ['a', 'b', 'a~2', 'a~3']);
  assert.deepEqual(uniqueListKeys([5, '5']), ['5', '5~2']);
  // 原本就叫 a~2 的行不能和补出来的序号撞上。
  assert.equal(new Set(uniqueListKeys(['a', 'a~2', 'a'])).size, 3);
  assert.deepEqual(uniqueListKeys(), []);
});
