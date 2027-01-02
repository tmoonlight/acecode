import assert from 'node:assert/strict';
import { createWheelStepper, swipeIntent, swipeOffset, swipeStep } from './imageLightboxSwipe.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const both = { canPrevious: true, canNext: true };

// 触发场景:在图片上按下后手抖几个像素就松开;竖着拖;横着拖。
// 期望行为:手抖仍算点击,竖着拖不归换图管,横着拖才开始滑。
run('a press only becomes a swipe once it clearly moves sideways', () => {
  assert.equal(swipeIntent(3, 2), 'pending');
  assert.equal(swipeIntent(4, 20), 'ignore');
  assert.equal(swipeIntent(-20, 4), 'swipe');
});

// 触发场景:在 1000 像素宽的大图层里,慢慢拖、短促一甩、拖到一半往回甩,再到头以后继续拖。
// 期望行为:拖过宽度的 18% 或顺着方向甩够快才换;往回甩不换;到头不换,图片也只跟着走四分之一。
run('release switches only when far or fast enough and something is there', () => {
  assert.equal(swipeStep(-120, { width: 1000, ...both }), 0);
  assert.equal(swipeStep(-200, { width: 1000, ...both }), 1);
  assert.equal(swipeStep(200, { width: 1000, ...both }), -1);
  assert.equal(swipeStep(-40, { width: 1000, speed: -0.9, ...both }), 1);
  assert.equal(swipeStep(-40, { width: 1000, speed: 0.9, ...both }), 0);
  assert.equal(swipeStep(-400, { width: 1000, canPrevious: true, canNext: false }), 0);
  assert.equal(swipeStep(400, { width: 1000, canPrevious: false, canNext: true }), 0);
  assert.equal(swipeOffset(-100, both), -100);
  assert.equal(swipeOffset(-100, { canPrevious: true, canNext: false }), -25);
});

// 触发场景:触控板两指横滑一次,松手后惯性还在持续发事件;停顿后再滑一次。带刻度的横向滚轮按行发事件。
// 期望行为:一次手势只换一张,惯性不会连着翻;停顿之后算新的一次。
run('one trackpad gesture moves one picture however long it coasts', () => {
  const wheel = createWheelStepper();
  const steps = [];
  for (let time = 0; time < 900; time += 15) steps.push(wheel({ deltaX: 12, timeStamp: time }));
  assert.equal(steps.reduce((sum, value) => sum + value, 0), 1);
  const back = [];
  for (let time = 1200; time < 1500; time += 15) back.push(wheel({ deltaX: -12, timeStamp: time }));
  assert.equal(back.reduce((sum, value) => sum + value, 0), -1);
  assert.equal(createWheelStepper()({ deltaX: 3, deltaMode: 1, timeStamp: 0 }), 1);
});
