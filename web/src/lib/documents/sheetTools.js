// 只有打开表格时才需要的那部分,连同 xlsx 库一起按需加载(openedDocuments.js)。
export { buildWorkbook, patchWorkbook } from './sheetView.js';
export { commitCell, relocateCell } from './sheetEdits.js';
export { parseWorkbookArrayBuffer } from '../officePreview.js';
