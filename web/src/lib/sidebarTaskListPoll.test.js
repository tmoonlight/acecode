import assert from 'node:assert/strict';
import { createSidebarTaskListPoll, TASK_LIST_UNCHANGED_LIMIT } from './sidebarTaskListPoll.js';

function test(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const OPTIONS = { limit: 0, expanded: ['loop:daily'], reveal: undefined };

// 场景:刚打开界面,还没有任何一份任务列表用到界面上。
// 期望:定时刷新也不带指纹(没有东西可比),参数原样返回。
test('nothing applied yet: a polled request carries no fingerprint', () => {
  const poll = createSidebarTaskListPoll();
  assert.equal(poll.requestOptions(OPTIONS, { polled: true }), OPTIONS);
});

// 场景:一份带指纹的完整结果已经用到界面上,之后是定时刷新、用户操作后的刷新、
// 以及参数变了(多展开一个分组、要定位某个任务)的定时刷新。
// 期望:只有「定时刷新 + 参数与上次相同」带指纹;其余都取完整结果。
test('only a polled request with the same options carries the applied fingerprint', () => {
  const poll = createSidebarTaskListPoll();
  poll.noteApplied(OPTIONS, { sessions: [], revision: 'abc' });
  assert.deepEqual(poll.requestOptions({ ...OPTIONS }, { polled: true }), { ...OPTIONS, ifRevision: 'abc' });
  assert.equal(poll.requestOptions(OPTIONS).ifRevision, undefined);
  assert.equal(poll.requestOptions(OPTIONS, { polled: false }).ifRevision, undefined);
  assert.equal(poll.requestOptions({ ...OPTIONS, expanded: [] }, { polled: true }).ifRevision, undefined);
  assert.equal(poll.requestOptions({ ...OPTIONS, reveal: 'task-9' }, { polled: true }).ifRevision, undefined);
  assert.equal(poll.requestOptions({ ...OPTIONS, limit: 10 }, { polled: true }).ifRevision, undefined);
  // 换了排序方式(服务端按「最近更新」排了再切页)也是另一份结果。
  assert.equal(poll.requestOptions({ ...OPTIONS, sort: 'recent' }, { polled: true }).ifRevision, undefined);
});

// 场景:任务列表被拖动 / 归档 / 定位这些途径整页替换过;或者服务端是旧版本,
// 结果里没有指纹(也可能直接是数组)。
// 期望:作废之后的定时刷新取完整结果;没有指纹的结果不留下可比的对象。
test('invalidate and fingerprint-less answers leave nothing to compare with', () => {
  const poll = createSidebarTaskListPoll();
  poll.noteApplied(OPTIONS, { sessions: [], revision: 'abc' });
  poll.invalidate();
  assert.equal(poll.requestOptions(OPTIONS, { polled: true }).ifRevision, undefined);

  poll.noteApplied(OPTIONS, { sessions: [], revision: 'abc' });
  poll.noteApplied(OPTIONS, { sessions: [] });
  assert.equal(poll.requestOptions(OPTIONS, { polled: true }).ifRevision, undefined);
  poll.noteApplied(OPTIONS, []);
  assert.equal(poll.requestOptions(OPTIONS, { polled: true }).ifRevision, undefined);
});

// 场景:服务端的各种答复。
// 期望:只有 { unchanged: true } 算「没变」;完整结果、旧版本的数组、请求失败的
// null 都不算。
test('only an explicit unchanged answer counts as unchanged', () => {
  const poll = createSidebarTaskListPoll();
  assert.equal(poll.consumeUnchanged({ unchanged: true, revision: 'abc' }), true);
  assert.equal(poll.consumeUnchanged({ sessions: [], revision: 'abc' }), false);
  assert.equal(poll.consumeUnchanged([]), false);
  assert.equal(poll.consumeUnchanged(null), false);
});

// 场景:服务端连续答「没变」。期间界面上可能有没送到服务端的先行改动(标记已读时
// 连接正好断了),服务端的内容确实没变,但界面已经和它不一样。
// 期望:连续「没变」满一分钟(11 次)后,下一次定时刷新不带指纹、取完整结果来对齐;
// 完整结果用到界面上之后重新开始计数。
test('after a minute of unchanged answers the next poll asks for the full list', () => {
  const poll = createSidebarTaskListPoll();
  poll.noteApplied(OPTIONS, { sessions: [], revision: 'abc' });
  for (let count = 0; count < TASK_LIST_UNCHANGED_LIMIT; count += 1) {
    assert.equal(poll.requestOptions(OPTIONS, { polled: true }).ifRevision, 'abc', `poll ${count + 1}`);
    assert.equal(poll.consumeUnchanged({ unchanged: true, revision: 'abc' }), true);
  }
  assert.equal(poll.requestOptions(OPTIONS, { polled: true }).ifRevision, undefined);
  poll.noteApplied(OPTIONS, { sessions: [], revision: 'abc' });
  assert.equal(poll.requestOptions(OPTIONS, { polled: true }).ifRevision, 'abc');
});
