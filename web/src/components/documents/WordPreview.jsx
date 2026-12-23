// Word 预览(docs/documents.md)。内容由 openedDocuments 先画好,这里只负责放上去、缩放和选中后的操作。
import { useCallback, useEffect, useLayoutEffect, useRef, useState } from 'react';
import '../../styles/document-preview.css';
import { CONTEXT_MENU_DELEGATE_EVENT, openDesktopContextMenu } from '../../lib/desktopContextMenu.js';
import { clampOfficePreviewZoom, officePreviewFitZoom } from '../../lib/officePreviewZoom.js';
import { selectionPointerViewportRect } from '../../lib/selectionActionPopover.js';
import { selectionContextFromWindowSelection } from '../../lib/selectionChatContext.js';
import { sendDocumentSelection, shortRevision } from '../../lib/documents/documentContext.js';
import { useOpenedDocument } from '../../lib/documents/useOpenedDocument.js';
import { layoutWord, paragraphRects, textRects } from '../../lib/documents/wordFlow.js';
import { paragraphElement, parseWordPlace, rangeInParagraph } from '../../lib/documents/wordParagraphs.js';
import { officeZoomActions, useOfficePreviewZoom } from '../OfficePreviewControls.jsx';
import { DocumentFloatBar } from './DocumentFloatBar.jsx';
import { DocumentRequestMarks } from './DocumentRequestMarks.jsx';
import { DocumentStatus } from './DocumentStatus.jsx';
import { WordFormatBar } from './WordFormatBar.jsx';
import { documentSelectionMenu } from './documentMenu.js';
import { useDocumentEditing } from './useDocumentEditing.js';
import { useWordEditing } from './useWordEditing.js';

const CONTEXT_MENU_DELEGATE = 'word-preview';
const MAX_MARKED_PARAGRAPHS = 60;
const RESIZE_SETTLE_MS = 300;

function cssPixelLength(style, property) {
  const value = Number.parseFloat(style?.[property] || '0');
  return Number.isFinite(value) ? value : 0;
}

// 整张纸正好放得下的缩放,面板没展开时是 0。
function wordFitZoom(viewport, host) {
  const page = host?.querySelector('section.ace-docx-preview-doc');
  const wrapper = page?.parentElement;
  if (!viewport || !page || !wrapper) return 0;
  const sum = (style, properties) => properties.reduce((total, property) => total + cssPixelLength(style, property), 0);
  const viewportStyle = window.getComputedStyle(viewport);
  const wrapperStyle = window.getComputedStyle(wrapper);
  const pageStyle = window.getComputedStyle(page);
  const viewportRect = viewport.getBoundingClientRect();
  const viewportWidth = viewportRect.width - sum(viewportStyle, ['borderLeftWidth', 'borderRightWidth', 'paddingLeft', 'paddingRight']);
  const viewportHeight = viewportRect.height - sum(viewportStyle, ['borderTopWidth', 'borderBottomWidth', 'paddingTop', 'paddingBottom']);
  const sheet = page.querySelector('.ace-word-sheet') ?? page; // 自然排满断成几张纸的,按一张算
  const pageWidth = page.offsetWidth + sum(pageStyle, ['marginLeft', 'marginRight']) + sum(wrapperStyle, ['paddingLeft', 'paddingRight']);
  const pageHeight = sheet.offsetHeight + sum(pageStyle, ['marginTop', 'marginBottom']) + sum(wrapperStyle, ['paddingTop', 'paddingBottom']);
  if (Math.min(viewportWidth, viewportHeight, pageWidth, pageHeight) <= 0) return 0;
  return officePreviewFitZoom(viewportWidth, viewportHeight, pageWidth, pageHeight);
}

export default function WordPreview({ api, cwd, path, sourcePath, contexts, reloadRevision, renderMenu }) {
  const store = useOpenedDocument('word', api, cwd, path, reloadRevision);
  const shellRef = useRef(null);
  const frameRef = useRef(null);
  const viewportRef = useRef(null);
  const hostRef = useRef(null);
  const { zoom, setZoom, zoomIn, zoomOut } = useOfficePreviewZoom(path, shellRef);
  const [layout, setLayout] = useState(0); // 滚动、缩放、换内容、打字后加一,编号跟着重画
  const relayout = useCallback(() => setLayout((value) => value + 1), []);
  const content = store?.status === 'ready' ? store.content : null;

  const editing = useDocumentEditing({ store, shellRef });
  const { editable, run } = editing;
  const canType = editable && !!content?.paragraphs;
  const send = (action, rect = null) => {
    const context = selectionContextFromWindowSelection({ target: hostRef.current });
    if (context) sendDocumentSelection(action, context, rect ?? window.getSelection().getRangeAt(0).getBoundingClientRect());
  };
  const words = useWordEditing({ store, hostRef, frameRef, shellRef, editable: canType, run, layout, onLayout: relayout, onUnplaced: (event) => send('actions', selectionPointerViewportRect(event)) });
  const { swap, picked } = words;

  // 换上新内容。滚动位置和缩放记在 store 上:自动更新、切走页签再回来都接着看原来的地方。
  useLayoutEffect(() => {
    if (!content) return undefined;
    const viewport = viewportRef.current;
    const view = store.view ??= { top: 0, left: 0, zoom: 0 };
    swap(() => {
      hostRef.current.replaceChildren(content.host);
      layoutWord(content);
    });
    if (view.zoom) setZoom(view.zoom);
    viewport.scrollTo(view.left, view.top);
    setLayout((value) => value + 1);
    if (view.zoom) return undefined;
    let frame = 0;
    const fit = () => {
      cancelAnimationFrame(frame);
      frame = requestAnimationFrame(() => {
        const fit = wordFitZoom(viewport, content.host);
        if (!fit) return;
        observer.disconnect();
        Object.assign(view, { zoom: fit, fit });
        setZoom(fit);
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
      if (store.content) layoutWord(store.content); // 缩放后每行放得下的字会差一点,断页的位置重新算
      // 缩放后滚动位置仍按新的高度算。
      viewportRef.current.scrollTo(store.view.left, store.view.top);
    }
    setLayout((value) => value + 1);
  }, [store, zoom]);

  // 窗口或面板改了大小:停下来以后按新的大小调整一次,拖动的过程中不重画。自己放大缩小过的,按同样的比例变。
  useEffect(() => {
    const viewport = viewportRef.current;
    let timer = 0;
    const settle = () => {
      const view = store?.view;
      const fit = view?.fit && content ? wordFitZoom(viewport, content.host) : 0;
      if (!fit || fit === view.fit) return;
      const next = clampOfficePreviewZoom(view.zoom * fit / view.fit);
      view.fit = fit;
      if (next === view.zoom) return;
      view.top *= next / view.zoom; // 还看着原来的地方
      setZoom(next);
    };
    const observer = new ResizeObserver(() => {
      clearTimeout(timer);
      timer = setTimeout(settle, RESIZE_SETTLE_MS);
    });
    observer.observe(viewport);
    return () => {
      clearTimeout(timer);
      observer.disconnect();
    };
  }, [content, setZoom, store]);

  useEffect(() => {
    const viewport = viewportRef.current;
    let frame = 0;
    const measure = () => {
      frame = 0;
      if (content && !content.lined) layoutWord(content); // 放上去的时候面板还没展开,量不出大小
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
        leadingItems: documentSelectionMenu(() => sendDocumentSelection('annotation', context, rect)),
      });
    };
    window.addEventListener(CONTEXT_MENU_DELEGATE_EVENT, onDelegate);
    return () => window.removeEventListener(CONTEXT_MENU_DELEGATE_EVENT, onDelegate);
  }, []);

  const locate = useCallback(({ place, start_offset: start, end_offset: end }) => {
    const numbers = parseWordPlace(place);
    const frame = frameRef.current.getBoundingClientRect();
    if (!numbers) return [];
    const rects = [];
    for (let number = numbers.first; number <= Math.min(numbers.last, numbers.first + MAX_MARKED_PARAGRAPHS); number += 1) {
      const paragraph = paragraphElement(hostRef.current, number);
      if (!paragraph) continue;
      const range = end > start ? rangeInParagraph(paragraph, start, end) : null;
      rects.push(...(range ? textRects(range) : paragraphRects(paragraph)));
    }
    return rects.filter((rect) => rect.width && rect.height)
      .map((rect) => ({ left: rect.left - frame.left, top: rect.top - frame.top, width: rect.width, height: rect.height }));
  }, []);

  return (
    <div ref={shellRef} className="ace-office-preview-shell ace-document-preview" data-document-preview="word" tabIndex={-1}
      data-document-revision={content ? shortRevision(store.revision) : undefined}
      data-document-editable={editable ? 'true' : undefined} data-document-typing={canType ? 'true' : undefined}
      data-ace-own-selection={canType ? 'true' : undefined}
      onKeyDown={(event) => { words.onKeyDown(event); editing.onKeyDown(event); }}
      data-desktop-context-menu-delegate={CONTEXT_MENU_DELEGATE}>
      {canType && <WordFormatBar content={content} editing={words} />}
      <div ref={frameRef} className="ace-document-frame">
        <div ref={viewportRef} className="ace-side-docx-preview">
          <div ref={hostRef} className="ace-side-docx-renderer" data-desktop-context-menu-editable style={{ zoom }} />
        </div>
        {content && <DocumentRequestMarks contexts={contexts} sourcePath={sourcePath} store={store} frameRef={frameRef} locate={locate} layout={layout} />}
        {canType && picked && (
          <DocumentFloatBar anchor={picked} frameRef={frameRef} look={words.look} onFormat={words.format} onAnnotate={() => send('annotation')} />
        )}
        {words.hint && <div role="status" className="ace-document-hint" style={{ left: words.hint.left, top: words.hint.top }}>{words.hint.text}</div>}
        {words.problem && <div role="alert" className="ace-sheet-problem" style={{ left: words.problem.left, top: words.problem.top }}>{words.problem.text}</div>}
        <DocumentStatus store={store} path={path} />
      </div>
      {renderMenu(content ? [...editing.menu, ...officeZoomActions(zoom, zoomIn, zoomOut)] : [])}
    </div>
  );
}
