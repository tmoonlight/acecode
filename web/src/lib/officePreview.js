import * as XLSX from 'xlsx';

function cellText(cell) {
  if (!cell) return '';
  if (cell.w != null) return String(cell.w);
  if (cell.t === 'z' || cell.v == null) return '';
  if (cell.v instanceof Date) return cell.v.toISOString();
  return String(cell.v);
}

// 公式没有存着结果:改过它用到的单元格,还没有在 Excel 里重算(formula_links.cpp 去掉了旧结果)。
const isPending = (cell) => !!cell?.f && (cell.t === 'z' || (cell.v == null && cell.w == null));
const PENDING_STYLES = [{ color: '#8c8c8c' }];

function columnWidthForText(text) {
  const width = Math.min(42, Math.max(10, String(text || '').length + 2));
  return Math.round(width * 7);
}

// Read CSV directly into the grid. Workbook format detection can mistake text
// for XML or SYLK, and walking a rectangular range is costly for ragged rows.
export function parseCsvText(source) {
  const rows = { len: 1 };
  const cols = { len: 1 };
  let row = 0;
  let col = 0;
  let start = source.startsWith('\uFEFF') ? 1 : 0;
  let quoted = false;
  for (let i = start; i <= source.length; i += 1) {
    const ch = source[i];
    if (quoted) {
      if (ch === undefined) throw new Error('CSV 引号未闭合，请切换到文本检查原文');
      if (ch === '"') {
        if (source[i + 1] === '"') i += 1;
        else {
          const next = source[i + 1];
          if (next !== undefined && next !== ',' && next !== '\r' && next !== '\n') {
            throw new Error('CSV 引号后有多余字符，请切换到文本检查原文');
          }
          quoted = false;
        }
      }
      continue;
    }
    if (ch === '"' && i === start) {
      quoted = true;
      continue;
    }
    if (ch !== ',' && ch !== '\r' && ch !== '\n' && ch !== undefined) continue;
    if (ch === undefined && i === start && col === 0) break;
    let text = source.slice(start, i);
    if (text.startsWith('"')) {
      text = text.slice(1, -1).replaceAll('""', '"');
    }
    if (text) {
      rows[row] ??= { cells: {} };
      rows[row].cells[col] = { text };
      const width = columnWidthForText(text);
      if (width > (cols[col]?.width || 0)) cols[col] = { width };
    }
    rows.len = row + 1;
    cols.len = Math.max(cols.len, col + 1);
    if (ch === ',') {
      col += 1;
    } else {
      if (ch === '\r' && source[i + 1] === '\n') i += 1;
      row += 1;
      col = 0;
    }
    start = i + 1;
  }
  return [{ name: 'CSV', rows, cols, merges: [] }];
}

export function worksheetToXSpreadsheetData(name, worksheet = {}) {
  const ref = worksheet['!ref'];
  const range = ref
    ? XLSX.utils.decode_range(ref)
    : { s: { r: 0, c: 0 }, e: { r: 0, c: 0 } };
  const rows = { len: Math.max(1, range.e.r + 1) };
  const cols = { len: Math.max(1, range.e.c + 1) };
  const maxColWidths = new Map();

  for (let rowIndex = range.s.r; rowIndex <= range.e.r; rowIndex += 1) {
    const row = { cells: {} };
    for (let colIndex = range.s.c; colIndex <= range.e.c; colIndex += 1) {
      const address = XLSX.utils.encode_cell({ r: rowIndex, c: colIndex });
      const cell = worksheet[address];
      const pending = isPending(cell);
      const text = pending ? '待重算' : cellText(cell);
      if (!text && !cell?.f) continue;
      row.cells[colIndex] = { text, ...(cell.f && { formula: cell.f }), ...(pending && { pending, style: 0 }) };
      maxColWidths.set(
        colIndex,
        Math.max(maxColWidths.get(colIndex) || 0, columnWidthForText(text)),
      );
    }
    if (Object.keys(row.cells).length > 0) {
      rows[rowIndex] = row;
    }
  }

  const declaredCols = Array.isArray(worksheet['!cols']) ? worksheet['!cols'] : [];
  for (let colIndex = 0; colIndex < cols.len; colIndex += 1) {
    const declared = declaredCols[colIndex];
    const declaredWidth = Number(declared?.wpx)
      || (Number(declared?.wch) ? Math.round(Number(declared.wch) * 7) : 0);
    const width = Math.max(declaredWidth, maxColWidths.get(colIndex) || 0);
    if (width > 0) cols[colIndex] = { width };
  }

  const merges = Array.isArray(worksheet['!merges'])
    ? worksheet['!merges'].map((merge) => XLSX.utils.encode_range(merge))
    : [];

  return {
    name: String(name || 'Sheet1'),
    rows,
    cols,
    merges,
    styles: PENDING_STYLES,
  };
}

export function workbookToXSpreadsheetData(workbook) {
  const names = Array.isArray(workbook?.SheetNames) ? workbook.SheetNames : [];
  if (names.length === 0) {
    return [worksheetToXSpreadsheetData('Sheet1', {})];
  }
  return names.map((name) => worksheetToXSpreadsheetData(name, workbook.Sheets?.[name] || {}));
}

export function parseWorkbookArrayBuffer(buffer) {
  const workbook = XLSX.read(buffer, {
    type: 'array',
    cellDates: true,
    cellFormula: true,
    cellHTML: false,
    sheetStubs: true, // 不要的话,没有结果的公式会整格丢掉
  });
  return workbookToXSpreadsheetData(workbook);
}
