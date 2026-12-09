// 右侧面板的页签拖到窗口外松手 = 把整个面板拉出成独立窗口(previewTabDetach.js)。
import assert from 'node:assert/strict';
import {
  PREVIEW_TAB_DETACH_MARGIN_PX,
  detachedPanelWindowPosition,
  pointerOutsideWindow,
} from './previewTabDetach.js';

function test(name, fn) {
  try { fn(); console.log('ok -', name); }
  catch (error) { console.error('not ok -', name); throw error; }
}

const VIEWPORT = { width: 1200, height: 800 };

// 场景:用户按住页签在页面里拖来拖去排序,或者往最右排时多拖出了窗口边几个像素。
// 期望:都不算拖到窗口外(松手仍是排序);贴边的余量就是 PREVIEW_TAB_DETACH_MARGIN_PX,
// 用来吃掉排序时的手抖(Windows 窗口四周本来就有一圈约 8px 看不见的缩放边)。
test('页面里和贴着窗口边松手不算拖到窗口外', () => {
  assert.equal(pointerOutsideWindow({ clientX: 600, clientY: 20 }, VIEWPORT), false);
  assert.equal(pointerOutsideWindow({ clientX: 0, clientY: 0 }, VIEWPORT), false);
  assert.equal(pointerOutsideWindow({ clientX: 1200 + PREVIEW_TAB_DETACH_MARGIN_PX, clientY: 20 }, VIEWPORT), false);
  assert.equal(pointerOutsideWindow({ clientX: 900, clientY: -PREVIEW_TAB_DETACH_MARGIN_PX }, VIEWPORT), false);
});

// 场景:用户把页签拖过窗口的右边、上边、下边或左边(右侧面板贴着窗口右边,往右拖最常见)。
// 期望:四个方向越过余量都算到了窗口外。
test('越过窗口任意一边都算到了窗口外', () => {
  const beyond = PREVIEW_TAB_DETACH_MARGIN_PX + 1;
  assert.equal(pointerOutsideWindow({ clientX: 1200 + beyond, clientY: 20 }, VIEWPORT), true);
  assert.equal(pointerOutsideWindow({ clientX: -beyond, clientY: 20 }, VIEWPORT), true);
  assert.equal(pointerOutsideWindow({ clientX: 900, clientY: -beyond }, VIEWPORT), true);
  assert.equal(pointerOutsideWindow({ clientX: 900, clientY: 800 + beyond }, VIEWPORT), true);
  // 余量可以改小到 0:越出一个像素就算。
  assert.equal(pointerOutsideWindow({ clientX: 1201, clientY: 20 }, VIEWPORT, 0), true);
});

// 场景:事件或页面尺寸拿不到数值(合成事件缺字段、页面还没布局出尺寸)。
// 期望:一律不算窗口外,宁可退回排序,也不能误开一个窗口。
test('坐标或尺寸不全时不算窗口外', () => {
  assert.equal(pointerOutsideWindow({ clientX: 5000 }, VIEWPORT), false);
  assert.equal(pointerOutsideWindow({ clientX: 5000, clientY: 'x' }, VIEWPORT), false);
  assert.equal(pointerOutsideWindow({ clientX: 5000, clientY: 0 }, { width: 0, height: 0 }), false);
  assert.equal(pointerOutsideWindow(null, VIEWPORT), false);
  assert.equal(pointerOutsideWindow({ clientX: 5000, clientY: 0 }, null), false);
});

// 场景:松手时指针在屏幕 (1500, 300),按下时指针在页签里距左上角 (30, 12)。
// 期望:新窗口左上角放在 (1470, 288),拉出去的面板页签栏正好在指针下面;
// 副屏在主屏左边 / 上边时屏幕坐标是负数,照样换算(由桌面壳收进那块屏幕的工作区)。
test('新窗口按松手位置摆放,页签留在指针下', () => {
  assert.deepEqual(
    detachedPanelWindowPosition({ screenX: 1500, screenY: 300 }, { offsetX: 30, offsetY: 12 }),
    { left: 1470, top: 288 },
  );
  assert.deepEqual(
    detachedPanelWindowPosition({ screenX: -900.6, screenY: -40.2 }, { offsetX: 20.4, offsetY: 10 }),
    { left: -921, top: -50 },
  );
});

// 场景:拿不到屏幕坐标(比如合成事件),或按下位置异常(负数、缺字段)。
// 期望:没有屏幕坐标时返回 null,由浏览器 / 桌面壳按平时的规则摆放;按下位置异常时当作 0。
test('拿不到屏幕坐标时不指定位置', () => {
  assert.equal(detachedPanelWindowPosition({ clientX: 10, clientY: 10 }, { offsetX: 1, offsetY: 1 }), null);
  assert.equal(detachedPanelWindowPosition(null, null), null);
  assert.deepEqual(
    detachedPanelWindowPosition({ screenX: 100, screenY: 50 }, { offsetX: -5 }),
    { left: 100, top: 50 },
  );
});
