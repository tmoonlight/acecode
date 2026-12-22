// 改单元格(docs/documents.md):贴在选中格子上的输入框、公式栏、粘贴、清空和格式。
//
// 选中格子时焦点一直在那个看不见的输入框里,打字就是改这一格,中文输入法也照常组字。
import { useCallback, useEffect, useLayoutEffect, useRef } from 'react';
import { editProblemMessage } from '../../lib/documents/editProblems.js';
import { cellInput, parseClipboardTable } from '../../lib/documents/sheetView.js';
import { clearCells, formatCells, pasteCells } from '../../lib/documents/sheetEdits.js';
import { SlidePopover } from '../slides/SlideControls.jsx';
import { DocumentFormatBar } from './DocumentFormatBar.jsx';
import { historyKey } from './useDocumentEditing.js';

const ARROWS = { ArrowUp: [-1, 0], ArrowDown: [1, 0], ArrowLeft: [0, -1], ArrowRight: [0, 1] };
const FORMAT_KEYS = { b: 'bold', i: 'italic', u: 'underline' };
const numberFormats = () => [
  { code: 'General', label: '常规', sample: '1234.5' },
  { code: '0.00', label: '数字', sample: '1234.50' },
  { code: '#,##0.00', label: '千分位', sample: '1,234.50' },
  { code: '¥#,##0.00', label: '货币', sample: '¥1,234.50' },
  { code: '0.00%', label: '百分比', sample: '12.50%' },
  { code: 'yyyy/m/d', label: '日期', sample: '2026/3/1' },
  { code: 'h:mm:ss', label: '时间', sample: '13:30:00' },
  { code: '@', label: '文本', sample: '00123' },
];

export function useSheetEditing({ store, gridRef, editable, run }) {
  const fieldRef = useRef(null);
  const focusField = useCallback(() => fieldRef.current?.focus({ preventScroll: true }), []);
  const current = useCallback(() => {
    const grid = gridRef.current;
    const sheet = grid && store?.content.sheets[grid.index];
    return sheet && !sheet.locked ? { grid, sheet } : null;
  }, [gridRef, store]);

  // text 不给时接着改原来的内容。mode 是 type 时方向键换格子,是 edit 时方向键移动光标。
  const start = useCallback((mode, text) => {
    const place = editable && current();
    if (!place) return;
    const { row, column } = place.grid.cell;
    const original = cellInput(store.content, place.sheet.rows[row]?.cells[column]);
    store.openInput({ sheet: place.sheet.name, row, column, mode, original, text: text ?? original });
  }, [current, editable, store]);

  // 保存打开着的输入,然后往下或往右走一格。
  const finish = useCallback((down = 0, across = 0) => {
    void run(() => store.save());
    if (down || across) gridRef.current?.step(down, across);
  }, [gridRef, run, store]);

  // 对选中的格子做一次修改。make 返回 null 时什么都不做。
  const change = useCallback((make) => {
    const place = editable && current();
    if (!place) return;
    if (store.input) finish();
    const op = make(place.sheet, place.grid.area);
    if (op) void run(() => store.apply(op));
  }, [current, editable, finish, run, store]);
  const format = useCallback((edit) => change((sheet, area) => formatCells(sheet.name, area, edit)), [change]);

  // 输入框和公式栏共用。返回 true 表示已经处理。
  const onEditingKey = (event) => {
    const { key, shiftKey } = event;
    const history = historyKey(event.nativeEvent);
    if (history) {
      if (history === 'undo') void run(() => store.undoInput());
    } else if (key === 'Enter' && event.altKey) {
      const { selectionStart: from, selectionEnd: to, value } = event.target;
      store.type(`${value.slice(0, from)}\n${value.slice(to)}`, { caret: from + 1 });
    } else if (key === 'Enter') finish(shiftKey ? -1 : 1, 0);
    else if (key === 'Tab') finish(0, shiftKey ? -1 : 1);
    else if (key === 'Escape') store.dropInput();
    else return false;
    return true;
  };

  return { fieldRef, focusField, start, finish, change, format, onEditingKey };
}

// 离开输入框就保存。整个窗口失去焦点(切到别的程序)不算。
const leftField = (event) => document.activeElement !== event.target && !event.relatedTarget?.closest?.('[data-sheet-field]');

export function SheetField({ store, grid, sheet, editing, zoom }) {
  const { fieldRef } = editing;
  const input = store.input?.sheet === sheet.name ? store.input : null;
  const { row, column } = input ?? grid.cell;
  const area = grid.cellRect(row, column);
  const look = store.content.looks?.[sheet.rows[row]?.cells[column]?.look];

  // 存不了而重新打开的输入框可能已经不在眼前。
  const problem = store.input?.problem;
  useEffect(() => {
    if (!problem || !store.input) return;
    const index = store.content.sheets.findIndex(({ name }) => name === store.input.sheet);
    if (index >= 0) grid.goTo(index, store.input.row, store.input.column);
    fieldRef.current?.focus({ preventScroll: true });
  }, [fieldRef, grid, problem, store]);
  const caret = input?.caret;
  useLayoutEffect(() => {
    if (caret != null && document.activeElement?.closest?.('[data-sheet-field]')) document.activeElement.setSelectionRange(caret, caret);
  }, [caret, input?.text]);

  const onKeyDown = (event) => {
    const { key } = event;
    if (event.nativeEvent.isComposing || event.keyCode === 229) { event.stopPropagation(); return; }
    const command = event.ctrlKey || event.metaKey;
    let handled = false;
    if (input) {
      event.stopPropagation();
      handled = editing.onEditingKey(event);
      if (!handled && ARROWS[key] && input.mode === 'type' && !command && !input.text.startsWith('=')) {
        editing.finish(...ARROWS[key]);
        handled = true;
      } else if (key === 'F2') store.type(input.text, { mode: 'edit' });
    } else if (command) {
      const name = !event.altKey && !event.shiftKey && FORMAT_KEYS[key.toLowerCase()];
      if (name) editing.format({ [name]: !look?.[name] });
      else if (key.toLowerCase() === 'x') event.stopPropagation(); // 控件的剪切只在它自己里面有效
      handled = !!name;
    } else if (key === 'F2') {
      editing.start('edit');
      handled = true;
    } else if (key === 'Backspace') {
      editing.start('type', '');
      handled = true;
    } else if (key === 'Delete') {
      editing.change((target, range) => clearCells(store.content, target.name, range));
      handled = true;
    }
    if (!handled) return;
    event.preventDefault();
    event.stopPropagation();
  };
  const onPaste = (event) => {
    event.stopPropagation();
    if (input) return;
    event.preventDefault();
    const text = event.clipboardData.getData('text/plain');
    if (text) editing.change((target, range) => pasteCells(store.content, target.name, range, parseClipboardTable(text)));
  };

  const place = area ?? { left: 0, top: 0, width: 1, height: 1 };
  return (
    <>
      <textarea ref={fieldRef} className="ace-sheet-field" data-sheet-field aria-label="单元格内容" spellCheck={false} rows={1} wrap="off"
        data-open={input && area ? 'true' : undefined} data-document-idle={input ? undefined : 'true'} value={input?.text ?? ''}
        style={{
          left: place.left, top: place.top, minWidth: place.width, height: Math.max(place.height, input ? input.text.split('\n').length * 18 * zoom : 0),
          maxWidth: `calc(100% - ${place.left}px)`, fontSize: 13 * zoom,
        }}
        onChange={(event) => { if (input) store.type(event.target.value); else editing.start('type', event.target.value); }}
        onKeyDown={onKeyDown} onPaste={onPaste} onBlur={(event) => { if (input && leftField(event)) editing.finish(); }} />
      {input?.problem && area && (
        <div role="alert" className="ace-sheet-problem" style={{ left: place.left, top: place.top + place.height + 4 }}>{editProblemMessage(input.problem)}</div>
      )}
    </>
  );
}

export function SheetFormula({ store, sheet, cell, editing }) {
  const input = store.input?.sheet === sheet.name ? store.input : null;
  return (
    <textarea className="ace-sheet-content" data-sheet-content data-sheet-field data-document-idle={input ? undefined : 'true'} aria-label="公式栏"
      rows={1} spellCheck={false} value={input?.text ?? cellInput(store.content, cell)} readOnly={sheet.locked}
      onChange={(event) => { if (input) store.type(event.target.value); else editing.start('edit', event.target.value); }}
      onKeyDown={(event) => {
        if (event.nativeEvent.isComposing || event.keyCode === 229 || !(input || ['Enter', 'Tab', 'Escape'].includes(event.key))) return;
        event.stopPropagation();
        if (!editing.onEditingKey(event)) return;
        event.preventDefault();
        if (!event.altKey) editing.focusField();
      }}
      onPaste={(event) => event.stopPropagation()}
      onBlur={(event) => { if (input && leftField(event)) editing.finish(); }} />
  );
}

export function SheetFormatBar({ look, editing }) {
  return (
    <DocumentFormatBar look={{ size: 11, ...look }} withFill onChange={editing.format}>
      <SlidePopover label="数字格式" width={190} trigger={<span className="ace-document-format-number">{'123'}</span>}>
        {(close) => numberFormats().map(({ code, label, sample }) => (
          <button key={code} type="button" className="ace-document-format-choice" aria-pressed={(look?.format || 'General') === code}
            onClick={() => { editing.format({ number_format: code }); close(); }}>
            <span>{label}</span>
            <span>{sample}</span>
          </button>
        ))}
      </SlidePopover>
    </DocumentFormatBar>
  );
}
