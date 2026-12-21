import { readWithFallback, writeSafely } from './usePreference.js';
import { isDesktopShell } from './desktopShellMode.js';

const binding = (code, key, extra = {}) => Object.freeze({ code, key, ...extra });
export const APP_SHORTCUTS = Object.freeze({
  newSession: binding('KeyN', 'N', { alt: true }),
  focusInput: binding('KeyI', 'I', { alt: true }),
  dictation: binding('KeyD', 'D', { control: true }),
  toggleSidebar: binding('KeyB', 'B', { alt: true }),
  toggleRightPanel: binding('KeyE', 'E', { alt: true }),
  previewPresentation: binding('F11', 'F11', { control: true }),
  revealPreviewFile: binding('BracketLeft', '[', { control: true }),
  reopenPreviewTab: binding('KeyT', 'T', { shift: true }),
  settings: binding('Comma', ','), shortcuts: binding('Slash', '/'),
  stop: binding('Period', '.', { shift: true }),
  forward: binding('Minus', '-'), back: binding('Minus', '-', { shift: true }),
  reasoningUp: binding('Period', '>', { alt: true, optionalShift: true }),
  reasoningDown: binding('Comma', '<', { alt: true, optionalShift: true }),
  search: binding('KeyK', 'K'), console: binding('Backquote', '`', { control: true }),
});
export const CONTEXT_SHORTCUTS = Object.freeze({
  find: binding('KeyF', 'F', { optionalShift: true }),
  send: binding('Enter', 'Enter', { unmodified: true }),
  alternateSend: binding('Enter', 'Enter'),
  forkSend: binding('Enter', 'Enter', { alt: true }),
  newline: binding('Enter', 'Enter', { unmodified: true, shift: true }),
  historyPrevious: binding('ArrowUp', '↑', { unmodified: true }),
  historyNext: binding('ArrowDown', '↓', { unmodified: true }),
  save: binding('KeyS', 'S'),
  undo: binding('KeyZ', 'Z'),
  redo: binding('KeyZ', 'Z', { shift: true }),
  dismiss: binding('Escape', 'Esc', { unmodified: true }),
});
export const DEFAULT_SHORTCUTS = Object.freeze({ ...APP_SHORTCUTS, ...CONTEXT_SHORTCUTS });

// A Mac Control chord may be an editor or shell command (e.g. Ctrl+D, Ctrl+K).
// Keep it distinct from Command, including when both are required.
const macBinding = (code, key, extra = {}) => binding(code, key, { command: true, ...extra });
const MAC_ACTIONS = Object.freeze({
  newSession: macBinding('KeyN', 'N'),
  toggleSidebar: macBinding('KeyB', 'B'),
  dictation: macBinding('KeyD', 'D'),
  previewPresentation: macBinding('KeyF', 'F', { control: true }),
  revealPreviewFile: macBinding('BracketLeft', '[', { alt: true }),
  stop: macBinding('Period', '.'),
  back: macBinding('BracketLeft', '['),
  forward: macBinding('BracketRight', ']'),
});
const MAC_DEFAULTS = Object.freeze({
  ...Object.fromEntries(Object.entries(DEFAULT_SHORTCUTS).map(([id, spec]) => [
    id, spec.unmodified || spec.control ? spec : Object.freeze({ ...spec, command: true }),
  ])),
  ...MAC_ACTIONS,
});
// Browsers own Cmd+N for opening a new window.
const MAC_BROWSER_DEFAULTS = Object.freeze({ ...MAC_DEFAULTS, newSession: macBinding('KeyN', 'N', { alt: true }) });

export function shortcutDefaults(mac = isMacShortcutHost()) {
  if (!mac) return DEFAULT_SHORTCUTS;
  return isDesktopShell() ? MAC_DEFAULTS : MAC_BROWSER_DEFAULTS;
}
export const SHORTCUT_STORAGE_KEY = 'acecode.shortcuts.v1';
export const APP_SHORTCUT_BROWSER_GUARD = Symbol('ace-shortcut-browser-guard');
const EMPTY = Object.freeze({});
const KEY_NAMES = Object.freeze({
  Comma: ',', Period: '.', Slash: '/', Backslash: '\\', Semicolon: ';', Quote: "'",
  BracketLeft: '[', BracketRight: ']', Minus: '-', Equal: '=', Backquote: '`',
  Enter: 'Enter', Escape: 'Esc', Space: 'Space', Backspace: 'Backspace', Delete: 'Delete',
  ArrowUp: '↑', ArrowDown: '↓', ArrowLeft: '←', ArrowRight: '→',
  Home: 'Home', End: 'End', PageUp: 'PageUp', PageDown: 'PageDown', Insert: 'Insert',
});
const keyName = (code) => KEY_NAMES[code] || (/^Key[A-Z]$/.test(code) ? code.slice(3)
  : /^Digit[0-9]$/.test(code) ? code.slice(5) : /^F([1-9]|1[0-2])$/.test(code) ? code : '');
export function isMacShortcutHost(win = globalThis.window) {
  if (win?.__ACECODE_OS__) return win.__ACECODE_OS__ === 'macos';
  const nav = win?.navigator;
  return /Mac|iPhone|iPad/i.test(nav?.userAgentData?.platform || nav?.platform || nav?.userAgent || '');
}
const COMMAND_KEY_LABEL = '⌘ Cmd';
export const primaryKeyLabel = (mac = isMacShortcutHost()) => mac ? COMMAND_KEY_LABEL : 'Ctrl';

export function isShortcutRecording(event) {
  return !!event?.target?.closest?.('[data-shortcut-recorder]');
}
export function isShortcutComposing(event) {
  return !event || event.isComposing || event.nativeEvent?.isComposing
    || event.keyCode === 229 || event.which === 229 || event.nativeEvent?.keyCode === 229
    || event.nativeEvent?.which === 229
    // Some Mac browsers expose Option as AltGraph, even in a Command chord.
    || (event.getModifierState?.('AltGraph') && !(event.altKey && event.metaKey && isMacShortcutHost()));
}

// Recorded shortcuts are physical and exact. Defaults also allow key fallback.
export function matchesShortcutBinding(event, spec) {
  if (!spec || isShortcutComposing(event) || isShortcutRecording(event)) return false;
  if (spec.modifiers) {
    if (Boolean(event.ctrlKey) !== spec.modifiers.ctrl || Boolean(event.metaKey) !== spec.modifiers.meta) return false;
  } else if (spec.unmodified) {
    if (event.ctrlKey || event.metaKey) return false;
  } else if (spec.command) {
    if (!event.metaKey || Boolean(event.ctrlKey) !== Boolean(spec.control)) return false;
  } else if (spec.control ? (!event.ctrlKey || event.metaKey)
    : ((!event.ctrlKey && !event.metaKey) || (event.ctrlKey && event.metaKey))) return false;
  if (Boolean(event.altKey) !== Boolean(spec.alt)) return false;
  if (!spec.optionalShift && Boolean(event.shiftKey) !== Boolean(spec.shift)) return false;
  // Captured chords are physical and exact. Defaults retain their existing
  // logical-key fallback (including alternate layouts and the numpad minus).
  if (event.code === spec.code) return true;
  if (spec.modifiers && event.code) return false;
  const key = String(event.key || '').toLowerCase();
  const aliases = { Period: ['.', '>'], Comma: [',', '<'], Minus: ['-', '_'], Escape: ['escape', 'esc'],
    ArrowUp: ['arrowup', '↑'], ArrowDown: ['arrowdown', '↓'] };
  return key === spec.key.toLowerCase() || aliases[spec.code]?.includes(key) || false;
}

export function bindingLabel(spec, mac = isMacShortcutHost()) {
  if (!spec) return '';
  const modifiers = spec.modifiers
    ? [spec.modifiers.ctrl && 'Ctrl', spec.modifiers.meta && COMMAND_KEY_LABEL]
    : [spec.control && 'Ctrl', spec.command && COMMAND_KEY_LABEL,
      !spec.unmodified && !spec.control && !spec.command && primaryKeyLabel(mac)];
  return [...modifiers, spec.alt && (mac ? 'Option' : 'Alt'), spec.shift && 'Shift', spec.key].filter(Boolean).join('+');
}

export function captureShortcut(event) {
  if (isShortcutComposing(event) || event.repeat) return null;
  const code = event.code || (event.key === 'Escape' ? 'Escape' : event.key);
  const key = keyName(code);
  if (!key) return null;
  return { code, key, modifiers: { ctrl: !!event.ctrlKey, meta: !!event.metaKey },
    alt: !!event.altKey, shift: !!event.shiftKey };
}

export function shortcutEventVariants(spec) {
  const variants = [];
  for (const ctrlKey of [false, true]) for (const metaKey of [false, true]) {
    for (const altKey of [false, true]) for (const shiftKey of [false, true]) {
      const event = { key: spec.key, code: spec.code, ctrlKey, metaKey, altKey, shiftKey };
      if (matchesShortcutBinding(event, spec)) variants.push(event);
    }
  }
  return variants;
}

function validOverride(value) {
  return value && keyName(value.code) && value.key === keyName(value.code)
    && typeof value.modifiers?.ctrl === 'boolean' && typeof value.modifiers?.meta === 'boolean'
    && typeof value.alt === 'boolean' && typeof value.shift === 'boolean';
}

function keyReservation(id, spec) {
  const primary = spec.modifiers?.ctrl || spec.modifiers?.meta;
  const cmd = spec.modifiers?.meta;
  if (cmd && (!isMacShortcutHost() || ['KeyQ', 'Space', 'Backquote'].includes(spec.code)
      || (!spec.shift && !spec.modifiers.ctrl && ['KeyH', 'KeyM'].includes(spec.code))
      || (spec.alt && spec.code === 'Escape')
      || (spec.shift && /^Digit[3456]$/.test(spec.code)))) return 'reserved';
  const ownNewSession = id === 'newSession' && cmd && !spec.modifiers.ctrl && !spec.shift && isDesktopShell();
  const ownHistoryKey = spec.code === 'KeyZ' && ((id === 'undo' && !spec.shift) || (id === 'redo' && spec.shift));
  // 与浏览器一样用 Ctrl+Shift+T 重新打开关闭的标签页:它自己录回这个组合不算占用浏览器按键。
  const ownReopenKey = id === 'reopenPreviewTab' && spec.code === 'KeyT' && spec.shift;
  if (!primary && !spec.alt && !/^F\d+$/.test(spec.code)) {
    const allowed = { send: ['Enter'], newline: ['Enter'], historyPrevious: ['ArrowUp', 'ArrowDown'],
      historyNext: ['ArrowUp', 'ArrowDown'], dismiss: ['Escape'] };
    if (!allowed[id]?.includes(spec.code)) return 'modifier';
  }
  // These chords are browser/OS focus, editing or native-window commands.
  if (spec.code === 'Tab' || (spec.code === 'F11' && !primary && !spec.alt)
      || (spec.alt && spec.code === 'F4')
      || (primary && !spec.alt && !ownHistoryKey && !ownReopenKey && !ownNewSession && ['KeyC', 'KeyV', 'KeyX', 'KeyA', 'KeyZ', 'KeyY', 'KeyL', 'KeyT', 'KeyW', 'KeyN', 'KeyR', 'KeyO'].includes(spec.code))
      || (!primary && spec.alt && ['ArrowLeft', 'ArrowRight'].includes(spec.code))) return 'reserved';
  if (spec.code === 'F3' && id !== 'find') return 'reserved';
  return null;
}

export function shortcutBindingsConflict(a, b) {
  if (a.code !== b.code) return false;
  for (const ctrlKey of [false, true]) for (const metaKey of [false, true]) {
    for (const altKey of [false, true]) for (const shiftKey of [false, true]) {
      const event = { code: a.code, ctrlKey, metaKey, altKey, shiftKey };
      if (matchesShortcutBinding(event, a) && matchesShortcutBinding(event, b)) return true;
    }
  }
  return false;
}

export function validateShortcut(id, spec, overrides = EMPTY) {
  const defaults = shortcutDefaults();
  if (!Object.hasOwn(defaults, id)) return { reason: 'invalid' };
  if (spec !== defaults[id] && !validOverride(spec)) return { reason: 'invalid' };
  const reserved = spec.modifiers && keyReservation(id, spec);
  if (reserved) return { reason: reserved };
  for (const other of Object.keys(defaults)) {
    if (other === id) continue;
    const active = effectiveShortcut(other, overrides, defaults);
    if (active && shortcutBindingsConflict(spec, active)) return { reason: 'conflict', conflict: other };
  }
  return null;
}

function normalizeOverrides(value) {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return EMPTY;
  const result = {};
  for (const [id, spec] of Object.entries(value)) {
    if (!Object.hasOwn(DEFAULT_SHORTCUTS, id)) continue;
    // 存成 null = 用户在设置里清空了这个快捷键:不响应任何按键,也不占用按键。
    if (spec === null) { result[id] = null; continue; }
    if (!validOverride(spec) || keyReservation(id, spec)) continue;
    result[id] = Object.freeze({ code: spec.code, key: spec.key,
      modifiers: Object.freeze({ ctrl: spec.modifiers.ctrl, meta: spec.modifiers.meta }), alt: spec.alt, shift: spec.shift });
  }
  // An older custom chord can own a newly introduced default. Keep the
  // customization and leave only that default unassigned until it is released.
  // Recheck after removing a corrupt override since its default is now active.
  let removed;
  do {
    removed = false;
    for (const [id, spec] of Object.entries(result)) {
      if (!spec) continue;
      const issue = validateShortcut(id, spec, result);
      if (!issue) continue;
      const other = issue.conflict;
      const newDefault = ['alternateSend', 'forkSend'].includes(other)
        || (isMacShortcutHost() && Object.hasOwn(MAC_ACTIONS, other));
      if (!result[other] && newDefault) {
        result[other] = null;
      } else {
        delete result[id];
        removed = true;
      }
    }
  } while (removed);
  return Object.freeze(result);
}

// 写回存储的内容:有按键的自定义项,加上用户明确清空的项(存储里本来就是 null)。
// normalizeOverrides 为了让旧的自定义按键让出新默认键而临时置空的项不写回,
// 否则那个新默认键会被永久当成「已清空」。
function persistableOverrides(normalized, raw) {
  const explicit = raw && typeof raw === 'object' && !Array.isArray(raw) ? raw : EMPTY;
  return Object.fromEntries(Object.entries(normalized).filter(([id, spec]) => spec
    || (Object.hasOwn(explicit, id) && explicit[id] === null)));
}

const plainObject = (value) => !!value && typeof value === 'object' && !Array.isArray(value);

// 桌面版 daemon 每次升级都换端口,localStorage 按来源隔离,只存在本地的自定义快捷键会全部丢掉。
// restore(remote) 接上 daemon 的 state.json(GET / PUT /api/ui/desktop/shortcuts)后以它为准:
// daemon 有值(包括 {},即用户恢复了全部默认)就采用并写回本地缓存;daemon 还没有值时才把本地
// 的旧设置导入一次(if_absent)。之后每次保存 / 清空都把要落盘的那份(persistableOverrides)写给
// daemon;读取期间用户改过,以用户的为准。普通浏览器不传 remote,只存本地。
export function createShortcutStore(storage, events) {
  const readRaw = () => readWithFallback(SHORTCUT_STORAGE_KEY, EMPTY, null, storage);
  const read = () => normalizeOverrides(readRaw());
  let current = read();
  const drafts = new Map();
  const listeners = new Set();
  const notify = () => { for (const listener of listeners) listener(); };
  const onStorage = (event) => {
    if (event.key !== SHORTCUT_STORAGE_KEY && event.key !== null) return;
    current = read(); notify();
  };
  let remote = null;
  let restoration = null;
  let revision = 0;
  let pending = null;
  let pushing = null;
  async function pushPending() {
    while (pending) {
      const target = pending;
      const saved = await remote.write(target);
      if (!plainObject(saved)) throw new Error('Invalid saved shortcuts');
      if (pending === target) pending = null;
    }
  }
  function flush() {
    if (!remote) return Promise.resolve();
    if (!pushing && pending) pushing = pushPending().finally(() => { pushing = null; });
    return pushing || Promise.resolve();
  }
  function persisted(next) {
    revision += 1;
    pending = next;
    // 写 daemon 失败时 pending 留着,下一次保存或下一次 restore 会再写。
    void flush().catch(() => {});
  }
  async function restoreFrom(source) {
    remote = source;
    // 接上 daemon 之前本页已经改过:本页的为准,直接写给 daemon。
    if (pending) { await flush(); return; }
    const started = revision;
    let saved = await source.read();
    if (saved === null) {
      const local = readWithFallback(SHORTCUT_STORAGE_KEY, null, null, storage);
      if (plainObject(local)) {
        saved = await source.write(persistableOverrides(normalizeOverrides(local), local), { ifAbsent: true });
      }
    }
    if (revision !== started || !plainObject(saved)) return;
    writeSafely(SHORTCUT_STORAGE_KEY, saved, storage);
    current = normalizeOverrides(saved); notify();
  }
  return {
    restore(source) {
      if (!source) return Promise.resolve();
      if (!restoration) {
        restoration = restoreFrom(source).catch((error) => { restoration = null; throw error; });
      }
      return restoration;
    },
    flush,
    getSnapshot: () => current,
    getDraft: (id) => drafts.get(id),
    subscribe(listener) {
      if (!listeners.size) { events?.addEventListener('storage', onStorage); current = read(); }
      listeners.add(listener);
      return () => { listeners.delete(listener); if (!listeners.size) events?.removeEventListener('storage', onStorage); };
    },
    save(id, value) {
      // Read again before write so other windows' changes are not overwritten.
      const raw = readRaw();
      const latest = normalizeOverrides(raw);
      const original = shortcutDefaults()[id];
      const issue = validateShortcut(id, value || original, latest);
      if (issue) return { ok: false, ...issue };
      const next = persistableOverrides(latest, raw);
      if (value && value !== original) next[id] = value; else delete next[id];
      if (!writeSafely(SHORTCUT_STORAGE_KEY, next, storage)) {
        drafts.set(id, value || original);
        return { ok: false, reason: 'storage' };
      }
      drafts.delete(id);
      current = normalizeOverrides(next); notify();
      persisted(next);
      return { ok: true };
    },
    // 清空:这个动作不再有快捷键,直到用户重新录入或恢复默认。
    clear(id) {
      if (!Object.hasOwn(shortcutDefaults(), id)) return { ok: false, reason: 'invalid' };
      const raw = readRaw();
      const next = persistableOverrides(normalizeOverrides(raw), raw);
      next[id] = null;
      if (!writeSafely(SHORTCUT_STORAGE_KEY, next, storage)) return { ok: false, reason: 'storage' };
      drafts.delete(id);
      current = normalizeOverrides(next); notify();
      persisted(next);
      return { ok: true };
    },
  };
}

let singleton;
export function shortcutStore() {
  if (!singleton) {
    let storage = null;
    try { storage = globalThis.localStorage; } catch { /* Saving reports unavailable storage. */ }
    singleton = createShortcutStore(storage, globalThis.window);
  }
  return singleton;
}
export const getShortcutOverrides = () => shortcutStore().getSnapshot();
export function effectiveShortcut(id, overrides = getShortcutOverrides(), defaults = shortcutDefaults()) {
  return Object.hasOwn(overrides, id) ? overrides[id] : defaults[id];
}
export const isCustomShortcut = (id) => Object.hasOwn(getShortcutOverrides(), id);
export const isShortcut = (event, id) => matchesShortcutBinding(event, effectiveShortcut(id));
export const isDismissShortcut = (event) => isShortcut(event, 'dismiss');
export const shortcutEventConsumed = (event) => event.defaultPrevented
  && !(event.nativeEvent || event)[APP_SHORTCUT_BROWSER_GUARD];

export function composerShortcutAction(event, desktop = false, overrides = getShortcutOverrides()) {
  if (isShortcutComposing(event) || isShortcutRecording(event)) return null;
  const matches = (id) => matchesShortcutBinding(event, effectiveShortcut(id, overrides));
  const custom = (id) => Object.hasOwn(overrides, id);
  if (matches('send')) return 'send';
  if (matches('newline')) {
    // Preserve the editor's native Shift+Enter/soft-break behavior by default.
    if (!custom('newline') && event.key === 'Enter' && event.shiftKey
        && !event.ctrlKey && !event.metaKey && !event.altKey) return null;
    return 'newline';
  }
  if (matches('alternateSend')) return 'queue';
  if (matches('forkSend')) return 'fork';
  // An obsolete modified Enter must never fall through to ordinary send.
  if (event.key === 'Enter' && !event.shiftKey && !event.ctrlKey && !event.metaKey && !custom('send')) return 'send';
  if (custom('newline') && matchesShortcutBinding(event, CONTEXT_SHORTCUTS.newline)) return 'ignore';
  return null;
}
