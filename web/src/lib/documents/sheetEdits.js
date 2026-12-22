// 对单元格的修改:变成后台的指令,以及怎样先显示、怎样判断同一处有没有被别处改过(documentStore.js 的 apply)。
import { cellName, rangeName } from './sheetAddress.js';
import { cellAt, cellInput, showSize, showTyped, storedSize } from './sheetView.js';

const isBlank = (text) => text === '' || text == null;

// 从 (row, column) 起写一块。values 是一行一行的文字,空的清空那一格。
export function writeCells(content, { sheet, row, column, values }) {
  const cells = values.flatMap((line, down) => line.map((text, across) => ({ row: row + down, column: column + across, text })));
  const input = (from, cell) => cellInput(from, cellAt(from, sheet, cell.row, cell.column));
  const before = cells.map((cell) => input(content, cell));
  const width = Math.max(...values.map((line) => line.length));
  return {
    edits: [{
      action: 'set_cells', sheet, cell: cellName(row, column), typed: true,
      values: values.map((line) => line.map((text) => (isBlank(text) ? null : text))),
    }],
    show: (shown) => cells.forEach((cell) => showTyped(shown, sheet, cell.row, cell.column, cell.text)),
    unchanged: (now) => now.sheets.some(({ name }) => name === sheet) && cells.every((cell, at) => input(now, cell) === before[at]),
    place: rangeName({ sri: row, sci: column, eri: row + values.length - 1, eci: column + width - 1 }),
    theirs: (now) => (cells.length === 1 ? input(now, cells[0]) : ''),
  };
}

export const commitCell = (content, { sheet, row, column, text }) => writeCells(content, { sheet, row, column, values: [[text]] });

// 打开着、还没改过的输入框:文件更新后换成新的内容。
export function relocateCell(content, input) {
  if (!content.sheets.some(({ name }) => name === input.sheet)) return null;
  const text = cellInput(content, cellAt(content, input.sheet, input.row, input.column));
  return { ...input, text, original: text };
}

// 选区里有内容的格子都清空。没有可清的返回 null。
export function clearCells(content, sheet, area) {
  const target = content.sheets.find(({ name }) => name === sheet);
  const filled = [];
  for (const [row, line] of Object.entries(target.rows)) {
    if (row === 'len' || row < area.sri || row > area.eri) continue;
    for (const [column, cell] of Object.entries(line.cells)) {
      if (cell.kind && column >= area.sci && column <= area.eci) filled.push([Number(row), Number(column), cellInput(content, cell)]);
    }
  }
  if (filled.length === 0) return null;
  return {
    edits: [{ action: 'clear', sheet, range: rangeName(area) }],
    show: (shown) => filled.forEach(([row, column]) => showTyped(shown, sheet, row, column, '')),
    unchanged: (now) => filled.every(([row, column, before]) => cellInput(now, cellAt(now, sheet, row, column)) === before),
    place: rangeName(area),
  };
}

// 改格式不会盖掉别处改的内容,文件变过也照样重做。
export const formatCells = (sheet, area, change) => ({ edits: [{ action: 'format', sheet, range: rangeName(area), ...change }] });

// 拖第 at 列(行)的边线。选中了好几整列时拖其中一列,一起改。
export function draggedLines(area, { column, at }) {
  const [whole, first, last] = column ? [area.wholeColumns, area.sci, area.eci] : [area.wholeRows, area.sri, area.eri];
  return whole && at >= first && at <= last ? { column, first, last } : { column, first: at, last: at };
}

export function resizeLines(content, sheet, lines) {
  const { column, first, last, size } = lines;
  const area = column ? { sri: 0, eri: 0, sci: first, eci: last, wholeColumns: true } : { sri: first, eri: last, sci: 0, eci: 0, wholeRows: true };
  return {
    edits: [{ action: 'resize', sheet, range: rangeName(area), [column ? 'width' : 'height']: storedSize(content, column, size) }],
    show: (shown) => showSize(shown.sheets.find(({ name }) => name === sheet), lines),
  };
}

// 粘贴。只复制了一格、选中了好几格时,每格都填上它。
export function pasteCells(content, sheet, area, values) {
  const single = values.length === 1 && values[0].length === 1;
  const filled = single && !area.wholeColumns && !area.wholeRows
    ? Array.from({ length: area.eri - area.sri + 1 }, () => Array(area.eci - area.sci + 1).fill(values[0][0]))
    : values;
  return writeCells(content, { sheet, row: area.sri, column: area.sci, values: filled });
}
