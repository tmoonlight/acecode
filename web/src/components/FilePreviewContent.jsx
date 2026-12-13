import { Suspense, lazy, useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import { isShortcut } from '../lib/shortcutBindings.js';
import { useWorkbenchState } from '../lib/useWorkbenchState.js';
import { useWorkbenchScroll } from '../lib/useWorkbenchScroll.js';
import hljs from 'highlight.js/lib/core';
import { ApiError } from '../lib/api.js';
import { isDesktopShell } from '../lib/desktopShellMode.js';
import { langForFile } from '../lib/lang.js';
import { renderMarkdown } from '../lib/markdown.js';
import {
  officePreviewFitZoom,
  officePreviewLogicalSize,
} from '../lib/officePreviewZoom.js';
import {
  DESKTOP_CONTEXT_ACTION_EVENT,
  DESKTOP_CONTEXT_ACTIONS,
} from '../lib/desktopContextMenu.js';
import { resolveSelectionSourcePath } from '../lib/selectionChatContext.js';
import {
  normalizeSelectionSourceText,
  selectionSourceContentRevision,
} from '../lib/selectionSourceDecorations.js';
import { CLEAR_PREVIEW_SELECTION_EVENT } from '../lib/inactiveSelection.js';
import { copyTextToSystemClipboard } from '../lib/systemClipboard.js';
import { clsx, formatBytes } from '../lib/format.js';
import { extensionForPath, filePreviewKind, isBlobFilePreview } from '../lib/filePreviewKind.js';
import { isMissingFileError, missingResourceMessage } from '../lib/previewResourceMissing.js';
import { htmlPreviewFileUrl, isHtmlPreviewPath } from '../lib/htmlPreview.js';
import {
  editableFileConflict,
  editableFileError,
  editableStatePatch,
  saveEditableFileDraft,
} from '../lib/editableFileDraft.js';
import {
  captureFilePreviewScroll,
  restoredFilePreviewScroll,
} from '../lib/filePreviewScroll.js';
import { createPortal } from 'react-dom';
import { FilePreviewMenu } from './FilePreviewMenu.jsx';
import { CodeThemeToggleButton } from './CodeThemeToggleButton.jsx';
import { VsIcon } from './Icon.jsx';
import { ImageLightbox } from './ImageLightbox.jsx';
import {
  officeZoomActions,
  useOfficePreviewZoom,
} from './OfficePreviewControls.jsx';
import { SelectionAnnotationOverlay } from './SelectionAnnotationOverlay.jsx';
import { toast } from './Toast.jsx';

// Office 预览与 Markdown 所见即所得编辑器各自拖着大块第三方库(幻灯片引擎、xlsx、
// x-data-spreadsheet、docx-preview、mdast/micromark),只在打开对应类型的文件时才需要;
// 全部按需加载,首屏包里不带。
const MarkdownWysiwygEditor = lazy(() => import('./MarkdownWysiwygEditor.jsx'));
// HTML 页面预览与可视化编辑带着 parse5,同样只在打开 .html 时加载(docs/html-preview.md)。
const HtmlPagePreview = lazy(() => import('./HtmlPagePreview.jsx'));
// 幻灯片编辑器自己读写文件(docs/slides.md),不走下面的 blob / 草稿通道。
const SlideEditor = lazy(() => import('./slides/SlideEditor.jsx'));
const loadDocxRenderer = () => import('docx-preview').then((module) => module.renderAsync);
const loadSpreadsheetRuntime = () => Promise.all([
  import('../lib/officePreview.js'),
  import('x-data-spreadsheet/dist/xspreadsheet.css'),
  import('x-data-spreadsheet/dist/xspreadsheet.js'),
]).then(([office]) => office);

function escapeHtml(s) {
  return String(s)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;');
}

async function copyWithToast(text, okText) {
  const result = await copyTextToSystemClipboard(text, window, { allowEmpty: true });
  if (result.ok) toast({ kind: 'ok', text: okText });
  else toast({ kind: 'err', text: '复制失败:' + (result.error || '') });
}

function HighlightedTextEditor({
  owner,
  cwd,
  value,
  path,
  wrap,
  disabled,
  previewRef,
  onChange,
  onInactiveSelectionChange,
  onSave,
}) {
  const textareaRef = useRef(null);
  const [composing, setComposing] = useState(false);
  const syncScroll = useCallback((textarea) => {
    const preview = previewRef?.current;
    if (!textarea || !preview) return;
    preview.scrollTop = textarea.scrollTop;
    preview.scrollLeft = textarea.scrollLeft;
  }, [previewRef]);

  const captureInactiveSelection = useCallback((textarea) => {
    const start = Number(textarea?.selectionStart);
    const end = Number(textarea?.selectionEnd);
    onInactiveSelectionChange?.(
      Number.isFinite(start) && Number.isFinite(end) && end > start
        ? { start, end }
        : null,
    );
  }, [onInactiveSelectionChange]);

  useLayoutEffect(() => {
    const textarea = textareaRef.current;
    const preview = previewRef?.current;
    if (!textarea || !preview) return undefined;
    const align = () => {
      const firstCodeCell = preview.querySelector('.ace-line-code');
      textarea.style.left = `${Math.max(0, Number(firstCodeCell?.offsetLeft) || 0)}px`;
    };
    textarea.scrollTop = preview.scrollTop;
    textarea.scrollLeft = preview.scrollLeft;
    syncScroll(textarea);
    align();
    const syncFromPreview = () => {
      if (textarea.scrollTop !== preview.scrollTop) textarea.scrollTop = preview.scrollTop;
      if (textarea.scrollLeft !== preview.scrollLeft) textarea.scrollLeft = preview.scrollLeft;
    };
    preview.addEventListener('scroll', syncFromPreview, { passive: true });
    const observer = typeof ResizeObserver === 'function' ? new ResizeObserver(align) : null;
    observer?.observe(preview);
    const codeCell = preview.querySelector('.ace-line-code');
    if (codeCell) observer?.observe(codeCell);
    return () => {
      preview.removeEventListener('scroll', syncFromPreview);
      observer?.disconnect();
    };
  }, [previewRef, syncScroll, value, wrap]);

  useEffect(() => {
    const clear = () => {
      const textarea = textareaRef.current;
      if (textarea && textarea.selectionStart !== textarea.selectionEnd) {
        const end = textarea.selectionEnd;
        textarea.setSelectionRange(end, end);
      }
      onInactiveSelectionChange?.(null);
    };
    window.addEventListener(CLEAR_PREVIEW_SELECTION_EVENT, clear);
    return () => window.removeEventListener(CLEAR_PREVIEW_SELECTION_EVENT, clear);
  }, [onInactiveSelectionChange]);

  useWorkbenchScroll(owner, `editorScroll:${cwd}:${path}`, textareaRef);

  return (
    <textarea
      ref={textareaRef}
      className={clsx('ace-file-text-editor', composing && 'is-composing')}
      data-ace-editable-preview-text="true"
      aria-label={`编辑 ${path}`}
      aria-busy={disabled ? 'true' : undefined}
      value={value}
      wrap={wrap ? 'soft' : 'off'}
      readOnly={disabled}
      spellCheck="false"
      onChange={(event) => onChange?.(event.target.value)}
      onFocus={() => onInactiveSelectionChange?.(null)}
      onBlur={(event) => captureInactiveSelection(event.currentTarget)}
      onCompositionStart={() => setComposing(true)}
      onCompositionEnd={() => setComposing(false)}
      onScroll={(event) => syncScroll(event.currentTarget)}
      onKeyDown={(event) => {
        if (isShortcut(event, 'save')) {
          event.preventDefault();
          if (!event.isComposing && !event.nativeEvent?.isComposing && event.keyCode !== 229) {
            onSave?.();
          }
        }
      }}
    />
  );
}

export function FilePreviewContent({
  actionsHost,
  textZoom = 1,
  owner,
  api,
  sessionId = '',
  cwd,
  path,
  focusLine = null,
  focusLineRevision = 0,
  reloadRevision = 0,
  wrapPreview,
  selectionContexts = [],
  editState = null,
  onEditStateChange,
  onToggleWrapPreview,
  onRefresh,
  onOpenBrowser,
  onOpenFile,
  onAddContext,
}) {
  const [state, setState] = useState({
    status: 'idle',
    kind: 'text',
    text: '',
    error: null,
    lang: '',
    size: 0,
    previewUrl: '',
    contentType: '',
    blob: null,
  });
  const [markdownSource, setMarkdownSource] = useWorkbenchState(owner, `markdownSource:${cwd}:${path}`, false);
  const isCsv = extensionForPath(path) === 'csv';
  const [csvSource, setCsvSource] = useWorkbenchState(owner, `csvSource:${cwd}:${path}`, false);
  const showCsvGrid = isCsv && !csvSource;
  // HTML:默认浏览渲染后的页面;htmlSource 切到源代码,htmlEditing 是页面上的可视化编辑。
  const isHtmlFile = isHtmlPreviewPath(path);
  const [htmlSource, setHtmlSource] = useWorkbenchState(owner, `htmlSource:${cwd}:${path}`, false);
  const [htmlEditing, setHtmlEditing] = useWorkbenchState(owner, `htmlEditing:${cwd}:${path}`, false);
  const [imagePreview, setImagePreview] = useState(null);
  const [inactiveSourceSelection, setInactiveSourceSelection] = useState(null);
  const previewScrollRef = useRef(null);
  useWorkbenchScroll(owner, `fileScroll:${cwd}:${path}`, previewScrollRef, state.status === 'ok');
  const loadedIdentityRef = useRef('');
  const stateRef = useRef(state);
  stateRef.current = state;
  const pendingScrollSnapshotRef = useRef(null);
  const handledFocusRequestRef = useRef('');
  const editStateRef = useRef(editState);
  const onEditStateChangeRef = useRef(onEditStateChange);
  editStateRef.current = editState;
  onEditStateChangeRef.current = onEditStateChange;
  const activeEdit = editState && typeof editState === 'object' ? editState : null;
  const previewText = activeEdit?.editing
    ? String(activeEdit.text ?? activeEdit.baselineText ?? state.text ?? '')
    : String(state.text ?? '');
  const sourceContentRevision = useMemo(
    () => (state.status === 'ok' && (state.kind === 'text' || state.kind === 'markdown')
      ? selectionSourceContentRevision(previewText)
      : ''),
    [previewText, state.kind, state.status],
  );

  useEffect(() => {
    setInactiveSourceSelection(null);
  }, [cwd, csvSource, markdownSource, path]);

  useEffect(() => {
    const handler = (event) => {
      const detail = event.detail || {};
      const { action, target } = detail;
      if (target?.type !== 'preview' || target.path !== path) return;
      if (action === DESKTOP_CONTEXT_ACTIONS.REFRESH_DETAILS) {
        detail.handled = true;
        onRefresh?.();
      } else if (action === DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_TEXT) {
        detail.handled = true;
        if (!state.text) {
          toast({ kind: 'info', text: '没有可复制的预览文本' });
          return;
        }
        copyWithToast(state.text, '已复制预览内容');
      } else if (action === DESKTOP_CONTEXT_ACTIONS.SHOW_HTML_SOURCE
          || action === DESKTOP_CONTEXT_ACTIONS.SHOW_HTML_PAGE) {
        detail.handled = true;
        const showSource = action === DESKTOP_CONTEXT_ACTIONS.SHOW_HTML_SOURCE;
        setInactiveSourceSelection(null);
        setHtmlSource(showSource);
        if (showSource) setHtmlEditing(false);
      } else if (action === DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_METADATA) {
        detail.handled = true;
        const metadata = [
          `path: ${path}`,
          `kind: ${state.kind}`,
          `size: ${state.size}`,
          state.contentType ? `content-type: ${state.contentType}` : '',
          state.lang ? `language: ${state.lang}` : '',
        ].filter(Boolean).join('\n');
        copyWithToast(metadata, '已复制预览信息');
      }
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, [onRefresh, path, setHtmlEditing, setHtmlSource, state.contentType, state.kind, state.lang, state.size, state.text]);

  useEffect(() => {
    const identity = `${cwd || ''}\u0000${path || ''}`;
    if (!cwd || !path) {
      loadedIdentityRef.current = identity;
      pendingScrollSnapshotRef.current = null;
      setState({ status: 'idle', kind: 'text', text: '', error: null, lang: '', size: 0, previewUrl: '', contentType: '', blob: null });
      return undefined;
    }
    const reloadingSameFile = loadedIdentityRef.current === identity;
    if (reloadingSameFile) {
      const currentScroll = previewScrollRef.current;
      if (currentScroll) pendingScrollSnapshotRef.current = captureFilePreviewScroll(currentScroll);
    } else {
      pendingScrollSnapshotRef.current = null;
    }
    loadedIdentityRef.current = identity;
    let cancelled = false;
    let objectUrl = '';
    const nextKind = filePreviewKind(path);
    const keepLoadedText = reloadingSameFile
      && stateRef.current.status === 'ok'
      && stateRef.current.kind === nextKind
      && (nextKind === 'text' || nextKind === 'markdown');
    setImagePreview(null);
    if (keepLoadedText) {
      pendingScrollSnapshotRef.current = null;
    } else {
      setState({ status: 'loading', kind: nextKind, text: '', error: null, lang: '', size: 0, previewUrl: '', contentType: '', blob: null });
    }

    if (nextKind === 'unsupported') {
      pendingScrollSnapshotRef.current = null;
      setState({
        status: 'error',
        kind: nextKind,
        text: '',
        error: '该文件格式暂不支持预览',
        lang: '',
        size: 0,
        previewUrl: '',
        contentType: '',
        blob: null,
      });
      return () => {
        cancelled = true;
      };
    }

    if (nextKind === 'presentation') {
      setState({ status: 'ok', kind: nextKind, text: '', error: null, lang: '', size: 0, previewUrl: '', contentType: '', blob: null });
      return undefined;
    }

    if (isBlobFilePreview(path)) {
      api.readFileBlob(cwd, path).then((blob) => {
        if (cancelled) return;
        if (nextKind === 'image' || nextKind === 'pdf') {
          objectUrl = URL.createObjectURL(blob);
        }
        setState({
          status: 'ok',
          kind: nextKind,
          text: '',
          error: null,
          lang: '',
          size: blob.size || 0,
          previewUrl: objectUrl,
          contentType: blob.type || '',
          blob,
        });
      }).catch((err) => {
        if (cancelled) return;
        pendingScrollSnapshotRef.current = null;
        let msg = '读取失败';
        let extraSize = 0;
        if (err instanceof ApiError) {
          const body = err.body;
          if (body && typeof body === 'object') {
            if (body.error === 'file too large') {
              extraSize = Number(body.size || 0);
              msg = `文件过大 (${formatBytes(extraSize)}),无法在浏览器内预览`;
            } else if (body.error === 'unsupported file type') msg = '该文件格式暂不支持预览';
            else if (body.error === 'not found') msg = '文件不存在';
            else if (body.error) msg = body.error;
          } else {
            msg = `读取失败 (HTTP ${err.status})`;
          }
        }
        setState({ status: 'error', kind: nextKind, text: '', error: msg, missing: isMissingFileError(err), lang: '', size: extraSize, previewUrl: '', contentType: '', blob: null });
      });
      return () => {
        cancelled = true;
        if (objectUrl) URL.revokeObjectURL(objectUrl);
      };
    }

    const currentEdit = editStateRef.current;
    const preserveNewerEdit = (diskText, error = null) => {
      const latest = editStateRef.current;
      // 后台读取期间仍可编辑/保存；迟到的读取不能覆盖新草稿或保存后的基线。
      if (latest?.readId !== currentEdit?.readId) return true;
      if (!latest?.dirty) return false;
      onEditStateChangeRef.current?.({
        externalChanged: latest.externalChanged
          || (diskText != null && diskText !== latest.baselineText),
        error: error ? editableFileError(error, '读取失败') : (latest.error || ''),
      });
      return true;
    };
    const showTextPreview = (text, size = text.length) => {
      if (cancelled) return;
      if (keepLoadedText && stateRef.current.text !== text && previewScrollRef.current) {
        pendingScrollSnapshotRef.current = captureFilePreviewScroll(previewScrollRef.current);
      }
      const next = {
        status: 'ok',
        kind: nextKind,
        text,
        error: null,
        lang: langForFile(path),
        size: Number(size || text.length),
        previewUrl: '',
        contentType: '',
        blob: null,
      };
      setState(previous => (
        previous.status === 'ok' && previous.kind === next.kind
          && previous.text === next.text && previous.size === next.size
          && previous.lang === next.lang ? previous : next
      ));
    };
    const readOnlyPreview = (editableError = null) => api.readFile(cwd, path).then((text) => {
      if (cancelled) return;
      if (preserveNewerEdit(text, editableError)) return;
      showTextPreview(text);
      if (editableError) {
        onEditStateChangeRef.current?.({
          editing: false,
          loading: false,
          saving: false,
          error: '',
          readOnlyReason: editableFileError(editableError),
        });
      }
    }).catch((err) => {
      if (cancelled) return;
      if (preserveNewerEdit(null, err)) return;
      pendingScrollSnapshotRef.current = null;
      let msg = '读取失败';
      let extraSize = 0;
      if (err instanceof ApiError) {
        const body = err.body;
        if (body && typeof body === 'object') {
          if (body.error === 'binary') msg = '二进制文件,无法预览';
          else if (body.error === 'file too large') {
            extraSize = Number(body.size || 0);
            msg = `文件过大 (${formatBytes(extraSize)}),无法在浏览器内预览`;
          } else if (body.error === 'not found') msg = '文件不存在';
          else if (body.error) msg = body.error;
        } else {
          msg = `读取失败 (HTTP ${err.status})`;
        }
      }
      setState({ status: 'error', kind: nextKind, text: '', error: msg, missing: isMissingFileError(err), lang: '', size: extraSize, previewUrl: '', contentType: '', blob: null });
    });

    if ((nextKind === 'text' || nextKind === 'markdown') && isDesktopShell()) {
      if (currentEdit?.dirty) {
        const baselineText = String(currentEdit.baselineText ?? '');
        const draftText = String(currentEdit.text ?? baselineText);
        showTextPreview(draftText, Number(currentEdit.size || draftText.length));
        onEditStateChangeRef.current?.({ editing: true, loading: false });
        return () => { cancelled = true; };
      }
      api.readEditableFile(cwd, path).then((result) => {
        if (cancelled) return;
        const text = String(result?.text ?? '');
        if (preserveNewerEdit(text)) return;
        showTextPreview(text, Number(result?.size || text.length));
        onEditStateChangeRef.current?.(editableStatePatch(result));
      }).catch((error) => {
        if (cancelled) return;
        if (preserveNewerEdit(null, error)) return;
        void readOnlyPreview(error);
      });
      return () => { cancelled = true; };
    }

    void readOnlyPreview();
    return () => { cancelled = true; };
  }, [api, cwd, path, reloadRevision]);

  const saveEditing = useCallback(async () => {
    const current = editStateRef.current;
    if (!current?.editing || current.saving || !current.dirty || !current.readId) return;
    onEditStateChangeRef.current?.({ saving: true, error: '' });
    try {
      const saved = await saveEditableFileDraft(api, { cwd, path, edit: current });
      setState((previous) => ({
        ...previous,
        text: saved.text,
        size: Number(saved.result?.size || saved.text.length),
      }));
      onEditStateChangeRef.current?.(saved.patch);
    } catch (error) {
      const message = editableFileError(error, '保存失败');
      onEditStateChangeRef.current?.({
        saving: false,
        externalChanged: editableFileConflict(error),
        error: message,
      });
      toast({ kind: 'err', text: message });
    }
  }, [api, cwd, path]);

  // 同一文本文件后台读取不卸载正文；仅实际内容变化时恢复提交前的滚动位置。
  // 按新内容高度/宽度钳制，避免空文件或大幅删减后越界。
  useLayoutEffect(() => {
    if (state.status !== 'ok') return;
    const snapshot = pendingScrollSnapshotRef.current;
    if (!snapshot) return;
    pendingScrollSnapshotRef.current = null;
    const host = previewScrollRef.current;
    if (!host) return;
    const restored = restoredFilePreviewScroll(snapshot, host);
    host.scrollTop = restored.top;
    host.scrollLeft = restored.left;
  }, [cwd, markdownSource, path, previewText, reloadRevision, state.blob, state.kind, state.previewUrl, state.status]);

  // 聊天正文 foo.md:42 链接定位 markdown 文件时切到源码视图 —— 渲染视图没有行的
  // 概念,滚不到指定行。必须声明在上方加载 effect 之后:同一 commit 内 effect 按
  // 声明序执行,加载 effect 会把 markdownSource 重置为 false,这里要排在它后面
  // set true 才能赢。(移到加载 effect 之前会被重置覆盖,勿动。)
  useEffect(() => {
    // CSV records can span physical lines. Line links target the source.
    if (focusLine != null && isCsv) setCsvSource(true);
    if (focusLine != null && filePreviewKind(path) === 'markdown') {
      setMarkdownSource(true);
    }
    // HTML 同理:页面视图也没有行的概念,foo.html:42 切到源代码视图再定位。
    if (focusLine != null && isHtmlPreviewPath(path)) {
      setHtmlSource(true);
      setHtmlEditing(false);
    }
  }, [focusLine, focusLineRevision, path]);

  // 滚动到 focusLine(高亮由渲染时的 .ace-line-focus class 承担)。依赖说明:
  //   - focusLineRevision:重复点击同一链接 revision 递增,line 相同也重新滚动;
  //   - state.status:首次打开时 effect 先跑在 loading 视图(ref 为 null),内容
  //     加载完成转 ok 后必须重跑一次才真正滚到;
  //   - markdownSource:markdown 文件先切源码视图、行号表挂载后重跑才滚。
  useEffect(() => {
    if (focusLine == null || state.status !== 'ok') return;
    const requestKey = `${cwd || ''}\u0000${path || ''}\u0000${focusLine}\u0000${focusLineRevision}`;
    if (handledFocusRequestRef.current === requestKey) return;
    const host = previewScrollRef.current;
    if (!host) return;
    const row = host.querySelector(`.ace-line-table tbody tr:nth-child(${focusLine})`);
    if (row) {
      handledFocusRequestRef.current = requestKey;
      row.scrollIntoView({ block: 'center' });
    }
  }, [cwd, csvSource, focusLine, focusLineRevision, markdownSource, path, state.status]);

  if (!path) {
    return <div className="ace-empty-state">未选中文件,请在「文件」中点击一个文件</div>;
  }
  const sourcePath = resolveSelectionSourcePath({ cwd, path });
  const previewAttrs = {
    'data-desktop-preview-path': path || undefined,
    'data-desktop-preview-cwd': cwd || undefined,
    'data-desktop-preview-source-path': sourcePath || path || undefined,
    'data-desktop-preview-kind': showCsvGrid ? 'spreadsheet' : state.kind || undefined,
    'data-desktop-preview-size': Number.isFinite(state.size) ? String(state.size) : undefined,
    'data-desktop-preview-content-type': state.contentType || undefined,
    'data-desktop-preview-copy-image-url': state.kind === 'image' ? state.previewUrl || undefined : undefined,
    'data-selection-source-revision': sourceContentRevision || undefined,
    'data-desktop-preview-html-view': isHtmlFile && state.kind === 'text'
      ? (htmlSource ? 'source' : 'page') : undefined,
  };
  // 桌面版打开文本文件时默认就能编辑;编辑接口拒绝(工作区外、编码不支持、过大)时
  // 退回只读预览。这里标出来,否则点进正文没有光标、也看不出原因。
  const readOnlyReason = !activeEdit?.editing && activeEdit?.readOnlyReason
    ? String(activeEdit.readOnlyReason) : '';
  const readOnlyBadge = readOnlyReason ? (
    <span className="ace-file-readonly-badge" data-file-readonly="true" title={readOnlyReason}>只读</span>
  ) : null;
  const csvToggle = isCsv && state.status === 'ok' ? (
    <button type="button" className="ace-preview-details-action ace-csv-view-toggle"
      onClick={() => setCsvSource((source) => !source)}>
      {csvSource ? '表格预览' : activeEdit?.editing ? '文本编辑' : '查看文本'}
    </button>
  ) : null;
  const renderMenu = (actions = [], leading = null) => actionsHost && createPortal(
    <FilePreviewMenu cwd={cwd} path={path} actions={actions}
      leading={<>{readOnlyBadge}{csvToggle}{leading}</>} />, actionsHost,
  );
  if (state.status === 'loading') {
    return <div className="ace-empty-state" {...previewAttrs}>{renderMenu()}加载中...</div>;
  }
  if (state.status === 'error' && state.missing) {
    // 文件被删掉或挪走了(重新打开关闭的页签、点旧的文件链接时常见):专门的失效页,不当成读取出错。
    return (
      <div className="ace-empty-state ace-preview-missing" data-preview-missing="true" {...previewAttrs}>
        {renderMenu()}
        <VsIcon name="warningCircle" size={28} className="ace-preview-missing-icon" />
        <div className="ace-preview-missing-title">{missingResourceMessage(path)}</div>
        <div className="text-fg-mute text-[10px] opacity-70 break-all">{path}</div>
      </div>
    );
  }
  if (state.status === 'error') {
    return (
      <div className="ace-empty-state" {...previewAttrs}>
        {renderMenu()}
        <div className="text-danger text-[12px] mb-1">{state.error}</div>
        <div className="text-fg-mute text-[10px] opacity-70 break-all">{path}</div>
      </div>
    );
  }
  if (state.status !== 'ok') return renderMenu();
  if (state.kind === 'image') {
    return (
      <div className="flex-1 flex flex-col overflow-hidden" {...previewAttrs}>
        {renderMenu()}
        <button
          type="button"
          className="ace-side-image-preview"
          title="预览图片"
          aria-label="预览图片"
          onClick={() => setImagePreview({ src: state.previewUrl, alt: path })}
        >
          <img src={state.previewUrl} alt={path} draggable="false" />
        </button>
        <ImageLightbox
          preview={imagePreview}
          contextMenuAttrs={previewAttrs}
          onClose={() => setImagePreview(null)}
        />
      </div>
    );
  }
  if (state.kind === 'pdf') {
    return (
      <div className="flex-1 flex flex-col overflow-hidden" {...previewAttrs}>
        {renderMenu()}
        <object
          className="ace-side-pdf-preview"
          data={state.previewUrl}
          type="application/pdf"
          title={path}
        >
          <div className="ace-empty-state">
            <div className="text-danger text-[12px] mb-1">当前浏览器无法内嵌预览 PDF</div>
            <div className="text-fg-mute text-[10px] opacity-70 break-all">{path}</div>
          </div>
        </object>
      </div>
    );
  }
  if (state.kind === 'word') {
    return (
      <div className="flex-1 flex flex-col overflow-hidden" {...previewAttrs}>
        <WordPreview blob={state.blob} path={path} renderMenu={renderMenu} />
      </div>
    );
  }
  if (state.kind === 'spreadsheet' || showCsvGrid) {
    return (
      <div className="flex-1 flex flex-col overflow-hidden" {...previewAttrs}>
        <SpreadsheetPreview blob={state.blob} csvText={showCsvGrid ? previewText : undefined}
          path={path} renderMenu={renderMenu} />
      </div>
    );
  }
  if (state.kind === 'presentation') {
    return (
      <div className="flex-1 flex flex-col overflow-hidden" {...previewAttrs}>
        <Suspense fallback={<div className="ace-empty-state">{renderMenu()}加载中...</div>}>
          <SlideEditor api={api} cwd={cwd} path={path} sourcePath={sourcePath} owner={owner} sessionId={sessionId}
            reloadRevision={reloadRevision} renderMenu={renderMenu} />
        </Suspense>
      </div>
    );
  }

  const isMarkdown = state.kind === 'markdown';
  const lang = state.lang;
  const editing = (state.kind === 'text' || isMarkdown) && activeEdit?.editing;
  const normalizedSourceText = normalizeSelectionSourceText(previewText);
  let codeHtml;
  if (lang && hljs.getLanguage(lang)) {
    try {
      codeHtml = hljs.highlight(normalizedSourceText, { language: lang, ignoreIllegals: true }).value;
    } catch {
      codeHtml = escapeHtml(normalizedSourceText);
    }
  } else {
    codeHtml = escapeHtml(normalizedSourceText);
  }
  const lines = codeHtml.split('\n');
  const sourceLines = normalizedSourceText.split('\n');
  const sourceLineStarts = [];
  let sourceOffset = 0;
  for (const line of sourceLines) {
    sourceLineStarts.push(sourceOffset);
    sourceOffset += line.length + 1;
  }
  const gutterW = String(lines.length).length;
  const html = `<table class="ace-line-table"><tbody>${
    lines.map((ln, i) =>
      `<tr${i + 1 === focusLine ? ' class="ace-line-focus"' : ''}><td class="ace-line-no" style="width:${gutterW + 1}ch">${i + 1}</td><td class="ace-line-code" data-source-line="${i + 1}" data-source-start="${sourceLineStarts[i] ?? 0}" data-source-length="${sourceLines[i]?.length ?? 0}">${ln || ' '}</td></tr>`
    ).join('')
  }</tbody></table>`;
  const htmlBrowserUrl = onOpenBrowser ? htmlPreviewFileUrl({ cwd, path }) : '';
  const showMarkdownRendered = isMarkdown && !markdownSource;
  const showHtmlPage = isHtmlFile && state.kind === 'text' && !htmlSource;
  const actions = [];
  if (isHtmlFile && state.kind === 'text') actions.push({
    label: htmlSource ? '浏览页面' : '查看源代码',
    icon: htmlSource ? 'eye' : 'code',
    onSelect: () => {
      setInactiveSourceSelection(null);
      if (!htmlSource) setHtmlEditing(false);
      setHtmlSource((prev) => !prev);
    },
  });
  if (htmlBrowserUrl) actions.push({
    label: '在内置浏览器中打开', icon: 'globe', onSelect: () => onOpenBrowser(htmlBrowserUrl),
  });
  if (isMarkdown) actions.push({
    label: markdownSource ? '渲染 Markdown' : '查看 Markdown 原文',
    icon: markdownSource ? 'document' : 'code',
    onSelect: () => {
      setInactiveSourceSelection(null);
      setMarkdownSource((prev) => !prev);
    },
  });
  if (!showMarkdownRendered && !showHtmlPage) actions.push({
    label: wrapPreview ? '关闭自动换行' : '开启自动换行', icon: 'wordWrap', onSelect: onToggleWrapPreview,
  });
  actions.push({ label: '复制代码', icon: 'copy', onSelect: () => copyWithToast(previewText, '已复制代码') });
  if (showHtmlPage) {
    // 可视化编辑只在桌面版、文件可编辑时开放(/api/files/editable 只在桌面版托管的 daemon 上可用)。
    const htmlEditable = !!activeEdit?.editing;
    const editButton = htmlEditable ? (
      <button type="button" className="ace-preview-details-action" aria-label="编辑页面"
        aria-pressed={htmlEditing} onClick={() => setHtmlEditing((value) => !value)}>
        <VsIcon name="PageEdit" size={16} />
      </button>
    ) : null;
    return (
      <div className="flex-1 flex flex-col overflow-hidden" {...previewAttrs}>
        {renderMenu(actions, editButton)}
        <Suspense fallback={<div className="ace-empty-state">加载中...</div>}>
          <HtmlPagePreview
            api={api}
            cwd={cwd}
            path={path}
            sourcePath={sourcePath}
            text={previewText}
            contentRevision={sourceContentRevision}
            editable={htmlEditable}
            disabled={!!activeEdit?.saving}
            editing={htmlEditable && htmlEditing}
            onEditingChange={setHtmlEditing}
            onChange={(text) => {
              setState((previous) => ({ ...previous, text, size: text.length }));
              onEditStateChangeRef.current?.({ text, error: '' });
            }}
            onSave={saveEditing}
            onOpenFile={onOpenFile}
            onAddContext={onAddContext}
          />
        </Suspense>
      </div>
    );
  }
  // 源码视图(含 Markdown 的源码模式)在 ⋯ 左边放代码明暗切换;渲染后的 Markdown 里每个代码块自带。
  const codeThemeButton = showMarkdownRendered ? null : (
    <CodeThemeToggleButton className="ace-preview-details-action" size={16} />
  );
  return (
    <div className="flex-1 flex flex-col overflow-hidden" {...previewAttrs}>
      {renderMenu(actions, codeThemeButton)}
      <div
        className={clsx('relative flex-1 min-h-0 ace-side-preview-code', editing && 'is-editing')}
        data-wrap={wrapPreview ? 'true' : 'false'}
      >
        {showMarkdownRendered ? (
          <>
            {editing ? (
              <Suspense fallback={<div className="ace-empty-state">加载中...</div>}>
                <MarkdownWysiwygEditor
                  value={previewText}
                  disabled={activeEdit.saving}
                  hostRef={previewScrollRef}
                  selectionContexts={selectionContexts}
                  sourcePath={sourcePath}
                  contentRevision={sourceContentRevision}
                  onChange={(text) => {
                    setState((previous) => ({ ...previous, text, size: text.length }));
                    onEditStateChangeRef.current?.({ text, error: '' });
                  }}
                  onSave={saveEditing}
                />
              </Suspense>
            ) : (
              <div
                ref={previewScrollRef}
                className="h-full overflow-auto ace-md ace-side-markdown-preview"
                dangerouslySetInnerHTML={{ __html: renderMarkdown(previewText) }}
              />
            )}
            <SelectionAnnotationOverlay
              layoutRevision={textZoom}
              hostRef={previewScrollRef}
              contexts={selectionContexts}
              sourcePath={sourcePath}
              sourceText={normalizedSourceText}
              contentRevision={sourceContentRevision}
              rendered
              managedDecorations={editing}
            />
          </>
        ) : (
          <>
            <div
              ref={previewScrollRef}
              className="h-full overflow-auto text-[11px] ace-preview"
              dangerouslySetInnerHTML={{ __html: html }}
            />
            {editing && (
              <HighlightedTextEditor
                owner={owner}
                cwd={cwd}
                value={previewText}
                path={path}
                wrap={wrapPreview}
                disabled={activeEdit.saving}
                previewRef={previewScrollRef}
                onInactiveSelectionChange={setInactiveSourceSelection}
                onChange={(text) => {
                  setState((previous) => ({ ...previous, text, size: text.length }));
                  onEditStateChangeRef.current?.({ text, error: '' });
                }}
                onSave={saveEditing}
              />
            )}
            <SelectionAnnotationOverlay
              layoutRevision={textZoom}
              hostRef={previewScrollRef}
              contexts={selectionContexts}
              sourcePath={sourcePath}
              sourceText={normalizedSourceText}
              contentRevision={sourceContentRevision}
              inactiveRange={inactiveSourceSelection}
            />
          </>
        )}
      </div>
    </div>
  );
}

function cssPixelLength(style, property) {
  const value = Number.parseFloat(style?.[property]);
  return Number.isFinite(value) ? value : 0;
}

function applyInitialWordPreviewFit(viewport, host, setZoom) {
  const page = host?.querySelector('section.ace-docx-preview-doc');
  const wrapper = page?.parentElement;
  if (!viewport || !page || !wrapper) return false;

  const viewportStyle = window.getComputedStyle(viewport);
  const wrapperStyle = window.getComputedStyle(wrapper);
  const pageStyle = window.getComputedStyle(page);
  const viewportRect = viewport.getBoundingClientRect();
  const viewportWidth = viewportRect.width
    - cssPixelLength(viewportStyle, 'borderLeftWidth')
    - cssPixelLength(viewportStyle, 'borderRightWidth')
    - cssPixelLength(viewportStyle, 'paddingLeft')
    - cssPixelLength(viewportStyle, 'paddingRight');
  const viewportHeight = viewportRect.height
    - cssPixelLength(viewportStyle, 'borderTopWidth')
    - cssPixelLength(viewportStyle, 'borderBottomWidth')
    - cssPixelLength(viewportStyle, 'paddingTop')
    - cssPixelLength(viewportStyle, 'paddingBottom');
  const pageWidth = page.offsetWidth
    + cssPixelLength(pageStyle, 'marginLeft')
    + cssPixelLength(pageStyle, 'marginRight')
    + cssPixelLength(wrapperStyle, 'paddingLeft')
    + cssPixelLength(wrapperStyle, 'paddingRight');
  const pageHeight = page.offsetHeight
    + cssPixelLength(pageStyle, 'marginTop')
    + cssPixelLength(pageStyle, 'marginBottom')
    + cssPixelLength(wrapperStyle, 'paddingTop')
    + cssPixelLength(wrapperStyle, 'paddingBottom');
  if (Math.min(viewportWidth, viewportHeight, pageWidth, pageHeight) <= 0) return false;

  setZoom(officePreviewFitZoom(viewportWidth, viewportHeight, pageWidth, pageHeight));
  return true;
}

function WordPreview({ blob, path, renderMenu }) {
  const hostRef = useRef(null);
  const shellRef = useRef(null);
  const viewportRef = useRef(null);
  const [error, setError] = useState('');
  const {
    zoom,
    setZoom,
    zoomIn,
    zoomOut,
  } = useOfficePreviewZoom(path, shellRef);

  useEffect(() => {
    const host = hostRef.current;
    if (!host || !blob) return undefined;
    let cancelled = false;
    let fitApplied = false;
    let fitFrame = 0;
    let fitObserver = null;
    setError('');
    host.replaceChildren();
    loadDocxRenderer().then((renderAsync) => {
      if (cancelled) return undefined;
      return renderAsync(blob, host, host, {
        className: 'ace-docx-preview-doc',
        inWrapper: true,
        ignoreWidth: false,
        ignoreHeight: false,
        breakPages: true,
        renderHeaders: true,
        renderFooters: true,
        renderFootnotes: true,
        renderEndnotes: true,
      });
    }).then(() => {
      if (cancelled) return;
      const scheduleFit = () => {
        if (cancelled || fitApplied) return;
        if (fitFrame) window.cancelAnimationFrame(fitFrame);
        fitFrame = window.requestAnimationFrame(() => {
          fitFrame = 0;
          if (cancelled || fitApplied) return;
          if (!applyInitialWordPreviewFit(viewportRef.current, host, setZoom)) return;
          fitApplied = true;
          fitObserver?.disconnect();
          fitObserver = null;
        });
      };
      const viewport = viewportRef.current;
      if (viewport && typeof ResizeObserver !== 'undefined') {
        fitObserver = new ResizeObserver(scheduleFit);
        fitObserver.observe(viewport);
      }
      scheduleFit();
    }).catch((err) => {
      if (cancelled) return;
      setError(err?.message || 'Word 文件预览失败');
    });
    return () => {
      cancelled = true;
      if (fitFrame) window.cancelAnimationFrame(fitFrame);
      fitObserver?.disconnect();
      host.replaceChildren();
    };
  }, [blob, setZoom]);

  if (error) {
    return (
      <div className="ace-empty-state">
        {renderMenu()}
        <div className="text-danger text-[12px] mb-1">{error}</div>
        <div className="text-fg-mute text-[10px] opacity-70 break-all">{path}</div>
      </div>
    );
  }

  return (
    <div ref={shellRef} className="ace-office-preview-shell">
      <div ref={viewportRef} className="ace-side-docx-preview">
        <div
          ref={hostRef}
          className="ace-side-docx-renderer"
          style={{
            zoom,
          }}
        />
      </div>
      {renderMenu(officeZoomActions(zoom, zoomIn, zoomOut))}
    </div>
  );
}

function SpreadsheetPreview({ blob, csvText, path, renderMenu }) {
  const hostRef = useRef(null);
  const shellRef = useRef(null);
  const spreadsheetRef = useRef(null);
  const zoomRef = useRef(1);
  const [error, setError] = useState('');
  const {
    zoom,
    zoomIn,
    zoomOut,
  } = useOfficePreviewZoom(path, shellRef);
  zoomRef.current = zoom;

  const syncSpreadsheetGeometry = useCallback(() => {
    const host = hostRef.current;
    const spreadsheet = spreadsheetRef.current;
    if (!host || !spreadsheet) return;
    const root = host.querySelector(':scope > .x-spreadsheet');
    if (root) root.style.zoom = String(zoomRef.current);
    spreadsheet.sheet?.reload?.();
  }, []);

  useLayoutEffect(() => {
    syncSpreadsheetGeometry();
  }, [syncSpreadsheetGeometry, zoom]);

  useEffect(() => {
    const host = hostRef.current;
    const isCsv = csvText !== undefined;
    if (!host || (!blob && !isCsv)) return undefined;
    let cancelled = false;
    let resizeObserver = null;
    let spreadsheet = null;
    setError('');
    host.replaceChildren();

    const render = async () => {
      try {
        const [buffer, office] = await Promise.all([
          blob?.arrayBuffer(),
          loadSpreadsheetRuntime(),
        ]);
        if (cancelled) return;
        const data = isCsv ? office.parseCsvText(csvText) : office.parseWorkbookArrayBuffer(buffer);
        const factory = window.x_spreadsheet;
        if (typeof factory !== 'function') {
          throw new Error('x-spreadsheet renderer unavailable');
        }
        spreadsheet = factory(host, {
          mode: 'read',
          evalPaused: isCsv,
          showToolbar: false,
          showGrid: true,
          showContextmenu: false,
          showBottomBar: data.length > 1,
          view: {
            height: () => officePreviewLogicalSize(host.clientHeight, zoomRef.current, 120),
            width: () => officePreviewLogicalSize(host.clientWidth, zoomRef.current, 120),
          },
          row: {
            len: 100,
            height: 24,
          },
          col: {
            len: 26,
            width: 100,
            indexWidth: 46,
            minWidth: 60,
          },
        });
        spreadsheetRef.current = spreadsheet;
        spreadsheet.loadData(data);
        syncSpreadsheetGeometry();
        if (typeof ResizeObserver !== 'undefined') {
          resizeObserver = new ResizeObserver(syncSpreadsheetGeometry);
          resizeObserver.observe(host);
        }
      } catch (err) {
        if (cancelled) return;
        setError(err?.message || '表格预览失败');
      }
    };
    render();

    return () => {
      cancelled = true;
      resizeObserver?.disconnect();
      host.replaceChildren();
      if (spreadsheetRef.current === spreadsheet) spreadsheetRef.current = null;
      spreadsheet = null;
    };
  }, [blob, csvText, syncSpreadsheetGeometry]);

  return (
    <div ref={shellRef} className="ace-office-preview-shell">
      <div ref={hostRef} className="ace-side-spreadsheet-preview" hidden={!!error} />
      {error && <div role="alert" className="ace-empty-state text-danger">{error}</div>}
      {renderMenu(error ? [] : officeZoomActions(zoom, zoomIn, zoomOut))}
    </div>
  );
}
