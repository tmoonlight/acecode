import test from 'node:test';
import assert from 'node:assert/strict';

import { createPluginIconCache } from './pluginIcon.js';
import { normalizePlugin } from './plugins.js';

function harness(read) {
  const calls = [];
  let made = 0;
  const cache = createPluginIconCache({
    read: (name) => { calls.push(name); return read ? read(name, calls.length) : Promise.resolve(`blob-${name}`); },
    createUrl: (blob) => `blob:${blob}#${++made}`,
  });
  return { cache, calls };
}

// 场景:插件页和设置页先后打开,同一个插件画了几次图标。
// 期望:只取一次图,之后立即拿到同一个地址,页面不会先闪一下插头。
test('同一版本的图标只取一次', async () => {
  const { cache, calls } = harness();
  assert.equal(cache.peek('acedive', 'v1'), '');
  const [a, b] = await Promise.all([cache.load('acedive', 'v1'), cache.load('acedive', 'v1')]);
  assert.equal(a, b);
  assert.equal(cache.peek('acedive', 'v1'), a);
  assert.equal(await cache.load('acedive', 'v1'), a);
  assert.deepEqual(calls, ['acedive']);
});

// 场景:插件更新后图标版本变了。期望:重新取图,旧版本的地址不再给出来。
test('版本变了重新取图', async () => {
  const { cache, calls } = harness();
  const old = await cache.load('acedive', 'v1');
  const next = await cache.load('acedive', 'v2');
  assert.notEqual(old, next);
  assert.equal(cache.peek('acedive', 'v1'), '');
  assert.equal(cache.peek('acedive', 'v2'), next);
  assert.equal(calls.length, 2);
});

test('同名目录包更新后按新包摘要取图，晚到的旧图不会覆盖新图', async () => {
  const calls = [];
  let finish;
  const old = new Promise((resolve) => { finish = resolve; });
  const cache = createPluginIconCache({
    read: (name, key) => { calls.push([name, key]); return key === 'first' ? old : 'new'; },
    createUrl: (value) => `blob:${value}`,
  });
  const pending = cache.load('demo', 'first');
  assert.equal(await cache.load('demo', 'second'), 'blob:new');
  finish('old');
  await pending;
  assert.equal(cache.peek('demo', 'second'), 'blob:new');
  assert.deepEqual(calls, [['demo', 'first'], ['demo', 'second']]);
});

// 场景:插件没有图标,或 daemon 是旧版、报告里没有 icon 字段。期望:不发请求,画插头。
test('没有图标时不发请求', async () => {
  const { cache, calls } = harness();
  assert.equal(await cache.load('fireworks', ''), '');
  assert.equal(await cache.load('', 'v1'), '');
  assert.equal(normalizePlugin({ name: 'fireworks' }).icon, '');
  assert.equal(normalizePlugin({ name: 'acedive', icon: '36970-1' }).icon, '36970-1');
  assert.deepEqual(calls, []);
});

// 场景:第一次打开官方目录,10 个图标都要取,其中一个取不到。
// 期望:同时只取 3 个,给别的请求留出连接;失败的那个不占位置,其余全部取到。
test('同时取图的数量有上限', async () => {
  let active = 0;
  let peak = 0;
  const { cache, calls } = harness(async (name) => {
    active += 1;
    peak = Math.max(peak, active);
    await new Promise((resolve) => setTimeout(resolve, 1));
    active -= 1;
    if (name === 'p1') throw new Error('gone');
    return name;
  });
  const urls = await Promise.all(Array.from({ length: 10 }, (_, i) => cache.load(`p${i}`, 'v1')));
  assert.equal(peak, 3);
  assert.equal(calls.length, 10);
  assert.deepEqual(urls.map((url) => !!url), Array.from({ length: 10 }, (_, i) => i !== 1));
});

// 场景:第一次取图时 daemon 正在重启。期望:这次画插头、不抛错;下次打开页面再取,能成功。
test('取图失败后可以重试', async () => {
  const { cache, calls } = harness((name, n) => (n === 1 ? Promise.reject(new Error('offline')) : Promise.resolve('ok')));
  assert.equal(await cache.load('acedive', 'v1'), '');
  assert.equal(cache.peek('acedive', 'v1'), '');
  assert.equal(await cache.load('acedive', 'v1'), 'blob:ok#1');
  assert.equal(calls.length, 2);
});
