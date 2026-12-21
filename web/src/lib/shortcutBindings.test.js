import assert from 'node:assert/strict';
import { APP_SHORTCUTS, SHORTCUT_STORAGE_KEY, bindingLabel, captureShortcut, createShortcutStore,
  composerShortcutAction, effectiveShortcut, matchesShortcutBinding, shortcutBindingsConflict, shortcutEventVariants, validateShortcut } from './shortcutBindings.js';

const chord = (code, extra = {}) => captureShortcut({ code, ctrlKey: true, altKey: true, ...extra });
const memory = () => {
  const data = new Map();
  return { getItem: key => data.get(key) ?? null, setItem: (key, value) => data.set(key, value), data };
};
const storage = memory();
const events = new EventTarget();
const store = createShortcutStore(storage, events);
let notifications = 0;
const unsubscribe = store.subscribe(() => notifications++);
const custom = chord('KeyJ');
assert.deepEqual(store.save('newSession', custom), { ok: true });
assert.equal(notifications, 1);
assert.equal(bindingLabel(effectiveShortcut('newSession', store.getSnapshot())), 'Ctrl+Alt+J');
assert.equal(matchesShortcutBinding({ code: 'KeyN', ctrlKey: true, altKey: true }, effectiveShortcut('newSession', store.getSnapshot())), false);
assert.equal(matchesShortcutBinding({ code: 'KeyJ', ctrlKey: true, altKey: true }, effectiveShortcut('newSession', store.getSnapshot())), true);
const reloaded = createShortcutStore(storage, events);
assert.deepEqual(reloaded.getSnapshot(), store.getSnapshot());
assert.deepEqual(store.save('focusInput', custom), { ok: false, reason: 'conflict', conflict: 'newSession' });
assert.deepEqual(store.save('newSession', chord('Period', { shiftKey: true })), { ok: false, reason: 'conflict', conflict: 'reasoningUp' });
assert.equal(store.save('newSession', chord('KeyC', { altKey: false })).reason, 'reserved');
assert.equal(store.save('newSession', chord('KeyJ', { ctrlKey: false, altKey: false })).reason, 'modifier');
assert.equal(store.save('newSession', chord('F11', { ctrlKey: false, altKey: false })).reason, 'reserved');
assert.equal(store.save('missing', custom).reason, 'invalid');
assert.equal(store.save('newSession', { ...custom, code: 'NotAKey' }).reason, 'invalid');
assert.equal(store.save('newSession', { ...custom, key: '<script>' }).reason, 'invalid');
assert.deepEqual(store.save('focusInput', chord('KeyN')), { ok: true });
assert.equal(store.save('newSession', null).reason, 'conflict', 'restoring cannot silently steal another binding');
assert.deepEqual(store.save('focusInput', null), { ok: true });
assert.deepEqual(store.save('newSession', null), { ok: true });
assert.deepEqual(store.getSnapshot(), {});
assert.deepEqual(store.save('newSession', custom), { ok: true });
const before = store.getSnapshot();
storage.setItem = () => { throw new Error('quota exceeded'); };
assert.deepEqual(store.save('newSession', chord('KeyU')), { ok: false, reason: 'storage' });
assert.equal(store.getSnapshot(), before, 'failed save keeps active bindings');
assert.deepEqual(store.getDraft('newSession'), chord('KeyU'), 'failed draft survives editor unmount');
assert.deepEqual(createShortcutStore(null).save('newSession', custom), { ok: false, reason: 'storage' });
storage.data.set(SHORTCUT_STORAGE_KEY, JSON.stringify({ newSession: chord('KeyU') }));
const storageEvent = new Event('storage');
Object.defineProperty(storageEvent, 'key', { value: SHORTCUT_STORAGE_KEY });
events.dispatchEvent(storageEvent);
assert.equal(store.getSnapshot().newSession.code, 'KeyU');
unsubscribe();
const malformed = memory();
malformed.setItem(SHORTCUT_STORAGE_KEY, '{broken');
assert.deepEqual(createShortcutStore(malformed).getSnapshot(), {});
// 触发场景:用户早先录的组合后来成了另一个动作的默认键(这里是「聚焦输入框」的 Ctrl+Alt+I;
// 实际出过的有 Ctrl+[「定位预览文件」、Ctrl+D「语音输入」,都是后加的默认键)。
// 期望行为:保留用户录的组合,只让那个用户没改过的默认键暂时空着,且这个空位不写回存储。
// 回归防护:以前只对几个列出的新默认键这样做,其余情况把用户的设置整条删掉,升级后快捷键「恢复成原来的」。
malformed.setItem(SHORTCUT_STORAGE_KEY, JSON.stringify({ newSession: chord('KeyI') }));
assert.deepEqual(createShortcutStore(malformed).getSnapshot(), { newSession: chord('KeyI'), focusInput: null }, 'a user chord keeps a later default unassigned');
assert.deepEqual(JSON.parse(malformed.getItem(SHORTCUT_STORAGE_KEY)), { newSession: chord('KeyI') });
for (const [code, displaced] of [['BracketLeft', 'revealPreviewFile'], ['KeyD', 'dictation']]) {
  const upgraded = memory();
  upgraded.setItem(SHORTCUT_STORAGE_KEY, JSON.stringify({ focusInput: chord(code, { altKey: false }) }));
  const store = createShortcutStore(upgraded);
  assert.deepEqual(store.getSnapshot(), { focusInput: chord(code, { altKey: false }), [displaced]: null }, code);
  assert.deepEqual(store.save('newSession', chord('KeyU')), { ok: true });
  assert.equal(Object.hasOwn(JSON.parse(upgraded.data.get(SHORTCUT_STORAGE_KEY)), displaced), false, `${displaced} is not stored as cleared`);
}
// 触发场景:存储损坏,两个动作存了同一个组合;删掉其中一条后,它的默认键又撞上第三条用户设置。
// 期望行为:两条用户设置互撞才删掉一条;恢复出来的默认键给用户设置让位,不反过来把用户设置删掉。
malformed.setItem(SHORTCUT_STORAGE_KEY, JSON.stringify({ newSession: chord('KeyJ'), focusInput: chord('KeyJ'), search: chord('KeyN') }));
assert.deepEqual(createShortcutStore(malformed).getSnapshot(), { focusInput: chord('KeyJ'), search: chord('KeyN'), newSession: null }, 'restored defaults cannot shadow an earlier override');
assert.equal(captureShortcut({ code: 'ControlLeft', ctrlKey: true }), null);
assert.equal(captureShortcut({ code: 'KeyJ', ctrlKey: true, isComposing: true }), null);
assert.equal(captureShortcut({ code: 'KeyJ', ctrlKey: true, repeat: true }), null);
assert.equal(captureShortcut({ code: 'KeyJ', ctrlKey: true, getModifierState: () => true }), null);
assert.equal(matchesShortcutBinding({ code: 'KeyJ', ctrlKey: true, altKey: true, target: { closest: () => ({}) } }, custom), false);
assert.equal(matchesShortcutBinding({ code: 'KeyJ', ctrlKey: true, altKey: true, shiftKey: true }, custom), false);
// Ctrl+Enter 排到回合结束(空闲时等同发送),Ctrl+Alt+Enter 在分叉会话中发送;Cmd 同 Ctrl。
assert.equal(composerShortcutAction({ key: 'Enter', code: 'Enter', ctrlKey: true }, true, { newline: chord('KeyJ') }), 'queue');
assert.equal(composerShortcutAction({ key: 'Enter', code: 'Enter' }, false, { send: chord('KeyJ') }), null);
assert.equal(composerShortcutAction({ key: 'Enter', code: 'Enter', ctrlKey: true }, true, {}), 'queue');
assert.equal(composerShortcutAction({ key: 'Enter', code: 'Enter', metaKey: true }, false, {}), 'queue');
assert.equal(composerShortcutAction({ key: 'Enter', code: 'Enter', ctrlKey: true, altKey: true }, false, {}), 'fork');
assert.equal(composerShortcutAction({ key: 'Enter', code: 'Enter', ctrlKey: true, shiftKey: true }, false, {}), null);
assert.equal(shortcutBindingsConflict(APP_SHORTCUTS.reasoningUp, chord('Period', { shiftKey: true })), true);
assert.equal(shortcutBindingsConflict(APP_SHORTCUTS.reasoningUp, chord('Comma')), false);
assert.equal(matchesShortcutBinding({ key: '-', code: 'NumpadSubtract', ctrlKey: true }, APP_SHORTCUTS.forward), true);
assert.equal(matchesShortcutBinding({ key: 'k', code: 'KeyT', ctrlKey: true }, APP_SHORTCUTS.search), true);
assert.deepEqual(shortcutEventVariants(custom), [{ key: 'J', code: 'KeyJ', ctrlKey: true, metaKey: false, altKey: true, shiftKey: false }]);
for (const [id, code, extra] of [['send', 'KeyJ', { altKey: false }], ['newline', 'KeyJ', {}], ['save', 'KeyG', {}], ['dismiss', 'KeyQ', {}], ['find', 'KeyF', {}], ['historyPrevious', 'ArrowUp', {}]]) {
  assert.equal(validateShortcut(id, chord(code, extra)), null, id);
}
const enter = { key: 'Enter', code: 'Enter', ctrlKey: true };
assert.equal(validateShortcut('send', captureShortcut(enter)).conflict, 'alternateSend');
assert.equal(validateShortcut('newline', chord('Enter')).conflict, 'forkSend');
const remapped = { alternateSend: chord('KeyJ'), forkSend: chord('KeyU') };
assert.equal(composerShortcutAction(enter, true, remapped), null);
assert.equal(composerShortcutAction({ ...enter, altKey: true }, true, remapped), null);
assert.equal(composerShortcutAction({ code: 'KeyJ', ctrlKey: true, altKey: true }, true, remapped), 'queue');
assert.equal(composerShortcutAction({ code: 'KeyU', ctrlKey: true, altKey: true }, true, remapped), 'fork');
const legacy = memory();
legacy.setItem(SHORTCUT_STORAGE_KEY, JSON.stringify({ newline: chord('Enter'), search: custom }));
const legacyStore = createShortcutStore(legacy);
assert.deepEqual(legacyStore.getSnapshot(), { newline: chord('Enter'), search: custom, forkSend: null });
assert.equal(composerShortcutAction({ ...enter, altKey: true }, true, legacyStore.getSnapshot()), 'newline');
assert.equal(legacyStore.save('newline', null).ok, true);
assert.equal(composerShortcutAction({ ...enter, altKey: true }, true, legacyStore.getSnapshot()), 'fork');
// 触发场景:按 Ctrl+Shift+T / Cmd+Shift+T 重新打开详情面板里关掉的标签页;用户在快捷键设置里
// 把这一项改走又录回 Ctrl+Shift+T,或想把别的动作设成 Ctrl+Shift+T。
// 期望行为:默认两个平台都认,不带 Shift 的 Ctrl+T 不算;这一项自己录回去允许,别的动作占用它算浏览器保留键。
assert.equal(matchesShortcutBinding({ key: 'T', code: 'KeyT', ctrlKey: true, shiftKey: true }, APP_SHORTCUTS.reopenPreviewTab), true);
assert.equal(matchesShortcutBinding({ key: 'T', code: 'KeyT', metaKey: true, shiftKey: true }, APP_SHORTCUTS.reopenPreviewTab), true);
assert.equal(matchesShortcutBinding({ key: 't', code: 'KeyT', ctrlKey: true }, APP_SHORTCUTS.reopenPreviewTab), false);
const reopenChord = chord('KeyT', { altKey: false, shiftKey: true });
assert.equal(validateShortcut('reopenPreviewTab', reopenChord), null);
assert.equal(validateShortcut('newSession', reopenChord).reason, 'reserved');
// 触发场景:用户在设置 > 快捷键里点「清除」,让某个动作不再有快捷键(例如不想要 Ctrl+K 搜索)。
// 期望行为:清空后这个动作对原来的按键不再响应,也不占用按键(别的动作可以录成它原来的组合);
// 清空状态写进存储、重新读取后仍在;之后改别的快捷键不会把它冲回默认;「恢复默认」能找回默认键;
// 旧版本为让新默认键让位而临时置空的项(上面 legacy 的 forkSend)仍然不写回存储。
const clearing = memory();
const clearStore = createShortcutStore(clearing);
assert.deepEqual(clearStore.clear('search'), { ok: true });
assert.equal(effectiveShortcut('search', clearStore.getSnapshot()), null);
assert.equal(matchesShortcutBinding({ key: 'k', code: 'KeyK', ctrlKey: true }, effectiveShortcut('search', clearStore.getSnapshot())), false);
assert.equal(JSON.parse(clearing.data.get(SHORTCUT_STORAGE_KEY)).search, null);
assert.equal(createShortcutStore(clearing).getSnapshot().search, null, 'a cleared shortcut stays cleared after reload');
const searchChord = chord('KeyK', { altKey: false });
assert.deepEqual(clearStore.save('newSession', searchChord), { ok: true }, 'the cleared chord is free for another action');
assert.equal(clearStore.getSnapshot().search, null, 'saving another shortcut keeps the cleared one');
assert.equal(clearStore.save('newSession', null).ok, true);
assert.equal(clearStore.save('search', null).ok, true);
assert.equal(bindingLabel(effectiveShortcut('search', clearStore.getSnapshot())), 'Ctrl+K');
assert.equal(clearStore.clear('missing').reason, 'invalid');
assert.deepEqual(createShortcutStore(null).clear('search'), { ok: false, reason: 'storage' });
const legacyClear = memory();
legacyClear.setItem(SHORTCUT_STORAGE_KEY, JSON.stringify({ newline: chord('Enter') }));
assert.equal(createShortcutStore(legacyClear).clear('search').ok, true);
assert.equal(Object.hasOwn(JSON.parse(legacyClear.data.get(SHORTCUT_STORAGE_KEY)), 'forkSend'), false);
// 桌面版的 daemon 存储(GET / PUT /api/ui/desktop/shortcuts 的替身):ifAbsent 时已有值就不覆盖。
const daemon = (initial = null) => {
  const state = { saved: initial, writes: [] };
  state.remote = {
    read: async () => state.saved,
    async write(value, { ifAbsent = false } = {}) {
      state.writes.push({ value, ifAbsent });
      if (!ifAbsent || state.saved === null) state.saved = JSON.parse(JSON.stringify(value));
      return state.saved;
    },
  };
  return state;
};
const withShortcut = (data) => { const s = memory(); s.setItem(SHORTCUT_STORAGE_KEY, JSON.stringify(data)); return s; };
// 触发场景:桌面版升级后 daemon 换了端口,页面换了来源,本地存储是空的;daemon 的 state.json 里
// 存着用户之前设好的快捷键。
// 期望行为:恢复后用 daemon 里的快捷键并写回本地缓存,订阅者收到通知;不往 daemon 写任何东西。
// 回归防护:修之前只读本地存储,每次升级用户设好的快捷键都回到默认。
{
  const remote = daemon({ newSession: custom });
  const fresh = createShortcutStore(memory());
  let changed = 0;
  fresh.subscribe(() => changed++);
  assert.deepEqual(fresh.getSnapshot(), {});
  await fresh.restore(remote.remote);
  assert.deepEqual(fresh.getSnapshot(), { newSession: custom });
  assert.equal(changed, 1);
  assert.equal(remote.writes.length, 0);
}
// 触发场景:旧端口那个来源的本地存储里还留着过期的设置;用户之后在别的来源把快捷键全部恢复默认,
// daemon 里存的是 {}。
// 期望行为:{} 是有效值,以 daemon 为准,过期的本地值被清掉,不会被重新导入 daemon。
{
  const stale = withShortcut({ newSession: chord('KeyU') });
  const remote = daemon({});
  const store = createShortcutStore(stale);
  assert.equal(store.getSnapshot().newSession.code, 'KeyU');
  await store.restore(remote.remote);
  assert.deepEqual(store.getSnapshot(), {});
  assert.deepEqual(JSON.parse(stale.data.get(SHORTCUT_STORAGE_KEY)), {});
  assert.equal(remote.writes.length, 0);
}
// 触发场景:第一次用带这个修复的版本,daemon 里还没有快捷键;当前来源的本地存储里有用户的设置
// (还包含旧版本为让新默认键让位而临时置空的 forkSend)。
// 期望行为:把本地设置导入 daemon 一次(if_absent),写进去的是要落盘的那份,临时置空的项不写;
// 之后保存 / 清空都同步写给 daemon。
{
  const local = withShortcut({ newline: chord('Enter'), search: custom });
  const remote = daemon(null);
  const store = createShortcutStore(local);
  await store.restore(remote.remote);
  assert.deepEqual(remote.writes[0], { value: { newline: chord('Enter'), search: custom }, ifAbsent: true });
  assert.deepEqual(store.getSnapshot(), { newline: chord('Enter'), search: custom, forkSend: null });
  assert.equal(store.save('newSession', chord('KeyJ', { shiftKey: true })).ok, true);
  await store.flush();
  assert.deepEqual(remote.saved.newSession, chord('KeyJ', { shiftKey: true }));
  assert.equal(Object.hasOwn(remote.saved, 'forkSend'), false);
  assert.equal(store.clear('search').ok, true);
  await store.flush();
  assert.equal(remote.saved.search, null);
  assert.equal(remote.writes.at(-1).ifAbsent, false);
}
// 触发场景:页面刚打开、daemon 还没答复时用户就在设置里改了一个快捷键。
// 期望行为:读回来的旧值不覆盖用户刚改的,用户的改动写进 daemon。
{
  let answer;
  const remote = daemon({ newSession: custom });
  const read = remote.remote.read;
  remote.remote.read = () => new Promise((resolve) => { answer = () => resolve(read()); });
  const store = createShortcutStore(memory());
  const restoring = store.restore(remote.remote);
  assert.equal(store.save('focusInput', chord('KeyM')).ok, true);
  answer();
  await restoring;
  await store.flush();
  assert.deepEqual(store.getSnapshot(), { focusInput: chord('KeyM') });
  assert.deepEqual(remote.saved, { focusInput: chord('KeyM') });
}
// 触发场景:写 daemon 失败(daemon 正在重启);普通浏览器(不传 daemon)。
// 期望行为:本地照常保存、不报错;下一次保存时把最新的那份补写进 daemon。浏览器里 restore 什么都不做。
{
  const remote = daemon({});
  const store = createShortcutStore(memory());
  await store.restore(remote.remote);
  const write = remote.remote.write;
  remote.remote.write = async () => { throw new Error('daemon restarting'); };
  assert.equal(store.save('newSession', custom).ok, true);
  await store.flush().catch(() => {});
  assert.deepEqual(remote.saved, {});
  remote.remote.write = write;
  assert.equal(store.save('focusInput', chord('KeyM')).ok, true);
  await store.flush();
  assert.deepEqual(remote.saved, { newSession: custom, focusInput: chord('KeyM') });
  await createShortcutStore(memory()).restore(null);
}
console.log('[pass] editable shortcuts: persistence, conflicts, reset, storage failure, window sync, corruption, capture and contexts, daemon sync');
