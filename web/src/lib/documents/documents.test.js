import assert from 'node:assert/strict';
import test from 'node:test';
import { createOpenDocuments } from '../openDocuments.js';
import {
  contextPresentation, createSelectionAnnotation, createSelectionContext, groupSelectionAnnotationContexts, normalizeComposerContext,
  selectionAnnotationPresentationMap, upsertSelectionContext,
} from '../selectionChatContext.js';
import { describeSheetCells, sheetContext } from './documentContext.js';
import { DocumentStore } from './documentStore.js';
import { cellName, parseSheetPlace, rangeName } from './sheetAddress.js';
import { parseWordPlace, sameParagraphText, wordPlace } from './wordParagraphs.js';

// 磁盘上的一份文件:改 revision 就是被别的程序改了;broken 时读到的内容解析不了。
function disk(revision = 'r1') {
  const file = { revision, broken: false, reads: 0, asked: 0 };
  const api = {
    readDocument: async () => { file.reads += 1; return { revision: file.revision, blob: file.broken ? null : file.revision, editable: true, prefix: '' }; },
    documentRevision: async () => { file.asked += 1; return { revision: file.revision }; },
  };
  const prepare = async ({ blob }) => { if (!blob) throw new Error('half written'); return { text: blob }; };
  return { file, api, store: new DocumentStore(api, 'C:/w', 'a.xlsx', { prepare }) };
}

test('a file changed elsewhere replaces the shown content', async () => {
  const { file, store } = disk();
  await store.load();
  assert.deepEqual([store.status, store.content.text, store.generation], ['ready', 'r1', 1]);
  await store.checkRevision();
  assert.equal(file.reads, 1, '没变时只问版本号,不重读整份文件');
  file.revision = 'r2';
  await store.checkRevision();
  assert.deepEqual([store.content.text, store.generation, [...store.revisions]], ['r2', 2, ['r2']]);
});

// 用户 2026-12-22 的要求:有输入了还没保存的内容时不自动更新。
test('unsaved input holds the update back until it is saved or given up', async () => {
  const { file, store } = disk();
  await store.load();
  store.setDrafting(true);
  file.revision = 'r2';
  await store.checkRevision();
  await store.checkRevision();
  assert.deepEqual([store.content.text, store.outdated, file.reads], ['r1', true, 1]);
  store.setDrafting(false);
  await new Promise((resolve) => { setTimeout(resolve, 0); });
  assert.deepEqual([store.content.text, store.outdated], ['r2', false]);
});

test('input started while the new content is being read is kept too', async () => {
  const { file, store } = disk();
  await store.load();
  file.revision = 'r2';
  const reading = store.checkRevision();
  store.setDrafting(true);
  await reading;
  assert.deepEqual([store.content.text, store.outdated], ['r1', true]);
});

test('a half-written file keeps the old content and is picked up once complete', async () => {
  const { file, store } = disk();
  await store.load();
  file.broken = true;
  for (const revision of ['p1', 'p2', 'p3', 'p4']) { // 一直在写,每次看到的都不一样
    file.revision = revision;
    await store.checkRevision();
  }
  assert.deepEqual([store.status, store.content.text], ['ready', 'r1']);
  Object.assign(file, { broken: false, revision: 'r2' });
  await store.checkRevision();
  assert.equal(store.content.text, 'r2');
});

test('a file that stays broken is reported, and recovers when it is replaced', async () => {
  const { file, store } = disk();
  await store.load();
  Object.assign(file, { broken: true, revision: 'bad' });
  await store.checkRevision();
  await store.checkRevision();
  assert.equal(store.status, 'ready');
  await store.checkRevision();
  assert.equal(store.status, 'error');
  const { reads } = file;
  await store.checkRevision();
  assert.equal(file.reads, reads, '坏文件没变就不反复读');
  Object.assign(file, { broken: false, revision: 'r3' });
  await store.checkRevision();
  assert.deepEqual([store.status, store.content.text], ['ready', 'r3']);
});

// 网页比后台新(升级后没重启 daemon)时没有这组接口:能看,不反复去问。
test('an older daemon without the routes still shows the file', async () => {
  const missing = Object.assign(new Error('404'), { status: 404, body: '' });
  let asked = 0;
  const store = new DocumentStore({
    readDocument: async () => { throw missing; },
    readFileBlob: async () => 'whole file',
    documentRevision: async () => { asked += 1; throw missing; },
  }, 'C:/w', 'a.docx', { prepare: async ({ blob }) => ({ text: blob }) });
  await store.load();
  await store.checkRevision();
  assert.deepEqual([store.status, store.content.text, store.editable, asked], ['ready', 'whole file', false, 0]);
});

test('a missing file is an error, not an older daemon', async () => {
  const gone = Object.assign(new Error('404'), { status: 404, body: { error: 'not found' } });
  const store = new DocumentStore({ readDocument: async () => { throw gone; }, readFileBlob: async () => assert.fail('must not fall back') },
    'C:/w', 'a.docx', { prepare: async () => ({}) });
  await store.load();
  assert.deepEqual([store.status, store.loadError], ['error', gone]);
});

test('reopening a preview reuses the content and asks for changes', async () => {
  const { api, file } = disk();
  const documents = createOpenDocuments({
    create: (...args) => new DocumentStore(...args, { prepare: async ({ blob }) => ({ text: blob }) }), keepMs: 20,
  });
  const first = documents.acquire(api, 'C:/w', 'a.xlsx');
  await new Promise((resolve) => { setTimeout(resolve, 0); });
  first.store.view = { active: '销售' };
  first.release();
  file.revision = 'r2';
  const second = documents.acquire(api, 'C:/w', 'a.xlsx');
  await new Promise((resolve) => { setTimeout(resolve, 0); });
  assert.equal(second.store, first.store);
  assert.deepEqual([second.store.content.text, second.store.view.active], ['r2', '销售']);
  second.release();
  await new Promise((resolve) => { setTimeout(resolve, 60); });
  assert.equal(documents.size(), 0, '不看了的过一段时间放掉');
});

test('cell addresses round-trip, also past column Z and with ! in the sheet name', () => {
  assert.deepEqual([cellName(0, 0), cellName(9, 25), cellName(0, 26), cellName(0, 701), cellName(0, 702)], ['A1', 'Z10', 'AA1', 'ZZ1', 'AAA1']);
  for (const range of [{ sri: 1, sci: 1, eri: 5, eci: 3 }, { sri: 0, sci: 27, eri: 0, eci: 27 }]) {
    assert.deepEqual(parseSheetPlace(`甲!乙!${rangeName(range)}`), { sheet: '甲!乙', range });
  }
  assert.equal(parseSheetPlace('paragraph 3'), null);
});

const SHEET = {
  name: '销售',
  rows: {
    len: 4,
    0: { cells: { 0: { text: '地区' }, 1: { text: '收入' } } },
    1: { cells: { 0: { text: '华东' }, 1: { text: '1,200' }, 2: { text: '2,400', formula: 'B2*2' } } },
    3: { cells: { 1: { text: '待重算', formula: 'SUM(B2:B3)', pending: true }, 2: { text: '两行\n文字' } } },
  },
};

test('quoted cells carry addresses, shown values and formulas', () => {
  assert.equal(describeSheetCells(SHEET, { sri: 0, sci: 0, eri: 9, eci: 9 }), [
    'A1: 地区 | B1: 收入', 'A2: 华东 | B2: 1,200 | C2: =B2*2 → 2,400', 'B4: =SUM(B2:B3) → not calculated yet | C4: 两行 文字',
  ].join('\n'));
  assert.equal(describeSheetCells(SHEET, { sri: 1, sci: 1, eri: 1, eci: 1 }), 'B2: 1,200');
  const empty = sheetContext({ path: 'a.xlsx', revision: 'f'.repeat(64), sheet: SHEET, range: { sri: 2, sci: 0, eri: 2, eci: 0 } });
  assert.equal(empty.text, '销售!A3 (empty)', '空单元格也能提要求');
  assert.equal(empty.source.content_revision, 'f'.repeat(12));
});

test('a whole column is cut off at the quote limit and says so', () => {
  const rows = { len: 9000 };
  for (let row = 0; row < rows.len; row += 1) rows[row] = { cells: { 0: { text: `第 ${row} 行` } } };
  const context = sheetContext({ path: 'a.xlsx', revision: 'r', sheet: { name: 'S', rows }, range: { sri: 0, sci: 0, eri: 8999, eci: 0 } });
  assert.equal(context.source.place, 'S!A1:A9000');
  assert.match(context.text, /\[Selection truncated\]$/);
  assert.ok(context.text.length < 40100);
});

test('paragraph places use the wording of docx_read', () => {
  assert.equal(wordPlace({ first: 3, last: 3 }), 'paragraph 3');
  assert.equal(wordPlace({ first: 3, last: 5 }), 'paragraphs 3-5');
  assert.deepEqual(parseWordPlace('paragraphs 3-5'), { first: 3, last: 5 });
  assert.deepEqual(parseWordPlace('paragraph 7'), { first: 7, last: 7 });
  assert.equal(parseWordPlace('销售!B2'), null);
  assert.ok(sameParagraphText('公式: x ', '公式:[[equation]]x'));
  assert.ok(!sameParagraphText('甲', '乙'));
});

const quote = (text, place, extra = {}) => createSelectionContext({ text, path: 'C:/w/a.docx', kind: 'word', view: 'rendered', place, contentRevision: 'r1', ...extra });
const request = (context, text) => ({ ...context, annotations: [createSelectionAnnotation({ text })] });

test('document quotes are labelled by place and survive normalization', () => {
  const context = normalizeComposerContext(quote('改短', 'paragraphs 3-4'));
  assert.deepEqual([context.label, context.note, context.source.place], ['a.docx 第 3-4 段', '', 'paragraphs 3-4']);
  assert.equal(normalizeComposerContext(quote('页眉', '')).label, 'a.docx');
  const cells = normalizeComposerContext({ ...quote('B2: 1', '销售!B2:D6'), source: { path: 'C:/w/b.xlsx', kind: 'spreadsheet', place: '销售!B2:D6' } });
  assert.equal(cells.label, 'b.xlsx 销售!B2:D6');
});

// 回归:位置只认段落编号时,同一段里选了两处文字会并成一张卡片,第二条要求挂到第一处原文上。
test('two requests in one paragraph stay separate, repeated ones on one passage merge', () => {
  let items = [];
  items = upsertSelectionContext(items, request(quote('甲', 'paragraph 3', { startOffset: 0, endOffset: 1 }), '改短'));
  items = upsertSelectionContext(items, request(quote('乙', 'paragraph 3', { startOffset: 4, endOffset: 5 }), '加粗'));
  items = upsertSelectionContext(items, request(quote('甲', 'paragraph 3', { startOffset: 0, endOffset: 1 }), '再短些'));
  assert.deepEqual(items.map((item) => item.annotations.map((entry) => entry.text)), [['改短', '再短些'], ['加粗']]);
  assert.deepEqual(groupSelectionAnnotationContexts(items).map((group) => group.annotationNumber), [1, 2]);
  const presentation = contextPresentation(items[1], selectionAnnotationPresentationMap(items));
  assert.deepEqual([presentation.annotationNumber, presentation.annotationLabel], [2, '要求 2']);
});
