// 侧栏「任务」分区(无工作区会话)按页取:一次只取看得见的那几行。
//
// 原来这个分区每次取全部任务(任务上千时一份几 MB),分页、定位、未读点、计数都靠
// 手里的全量列表在页面上算。现在和工作区一样按「展开显示」的行数取;页面不再有的
// 东西改由服务端给:
//   - 一共多少个任务:响应的 total;
//   - 排在这一页后面的任务里哪些未读、哪些在运行:响应的 overflow(只有状态和位置,
//     没有标题)。无工作区会话没有工作区那样的状态推送,页外任务的状态只有这一个来源;
//   - 「最近更新」的顺序:服务端先排序再切页(sort=recent)。
//
// 「名称」排序是例外,仍然取全部:页面按拼音排中文标题(Intl.Collator),服务端排不出
// 一样的顺序,切出来的第一页会对不上。

import { SIDEBAR_SESSION_COLLAPSE_LIMIT } from './sidebarSessions.js';
import { sidebarNodeKey } from './sidebarSessionTree.js';
import { sidebarWorkspaceSessionListQuery } from './sidebarWorkspaceSessions.js';

// 取任务列表时的 limit;0 = 取全部。
export function sidebarTaskListLimit({ sort, visibleCount, pinnedIds } = {}) {
  if (sort === 'name') return 0;
  return sidebarWorkspaceSessionListQuery({ visibleCount, pinnedIds }).limit;
}

// 交给服务端的排序方式;手动顺序是默认值,不用带。
export function sidebarTaskListSort(sort) {
  return sort === 'recent' ? 'recent' : undefined;
}

// 一份结果里的页外任务。取全部的那种结果不该有,有也不用(每个任务都已经有行了)。
export function sidebarTaskOverflow(page, request = {}) {
  if (!(Number(request.limit) > 0)) return [];
  return Array.isArray(page?.overflow) ? page.overflow.filter((row) => row && row.id) : [];
}

// 未读定位要走的顶层任务:已加载的在前(它们是列表最前面连续的一段),页外的按位置接在后面。
// 没有页外任务时返回原数组。
export function sidebarTaskRootsWithOverflow(roots = [], overflow = []) {
  if (!overflow.length) return roots;
  const loaded = new Set(roots.map(sidebarNodeKey));
  const extra = overflow.filter((row) => !loaded.has(sidebarNodeKey(row)))
    .sort((a, b) => (Number(a.sidebar_rank) || 0) - (Number(b.sidebar_rank) || 0));
  return extra.length ? [...roots, ...extra] : roots;
}

// 分区标题上的任务个数。没取全时以服务端的 total 为准;刚在本地加进来、服务端的
// 结果还没回来的行也要算上,所以不小于已加载的行数(否则新建第一个任务时分区不显示)。
export function sidebarTaskSectionCount({ loaded = 0, total, fullyLoaded = false } = {}) {
  const known = Number(total);
  if (fullyLoaded || !Number.isFinite(known)) return loaded;
  return Math.max(Math.floor(known), loaded);
}

// 要看到排在第 rank 位(从 0 数)的任务,列表得展开到多少行。
export function sidebarTaskRankLimit(rank, batch = SIDEBAR_SESSION_COLLAPSE_LIMIT) {
  const position = Number.isFinite(Number(rank)) ? Math.max(0, Math.floor(Number(rank))) : 0;
  return (Math.floor(position / batch) + 1) * batch;
}

// 页外正在内存里的任务:它们的实时连接要留着,和有行的活跃任务一样。
export function sidebarTaskOverflowLiveIds(overflow = []) {
  return overflow.filter((row) => row.active && row.id && !row.sidebar_group).map((row) => row.id);
}
