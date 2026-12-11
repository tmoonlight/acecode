// 幻灯片编辑器的逻辑,直接用真引擎(WebAssembly)跑。样例由 PowerPoint 生成,
// 内容见 tests/slides/pptx_check_test.cpp 开头。
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { initWasm, openPresentation } from '@betteroffice/pptx';
import { parseAiEdit, describeSlideForAi, textReplacementEdits } from './aiEdit.js';
import { SlideDeck } from './deck.js';
import { SlideEditorStore } from './editorStore.js';
import { loadDeckFonts } from './fonts.js';
import { correctGradients, positionAtPoint, selectionRects, textBoxesOf } from './frame.js';
import { alignRects, rectBounds, resizeRect } from './geometry.js';
import { describeSlideSelection } from './selectionContext.js';
import { createSlideDocuments } from './slideDocuments.js';
import { snapMove, snapResize } from './snapping.js';
import { planDelete, stepCharacter, stepWord, wordAt } from './text.js';

const fixture = new Uint8Array(fs.readFileSync(new URL('../../../../tests/fixtures/slides/features.pptx', import.meta.url)));
const engineFile = new URL('../../../node_modules/@betteroffice/pptx/dist/generated/pptx_wasm_bg.wasm', import.meta.url);
await initWasm(fs.readFileSync(engineFile));

async function run(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

// daemon 的替身:记着磁盘上的内容和版本,版本对不上就回 409。
function fakeApi() {
  const api = {
    bytes: fixture, revision: 'r0', saves: 0, suggestion: null, editable: true,
    readSlides: async () => ({ bytes: api.bytes, revision: api.revision, editable: api.editable, eastAsianFont: '' }),
    slidesRevision: async () => ({ revision: api.revision }),
    saveSlides: async (_cwd, _path, revision, bytes) => {
      if (revision !== api.revision) throw Object.assign(new Error('changed'), { status: 409, body: { revision: api.revision } });
      api.saves += 1;
      api.bytes = bytes;
      api.revision = `r${api.saves}`;
      return { revision: api.revision };
    },
    suggestSlideEdit: async (payload) => ({ text: api.suggestion(payload) }),
  };
  return api;
}
const openDeck = async (_api, bytes) => new SlideDeck(openPresentation(bytes), () => undefined);
async function openStore(api = fakeApi()) {
  const store = new SlideEditorStore(api, 'C:/w', 'deck.pptx', { openDeck });
  await store.load();
  assert.equal(store.status, 'ready', String(store.loadError));
  return { api, store };
}
const shapeNamed = (store, name) => store.slide.shapes.find((shape) => shape.name === name);

// 场景:daemon 那台机器一个字体都没有。期望:中文每字一个字宽、英文不变宽;
// 没有兜底字体时引擎按半个字宽排中文,字会叠在一起(2026-12-11 截图发现)。
await run('text does not overlap when the machine has no fonts', async () => {
  const api = { slidesFonts: async (faces) => ({ faces: faces.map(() => ({ found: false })) }) };
  const { fonts, fallbackFonts } = await loadDeckFonts(api, [{ family: 'Missing', bold: false, italic: false }], 'Missing Too');
  const deck = openPresentation(fixture, { fonts, fallbackFonts });
  const title = deck.layoutSlide(0).primitives.find((item) => item.kind === 'textBox');
  const [run] = title.lines[0].runs;
  const advance = (character) => run.glyphs.find((glyph) => run.text[glyph.cluster] === character).advance / run.fontSizePx;
  assert.equal(title.lines.length, 1);
  assert.equal(advance('年'), 1);
  assert.equal(Math.round(advance('2') * 1000), 556);
  deck.dispose();
});

await run('moving a shape is one undo step and is saved to disk', async () => {
  const { api, store } = await openStore();
  store.goTo(3);
  const before = shapeNamed(store, 'LinkBox').x;
  store.select([shapeNamed(store, 'LinkBox').id]);
  store.deck.handle.addUndoBoundary();
  for (let i = 0; i < 5; i += 1) { // 拖动过程中的每一步都不单独进撤销栈
    const [[id, rect]] = store.selectedRects();
    store.setRects([[id, { ...rect, x: rect.x + 10 }]], { boundary: false });
  }
  store.deck.handle.addUndoBoundary();
  assert.equal(shapeNamed(store, 'LinkBox').x, before + 50 * 9525);
  await store.save();
  assert.equal(api.saves, 1);
  assert.equal(openPresentation(api.bytes).snapshot().slides[3].shapes.find((s) => s.name === 'LinkBox').x, before + 50 * 9525);
  store.undo();
  assert.equal(shapeNamed(store, 'LinkBox').x, before);
  store.redo();
  assert.equal(shapeNamed(store, 'LinkBox').x, before + 50 * 9525);
  store.dispose();
});

await run('typing replaces the selection and joins paragraphs without losing indent', async () => {
  const { store } = await openStore();
  store.goTo(1);
  store.startTextEdit(store.slide.shapes[1].id);
  const { storyId } = store.editing;
  const text = store.textOf(storyId);
  const paragraphs = text.split('\n');
  assert.equal(store.editing.focus, text.length, 'the caret starts after the last character, not after the hidden mark');
  store.typeText('完');
  assert.equal(store.textOf(storyId), `${text}完`);
  store.eraseText(-1);
  // 第三段开头退格:并到第二段后面,最后一段的二级缩进不变。
  store.moveCaret(paragraphs[0].length + 1 + paragraphs[1].length + 1);
  store.eraseText(-1);
  assert.equal(store.textOf(storyId), [paragraphs[0], paragraphs[1] + paragraphs[2], paragraphs[3]].join('\n'));
  assert.deepEqual(store.story(storyId).paragraphs.map((p) => p.level), [0, 0, 1]);
  store.selectText(0, store.textOf(storyId).length);
  store.typeText('第一行\n第二行');
  assert.equal(store.textOf(storyId), '第一行\n第二行');
  assert.equal(store.error, '');
  store.dispose();
});

await run('a style chosen at the caret applies to the next characters only', async () => {
  const { store } = await openStore();
  store.goTo(1);
  store.startTextEdit(store.slide.shapes[0].id);
  const { storyId } = store.editing;
  store.formatText({ bold: true });
  assert.equal(store.textFormat().bold, true);
  store.typeText('新');
  const { runs } = store.story(storyId).paragraphs[0];
  assert.equal(runs.at(-1).text, '新');
  assert.equal(runs.at(-1).style.bold, true);
  assert.notEqual(runs[0].style.bold, true);
  store.dispose();
});

await run('a file changed elsewhere is reloaded when clean and asked about when dirty', async () => {
  const { api, store } = await openStore();
  store.goTo(4);
  api.revision = 'other';
  await store.checkRevision();
  await new Promise((resolve) => { setTimeout(resolve, 20); });
  assert.equal(store.revision, 'other');
  assert.equal(store.slideIndex, 4, 'reloading keeps the current slide');
  await store.newSlide();
  api.revision = 'other2';
  await store.save();
  assert.equal(store.conflict, 'other2');
  assert.equal(api.saves, 0, 'a conflicting file is never overwritten');
  store.keepMine();
  await store.save();
  assert.equal(api.saves, 1);
  assert.equal(store.conflict, '');
  store.dispose();
});

// 场景:对话里的 AI 改了开着的文件,编辑器换成新内容;用户按撤销、重做,再撤销后自己接着改。
// 期望:撤销把文件退回改之前的原字节,重做再换回来;自己改过之后不能再重做;期间文件又被别处改了就不覆盖。
await run('undo goes back to the version before the file was changed elsewhere', async () => {
  const { api, store } = await openStore();
  const settle = async () => { while (store.busy) await new Promise((resolve) => { setTimeout(resolve, 5); }); };
  const changed = openPresentation(fixture);
  changed.duplicateSlide(changed.snapshot().slides[0].id, 1);
  const theirs = changed.save();
  Object.assign(api, { bytes: theirs, revision: 'theirs' });
  assert.equal(store.canUndo, false);
  await store.checkRevision();
  while (store.revision !== 'theirs') await new Promise((resolve) => { setTimeout(resolve, 5); });
  assert.equal(store.snapshot.slides.length, 7);
  assert.equal(store.canUndo, true);
  store.undo();
  store.undo(); // 还在换内容时又按了一下:不算
  await settle();
  assert.equal(store.snapshot.slides.length, 6);
  assert.equal(store.canUndo, false);
  assert.deepEqual(api.bytes, fixture);
  store.redo();
  await settle();
  assert.equal(store.snapshot.slides.length, 7);
  assert.deepEqual(api.bytes, theirs);
  store.undo();
  await settle();
  await store.newSlide();
  assert.equal(store.canRedo, false, 'a new edit drops the other branch');
  store.undo();
  await store.save();
  assert.equal(store.canUndo, false);

  Object.assign(api, { bytes: theirs, revision: 'again' });
  await store.checkRevision();
  while (store.revision !== 'again') await new Promise((resolve) => { setTimeout(resolve, 5); });
  Object.assign(api, { revision: 'third' });
  store.undo();
  await settle();
  assert.equal(api.revision, 'third', 'a file that changed again is not overwritten');
  assert.equal(store.canUndo, true);
  store.dispose();
});

await run('a late answer about the revision before our own save is not a foreign change', async () => {
  const { api, store } = await openStore();
  let answer;
  api.slidesRevision = () => new Promise((resolve) => { answer = resolve; });
  const check = store.checkRevision();
  await store.newSlide();
  await store.save();
  const { generation } = store;
  answer({ revision: 'r0' });
  await check;
  assert.equal(store.conflict, '');
  assert.equal(store.generation, generation, 'the deck and its undo history stay');
  store.dispose();
});

await run('a locked file is retried and other failures keep the edit', async () => {
  const { api, store } = await openStore();
  const save = api.saveSlides;
  api.saveSlides = async () => { throw Object.assign(new Error('locked'), { status: 423 }); };
  await store.newSlide();
  await store.save();
  assert.equal(store.saveState, 'busy');
  assert.equal(store.dirty, true);
  api.saveSlides = save;
  await store.save();
  assert.equal(store.saveState, 'saved');
  store.dispose();
});

await run('a read-only deck refuses every change', async () => {
  const api = fakeApi();
  api.editable = false;
  const { store } = await openStore(api);
  await store.newSlide();
  assert.equal(store.snapshot.slides.length, 6);
  assert.equal(store.startTextEdit(store.slide.shapes[0].id), false);
  store.dispose();
});

await run('an AI edit is only applied after it is kept, and undone in one step', async () => {
  const { api, store } = await openStore();
  const original = store.textOf(store.slide.shapes[0].textStories[0].id);
  store.select([store.slide.shapes[0].id]);
  api.suggestion = (payload) => {
    assert.deepEqual(payload.selected, ['s1']);
    assert.equal(payload.session_id, 'session-1');
    return '```json\n{"note":"缩短标题","edits":[{"op":"text","story":"s1.t1","paragraphs":["四季度回顾"]}]}\n```';
  };
  await store.askAi('短一点', 'session-1');
  assert.equal(store.review.note, '缩短标题');
  assert.equal(store.textOf(store.slide.shapes[0].textStories[0].id), original);
  store.settleReview(true);
  assert.equal(store.textOf(store.slide.shapes[0].textStories[0].id), '四季度回顾');
  store.undo();
  assert.equal(store.textOf(store.slide.shapes[0].textStories[0].id), original);
  // 等待期间这一页增删过对象:编号对不上,宁可让用户重来,也不改错对象。
  api.suggestion = () => { store.insertShape('rect'); return '{"note":"","edits":[{"op":"remove","shape":"s1"}]}'; };
  await store.askAi('删掉', '');
  assert.equal(store.review, null);
  assert.match(store.error, /再试一次/);
  api.suggestion = () => '抱歉,我做不到';
  await store.askAi('随便', '');
  assert.match(store.error, /格式不对/);
  store.dispose();
});

await run('AI instructions that point nowhere are dropped', async () => {
  const { store } = await openStore();
  const answer = parseAiEdit(JSON.stringify({
    note: 'x',
    edits: [
      { op: 'rect', shape: 's99', x: 0, y: 0, w: 10, h: 10 }, { op: 'fill', shape: 's1', color: 'red' }, null,
      { op: 'format', story: 's1.t1', find: '不存在的字', bold: true }, { op: 'add_shape', geometry: '../x', x: 0, y: 0, w: 5, h: 5 },
      { op: 'rect', shape: 's1', x: 10, y: 20, w: 30, h: 40 },
    ],
  }), store.slide);
  assert.deepEqual(answer.edits.map((edit) => edit.type), ['setShapeFill', 'setShapeRect']);
  assert.equal(answer.edits[0].color, null);
  assert.equal(parseAiEdit('no json', store.slide), null);
  const described = describeSlideForAi(store.slide, store.frame());
  assert.equal(described.shapes[0].ref, 's1');
  assert.equal(described.shapes[0].text[0].story, 's1.t1');
  store.dispose();
});

await run('rewording a paragraph only replaces the characters that differ', () => {
  const story = {
    id: 'a',
    paragraphs: [{ alignment: null, runs: [{ text: '续费率', style: { bold: true } }, { text: '提升到 88%', style: {} }] }, { alignment: null, runs: [{ text: '第二段', style: {} }] }],
  };
  assert.deepEqual(textReplacementEdits(story, ['续费率提升到 90%', '第二段']), [
    { type: 'replaceText', storyId: 'a', start: 7, end: 9, text: '90' },
  ]);
  const [rewrite] = textReplacementEdits(story, ['一', '二', '三']);
  assert.equal(rewrite.type, 'setStoryParagraphs');
  assert.deepEqual(rewrite.paragraphs[0].runs, [{ text: '一', style: { bold: true } }]);
});

await run('the context sent to the chat names shapes by their id in the file', async () => {
  const { store } = await openStore();
  store.goTo(3);
  const text = describeSlideSelection(3, [shapeNamed(store, 'MyGroup')]);
  assert.match(text, /^Slide 4\n- shape id \d+ "MyGroup" \(group\)/);
  assert.match(text, /立体矩形/);
  store.dispose();
});

await run('clicking in text finds the character, and selections cover whole lines', async () => {
  const { store } = await openStore();
  store.goTo(1);
  const box = textBoxesOf(store.frame()).find((item) => item.shapeId === store.slide.shapes[1].id);
  const line = box.lines[1];
  assert.equal(positionAtPoint(box, { x: line.caretStops[3].x + 1, y: line.y + 2 }), line.caretStops[3].position);
  assert.equal(selectionRects(box, box.lines[0].start, box.lines[1].end).length, 2);
  assert.deepEqual(selectionRects(box, 5, 5), []);
  store.dispose();
});

await run('gradients are stretched to the length PowerPoint uses, once', () => {
  const paint = { kind: 'gradient', gradientType: 'linear', angleDeg: 90, stops: [{ position: 0, color: 'a' }, { position: 1, color: 'b' }] };
  const frame = { width: 100, height: 100, primitives: [{ kind: 'shape', fill: paint, w: 300, h: 400 }] };
  correctGradients(frame);
  assert.deepEqual(paint.stops.map((stop) => Number(stop.position.toFixed(3))), [0.1, 0.9]); // 400 / 500
  correctGradients(frame);
  assert.equal(Number(paint.stops[0].position.toFixed(3)), 0.1);
});

await run('dragging snaps to edges, page centre and equal gaps', () => {
  const page = { x: 0, y: 0, w: 1000, h: 600 };
  const others = [{ x: 100, y: 100, w: 100, h: 100 }, { x: 300, y: 100, w: 100, h: 100 }];
  const edge = snapMove({ x: 600, y: 103, w: 80, h: 50 }, others, page, 6);
  assert.equal(edge.dy, -3);
  assert.ok(edge.lines.some((line) => line.axis === 'y' && line.at === 100));
  const gap = snapMove({ x: 497, y: 130, w: 60, h: 40 }, others, page, 6); // 前两个相隔 100,第三个也该在 500
  assert.equal(gap.dx, 3);
  assert.equal(gap.gaps[0].axis, 'x');
  const centre = snapMove({ x: 452, y: 400, w: 100, h: 50 }, [], page, 6);
  assert.equal(centre.dx, -2);
  assert.deepEqual(snapMove({ x: 452, y: 403, w: 100, h: 50 }, others, page, -1), { dx: 0, dy: 0, lines: [], gaps: [] });
  assert.equal(snapResize({ x: 500, y: 300, w: 97, h: 50 }, 'e', 0, 0, [{ x: 600, y: 0, w: 10, h: 10 }], page, 6).dx, 3);
});

await run('resizing keeps the opposite corner in place even when rotated', () => {
  assert.deepEqual(resizeRect({ x: 0, y: 0, w: 100, h: 50, rot: 0 }, 'nw', 10, 10), { x: 10, y: 10, w: 90, h: 40, rot: 0 });
  const rect = { x: 0, y: 0, w: 100, h: 50, rot: 90 };
  const next = resizeRect(rect, 'e', 0, 20); // 转了 90 度,右边的控制点在下方
  assert.equal(Math.round(next.w), 120);
  const top = (r) => Math.round(rectBounds(r).y);
  assert.equal(top(next), top(rect));
  assert.deepEqual(alignRects([['a', { x: 5, y: 5, w: 10, h: 10 }]], 'center', { x: 0, y: 0, w: 100, h: 100 })[0][1].x, 45);
  const spread = alignRects([['a', { x: 0, y: 0, w: 10, h: 1 }], ['b', { x: 12, y: 0, w: 10, h: 1 }], ['c', { x: 90, y: 0, w: 10, h: 1 }]], 'distributeX', null);
  assert.deepEqual(spread.map(([, r]) => r.x), [0, 45, 90]);
});

await run('the caret moves over emoji and words as one unit', () => {
  assert.equal(stepCharacter('a😀b', 1, 1), 3);
  assert.equal(stepCharacter('a😀b', 3, -1), 1);
  assert.equal(stepWord('hello world', 0, 1), 5);
  assert.equal(stepWord('hello world', 11, -1), 6);
  assert.deepEqual(wordAt('hello world', 7), [6, 11]);
  const story = { paragraphs: [{ runs: [{ text: 'ab', style: {} }] }, { runs: [{ text: 'cd', style: {} }] }] };
  assert.deepEqual(planDelete(story, 0, 2), { kind: 'range', from: 0, to: 2 });
  assert.equal(planDelete(story, 1, 4).paragraphs[0].runs.map((r) => r.text).join(''), 'ad');
});

await run('switching tabs keeps the deck and its undo history, and saves first', async () => {
  const log = [];
  const documents = createSlideDocuments({
    keepMs: 5,
    create: (_api, _cwd, path) => ({
      path, status: 'ready', load: async () => log.push(`load ${path}`), checkRevision: async () => log.push(`check ${path}`),
      save: async () => log.push(`save ${path}`), dispose: () => log.push(`dispose ${path}`),
    }),
  });
  const first = documents.acquire({}, 'c', 'a');
  first.release();
  const again = documents.acquire({}, 'c', 'a');
  assert.equal(again.store, first.store);
  assert.deepEqual(log, ['load a', 'save a', 'check a']);
  first.release(); // 重复释放不算数
  await new Promise((resolve) => { setTimeout(resolve, 20); });
  assert.equal(documents.size(), 1);
  again.release();
  await new Promise((resolve) => { setTimeout(resolve, 20); });
  assert.equal(documents.size(), 0);
  assert.equal(log.at(-1), 'dispose a');
});
await run('an encoding error preserves the draft for a successful retry', async () => {
  const { api, store } = await openStore();
  const originalCount = store.snapshot.slides.length;
  await store.newSlide();
  const handle = store.deck.handle;
  const serialize = handle.save;
  handle.save = () => { throw new Error('encoding failed'); };
  await store.save();
  assert.equal(store.dirty, true);
  assert.equal(store.saveState, 'failed');
  assert.equal(api.saves, 0);
  handle.save = serialize;
  await store.save();
  assert.equal(store.dirty, false);
  const saved = openPresentation(api.bytes);
  assert.equal(saved.snapshot().slides.length, originalCount + 1);
  saved.dispose();
  store.dispose();
});

for (const status of [409, 423]) {
  await run(`idle eviction preserves a draft after HTTP ${status} and releases it after recovery`, async () => {
    const api = fakeApi();
    const save = api.saveSlides;
    api.saveSlides = async () => { throw Object.assign(new Error('write blocked'), { status, body: { revision: 'r0' } }); };
    const documents = createSlideDocuments({
      keepMs: 10,
      create: (...args) => new SlideEditorStore(...args, { openDeck }),
    });
    const first = documents.acquire(api, 'c', 'a.pptx');
    await new Promise((resolve) => setImmediate(resolve));
    const count = first.store.snapshot.slides.length;
    await first.store.newSlide();
    first.release();
    await new Promise((resolve) => setTimeout(resolve, 40));
    assert.equal(documents.size(), 1);
    const again = documents.acquire(api, 'c', 'a.pptx');
    assert.equal(again.store, first.store);
    assert.equal(again.store.dirty, true);
    api.saveSlides = save;
    if (status === 409) again.store.keepMine();
    await again.store.save();
    const saved = openPresentation(api.bytes);
    assert.equal(saved.snapshot().slides.length, count + 1);
    saved.dispose();
    again.release();
    await new Promise((resolve) => setTimeout(resolve, 40));
    assert.equal(documents.size(), 0);
  });
}
process.exitCode ||= 0;
