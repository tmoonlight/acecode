import { isDismissShortcut } from '../lib/shortcutBindings.js';
import { useEffect, useLayoutEffect, useRef, useState } from 'react';
import { createPortal } from 'react-dom';
import { MAX_SELECTION_ANNOTATION_CHARS } from '../lib/selectionChatContext.js';
import { selectionActionPopoverPosition } from '../lib/selectionActionPopover.js';
import { VsIcon } from './Icon.jsx';

const ANNOTATING = 'ace-annotating'; // globals.css 里 ::highlight 的名字

export function SelectionActionPopover({
  snapshot,
  mode = 'actions',
  onStartAnnotation,
  onSubmitAnnotation,
  onCancel,
}) {
  const rootRef = useRef(null);
  const textareaRef = useRef(null);
  const [draft, setDraft] = useState('');
  const [position, setPosition] = useState(null);

  const snapshotKey = snapshot?.key || '';

  useEffect(() => {
    setDraft('');
  }, [snapshotKey]);

  useLayoutEffect(() => {
    if (!snapshot?.rect || !rootRef.current) return;
    const rect = rootRef.current.getBoundingClientRect();
    setPosition(selectionActionPopoverPosition(
      snapshot.rect,
      { width: rect.width, height: rect.height },
      { width: window.innerWidth, height: window.innerHeight },
      { anchorMode: snapshot.anchor === 'pointer' ? 'cursor' : 'selection' },
    ));
  }, [mode, snapshot?.anchor, snapshot?.rect, snapshotKey]);

  useEffect(() => {
    if (mode !== 'annotation') return;
    // 光标去了输入框之后,浏览器不再标出选中的文字,自己标着。
    const selection = window.getSelection();
    if (selection.rangeCount && !selection.isCollapsed) {
      window.CSS?.highlights?.set(ANNOTATING, new Highlight(selection.getRangeAt(0).cloneRange()));
    }
    const frame = window.requestAnimationFrame(() => {
      textareaRef.current?.focus();
    });
    return () => {
      window.cancelAnimationFrame(frame);
      window.CSS?.highlights?.delete(ANNOTATING);
    };
  }, [mode, snapshotKey]);

  useEffect(() => {
    if (!snapshot) return undefined;
    const handlePointerDown = (event) => {
      if (rootRef.current?.contains(event.target)) return;
      // The context menu captures the selected passage after this secondary press.
      onCancel?.({ preserveSelection: event.button === 2 && mode === 'actions' });
    };
    const handleResize = () => onCancel?.();
    const handleScroll = (event) => {
      if (rootRef.current?.contains(event.target)) return;
      onCancel?.();
    };
    document.addEventListener('pointerdown', handlePointerDown, true);
    document.addEventListener('scroll', handleScroll, true);
    window.addEventListener('resize', handleResize);
    return () => {
      document.removeEventListener('pointerdown', handlePointerDown, true);
      document.removeEventListener('scroll', handleScroll, true);
      window.removeEventListener('resize', handleResize);
    };
  }, [mode, onCancel, snapshot]);

  if (!snapshot || typeof document === 'undefined') return null;

  // 不写文字就是单纯引用。
  const submit = () => onSubmitAnnotation?.(draft.trim());

  const popover = (
    <div
      ref={rootRef}
      className="ace-selection-action-popover"
      data-ace-native-overlay="overlap"
      data-mode={mode}
      data-anchor={snapshot.anchor || 'selection'}
      data-placement={position?.placement || 'below'}
      style={{
        left: position?.left ?? snapshot.rect.left,
        top: position?.top ?? snapshot.rect.bottom + 8,
        visibility: position ? 'visible' : 'hidden',
      }}
      onMouseDown={(event) => {
        if (mode === 'actions') event.preventDefault();
      }}
    >
      {mode === 'annotation' ? (
        <div className="ace-selection-annotation-editor">
          <textarea
            ref={textareaRef}
            value={draft}
            rows={2}
            maxLength={MAX_SELECTION_ANNOTATION_CHARS}
            placeholder="批注（选填）"
            aria-label="批注"
            onChange={(event) => setDraft(event.target.value)}
            onKeyDown={(event) => {
              if (isDismissShortcut(event)) {
                event.preventDefault();
                onCancel?.();
              } else if (event.key === 'Enter' && !event.shiftKey) {
                event.preventDefault();
                submit();
              }
            }}
          />
          <div className="ace-selection-annotation-footer">
            <span>Shift+Enter 换行</span>
            <div className="ace-selection-annotation-actions">
              <button type="button" onClick={onCancel}>取消</button>
              <button type="button" className="is-primary" onClick={submit}>
                <span>添加</span>
                <span className="ace-action-shortcut-hint">Enter</span>
              </button>
            </div>
          </div>
        </div>
      ) : (
        <div className="ace-selection-action-buttons" role="toolbar" aria-label="选中文本操作">
          <button type="button" onClick={onStartAnnotation}>
            <VsIcon name="CommentAdd" size={16} />
            <span>添加批注</span>
          </button>
        </div>
      )}
    </div>
  );
  return createPortal(popover, document.body);
}
