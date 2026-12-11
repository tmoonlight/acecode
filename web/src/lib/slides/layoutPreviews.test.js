// 版式示意图:后台给的占位符位置换成百分比,按文件版本缓存。
import assert from 'node:assert/strict';
import { boxesOf, boxStyle, loadLayoutBoxes } from './layoutPreviews.js';

async function run(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

// 场景:16:9 页面上的标题框,以及一个伸出页面右下角的框。
// 期望:换成占页面的百分比;伸出去的部分截掉,示意图里不画到卡片外面。
await run('boxes become percentages of the slide and stay inside it', () => {
  const width = 12192000;
  const height = 6858000;
  assert.deepEqual(boxStyle({ x: width / 4, y: height / 10, width: width / 2, height: height / 5 }, width, height),
    { left: '25%', top: '10%', width: '50%', height: '20%' });
  assert.deepEqual(boxStyle({ x: width * 0.9, y: height * 0.8, width: width / 2, height: height / 2 }, width, height),
    { left: '90%', top: '80%', width: '10%', height: '20%' });
});

// 场景:同一版本打开两次版式选择,文件版本变了再打开;后台给的部件名不带开头的斜杠、引擎给的带。
// 期望:同一版本只问后台一次,版本变了重新问;两种写法的部件名都对得上;问不到时当作没有位置,只显示名字。
await run('positions are asked once per file version and matched by part name', async () => {
  const asked = [];
  const store = {
    cwd: 'w', path: 'a.pptx', revision: 'r1',
    api: { slidesLayouts: async (cwd, path) => { asked.push([cwd, path]); return { layouts: [{ part: 'ppt/slideLayouts/slideLayout1.xml', boxes: [{ x: 1 }] }] }; } },
  };
  const first = await loadLayoutBoxes(store);
  await loadLayoutBoxes(store);
  assert.equal(asked.length, 1);
  assert.deepEqual(boxesOf(first, '/ppt/slideLayouts/slideLayout1.xml'), [{ x: 1 }]);
  assert.deepEqual(boxesOf(first, 'ppt/slideLayouts/slideLayout9.xml'), []);
  store.revision = 'r2';
  await loadLayoutBoxes(store);
  assert.equal(asked.length, 2);
  store.revision = 'r3';
  store.api.slidesLayouts = async () => { throw new Error('offline'); };
  assert.equal((await loadLayoutBoxes(store)).size, 0);
});
