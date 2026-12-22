// 把 Excel 预览里选中的单元格交给对话页。Word 用浏览器自己的选区,走普通文件预览那条路(selectionChatContext.js)。
import { MAX_SELECTION_CONTEXT_CHARS, createSelectionContext } from '../selectionChatContext.js';
import { cellName, rangeName } from './sheetAddress.js';

export const DOCUMENT_SELECTION_EVENT = 'acecode:document-selection';

// 操作条里点了「批注」:由开着的预览对当前选中的内容新建一条写进文件的批注。
export const DOCUMENT_COMMENT_EVENT = 'acecode:document-comment';
export const canCommentOnDocument = () => !!document.querySelector('[data-document-preview][data-document-editable]');
export const startDocumentComment = () => { window.dispatchEvent(new CustomEvent(DOCUMENT_COMMENT_EVENT)); };

// 对话工具报告的版本号只有前 12 位,引用里也写这么多。
const REVISION_LENGTH = 12;
export const shortRevision = (revision) => String(revision || '').slice(0, REVISION_LENGTH);

export const isDocumentKind = (kind) => kind === 'word' || kind === 'spreadsheet';

// 选中的单元格写成一行一行的「地址: 内容」,有公式的写公式和结果,与 xlsx_read 的写法一致。空格子不写。
export function describeSheetCells(sheet, range) {
  const lines = [];
  let length = 0;
  for (let row = range.sri; row <= Math.min(range.eri, sheet.rows.len - 1); row += 1) {
    const cells = sheet.rows[row]?.cells;
    if (!cells) continue;
    const parts = [];
    for (const key of Object.keys(cells)) {
      const column = Number(key);
      const cell = cells[key];
      if (column < range.sci || column > range.eci || (!cell.text && !cell.formula)) continue;
      const text = String(cell.text || '').replace(/\s*\n\s*/g, ' ');
      const result = cell.pending ? 'not calculated yet' : text;
      parts.push(`${cellName(row, column)}: ${cell.formula ? `=${cell.formula} → ${result}` : text}`);
    }
    if (!parts.length) continue;
    lines.push(parts.join(' | '));
    length += lines.at(-1).length + 1;
    if (length > MAX_SELECTION_CONTEXT_CHARS) break; // 超出的部分由引用统一截断并标明
  }
  return lines.join('\n');
}

export function sheetContext({ path, revision, sheet, range }) {
  const place = `${sheet.name}!${rangeName(range)}`;
  return createSelectionContext({
    text: describeSheetCells(sheet, range) || `${place} (empty)`,
    path, kind: 'spreadsheet', view: 'rendered', contentRevision: shortRevision(revision), place,
  });
}

// action:'actions' 在 rect 旁弹出操作条,'annotation' 直接写要求,'quote' 引用到聊天,'side' 发到侧边对话。
export function sendDocumentSelection(action, context, rect, target = window) {
  target.dispatchEvent(new CustomEvent(DOCUMENT_SELECTION_EVENT, { detail: { action, context, rect } }));
}
