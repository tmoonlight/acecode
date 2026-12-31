import assert from 'node:assert/strict';
import { inkShift } from './textInk.js';

function run(name, fn) { fn(); console.log(`[pass] ${name}`); }

// 字宽 30:普通字左右各空 1,全角问号左边空 3、右边空 15,拉丁字母左右各空 1。
const glyphs = { 我: [1, 29, 30], '？': [3, 15, 30], W: [1, 27, 28], '?': [1, 13, 14] };
const measure = (character) => {
  const [from, to, width] = glyphs[character] || [1, 29, 30];
  return { actualBoundingBoxLeft: -from, actualBoundingBoxRight: to, width };
};

// 场景:中文标题以全角问号结尾,右边有大半个字的空白。
// 期望:算出偏左 (15 - 1) / 2 = 7 像素,即 7/30 em。回归:只按文字框居中时,上面的 2027 看着偏右。
run('a trailing full-width mark pulls the visible text to the left', () => {
  assert.equal(inkShift('我们该做什么？', { fontSize: 30, measure }), -7 / 30);
});

// 场景:英文标题两头空白一样;标题带负字距。
// 期望:英文不偏移;字距算在最后一个字后面,-0.6 像素让偏移少 0.3 像素。
run('latin titles stay centred and letter spacing counts once', () => {
  assert.equal(inkShift('What should we do?', { fontSize: 30, measure }), 0);
  assert.ok(Math.abs(inkShift('我们该做什么？', { fontSize: 30, letterSpacing: -0.6, measure }) + 6.7 / 30) < 1e-9);
});

// 场景:标题还没有文字,或字号没量到。
// 期望:不偏移,不产生 NaN(会让整条样式失效)。
run('missing text or size means no shift', () => {
  assert.equal(inkShift('', { fontSize: 30, measure }), 0);
  assert.equal(inkShift('我', { fontSize: NaN, measure }), 0);
});
