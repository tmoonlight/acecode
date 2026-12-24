// Word 预览的缩放算法(docs/documents.md)。真浏览器部分在 web/scripts/test-word-pages.mjs。
import assert from 'node:assert/strict';
import { WORD_ZOOM_LIMITS, fitWordZoom, resizedWordZoom, scrollAround, stepWordZoom, wheelWordZoom, wordInset } from './wordZoom.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}
const near = (actual, expected, message) => assert.ok(Math.abs(actual - expected) < 1e-6, `${message ?? ''} ${actual} != ${expected}`);

// 场景:停在长文档后面,指针不在正中,连续放大再缩小。
// 期望:指针下的那一点始终在原处。回归:以前滚动位置不跟着换算,30 页的文档滚一格就跳走三页。
run('zooming keeps the point under the pointer where it is', () => {
  const size = { width: 854, room: 500 };
  const point = { x: 130, y: 410 };
  let view = { left: 300, top: 21000, zoom: 1 };
  const spot = (at) => [(point.x + at.left - wordInset(size.room, size.width * at.zoom)) / at.zoom, (point.y + at.top) / at.zoom];
  const before = spot(view);
  for (const direction of [1, 1, 1, -1, -1, 1]) {
    const next = stepWordZoom(view.zoom, direction);
    view = { ...scrollAround(view, next, point, size), zoom: next };
    spot(view).forEach((value, index) => near(value, before[index]));
  }
});

// 场景:页面比窗口窄(居中),放大到比窗口宽。
// 期望:换算把居中的留白算进去,指针下的横向位置也不变。
run('the margin of a centred page is taken into account', () => {
  const size = { width: 800, room: 600 };
  const point = { x: 300, y: 100 };
  const { left } = scrollAround({ left: 0, top: 0, zoom: 0.5 }, 1, point, size);
  near(left, 100); // 居中时窗口中点对着页面中点,放大以后仍然是
  assert.equal(wordInset(600, 800), 0); // 放不下时从最左边开始,左半边才滚动得到
});

// 场景:鼠标滚轮一格是 100 左右,触控板双指缩放是一连串很小的数。
// 期望:滚轮一格放大一成;触控板每次只动一点点。回归:以前不看大小,每个事件都是一格,触控板一碰就跳到头。
run('a wheel notch is one step and a pinch is gradual', () => {
  near(wheelWordZoom(1, -100), 1.1);
  near(wheelWordZoom(1, -240), 1.1);
  near(wheelWordZoom(1.1, 100), 1);
  near(wheelWordZoom(1, -2), Math.exp(0.02));
  assert.equal(wheelWordZoom(WORD_ZOOM_LIMITS[1], -100), WORD_ZOOM_LIMITS[1]);
  assert.equal(wheelWordZoom(WORD_ZOOM_LIMITS[0], 100), WORD_ZOOM_LIMITS[0]);
});

// 场景:刚打开,或者窗口改了大小。
// 期望:一整张纸放得下;窗口再窄也不伸到外面(以前最小只到 0.5);量不出大小时返回 0,什么都不做。
run('a whole page fits, however narrow the window is', () => {
  assert.equal(fitWordZoom({ width: 854, height: 591.5 }, { width: 854, height: 1183 }), 0.5);
  assert.equal(fitWordZoom({ width: 256.2, height: 2000 }, { width: 854, height: 1183 }), 0.3);
  assert.equal(fitWordZoom({ width: 9000, height: 9000 }, { width: 854, height: 1183 }), 2);
  assert.equal(fitWordZoom({ width: 0, height: 700 }, { width: 854, height: 1183 }), 0);
});

// 场景:窗口变窄以后再放宽。
// 期望:没自己缩放过的跟着适配;自己缩放过的按宽度的比例变,原来没伸到外面的变窄以后也不会伸到外面,放宽了又回到原来的大小。
run('a zoom of one\'s own follows the width of the window', () => {
  assert.equal(resizedWordZoom({ zoom: 0.8, own: false, room: 700 }, 500, 0.55), 0.55);
  const narrow = resizedWordZoom({ zoom: 0.8, own: true, room: 700 }, 350, 0.3);
  near(narrow, 0.4);
  near(resizedWordZoom({ zoom: narrow, own: true, room: 350 }, 700, 0.6), 0.8);
});
