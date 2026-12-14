import assert from 'node:assert/strict';
import { APP_SHORTCUTS, appShortcutContextAllows, filterShortcuts, matchAppShortcut, shortcutCatalog, shortcutLabel } from './appShortcuts.js';
import { nextReasoningEffort } from './modelReasoning.js';
import { isMacShortcutHost, shortcutDefaults, shortcutEventVariants, validateShortcut, captureShortcut, composerShortcutAction,
  createShortcutStore, effectiveShortcut, SHORTCUT_STORAGE_KEY } from './shortcutBindings.js';
import { isFindShortcut } from './globalFind.js';
import { isBlockedBrowserDefaultShortcut } from './browserDefaults.js';

const key = (code, extra = {}) => ({ code, ctrlKey: true, ...extra });
assert.equal(matchAppShortcut(key('BracketLeft')), 'revealPreviewFile');
assert.equal(matchAppShortcut(key('BracketLeft', { shiftKey: true })), null);
assert.equal(shortcutLabel('revealPreviewFile', false), 'Ctrl+[');
assert.equal(shortcutLabel('revealPreviewFile', true), '⌘ Cmd+Option+[');
assert.equal(matchAppShortcut(key('Minus')), 'forward');
assert.equal(matchAppShortcut(key('Minus', { key: '_', shiftKey: true })), 'back');
assert.equal(matchAppShortcut(key('Minus', { altKey: true })), null);
assert.equal(matchAppShortcut(key('Period', { altKey: true })), 'reasoningUp');
assert.equal(matchAppShortcut(key('Period', { altKey: true, shiftKey: true, key: '>' })), 'reasoningUp');
assert.equal(matchAppShortcut(key('Comma', { altKey: true, key: '<' })), 'reasoningDown');
assert.equal(matchAppShortcut({ ctrlKey: true, altKey: true, key: '>' }), 'reasoningUp');
assert.equal(matchAppShortcut(key('Period', { shiftKey: true })), 'stop');
assert.equal(matchAppShortcut(key('Period')), null);
assert.equal(matchAppShortcut(key('KeyK', { altKey: true })), null);
assert.equal(matchAppShortcut(key('KeyK', { shiftKey: true })), null);
for (const id of Object.keys(APP_SHORTCUTS)) {
  const spec = APP_SHORTCUTS[id];
  const event = key(spec.code, { key: spec.key, altKey: !!spec.alt, shiftKey: !!spec.shift });
  assert.equal(matchAppShortcut(event), id);
  assert.equal(matchAppShortcut({ ...event, isComposing: true }), null);
  assert.equal(matchAppShortcut({ ...event, keyCode: 229 }), null);
  assert.equal(matchAppShortcut({ ...event, getModifierState: () => true }), null);
  assert.equal(matchAppShortcut({ ...event, ctrlKey: false, metaKey: true }), spec.control ? null : id);
}
assert.equal(shortcutLabel('back', false), 'Ctrl+Shift+-');
assert.equal(shortcutLabel('reasoningUp', true), '⌘ Cmd+Option+>');
assert.equal(shortcutLabel('console', true), 'Ctrl+`');
assert.equal(shortcutLabel('dictation', true), '⌘ Cmd+D');
assert.equal(shortcutLabel('dictation', false), 'Ctrl+D');
assert.deepEqual(filterShortcuts(shortcutCatalog(false), '录音').map(row => row.id), ['dictation']);
assert.equal(appShortcutContextAllows('dictation', {closest: () => null}, {querySelectorAll: () => [{hidden:false,getClientRects:()=>[{}],matches:()=>false}]}), false);
assert.equal(shortcutLabel('previewPresentation', true), 'Ctrl+⌘ Cmd+F');
assert.equal(matchAppShortcut({ key: 'F11' }), null);
assert.equal(matchAppShortcut(key('F11', { shiftKey: true })), null);
assert.deepEqual(filterShortcuts(shortcutCatalog(false), 'ctrl + shift + -').map((x) => x.id), ['back']);
assert.deepEqual(filterShortcuts(shortcutCatalog(false), '思维 深度').map((x) => x.id), ['reasoningUp', 'reasoningDown']);
assert.equal(filterShortcuts(shortcutCatalog(false), '不存在的功能').length, 0);
const overlay = (selector, show = true) => ({ matches: (s) => s.includes(selector), getClientRects: () => show ? [{}] : [] });
const doc = (...overlays) => ({ querySelectorAll: () => overlays });
assert.equal(appShortcutContextAllows('revealPreviewFile', null, doc(overlay('dialog'))), false);
assert.equal(appShortcutContextAllows('revealPreviewFile', { closest: () => ({}) }, doc()), true);
assert.equal(appShortcutContextAllows('newSession', null, doc(overlay('dialog'))), false);
assert.equal(appShortcutContextAllows('newSession', null, doc(overlay('dialog', false))), true);
assert.equal(appShortcutContextAllows('shortcuts', null, doc(overlay('[data-settings-mask]'))), true);
assert.equal(appShortcutContextAllows('shortcuts', null, doc(overlay('[data-settings-mask]'), overlay('dialog'))), false);
assert.equal(appShortcutContextAllows('search', null, doc(overlay('[data-search-palette]'))), true);
const model = { provider: 'openai', reasoning: { supported: true, default_enabled: true,
  supported_efforts: ['max', 'low', 'high'], default_effort: 'high' } };
assert.equal(nextReasoningEffort(model, 1), 'max');
assert.equal(nextReasoningEffort(model, -1), 'low');
assert.equal(nextReasoningEffort(model, 1, 'max'), null);
assert.equal(nextReasoningEffort(model, -1, 'low'), null);
assert.equal(nextReasoningEffort(model, 1, 'low'), 'high');
assert.equal(nextReasoningEffort({ ...model, reasoning_effort: 'max' }, -1), 'high');
assert.equal(nextReasoningEffort(null, 1), null);
assert.equal(nextReasoningEffort({ ...model, reasoning: { ...model.reasoning, enabled: false } }, 1), null);
console.log('[pass] app shortcuts: exact bindings, platform labels, search, scopes and reasoning bounds');

assert.equal(isMacShortcutHost({ navigator: { userAgent: 'Mozilla/5.0 (Macintosh)' } }), true);
assert.equal(isMacShortcutHost({ navigator: { userAgentData: { platform: 'macOS' } } }), true);
assert.equal(isMacShortcutHost({ __ACECODE_OS__: 'linux', navigator: { platform: 'MacIntel' } }), false);
const previousWindow = globalThis.window;
try {
  globalThis.window = { __ACECODE_OS__: 'macos', __ACECODE_DESKTOP_SHELL__: true };
  const cmd = (code, extra) => ({ code, metaKey: true, ...extra });
  const fullScreen = cmd('KeyF', { key: 'f', ctrlKey: true });
  const defaults = shortcutDefaults();
  for (const [id, spec] of Object.entries(defaults)) {
    const variants = shortcutEventVariants(spec);
    assert.ok(variants.length, id);
    for (const event of variants) {
      if (id in APP_SHORTCUTS) assert.equal(matchAppShortcut(event), id);
      assert.equal(validateShortcut(id, captureShortcut(event)), null, id);
    }
  }
  assert.equal(shortcutLabel('newSession'), '⌘ Cmd+N');
  const macRows = shortcutCatalog();
  const searchIds = query => filterShortcuts(macRows, query).map(row => row.id);
  assert.deepEqual(searchIds('Command + N'), ['newSession']);
  assert.deepEqual(searchIds('⌘K'), ['search']);
  assert.deepEqual(searchIds('⌃⌘F'), ['previewPresentation']);
  assert.deepEqual(searchIds('Ctrl+⌘ Cmd+F'), ['previewPresentation']);
  assert.deepEqual(searchIds('Ctrl+Cmd+F'), ['previewPresentation']);
  assert.deepEqual(searchIds('⇧⌘T'), ['reopenPreviewTab']);
  assert.deepEqual(searchIds('⌥⌘['), ['revealPreviewFile']);
  assert.deepEqual(searchIds('⌘↩'), ['alternateSend']);
  assert.deepEqual(searchIds('Cmd+Option+Enter'), ['forkSend']);
  assert.deepEqual(searchIds('⌘'), searchIds('cmd'));
  assert.equal(composerShortcutAction(cmd('Enter'), true, {}), 'queue');
  assert.equal(composerShortcutAction(cmd('Enter', { altKey: true }), true, {}), 'fork');
  assert.equal(composerShortcutAction(cmd('Enter', { altKey: true, isComposing: true }), true, {}), null);
  assert.equal(matchAppShortcut(cmd('KeyB')), 'toggleSidebar');
  assert.equal(appShortcutContextAllows('toggleSidebar', { closest: s => s.includes('contenteditable') }, doc()), false);
  assert.equal(matchAppShortcut(cmd('BracketLeft')), 'back');
  assert.equal(matchAppShortcut(cmd('BracketRight')), 'forward');
  assert.equal(matchAppShortcut(cmd('Period')), 'stop');
  assert.equal(matchAppShortcut(cmd('KeyD')), 'dictation');
  assert.equal(matchAppShortcut(cmd('KeyD', { isComposing: true })), null);
  assert.equal(matchAppShortcut(cmd('BracketLeft', { altKey: true, key: '“', getModifierState: () => true })), 'revealPreviewFile');
  assert.equal(matchAppShortcut(fullScreen), 'previewPresentation');
  assert.equal(isFindShortcut(fullScreen), false);
  assert.equal(isFindShortcut(cmd('KeyF', { key: 'ф' })), true);
  assert.equal(isBlockedBrowserDefaultShortcut({ key: 'f', ctrlKey: true }), false);
  assert.equal(matchAppShortcut(key('Backquote')), 'console');
  assert.equal(matchAppShortcut(cmd('Backquote')), null);
  for (const code of ['KeyD', 'KeyK', 'BracketLeft']) assert.equal(matchAppShortcut(key(code)), null);
  for (const code of ['KeyQ', 'KeyH', 'KeyM', 'Space', 'KeyC', 'KeyW', 'Backquote']) {
    assert.equal(validateShortcut('search', captureShortcut(cmd(code))).reason, 'reserved', code);
  }
  assert.equal(validateShortcut('search', captureShortcut(fullScreen)).conflict, 'previewPresentation');
  assert.equal(validateShortcut('search', captureShortcut(cmd('Escape', { altKey: true }))).reason, 'reserved');
  const custom = captureShortcut(cmd('KeyJ', { ctrlKey: true }));
  const previous = { search: captureShortcut(cmd('BracketLeft')), focusInput: captureShortcut(cmd('KeyU')) };
  const storage = { data: JSON.stringify(previous),
    getItem(k) { assert.equal(k, SHORTCUT_STORAGE_KEY); return this.data; },
    setItem(k, value) { this.data = value; } };
  const store = createShortcutStore(storage);
  assert.deepEqual(store.getSnapshot(), { ...previous, back: null });
  assert.equal(effectiveShortcut('back', store.getSnapshot()), null);
  assert.equal(validateShortcut('search', previous.search, store.getSnapshot()), null);
  assert.equal(store.save('back', null).reason, 'conflict');
  assert.equal(store.save('search', custom).ok, true);
  const reloaded = createShortcutStore(storage);
  assert.deepEqual(reloaded.getSnapshot(), { ...previous, search: custom });
  assert.equal(effectiveShortcut('back', reloaded.getSnapshot()), defaults.back);
  assert.equal(reloaded.save('search', null).ok, true);
  assert.equal(effectiveShortcut('search', reloaded.getSnapshot()), defaults.search);
  globalThis.window = { navigator: { platform: 'MacIntel' } };
  assert.equal(matchAppShortcut(cmd('KeyN')), null);
  assert.equal(matchAppShortcut(cmd('KeyN', { altKey: true })), 'newSession');
  assert.equal(shortcutLabel('newSession'), '⌘ Cmd+Option+N');
} finally {
  if (previousWindow === undefined) delete globalThis.window;
  else globalThis.window = previousWindow;
}
console.log('[pass] Mac defaults, browser fallback, Option layouts, reserved keys and preference migration');
