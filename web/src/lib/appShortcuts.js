// Shared by keyboard dispatch, settings help and terminal forwarding.
import { APP_SHORTCUTS, bindingLabel, effectiveShortcut, getShortcutOverrides, isMacShortcutHost,
  matchesShortcutBinding, shortcutDefaults } from './shortcutBindings.js';
export { APP_SHORTCUTS, isMacShortcutHost } from './shortcutBindings.js';
export { APP_SHORTCUT_BROWSER_GUARD } from './shortcutBindings.js';
export function matchAppShortcut(event) {
  const overrides = getShortcutOverrides();
  const defaults = shortcutDefaults();
  for (const id of Object.keys(APP_SHORTCUTS)) {
    if (matchesShortcutBinding(event, effectiveShortcut(id, overrides, defaults))) return id;
  }
  return null;
}

export function shortcutLabel(id, mac = isMacShortcutHost()) {
  return bindingLabel(effectiveShortcut(id, undefined, shortcutDefaults(mac)), mac);
}

export function withAppShortcutHint(label, id) {
  return withShortcutKeysHint(label, [shortcutLabel(id)]);
}

// 「文案 (按键 / 按键)」;用户清空了的快捷键不出现,全空时只剩文案,不留空括号。
export function withShortcutKeysHint(label, keys) {
  const shown = (keys || []).filter(Boolean).join(' / ');
  return shown ? `${label} (${shown})` : label;
}

const visible = (element) => !element.hidden && element.getAttribute?.('aria-hidden') !== 'true'
  && (!element.getClientRects || element.getClientRects().length > 0);

export function appShortcutContextAllows(id, target, doc = globalThis.document) {
  const overlays = doc?.querySelectorAll?.(
    '[role="dialog"], [role="menu"], [data-ace-native-overlay="blocking"], [data-ace-native-overlay="overlap"][role="listbox"], [data-shortcut-menu="true"]',
  ) || [];
  for (const overlay of overlays) {
    if (!visible(overlay)) continue;
    if (['settings', 'shortcuts'].includes(id)
        && (overlay.matches?.('[data-settings-mask], [data-settings-window]'))) continue;
    if (id === 'search' && overlay.matches?.('[data-search-palette]')) continue;
    return false;
  }
  if (id === 'toggleSidebar' && isMacShortcutHost() && !getShortcutOverrides().toggleSidebar
      && target?.closest?.('[contenteditable="true"]:not([data-ace-rich-composer]), [data-slide-editor]')) return false;
  if (['reasoningUp', 'reasoningDown', 'stop', 'dictation', 'nextStep'].includes(id)) {
    if (target?.closest?.('.xterm, [data-side-chat-window], [data-ace-editable-preview-text], [data-slide-editor]')) return false;
    const editor = target?.closest?.('input, textarea, select, [contenteditable="true"]');
    if (editor && !editor.closest?.(id === 'dictation' ? '[data-speech-composer]' : '[data-main-composer="true"]')) return false;
  }
  return true;
}

export function shortcutCatalog(mac = isMacShortcutHost()) {
  const rows = [
    ['newSession', '会话操作', '新建会话', '在当前工作区新建会话'],
    ['focusInput', '会话操作', '聚焦消息输入框', '回到当前输入框，保留草稿'],
    ['stop', '会话操作', '停止当前会话执行', '等同当前会话的停止按钮'],
    ['reasoningUp', '会话操作', '增加思维深度', '逐档增加，到最高档停止'],
    ['reasoningDown', '会话操作', '降低思维深度', '逐档降低，到最低档停止'],
    ['forward', '界面导航', '前进', '前往导航历史中的下一项'],
    ['back', '界面导航', '后退', '返回导航历史中的上一项'],
    ['search', '界面导航', '全局搜索', '搜索会话、工作区和设置'],
    ['toggleSidebar', '界面导航', '展开／收起左侧项目栏', '切换项目和会话列表的显示'],
    ['toggleRightPanel', '界面导航', '展开／收起右侧面板', '切换文件及预览面板的显示'],
    ['previewPresentation', '界面导航', '全屏演示', '展开详情并隐藏两侧列表，再按一次还原'],
    ['revealPreviewFile', '界面导航', '在文件列表展示', '定位当前工作区内的活动文件并高亮'],
    ['reopenPreviewTab', '界面导航', '重新打开关闭的标签页', '按关闭的先后逐个恢复详情面板里关掉的标签页'],
    ['console', '界面导航', '展开／收起控制台', '控制台可用时生效'],
    ['settings', '界面导航', '打开设置', '打开设置窗口'],
    ['shortcuts', '界面导航', '打开快捷键页签', '进入快捷键并聚焦搜索栏'],
    ['find', '输入与编辑', '当前会话内查找', '在打开的会话中查找文本'],
    ['send', '输入与编辑', '发送消息', '在消息输入框中生效'],
    ['alternateSend', '输入与编辑', '插话或排队', '回复中执行另一种发送方式'],
    ['forkSend', '输入与编辑', '在分叉会话中发送', ''],
    ['dictation', '输入与编辑', '开始／停止录音', '语音识别启用后生效，停止后回填文字'],
    ['newline', '输入与编辑', '输入框换行', '在消息输入框中生效'],
    ['history', '输入与编辑', '浏览输入历史', '输入框为空时向上浏览，历史浏览中可向下返回'],
    ['save', '输入与编辑', '保存正在编辑的文件', '文件编辑器聚焦时生效'],
    ['undo', '输入与编辑', '撤销', ''],
    ['redo', '输入与编辑', '重做', ''],
    ['dismiss', '输入与编辑', '关闭当前浮层／弹窗', '优先关闭最上层可关闭的浮层'],
  ];
  return rows.map(([id, group, title, description]) => {
    const bindings = id === 'history' ? ['historyPrevious', 'historyNext'] : [id];
    return { id, group, title, description, bindings, keys: bindings.map((key) => shortcutLabel(key, mac)).join(' / ') };
  });
}

function normalizeShortcutSearch(value) {
  const symbols = { '⌘': 'cmd', '⌃': 'ctrl', '⌥': 'option', '⇧': 'shift', '↩': 'enter' };
  const order = ['ctrl', 'cmd', 'option', 'shift'];
  return String(value || '').normalize('NFKC').toLowerCase().trim()
    .replace(/command/g, 'cmd').replace(/⌘\s*cmd/g, 'cmd').replace(/control/g, 'ctrl')
    .replace(/\s*\+\s*/g, '+')
    .replace(/[⌘⌃⌥⇧↩]/g, (symbol, offset, text) =>
      symbols[symbol] + (text[offset + 1] && !/[+\s]/.test(text[offset + 1]) ? '+' : ''))
    // Apple-style ⇧⌘T and Cmd+Shift+T describe the same chord.
    .replace(/(?:(?:ctrl|cmd|option|shift)\+){2,}/g, (prefix) =>
      order.filter(modifier => prefix.includes(modifier)).join('+') + '+');
}

export function filterShortcuts(rows, query) {
  const words = normalizeShortcutSearch(query).split(/\s+/).filter(Boolean);
  if (!words.length) return rows;
  return rows.filter((row) => {
    const text = normalizeShortcutSearch([row.title, row.description, row.group, row.keys, row.id].join(' '));
    return words.every((word) => text.includes(word));
  });
}
