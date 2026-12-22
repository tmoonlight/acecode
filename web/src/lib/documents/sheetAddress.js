// 单元格地址。行列从 0 数,与表格控件一致。
export function columnName(column) {
  let name = '';
  for (let rest = column + 1; rest > 0; rest = Math.floor((rest - 1) / 26)) {
    name = String.fromCharCode(65 + ((rest - 1) % 26)) + name;
  }
  return name;
}

export const cellName = (row, column) => `${columnName(column)}${row + 1}`;

// wholeColumns、wholeRows:点表头选中的整列、整行(sheetGrid.js 的 area)。
export function rangeName({ sri, sci, eri, eci, wholeColumns = false, wholeRows = false }) {
  if (wholeColumns) return wholeRows ? 'A:XFD' : `${columnName(sci)}:${columnName(eci)}`;
  if (wholeRows) return `${sri + 1}:${eri + 1}`;
  return sri === eri && sci === eci ? cellName(sri, sci) : `${cellName(sri, sci)}:${cellName(eri, eci)}`;
}

const columnIndex = (name) => [...name].reduce((total, letter) => total * 26 + letter.charCodeAt(0) - 64, 0) - 1;

// 「工作表!B2:D6」。工作表名里可以有感叹号,所以从后面找。
export function parseSheetPlace(place) {
  const match = /^(.*)!([A-Z]+)(\d+)(?::([A-Z]+)(\d+))?$/s.exec(String(place || ''));
  if (!match) return null;
  const [, sheet, c1, r1, c2 = c1, r2 = r1] = match;
  return { sheet, range: { sri: Number(r1) - 1, sci: columnIndex(c1), eri: Number(r2) - 1, eci: columnIndex(c2) } };
}
