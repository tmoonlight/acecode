import assert from 'node:assert/strict';
import test from 'node:test';
import { SIDEBAR_REVEAL_ID, afterSidebarReveals, settleSidebarReveals } from './sidebarReveal.js';

function fakeReveal(id = SIDEBAR_REVEAL_ID) {
  let resolve;
  const animation = {
    id, playState: 'running', settled: false,
    finished: new Promise((done) => { resolve = done; }),
    finish() { this.playState = 'finished'; resolve(); },
    onfinish() { animation.settled = true; },
  };
  return animation;
}
const rootOf = (animations) => ({ getAnimations: () => animations });

// 触发场景:点开一个分组,选中的会话在里面,列表还在展开就要滚动定位。
// 期望行为:没有过渡时立即定位;有过渡时等它放完再定位,别的动画(转圈)不用等。
test('定位等侧栏过渡放完', async () => {
  const calls = [];
  afterSidebarReveals(rootOf([fakeReveal('spinner')]), () => calls.push('now'));
  assert.deepEqual(calls, ['now']);
  const reveal = fakeReveal();
  afterSidebarReveals(rootOf([reveal]), () => calls.push('later'));
  await new Promise((done) => setTimeout(done, 5));
  assert.deepEqual(calls, ['now']);
  reveal.finish();
  await new Promise((done) => setTimeout(done, 5));
  assert.deepEqual(calls, ['now', 'later']);
});

// 触发场景:「任务」分区收着时点未读圆点,分区展开途中又取回几十行。
// 期望行为:先当场收尾再滚动。
// 回归:只调 finish() 时高度要到下一帧才放开,第 98 行滚不到可见范围。
test('定位未读任务时当场收尾过渡', async () => {
  const reveal = fakeReveal();
  let settledAtScroll = null;
  settleSidebarReveals(rootOf([reveal]), () => { settledAtScroll = reveal.settled; });
  assert.equal(settledAtScroll, null);
  await Promise.resolve();
  assert.equal(settledAtScroll, true);
});
