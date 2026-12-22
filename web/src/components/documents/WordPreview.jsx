// Word 预览(docs/documents.md)。内容由 openedDocuments 先画好,这里只负责放上去、缩放和选中后的操作。
import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import '../../styles/document-preview.css';
import { CONTEXT_MENU_DELEGATE_EVENT, openDesktopContextMenu } from '../../lib/desktopContextMenu.js';
import { officePreviewFitZoom } from '../../lib/officePreviewZoom.js';
import { selectionContextFromWindowSelection } from '../../lib/selectionChatContext.js';
import { sendDocumentSelection, shortRevision } from '../../lib/documents/documentContext.js';
import { useOpenedDocument } from '../../lib/documents/useOpenedDocument.js';
import { NEW_COMMENT } from '../../lib/documents/documentStore.js';
import { commentRanges, draftSpot, paragraphElement, parseWordPlace, rangeInParagraph, wordCommentDraft } from '../../lib/documents/wordParagraphs.js';
import { officeZoomActions, useOfficePreviewZoom } from '../OfficePreviewControls.jsx';
import { DocumentCommentMarks, DocumentComments } from './DocumentComments.jsx';
import { DocumentRequestMarks } from './DocumentRequestMarks.jsx';
import { DocumentStatus } from './DocumentStatus.jsx';
import { WordFormatBar } from './WordFormatBar.jsx';
import { documentSelectionMenu } from './documentMenu.js';
import { useDocumentEditing } from './useDocumentEditing.js';
import { useWordEditing } from './useWordEditing.js';

const CONTEXT_MENU_DELEGATE = 'word-preview';
const MAX_MARKED_PARAGRAPHS = 60;
const noPlace = () => ''; // 批在哪里由正文里的底色表示

function cssPixelLength(style, property) {
  const value = Number.parseFloat(style?.[property] || '0');
  return Number.isFinite(value) ? value : 0;
}

function applyInitialWordPreviewFit(viewport, host, setZoom) {
  const page = host?.querySelector('section.ace-docx-preview-doc');
  const wrapper = page?.parentElement;
  if (!viewport || !page || !wrapper) return false;
  const sum = (style, properties) => properties.reduce((total, property) => total + cssPixelLength(style, property), 0);
  const viewportStyle = window.getComputedStyle(viewport);
  const wrapperStyle = window.getComputedStyle(wrapper);
  const pageStyle = window.getComputedStyle(page);
  const viewportRect = viewport.getBoundingClientRect();
  const viewportWidth = viewportRect.width - sum(viewportStyle, ['borderLeftWidth', 'borderRightWidth', 'paddingLeft', 'paddingRight']);
  const viewportHeight = viewportRect.height - sum(viewportStyle, ['borderTopWidth', 'borderBottomWidth', 'paddingTop', 'paddingBottom']);
  const pageWidth = page.offsetWidth + sum(pageStyle, ['marginLeft', 'marginRight']) + sum(wrapperStyle, ['paddingLeft', 'paddingRight']);
  const pageHeight = page.offsetHeight + sum(pageStyle, ['marginTop', 'marginBottom']) + sum(wrapperStyle, ['paddingTop', 'paddingBottom']);
  if (Math.min(viewportWidth, viewportHeight, pageWidth, pageHeight) <= 0) return false;
  setZoom(officePreviewFitZoom(viewportWidth, viewportHeight, pageWidth, pageHeight));
  return true;
}

export default function WordPreview({ api, cwd, path, sourcePath, sessionId, contexts, reloadRevision, renderMenu }) {
  const store = useOpenedDocument('word', api, cwd, path, reloadRevision);
  const shellRef = useRef(null);
  const frameRef = useRef(null);
  const viewportRef = useRef(null);
  const hostRef = useRef(null);
  const { zoom, setZoom, zoomIn, zoomOut } = useOfficePreviewZoom(path, shellRef);
  const [layout, setLayout] = useState(0); // 滚动、缩放、换内容、打字后加一,编号跟着重画
  const relayout = useCallback(() => setLayout((value) => value + 1), []);
  const content = store?.status === 'ready' ? store.content : null;

  const startComment = useCallback(() => {
    const selection = window.getSelection();
    const range = selection?.rangeCount ? selection.getRangeAt(0) : null;
    const draft = range && hostRef.current.contains(range.commonAncestorContainer) ? wordCommentDraft(range) : null;
    if (draft) store.startDraft(NEW_COMMENT, draft);
  }, [store]);
  const editing = useDocumentEditing({ store, shellRef, startComment });
  const { editable, run } = editing;
  const canType = editable && !!content?.paragraphs;
  const words = useWordEditing({ store, hostRef, frameRef, shellRef, editable: canType, run, layout, onLayout: relayout });
  const { swap } = words;

  // 换上新内容。滚动位置和缩放记在 store 上:自动更新、切走页签再回来都接着看原来的地方。
  useLayoutEffect(() => {
    if (!content) return undefined;
    const viewport = viewportRef.current;
    const view = store.view ??= { top: 0, left: 0, zoom: 0 };
    swap(() => hostRef.current.replaceChildren(content.host));
    if (view.zoom) setZoom(view.zoom);
    viewport.scrollTo(view.left, view.top);
    setLayout((value) => value + 1);
    if (view.zoom) return undefined;
    let frame = 0;
    const fit = () => {
      cancelAnimationFrame(frame);
      frame = requestAnimationFrame(() => {
        if (applyInitialWordPreviewFit(viewport, content.host, (value) => { view.zoom = value; setZoom(value); })) observer.disconnect();
      });
    };
    const observer = new ResizeObserver(fit); // 面板还没展开时量不出大小,等它有了尺寸
    observer.observe(viewport);
    return () => {
      cancelAnimationFrame(frame);
      observer.disconnect();
    };
  }, [content, setZoom, store, swap]);

  useLayoutEffect(() => {
    if (store?.view?.zoom) {
      store.view.zoom = zoom;
      // 缩放后滚动位置仍按新的高度算。
      viewportRef.current.scrollTo(store.view.left, store.view.top);
    }
    setLayout((value) => value + 1);
  }, [store, zoom]);

  useEffect(() => {
    const viewport = viewportRef.current;
    let frame = 0;
    const measure = () => {
      frame = 0;
      if (store?.view && content?.host.isConnected) Object.assign(store.view, { top: viewport.scrollTop, left: viewport.scrollLeft });
      setLayout((value) => value + 1);
    };
    const schedule = () => { frame ||= requestAnimationFrame(measure); };
    viewport.addEventListener('scroll', schedule, { passive: true });
    const observer = new ResizeObserver(schedule);
    observer.observe(viewport);
    return () => {
      cancelAnimationFrame(frame);
      viewport.removeEventListener('scroll', schedule);
      observer.disconnect();
    };
  }, [content, store]);

  useEffect(() => {
    const onDelegate = ({ detail }) => {
      if (detail.handled || detail.name !== CONTEXT_MENU_DELEGATE || !shellRef.current?.contains(detail.element)) return;
      const context = selectionContextFromWindowSelection({ target: detail.target });
      if (!context) return;
      const rect = window.getSelection().getRangeAt(0).getBoundingClientRect();
      detail.handled = true;
      openDesktopContextMenu({
        x: detail.x, y: detail.y, target: detail.target, placement: 'pointer', showIcons: false,
        leadingItems: documentSelectionMenu((action) => sendDocumentSelection(action, context, rect), {
          sessionId, onComment: editable && context.source.place ? startComment : null,
        }),
      });
    };
    window.addEventListener(CONTEXT_MENU_DELEGATE_EVENT, onDelegate);
    return () => window.removeEventListener(CONTEXT_MENU_DELEGATE_EVENT, onDelegate);
  }, [editable, sessionId, startComment]);

  const locate = useCallback(({ place, start_offset: start, end_offset: end }) => {
    const numbers = parseWordPlace(place);
    const frame = frameRef.current.getBoundingClientRect();
    if (!numbers) return [];
    const rects = [];
    for (let number = numbers.first; number <= Math.min(numbers.last, numbers.first + MAX_MARKED_PARAGRAPHS); number += 1) {
      const paragraph = paragraphElement(hostRef.current, number);
      if (!paragraph) continue;
      const range = end > start ? rangeInParagraph(paragraph, start, end) : null;
      rects.push(...(range ? range.getClientRects() : [paragraph.getBoundingClientRect()]));
    }
    return rects.filter((rect) => rect.width && rect.height)
      .map((rect) => ({ left: rect.left - frame.left, top: rect.top - frame.top, width: rect.width, height: rect.height }));
  }, []);

  // 文件自带的批注。正在写的那条也标出来,用户看得见它批在哪里。
  const [activeComment, setActiveComment] = useState('');
  const draft = store?.drafts.get(NEW_COMMENT);
  const spot = draft && !draft.lost ? draft.edit : null;
  const comments = store?.comments;
  const marked = useMemo(() => {
    if (!content) return [];
    const all = spot ? [{ id: NEW_COMMENT, ...draftSpot(draft) }, ...comments] : comments;
    return all.map((comment) => ({ ...comment, ranges: commentRanges(content.host, comment) }));
    // draft 每打一个字都换,位置只看 spot。改过字之后(patches)重新找。
  }, [comments, content, spot, store?.patches]);
  const locateComment = useCallback(({ ranges }) => {
    const frame = frameRef.current.getBoundingClientRect();
    return ranges.flatMap((range) => [...range.getClientRects()]).filter((rect) => rect.width && rect.height)
      .map((rect) => ({ left: rect.left - frame.left, top: rect.top - frame.top, width: rect.width, height: rect.height }));
  }, []);
  const selectComment = useCallback((comment) => {
    setActiveComment(comment.id);
    const rect = marked.find((item) => item.id === comment.id)?.ranges[0]?.getBoundingClientRect();
    if (!rect) return;
    const viewport = viewportRef.current;
    const box = viewport.getBoundingClientRect();
    if (rect.top < box.top + 24 || rect.bottom > box.bottom - 24) viewport.scrollBy(0, rect.top - box.top - box.height / 3);
  }, [marked]);
  // 点在被批的文字上:在列表里指出是哪条。
  const onPageClick = (event) => {
    if (!window.getSelection()?.isCollapsed) return;
    const hit = marked.findLast(({ id, ranges }) => id !== NEW_COMMENT && ranges.some((range) => [...range.getClientRects()].some((rect) => (
      event.clientX >= rect.left && event.clientX <= rect.right && event.clientY >= rect.top && event.clientY <= rect.bottom
    ))));
    setActiveComment(hit?.id ?? '');
    if (hit && store.commentsHidden) store.showComments(true);
  };

  return (
    <div ref={shellRef} className="ace-office-preview-shell ace-document-preview" data-document-preview="word" tabIndex={-1}
      data-document-revision={content ? shortRevision(store.revision) : undefined}
      data-document-editable={editable ? 'true' : undefined} data-document-typing={canType ? 'true' : undefined}
      onKeyDown={(event) => { words.onKeyDown(event); editing.onKeyDown(event); }}
      data-desktop-context-menu-delegate={CONTEXT_MENU_DELEGATE}>
      <div className="ace-document-body">
        <div className="ace-document-main is-column">
          {canType && <WordFormatBar content={content} editing={words} />}
          <div ref={frameRef} className="ace-document-frame">
            <div ref={viewportRef} className="ace-side-docx-preview" onClick={onPageClick}>
              <div
                ref={hostRef}
                className="ace-side-docx-renderer"
                data-desktop-context-menu-editable
                style={{
                  zoom,
                }}
              />
            </div>
            {content && (
              <>
                <DocumentCommentMarks comments={marked} activeId={spot ? NEW_COMMENT : activeComment} frameRef={frameRef} locate={locateComment} layout={layout} />
                <DocumentRequestMarks contexts={contexts} sourcePath={sourcePath} store={store} frameRef={frameRef} locate={locate} layout={layout} />
              </>
            )}
            {words.hint && <div role="status" className="ace-document-hint" style={{ left: words.hint.left, top: words.hint.top }}>{words.hint.text}</div>}
            {words.problem && <div role="alert" className="ace-sheet-problem" style={{ left: words.problem.left, top: words.problem.top }}>{words.problem.text}</div>}
            <DocumentStatus store={store} path={path} />
          </div>
        </div>
        {content && (
          <DocumentComments store={store} editable={editable} activeId={activeComment} placeOf={noPlace} onSelect={selectComment} run={editing.run} />
        )}
      </div>
      {renderMenu(content ? [...editing.menu, ...officeZoomActions(zoom, zoomIn, zoomOut)] : [])}
    </div>
  );
}
