import assert from 'node:assert/strict';
import { nextUnreadTask } from './sidebarSessionTree.js';
import {
  sidebarTaskListLimit,
  sidebarTaskListSort,
  sidebarTaskOverflow,
  sidebarTaskOverflowLiveIds,
  sidebarTaskRankLimit,
  sidebarTaskRootsWithOverflow,
  sidebarTaskSectionCount,
} from './sidebarTaskPaging.js';

function test(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

// 场景:「任务」分区在三种排序方式下取列表:手动(默认折叠 5 行、展开到 15 行、另有 2 个
// 置顶任务)、最近更新、名称。
// 期望:手动和最近更新只取展开显示的行数(置顶的任务不占这几行,所以多取置顶的个数),
// 最近更新另外把排序方式交给服务端;名称排序取全部(limit 0)—— 中文标题按拼音排只能
// 在页面上做,服务端切不出同样顺序的第一页。
test('the task list is requested one displayed batch at a time, except in name order', () => {
  assert.equal(sidebarTaskListLimit({ sort: 'manual' }), 5);
  assert.equal(sidebarTaskListLimit({ sort: 'manual', visibleCount: 15, pinnedIds: ['a', 'b'] }), 17);
  assert.equal(sidebarTaskListLimit({ sort: 'recent', visibleCount: 10 }), 10);
  assert.equal(sidebarTaskListLimit({ sort: 'name', visibleCount: 10, pinnedIds: ['a'] }), 0);
  assert.equal(sidebarTaskListLimit(), 5);
  assert.equal(sidebarTaskListSort('recent'), 'recent');
  assert.equal(sidebarTaskListSort('manual'), undefined);
  assert.equal(sidebarTaskListSort('name'), undefined, 'name order is applied by the page');
});

// 场景:一份按页取的结果带着页外任务(overflow);一份取全部的结果;一份旧服务端的结果
// (没有这个字段);还有一份夹了坏条目的结果。
// 期望:只有按页取的结果里的页外任务才用;取全部时每个任务都已经有行,不用;没有这个
// 字段当作没有页外任务;没有 id 的条目丢掉。
test('tasks beyond the page are taken only from a paged answer', () => {
  const overflow = [{ id: 'task-9', sidebar_rank: 9 }, null, { sidebar_rank: 12 }];
  assert.deepEqual(sidebarTaskOverflow({ overflow }, { limit: 5 }), [{ id: 'task-9', sidebar_rank: 9 }]);
  assert.deepEqual(sidebarTaskOverflow({ overflow }, { limit: 0 }), []);
  assert.deepEqual(sidebarTaskOverflow({ overflow }), []);
  assert.deepEqual(sidebarTaskOverflow({}, { limit: 5 }), []);
  assert.deepEqual(sidebarTaskOverflow(null, { limit: 5 }), []);
});

// 场景:已加载 5 个任务(都已读),服务端另外报告页外有两个未读任务(排第 40 和第 12 位)
// 和一个未读的定时任务分组(排第 20 位,只带未读的那次运行);其中排第 12 位的那个刚好
// 在这一轮也被加载进来了(展开显示后两份数据短暂重叠)。
// 期望:未读定位按列表顺序走:先已加载的,再按位置走页外的(12 那个只算一次,用已加载的
// 那一行);点一次到第 20 位的分组,再点到第 40 位,再点回到开头;没有页外任务时原样返回
// 已加载的数组(不制造新数组,免得界面跟着重算)。
test('unread navigation walks loaded tasks first and then the ones beyond the page by position', () => {
  const loaded = [0, 1, 2, 3, 12].map((rank) => ({
    id: `task-${rank}`, sidebar_key: `session:task-${rank}`, sidebar_rank: rank, attention_state: 'read',
  }));
  assert.equal(sidebarTaskRootsWithOverflow(loaded, []), loaded);
  const overflow = [
    { id: 'task-40', sidebar_key: 'session:task-40', sidebar_rank: 40, attention_state: 'unread' },
    { id: 'task-12', sidebar_key: 'session:task-12', sidebar_rank: 12, attention_state: 'unread' },
    { id: 'sidebar-group:loop:nightly', sidebar_key: 'loop:nightly', sidebar_rank: 20, sidebar_group: true,
      sidebar_members: [{ id: 'run-7', attention_state: 'unread' }] },
  ];
  const roots = sidebarTaskRootsWithOverflow(loaded, overflow);
  assert.deepEqual(roots.map((root) => root.sidebar_key),
    ['session:task-0', 'session:task-1', 'session:task-2', 'session:task-3', 'session:task-12', 'loop:nightly', 'session:task-40']);
  assert.equal(roots[4], loaded[4], 'a task that is already a row is not duplicated');
  const first = nextUnreadTask(roots, null);
  assert.equal(first.sessionId, 'run-7');
  assert.equal(first.root.sidebar_rank, 20);
  const second = nextUnreadTask(roots, null, 'run-7');
  assert.equal(second.sessionId, 'task-40');
  assert.equal(nextUnreadTask(roots, null, 'task-40').sessionId, 'run-7', 'wraps around');
});

// 场景:分区标题上的任务个数。服务端说一共 3000 个而手里只加载了 5 行;用户刚新建了第
// 一个任务(本地先加了一行,服务端的结果还没回来,上一次的总数是 0);列表已经取全(名称
// 排序,或任务本来就没几个)时用户归档了一个;还没取到过任何结果。
// 期望:没取全时用服务端的总数,但不小于已加载的行数(否则新建第一个任务时个数是 0,
// 整个分区不显示);取全了就数手里的行(本地的增删立刻反映);没有总数时数手里的行。
test('the section count comes from the server total until every task is loaded', () => {
  assert.equal(sidebarTaskSectionCount({ loaded: 5, total: 3000 }), 3000);
  assert.equal(sidebarTaskSectionCount({ loaded: 1, total: 0 }), 1);
  assert.equal(sidebarTaskSectionCount({ loaded: 7, total: 8, fullyLoaded: true }), 7);
  assert.equal(sidebarTaskSectionCount({ loaded: 3 }), 3);
  assert.equal(sidebarTaskSectionCount(), 0);
});

// 场景:未读定位要跳到一个还没加载的任务,它排在第 0、4、5、37 位(从 0 数);
// 位置缺失或不是数字。
// 期望:列表每次展开 5 行,要展开到刚好包含它的那一批:5、5、10、40;位置不明按第一批算。
test('revealing a task beyond the page expands to the batch that contains it', () => {
  assert.equal(sidebarTaskRankLimit(0), 5);
  assert.equal(sidebarTaskRankLimit(4), 5);
  assert.equal(sidebarTaskRankLimit(5), 10);
  assert.equal(sidebarTaskRankLimit(37), 40);
  assert.equal(sidebarTaskRankLimit(undefined), 5);
  assert.equal(sidebarTaskRankLimit('x'), 5);
});

// 场景:页外任务里有一个正在运行的普通任务、一个只是未读的任务、一个未读的分组。
// 期望:只有正在运行的普通任务要保持实时连接;分组行不是会话,未读但没在运行的不需要。
test('only running tasks beyond the page keep a live connection', () => {
  assert.deepEqual(sidebarTaskOverflowLiveIds([
    { id: 'task-live', active: true },
    { id: 'task-unread', active: false, attention_state: 'unread' },
    { id: 'sidebar-group:loop:nightly', sidebar_group: true, active: false },
  ]), ['task-live']);
  assert.deepEqual(sidebarTaskOverflowLiveIds(), []);
});
