// 交给后台做的修改、图表数据表格、前后对比。后台用替身:只核对发出去的指令和换内容之后的状态。
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { initWasm, openPresentation } from '@betteroffice/pptx';
import { dragCrop } from '../../components/slides/cropMath.js';
import * as pages from './pages.js';
import * as actions from './actions.js';
import { chartFromGrid, gridFromChart, parseNumber, pasteIntoGrid } from './chartGrid.js';
import { SlideDeck } from './deck.js';
import { SlideEditorStore } from './editorStore.js';
import { emptyPlaceholders } from './frame.js';
import { gapIn } from './railGaps.js';
import { describeSlideSelection } from './selectionContext.js';
import { changedSlides } from './versions.js';

const fixture = new Uint8Array(fs.readFileSync(new URL('../../../../tests/fixtures/slides/features.pptx', import.meta.url)));
await initWasm(fs.readFileSync(new URL('../../../node_modules/@betteroffice/pptx/dist/generated/pptx_wasm_bg.wasm', import.meta.url)));

async function run(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const change = (bytes, apply) => {
  const handle = openPresentation(bytes);
  apply(handle, handle.snapshot());
  const out = handle.save();
  handle.dispose();
  return out;
};

// 后台的替身:edit 用引擎做一处能看出来的修改,merge 由用例给结果。
async function open() {
  const api = {
    bytes: fixture, revision: 'r0', count: 0, edits: [], pastes: [], created: [], merged: null,
    next(bytes) { api.bytes = bytes; api.count += 1; api.revision = `r${api.count}`; return { revision: api.revision }; },
    readSlides: async () => ({ bytes: api.bytes, revision: api.revision, editable: true, eastAsianFont: '' }),
    slidesRevision: async () => ({ revision: api.revision }),
    saveSlides: async (_cwd, _path, revision, bytes) => {
      if (revision !== api.revision) throw Object.assign(new Error('changed'), { status: 409, body: { revision: api.revision } });
      return api.next(bytes);
    },
    editSlides: async (_cwd, _path, revision, edits) => {
      assert.equal(revision, api.revision, 'edits are sent for the saved file');
      api.edits.push(...edits);
      return { ...api.next(change(api.bytes, (h, s) => {
        if (edits[0].action === 'add_slide') h.insertSlide(edits[0].slide);
        else h.setSlideNotes(s.slides[0].id, `edit ${api.count}`);
      })), shapes: api.created };
    },
    pasteSlides: async (_cwd, _path, revision, source, query) => {
      assert.equal(revision, api.revision);
      api.pastes.push({ ...query, source });
      return { ...api.next(change(api.bytes, (h, s) => h.setSlideNotes(s.slides[0].id, `paste ${api.count}`))), shapes: api.created };
    },
    mergeSlides: async (_cwd, _path, before, mine) => {
      if (!api.merged) throw Object.assign(new Error('clash'), { status: 409 });
      return api.next(api.merged(before, mine, api.bytes));
    },
  };
  const store = new SlideEditorStore(api, 'C:/w', 'deck.pptx', { openDeck: async (_api, bytes) => new SlideDeck(openPresentation(bytes), () => undefined) });
  await store.load();
  return { api, store };
}
const settle = async (store) => { do await new Promise((resolve) => { setTimeout(resolve, 5); }); while (store.busy || store.saving); };
const named = (store, name) => store.slide.shapes.find((shape) => shape.name === name);

// 场景:先移动一个形状(引擎做),再旋转它(后台做),然后连着撤销两次、重做两次。
// 期望:旋转前先存盘;换内容后选中不丢;撤销先退回旋转,再退回移动,引擎自己的撤销历史没有断。
await run('undo runs through remote edits and the engine history behind them', async () => {
  const { api, store } = await open();
  store.goTo(3);
  store.select([named(store, 'LinkBox').id]);
  const start = named(store, 'LinkBox').x;
  store.nudge(10, 0);
  const done = actions.rotate(store, 33.333);
  assert.equal(store.busy, true);
  assert.equal(store.change((h) => h.addUndoBoundary()), false, 'nothing else changes meanwhile');
  assert.equal(await done, true);
  assert.deepEqual(api.edits, [{ action: 'set_position', slide: 4, shape: 7, rotation: 33.3 }]);
  assert.equal(api.count, 2, 'saved first, then edited');
  assert.equal(store.selectedShapes[0].name, 'LinkBox');
  assert.equal(store.slideIndex, 3);
  assert.equal(store.outside, null, 'our own edit is not announced');
  store.undo();
  await settle(store);
  assert.equal(store.snapshot.slides[0].notes, openPresentation(fixture).snapshot().slides[0].notes);
  assert.equal(named(store, 'LinkBox').x, start + 10 * 9525);
  assert.equal(store.canUndo, true);
  store.undo();
  assert.equal(named(store, 'LinkBox').x, start);
  store.redo();
  store.redo();
  await settle(store);
  assert.equal(store.snapshot.slides[0].notes, 'edit 1');
  store.dispose();
});

// 场景:先打字,再连着交给后台改五次,然后一路撤销、再一路重做。
// 期望:只有最近两版留着引擎对象(省内存);更早的从文件内容重新打开;最后仍能撤到打字之前,重做能回到最新。
await run('older versions are kept as file content and still undo all the way', async () => {
  const { store } = await open();
  const original = store.snapshot.slides[0].notes;
  store.setNotes('先打的字');
  await settle(store);
  for (let i = 0; i < 5; i += 1) {
    store.select([store.slide.shapes[0].id]);
    await actions.rotate(store, 10 + i);
  }
  assert.ok(store.earlier.filter((item) => item.deck).length <= 2);
  assert.ok(store.earlier.length >= 6, store.earlier.length);
  const latest = store.snapshot.slides[0].notes;
  const steps = async (move, can) => {
    let n = 0;
    while (store[can] && n < 50) { store[move](); await settle(store); n += 1; }
    return n;
  };
  assert.ok(await steps('undo', 'canUndo') >= 6);
  assert.equal(store.snapshot.slides[0].notes, original);
  assert.ok(store.later.filter((item) => item.deck).length <= 2);
  await steps('redo', 'canRedo');
  assert.equal(store.snapshot.slides[0].notes, latest);
  assert.equal(store.later.length, 0);
  store.dispose();
});

// 场景:后台拒绝(图表的数据表里有公式)。期望:内容不变,给一句中文说明,不把英文原因丢给用户。
await run('a refused remote edit explains itself and changes nothing', async () => {
  const { api, store } = await open();
  api.editSlides = async () => { throw Object.assign(new Error('x'), { status: 422, body: { detail: 'edit 1: slide 6 shape 4 has a data sheet with formulas or several sheets' } }); };
  store.goTo(5);
  assert.equal(await actions.setChartData(store, store.slide.shapes.find(actions.isChart), { categories: [], series: [] }), false);
  assert.match(store.error, /公式/);
  assert.equal(store.revision, 'r0');
  store.dispose();
});

// 场景:刚插入的形状(内存里还没有文件编号)马上旋转,再引用;新插的页也一样。
// 期望:发给后台和模型的是存盘后分到的编号,不是 0;换内容后仍选中它。
await run('an object added a moment ago is addressed by the number it gets in the file', async () => {
  const { api, store } = await open();
  store.goTo(3);
  store.insertShape('rect');
  assert.equal(store.selectedShapes[0].sourceId, 0);
  assert.match(describeSlideSelection(3, store.selectedShapes, (shape) => store.sourceOf(shape.id)), /shape id 10 /);
  await actions.rotate(store, 15);
  assert.equal(api.edits[0].shape, 10);
  assert.equal(store.selectedShapes[0].sourceId, 10);
  api.editSlides = ((send) => async (...args) => { if (args[3][0].action === 'add_slide') throw new Error('no'); return send(...args); })(api.editSlides);
  await store.newSlide(); // 后台做不了,由引擎加一页:这一页也还没有文件里的名字
  assert.equal(store.slide.sourcePartPath ?? null, null);
  store.insertShape('ellipse');
  const at = store.slideIndex;
  await actions.rotate(store, 15);
  assert.equal(store.slideIndex, at);
  assert.equal(store.selectedShapes[0].sourceId, api.edits[1].shape);
  assert.equal(store.outside, null);
  store.dispose();
});

// 场景:复制两个形状,同一页贴两次,再到别的页贴;剪切后贴回来;贴到另一份 PPT。
// 期望:每次都从复制那一刻的内容里取;同一页错开,别的页和剪切后贴在原位;别的文字不会被当成形状。
await run('copied shapes are taken from the content at the time of copying', async () => {
  const { api, store } = await open();
  store.goTo(3);
  store.select([named(store, 'LinkBox').id, named(store, 'Gradient').id]);
  const token = actions.copySelection(store);
  assert.ok(actions.canPaste(token));
  assert.ok(!actions.canPaste('hello') && actions.isSlideClipboard(token));
  api.created = [5];
  await actions.paste(store);
  assert.deepEqual(store.selectedShapes.map((shape) => shape.sourceId), [5], 'the new object is selected');
  await actions.paste(store);
  store.goTo(0);
  await actions.paste(store);
  assert.deepEqual(api.pastes.map(({ from, to, at }) => [from, to, at]), [[4, 4, 20], [4, 4, 40], [4, 1, 40]]);
  assert.deepEqual(api.pastes[0].shapes.split(',').map(Number).sort(), [5, 7]);
  assert.deepEqual(api.pastes[0].source, fixture);

  store.goTo(3);
  store.select([named(store, 'LinkBox').id]);
  const kept = store.deck.handle.save();
  actions.cutSelection(store);
  assert.equal(named(store, 'LinkBox'), undefined);
  await actions.paste(store);
  assert.deepEqual([api.pastes.at(-1).shapes, api.pastes.at(-1).at], ['7', 0]);
  assert.deepEqual(api.pastes.at(-1).source, kept);

  const { api: other, store: second } = await open();
  second.path = 'other.pptx';
  await actions.paste(second);
  assert.equal(other.pastes[0].to, 1);
  store.dispose();
  second.dispose();
});

// 场景:表格里光标在第 2 行第 1 列,在下面插一行、左边插一列;没有光标时删最后一列。
// 期望:行列插在光标旁边,走引擎(能逐步撤销),不经过后台。
await run('table rows and columns are added next to the caret', async () => {
  const { api, store } = await open();
  store.goTo(4);
  const table = store.slide.shapes.find(actions.isTable);
  const texts = () => store.slide.shapes.find(actions.isTable).textStories.map((story) => story.paragraphs[0].runs.map((item) => item.text).join(''));
  const before = texts();
  store.startTextEdit(table.id, { storyId: table.textStories[4].id, position: 0 });
  assert.deepEqual(actions.currentCell(store), { row: 1, column: 0 });
  actions.editTable(store, 'rowBelow');
  assert.equal(store.editing, null);
  const { rows, grid } = store.slide.shapes.find(actions.isTable).graphic;
  assert.deepEqual([rows.length, grid.length], [5, 4]);
  assert.deepEqual(texts().slice(8, 12), ['', '', '', '']);
  actions.editTable(store, 'deleteColumn');
  assert.equal(store.slide.shapes.find(actions.isTable).graphic.grid.length, 3);
  store.undo();
  store.undo();
  assert.deepEqual(texts(), before);
  assert.equal(api.edits.length, 0);
  store.dispose();
});

// 场景:组合里的成员被选中后拖动、改填充、删除。期望:都按它在文件里的编号交给后台。
await run('a member of a group is changed through the daemon', async () => {
  const { api, store } = await open();
  store.goTo(3);
  const [member] = store.slide.shapes.find((shape) => shape.kind === 'group').children;
  store.select([member.id]);
  assert.equal(actions.selectedMember(store).sourceId, member.sourceId);
  await store.setRects([[member.id, { x: 1, y: 2, w: 3, h: 4 }]]);
  assert.equal(actions.selectedMember(store)?.sourceId, member.sourceId, 'still selected after the change');
  store.setFill('#FF0000');
  await settle(store);
  store.removeSelection();
  await settle(store);
  assert.deepEqual(api.edits.map(({ action, shape }) => [action, shape]),
    [['set_position', member.sourceId], ['format', member.sourceId], ['delete_shape', member.sourceId]]);
  store.dispose();
});

// 场景:用户刚打完字还没存,AI 改了另一页。期望:交给后台合并,换上合并后的内容,光标还在原处;
// 给出哪几页变了,能看修改前、能退回。两边改了同一处时才停下来问。
await run('a change made elsewhere is merged with unsaved typing', async () => {
  const { api, store } = await open();
  const title = store.slide.shapes[0];
  store.startTextEdit(title.id, null);
  store.typeText('!');
  const { focus } = store.editing;
  api.next(change(fixture, (h, s) => h.setSlideNotes(s.slides[4].id, 'AI')));
  api.merged = (before, mine, theirs) => {
    assert.deepEqual(before, fixture);
    assert.notDeepEqual(theirs, fixture);
    return change(mine, (h, s) => h.setSlideNotes(s.slides[4].id, 'AI'));
  };
  await store.save();
  assert.equal(store.conflict, '');
  assert.equal(store.snapshot.slides[4].notes, 'AI');
  assert.ok(store.textOf(store.editing.storyId).endsWith('!'));
  assert.equal(store.editing.focus, focus);
  assert.deepEqual(store.outside.slides, [{ index: 4, before: 4 }]);
  store.showOutside(true);
  assert.equal(store.slideIndex, 4);
  assert.notEqual(store.view().deck, store.deck);
  store.revertOutside();
  await settle(store);
  assert.notEqual(store.snapshot.slides[4].notes, 'AI');

  store.goTo(1);
  store.setNotes('我的');
  api.merged = null;
  api.next(change(fixture, (h, s) => h.deleteSlide(s.slides[1].id)));
  await store.save();
  assert.notEqual(store.conflict, '', 'a real clash still asks');
  store.dispose();
});

// 场景:比较两份内容。期望:改过的、新加的页各报出来;只是挪了位置、内容没变的不报。
await run('changed slides are found by their part in the file', () => {
  const before = openPresentation(fixture).snapshot();
  const after = openPresentation(change(fixture, (h, s) => { h.moveSlide(s.slides[5].id, 0); h.setSlideNotes(s.slides[1].id, 'x'); h.duplicateSlide(s.slides[0].id, 2); })).snapshot();
  assert.deepEqual(changedSlides(before, after).map((item) => [item.index, item.before]), [[2, -1], [3, 1]]);
});

// 场景:图表数据表格里填全角数字、千分位、百分号、空格子、错字,从 Excel 贴一块进来。
// 期望:数字都认得;错的指出哪一格;末尾空行空列不算;贴的内容装不下就加行加列。
await run('the chart grid reads numbers the way people type them', () => {
  assert.deepEqual(['１２', '1,200', '35%', '', 'abc', '-3.5'].map(parseNumber), [12, 1200, 0.35, null, undefined, -3.5]);
  const grid = gridFromChart({ categories: ['a', 'b'], series: [{ name: 'x', values: [1, null] }] });
  assert.deepEqual(grid, [['', 'x'], ['a', '1'], ['b', '']]);
  assert.deepEqual(chartFromGrid([...grid.map((row) => [...row, '']), ['', '', '']]).data,
    { categories: ['a', 'b'], series: [{ name: 'x', values: [1, null] }] });
  assert.deepEqual(chartFromGrid([['', 'x'], ['a', 'oops']]).bad, [1, 1]);
  assert.deepEqual(pasteIntoGrid(grid, 1, 1, '5\t6\r\n7\t8\r\n9\t10\r\n'), [['', 'x', ''], ['a', '5', '6'], ['b', '7', '8'], ['', '9', '10']]);
});

// 场景:拖裁剪框的角、拖过头、拖框里面移动原图。期望:不会裁没,也不会露出图片以外。
await run('the crop box stays inside the picture', () => {
  const from = { left: 0.1, top: 0.2, right: 0.3, bottom: 0.1 };
  const near = (a, b) => Object.keys(b).forEach((key) => assert.ok(Math.abs(a[key] - b[key]) < 1e-9, `${key}: ${a[key]} is not ${b[key]}`));
  near(dragCrop(from, 'nw', 0.2, -0.1), { left: 0.3, top: 0.1, right: 0.3, bottom: 0.1 });
  near(dragCrop(from, 'e', 5, 0), { left: 0.1, top: 0.2, right: 0, bottom: 0.1 });
  near(dragCrop(from, 'w', 5, 0), { left: 0.68, top: 0.2, right: 0.3, bottom: 0.1 });
  near(dragCrop(from, '', 5, -5), { left: 0, top: 0.3, right: 0.4, bottom: 0 });
});

// 场景:新建一页,再指定版式新建一页,然后撤销两次。期望:停在新页上;没指定时由后台决定版式;能一步步撤销。
await run('new slides are made by the daemon and can be undone', async () => {
  const { api, store } = await open();
  store.goTo(3);
  await store.newSlide();
  assert.equal(store.slideIndex, 4);
  await store.newSlide('空白');
  assert.equal(store.slideIndex, 5);
  assert.deepEqual(api.edits, [{ action: 'add_slide', slide: 4 }, { action: 'add_slide', slide: 5, layout: '空白' }]);
  for (const left of [7, 6]) {
    store.undo();
    await settle(store);
    assert.equal(store.snapshot.slides.length, left);
  }
  store.dispose();
});

// 场景:标题和副标题都清空。期望:每个空占位符一句提示,写了字就没有;提示不进文件。
await run('empty placeholders show what to do until they are filled', async () => {
  const { store } = await open();
  const prompts = () => emptyPlaceholders(store.slide, store.frame()).map((item) => item.text);
  assert.deepEqual(prompts(), []);
  for (const shape of store.slide.shapes) {
    store.startTextEdit(shape.id, null, { selectAll: true });
    store.eraseText(-1);
  }
  assert.deepEqual(prompts(), ['单击添加标题', '单击添加副标题']);
  store.startTextEdit(store.slide.shapes[0].id);
  store.typeText('标题');
  assert.deepEqual(prompts(), ['单击添加副标题']);
  assert.ok(!JSON.stringify(store.snapshot).includes('单击'));
  store.dispose();
});

// 场景:五页以内,任意选几页、放到任意一条缝里。
// 期望:照给出的步骤逐个移动之后,选中的几页按原来的先后连在一起,正好在那条缝里,其余页的先后不变。
await run('moving several slides ends up as one block in the gap', () => {
  for (let count = 1; count <= 5; count += 1) {
    const ids = Array.from({ length: count }, (_, i) => `s${i}`);
    for (let mask = 1; mask < 2 ** count; mask += 1) {
      const picked = ids.filter((_, i) => mask & (1 << i));
      for (let gap = 0; gap <= count; gap += 1) {
        const rest = (list) => list.filter((id) => !picked.includes(id));
        const expected = [...rest(ids.slice(0, gap)), ...picked, ...rest(ids.slice(gap))];
        const order = [...ids];
        for (const { id, to } of pages.moveSteps(ids, picked, gap)) {
          order.splice(order.indexOf(id), 1);
          order.splice(to, 0, id);
        }
        assert.deepEqual(order, expected, `${picked} -> ${gap}`);
      }
    }
  }
});

// 场景:Ctrl 点、Shift 点、全选、切到别的页。
// 期望:Shift 从最近一次点的那页算起,可以来回改;去掉当前页时停到最近的另一页;至少留一页;切页后只剩那一页。
await run('slides are picked like files in a list', async () => {
  const { store } = await open();
  pages.pickSlide(store, 1);
  pages.pickSlide(store, 4, { extend: true });
  assert.deepEqual([store.pickedSlides, store.slideIndex], [[1, 2, 3, 4], 4]);
  pages.pickSlide(store, 0, { extend: true });
  assert.deepEqual([store.pickedSlides, store.slideIndex], [[0, 1], 0]);
  pages.pickSlide(store, 5, { toggle: true });
  assert.deepEqual([store.pickedSlides, store.slideIndex], [[0, 1, 5], 5]);
  pages.pickSlide(store, 5, { toggle: true });
  assert.deepEqual([store.pickedSlides, store.slideIndex], [[0, 1], 1]);
  pages.pickSlide(store, 0, { toggle: true });
  pages.pickSlide(store, 1, { toggle: true });
  assert.deepEqual([store.pickedSlides, store.slideIndex], [[1], 1]);
  pages.pickAllSlides(store);
  assert.equal(store.pickedSlides.length, 6);
  store.goTo(1);
  assert.deepEqual(store.pickedSlides, [1]);
  store.dispose();
});

// 场景:选中第 1、3 页,依次移动、复制一份、删除,每做一次撤销一次。
// 期望:每件事只占一步撤销,撤销后页序完全还原;复制出来的几页连在一起并选中;全选时不让删。
await run('moving, duplicating and deleting several slides is one undo step each', async () => {
  const { store } = await open();
  const ids = () => store.snapshot.slides.map((slide) => slide.id);
  const start = ids();
  const pick = () => { pages.pickSlide(store, 0); pages.pickSlide(store, 2, { toggle: true }); };
  pick();
  pages.moveSlides(store, 5);
  assert.deepEqual(ids(), [1, 3, 4, 0, 2, 5].map((i) => start[i]));
  assert.deepEqual(store.pickedSlides, [3, 4]);
  store.undo();
  assert.deepEqual(ids(), start);
  pick();
  pages.shiftSlides(store, 1);
  assert.deepEqual(ids(), [1, 3, 0, 2, 4, 5].map((i) => start[i]));
  store.undo();
  pick();
  assert.equal(pages.duplicateSlides(store), true);
  assert.equal(store.snapshot.slides.length, 8);
  assert.deepEqual([store.pickedSlides, store.slideIndex], [[3, 4], 3]);
  store.undo();
  assert.deepEqual(ids(), start);
  store.goTo(2);
  store.pickAnchor = 'gone'; // 起点那页已经撤销掉:从当前页算
  pages.pickSlide(store, 4, { extend: true });
  assert.deepEqual(store.pickedSlides, [2, 3, 4]);
  pick();
  pages.deleteSlides(store);
  assert.deepEqual(ids(), [1, 3, 4, 5].map((i) => start[i]));
  assert.deepEqual(store.pickedSlides, [0]);
  store.undo();
  assert.deepEqual(ids(), start);
  pages.pickAllSlides(store);
  assert.equal(pages.deleteSlides(store), false);
  assert.equal(store.error, '至少要留一页');
  assert.equal(pages.cutSlides(store), '');
  store.dispose();
});

// 场景:剪切第 2、3 页贴到最后;再到另一份 PPT 里贴两次,第二次保留源格式;源文件是只读的也能复制。
// 期望:交给后台的是剪切那一刻的整份内容和当时的页码,只有贴回同一份才标明;复制形状之后剪贴板就不再是整页。
await run('whole slides are pasted from the moment they were copied, also into another deck', async () => {
  const { api, store } = await open();
  const other = await open();
  other.store.path = 'other.pptx';
  pages.pickSlide(store, 1);
  pages.pickSlide(store, 2, { extend: true });
  const token = pages.cutSlides(store);
  assert.ok(actions.canPaste(token) && pages.slidesHeld());
  assert.equal(store.snapshot.slides.length, 4);
  store.goTo(3);
  assert.equal(await pages.pasteSlides(store), true);
  const { source, ...query } = api.pastes[0];
  assert.deepEqual(query, { slides: '2,3', to: 4, same: 1 });
  assert.equal(openPresentation(source).snapshot().slides.length, 6);
  assert.equal(await pages.pasteSlides(other.store), true);
  assert.equal(await pages.pasteSlides(other.store, { keepDesign: true }), true);
  assert.deepEqual(other.api.pastes.map(({ source: _, ...rest }) => rest), [{ slides: '2,3', to: 1 }, { slides: '2,3', to: 3, design: 'keep' }]);
  store.editable = false;
  assert.ok(actions.canPaste(pages.copySlides(store)));
  other.store.goTo(3);
  other.store.select([other.store.slide.shapes[0].id]);
  actions.copySelection(other.store);
  assert.equal(pages.slidesHeld(), false);
  store.dispose();
  other.store.dispose();
});

// 场景:选中两页后换背景,接着换版式,再撤销。期望:每次两页都改;整份重读之后仍选着这两页。
await run('background and layout apply to every picked slide', async () => {
  const { api, store } = await open();
  pages.pickSlide(store, 1);
  pages.pickSlide(store, 3, { toggle: true });
  await actions.setBackground(store, '#112233');
  assert.deepEqual(api.edits, [{ action: 'set_background', fill: '#112233', slide: 2 }, { action: 'set_background', fill: '#112233', slide: 4 }]);
  assert.deepEqual([store.pickedSlides, store.slideIndex], [[1, 3], 3]);
  await actions.setLayout(store, '空白');
  assert.deepEqual(api.edits.slice(2).map((edit) => edit.slide), [2, 4]);
  store.undo();
  await settle(store);
  assert.deepEqual(store.pickedSlides, [1, 3]);
  store.dispose();
});

// 场景:三张缩略图,各占 100 像素,相隔 10 像素;在不同位置点下。
// 期望:页面中间是点中那一页;两页之间、第一页上面、最后一页下面是对应的缝;缩略图最边上两像素也算缝,好点中。
await run('the space between two slides is a place to insert', () => {
  const spans = [[13, 113], [123, 223], [233, 333]];
  assert.deepEqual([0, 14, 60, 112, 118, 124, 170, 228, 280, 340, 900].map((at) => gapIn(spans, at)), [0, 0, null, 1, 1, 1, null, 2, null, 3, 3]);
  assert.equal(gapIn([], 5), 0);
});

// 场景:插入点放在第 2、3 页之间,再放到最前面,各新建一页、贴一次。
// 期望:没有选中的页,复制、剪切、删除、移动、隐藏都不做;新建和粘贴落在插入点,做完选中新页;点别的页或画布上的对象插入点就没了。
await run('new and pasted slides go to the insertion point', async () => {
  const { api, store } = await open();
  pages.pickSlide(store, 4);
  const token = pages.copySlides(store);
  pages.placeInsertion(store, 2);
  assert.deepEqual([store.insertAt, store.slideIndex], [2, 4], 'the canvas keeps its slide');
  assert.deepEqual([pages.copySlides(store), pages.cutSlides(store)], ['', '']);
  assert.ok(actions.canPaste(token), 'the clipboard is left alone');
  assert.deepEqual([pages.deleteSlides(store), pages.duplicateSlides(store), pages.shiftSlides(store, 1), pages.toggleHidden(store)], [false, false, false, false]);
  assert.equal(store.snapshot.slides.length, 6);
  await pages.pasteSlides(store);
  assert.equal(api.pastes[0].to, 2);
  assert.deepEqual([store.insertAt, store.slideIndex], [null, 2]);
  pages.placeInsertion(store, 0);
  await pages.pasteSlides(store);
  assert.equal(api.pastes[1].to, 0);
  assert.equal(store.slideIndex, 0);
  pages.placeInsertion(store, 3);
  await store.newSlide();
  assert.deepEqual(api.edits, [{ action: 'add_slide', slide: 3 }]);
  assert.equal(store.slideIndex, 3);
  pages.placeInsertion(store, 0);
  await store.newSlide('空白');
  assert.deepEqual(api.edits.slice(1), [{ action: 'add_slide', slide: 1, layout: '空白' }, { action: 'move_slide', slide: 2, to: 1 }]);
  assert.equal(store.slideIndex, 0);
  pages.placeInsertion(store, 2);
  store.goTo(store.slideIndex);
  assert.equal(store.insertAt, null);
  pages.placeInsertion(store, 2);
  store.select([]);
  assert.deepEqual([store.insertAt, store.pickedSlides], [null, [0]]);
  store.dispose();
});

// 场景:选中第 2、3 页隐藏,其中第 2 页本来就隐藏着;都隐藏之后再点一次。
// 期望:有一页没隐藏就全部隐藏,都隐藏了才恢复;做完仍选着这两页。标记怎么从文件里读出来在 test-slide-pages.mjs 里用真文件测。
await run('hiding applies to every picked slide', async () => {
  const { api, store } = await open();
  assert.equal(store.hiddenSlides.size, 0);
  // 隐藏标记按这个编号对到页上,引擎升级后对不上就不会显示。
  assert.deepEqual(store.deck.handle.exportStructured({ includeHiddenSlides: true }).content.slides.map((slide) => slide.anchor.slideId), store.snapshot.slides.map((slide) => slide.id));
  const hide = (...indexes) => { store.hiddenIds = new Set(indexes.map((index) => store.snapshot.slides[index].id)); };
  pages.pickSlide(store, 1);
  pages.pickSlide(store, 2, { extend: true });
  hide(1);
  await pages.toggleHidden(store);
  assert.deepEqual(api.edits.splice(0), [{ action: 'set_hidden', slide: 2, hidden: true }, { action: 'set_hidden', slide: 3, hidden: true }]);
  assert.deepEqual(store.pickedSlides, [1, 2], 'the slides stay picked');
  hide(1, 2);
  await pages.toggleHidden(store);
  assert.deepEqual(api.edits, [{ action: 'set_hidden', slide: 2, hidden: false }, { action: 'set_hidden', slide: 3, hidden: false }]);
  store.dispose();
});
