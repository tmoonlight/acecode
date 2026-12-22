// 表格预览(docs/documents.md):.xlsx / .xlsm 和 .csv 的表格视图。
import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import '../../styles/document-preview.css';
import { CONTEXT_MENU_DELEGATE_EVENT, openDesktopContextMenu } from '../../lib/desktopContextMenu.js';
import { sendDocumentSelection, sheetContext } from '../../lib/documents/documentContext.js';
import { sheetCommentDraft, replyDraft, noteDraft } from '../../lib/documents/documentComments.js';
import { NEW_COMMENT } from '../../lib/documents/documentStore.js';
import { cellName, parseSheetPlace, rangeName } from '../../lib/documents/sheetAddress.js';
import { createSheetGrid } from '../../lib/documents/sheetGrid.js';
import { useOpenedDocument } from '../../lib/documents/useOpenedDocument.js';
import { parseCsvText } from '../../lib/officePreview.js';
import { selectionPointerViewportRect } from '../../lib/selectionActionPopover.js';
import { VsIcon } from '../Icon.jsx';
import { officeZoomActions, useOfficePreviewZoom } from '../OfficePreviewControls.jsx';
import { DocumentCommentMarks, DocumentComments } from './DocumentComments.jsx';
import { DocumentRequestMarks } from './DocumentRequestMarks.jsx';
import { DocumentStatus } from './DocumentStatus.jsx';
import { SheetField, SheetFormatBar, SheetFormula, useSheetEditing } from './SheetEditing.jsx';
import { requestLabel, documentSelectionMenu } from './documentMenu.js';
import { useDocumentEditing } from './useDocumentEditing.js';

const CONTEXT_MENU_DELEGATE = 'sheet-preview';

// 表格控件本身:创建、换内容、跟着大小和缩放重画。view 是上次看到的位置。
function useSheetGrid({ hostRef, sheets, patches = 0, zoom, viewOwner }) {
  const gridRef = useRef(null);
  const zoomRef = useRef(zoom);
  zoomRef.current = zoom;
  const latest = useRef(null);
  latest.current = { sheets, viewOwner };
  const [layout, setLayout] = useState(0); // 选区、滚动、大小变化后加一
  const [error, setError] = useState('');
  const tabs = sheets ? sheets.length > 1 : null;

  // 只有一张表时不显示标签栏,控件不能中途改,所以张数从一张变多张时重建。
  useEffect(() => {
    if (tabs === null) return undefined;
    const host = hostRef.current;
    let disposed = false;
    let grid = null;
    let observer = null;
    const onChange = () => {
      if (disposed || !gridRef.current) return;
      latest.current.viewOwner.view = grid.view();
      setLayout((value) => value + 1);
    };
    setError('');
    createSheetGrid(host, { tabs, zoom: () => zoomRef.current, onChange, cancelled: () => disposed }).then((created) => {
      if (!created) return;
      grid = created;
      const { sheets: data, viewOwner: owner } = latest.current;
      grid.load(data, owner.view);
      gridRef.current = grid;
      grid.loaded = data;
      observer = new ResizeObserver(() => grid.resize());
      observer.observe(host);
      onChange();
    }).catch((err) => { if (!disposed) setError(err?.message || '表格预览失败'); });
    return () => {
      disposed = true;
      observer?.disconnect();
      grid?.dispose();
      gridRef.current = null;
    };
  }, [hostRef, tabs]);

  useLayoutEffect(() => {
    const grid = gridRef.current;
    if (!grid || !sheets || grid.loaded === sheets) return;
    grid.loaded = sheets;
    grid.load(sheets, latest.current.viewOwner.view);
  }, [sheets]);

  // 自己改过几格:就地换上。
  useLayoutEffect(() => { if (patches > 0) gridRef.current?.refresh(latest.current.sheets); }, [patches]);

  useLayoutEffect(() => { gridRef.current?.resize(); }, [zoom]);
  return { gridRef, layout, error };
}

function parseCsv(text) {
  try {
    return { sheets: parseCsvText(text), error: '' };
  } catch (error) {
    return { sheets: null, error: error?.message || '表格预览失败' };
  }
}

export function CsvPreview({ text, path, renderMenu }) {
  const { sheets, error } = useMemo(() => parseCsv(text), [text]);
  const shellRef = useRef(null);
  const hostRef = useRef(null);
  const [viewOwner] = useState({});
  const { zoom, zoomIn, zoomOut } = useOfficePreviewZoom(path, shellRef);
  const grid = useSheetGrid({ hostRef, sheets, zoom, viewOwner });
  const message = error || grid.error;
  return (
    <div ref={shellRef} className="ace-office-preview-shell">
      <div ref={hostRef} className="ace-side-spreadsheet-preview" hidden={!!message} />
      {message && <div role="alert" className="ace-empty-state text-danger">{message}</div>}
      {renderMenu(message ? [] : officeZoomActions(zoom, zoomIn, zoomOut))}
    </div>
  );
}

const NO_VIEW = {};
const cellPlace = (sheet, { sri, sci }) => `${sheet.name}!${cellName(sri, sci)}`;

export default function SheetPreview({ api, cwd, path, sourcePath, sessionId, contexts, reloadRevision, renderMenu }) {
  const store = useOpenedDocument('spreadsheet', api, cwd, path, reloadRevision);
  const shellRef = useRef(null);
  const areaRef = useRef(null);
  const hostRef = useRef(null);
  const { zoom, zoomIn, zoomOut } = useOfficePreviewZoom(path, shellRef);
  const sheets = store?.status === 'ready' ? store.content.sheets : null;
  const { gridRef, layout, error } = useSheetGrid({ hostRef, sheets, patches: store?.patches, zoom, viewOwner: store ?? NO_VIEW });
  const grid = layout ? gridRef.current : null;
  const sheet = grid && sheets?.[grid.index];
  const selection = sheet ? grid.selection : null;
  const cell = selection ? sheet.rows[selection.sri]?.cells?.[selection.sci] : null;

  // 在操作条、按钮和右键菜单里点了什么。
  const send = useCallback((action, rect = null) => {
    const current = gridRef.current;
    const selected = current && store.content.sheets[current.index];
    if (!selected) return;
    const box = hostRef.current.getBoundingClientRect();
    const area = current.rectOf(current.selection) ?? { left: 0, top: 0, width: 0, height: 0 };
    const context = sheetContext({ path: sourcePath || path, revision: store.revision, sheet: selected, range: current.selection });
    sendDocumentSelection(action, context, rect ?? new DOMRect(box.left + area.left, box.top + area.top, area.width, area.height));
  }, [gridRef, path, sourcePath, store]);

  // 对选中区域左上角那一格写批注。一格只有一串:已经有批注的接着回复,有旧式备注的改备注。
  const startComment = useCallback(() => {
    const current = gridRef.current;
    const selected = current && store.content.sheets[current.index];
    if (!selected) return;
    const known = store.comments.find((comment) => comment.place === cellPlace(selected, current.selection));
    if (!known) store.startDraft(NEW_COMMENT, sheetCommentDraft(selected, current.selection));
    else store.startDraft(known.id, known.note ? noteDraft(known) : replyDraft(known));
  }, [gridRef, store]);
  const editing = useDocumentEditing({ store, shellRef, startComment });
  const { editable, run } = editing;
  const cells = useSheetEditing({ store, gridRef, editable, run });
  const { start, finish, focusField } = cells;
  const canType = editable && !!sheet && !sheet.locked;
  useEffect(() => { gridRef.current?.keepFocus(canType); }, [canType, gridRef]);

  const onDoubleClick = (event) => {
    if (!canType || !event.target.closest?.('.x-spreadsheet-overlayer')) return;
    const { ri, ci } = gridRef.current.cellAtPoint(event.clientX, event.clientY);
    if (ri >= 0 && ci >= 0) start('edit');
  };

  // 拖选了几格才弹操作条。只点一格不弹:它会盖住下面的格子,连着看几格很碍事。
  useEffect(() => {
    const host = hostRef.current;
    let dragging = false;
    const onDown = (event) => {
      if (store?.input) finish(); // 点别的格子就是改完了这一格
      dragging = event.button === 0 && !!event.target.closest?.('.x-spreadsheet-overlayer');
    };
    const onUp = (event) => {
      if (!dragging) return;
      dragging = false;
      if (gridRef.current && !gridRef.current.single) send('actions', selectionPointerViewportRect(event));
    };
    host.addEventListener('mousedown', onDown, true);
    window.addEventListener('mouseup', onUp);
    return () => {
      host.removeEventListener('mousedown', onDown, true);
      window.removeEventListener('mouseup', onUp);
    };
  }, [finish, gridRef, send, store]);

  useEffect(() => {
    const onDelegate = ({ detail }) => {
      if (detail.handled || detail.name !== CONTEXT_MENU_DELEGATE || !gridRef.current || !shellRef.current?.contains(detail.element)) return;
      if (!detail.target?.closest?.('.x-spreadsheet-overlayer')) return;
      gridRef.current.selectAt(detail.x, detail.y);
      detail.handled = true;
      openDesktopContextMenu({
        x: detail.x, y: detail.y, target: detail.target, placement: 'pointer', showIcons: false,
        leadingItems: documentSelectionMenu((action) => send(action), { sessionId, onComment: editable ? startComment : null }),
      });
    };
    window.addEventListener(CONTEXT_MENU_DELEGATE_EVENT, onDelegate);
    return () => window.removeEventListener(CONTEXT_MENU_DELEGATE_EVENT, onDelegate);
  }, [editable, gridRef, send, sessionId, startComment]);

  const locate = useCallback(({ place }) => {
    const target = parseSheetPlace(place);
    const current = gridRef.current;
    if (!target || !current || store.content.sheets[current.index]?.name !== target.sheet) return [];
    const area = current.rectOf(target.range);
    return area ? [area] : [];
  }, [gridRef, store]);

  const locateComment = useCallback(({ place }) => {
    const target = parseSheetPlace(place);
    const current = gridRef.current;
    if (!target || !current || store.content.sheets[current.index]?.name !== target.sheet) return [];
    const area = current.cellRect(target.range.sri, target.range.sci);
    return area ? [area] : [];
  }, [gridRef, store]);
  const selectComment = useCallback(({ place }) => {
    const target = parseSheetPlace(place);
    const index = target ? store.content.sheets.findIndex((item) => item.name === target.sheet) : -1;
    if (index >= 0) gridRef.current?.goTo(index, target.range.sri, target.range.sci);
  }, [gridRef, store]);
  const placeOf = ({ place }) => (sheets?.length > 1 ? place : place.slice(place.lastIndexOf('!') + 1));

  return (
    <div ref={shellRef} className="ace-office-preview-shell ace-document-preview" data-document-preview="spreadsheet" tabIndex={-1}
      data-document-editable={editable ? 'true' : undefined} onKeyDown={editing.onKeyDown}
      onFocus={(event) => { if (canType && event.target === shellRef.current) focusField(); }}
      data-desktop-context-menu-delegate={CONTEXT_MENU_DELEGATE}>
      <div className="ace-document-body">
        <div className="ace-document-main ace-sheet-preview">
          {canType && <SheetFormatBar look={store.content.looks[cell?.look]} editing={cells} />}
          {sheet && (
            <div className="ace-sheet-bar">
              <span className="ace-sheet-address" data-sheet-address>{rangeName(selection)}</span>
              {canType
                ? <SheetFormula store={store} sheet={sheet} cell={cell} editing={cells} />
                : <span className="ace-sheet-content" data-sheet-content>{cell?.formula ? `=${cell.formula}` : cell?.text}</span>}
              <button type="button" className="ace-sheet-action" title={requestLabel()} aria-label={requestLabel()} onClick={() => send('annotation')}>
                <VsIcon name="edit" size={14} />
              </button>
              {editable && (
                <button type="button" className="ace-sheet-action" title="批注" aria-label="批注" onClick={startComment}>
                  <VsIcon name="Comment" size={14} />
                </button>
              )}
            </div>
          )}
          <div ref={areaRef} className="ace-sheet-area" data-ace-own-selection onDoubleClick={onDoubleClick}>
            <div ref={hostRef} className="ace-side-spreadsheet-preview" />
            {sheet && (
              <>
                <DocumentCommentMarks comments={store.comments} frameRef={areaRef} locate={locateComment} layout={layout} corner />
                <DocumentRequestMarks contexts={contexts} sourcePath={sourcePath} store={store} frameRef={areaRef} locate={locate} layout={layout} />
                {canType && <SheetField store={store} grid={grid} sheet={sheet} editing={cells} zoom={zoom} />}
              </>
            )}
            {!error && <DocumentStatus store={store} path={path} />}
          </div>
        </div>
        {sheet && (
          <DocumentComments store={store} editable={editable} activeId={cellPlace(sheet, selection)} placeOf={placeOf} onSelect={selectComment} run={editing.run} />
        )}
      </div>
      {error && <div role="alert" className="ace-empty-state ace-document-cover text-danger">{error}</div>}
      {renderMenu(sheets && !error ? [...editing.menu, ...officeZoomActions(zoom, zoomIn, zoomOut)] : [])}
    </div>
  );
}
