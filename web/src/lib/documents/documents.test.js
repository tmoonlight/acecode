import assert from 'node:assert/strict';
import test from 'node:test';
import { createOpenDocuments } from '../openDocuments.js';
import {
  contextPresentation, createSelectionAnnotation, createSelectionContext, groupSelectionAnnotationContexts, normalizeComposerContext,
  selectionAnnotationPresentationMap, upsertSelectionContext,
} from '../selectionChatContext.js';
import { commentTarget, commentTime, editProblemMessage } from './documentComments.js';
import { describeSheetCells, sheetContext } from './documentContext.js';
import { DocumentStore, NEW_COMMENT } from './documentStore.js';
import { cellName, parseSheetPlace, rangeName } from './sheetAddress.js';
import { parseWordPlace, quotedSpan, sameParagraphText, wordPlace } from './wordParagraphs.js';

// 磁盘上的一份文件:改 revision 就是被别的程序改了;broken 时读到的内容解析不了。
// 后台的修改接口照真的做:版本号对不上就 409,每改一次版本号加一撇。
// 内容就是一格文字:把它写成 x 的指令是 { action: 'put', text: x }。
function disk(revision = 'r1', { relocate, options } = {}) {
  const file = { revision, broken: false, reads: 0, asked: 0, comments: [], refuse: null, steps: 0, cell: '原文' };
  const refused = (status, body) => Object.assign(new Error(String(status)), { status, body });
  const saved = (commentsOnly) => {
    const base = file.revision;
    file.revision += "'";
    return { revision: file.revision, base, comments_only: commentsOnly, undo: file.steps > 0, redo: false };
  };
  const api = {
    documentComments: async () => ({ revision: file.revision, comments: [...file.comments], undo: file.steps > 0, redo: false }),
    editDocument: async (cwd, path, expected, edits) => {
      if (file.refuse) throw refused(...file.refuse);
      if (expected !== file.revision) throw refused(409, { error: 'file changed', revision: file.revision });
      file.steps += 1;
      if (edits[0]?.action === 'put') {
        file.cell = edits[0].text;
        return { ...saved(false), changes: { cell: file.cell } };
      }
      file.comments.push(...edits.map((edit) => ({ id: String(file.steps), messages: [{ text: edit.text }] })));
      return saved(edits.every((edit) => edit.action.endsWith('_comment')));
    },
    undoDocument: async () => {
      if (file.refuse) throw refused(...file.refuse);
      file.steps -= 1;
      file.comments.pop();
      return saved(true);
    },
    readDocument: async () => { file.reads += 1; return { revision: file.revision, blob: file.broken ? null : file.revision, cell: file.cell, editable: true, prefix: '' }; },
    documentRevision: async () => { file.asked += 1; return { revision: file.revision }; },
  };
  const prepare = async ({ blob, cell }) => { if (!blob) throw new Error('half written'); return { text: blob, cell }; };
  const store = new DocumentStore(api, 'C:/w', 'a.xlsx', { prepare, relocate, ...CELL, ...options });
  store.retryMs = 5;
  return { file, api, store };
}
const CELL = {
  relocateInput: (content, input, typing) => (typing ? input : { ...input, text: content.cell, original: content.cell }),
  patch: (content, { changes }) => { content.cell = changes.cell; return true; },
  commit: (content, { text, original }) => ({
    edits: [{ action: 'put', text }],
    show: (shown) => { shown.cell = `${text}(未保存)`; },
    unchanged: (now) => now.cell === original,
    place: 'A1',
    theirs: (now) => now.cell,
  }),
};
const tick = (ms = 0) => new Promise((resolve) => { setTimeout(resolve, ms); });
const until = async (done) => { for (let left = 200; left > 0 && !done(); left -= 1) await tick(5); assert.ok(done()); };
const typeInto = (store, text) => { store.openInput({ text: store.content.cell, original: store.content.cell }); store.type(text); };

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
  typeInto(store, '我的');
  file.revision = 'r2';
  await store.checkRevision();
  await store.checkRevision();
  assert.deepEqual([store.content.text, store.outdated, file.reads, store.input.text], ['r1', true, 1, '我的']);
  store.dropInput();
  await tick();
  assert.deepEqual([store.content.text, store.outdated], ['r2', false]);
});

test('input started while the new content is being read is kept too', async () => {
  const { file, store } = disk();
  await store.load();
  file.revision = 'r2';
  const reading = store.checkRevision();
  typeInto(store, '我的');
  await reading;
  assert.deepEqual([store.content.text, store.outdated], ['r1', true]);
});

test('an opened but untouched input does not hold the update back', async () => {
  const { file, store } = disk();
  await store.load();
  store.openInput({ text: '原文', original: '原文' });
  Object.assign(file, { revision: 'r2', cell: '新的' });
  await store.checkRevision();
  assert.deepEqual([store.content.text, store.input.text, store.typing], ['r2', '新的', false]);
  assert.equal(await store.save(), null);
  assert.deepEqual([store.input, file.steps], [null, 0], '没改过就只是关掉');
});

// 先显示后保存;存好以后就地换上,不整份重读(大表格会闪、会跳)。
test('typed input shows at once and is stored without reading the file again', async () => {
  const { file, store } = disk();
  await store.load();
  typeInto(store, '新值');
  const saving = store.save();
  assert.deepEqual([store.input, store.content.cell, store.patches, store.saving], [null, '新值(未保存)', 1, true]);
  assert.equal(await saving, null);
  assert.deepEqual([file.cell, store.content.cell, store.patches, file.reads, store.generation, store.saving], ['新值', '新值', 2, 1, 1, false]);
});

test('a refused input opens again with the reason', async () => {
  const { file, store } = disk();
  await store.load();
  typeInto(store, '=SUM(');
  file.refuse = [422, { error: 'cannot be done', detail: 'A1: the formula cannot be read (…)' }];
  assert.equal(await store.save(), null, '原因写在输入框旁边,不再另外弹提示');
  assert.deepEqual([store.input.text, editProblemMessage(store.input.problem), store.content.cell], ['=SUM(', '公式有误', '原文']);
  store.type('=SUM(B1)');
  assert.equal(store.input.problem, null, '接着改就不再显示原因');
});

test('input survives a change made elsewhere in another place', async () => {
  const { file, store } = disk();
  await store.load();
  typeInto(store, '我的');
  file.revision = 'r2'; // 这一格没变
  assert.equal(await store.save(), null);
  assert.deepEqual([file.cell, store.content.cell, store.conflict, file.reads], ['我的', '我的', null, 2]);
});

// 同一格两边都改了:绝不自己决定盖掉谁的。
test('the same place changed elsewhere asks whose content to keep', async () => {
  for (const [keepMine, kept] of [[true, '我的'], [false, '别人的']]) {
    const { file, store } = disk();
    await store.load();
    typeInto(store, '我的');
    Object.assign(file, { revision: 'r2', cell: '别人的' });
    const saving = store.save();
    await until(() => store.conflict);
    assert.deepEqual([store.conflict.place, store.conflict.theirs, file.cell, store.content.cell], ['A1', '别人的', '别人的', '别人的']);
    store.conflict.choose(keepMine);
    assert.equal(await saving, null);
    assert.deepEqual([file.cell, store.content.cell, store.conflict, store.saving], [kept, kept, null, false]);
  }
});

test('a file held by Office is retried until it is free', async () => {
  const { file, store } = disk();
  await store.load();
  file.refuse = [423, { error: 'file is in use' }];
  typeInto(store, '我的');
  const saving = store.save();
  await until(() => store.blocked);
  assert.equal(store.content.cell, '我的(未保存)', '等的时候照样看得见自己改的');
  file.refuse = null;
  assert.equal(await saving, null);
  assert.deepEqual([file.cell, store.blocked, store.saving], ['我的', false, false]);

  file.refuse = [423, { error: 'file is in use' }];
  typeInto(store, '不要了');
  const given = store.save();
  await until(() => store.blocked && store.giveUp);
  store.giveUp();
  assert.equal(await given, null);
  assert.deepEqual([file.cell, store.content.cell, store.blocked, store.saving], ['我的', '我的', false, false]);
});

// 场景:改完马上切走页签。期望:存上;被占用时内容留着,不会跟着文档一起丢掉。
test('leaving a preview saves the input and keeps the file until it is stored', async () => {
  const { file, store } = disk();
  const documents = createOpenDocuments({ create: () => store, keepMs: 10 });
  const opened = documents.acquire({}, 'C:/w', 'a.xlsx');
  await tick();
  file.refuse = [423, { error: 'file is in use' }];
  typeInto(store, '我的');
  opened.release();
  await tick(60);
  assert.deepEqual([documents.size(), store.blocked], [1, true]);
  file.refuse = null;
  await until(() => documents.size() === 0);
  assert.equal(file.cell, '我的');
});

const newComment = (paragraph = 3) => ({ edit: { action: 'add_comment', paragraph } });

// 正文没变时不能整份重读:那样每写一条批注预览都要闪一下。
test('saving a comment keeps the shown content and its earlier version numbers', async () => {
  const { file, store } = disk();
  await store.load();
  store.startDraft(NEW_COMMENT, newComment());
  assert.equal(store.drafting, false, '还没写字不挡自动更新');
  store.typeDraft(NEW_COMMENT, ' 请核对 ');
  assert.deepEqual([store.drafting, store.dirty], [true, true]);
  await store.submitDraft(NEW_COMMENT);
  assert.deepEqual([file.reads, store.generation, store.drafts.size, store.canUndo], [1, 1, 0, true]);
  assert.deepEqual(store.comments.map((comment) => comment.messages[0].text), ['请核对']);
  assert.deepEqual([...store.revisions], ['r1', "r1'"], '之前向 AI 提的要求还标在原处');
  assert.equal(await store.undo(), null);
  assert.deepEqual([store.comments.length, store.canUndo, file.reads], [0, false, 1]);
});

// 用户写到一半,文件在别处改了:先不换;存的时候换成新内容,字还在,看过位置再存一次。
test('a comment written against an older file is kept and saved after a second look', async () => {
  const moved = [];
  const { file, store } = disk('r1', { relocate: (content, draft) => { moved.push(content.text); return { ...draft, edit: { ...draft.edit, paragraph: 4 } }; } });
  await store.load();
  store.startDraft(NEW_COMMENT, newComment());
  store.typeDraft(NEW_COMMENT, '请核对');
  file.revision = 'r2';
  await store.checkRevision();
  assert.deepEqual([store.outdated, store.content.text], [true, 'r1']);
  await store.submitDraft(NEW_COMMENT);
  const draft = store.drafts.get(NEW_COMMENT);
  assert.deepEqual([store.content.text, draft.text, draft.problem.code, draft.edit.paragraph], ['r2', '请核对', 'changed', 4]);
  assert.deepEqual([moved, file.comments.length, store.outdated], [['r2'], 0, false]);
  await store.submitDraft(NEW_COMMENT);
  assert.deepEqual([file.comments.length, store.drafts.size], [1, 0]);
});

test('a comment whose text is gone waits for a new selection and keeps the words', async () => {
  const { file, store } = disk('r1', { relocate: () => null });
  await store.load();
  store.startDraft(NEW_COMMENT, newComment());
  store.typeDraft(NEW_COMMENT, '请核对');
  file.revision = 'r2';
  await store.submitDraft(NEW_COMMENT);
  assert.equal(store.drafts.get(NEW_COMMENT).problem.code, 'lost');
  await store.submitDraft(NEW_COMMENT);
  assert.equal(file.comments.length, 0, '位置没定下来不能存');
  store.startDraft(NEW_COMMENT, newComment(7));
  assert.deepEqual([store.drafts.get(NEW_COMMENT).text, store.drafts.get(NEW_COMMENT).problem], ['请核对', null]);
  await store.submitDraft(NEW_COMMENT);
  assert.equal(file.comments.length, 1);
});

test('a refused change says why and leaves everything in place', async () => {
  const { file, store } = disk();
  await store.load();
  store.startDraft(NEW_COMMENT, newComment());
  store.typeDraft(NEW_COMMENT, '请核对');
  file.refuse = [422, { error: 'cannot be done', detail: '"甲" was not found in paragraph 3' }];
  await store.submitDraft(NEW_COMMENT);
  assert.equal(editProblemMessage(store.drafts.get(NEW_COMMENT).problem), '在文件里找不到选中的文字，请换一处选择');
  file.refuse = [409, { error: 'changed since' }];
  assert.equal(editProblemMessage(await store.undo()), '同一处之后又被改过，无法撤销');
  assert.deepEqual([file.reads, store.saving, store.drafts.get(NEW_COMMENT).text], [1, false, '请核对']);
});

// 回归:上一步还在存的时候按下的撤销曾被丢掉,连按两下只退一步。
test('undo pressed twice in a row steps back twice', async () => {
  const { file, store } = disk();
  await store.load();
  await store.edit([{ action: 'add_comment', text: '一' }]);
  await store.edit([{ action: 'add_comment', text: '二' }]);
  await Promise.all([store.undo(), store.undo()]);
  assert.deepEqual([file.steps, store.comments.length, store.saving], [0, 0, false]);
});

// 改到一半去问版本号,会把自己刚存的内容当成别处的修改,整份重画一遍。
test('checking for changes waits while a save is running', async () => {
  const { file, api, store } = disk();
  await store.load();
  let finish;
  const { editDocument } = api;
  api.editDocument = async (...args) => { await new Promise((resolve) => { finish = resolve; }); return editDocument(...args); };
  const saving = store.edit([{ action: 'delete_comment', comment: '1', text: '' }]);
  await Promise.resolve();
  await store.checkRevision();
  assert.equal(file.asked, 0);
  finish();
  await saving;
  await store.checkRevision();
  assert.deepEqual([file.asked, file.reads], [1, 1]);
});

// 场景:批注部件坏了,或后台比网页旧。期望:文件照样能看,没有批注。
test('a file stays readable when its comments are not', async () => {
  for (const documentComments of [async () => ({}), async () => { throw new Error('404'); }]) {
    const { api, store } = disk();
    api.documentComments = documentComments;
    await store.load();
    assert.deepEqual([store.status, store.content.text, store.comments], ['ready', 'r1', []]);
  }
});

test('comment positions follow the quoted words when the drawn text differs', () => {
  assert.deepEqual(quotedSpan('本季度收入1200万元', 5, 11, '1200 万元'), [5, 11]);
  assert.deepEqual(quotedSpan('多两字本季度收入1200万元', 5, 11, '1200 万元'), [8, 14]);
  assert.deepEqual(quotedSpan('甲乙甲乙', 1, 2, '甲'), [0, 4], '有两处分不清时标整段');
  assert.deepEqual(quotedSpan('很长的一段文字后面还有', 0, 9, '很长的一段…'), [0, 9], '引文只留了开头');
});

test('comments are addressed by number in Word and by cell in Excel', () => {
  assert.deepEqual(commentTarget({ id: '7', place: 'paragraph 3' }), { comment: '7' });
  assert.deepEqual(commentTarget({ id: '甲!乙!B4', place: '甲!乙!B4' }), { sheet: '甲!乙', cell: 'B4' });
  assert.match(commentTime('2026-03-04T09:05:00', new Date(2026, 5, 1)), /^3.4.*09:05$/);
  assert.match(commentTime('2025-03-04T09:05:00', new Date(2026, 5, 1)), /^2025/);
  assert.equal(commentTime(''), '');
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
