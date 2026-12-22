// 打开着的 Word 和 Excel:怎样把读到的文件变成能画的内容,以及全应用共用的那一份仓库。
import { createOpenDocuments } from '../openDocuments.js';
import { DocumentStore } from './documentStore.js';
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

// 先画在页面外面,画好了整块换上去:自动更新时不闪、滚动位置不跳,画到一半失败时旧内容还在。
export async function prepareWord({ blob, prefix }) {
  const { renderAsync } = await import('docx-preview');
  const host = document.createElement('div');
  host.className = 'ace-side-docx-renderer';
  await renderAsync(blob, host, host, WORD_OPTIONS);
  markParagraphs(host, prefix);
  return { host };
}

export async function prepareSheets({ blob }) {
  const [buffer, office] = await Promise.all([blob.arrayBuffer(), import('../officePreview.js')]);
  return { sheets: office.parseWorkbookArrayBuffer(buffer) };
}

const KINDS = {
  word: { prepare: prepareWord, relocate: ({ host }, draft) => relocateWordDraft(host, draft) },
  spreadsheet: { prepare: prepareSheets, relocate: ({ sheets }, draft) => (sheets.some((sheet) => sheet.name === draft.edit.sheet) ? draft : null) },
};

const documents = Object.fromEntries(Object.entries(KINDS).map(([kind, options]) => [
  kind, createOpenDocuments({ create: (api, cwd, path) => new DocumentStore(api, cwd, path, options) }),
]));

export const openedDocuments = (kind) => documents[kind];
