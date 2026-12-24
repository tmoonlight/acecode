// 打开着的 Word 和 Excel:怎样把读到的文件变成能画的内容,以及全应用共用的那一份仓库。
import { createOpenDocuments } from '../openDocuments.js';
import { DocumentStore, readFile } from './documentStore.js';
import { relocateInput, setText } from './wordEdits.js';
import { paragraphMarks, recordLines } from './wordLines.js';
import { loadRunningImages, releaseImages, shareImages, showImages } from './wordImages.js';
import { printWord, withoutWatching } from './wordPatch.js';
import { arrangePages, completeSections, nameDefaultStyle } from './wordPages.js';
import { arrangeRunning, renderRunning } from './wordRunning.js';
import { markParagraphs } from './wordParagraphs.js';

const WORD_OPTIONS = Object.freeze({
  className: 'ace-docx-preview-doc',
  inWrapper: true,
  keepOrigin: true, // 库不读的几样(文档网格、段落标记的字号)要从原文里取
  ignoreWidth: false,
  ignoreHeight: false,
  breakPages: true,
  ignoreLastRenderedPageBreak: false, // 打开时库会把每一节都拆成一页;那种记号由 arrangePages 去掉
  renderHeaders: true,
  renderFooters: true,
  renderFootnotes: true,
  renderEndnotes: true,
});

// 有内容时一定已经取到了。
let sheetTools = null;

// 先画在页面外面,画好了整块换上去:自动更新时不闪、滚动位置不跳,画到一半失败时旧内容还在。
export async function prepareWord(file, shown) {
  const { parseAsync, renderDocument } = await import('docx-preview');
  const parsed = await parseAsync(file.blob, WORD_OPTIONS);
  const images = shareImages(parsed, shown?.images);
  try {
    const content = await drawWord(parsed, renderDocument, file);
    const { host, running } = content;
    await loadRunningImages([...host.querySelectorAll('header, footer'), ...running.flatMap(Object.values).flatMap(Object.values).filter(Boolean)], images);
    void showImages(host, images, (change) => withoutWatching(content, change));
    return Object.assign(content, { images });
  } catch (error) {
    releaseImages(images, shown?.images);
    throw error;
  }
}

async function drawWord(parsed, renderDocument, { prefix, outline }) {
  nameDefaultStyle(parsed);
  completeSections(parsed);
  const sections = arrangeRunning(parsed);
  const { placed, pageSections } = arrangePages(parsed);
  recordLines(parsed, placed);
  const host = document.createElement('div');
  host.className = 'ace-side-docx-renderer';
  await renderDocument(parsed, host, host, WORD_OPTIONS);
  const running = await renderRunning(parsed, sections, (document, target) => renderDocument(document, target, target, WORD_OPTIONS));
  markParagraphs(host, prefix);
  const content = { host, sections, pageSections, running, marks: paragraphMarks(parsed, prefix), paragraphs: outline?.paragraphs, styles: outline?.styles, restricted: outline?.restricted };
  printWord(content);
  return content;
}

// 能改的文件连每段的原文一起读。两次读到的不是同一版(正好有程序在写)就再读一遍。
export async function readWord(api, cwd, path) {
  for (let left = 3; ; left -= 1) {
    const reading = api.documentOutline(cwd, path).catch((error) => ({ error })); // 与文件同时读,只能看的文件不用它
    const file = await readFile(api, cwd, path);
    if (!file.editable || !file.prefix) return file;
    const outline = await reading;
    if (outline.error) throw outline.error;
    if (outline.revision === file.revision) return { ...file, outline, undo: outline.undo, redo: outline.redo };
    if (!left) return { ...file, editable: false };
  }
}

// 表格的内容由后台读好。后台读不了的工作簿(或后台比网页旧)改用浏览器里的解析,只能看。
export async function readSheets(api, cwd, path) {
  try {
    const { revision, editable, undo, redo, ...view } = await api.documentWorkbook(cwd, path);
    return { revision, editable, undo, redo, view };
  } catch (error) {
    const reason = error?.body?.error;
    if (reason !== 'unreadable document' && (error?.status !== 404 || reason === 'not found')) throw error;
    return { ...await readFile(api, cwd, path), editable: false };
  }
}

export async function prepareSheets({ view, blob }, shown) {
  sheetTools ??= await import('./sheetTools.js');
  return view ? sheetTools.buildWorkbook(view, shown) : { sheets: sheetTools.parseWorkbookArrayBuffer(await blob.arrayBuffer()) };
}

const KINDS = {
  word: {
    read: readWord,
    prepare: prepareWord,
    release: (content, kept) => releaseImages(content.images, kept?.images),
    relocateInput,
    // 改字时页面上已经是新的样子,输入框关掉之后再照文件重画;改格式的要马上重画。
    patch: (content, _, op) => { if (op?.show) content.stale = true; return !!op?.show; },
    commit: setText,
  },
  spreadsheet: {
    read: readSheets,
    prepare: prepareSheets,
    relocateInput: (content, input, typing) => (typing ? input : sheetTools.relocateCell(content, input)),
    patch: (content, { changes }) => !!changes && sheetTools.patchWorkbook(content, changes),
    commit: (content, input) => sheetTools.commitCell(content, input),
  },
};

const documents = Object.fromEntries(Object.entries(KINDS).map(([kind, options]) => [
  kind, createOpenDocuments({ create: (api, cwd, path) => new DocumentStore(api, cwd, path, options) }),
]));

export const openedDocuments = (kind) => documents[kind];
