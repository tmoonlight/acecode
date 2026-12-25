// Word 预览(docs/documents.md)。内容由 openedDocuments 先画好,这里只负责放上去、缩放和选中后的操作。
import { useCallback, useEffect, useLayoutEffect, useRef, useState } from 'react';
import '../../styles/document-preview.css';
import { CONTEXT_MENU_DELEGATE_EVENT, openDesktopContextMenu } from '../../lib/desktopContextMenu.js';
import { selectionPointerViewportRect } from '../../lib/selectionActionPopover.js';
import { selectionContextFromWindowSelection } from '../../lib/selectionChatContext.js';
import { sendDocumentSelection, shortRevision } from '../../lib/documents/documentContext.js';
import { useOpenedDocument } from '../../lib/documents/useOpenedDocument.js';
import { layoutWord, paragraphRects, placeWord, textRects } from '../../lib/documents/wordFlow.js';
import { paragraphElement, parseWordPlace, rangeInParagraph } from '../../lib/documents/wordParagraphs.js';
import { WORD_ZOOM_LIMITS } from '../../lib/documents/wordZoom.js';
import { officeZoomActions } from '../OfficePreviewControls.jsx';
import { DocumentFloatBar } from './DocumentFloatBar.jsx';
import { DocumentRequestMarks } from './DocumentRequestMarks.jsx';
import { DocumentStatus } from './DocumentStatus.jsx';
import { WordFormatBar } from './WordFormatBar.jsx';
import { documentSelectionMenu } from './documentMenu.js';
import { useDocumentEditing } from './useDocumentEditing.js';
import { useWordEditing } from './useWordEditing.js';
import { WORD_STAGE, useWordZoom } from './useWordZoom.js';

const CONTEXT_MENU_DELEGATE = 'word-preview';
const MAX_MARKED_PARAGRAPHS = 60;
const [Stage, Holder] = WORD_STAGE;

export default function WordPreview({ api, cwd, path, sourcePath, contexts, reloadRevision, renderMenu }) {
  const store = useOpenedDocument('word', api, cwd, path, reloadRevision);
  const shellRef = useRef(null);
  const frameRef = useRef(null);
  const viewportRef = useRef(null);
  const holderRef = useRef(null);
  const hostRef = useRef(null);
  const shownRef = useRef(null); // 正显示着的内容,和它是哪个文件的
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
  const words = useWordEditing({ store, hostRef, frameRef, shellRef, viewportRef, editable: canType, run, layout, onLayout: relayout, onUnplaced: (event) => send('actions', selectionPointerViewportRect(event)) });
  const { swap, picked } = words;
  const { show, step } = useWordZoom({ store, content, shellRef, viewportRef, holderRef, onLayout: relayout });

  // 换上新内容。
  useLayoutEffect(() => {
    if (!content) return;
    store.view ??= { top: 0, left: 0, zoom: 0 };
    swap(() => {
      const { current: shown } = shownRef;
      placeWord(hostRef.current, content, shown?.store === store ? shown.content : null, relayout);
      shownRef.current = { store, content };
      show();
    });
    relayout();
  }, [content, relayout, show, store, swap]);

  useEffect(() => {
    const viewport = viewportRef.current;
    let frame = 0;
    const measure = () => {
      frame = 0;
      if (content && !content.lined && layoutWord(content)) show(); // 放上去的时候面板还没展开,量不出大小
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
  }, [content, show, store]);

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
        <div ref={viewportRef} className="ace-side-docx-preview" tabIndex={-1}>
          <Stage className="ace-word-stage">
            <Holder ref={holderRef} className="ace-word-holder">
              <div ref={hostRef} data-desktop-context-menu-editable />
            </Holder>
          </Stage>
        </div>
        {content && <DocumentRequestMarks contexts={contexts} sourcePath={sourcePath} store={store} frameRef={frameRef} locate={locate} layout={layout} />}
        {canType && picked && (
          <DocumentFloatBar anchor={picked} frameRef={frameRef} look={words.look} onFormat={words.format} onAnnotate={() => send('annotation')} />
        )}
        {words.hint && <div role="status" className="ace-document-hint" style={{ left: words.hint.left, top: words.hint.top }}>{words.hint.text}</div>}
        {words.problem && <div role="alert" className="ace-sheet-problem" style={{ left: words.problem.left, top: words.problem.top }}>{words.problem.text}</div>}
        <DocumentStatus store={store} path={path} />
      </div>
      {renderMenu(content ? [...editing.menu, ...officeZoomActions(store.view?.zoom ?? 1, () => step(1), () => step(-1), WORD_ZOOM_LIMITS)] : [])}
    </div>
  );
}
