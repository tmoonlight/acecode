// 两种预览共用的:撤销重做的按键和菜单、改动失败时的提示。
import { useCallback, useEffect, useRef } from 'react';
import { editProblemMessage } from '../../lib/documents/editProblems.js';
import { editingHistoryAction } from '../../lib/editingHistoryShortcuts.js';
import { isWindowsRedoKey } from '../../lib/htmlPageFrame.js';
import { isMacShortcutHost } from '../../lib/shortcutBindings.js';
import { toast } from '../Toast.jsx';

// 按的是撤销还是重做:undo、redo、ignore(改过快捷键后不再用的旧组合),都不是时为 null。
export function historyKey(event) {
  return editingHistoryAction(event) || (isWindowsRedoKey(event, isMacShortcutHost()) ? 'redo' : null);
}

export function useDocumentEditing({ store, shellRef }) {
  const editable = store?.status === 'ready' && store.editable;

  // 执行一次修改。做完把焦点留在预览里:点过的按钮消失之后,Ctrl+Z 还能用。
  const run = useCallback(async (change) => {
    const problem = await change();
    if (problem && problem.code !== 'empty') toast({ kind: 'err', text: editProblemMessage(problem) });
    if (!document.activeElement || document.activeElement === document.body) shellRef.current?.focus({ preventScroll: true });
  }, [shellRef]);

  const onKeyDown = (event) => {
    if (!editable || event.defaultPrevented) return;
    // 正在输入时撤销的是打的字。只是停在输入框里、还没开始改的(data-document-idle)撤销的是文件。
    if (event.target.closest('input, textarea, [contenteditable="true"]') && !event.target.hasAttribute('data-document-idle')) return;
    const history = historyKey(event.nativeEvent ?? event);
    if (!history) return;
    event.preventDefault();
    event.stopPropagation(); // 表格控件自己也认 Ctrl+Z
    if (history !== 'ignore') void run(() => store[history]());
  };

  // 点过的地方消失之后(页签、菜单),焦点落在整个页面上。最后点的是这个预览,就还是撤销它的。
  const onLostKey = useRef(null);
  onLostKey.current = onKeyDown;
  useEffect(() => {
    let inside = false;
    const onPointer = (event) => { inside = !!shellRef.current?.contains(event.target); };
    const onKey = (event) => { if (inside && event.target === document.body && shellRef.current?.offsetParent) onLostKey.current(event); };
    window.addEventListener('pointerdown', onPointer, true);
    window.addEventListener('keydown', onKey, true);
    return () => {
      window.removeEventListener('pointerdown', onPointer, true);
      window.removeEventListener('keydown', onKey, true);
    };
  }, [shellRef]);

  const menu = editable ? [
    { label: '撤销', icon: 'Undo', disabled: !store.canUndo || store.saving, onSelect: () => { void run(() => store.undo()); } },
    { label: '重做', icon: 'Redo', disabled: !(store.canRedo || store.discarded) || store.saving, onSelect: () => { void run(() => store.redo()); } },
  ] : [];
  return { editable, run, onKeyDown, menu };
}
