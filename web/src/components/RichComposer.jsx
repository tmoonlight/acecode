import { composerShortcutAction, shortcutEventConsumed } from '../lib/shortcutBindings.js';
import { offerInvitation } from '../lib/sharingEvents.js';
import { handleEditorHistoryKey } from '../lib/editingHistoryShortcuts.js';
import {
  forwardRef,
  useCallback,
  useEffect,
  useImperativeHandle,
  useLayoutEffect,
  useMemo,
  useRef,
  useState,
} from 'react';
import {
  createEditor,
  Editor,
  Point,
  Range,
  Transforms,
} from 'slate';
import {
  Editable,
  ReactEditor,
  Slate,
  useFocused,
  useSelected,
  useSlate,
  withReact,
} from 'slate-react';
import {
  HistoryEditor,
  withHistory,
} from 'slate-history';
import { clsx } from '../lib/format.js';
import { isDesktopShell } from '../lib/desktopShellMode.js';
import {
  clipboardHasTextFormat,
  COMPOSER_EXTERNAL_SYNC_ACTIONS,
  appendComposerLocalEcho,
  classifyComposerExternalSync,
  composerAdjacentAttachmentPath,
  composerAdjacentTagDeletionRange,
  composerAttachmentItemsSignature,
  composerAttachmentTag,
  composerContentFromDocument,
  composerDocumentFromContent,
  composerSkillTag,
  composerPathTag,
  composerSessionTagForReference,
  composerDocumentFromText,
  composerInlineTagRanges,
  composerPlainTextRangeFromSelection,
  composerSelectionFromPlainTextRange,
  composerSelectionForTextReplacement,
  composerTextFromDocument,
  isComposerAttachmentTag,
  isComposerCommandTag,
  isComposerSkillTag,
  isComposerInlineTag,
  isComposerPathTag,
  isComposerSessionTag,
  normalizeComposerPlainText,
  plainTextFromClipboardData,
} from '../lib/richComposerModel.js';
import {
  normalizeComposerContent,
  composerContentSignature,
  composerContentText,
  composerContentClipboardText,
} from '../lib/composerContent.js';
import { filesFromTransfer, readComposerClipboardData } from '../lib/composerFileTransfer.js';
import { clipboardImagesAreTextSnapshot } from '../lib/clipboardTextSnapshot.js';
import { isPasteBlockPart, shouldFoldPastedText } from '../lib/pastedText.js';
import { composerSelectedTag, composerTagSelection } from '../lib/composerSelection.js';
import { composerDomSelectionToAdopt } from '../lib/composerDomSelection.js';
import { bindComposerFocusReturn, syncComposerFocus } from '../lib/composerFocusReturn.js';
import { synchronizeComposerLeadingCommand } from '../lib/composerCommandSync.js';
import {
  RICH_COMPOSER_CONTEXT_PASTE_ACTIONS,
  RICH_COMPOSER_CONTEXT_PASTE_EVENT,
} from '../lib/richComposerContextPaste.js';
import { slashCommandKindPresentation } from '../lib/slashCommands.js';
import { basenameForPath } from '../lib/selectionChatContext.js';
import { formatPathReference } from '../lib/pathReference.js';
import { CommandGlyph, FileTypeIcon, VsIcon } from './Icon.jsx';

function withComposerInlineTags(editor) {
  const { isInline, isVoid, markableVoid } = editor;
  editor.isInline = (element) => (
    isComposerInlineTag(element) ? true : isInline(element)
  );
  editor.isVoid = (element) => (
    isComposerInlineTag(element) ? true : isVoid(element)
  );
  editor.markableVoid = (element) => (
    isComposerInlineTag(element) ? false : markableVoid?.(element) || false
  );
  for (const method of ['insertText', 'insertFragment', 'insertBreak', 'insertSoftBreak']) {
    const insert = editor[method];
    editor[method] = (...args) => {
      const tag = composerSelectedTag(editor);
      if (tag) Transforms.select(editor, composerTagSelection(editor, tag[1]));
      insert(...args);
    };
  }
  return editor;
}

function commandTagTitle(command) {
  const presentation = slashCommandKindPresentation(command);
  return command?.description || presentation.label || command?.name || command?.token || '';
}

function CommandTagElement({ attributes, children, element, selected }) {
  const displayName = String(element?.name || element?.token || '').replace(/^\/+/, '');
  return (
    <span
      {...attributes}
      contentEditable={false}
      draggable={false}
      data-composer-inline-tag={isComposerSkillTag(element) ? 'skill' : 'command'}
      data-composer-selected={selected || undefined}
      data-slash-chip-kind={element?.kind || 'skill'}
      className="ace-slate-inline-tag"
      title={commandTagTitle(element)}
      onDragStart={(event) => event.preventDefault()}
    >
      {children}
      <span className="ace-cmd-token">
        <CommandGlyph kind={element?.kind || 'skill'} command={element?.name} size="1em" className="ace-cmd-token-glyph" />
        <span className="ace-cmd-token-name">{displayName}</span>
      </span>
    </span>
  );
}

function PathTagElement({ attributes, children, element, selected }) {
  const path = String(element?.path || element?.token || '').replace(/^@(?:"(.*)"|(.*))$/, '$1$2');
  return (
    <span
      {...attributes}
      contentEditable={false}
      draggable={false}
      data-composer-inline-tag="path"
      data-composer-selected={selected || undefined}
      className="ace-slate-inline-tag ace-slate-path-tag"
      title={element?.token || path}
      onDragStart={(event) => event.preventDefault()}
    >
      {children}
      <span className="ace-cmd-token ace-file-token">
        {element?.directory
          ? <VsIcon name="folder" size="1em" className="ace-cmd-token-glyph" />
          : <FileTypeIcon path={path} size="1em" className="ace-cmd-token-glyph" glyphClassName="ace-file-type-glyph" />}
        <span className="ace-cmd-token-name">{basenameForPath(path)}</span>
      </span>
    </span>
  );
}

function SessionTagElement({ attributes, children, element, selected }) {
  const title = String(element?.title || element?.sessionId || '');
  const workspaceName = String(element?.workspaceName || '');
  return (
    <span
      {...attributes}
      contentEditable={false}
      draggable={false}
      data-composer-inline-tag="session"
      data-composer-selected={selected || undefined}
      className="ace-slate-inline-tag ace-slate-session-tag"
      title={workspaceName ? `${title} · ${workspaceName}` : title}
      onDragStart={(event) => event.preventDefault()}
    >
      {children}
      <span className="ace-cmd-token">
        <VsIcon name="newSession" size="1em" className="ace-cmd-token-glyph" />
        <span className="ace-cmd-token-name">{title}</span>
      </span>
    </span>
  );
}

function AttachmentTagElement({
  attributes,
  children,
  element,
  selected,
  onPreviewAttachment,
  onRemoveAttachment,
}) {
  const name = String(element?.name || 'attachment');
  const filename = basenameForPath(name);
  const label = element?.uploading ? `${filename} 上传中` : filename;
  const previewable = element?.kind === 'image' && !!element?.url;
  const attachmentKey = String(element?.attachmentKey || '');
  return (
    <span
      {...attributes}
      contentEditable={false}
      draggable={false}
      data-composer-inline-tag="attachment"
      data-composer-selected={selected || undefined}
      data-desktop-attachment-id={`composer:${attachmentKey}`}
      data-desktop-attachment-name={name}
      data-desktop-attachment-url={element?.url || undefined}
      data-desktop-attachment-path={element?.path || undefined}
      data-desktop-attachment-preview-url={element?.url || undefined}
      data-desktop-attachment-mutable="true"
      className={clsx(
        'group ace-slate-inline-tag ace-slate-attachment-tag',
        element?.uploading && 'is-uploading',
        previewable && 'is-previewable',
      )}
      title={element?.sourcePath || name}
      onDoubleClick={previewable ? () => onPreviewAttachment?.(element) : undefined}
      onDragStart={(event) => event.preventDefault()}
    >
      {children}
      <span className="ace-cmd-token ace-file-token">
        <FileTypeIcon path={name} size="1em" className="ace-cmd-token-glyph" glyphClassName="ace-file-type-glyph" />
        <span className="ace-cmd-token-name ace-slate-attachment-name">{label}</span>
        <button
          type="button"
          contentEditable={false}
          className="ace-slate-attachment-remove"
          aria-label="移除附件"
          onMouseDown={(event) => {
            event.preventDefault();
            event.stopPropagation();
          }}
          onClick={(event) => {
            event.preventDefault();
            event.stopPropagation();
            onRemoveAttachment?.(attachmentKey, element);
          }}
        >
          <VsIcon name="close" size={9} />
        </button>
      </span>
    </span>
  );
}

function ComposerElement({ onPreviewAttachment, onRemoveAttachment, ...props }) {
  const selected = useSelected();
  const focused = useFocused();
  const tagProps = { ...props, selected: selected && focused };
  if (isComposerAttachmentTag(props.element)) {
    return (
      <AttachmentTagElement
        {...tagProps}
        onPreviewAttachment={onPreviewAttachment}
        onRemoveAttachment={onRemoveAttachment}
      />
    );
  }
  if (isComposerCommandTag(props.element) || isComposerSkillTag(props.element)) return <CommandTagElement {...tagProps} />;
  if (isComposerPathTag(props.element)) return <PathTagElement {...tagProps} />;
  if (isComposerSessionTag(props.element)) return <SessionTagElement {...tagProps} />;
  return (
    <div {...props.attributes} className="ace-slate-composer-paragraph">
      {props.children}
    </div>
  );
}

// Subscribes to every editor change like <Editable>, so its layout effect runs
// in the same commit after Editable has written the new state into the DOM.
function ComposerRenderSentinel({ onRendered }) {
  useSlate();
  useLayoutEffect(() => {
    onRendered();
  });
  return null;
}

function currentPlainSelection(document, selection) {
  if (!selection) {
    const end = composerTextFromDocument(document).length;
    return { start: end, end, direction: 'none' };
  }
  return composerPlainTextRangeFromSelection(document, selection);
}

function legalComposerDocument(document) {
  return Array.isArray(document) && document.length > 0
    ? document
    : composerDocumentFromText('');
}

function safeDeselectEditor(editor) {
  if (!editor.selection) return;
  try {
    Transforms.deselect(editor);
  } catch {
    // A broken root can leave a stale [0, 0] selection. Clear it before
    // applying recovery operations so the invalid point cannot escape.
    editor.selection = null;
  }
}

function ensureLegalEditorDocument(editor, { selectEnd = true } = {}) {
  const fallbackDocument = composerDocumentFromText('');
  try {
    HistoryEditor.withoutSaving(editor, () => {
      Editor.withoutNormalizing(editor, () => {
        safeDeselectEditor(editor);
        if (!Array.isArray(editor.children) || editor.children.length === 0) {
          Transforms.insertNodes(editor, fallbackDocument, { at: [0] });
        }
        const recoveryDocument = legalComposerDocument(editor.children);
        const recoveryText = composerTextFromDocument(recoveryDocument);
        const offset = selectEnd ? recoveryText.length : 0;
        Transforms.select(editor, composerSelectionFromPlainTextRange(
          recoveryDocument,
          offset,
          offset,
        ));
      });
    });
  } catch {
    // Last-resort state repair. This branch is only reachable after Slate
    // transforms themselves failed; keeping a legal root prevents a React
    // white screen and lets the next semantic sync rebuild the real draft.
    editor.children = fallbackDocument;
    editor.selection = composerSelectionFromPlainTextRange(fallbackDocument, 0, 0);
    try { editor.onChange(); } catch {}
  }
}

function replaceEditorDocument(editor, nextDocument, {
  selection = null,
  selectEnd = true,
  clearHistory = false,
  undoable = false,
} = {}) {
  const replacementDocument = legalComposerDocument(nextDocument);
  const nextText = composerTextFromDocument(replacementDocument);
  const plainSelection = selection || {
    start: selectEnd ? nextText.length : 0,
    end: selectEnd ? nextText.length : 0,
    direction: 'none',
  };
  const slateSelection = composerSelectionFromPlainTextRange(
    replacementDocument,
    plainSelection.start,
    plainSelection.end,
    plainSelection.direction,
  );

  let replaced = false;
  try {
    const applyReplacement = () => {
      Editor.withoutNormalizing(editor, () => {
        // Keep the original selection in the undo batch for user-triggered
        // replacements. External draft hydration still resets without saving.
        if (!undoable) safeDeselectEditor(editor);
        const previousRootCount = Array.isArray(editor.children) ? editor.children.length : 0;
        // Insert first so the Slate root is never empty, even while switching
        // from a corrupted or empty draft.
        Transforms.insertNodes(editor, replacementDocument, { at: [previousRootCount] });
        for (let index = previousRootCount - 1; index >= 0; index -= 1) {
          Transforms.removeNodes(editor, { at: [index] });
        }
        Transforms.select(editor, slateSelection);
      });
    };
    if (undoable) HistoryEditor.withNewBatch(editor, applyReplacement);
    else HistoryEditor.withoutSaving(editor, applyReplacement);
    replaced = true;
  } catch {
    ensureLegalEditorDocument(editor, { selectEnd });
  }

  if (clearHistory && !undoable && HistoryEditor.isHistoryEditor(editor)) {
    editor.history.undos.splice(0);
    editor.history.redos.splice(0);
  }
  return replaced;
}

function deleteAdjacentTag(editor, direction) {
  const range = composerAdjacentTagDeletionRange(editor.children, editor.selection, direction);
  if (!range) return false;
  const tag = composerInlineTagRanges(editor.children).find((item) => item.start === range.start);
  if (!tag) return false;
  // Plain offsets collapse every attachment to zero characters. Delete the
  // actual tag path so an adjacent file cannot be swept into the same range.
  HistoryEditor.withNewBatch(editor, () => {
    Editor.withoutNormalizing(editor, () => {
      const [blockIndex, childIndex] = tag.path;
      const following = editor.children[blockIndex]?.children[childIndex + 1];
      if (typeof following?.text === 'string' && /^[ \t]/.test(following.text)) {
        const path = [blockIndex, childIndex + 1];
        Transforms.delete(editor, { at: {
          anchor: { path, offset: 0 }, focus: { path, offset: 1 },
        } });
      }
      Transforms.removeNodes(editor, { at: tag.path });
    });
  });
  return true;
}

function insertPlainText(editor, text) {
  const parts = normalizeComposerPlainText(text).split('\n');
  HistoryEditor.withNewBatch(editor, () => {
    const tag = composerSelectedTag(editor);
    if (tag) Transforms.select(editor, composerTagSelection(editor, tag[1]));
    parts.forEach((part, index) => {
      if (index > 0) editor.insertBreak();
      if (part) Transforms.insertText(editor, part);
    });
  });
}

function deleteSelectedPlainText(editor) {
  if (!editor.selection) return false;
  const tag = composerSelectedTag(editor);
  if (tag) {
    HistoryEditor.withNewBatch(editor, () => Transforms.removeNodes(editor, { at: tag[1] }));
    return true;
  }
  if (Range.isCollapsed(editor.selection)) return false;
  // Slate ranges distinguish both sides of zero-text attachments. Converting
  // through character offsets here would omit files from mixed selections.
  Transforms.delete(editor);
  return true;
}

const COMPOSER_CLIPBOARD_TYPE = 'application/x-acecode-composer-content';

function writeSelectedPlainText(event, editor) {
  if (!editor.selection) return false;
  const tag = composerSelectedTag(editor);
  if (!tag && Range.isCollapsed(editor.selection)) return false;
  const content = composerContentFromDocument(tag
    ? [{ type: 'paragraph', children: [tag[0]] }]
    : Editor.fragment(editor, editor.selection));
  try {
    event.clipboardData?.setData('text/plain', composerContentClipboardText(content));
    event.clipboardData?.setData(COMPOSER_CLIPBOARD_TYPE, JSON.stringify(content));
  } catch {
    return false;
  }
  event.preventDefault();
  return true;
}

function removeAttachmentReference(editor, attachmentKey, occurrencePath = null) {
  HistoryEditor.withNewBatch(editor, () => {
    Transforms.removeNodes(editor, {
      at: occurrencePath || [],
      match: (node) => isComposerAttachmentTag(node) && (!attachmentKey || node.attachmentKey === attachmentKey),
    });
  });
}

function insertComposerContent(editor, content, commands, attachments) {
  const normalized = normalizeComposerContent(content);
  if (!normalized) return false;
  // Clipboard references must resolve in this composer's resource registry.
  // A different session can still paste the readable text fallback.
  if (normalized.parts.some((part) => part.type === 'attachment' && !attachments.some((record, index) => (
    composerAttachmentTag(record, index).attachmentKey === part.key
    || (part.id && record.id === part.id)
  )))) return false;
  HistoryEditor.withNewBatch(editor, () => {
    editor.insertFragment(composerDocumentFromContent(normalized, commands, attachments));
  });
  return true;
}

// Structured clipboard content (copied from another composer) can carry text
// long enough to freeze Slate, or paste blocks. Text parts that reach the fold
// threshold and inline `pasted_text` parts are handed to `fold` one by one;
// file-block attachment parts are dropped (their ids belong to another session).
// Returns {rest, folded}: `rest` is what may still enter the editor.
function takeLargeClipboardParts(content, fold) {
  let folded = false;
  const parts = [];
  for (const part of content.parts) {
    if (part.type === 'attachment' && isPasteBlockPart(part)) {
      folded = true;
      continue;
    }
    if ((part.type === 'pasted_text' || (part.type === 'text' && shouldFoldPastedText(part.text)))
      && fold(part.text)) {
      folded = true;
      continue;
    }
    // A block nobody took (no handler) can only enter the editor as plain text.
    parts.push(part.type === 'pasted_text' ? { type: 'text', text: part.text } : part);
  }
  return { rest: normalizeComposerContent({ ...content, parts }), folded };
}

function replaceComposerTextPreservingReferences(editor, nextText, commands, replacementRange) {
  const previous = composerTextFromDocument(editor.children);
  if (previous === nextText) return composerContentFromDocument(editor.children);
  let start = 0;
  while (start < previous.length && start < nextText.length && previous[start] === nextText[start]) start += 1;
  let end = previous.length;
  let nextEnd = nextText.length;
  while (end > start && nextEnd > start && previous[end - 1] === nextText[nextEnd - 1]) {
    end -= 1;
    nextEnd -= 1;
  }
  // A completed @ query must be parsed with its prefix intact. A minimal text
  // diff would keep the old @ and parse only "session:..." or a path suffix.
  const rangeBegin = replacementRange?.begin;
  const rangeEnd = replacementRange?.end;
  const replacementEnd = rangeEnd + nextText.length - previous.length;
  if (Number.isInteger(rangeBegin) && Number.isInteger(rangeEnd)
    && rangeBegin >= 0 && rangeEnd >= rangeBegin && rangeEnd <= previous.length
    && replacementEnd >= rangeBegin && replacementEnd <= nextText.length
    && previous.slice(0, rangeBegin) === nextText.slice(0, rangeBegin)
    && previous.slice(rangeEnd) === nextText.slice(replacementEnd)) {
    start = rangeBegin;
    end = rangeEnd;
    nextEnd = replacementEnd;
  }
  const current = currentPlainSelection(editor.children, editor.selection);
  const preserveActualCaret = editor.selection && Range.isCollapsed(editor.selection)
    && start === end && current.start === start;
  HistoryEditor.withNewBatch(editor, () => {
    if (!preserveActualCaret) Transforms.select(editor, composerSelectionForTextReplacement(editor.children, start, end));
    const inserted = nextText.slice(start, nextEnd);
    if (inserted) Transforms.insertFragment(editor, replacementRange?.plainText
      ? composerDocumentFromContent({ version: 1, parts: [{ type: 'text', text: inserted }] }, commands)
      : composerDocumentFromText(inserted, commands));
    else Transforms.delete(editor);
  });
  return composerContentFromDocument(editor.children);
}

function ComposerPlaceholder({ attributes, children, className, suggested, onHeight }) {
  const nodeRef = useRef(null);
  const attach = useCallback((node) => {
    nodeRef.current = node;
    if (typeof attributes.ref === 'function') attributes.ref(node);
    else if (attributes.ref) attributes.ref.current = node;
  }, [attributes.ref]);
  useLayoutEffect(() => {
    const node = nodeRef.current;
    if (!suggested || !node) return;
    const measure = () => onHeight(Math.ceil(node.getBoundingClientRect().height));
    measure();
    const observer = new ResizeObserver(measure);
    observer.observe(node);
    return () => observer.disconnect();
  }, [children, suggested, onHeight]);
  return (
    <span {...attributes} ref={attach} className={className}
      style={suggested ? { ...attributes.style, opacity: 1 } : attributes.style}>
      {children}
      {suggested && (
        <kbd aria-hidden="true" className="ml-1.5 inline-block align-middle whitespace-nowrap rounded border border-border bg-surface-alt px-1 font-sans text-[11px] leading-[14px]">
          Tab
        </kbd>
      )}
    </span>
  );
}

function RichComposerShell({
  value,
  composerContent = null,
  onComposerContentChange,
  syncKey = '',
  commands,
  attachments = [],
  disabled,
  placeholder,
  suggestedPlaceholder = false,
  'aria-label': ariaLabel,
  'aria-description': ariaDescription,
  'aria-keyshortcuts': ariaKeyShortcuts,
  className,
  placeholderClassName,
  style,
  onChange,
  onKeyDown,
  onCompositionStart,
  onCompositionEnd,
  onSubmit,
  submitOnEnter = true,
  onPasteFiles,
  onPasteFilesystemItems,
  onLargeTextPaste,
  onPreviewAttachment,
  onRemoveAttachment,
  allowNativeFilesystemDrop = false,
  isComposingKeyEvent,
  onSelectionChange,
}, ref) {
  const normalizedValue = normalizeComposerPlainText(value);
  const externalContent = normalizeComposerContent(composerContent);
  const hasExternalContent = !!externalContent && composerContentText(externalContent) === normalizedValue;
  const externalSignature = hasExternalContent ? composerContentSignature(externalContent) : normalizedValue;
  const contentPropRef = useRef(null);
  contentPropRef.current = hasExternalContent ? externalContent : null;
  const normalizedSyncKey = String(syncKey ?? '');
  const syncIdentityRef = useRef({ key: normalizedSyncKey, generation: 0 });
  if (syncIdentityRef.current.key !== normalizedSyncKey) {
    syncIdentityRef.current = {
      key: normalizedSyncKey,
      generation: syncIdentityRef.current.generation + 1,
    };
  }
  const activeSyncGeneration = syncIdentityRef.current.generation;
  const commandsRef = useRef(commands);
  commandsRef.current = commands;
  const attachmentsRef = useRef(attachments);
  attachmentsRef.current = attachments;
  const initialValueRef = useRef(null);
  if (!initialValueRef.current) {
    initialValueRef.current = hasExternalContent
      ? composerDocumentFromContent(externalContent, commands, attachments)
      : composerDocumentFromText(normalizedValue, commands, attachments);
  }
  const renderPendingRef = useRef(false);
  const editor = useMemo(() => {
    const instance = withComposerInlineTags(withHistory(withReact(createEditor())));
    const { onChange } = instance;
    instance.onChange = (options) => {
      // Cleared by ComposerRenderSentinel once React has rendered this change.
      renderPendingRef.current = true;
      onChange(options);
    };
    return instance;
  }, []);
  const markEditorRendered = useCallback(() => {
    renderPendingRef.current = false;
  }, []);
  const editableRef = useRef(null);
  const pointerSelectionRef = useRef(null);
  const seenAttachmentKeysRef = useRef(new Set(attachments.map((item, index) => composerAttachmentTag(item, index).attachmentKey)));
  const pendingAttachmentSelectionRef = useRef(null);
  const pendingFileTransfersRef = useRef(new Set());
  const disabledRef = useRef(disabled);
  disabledRef.current = disabled;
  const latestTextRef = useRef(composerTextFromDocument(initialValueRef.current));
  const documentSyncGenerationRef = useRef(activeSyncGeneration);
  const lastExternalStateRef = useRef({
    generation: activeSyncGeneration,
    text: externalSignature,
  });
  const localEchoStateRef = useRef({
    generation: activeSyncGeneration,
    values: [],
  });
  const compositionStateRef = useRef({ active: false, settling: false });
  const compositionSettleTimerRef = useRef(0);
  const handledPasteEventsRef = useRef(new WeakSet());
  const pasteBeforeInputGuardRef = useRef(0);
  const [syncRevision, setSyncRevision] = useState(0);
  const [suggestionHeight, setSuggestionHeight] = useState(0);
  const selectionRef = useRef({
    start: latestTextRef.current.length,
    end: latestTextRef.current.length,
    direction: 'none',
  });

  const commandSignature = useMemo(
    () => (Array.isArray(commands) ? commands : [])
      .map((command) => [
        command?.token || '',
        command?.name || '',
        command?.kind || '',
        command?.description || '',
        Array.isArray(command?.aliases) ? command.aliases.join(',') : '',
      ].join(':'))
      .join('\n'),
    [commands],
  );
  const attachmentSignature = useMemo(
    () => composerAttachmentItemsSignature(attachments),
    [attachments],
  );

  const clearCompositionSettleTimer = useCallback(() => {
    if (!compositionSettleTimerRef.current) return;
    window.clearTimeout(compositionSettleTimerRef.current);
    compositionSettleTimerRef.current = 0;
  }, []);

  useEffect(() => () => {
    clearCompositionSettleTimer();
  }, [clearCompositionSettleTimer]);

  const publishSelection = useCallback((selection = editor.selection) => {
    const next = {
      ...currentPlainSelection(editor.children, selection),
      collapsed: !selection || (Range.isCollapsed(selection) && !composerSelectedTag(editor)),
    };
    selectionRef.current = next;
    onSelectionChange?.(next);
  }, [editor, onSelectionChange]);

  // Input must apply where the user sees the caret. Slate's own selectionchange
  // sync can be left disabled (for example by a drag that never reported its
  // end), so adopt the live DOM selection right before Slate consumes it.
  const adoptDomSelection = useCallback(() => {
    // An editor that missed its focus event never moves the DOM caret again,
    // and adopting that stuck caret would reverse the typed text.
    syncComposerFocus(editableRef.current, () => ReactEditor.isFocused(editor));
    const range = composerDomSelectionToAdopt({
      editor,
      editableElement: editableRef.current,
      renderPending: renderPendingRef.current,
      toSlateRange: (domSelection) => ReactEditor.toSlateRange(editor, domSelection, {
        exactMatch: false,
        suppressThrow: true,
      }),
    });
    if (!range) return false;
    Transforms.select(editor, range);
    publishSelection(range);
    return true;
  }, [editor, publishSelection]);

  // Browsers put the caret of a refocused contenteditable at its very start.
  // Put it back where it was; a selection set by other code is left alone.
  const restoreCaretAfterFocus = useCallback(() => {
    const { selection } = editor;
    if (!selection || disabledRef.current || renderPendingRef.current || editor.operations.length > 0
      || ReactEditor.isComposing(editor)) return;
    const editable = editableRef.current;
    const domSelection = editable.ownerDocument.getSelection();
    try {
      if (domSelection.rangeCount > 0 && editable.contains(domSelection.anchorNode)) {
        const current = ReactEditor.toSlateRange(editor, domSelection, { exactMatch: false, suppressThrow: true });
        if (current && (Range.isExpanded(current) || !Editor.isStart(editor, current.anchor, []))) return;
      }
      const range = ReactEditor.toDOMRange(editor, selection);
      const start = [range.startContainer, range.startOffset];
      const end = [range.endContainer, range.endOffset];
      domSelection.setBaseAndExtent(...(Range.isBackward(selection) ? [...end, ...start] : [...start, ...end]));
    } catch {
      // The saved selection can outlive the document it was made in.
    }
  }, [editor]);

  useEffect(() => bindComposerFocusReturn({
    editable: editableRef.current,
    isFocused: () => ReactEditor.isFocused(editor),
    restoreCaret: restoreCaretAfterFocus,
  }), [editor, restoreCaretAfterFocus]);

  const handleCompositionStart = useCallback((event) => {
    clearCompositionSettleTimer();
    // Chrome composes at the DOM caret, but Slate commits event.data at
    // editor.selection when the composition ends.
    adoptDomSelection();
    compositionStateRef.current.active = true;
    compositionStateRef.current.settling = false;
    return onCompositionStart?.(event);
  }, [adoptDomSelection, clearCompositionSettleTimer, onCompositionStart]);

  const handleCompositionEnd = useCallback((event) => {
    compositionStateRef.current.active = false;
    compositionStateRef.current.settling = true;
    const handled = onCompositionEnd?.(event);
    clearCompositionSettleTimer();
    // Slate's Chrome composition handler inserts event.data after invoking
    // this callback and publishes onValueChange in a microtask. A zero-delay
    // task runs after both steps and re-evaluates only the latest props.
    compositionSettleTimerRef.current = window.setTimeout(() => {
      compositionStateRef.current.settling = false;
      compositionSettleTimerRef.current = 0;
      setSyncRevision((revision) => revision + 1);
    }, 0);
    return handled;
  }, [clearCompositionSettleTimer, onCompositionEnd]);

  const capturePasteSelection = useCallback(() => {
    const editable = editableRef.current;
    const domSelection = window.getSelection?.();
    const anchorNode = domSelection?.anchorNode;
    const focusNode = domSelection?.focusNode;
    const ownsSelection = editable
      && domSelection?.rangeCount > 0
      && anchorNode
      && focusNode
      && (anchorNode === editable || editable.contains(anchorNode))
      && (focusNode === editable || editable.contains(focusNode));
    if (ownsSelection) {
      try {
        const slateSelection = ReactEditor.toSlateRange(editor, domSelection, {
          exactMatch: false,
          suppressThrow: true,
        });
        if (slateSelection) return { ...currentPlainSelection(editor.children, slateSelection), slateRange: slateSelection };
      } catch {
        // Fall through to Slate's last synchronized selection. Browser engines
        // can briefly expose a DOM selection while Slate is reconciling it.
      }
    }
    try {
      return { ...currentPlainSelection(editor.children, editor.selection), slateRange: editor.selection };
    } catch {
      const fallback = selectionRef.current;
      const end = composerTextFromDocument(editor.children).length;
      return {
        start: Number.isFinite(fallback?.start) ? fallback.start : end,
        end: Number.isFinite(fallback?.end) ? fallback.end : end,
        direction: fallback?.direction || 'none',
      };
    }
  }, [editor]);

  // 粘贴的文本块(第 2 条反馈 f300):达到折叠阈值(20 行或 2000 字符)的文本不进
  // Slate —— 几百 KB 起每次按键都要整棵树重算,几 MB 直接卡死。交给父组件变成输入框
  // 上方的卡片;父组件返回 false(例如没有接线)时照常插入。所有文本入口(普通粘贴、
  // 文件传输通道 insertText、结构化剪贴板、text/plain 拖放)都必须先过这里。
  const onLargeTextPasteRef = useRef(onLargeTextPaste);
  onLargeTextPasteRef.current = onLargeTextPaste;
  const foldLargePaste = useCallback((text) => {
    const handler = onLargeTextPasteRef.current;
    if (typeof handler !== 'function') return false;
    const normalizedText = normalizeComposerPlainText(text);
    if (!shouldFoldPastedText(normalizedText)) return false;
    return handler(normalizedText) !== false;
  }, []);

  const applyPlainTextPaste = useCallback((text, capturedSelection = null) => {
    if (foldLargePaste(text)) return true;
    const normalizedText = normalizeComposerPlainText(text);
    if (!normalizedText) return false;

    ensureLegalEditorDocument(editor);
    const currentText = composerTextFromDocument(editor.children);
    const fallbackEnd = currentText.length;
    const requestedSelection = capturedSelection || capturePasteSelection();
    const start = Number.isFinite(Number(requestedSelection?.start))
      ? Number(requestedSelection.start)
      : fallbackEnd;
    const end = Number.isFinite(Number(requestedSelection?.end))
      ? Number(requestedSelection.end)
      : start;
    const direction = requestedSelection?.direction || 'none';

    try {
      const exactRange = requestedSelection?.slateRange;
      const validRange = exactRange && Editor.hasPath(editor, exactRange.anchor.path) && Editor.hasPath(editor, exactRange.focus.path);
      Transforms.select(editor, validRange ? exactRange : composerSelectionFromPlainTextRange(
        editor.children, start, end, direction,
      ));
      insertPlainText(editor, normalizedText);
      publishSelection(editor.selection);
      return true;
    } catch {
      // Never let an obsolete browser selection leave the editor without a
      // legal root/selection. The paste safely fails instead of touching DOM.
      ensureLegalEditorDocument(editor);
      const safeEnd = composerTextFromDocument(editor.children).length;
      try {
        const safeSelection = composerSelectionFromPlainTextRange(
          editor.children,
          safeEnd,
          safeEnd,
        );
        Transforms.select(editor, safeSelection);
        publishSelection(safeSelection);
      } catch {}
      return false;
    }
  }, [capturePasteSelection, editor, foldLargePaste, publishSelection]);

  const contextClipboardPasteRef = useRef(null);
  const handleContextPasteAction = useCallback((event) => {
    const detail = event?.detail;
    if (detail?.action === RICH_COMPOSER_CONTEXT_PASTE_ACTIONS.CAPTURE_SELECTION) {
      detail.selection = capturePasteSelection();
      detail.handled = true;
      return;
    }
    if (detail?.action === RICH_COMPOSER_CONTEXT_PASTE_ACTIONS.READ_CLIPBOARD) {
      detail.handled = true;
      if (!disabled) detail.result = contextClipboardPasteRef.current?.(detail.selection);
      return;
    }
    if (detail?.action !== RICH_COMPOSER_CONTEXT_PASTE_ACTIONS.INSERT_TEXT) return;

    // RichComposer owns this contenteditable. Consume the action even while
    // disabled so the generic context-menu fallback never mutates Slate's DOM.
    detail.handled = true;
    if (disabled) return;

    let focused = false;
    try {
      ReactEditor.focus(editor);
      focused = true;
    } catch {
      // The menu can close in the same frame as a Slate render. Retry after
      // React has reconciled the editable DOM rather than writing into it.
    }
    if (detail.text) applyPlainTextPaste(detail.text, detail.selection);
    if (!focused) {
      window.requestAnimationFrame(() => {
        try { ReactEditor.focus(editor); } catch {}
      });
    }
  }, [applyPlainTextPaste, capturePasteSelection, disabled, editor]);

  useEffect(() => {
    const editable = editableRef.current;
    if (!editable) return undefined;
    editable.addEventListener(RICH_COMPOSER_CONTEXT_PASTE_EVENT, handleContextPasteAction);
    return () => {
      editable.removeEventListener(RICH_COMPOSER_CONTEXT_PASTE_EVENT, handleContextPasteAction);
    };
  }, [handleContextPasteAction]);

  const publishDocument = useCallback(() => {
    const content = composerContentFromDocument(editor.children);
    const text = composerTextFromDocument(editor.children);
    latestTextRef.current = text;
    const activeGeneration = syncIdentityRef.current.generation;
    if (documentSyncGenerationRef.current !== activeGeneration) return;
    const localEchoState = localEchoStateRef.current;
    const localEchoes = localEchoState.generation === activeGeneration ? localEchoState.values : [];
    // Store both representations while a legacy parent adopts structured state.
    localEchoStateRef.current = {
      generation: activeGeneration,
      values: appendComposerLocalEcho(appendComposerLocalEcho(localEchoes, text), composerContentSignature(content)),
    };
    onChange?.(text, content);
    onComposerContentChange?.(content);
  }, [editor, onChange, onComposerContentChange]);
  const publishDocumentRef = useRef(publishDocument);
  publishDocumentRef.current = publishDocument;
  // The document an external sync already published; its delayed Slate report is skipped.
  const externallyPublishedDocumentRef = useRef(null);

  const cancelFileTransfers = useCallback(() => {
    for (const transfer of pendingFileTransfersRef.current) transfer.dispose();
  }, []);
  useEffect(() => cancelFileTransfers, [cancelFileTransfers]);

  const beginFileTransfer = useCallback((captured = capturePasteSelection()) => {
    ensureLegalEditorDocument(editor);
    const generation = syncIdentityRef.current.generation;
    const tag = composerSelectedTag(editor);
    const range = tag ? composerTagSelection(editor, tag[1]) : captured.slateRange
      || composerSelectionFromPlainTextRange(editor.children, captured.start, captured.end, captured.direction);
    Transforms.select(editor, range);
    let saved = Editor.rangeRef(editor, range, { affinity: 'forward' });
    let originalDocument = editor.children;
    let disposed = false;
    const transfer = {
      isActive: () => !disposed && !disabledRef.current && !!editableRef.current?.isConnected
        && generation === syncIdentityRef.current.generation && !!saved.current,
      dispose() {
        if (disposed) return;
        disposed = true;
        saved.unref();
        pendingFileTransfersRef.current.delete(transfer);
      },
      get range() { return saved.current; },
      followInsertion(selection, previousDocument) {
        saved.unref();
        saved = Editor.rangeRef(editor, selection, { affinity: 'forward' });
        if (originalDocument === previousDocument) originalDocument = editor.children;
      },
      insertPaths(items) {
        const paths = items.filter(item => ['file', 'folder'].includes(item?.kind) && item.path);
        if (!paths.length) return false;
        return insert(() => {
          const start = currentPlainSelection(editor.children, editor.selection).start;
          const before = composerTextFromDocument(editor.children).slice(0, start);
          HistoryEditor.withNewBatch(editor, () => {
            if (Range.isExpanded(editor.selection)) Transforms.delete(editor);
            if (before && !/\s$/.test(before)) editor.insertText(' ');
            for (const item of paths) {
              const token = formatPathReference(item.path, { directory: item.kind === 'folder', trailingSpace: false });
              const path = token.startsWith('@"') ? token.slice(2, -1) : token.slice(1);
              Transforms.insertNodes(editor, composerPathTag(token, path));
              Transforms.move(editor);
              editor.insertText(' ');
            }
          });
          return true;
        });
      },
      insertText(text) {
        if (!text) return false;
        if (foldLargePaste(text)) return true;
        return insert(() => { insertPlainText(editor, text); return true; });
      },
      reserveAttachments() {
        if (!transfer.isActive()) return false;
        pendingAttachmentSelectionRef.current?.unref();
        pendingAttachmentSelectionRef.current = Editor.rangeRef(editor, saved.current, { affinity: 'forward' });
        return true;
      },
    };
    function insert(action) {
      if (!transfer.isActive()) return false;
      // Preserve a caret the user moved or edited while native IO was pending.
      // rangeRef follows edits without flattening zero-width attachment tags.
      const selection = capturePasteSelection().slateRange || editor.selection;
      const keepSelection = selection && (editor.children !== originalDocument
        || !Range.equals(selection, saved.current));
      const current = keepSelection ? Editor.rangeRef(editor, selection, { affinity: 'forward' }) : null;
      const following = [...pendingFileTransfersRef.current].filter(other => (
        other !== transfer && other.range && Range.equals(other.range, saved.current)
      ));
      const previousDocument = editor.children;
      let changed;
      try {
        Transforms.select(editor, saved.current);
        changed = action();
        // Inline void insertion leaves the original empty text leaf before
        // the new tag. Later gestures at that exact point belong after it.
        if (changed && editor.selection) {
          for (const other of following) other.followInsertion(editor.selection, previousDocument);
        }
      } finally {
        const restore = current?.unref();
        if (restore) Transforms.select(editor, restore);
      }
      publishDocument();
      publishSelection(editor.selection);
      return changed;
    }
    pendingFileTransfersRef.current.add(transfer);
    return transfer;
  }, [capturePasteSelection, editor, foldLargePaste, publishDocument, publishSelection]);

  useEffect(() => {
    const currentDocument = editor.children;
    const currentText = composerTextFromDocument(currentDocument);
    const currentSignature = hasExternalContent
      ? composerContentSignature(composerContentFromDocument(currentDocument)) : currentText;
    const generationChanged = documentSyncGenerationRef.current !== activeSyncGeneration;
    const localEchoState = localEchoStateRef.current;
    const localEchoes = localEchoState.generation === activeSyncGeneration ? localEchoState.values : [];
    const lastExternalState = lastExternalStateRef.current;
    let reactEditorComposing = false;
    try { reactEditorComposing = ReactEditor.isComposing(editor); } catch {}
    const decision = classifyComposerExternalSync({
      compositionProtected: compositionStateRef.current.active || compositionStateRef.current.settling || reactEditorComposing,
      generationChanged,
      currentText: currentSignature,
      nextText: externalSignature,
      lastExternalText: lastExternalState.generation === activeSyncGeneration ? lastExternalState.text : '',
      localEchoes,
    });
    if (decision.action === COMPOSER_EXTERNAL_SYNC_ACTIONS.DEFER) return;
    const replacesText = decision.action === COMPOSER_EXTERNAL_SYNC_ACTIONS.REPLACE;
    if (replacesText) {
      cancelFileTransfers();
      localEchoStateRef.current = { generation: activeSyncGeneration, values: [] };
      lastExternalStateRef.current = { generation: activeSyncGeneration, text: externalSignature };
      const document = contentPropRef.current
        ? composerDocumentFromContent(contentPropRef.current, commandsRef.current, attachmentsRef.current)
        : composerDocumentFromText(normalizedValue, commandsRef.current);
      replaceEditorDocument(editor, document, { selectEnd: true, clearHistory: true });
      documentSyncGenerationRef.current = activeSyncGeneration;
      if (generationChanged) {
        seenAttachmentKeysRef.current = new Set(attachmentsRef.current.map((item, index) => composerAttachmentTag(item, index).attachmentKey));
        pendingAttachmentSelectionRef.current?.unref();
        pendingAttachmentSelectionRef.current = null;
      }
    } else if (decision.acknowledgedEchoCount > 0) {
      localEchoStateRef.current = { generation: activeSyncGeneration, values: localEchoes.slice(decision.acknowledgedEchoCount) };
      lastExternalStateRef.current = { generation: activeSyncGeneration, text: externalSignature };
    } else if (decision.action === COMPOSER_EXTERNAL_SYNC_ACTIONS.ACCEPT) {
      lastExternalStateRef.current = { generation: activeSyncGeneration, text: externalSignature };
    }

    // Metadata changes never replace the document or its selection/history.
    const records = new Map(attachmentsRef.current.map((item, index) => {
      const tag = composerAttachmentTag(item, index);
      return [tag.attachmentKey, tag];
    }));
    const existing = [...Editor.nodes(editor, { at: [], match: isComposerAttachmentTag })];
    HistoryEditor.withoutSaving(editor, () => {
      for (const [node, path] of existing) {
        const tag = records.get(node.attachmentKey);
        if (tag && JSON.stringify(node) !== JSON.stringify(tag)) {
          const { children, ...metadata } = tag;
          Transforms.setNodes(editor, metadata, { at: path });
        }
      }
    });
    const present = new Set(existing.map(([node]) => node.attachmentKey));
    const unseen = [...records].filter(([key]) => !seenAttachmentKeysRef.current.has(key) && !present.has(key));
    for (const key of records.keys()) seenAttachmentKeysRef.current.add(key);
    if (unseen.length) {
      const saved = pendingAttachmentSelectionRef.current?.unref();
      pendingAttachmentSelectionRef.current = null;
      HistoryEditor.withNewBatch(editor, () => {
        if (saved) Transforms.select(editor, saved);
        if (!editor.selection) Transforms.select(editor, Editor.end(editor, []));
        for (const [, tag] of unseen) {
          Transforms.insertNodes(editor, tag);
          Transforms.move(editor);
        }
      });
    }
    synchronizeComposerLeadingCommand(editor, commandsRef.current);
    latestTextRef.current = composerTextFromDocument(editor.children);
    if (replacesText) {
      // Slate reports these operations in a microtask. By then a parent effect
      // in this same flush may have set a newer value (clearing a submitted
      // draft), and the late report would write the replaced text back over it.
      // Publish now, while the parent still holds the value it gave us.
      publishDocumentRef.current();
      externallyPublishedDocumentRef.current = editor.children;
    }
    publishSelection(editor.selection);
  }, [
    activeSyncGeneration, attachmentSignature, cancelFileTransfers, commandSignature, editor,
    externalSignature, hasExternalContent, normalizedValue, publishSelection, syncRevision,
  ]);

  const handleValueChange = useCallback(() => {
    const externallyPublished = externallyPublishedDocumentRef.current;
    externallyPublishedDocumentRef.current = null;
    setSyncRevision((revision) => revision + 1);
    publishSelection(editor.selection);
    // Any later operation (such as a keystroke batched into the same report)
    // replaces the document, so it is still published.
    if (externallyPublished === editor.children) return;
    publishDocument();
  }, [editor, publishDocument, publishSelection]);

  const handleSlateSelectionChange = useCallback((selection) => {
    const tag = composerSelectedTag(editor);
    if (tag) {
      // Native typing does not dispatch beforeinput for a caret inside a
      // contenteditable=false node. Keep keyboard-selected tags represented
      // by the same editable boundary range as mouse-selected tags.
      const range = composerTagSelection(editor, tag[1]);
      if (!Range.equals(selection, range)) {
        Transforms.select(editor, range);
        publishSelection(range);
        return;
      }
    }
    publishSelection(selection);
  }, [editor, publishSelection]);

  const handleMouseDown = useCallback((event) => {
    pointerSelectionRef.current = null;
    if (disabled || event.button !== 0) return;
    const pointer = { x: event.clientX, y: event.clientY, selection: editor.selection, active: true };
    pointerSelectionRef.current = pointer;
    const target = event.target.closest?.('[data-composer-inline-tag]');
    if (!target || event.target.closest?.('button')) return;
    const node = ReactEditor.toSlateNode(editor, target);
    pointer.tagRange = composerTagSelection(editor, ReactEditor.findPath(editor, node));
    pointer.shift = event.shiftKey;
    const range = pointer.tagRange;
    const anchor = event.shiftKey && pointer.selection ? pointer.selection.anchor : range.anchor;
    Transforms.select(editor, {
      anchor,
      focus: !Point.isAfter(anchor, range.anchor) ? range.focus : range.anchor,
    });
    editableRef.current.focus({ preventScroll: true });
    // Chromium confines a native drag starting inside contenteditable=false
    // to its label. The composer owns only this gesture; text drags stay native.
    event.preventDefault();
  }, [disabled, editor]);

  useEffect(() => {
    const editable = editableRef.current;
    if (!editable || disabled) return undefined;
    const document = editable.ownerDocument;
    const move = (event) => {
      const pointer = pointerSelectionRef.current;
      if (!pointer?.active || !pointer.tagRange || !(event.buttons & 1)) return;
      if (Math.hypot(event.clientX - pointer.x, event.clientY - pointer.y) <= 3) return;
      pointer.dragged = true;
      const bounds = editable.getBoundingClientRect();
      const clientX = Math.max(bounds.left + 1, Math.min(event.clientX, bounds.right - 1));
      const clientY = Math.max(bounds.top + 1, Math.min(event.clientY, bounds.bottom - 1));
      if (event.clientY < bounds.top) editable.scrollTop -= bounds.top - event.clientY;
      if (event.clientY > bounds.bottom) editable.scrollTop += event.clientY - bounds.bottom;
      const hit = document.elementFromPoint(clientX, clientY);
      const target = hit?.closest?.('[data-composer-inline-tag]') || hit;
      if (!target || !editable.contains(target)) return;
      try {
        const range = pointer.tagRange;
        let focus;
        if (target.matches('[data-composer-inline-tag]')) {
          const node = ReactEditor.toSlateNode(editor, target);
          const hitRange = composerTagSelection(editor, ReactEditor.findPath(editor, node));
          const origin = pointer.shift && pointer.selection ? pointer.selection.anchor : range.anchor;
          focus = !Point.isAfter(hitRange.anchor, origin) ? hitRange.anchor : hitRange.focus;
        } else {
          focus = ReactEditor.findEventRange(editor, { target, clientX, clientY }).focus;
        }
        const anchor = pointer.shift && pointer.selection ? pointer.selection.anchor
          : !Point.isAfter(focus, range.anchor) ? range.focus : range.anchor;
        Transforms.select(editor, { anchor, focus });
        event.preventDefault();
      } catch {
        // A moving overlay or a draft switch can temporarily remove the hit.
      }
    };
    const up = () => {
      if (pointerSelectionRef.current) pointerSelectionRef.current.active = false;
    };
    document.addEventListener('mousemove', move);
    document.addEventListener('mouseup', up);
    return () => {
      pointerSelectionRef.current = null;
      document.removeEventListener('mousemove', move);
      document.removeEventListener('mouseup', up);
    };
  }, [disabled, editor, normalizedSyncKey]);

  const handleClick = useCallback((event) => {
    const pointer = pointerSelectionRef.current;
    pointerSelectionRef.current = null;
    if (disabled || event.button !== 0) return;
    if (pointer?.tagRange) return true;
    // Slate's default click handler collapses any range ending on a void.
    // A completed drag must keep its native range, including backward drags.
    if (pointer && Math.hypot(event.clientX - pointer.x, event.clientY - pointer.y) > 3) return true;
    const target = event.target.closest?.('[data-composer-inline-tag]');
    if (!target || !editableRef.current?.contains(target) || event.target.closest?.('button')) return;
    const node = ReactEditor.toSlateNode(editor, target);
    const path = ReactEditor.findPath(editor, node);
    const range = composerTagSelection(editor, path);
    if (event.shiftKey && pointer?.selection) {
      const anchor = pointer.selection.anchor;
      Transforms.select(editor, {
        anchor,
        focus: !Point.isAfter(anchor, range.anchor) ? range.focus : range.anchor,
      });
    } else {
      Transforms.select(editor, range);
    }
    editableRef.current.focus({ preventScroll: true });
    event.preventDefault();
    return true;
  }, [disabled, editor]);

  useImperativeHandle(ref, () => ({
    beginFileTransfer,
    // 侧栏会话拖入:在松手位置插入会话标签(落在标签上时插在它后面),落点不在
    // 编辑区内时插在当前光标处,没有光标时插在末尾。每个标签后跟一个空格,与 @ 菜单一致。
    insertSessionReferences(references = [], { clientX, clientY } = {}) {
      if (disabledRef.current) return false;
      const tags = references.map(composerSessionTagForReference).filter(Boolean);
      if (!tags.length) return false;
      // 不调 ensureLegalEditorDocument:它会把选区重置到末尾,用户原来的光标就丢了。
      let point = null;
      const editable = editableRef.current;
      if (editable && Number.isFinite(clientX) && Number.isFinite(clientY)) {
        const hit = editable.ownerDocument.elementFromPoint(clientX, clientY);
        if (hit && editable.contains(hit)) {
          try {
            const tagElement = hit.closest('[data-composer-inline-tag]');
            point = tagElement
              ? composerTagSelection(editor, ReactEditor.findPath(editor, ReactEditor.toSlateNode(editor, tagElement))).focus
              : ReactEditor.findEventRange(editor, { target: hit, clientX, clientY }).focus;
          } catch {
            point = null;
          }
        }
      }
      const end = latestTextRef.current.length;
      const atEnd = () => composerSelectionFromPlainTextRange(editor.children, end, end);
      try {
        Transforms.select(editor, point ? { anchor: point, focus: point } : editor.selection || atEnd());
      } catch {
        // 外部草稿同步后残留的旧选区可能已失效。
        Transforms.select(editor, atEnd());
      }
      const start = currentPlainSelection(editor.children, editor.selection).start;
      const before = composerTextFromDocument(editor.children).slice(0, start);
      HistoryEditor.withNewBatch(editor, () => {
        if (Range.isExpanded(editor.selection)) Transforms.delete(editor);
        if (before && !/\s$/.test(before)) editor.insertText(' ');
        for (const tag of tags) {
          Transforms.insertNodes(editor, tag);
          Transforms.move(editor);
          editor.insertText(' ');
        }
      });
      try {
        ReactEditor.focus(editor);
      } catch {
        // 插入后 Slate 的 DOM 映射可能还差一帧;焦点不是必需的。
      }
      return true;
    },
    focus({ canFocus } = {}) {
      const focusEditor = () => {
        if (canFocus && !canFocus()) return true;
        if (!editableRef.current?.isConnected) return true;
        // Native IME owns its live DOM range until compositionend has settled.
        // Restoring focus here can commit a candidate or reinstall a stale caret.
        if (compositionStateRef.current.active || compositionStateRef.current.settling
          || ReactEditor.isComposing(editor)) return true;
        if (!editor.selection) {
          const end = latestTextRef.current.length;
          Transforms.select(editor, composerSelectionFromPlainTextRange(editor.children, end, end));
        }
        // Slate schedules its own timer when operations are pending. That
        // timer's later DOM lookup would escape our catch or outlive this input.
        if (editor.operations.length > 0 || renderPendingRef.current) return false;
        // Slate ignores a blur that arrives while the input is disabled, then
        // refuses to focus because it believes it still has the focus.
        if (ReactEditor.isFocused(editor)
          && editableRef.current.ownerDocument.activeElement !== editableRef.current) ReactEditor.blur(editor);
        ReactEditor.focus(editor);
        return true;
      };
      try {
        if (focusEditor()) return;
      } catch {
        // 外部草稿刚替换 Slate 文档时，React 树和 Slate DOM 映射可能相差一帧。
        // 延迟重试避免开场白回填成功却留下 Cannot resolve a DOM node 错误。
        ensureLegalEditorDocument(editor);
      }
      window.requestAnimationFrame(() => {
        try { focusEditor(); } catch {}
      });
    },
    setSelectionRange(start, end, direction) {
      const selection = composerSelectionFromPlainTextRange(
        editor.children,
        start,
        Number.isFinite(end) ? end : start,
        direction,
      );
      Transforms.select(editor, selection);
      publishSelection(selection);
    },
    get value() {
      return latestTextRef.current;
    },
    get selectionStart() {
      return selectionRef.current.start;
    },
    get selectionEnd() {
      return selectionRef.current.end;
    },
    get selectionDirection() {
      return selectionRef.current.direction || 'none';
    },
    getEditorStateText() {
      return latestTextRef.current;
    },
    getComposerContent() {
      return composerContentFromDocument(editor.children);
    },
    setComposerContent(content, { selectEnd = true, undoable = false } = {}) {
      cancelFileTransfers();
      const document = composerDocumentFromContent(content, commandsRef.current, attachmentsRef.current);
      replaceEditorDocument(editor, document, { selectEnd, clearHistory: !undoable, undoable });
      publishDocument();
      publishSelection(editor.selection);
      return composerContentFromDocument(editor.children);
    },
    replaceTextPreservingReferences(next, replacementRange) {
      const content = replaceComposerTextPreservingReferences(editor, normalizeComposerPlainText(next), commandsRef.current, replacementRange);
      publishDocument();
      publishSelection(editor.selection);
      return content;
    },
    insertSkill(skill, start, end) {
      HistoryEditor.withNewBatch(editor, () => {
        Transforms.select(editor, composerSelectionForTextReplacement(editor.children, start, end));
        Transforms.insertFragment(editor, [{ type: 'paragraph', children: [
          { text: '' }, composerSkillTag(skill), { text: ' ' },
        ] }]);
      });
      publishDocument();
      publishSelection(editor.selection);
      return composerContentFromDocument(editor.children);
    },
    reserveAttachmentSelection() {
      pendingAttachmentSelectionRef.current?.unref();
      if (editor.selection) pendingAttachmentSelectionRef.current = Editor.rangeRef(editor, editor.selection, { affinity: 'forward' });
    },
    removeAttachment(key) {
      removeAttachmentReference(editor, key);
      publishDocument();
    },
    replaceText(next, { selectEnd = true } = {}) {
      cancelFileTransfers();
      const nextDocument = composerDocumentFromText(
        next,
        commandsRef.current,
        attachmentsRef.current,
      );
      replaceEditorDocument(editor, nextDocument, {
        selectEnd,
        clearHistory: true,
      });
      const activeGeneration = syncIdentityRef.current.generation;
      const actualText = composerTextFromDocument(editor.children);
      documentSyncGenerationRef.current = activeGeneration;
      localEchoStateRef.current = { generation: activeGeneration, values: [] };
      lastExternalStateRef.current = { generation: activeGeneration, text: actualText };
      latestTextRef.current = actualText;
      publishSelection(editor.selection);
    },
  }), [beginFileTransfer, cancelFileTransfers, editor, publishDocument, publishSelection]);

  const removeAttachment = useCallback((key, element) => {
    let occurrencePath = null;
    if (element) {
      try { occurrencePath = ReactEditor.findPath(editor, element); } catch { return; }
    }
    removeAttachmentReference(editor, key, occurrencePath);
    publishDocument();
  }, [editor, publishDocument]);

  const renderElement = useCallback((props) => (
    <ComposerElement
      {...props}
      onPreviewAttachment={onPreviewAttachment}
      onRemoveAttachment={removeAttachment}
    />
  ), [onPreviewAttachment, removeAttachment]);
  const renderPlaceholder = useCallback(({ attributes, children }) => (
    <ComposerPlaceholder
      attributes={attributes}
      suggested={suggestedPlaceholder}
      onHeight={setSuggestionHeight}
      className={clsx(
        'ace-rich-composer-placeholder pointer-events-none font-sans text-fg-mute',
        placeholderClassName,
      )}
    >
      {children}
    </ComposerPlaceholder>
  ), [placeholderClassName, suggestedPlaceholder]);

  const handleKeyDown = useCallback((event) => {
    if (
      compositionStateRef.current.active
      || compositionStateRef.current.settling
      || isComposingKeyEvent?.(event)
      || event.isComposing
      || event.nativeEvent?.isComposing
      || event.keyCode === 229
      || event.which === 229
      || event.nativeEvent?.keyCode === 229
      || event.nativeEvent?.which === 229
      || ReactEditor.isComposing(editor)
    ) {
      // Uncommitted IME text is not reflected in Slate's selection yet.
      // Skip parent/Slate shortcuts without preventing native IME editing.
      return true;
    }

    // Deletes, tag navigation and parent shortcuts all read editor.selection.
    adoptDomSelection();
    if (onKeyDown?.(event) === true || shortcutEventConsumed(event)) return;
    if (disabled) {
      event.preventDefault();
      return;
    }
    if (handleEditorHistoryKey(event, editor)) return true;

    if (
      (event.key === 'ArrowLeft' || event.key === 'ArrowRight')
      && !event.shiftKey && !event.ctrlKey && !event.altKey && !event.metaKey
      && editor.selection && Range.isCollapsed(editor.selection)
    ) {
      const paragraph = editor.children[editor.selection.focus.path[0]];
      const isRTL = ReactEditor.toDOMNode(editor, paragraph).dir === 'rtl';
      const reverse = (event.key === 'ArrowLeft') !== isRTL;
      const advance = reverse ? Editor.before : Editor.after;
      const next = advance(editor, editor.selection.focus, { unit: 'character' });
      const tag = next && Editor.above(editor, { at: next, match: isComposerInlineTag, voids: true });
      if (tag) {
        // Skip the void's internal selection stop, not the text after it.
        const target = advance(editor, tag[1]);
        if (target) {
          event.preventDefault();
          Transforms.select(editor, target);
          return;
        }
      }
    }

    const shortcutAction = submitOnEnter && composerShortcutAction(event, isDesktopShell());
    if (shortcutAction) {
      event.preventDefault();
      if (shortcutAction === 'newline') editor.insertBreak();
      // Ctrl+Enter 排到回合结束 / Ctrl+Alt+Enter 在分叉会话中发送,由提交方按 mode 区分。
      else if ((shortcutAction === 'send' || shortcutAction === 'queue' || shortcutAction === 'fork')
        && !event.repeat) onSubmit?.(shortcutAction === 'send' ? undefined : { mode: shortcutAction });
      return;
    }

    if (
      (event.key === 'Backspace' || event.key === 'Delete')
      && editor.selection
      && deleteSelectedPlainText(editor)
    ) {
      event.preventDefault();
      return;
    }

    if (event.key === 'Backspace') {
      const attachmentPath = composerAdjacentAttachmentPath(
        editor.children,
        editor.selection,
        'backward',
      );
      if (attachmentPath) {
        event.preventDefault();
        removeAttachmentReference(editor, null, attachmentPath);
        return;
      }
    }
    if (event.key === 'Delete') {
      const attachmentPath = composerAdjacentAttachmentPath(
        editor.children,
        editor.selection,
        'forward',
      );
      if (attachmentPath) {
        event.preventDefault();
        removeAttachmentReference(editor, null, attachmentPath);
        return;
      }
    }

    if (event.key === 'Backspace' && deleteAdjacentTag(editor, 'backward')) {
      event.preventDefault();
      return;
    }
    if (event.key === 'Delete' && deleteAdjacentTag(editor, 'forward')) {
      event.preventDefault();
    }
  }, [adoptDomSelection, disabled, editor, isComposingKeyEvent, onKeyDown, onSubmit, submitOnEnter]);

  const requestClipboardTextFallback = useCallback((capturedSelection) => {
    const clipboard = window.navigator?.clipboard;
    if (!clipboard || typeof clipboard.readText !== 'function') return;
    const generation = syncIdentityRef.current.generation;
    let request;
    try {
      request = clipboard.readText();
    } catch {
      return;
    }
    Promise.resolve(request)
      .then((text) => {
        if (disabled || syncIdentityRef.current.generation !== generation) return;
        applyPlainTextPaste(text, capturedSelection);
      })
      .catch(() => {});
  }, [applyPlainTextPaste, disabled]);

  const handleClipboardPaste = useCallback((event, clipboardData, context = null) => {
    const consume = () => {
      event.preventDefault?.();
      event.stopPropagation?.();
    };
    if (disabled) {
      consume();
      return true;
    }

    const invitationText = plainTextFromClipboardData(clipboardData);
    const invitationSelection = context?.selection || capturePasteSelection();
    const invitationGeneration = syncIdentityRef.current.generation;
    if (offerInvitation(invitationText, () => {
      if (syncIdentityRef.current.generation === invitationGeneration && editableRef.current?.isConnected)
        applyPlainTextPaste(invitationText, invitationSelection);
    })) {
      consume();
      return true;
    }

    let copiedContent = null;
    try { copiedContent = normalizeComposerContent(JSON.parse(clipboardData?.getData?.(COMPOSER_CLIPBOARD_TYPE) || 'null')); } catch {}
    if (copiedContent) {
      // Large text parts and paste blocks never enter Slate (foldLargePaste).
      const { rest, folded } = takeLargeClipboardParts(copiedContent, foldLargePaste);
      if (folded) {
        consume();
        if (rest?.parts.length && !insertComposerContent(editor, rest, commandsRef.current, attachmentsRef.current)) {
          // References from another composer: keep their readable text instead.
          insertPlainText(editor, composerContentClipboardText(rest));
        }
        publishDocument();
        return true;
      }
    }
    if (copiedContent && insertComposerContent(editor, copiedContent, commandsRef.current, attachmentsRef.current)) {
      consume();
      publishDocument();
      return true;
    }

    const transferFiles = filesFromTransfer(clipboardData, { source: 'paste' });
    // Office apps (OneNote, Word, Excel) also copy a bitmap of the selection;
    // paste their text instead of that picture.
    const files = clipboardImagesAreTextSnapshot(clipboardData, transferFiles) ? [] : transferFiles;
    const text = plainTextFromClipboardData(clipboardData);
    const hasTextFormat = clipboardHasTextFormat(clipboardData);
    const handlesFilesystemItems = typeof onPasteFilesystemItems === 'function';
    if (files.length === 0 && !text && !hasTextFormat && !handlesFilesystemItems) return false;

    const capturedSelection = context?.selection || capturePasteSelection();
    consume();
    if (handlesFilesystemItems) {
      let uriList = '';
      try { uriList = clipboardData?.getData?.('text/uri-list') || ''; } catch { /* ignored */ }
      const transfer = context?.transfer || beginFileTransfer(capturedSelection);
      return Promise.resolve(onPasteFilesystemItems({ files, uriList }, transfer))
        .then(async (handled) => {
          if (handled || !transfer.isActive()) return;
          if (context?.readError) throw context.readError;
          if (text) transfer.insertText(text);
          else if (!files.length && hasTextFormat) {
            const fallback = await window.navigator?.clipboard?.readText?.();
            if (fallback) transfer.insertText(fallback);
          }
        })
        .catch(error => { if (context) throw error; })
        .finally(() => transfer.dispose());
    } else if (files.length > 0) {
      onPasteFiles?.(files);
      return true;
    }
    if (context?.readError) throw context.readError;
    if (text) {
      if (context?.transfer) context.transfer.insertText(text);
      else applyPlainTextPaste(text, capturedSelection);
    } else if (files.length === 0 && hasTextFormat) {
      requestClipboardTextFallback(capturedSelection);
    }
    return true;
  }, [
    applyPlainTextPaste,
    beginFileTransfer,
    capturePasteSelection,
    disabled,
    editor,
    foldLargePaste,
    publishDocument,
    onPasteFiles,
    onPasteFilesystemItems,
    requestClipboardTextFallback,
  ]);

  contextClipboardPasteRef.current = async (selection) => {
    const captured = selection || capturePasteSelection();
    const transfer = beginFileTransfer(captured);
    try {
      // Focus before asynchronous IO, never after the user has moved elsewhere.
      try { ReactEditor.focus(editor); } catch { /* Slate may still be reconciling. */ }
      let clipboardData;
      let readError;
      try { clipboardData = await readComposerClipboardData(); } catch (error) { readError = error; }
      if (!transfer.isActive()) return;
      if (readError && typeof onPasteFilesystemItems !== 'function') throw readError;
      await handleClipboardPaste({}, clipboardData, { selection: captured, transfer, readError });
    } finally {
      transfer.dispose();
    }
  };

  const markPasteHandled = useCallback(() => {
    const token = pasteBeforeInputGuardRef.current + 1;
    pasteBeforeInputGuardRef.current = token;
    window.setTimeout(() => {
      if (pasteBeforeInputGuardRef.current === token) pasteBeforeInputGuardRef.current = 0;
    }, 0);
  }, []);

  const handlePaste = useCallback((event) => {
    const nativeEvent = event.nativeEvent || event;
    if (nativeEvent && handledPasteEventsRef.current.has(nativeEvent)) return;
    const clipboardData = event.clipboardData || nativeEvent?.clipboardData;
    if (!handleClipboardPaste(event, clipboardData)) return;
    if (nativeEvent) handledPasteEventsRef.current.add(nativeEvent);
    markPasteHandled();
  }, [handleClipboardPaste, markPasteHandled]);

  const handleNativePaste = useCallback((event) => {
    if (handledPasteEventsRef.current.has(event)) return;
    if (!handleClipboardPaste(event, event.clipboardData)) return;
    handledPasteEventsRef.current.add(event);
    markPasteHandled();
  }, [handleClipboardPaste, markPasteHandled]);

  const handleDOMBeforeInput = useCallback((event) => {
    if (event.inputType !== 'insertFromPaste') return;
    if (pasteBeforeInputGuardRef.current) {
      event.preventDefault();
      event.stopPropagation();
      return;
    }
    if (event.dataTransfer && handleClipboardPaste(event, event.dataTransfer)) return;

    const capturedSelection = capturePasteSelection();
    event.preventDefault();
    event.stopPropagation();
    if (disabled) return;
    if (typeof event.data === 'string' && event.data) {
      applyPlainTextPaste(event.data, capturedSelection);
      return;
    }
    requestClipboardTextFallback(capturedSelection);
  }, [
    applyPlainTextPaste,
    capturePasteSelection,
    disabled,
    handleClipboardPaste,
    requestClipboardTextFallback,
  ]);

  useEffect(() => {
    const editable = editableRef.current;
    if (!editable) return undefined;
    editable.addEventListener('paste', handleNativePaste, true);
    return () => editable.removeEventListener('paste', handleNativePaste, true);
  }, [handleNativePaste]);

  const handleCopy = useCallback((event) => {
    writeSelectedPlainText(event, editor);
  }, [editor]);

  const handleCut = useCallback((event) => {
    if (disabled || !writeSelectedPlainText(event, editor)) return;
    deleteSelectedPlainText(editor);
  }, [disabled, editor]);

  const handleDrop = useCallback((event) => {
    const files = filesFromTransfer(event.dataTransfer);
    const types = Array.from(event.dataTransfer?.types || []);
    if (
      types.includes('application/x-slate-fragment')
      || (files.length > 0 && !allowNativeFilesystemDrop)
    ) {
      event.preventDefault();
    }
    // InputBar owns external files. Do not let Slate independently relocate
    // the selection to the pointer before the parent captures its transaction.
    if (files.length || types.includes('Files') || types.includes('text/uri-list')) return true;
    // Dropped plain text that reaches the fold threshold becomes a paste block.
    if (!disabled && !types.includes('application/x-slate-fragment')) {
      let text = '';
      try { text = event.dataTransfer?.getData?.('text/plain') || ''; } catch { /* ignored */ }
      if (text && foldLargePaste(text)) {
        event.preventDefault();
        return true;
      }
    }
  }, [allowNativeFilesystemDrop, disabled, foldLargePaste]);

  return (
    <Slate
      editor={editor}
      initialValue={initialValueRef.current}
      onValueChange={handleValueChange}
      onSelectionChange={handleSlateSelectionChange}
    >
      <Editable
        ref={editableRef}
        data-ace-rich-composer="true"
        aria-label={ariaLabel || placeholder}
        aria-description={ariaDescription}
        aria-keyshortcuts={ariaKeyShortcuts}
        aria-disabled={disabled ? 'true' : undefined}
        readOnly={disabled}
        placeholder={placeholder}
        className={className}
        style={suggestedPlaceholder ? {
          ...style,
          minHeight: Math.min(Number(style?.maxHeight) || Infinity,
            Math.max(Number(style?.minHeight) || 0, suggestionHeight)),
        } : style}
        renderElement={renderElement}
        renderPlaceholder={renderPlaceholder}
        onKeyDown={handleKeyDown}
        onMouseDown={handleMouseDown}
        onClick={handleClick}
        onPaste={handlePaste}
        onDOMBeforeInput={handleDOMBeforeInput}
        onCopy={handleCopy}
        onCut={handleCut}
        onDrop={handleDrop}
        onCompositionStart={handleCompositionStart}
        onCompositionEnd={handleCompositionEnd}
        spellCheck
      />
      <ComposerRenderSentinel onRendered={markEditorRendered} />
    </Slate>
  );
}

export const RichComposer = forwardRef(RichComposerShell);
