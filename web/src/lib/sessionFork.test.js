import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import { setTimeout as nextTask } from 'node:timers/promises';
import { parseSync } from '@babel/core';
import { forkMessagePosition, forkRestoredPrompt, forkSourceItemId } from './sessionFork.js';
import { normalizeComposerContent, reconcileComposerContentAttachments } from './composerContent.js';
import { composerDraftFingerprint } from './composerDraft.js';
import { legacyFoldUploadPending } from './pastedText.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('restores the prompt when the fork target was a user message', () => {
  assert.equal(forkRestoredPrompt({ restored_prompt: 'reword me' }), 'reword me');
});

run('restores nothing when the fork target was not a user message', () => {
  assert.equal(forkRestoredPrompt({}), '');
  assert.equal(forkRestoredPrompt({ restored_prompt: '' }), '');
  assert.equal(forkRestoredPrompt({ restored_prompt: 42 }), '');
  assert.equal(forkRestoredPrompt(null), '');
  assert.equal(forkRestoredPrompt(undefined), '');
});

const RECEIPT = 'a'.repeat(40); // 每一轮 task_complete 的结果正文相同,id 也相同
const question = (id, messageId) => ({ kind: 'msg', id, role: 'user', messageId });
const summary = (id) => ({ kind: 'tool', id, messageId: RECEIPT, tool: { tool: 'task_complete' } });

run('点哪一轮的总结,位置就落在哪一轮的两条提问之间', () => {
  // 触发场景:三轮都以 task_complete 收尾,三条总结的 messageId 相同。
  // 回归表现:请求只带 id,后端取第一条,点第三轮得到的是第一轮的会话。
  const items = [question(1, 'u-1'), summary(2), question(3, 'u-2'), summary(4), question(5, 'u-3'), summary(6)];
  assert.deepEqual(forkMessagePosition(items, 2, RECEIPT),
    { after_user_message_id: 'u-1', before_user_message_id: 'u-2', same_id_after: 0 });
  // 右键菜单从 DOM 属性里读出来的条目 id 是字符串。
  assert.deepEqual(forkMessagePosition(items, '4', RECEIPT),
    { after_user_message_id: 'u-2', before_user_message_id: 'u-3', same_id_after: 0 });
  assert.deepEqual(forkMessagePosition(items, 6, RECEIPT),
    { after_user_message_id: 'u-3', before_user_message_id: '', same_id_after: 0 });
});

run('同一轮里的重复按从后往前数,没有唯一 id 的提问不当边界', () => {
  // 触发场景:还没收到服务端 id 的提问、旧记录里用正文哈希当 id 的提问夹在中间。
  // 期望行为:它们不能拿来定位,跨过去的那一段一起数。
  const items = [question(1, 'u-1'), summary(2), question(3, ''), summary(4), question(5, 'b'.repeat(40)),
    summary(6), { kind: 'msg', id: 7, role: 'system', messageId: 'notice' }, question(8, 'u-2'), summary(9)];
  assert.deepEqual(forkMessagePosition(items, 2, RECEIPT),
    { after_user_message_id: 'u-1', before_user_message_id: 'u-2', same_id_after: 2 });
  assert.equal(forkMessagePosition(items, 6, RECEIPT).same_id_after, 0);
});

run('id 唯一或找不到被点的条目时不带位置', () => {
  const items = [question(1, 'u-1'), summary(2)];
  assert.equal(forkMessagePosition(items, 1, 'u-1'), null);
  assert.equal(forkMessagePosition(items, 99, RECEIPT), null);
  assert.equal(forkMessagePosition(items, undefined, RECEIPT), null);
  assert.equal(forkMessagePosition(null, 2, RECEIPT), null);
  assert.equal(forkMessagePosition(items, 2, ''), null);
});

run('完成总结对应到它包着的原始工具条目', () => {
  assert.equal(forkSourceItemId({ kind: 'completion_summary', id: 'completion:6', sourceItem: summary(6) }), 6);
  assert.equal(forkSourceItemId({ kind: 'msg', id: 3 }), 3);
  assert.equal(forkSourceItemId(null), '');
});

// Execute the actual callbacks in commit order: render updates shared refs,
// then React cleans up the old effects before setting up the new effects.
const source = fs.readFileSync(new URL('../components/ChatView.jsx', import.meta.url), 'utf8');
const ast = parseSync(source, { configFile: false, babelrc: false, parserOpts: { plugins: ['jsx'] } });
const component = ast.program.body.find((node) => node.declaration?.id?.name === 'ChatView').declaration;
const statements = component.body.body;
const callbackSource = (node) => source.slice(node.start, node.end);
const forkNode = statements.flatMap((node) => node.declarations || [])
  .find((node) => node.id.name === 'forkAndSwitch').init.arguments[0];
// 切到新会话的那段抽成了 promoteForkedSession(「在分叉会话中发送」共用),一起按源码执行。
const promoteNode = statements.flatMap((node) => node.declarations || [])
  .find((node) => node.id.name === 'promoteForkedSession').init.arguments[0];
const effects = statements.filter((node) => node.expression?.callee?.name === 'useEffect')
  .map((node) => node.expression.arguments[0]);
const loadNode = effects.find((node) => callbackSource(node).includes('api.getSessionDraft(targetSid'));
const cleanupNode = effects.find((node) => callbackSource(node).includes('if (!targetSid || !targetKey || !composerDirtyRef.current)'));

async function verifyForkDraftLifecycle(dirty, activateDestination = true) {
  const saved = [];
  const loaded = [];
  const promoted = [];
  let composer = 'source draft';
  const context = {
    sid: 'source', draftSessionKey: 'workspace:source', draftWorkspaceHash: 'workspace',
    ref: { workspaceHash: 'workspace' },
    api: {
      forkSession: async () => ({ session_id: 'fork', restored_prompt: 'historical prompt' }),
      getSessionDraft: async (sid) => { loaded.push(sid); return { text: 'other draft' }; },
    },
    forkActionGuardRef: { current: { acquire: () => true, release() {} } },
    FORK_ACTION_KEY: 'fork', setForkingItemId() {}, rawItems: [], forkMessagePosition,
    pendingForkComposerRef: { current: null },
    preserveComposerInputOnSessionChangeRef: { current: false },
    composerDirtyRef: { current: dirty }, composerValueRef: { current: composer },
    composerContentRef: { current: null }, composerAttachmentsRef: { current: [] },
    draftEditVersionRef: { current: 0 }, draftLastSavedRef: { current: {} },
    draftSaveQueueRef: { current: new Map() },
    draftSessionKeyRef: { current: 'workspace:source' },
    setDraftReadyKey() {}, setDraftLoadFailedKey() {}, setComposerSubmitting() {},
    setComposerValue(text) { composer = text; },
    restoreComposerDraft(draft) { composer = draft.text; },
    normalizeComposerContent, reconcileComposerContentAttachments, composerDraftFingerprint,
    // 收尾保存在旧长文本折叠的文件块上传完成前跳过;这里没有折叠(guard 为空),照常保存。
    legacyFoldUploadPending, legacyFoldGuardRef: { current: null },
    persistDraftValue: (sid, workspace, key, text) => saved.push({ sid, text }),
    forkRestoredPrompt, newSessionRefFrom: (ref, sid) => ({ ...ref, sessionId: sid }),
    // 分叉照抄原会话的模型和权限,切换时一并交过去。
    modelState: { name: 'Pro' }, permissionMode: 'yolo',
    promoteWithComposerState: (next, model, permission) => promoted.push([next.sessionId, model.name, permission]),
    notifySessionListChanged() {}, toast() {},
  };
  const evaluate = (node) => vm.runInNewContext(`(${callbackSource(node)})`, context);
  context.promoteForkedSession = evaluate(promoteNode);
  const cleanup = evaluate(cleanupNode)();
  await evaluate(forkNode)('message');
  assert.equal(composer, 'source draft', 'fork response must not mutate the outgoing composer');
  assert.deepEqual(promoted, [['fork', 'Pro', 'yolo']]);
  context.sid = activateDestination ? 'fork' : 'other';
  context.draftSessionKey = `workspace:${context.sid}`;
  context.draftSessionKeyRef.current = context.draftSessionKey;
  context.composerValueRef.current = composer;
  cleanup();
  assert.deepEqual(saved, dirty ? [{ sid: 'source', text: 'source draft' }] : []);
  evaluate(loadNode)();
  await nextTask();
  assert.equal(composer, activateDestination ? 'historical prompt' : 'other draft');
  assert.deepEqual(loaded, activateDestination ? [] : ['other']);
  assert.equal(context.pendingForkComposerRef.current, null);
  if (activateDestination) {
    context.composerValueRef.current = composer;
    evaluate(cleanupNode)()();
    assert.deepEqual(saved.at(-1), { sid: 'fork', text: 'historical prompt' });
  }
}

await verifyForkDraftLifecycle(true);
await verifyForkDraftLifecycle(false);
await verifyForkDraftLifecycle(true, false);
console.log('[pass] fork draft lifecycle preserves source drafts and scopes refill to the destination');
