import assert from 'node:assert/strict';
import test from 'node:test';
import { DocumentStore } from './documentStore.js';
import { formatText, inputFor, joinParagraph, relocateInput, removeText, setText } from './wordEdits.js';

const doc = (...texts) => ({
  paragraphs: texts.map((text) => (typeof text === 'string' ? { text } : text)),
  styles: [{ id: 'a', name: 'Normal', default: true }, { id: '1', name: 'heading 1', next: 'a' }],
});
const texts = (content) => content.paragraphs.map(({ text }) => text);
const typed = (content, paragraph, text) => ({ ...inputFor(content, paragraph, [0, 0]), text });

test('typing in a paragraph is one edit, and a line feed makes another paragraph', () => {
  const content = doc('一', '二', '三');
  const op = setText(content, typed(content, 2, '二改\n新的'));
  assert.deepEqual(op.edits, [{ action: 'set_text', paragraph: 2, text: '二改\n新的' }]);
  op.show(content);
  assert.deepEqual(texts(content), ['一', '二改', '新的', '三']);
});

// 与后台 word_edit.cpp 的规则一致:标题末尾回车接着写正文,从标题中间断开的两半都是标题。
test('a paragraph started after a heading is body text', () => {
  const styles = (text) => {
    const content = doc({ text: '标题', style: '1' });
    setText(content, typed(content, 1, text)).show(content);
    return content.paragraphs.map(({ style }) => style);
  };
  assert.deepEqual(styles('标题\n'), ['1', 'a']);
  assert.deepEqual(styles('标题加长\n正文'), ['1', 'a']);
  assert.deepEqual(styles('标题改\n'), ['1', 'a']);
  assert.deepEqual(styles('标\n题'), ['1', '1']);
});

test('a paragraph is found again after the file changed elsewhere', () => {
  const op = setText(doc('一', '二', '三'), typed(doc('一', '二', '三'), 2, '二改'));
  assert.equal(op.unchanged(doc('零', '一', '二', '三')), true, '前面多了一段');
  assert.equal(op.edits[0].paragraph, 3);
  assert.equal(op.unchanged(doc('一', '他改的', '三')), false, '这一段被改了');
  assert.deepEqual([op.edits[0].paragraph, op.theirs(doc('一', '他改的', '三')), op.place], [2, '他改的', '第 2 段']);
  assert.equal(op.unchanged(doc('一', '三')), false, '这一段没了');
  op.force(doc('一', '三'));
  assert.deepEqual(op.edits, [{ action: 'insert_paragraphs', after: 2, text: '二改' }], '用户要留着自己的:加成新的一段');
});

// 曾经的风险:空段落到处都是,只看文字会改到别的空段落上去。
test('an empty paragraph is recognised by its neighbours', () => {
  const content = doc('一', '', '二', '', '三');
  const op = setText(content, typed(content, 4, '写在这里'));
  assert.equal(op.unchanged(doc('新', '一', '', '二', '', '三')), true);
  assert.equal(op.edits[0].paragraph, 5);
  assert.equal(op.unchanged(doc('甲', '', '乙')), false, '前后都不认识的空段落不算');
});

test('joining takes the text that is still being typed along', () => {
  const content = doc('一', '二', '三');
  const op = joinParagraph(content, 3, { paragraph: 3, text: '三改' });
  assert.deepEqual(op.edits, [{ action: 'set_text', paragraph: 3, text: '三改' }, { action: 'join_paragraph', paragraph: 3 }]);
  op.show(content);
  assert.deepEqual(texts(content), ['一', '二三改']);
  const above = doc('', { text: '标题', style: '1' });
  joinParagraph(above, 2).show(above);
  assert.deepEqual(above.paragraphs, [{ text: '标题', style: '1' }], '前一段是空的就去掉它,样式留这一段的');
});

test('removing a selection keeps what is outside it', () => {
  const content = doc('一二三', '四', '五六七');
  assert.deepEqual(removeText(content, { first: 1, last: 3, start: 1, end: 2, whole: false }).edits, [
    { action: 'set_text', paragraph: 1, text: '一' },
    { action: 'set_text', paragraph: 3, text: '七' },
    { action: 'delete_paragraphs', paragraph: 2, to: 2 },
    { action: 'join_paragraph', paragraph: 3 },
  ]);
  assert.deepEqual(removeText(content, { first: 1, last: 2, start: 0, end: 1, whole: true }).edits, [{ action: 'delete_paragraphs', paragraph: 1, to: 2 }]);
});

test('a format names the selected words, a style the whole paragraphs', () => {
  const content = doc('一二三', '四');
  const target = { paragraph: 1, match: '二', start: 1 };
  assert.deepEqual(formatText(content, target, { action: 'format', bold: true }).edits, [{ action: 'format', bold: true, paragraph: 1, to: 1, match: '二', start: 1 }]);
  assert.deepEqual(formatText(content, target, { action: 'set_style', style: 'heading 1' }).edits, [{ action: 'set_style', style: 'heading 1', paragraph: 1, to: 1 }]);
});

test('an open paragraph follows its text; what was typed never lands on another one', () => {
  const content = doc('一', '二', '三');
  const input = inputFor(content, 2, [1, 1]);
  assert.deepEqual(relocateInput(doc('零', '一', '二', '三'), input, false).paragraph, 3);
  assert.deepEqual(relocateInput(doc('一', '他改的', '三'), input, false).text, '他改的', '还没打字的换成新内容');
  assert.equal(relocateInput(doc('一', '他改的', '三'), input, true), null);
  assert.equal(relocateInput(doc('甲', '乙'), input, false), null);
  assert.equal(relocateInput(doc('一', { text: '二', locked: 'revision' }, '三'), input, false), null, '变得不能改了就关掉');
});

// ---- 与保存的过程连起来 --------------------------------------------------------------

// 磁盘上的文件就是几段文字。elsewhere 是别的程序整份换掉它。
function disk(...start) {
  const file = { lines: start, revision: 1, edits: [], reads: 0 };
  const run = ({ action, paragraph, to = paragraph, after, text }) => {
    if (action === 'set_text') file.lines.splice(paragraph - 1, 1, ...text.split('\n'));
    else if (action === 'insert_paragraphs') file.lines.splice(after, 0, ...text.split('\n'));
    else if (action === 'delete_paragraphs') file.lines.splice(paragraph - 1, to - paragraph + 1);
    else if (action === 'join_paragraph') file.lines.splice(paragraph - 2, 2, file.lines[paragraph - 2] + file.lines[paragraph - 1]);
  };
  const api = {
    documentComments: async () => ({ comments: [], undo: false, redo: false }),
    documentRevision: async () => ({ revision: String(file.revision) }),
    editDocument: async (cwd, path, expected, edits) => {
      if (expected !== String(file.revision)) throw Object.assign(new Error('409'), { status: 409, body: { error: 'file changed' } });
      edits.forEach(run);
      file.edits.push(edits);
      file.revision += 1;
      return { revision: String(file.revision), base: expected, comments_only: false, undo: true, redo: false };
    },
  };
  // 与 openedDocuments.js 的 word 相同,只是不画页面。
  const store = new DocumentStore(api, 'C:/w', 'a.docx', {
    read: async () => { file.reads += 1; return { revision: String(file.revision), lines: [...file.lines], editable: true }; },
    prepare: async ({ lines }) => doc(...lines),
    relocateInput, commit: setText,
    patch: (content, _, op) => { if (op?.show) content.stale = true; return !!op?.show; },
  });
  store.redrawMs = 5;
  file.elsewhere = (...lines) => { file.lines = lines; file.revision += 1; };
  return { file, store };
}
const until = async (done) => { for (let left = 200; left > 0 && !done(); left -= 1) await new Promise((resolve) => { setTimeout(resolve, 5); }); assert.ok(done()); };
const write = (store, paragraph, text) => { store.openInput(inputFor(store.content, paragraph, [0, 0])); store.type(text); };

test('several paragraphs in a row are stored without redrawing in between', async () => {
  const { file, store } = disk('一', '二', '三');
  await store.load();
  write(store, 1, '一改\n加');
  void store.save();
  write(store, 3, '二改'); // 上一次还没存完,编号已经顺延
  await store.save();
  assert.deepEqual([file.lines, texts(store.content), file.reads], [['一改', '加', '二改', '三'], ['一改', '加', '二改', '三'], 1]);
  await until(() => file.reads === 2); // 停下来以后照文件重画一遍
  assert.equal(store.content.stale, undefined);
  store.dispose();
});

test('a change elsewhere moves the edit to where the paragraph is now', async () => {
  const { file, store } = disk('一', '二', '三');
  await store.load();
  write(store, 2, '二改');
  file.elsewhere('零', '一', '二', '三');
  assert.equal(await store.save(), null);
  assert.deepEqual(file.lines, ['零', '一', '二改', '三']);
  store.dispose();
});

// 回归:排着队的第二次修改曾沿用旧编号,写到前面那一段上。
test('queued edits are renumbered too', async () => {
  const { file, store } = disk('一', '二', '三');
  await store.load();
  file.elsewhere('零', '一', '二', '三');
  write(store, 1, '一改');
  void store.save();
  write(store, 3, '三改');
  await store.save();
  assert.deepEqual(file.lines, ['零', '一改', '二', '三改']);
  store.dispose();
});

test('the same paragraph changed on both sides is asked about', async () => {
  const { file, store } = disk('一', '二', '三');
  await store.load();
  for (const [keep, want] of [[false, '他改的'], [true, '我改的']]) {
    write(store, 2, '我改的');
    file.elsewhere('一', '他改的', '三');
    const saving = store.save();
    await until(() => store.conflict);
    assert.deepEqual([store.conflict.place, store.conflict.theirs], ['第 2 段', '他改的']);
    store.conflict.choose(keep);
    await saving;
    assert.deepEqual(file.lines, ['一', want, '三']);
    file.elsewhere('一', '二', '三');
    await store.checkRevision();
  }
  store.dispose();
});

test('text typed into a paragraph that is gone is not written over another one', async () => {
  const { file, store } = disk('一', '二', '三');
  await store.load();
  write(store, 2, '二改');
  file.elsewhere('甲', '乙');
  const saving = store.save();
  await until(() => store.conflict);
  store.conflict.choose(true);
  await saving;
  assert.deepEqual(file.lines, ['甲', '乙', '二改']);
  store.dispose();
});
