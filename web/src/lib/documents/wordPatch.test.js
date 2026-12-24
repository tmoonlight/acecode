// Word 预览重画时哪些段落留在原处(docs/documents.md)。与整份重画逐字比对的真浏览器部分是 web/scripts/test-word-redraw.mjs。
import assert from 'node:assert/strict';
import { keepUnits } from './wordPatch.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}
const letters = (text) => [...text].map((char) => (char === '?' ? undefined : char)); // ? 是被动过的
const kept = (before, after) => keepUnits(letters(before), letters(after)).join(' ');

// 场景:改了中间一段,在前面插入两段,删掉一段。
// 期望:没变的全部认得出来,-1 只落在真正变了的地方。
run('unchanged paragraphs are found around an edit, an insertion and a removal', () => {
  assert.equal(kept('abcde', 'abXde'), '0 1 -1 3 4');
  assert.equal(kept('abcde', 'aXYbcde'), '0 -1 -1 1 2 3 4');
  assert.equal(kept('abcde', 'abde'), '0 1 3 4');
  assert.equal(kept('abc', 'abc'), '0 1 2');
});

// 场景:AI 一次改了相隔很远的两处。
// 期望:两处之间的都留着,不是从第一处到最后一处全换。
run('paragraphs between two edits are kept', () => {
  assert.equal(kept('abcdefg', 'aXcdeYg'), '0 -1 2 3 4 -1 6');
});

// 场景:空段落、重复的段落画出来一模一样。
// 期望:按先后配对,旧的每一个最多用一次,次序不会颠倒(颠倒了就要挪动元素,页面会乱)。
run('repeated paragraphs are matched in order and only once', () => {
  assert.equal(kept('a__b__c', 'a__X__c'), '0 1 2 -1 4 5 6');
  for (const [before, after] of [['_a__b_', '__b_a_'], ['aabbaabb', 'abababab'], ['____', '__']]) {
    const used = keepUnits(letters(before), letters(after)).filter((at) => at >= 0);
    assert.deepEqual(used, [...new Set(used)].sort((a, b) => a - b), `${before} -> ${after}`);
  }
});

// 场景:用户在一段里打过字,页面上已经不是刚画好的样子,而新画的一份恰好也没有记录(undefined)。
// 期望:动过的一定换成照文件画的。
run('a paragraph touched since it was drawn is never kept', () => {
  assert.equal(kept('a?c', 'abc'), '0 -1 2');
  assert.equal(kept('?', '?'), '-1');
  assert.equal(kept('x?y?z', 'xAyBz'), '0 -1 2 -1 4');
});

// 场景:几千段的文档整篇都换了。
// 期望:不去细比(两边各两千段要比四百万次),马上返回全换。
run('a completely different long document is not compared piece by piece', () => {
  const many = (name) => Array.from({ length: 2000 }, (_, index) => `${name}${index}`);
  const started = performance.now();
  assert.ok(keepUnits(many('a'), many('b')).every((at) => at === -1));
  assert.ok(performance.now() - started < 200);
});
