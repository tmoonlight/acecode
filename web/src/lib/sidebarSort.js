// 侧栏「工作区」「任务」两个分区的排序,各自记住自己的方式。
//
// 自动排序只影响显示:调用方手里的列表与服务端保存的顺序始终是手动顺序,
// 所以从「名称」「最近更新」切回「手动排序」时,用户拖出来的顺序原样还在。

import { createDesktopPreferenceStore } from './desktopPreferenceStore.js';
import { sessionDisplayTitle } from './sessionTitle.js';

export const SIDEBAR_SORT_STORAGE_KEY = 'acecode.sidebarSort.v1';
export const SIDEBAR_SORT_OPTIONS = Object.freeze([
  Object.freeze({ value: 'recent', label: '最近更新', icon: 'Clock' }),
  Object.freeze({ value: 'name', label: '名称', icon: 'SortName' }),
  Object.freeze({ value: 'manual', label: '手动排序', icon: 'GripVertical' }),
]);

function isMode(value) {
  return SIDEBAR_SORT_OPTIONS.some((option) => option.value === value);
}

export function validateSidebarSort(value) {
  return isMode(value?.workspaces) && isMode(value?.tasks);
}

export function normalizeSidebarSort(value) {
  return {
    workspaces: isMode(value?.workspaces) ? value.workspaces : 'manual',
    tasks: isMode(value?.tasks) ? value.tasks : 'manual',
  };
}

export function createSidebarSortPreferences({ storage, desktopApi }) {
  return createDesktopPreferenceStore({
    key: SIDEBAR_SORT_STORAGE_KEY,
    storage,
    validate: validateSidebarSort,
    normalize: normalizeSidebarSort,
    read: desktopApi && (() => desktopApi.getSidebarSort()),
    write: desktopApi && ((prefs, options) => desktopApi.setSidebarSort(prefs, options)),
  });
}

// 数字按大小比(项目 2 在项目 10 前),不分大小写,中文按拼音。
const nameCollator = new Intl.Collator('zh-CN', { numeric: true, sensitivity: 'base' });

function rowTime(row) {
  return Date.parse(row?.updated_at || row?.created_at || '') || 0;
}

// 没有更新时间的排最后;相同的保持手动顺序。顺序没变时返回原数组。
export function sortSidebarWorkspaces(workspaces, { mode, updatedAt, sessions = [] } = {}) {
  let compare;
  if (mode === 'name') {
    compare = (a, b) => nameCollator.compare(a.name || a.hash || '', b.name || b.hash || '');
  } else if (mode === 'recent') {
    // 已加载的会话行每 5 秒刷新一次,时间与行上显示的一致。
    const times = new Map(updatedAt);
    for (const session of sessions) {
      const time = rowTime(session);
      if (time > (times.get(session.workspace_hash) || 0)) times.set(session.workspace_hash, time);
    }
    compare = (a, b) => (times.get(b.hash) || 0) - (times.get(a.hash) || 0);
  } else {
    return workspaces;
  }
  const sorted = [...workspaces].sort(compare);
  return sorted.every((workspace, index) => workspace === workspaces[index]) ? workspaces : sorted;
}

function taskTitle(row) {
  return row.sidebar_group
    ? row.sidebar_group_name || row.title || ''
    : sessionDisplayTitle(row, row.name || '');
}

// 分页、定位当前任务和计数都按 sidebar_rank 取顶层行,所以这里改写 rank 而不是另给一份
// 顺序。只排顶层行,定时任务分组里面的顺序不动。
// 任务按页取(sidebarTaskPaging.js):「最近更新」时服务端已经按同一规则排好再切的页,这里
// 只是让本地刚加进来的行归位;「名称」时页面取的是全部任务,顺序完全由这里决定。
export function sortSidebarTasks(sessions, mode) {
  let compare;
  if (mode === 'name') compare = (a, b) => nameCollator.compare(taskTitle(a), taskTitle(b));
  else if (mode === 'recent') compare = (a, b) => rowTime(b) - rowTime(a);
  else return sessions;
  const roots = sessions.filter((session) => !session.sidebar_parent_key)
    .sort((a, b) => compare(a, b) || (a.sidebar_rank ?? 0) - (b.sidebar_rank ?? 0));
  const ranks = new Map(roots.map((session, index) => [session, index]));
  return sessions.map((session) => {
    const rank = ranks.get(session);
    return rank === undefined || rank === session.sidebar_rank ? session : { ...session, sidebar_rank: rank };
  });
}

// 自动排序时,只拒绝顶层任务之间换位置;拖进 / 拖出定时任务分组照常。
export function sidebarTaskDropIsReorder(target, sources) {
  return !target.parent && target.placement !== 'inside'
    && sources.every((session) => !session.sidebar_parent_key);
}

// 各工作区的最后更新时间:Map<hash, 毫秒>。折叠的工作区没有会话行,只能靠它。
export function createWorkspaceActivity(cached) {
  return new Map(Object.entries(cached || {}).filter(([, time]) => Number.isFinite(time) && time > 0));
}

// 订阅工作区状态时 daemon 推的快照覆盖全部未归档主任务,以它为准。
export function applyWorkspaceSnapshot(activity, message = {}) {
  const payload = message.payload || {};
  const hash = String(payload.workspace_hash || message.workspace_hash || '');
  if (message.type !== 'session_status_snapshot' || !hash) return activity;
  const latest = (Array.isArray(payload.sessions) ? payload.sessions : [])
    .filter((item) => !item?.parent_session_id)
    .reduce((time, item) => Math.max(time, rowTime(item)), 0);
  const next = new Map(activity);
  if (latest) next.set(hash, latest);
  else next.delete(hash);
  return next;
}

// 快照只推一次,之后的变化来自工作区列表里的 active_updated_at(daemon 内存里的会话)。
// 不用 session_status 消息:没有页面订阅的会话(定时任务、消息通道)不推,而它的
// timestamp_ms 在标记已读 / 未读时也会变。
export function noteActiveWorkspaces(activity, workspaces) {
  const next = new Map(activity);
  for (const workspace of workspaces) {
    const time = Date.parse(workspace.active_updated_at || '') || 0;
    if (time > (next.get(workspace.hash) || 0)) next.set(workspace.hash, time);
  }
  return next;
}
