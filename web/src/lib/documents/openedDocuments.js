// 打开着的 Word 和 Excel:怎样把读到的文件变成能画的内容,以及全应用共用的那一份仓库。
import { createOpenDocuments } from '../openDocuments.js';
import { DocumentStore, readFile } from './documentStore.js';
import { markParagraphs, relocateWordDraft } from './wordParagraphs.js';

const WORD_OPTIONS = Object.freeze({
  className: 'ace-docx-preview-doc',
  inWrapper: true,
  ignoreWidth: false,
  ignoreHeight: false,
  breakPages: true,
  renderHeaders: true,
  renderFooters: true,
  renderFootnotes: true,
  renderEndnotes: true,
});

// 有内容时一定已经取到了。
let sheetTools = null;

// 先画在页面外面,画好了整块换上去:自动更新时不闪、滚动位置不跳,画到一半失败时旧内容还在。
export async function prepareWord({ blob, prefix }) {
  const { renderAsync } = await import('docx-preview');
  const host = document.createElement('div');
  host.className = 'ace-side-docx-renderer';
  await renderAsync(blob, host, host, WORD_OPTIONS);
  markParagraphs(host, prefix);
  return { host };
}

// 表格的内容由后台读好。后台读不了的工作簿(或后台比网页旧)改用浏览器里的解析,只能看。
export async function readSheets(api, cwd, path) {
  try {
    const { revision, editable, ...view } = await api.documentWorkbook(cwd, path);
    return { revision, editable, view };
  } catch (error) {
    const reason = error?.body?.error;
    if (reason !== 'unreadable document' && (error?.status !== 404 || reason === 'not found')) throw error;
    return { ...await readFile(api, cwd, path), editable: false };
  }
}

export async function prepareSheets({ view, blob }) {
  sheetTools ??= await import('./sheetTools.js');
  return view ? sheetTools.buildWorkbook(view) : { sheets: sheetTools.parseWorkbookArrayBuffer(await blob.arrayBuffer()) };
}

const KINDS = {
  word: { prepare: prepareWord, relocate: ({ host }, draft) => relocateWordDraft(host, draft) },
  spreadsheet: {
    read: readSheets,
    prepare: prepareSheets,
    relocate: ({ sheets }, draft) => (sheets.some((sheet) => sheet.name === draft.edit.sheet) ? draft : null),
    relocateInput: (content, input) => sheetTools.relocateCell(content, input),
    patch: (content, changes) => sheetTools.patchWorkbook(content, changes),
    commit: (content, input) => sheetTools.commitCell(content, input),
  },
};

const documents = Object.fromEntries(Object.entries(KINDS).map(([kind, options]) => [
  kind, createOpenDocuments({ create: (api, cwd, path) => new DocumentStore(api, cwd, path, options) }),
]));

export const openedDocuments = (kind) => documents[kind];
