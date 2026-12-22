// 两种预览共用的:撤销重做的按键和菜单、对话页操作条里的「批注」、改动失败时的提示。
import { useCallback, useEffect } from 'react';
import { DOCUMENT_COMMENT_EVENT } from '../../lib/documents/documentContext.js';
import { editProblemMessage } from '../../lib/documents/documentComments.js';
import { editingHistoryAction } from '../../lib/editingHistoryShortcuts.js';
import { isWindowsRedoKey } from '../../lib/htmlPageFrame.js';
import { isMacShortcutHost } from '../../lib/shortcutBindings.js';
import { toast } from '../Toast.jsx';

export function useDocumentEditing({ store, shellRef, startComment }) {
  const editable = store?.status === 'ready' && store.editable;

  // 执行一次修改。做完把焦点留在预览里:按钮跟着批注一起消失之后,Ctrl+Z 还能用。
  const run = useCallback(async (change) => {
    const problem = await change();
    if (problem && problem.code !== 'empty') toast({ kind: 'err', text: editProblemMessage(problem) });
    if (!document.activeElement || document.activeElement === document.body) shellRef.current?.focus({ preventScroll: true });
  }, [shellRef]);

  useEffect(() => {
    if (!editable) return undefined;
    window.addEventListener(DOCUMENT_COMMENT_EVENT, startComment);
    return () => window.removeEventListener(DOCUMENT_COMMENT_EVENT, startComment);
  }, [editable, startComment]);

  const onKeyDown = (event) => {
    if (!editable || event.defaultPrevented) return;
    // 正在输入时撤销的是打的字。只是停在输入框里、还没开始改的(data-document-idle)撤销的是文件。
    if (event.target.closest('input, textarea, [contenteditable="true"]') && !event.target.hasAttribute('data-document-idle')) return;
    const history = editingHistoryAction(event.nativeEvent);
    if (!history && !isWindowsRedoKey(event.nativeEvent, isMacShortcutHost())) return;
    event.preventDefault();
    event.stopPropagation(); // 表格控件自己也认 Ctrl+Z
    if (history === 'undo') void run(() => store.undo());
    else if (history !== 'ignore') void run(() => store.redo());
  };

  const menu = [
    ...(editable ? [
      { label: '撤销', icon: 'Undo', disabled: !store.canUndo || store.saving, onSelect: () => { void run(() => store.undo()); } },
      { label: '重做', icon: 'Redo', disabled: !store.canRedo || store.saving, onSelect: () => { void run(() => store.redo()); } },
    ] : []),
    ...(store?.comments.length ? [
      { label: store.commentsHidden ? '显示批注' : '隐藏批注', icon: 'Comment', onSelect: () => store.showComments(store.commentsHidden) },
    ] : []),
  ];
  return { editable, run, onKeyDown, menu };
}
