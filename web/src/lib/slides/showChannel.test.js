import assert from 'node:assert/strict';
import { AudienceWindow, followShow } from './showChannel.js';

// 浏览器的锁:按申请先后给。delay 模拟另一个页面的申请晚一点才送到。
function lockManager() {
  const queues = new Map();
  const serve = (name) => {
    const queue = queues.get(name);
    if (!queue.length || queue[0].held) return;
    queue[0].held = true;
    Promise.resolve(queue[0].work()).finally(() => { queue.shift(); serve(name); });
  };
  const pageOf = (delay) => ({
    request: (name, ...rest) => new Promise((resolve, reject) => {
      const work = rest.at(-1);
      const signal = rest.length > 1 ? rest[0].signal : null;
      setTimeout(() => {
        if (signal?.aborted) { reject(new Error('aborted')); return; }
        if (!queues.has(name)) queues.set(name, []);
        const item = { work: async () => { await work(); resolve(); } };
        queues.get(name).push(item);
        signal?.addEventListener('abort', () => {
          if (item.held) return;
          queues.set(name, queues.get(name).filter((other) => other !== item));
          reject(new Error('aborted'));
        });
        serve(name);
      }, delay);
    }),
  });
  return pageOf;
}

const page = (locks) => ({ navigator: { locks }, crypto: globalThis.crypto, addEventListener() {}, removeEventListener() {}, close() {}, location: { search: '' } });
const wait = (ms) => new Promise((resolve) => { setTimeout(resolve, ms); });

// 触发场景:机器很忙,观众窗口占锁的申请比它的报到消息晚到。期望:演讲者这边一直算连着,后面翻页照样传过去;
// 观众窗口关掉后才算断开。回归:演讲者先拿到了那把锁,以为对方没了,观众窗口开着却再也不跟着翻页。
{
  const pageOf = lockManager();
  let state = 1;
  const seen = [];
  const presenter = new AudienceWindow({ welcome: { path: 'a.pptx' }, share: () => state, onInput() {}, onChange() {}, win: page(pageOf(0)) });
  const audience = followShow(presenter.id, { onWelcome: (data) => seen.push(data.state), onState: (value) => seen.push(value), win: page(pageOf(120)) });
  await wait(400);
  assert.equal(presenter.connected, true);
  state = 2;
  presenter.update();
  await wait(50);
  assert.deepEqual(seen, [1, 2]);
  audience.stop();
  await wait(50);
  assert.equal(presenter.connected, false);
  presenter.close();
}

// 触发场景:开发模式下组件装上、拆掉、再装上,第一次的锁还没拿到就停了。期望:第二次照样连得上。
{
  const pageOf = lockManager();
  const presenter = new AudienceWindow({ welcome: {}, share: () => 1, onInput() {}, onChange() {}, win: page(pageOf(0)) });
  const locks = pageOf(20);
  followShow(presenter.id, { onWelcome() {}, onState() {}, win: page(locks) }).stop();
  let welcomed = 0;
  const audience = followShow(presenter.id, { onWelcome: () => { welcomed += 1; }, onState() {}, win: page(locks) });
  await wait(300);
  assert.deepEqual([presenter.connected, welcomed], [true, 1]);
  audience.stop();
  presenter.close();
}

console.log('showChannel tests passed');
