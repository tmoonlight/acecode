// 表格预览的内容:后台给的值、公式和格式(sheet_view.hpp)变成表格控件要的样子。
//
// 每格除了控件用的 text、style,还留着 kind、value、formula、look,编辑时要用。
// 修改之后只换动过的格子,不重建整份。
import { SSF } from 'xlsx/xlsx.mjs'; // 写全路径,Node 里跑测试时也取得到
import { cellName, parseSheetPlace } from './sheetAddress.js';

const PT = 4 / 3;
const DEFAULT_ROW = 24;
const LINES = {
  hair: 'dotted', mediumDashed: 'dashed', dashDot: 'dashed', mediumDashDot: 'dashed', dashDotDot: 'dotted', mediumDashDotDot: 'dotted', slantDashDot: 'dashed',
};
const NO_LOOK = Object.freeze({});
const pendingText = () => '待重算';

// 中文字按两格算。
const textWidth = (text) => [...text].reduce((total, char) => total + (char > '\u2e7f' ? 2 : 1), 0);

// 格式库不认没加引号的 ¥、年、月这些字,也不认中文的星期和随系统地区走的长日期。引号里的、转义的、方括号里的照原样。
const LONG_DATE = /\[\$-(?:x-sysdate|F800)\].*/i;
const readableCodes = new Map();
function readableCode(code) {
  if (!readableCodes.has(code)) {
    const known = code.replace(LONG_DATE, 'yyyy年m月d日');
    readableCodes.set(code, known.replace(/"[^"]*"|[\\_*].|\[[^\]]*\]|[\u4e0a\u4e0b]\u5348\/?|[^\x00-\x7f]|a{3,4}(?!\/)/gi, (part) => {
      if (/^a+$/i.test(part)) return 'ddd';
      return /^[^\x00-\x7f]$/.test(part) ? `"${part}"` : part;
    }));
  }
  return readableCodes.get(code);
}

// Excel 按十五位有效数字四舍五入,逢五离开零的方向进;格式库照二进制的值算,会差一。挪一点点就一致了。
const rounded = (value, code) => (!code || Number.isInteger(value) || code.includes('/') || SSF.is_date(readableCode(code)) ? value : value * (1 + 1e-15));

// aaaa 是「星期二」,aaa 是「周二」:文件里写的就是中文,不随界面语言变。2026-12-21 是星期一。
const chineseDay = (name, long) => new Intl.DateTimeFormat('zh-CN', { weekday: long ? 'long' : 'short', timeZone: 'UTC' })
  .format(Date.UTC(2026, 11, 21 + ['Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat', 'Sun'].indexOf(name)));

function shownText(kind, value, code, date1904) {
  if (kind === '?') return pendingText();
  if (kind === 'b') return value ? 'TRUE' : 'FALSE';
  if (kind === 'n' || (kind === 's' && code?.includes('@'))) {
    try {
      const text = SSF.format(code ? readableCode(code) : 'General', kind === 'n' ? rounded(value, code) : value, { date1904 })
        .replace(/^-(?=[0.,]+%?$)/, ''); // 舍入成零的负数不带负号
      const [day] = /a{3,4}/i.exec(code || '') || [];
      return day ? text.replace(/Mon|Tue|Wed|Thu|Fri|Sat|Sun/, (name) => chineseDay(name, day.length === 4)) : text;
    } catch { // 认不出的格式代码
      return String(value);
    }
  }
  return value == null ? '' : String(value);
}

const DEFAULT_ALIGN = { n: 'right', b: 'center', e: 'center', '?': 'right' };

function controlStyle(look, kind, sides) {
  const border = { ...look.border, ...sides };
  return {
    ...(look.fill && { bgcolor: look.fill }),
    color: kind === '?' ? '#8c8c8c' : look.color || '#000000',
    align: look.align || DEFAULT_ALIGN[kind] || 'left',
    valign: look.vertical === 'center' ? 'middle' : look.vertical || 'bottom',
    textwrap: !!look.wrap,
    underline: !!look.underline,
    strike: !!look.strike,
    // 控件把几个常见的磅数换成像素,其它的照给的画;加一点点就都照给的画。
    font: { name: `"${look.font || 'Arial'}", Arial`, size: (look.size || 11) * PT + 0.01, bold: !!look.bold, italic: !!look.italic },
    ...(Object.keys(border).length > 0 && {
      border: Object.fromEntries(Object.entries(border).map(([side, [line, color]]) => [side, [LINES[line] || line, color]])),
    }),
  };
}

// 控件按序号取样式。同一种样子只写一次,已经给出去的序号不变。
class Palette {
  constructor() {
    this.list = [];
    this.byText = new Map();
    this.byLook = new Map();
  }

  // 格式表换过之后,同一个编号可能指别的样子。
  forget() { this.byLook.clear(); }

  index(looks, look, kind, sides = null) {
    const key = `${look}|${DEFAULT_ALIGN[kind] || ''}|${kind === '?'}`;
    if (!sides && this.byLook.has(key)) return this.byLook.get(key);
    const style = controlStyle(looks[look] || NO_LOOK, kind, sides);
    const text = JSON.stringify(style);
    let index = this.byText.get(text);
    if (index === undefined) {
      index = this.list.push(style) - 1;
      this.byText.set(text, index);
    }
    if (!sides) this.byLook.set(key, index);
    return index;
  }
}

function putCell(content, sheet, [row, column, look, kind, value, formula]) {
  const line = sheet.rows[row - 1] ??= { cells: {} };
  if (!kind && !look) {
    delete line.cells[column - 1];
    return;
  }
  line.cells[column - 1] = {
    text: shownText(kind, value, content.looks[look]?.format, content.date1904),
    style: content.palette.index(content.looks, look, kind),
    kind, value, look, ...(formula != null && { formula }), ...(kind === '?' && { pending: true }),
  };
}

// 刚打的字还没存好,先照打的样子显示。
export function showTyped(content, name, row, column, text) {
  const sheet = content.sheets.find((item) => item.name === name);
  const line = sheet.rows[row] ??= { cells: {} };
  const formula = text.startsWith('=');
  const old = line.cells[column];
  line.cells[column] = {
    look: 0, style: content.palette.index(content.looks, 0, 's'), ...old,
    text: formula ? pendingText() : text.replace(/^'/, ''), kind: text ? 's' : '', value: text, formula: undefined, pending: formula,
  };
}

// 合并的格子只画左上角那一格:告诉控件它占多大,再把写在另外几格上的右边线、下边线补给它。
function applyMerges(content, sheet) {
  for (const merge of sheet.merges) {
    const { range: { sri, sci, eri, eci } } = parseSheetPlace(`!${merge}`);
    const cell = (row, column) => sheet.rows[row]?.cells[column];
    const border = (row, column) => content.looks[cell(row, column)?.look]?.border || {};
    const right = border(sri, eci).right;
    const bottom = border(eri, sci).bottom;
    if (!cell(sri, sci)) (sheet.rows[sri] ??= { cells: {} }).cells[sci] = { text: '', style: content.palette.index(content.looks, 0, ''), kind: '', look: 0 };
    const first = cell(sri, sci);
    first.merge = [eri - sri, eci - sci];
    if (right || bottom) {
      first.style = content.palette.index(content.looks, first.look, first.kind, { ...(right && { right }), ...(bottom && { bottom }) });
    }
  }
}

// 下面和右边多留一些空格子,可以接着往后填。
function grow(sheet) {
  let rows = 0;
  let columns = 0;
  for (const [row, { cells }] of Object.entries(sheet.rows)) {
    if (row === 'len') continue;
    for (const column of Object.keys(cells)) {
      rows = Math.max(rows, Number(row) + 1);
      columns = Math.max(columns, Number(column) + 1);
    }
  }
  sheet.rows.len = Math.max(sheet.rows.len || 0, 100, rows + 30);
  sheet.cols.len = Math.max(sheet.cols.len || 0, 26, columns + 5);
}

// 列宽以默认字体的一个数字为单位,中文字体的数字宽一点。
const columnUnit = (content) => (/[\u2e80-\uffff]|SimSun|DengXian/i.test(content.looks[0]?.font || '') ? 8 : 7);

// 后台存的列宽(字符数)和行高(磅)。显示时再换回来是同一个像素数。
export const storedSize = (content, column, size) => (column ? Math.trunc((size / columnUnit(content)) * 256) / 256 : size / PT);

// 拖边线定下来的宽高,单位是界面上的像素。
export function showSize(sheet, { column, first, last, size }) {
  for (let at = first; at <= last; at += 1) {
    if (column) {
      sheet.cols[at] = { width: size };
      (sheet.kept ??= {})[at] = size;
    } else {
      const line = sheet.rows[at] ??= { cells: {} };
      line.height = size;
      delete line.hide;
    }
  }
}

// columns、rows 是这张表里写了宽度、高度的全部,没写到的是默认的。
function columnWidths(content, sheet, columns) {
  const unit = columnUnit(content);
  sheet.cols = { len: sheet.cols.len };
  for (const [first, last, width, hidden] of columns) {
    for (let column = first; column <= Math.min(last, sheet.cols.len); column += 1) {
      sheet.cols[column - 1] = hidden || width === 0 ? { hide: true } : { ...(width != null && { width: Math.round(width * unit) }) };
    }
  }
  // Excel 里放不下的字会盖到右边的空格子上,控件不会,所以这样的列放宽到能看见。在这里拖过的(kept)照拖的。
  const merged = new Set(sheet.merges.map((merge) => merge.slice(0, merge.indexOf(':'))));
  for (const [row, { cells }] of Object.entries(sheet.rows)) {
    if (row === 'len') continue;
    for (const key of Object.keys(cells)) {
      const column = Number(key);
      const { text, kind, look } = cells[column];
      const next = cells[column + 1];
      if (!text || sheet.cols[column]?.hide || (sheet.kept?.[column] && sheet.kept[column] === sheet.cols[column]?.width) || (kind === 's' && next?.kind) || content.looks[look]?.wrap || merged.has(cellName(Number(row), column))) continue;
      const lines = text.includes('\n') ? text.split('\n') : [text];
      const wanted = Math.round(Math.min(300, (Math.max(...lines.map(textWidth)) + 1) * 0.64 * (content.looks[look]?.size || 11) + 10));
      if (wanted > (sheet.cols[column]?.width ?? 72)) sheet.cols[column] = { width: wanted };
    }
  }
}

function rowHeights(sheet, rows) {
  for (const line of Object.values(sheet.rows)) {
    delete line.height;
    delete line.hide;
  }
  for (const [row, height, hidden] of rows) {
    if (row > 1 << 20 || (!hidden && height == null)) continue;
    const line = sheet.rows[row - 1] ??= { cells: {} };
    if (hidden || height === 0) line.hide = true;
    else line.height = Math.max(4, Math.round(height * PT));
  }
  // 没写行高、里面有换行的行按行数撑开,Excel 打开时也会这样。
  for (const [row, line] of Object.entries(sheet.rows)) {
    if (row === 'len' || line.height || line.hide) continue;
    const lines = Math.max(1, ...Object.values(line.cells).map(({ text }) => text.split('\n').length));
    if (lines > 1) sheet.rows[row].height = Math.max(DEFAULT_ROW, lines * 19 + 6);
  }
}

function buildSheet(content, source, kept) {
  const sheet = { name: source.name, rows: {}, cols: {}, merges: source.merges || [], styles: content.palette.list, locked: !source.cells, kept };
  for (const cell of source.cells || []) putCell(content, sheet, cell);
  rowHeights(sheet, source.rows || []);
  grow(sheet);
  applyMerges(content, sheet);
  columnWidths(content, sheet, source.columns || []);
  return sheet;
}

// shown 是换掉的那一份。
export function buildWorkbook({ styles, date1904, sheets }, shown) {
  const content = { looks: styles, date1904, palette: new Palette() };
  content.sheets = sheets.map((sheet) => buildSheet(content, sheet, shown?.sheets.find(({ name }) => name === sheet.name)?.kept));
  return content;
}

// 这一格写了什么、什么样子。公式只看公式:算出来的数跟着别的格子变,不算动过它。
const written = (looks, cell) => JSON.stringify([cell?.formula ?? [cell?.kind || '', cell?.value ?? ''], looks[cell?.look || 0]]);

// 把自己一次修改动过的格子换上。返回 false 表示对不上,要整份重读。content.touched 是真正动过的地方,撤销后跳过去看。
export function patchWorkbook(content, { styles, sheets }) {
  if (!content.palette || sheets.some(({ name }) => !content.sheets.some((sheet) => sheet.name === name))) return false;
  const before = content.looks;
  if (styles) {
    content.looks = styles;
    content.palette.forget();
  }
  content.touched = null;
  for (const { name, cells, rows, columns } of sheets) {
    const sheet = content.sheets.find((item) => item.name === name);
    const touched = [];
    for (const cell of cells) {
      const at = () => sheet.rows[cell[0] - 1]?.cells[cell[1] - 1];
      const old = written(before, at());
      putCell(content, sheet, cell);
      if (written(content.looks, at()) !== old) touched.push([cell[0] - 1, cell[1] - 1]);
      const { text } = sheet.rows[cell[0] - 1].cells[cell[1] - 1] ?? {};
      const line = sheet.rows[cell[0] - 1];
      if (text?.includes('\n')) line.height = Math.max(line.height || DEFAULT_ROW, text.split('\n').length * 19 + 6);
    }
    if (rows) rowHeights(sheet, rows);
    grow(sheet);
    applyMerges(content, sheet);
    if (columns) columnWidths(content, sheet, columns);
    if (content.touched?.range || (!touched.length && (content.touched || !(rows || columns)))) continue;
    const [first, last] = [touched[0], touched.at(-1)];
    const whole = first && (last[0] - first[0] + 1) * (last[1] - first[1] + 1) === touched.length;
    content.touched = { sheet: name, range: first && { sri: first[0], sci: first[1], eri: (whole ? last : first)[0], eci: (whole ? last : first)[1] } };
  }
  return true;
}

export const cellAt = (content, name, row, column) => content.sheets.find((sheet) => sheet.name === name)?.rows[row]?.cells?.[column];

const shortNumber = (value) => String(Number(value.toPrecision(15))).toUpperCase().replace('E+', 'E');
const isDate = (code) => !!code && SSF.is_date(readableCode(code));

// 编辑这一格时看到的字:公式给原文,日期和百分比照平时的写法,看起来像数字的文字前面加单引号。
export function cellInput(content, cell) {
  if (!cell || !cell.kind) return '';
  const { kind, value, formula, look, text } = cell;
  if (formula != null) return `=${formula}`;
  const code = content.looks?.[look]?.format;
  if (kind === 'n') {
    if (isDate(code) && value >= 0) {
      const time = value % 1 !== 0;
      const day = value >= 1;
      return SSF.format(`${day ? 'yyyy-m-d' : ''}${day && time ? ' ' : ''}${time || !day ? 'h:mm:ss' : ''}`, value, { date1904: content.date1904 });
    }
    if (code?.includes('%')) return `${shortNumber(value * 100)}%`;
    return shortNumber(value);
  }
  if (kind === 's') return code !== '@' && /^(['=+\-.\d%$¥￥(]|(true|false)$|#)/i.test(value) ? `'${value}` : value;
  return kind ? text : '';
}

// Excel 复制出来的文字:制表符分列、换行分行,有换行或制表符的格子带引号。
export function parseClipboardTable(text) {
  const rows = [[]];
  let at = 0;
  const source = text.replace(/\r\n?/g, '\n').replace(/\n$/, '');
  while (at <= source.length) {
    let value;
    const quoted = source[at] === '"' ? /^"((?:[^"]|"")*)"(?=[\t\n]|$)/.exec(source.slice(at)) : null;
    if (quoted) {
      value = quoted[1].replaceAll('""', '"');
      at += quoted[0].length;
    } else {
      const end = source.slice(at).search(/[\t\n]/);
      value = end < 0 ? source.slice(at) : source.slice(at, at + end);
      at += value.length;
    }
    rows.at(-1).push(value);
    if (source[at] === '\n') rows.push([]);
    at += 1;
  }
  return rows;
}
