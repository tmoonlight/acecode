// Word 预览(docs/documents.md)。内容由 openedDocuments 先画好,这里只负责放上去、缩放和选中后的操作。
import { useCallback, useEffect, useLayoutEffect, useRef, useState } from 'react';
import '../../styles/document-preview.css';
import { CONTEXT_MENU_DELEGATE_EVENT, openDesktopContextMenu } from '../../lib/desktopContextMenu.js';
import { officePreviewFitZoom } from '../../lib/officePreviewZoom.js';
import { selectionContextFromWindowSelection } from '../../lib/selectionChatContext.js';
import { sendDocumentSelection, shortRevision } from '../../lib/documents/documentContext.js';
import { useOpenedDocument } from '../../lib/documents/useOpenedDocument.js';
import { paragraphElement, parseWordPlace, rangeInParagraph } from '../../lib/documents/wordParagraphs.js';
import { officeZoomActions, useOfficePreviewZoom } from '../OfficePreviewControls.jsx';
import { DocumentRequestMarks } from './DocumentRequestMarks.jsx';
import { DocumentStatus } from './DocumentStatus.jsx';
import { documentSelectionMenu } from './documentMenu.js';

const CONTEXT_MENU_DELEGATE = 'word-preview';
const MAX_MARKED_PARAGRAPHS = 60;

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
  const viewportRef = useRef(null);
  const hostRef = useRef(null);
  const { zoom, setZoom, zoomIn, zoomOut } = useOfficePreviewZoom(path, shellRef);
  const [layout, setLayout] = useState(0); // 滚动、缩放、换内容后加一,编号跟着重画
  const content = store?.status === 'ready' ? store.content : null;

  // 换上新内容。滚动位置和缩放记在 store 上:自动更新、切走页签再回来都接着看原来的地方。
  useLayoutEffect(() => {
    if (!content) return undefined;
    const viewport = viewportRef.current;
    const view = store.view ??= { top: 0, left: 0, zoom: 0 };
    hostRef.current.replaceChildren(content.host);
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
  }, [content, setZoom, store]);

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
        leadingItems: documentSelectionMenu((action) => sendDocumentSelection(action, context, rect), { sessionId }),
      });
    };
    window.addEventListener(CONTEXT_MENU_DELEGATE_EVENT, onDelegate);
    return () => window.removeEventListener(CONTEXT_MENU_DELEGATE_EVENT, onDelegate);
  }, [sessionId]);

  const locate = useCallback(({ place, start_offset: start, end_offset: end }) => {
    const numbers = parseWordPlace(place);
    const frame = shellRef.current.getBoundingClientRect();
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

  return (
    <div ref={shellRef} className="ace-office-preview-shell" data-document-preview="word"
      data-document-revision={content ? shortRevision(store.revision) : undefined}
      data-desktop-context-menu-delegate={CONTEXT_MENU_DELEGATE}>
      <div ref={viewportRef} className="ace-side-docx-preview">
        <div
          ref={hostRef}
          className="ace-side-docx-renderer"
          style={{
            zoom,
          }}
        />
      </div>
      {content && <DocumentRequestMarks contexts={contexts} sourcePath={sourcePath} store={store} frameRef={shellRef} locate={locate} layout={layout} />}
      <DocumentStatus store={store} path={path} />
      {renderMenu(content ? officeZoomActions(zoom, zoomIn, zoomOut) : [])}
    </div>
  );
}
