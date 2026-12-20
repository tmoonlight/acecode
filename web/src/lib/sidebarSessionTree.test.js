import assert from 'node:assert/strict';
import { sidebarSessionProjection, sidebarSessionRevealLimit } from './sidebarSessions.js';
import { normalizeWorkspaceSessionListResponse } from './sidebarWorkspaceSessions.js';
import { applySidebarSessionStatuses, mergeSidebarSessionStatuses, nextUnreadTask, sidebarParentContains, sidebarParentOpenTarget, sidebarSessionRoots, sidebarSessionStatusRows, sidebarTreeDropTarget, sidebarTreeRowClick, validSidebarTreeDrop } from './sidebarSessionTree.js';
import { applyStatusUpdate } from './sessionStatus.js';

const group = { id: 'new', workspace_hash: 'w', sidebar_key: 'loop:daily', sidebar_rank: 0, sidebar_child_count: 12 };
const history = Array.from({ length: 12 }, (_, i) => ({
  id: `old-${i}`, workspace_hash: 'w', sidebar_key: `session:old-${i}`,
  sidebar_parent_key: 'loop:daily', sidebar_rank: i,
}));
const ordinary = Array.from({ length: 6 }, (_, i) => ({ id: `n-${i}`, sidebar_rank: i + 1 }));
const rows = [group, ...history, ...ordinary];
const projection = sidebarSessionProjection(rows);
assert.equal(projection.visibleSessions.length, 5);
assert.equal(projection.visibleSessions[0].sidebar_children.length, 12);
assert.equal(projection.hiddenCount, 2);
assert.equal(sidebarSessionRoots(rows).length, 7);
assert.equal(sidebarSessionRevealLimit(rows, { sessionId: 'old-11', workspaceHash: 'w' }), 5);
const page = normalizeWorkspaceSessionListResponse({ sessions: rows, sidebar_tree: true, total: 7, visible_roots: 5, has_more: true });
assert.equal(page.total, 7);
assert.equal(page.visibleRoots, 5);

const parent = { key: 'loop:parent', parent: '', scheduled: true, childCount: 1, left: 10, top: 0, bottom: 40 };
const child = { key: 'session:child', parent: parent.key, scheduled: true, childCount: 0, left: 35, top: 40, bottom: 80 };
const other = { key: 'session:other', parent: '', scheduled: false, childCount: 0, left: 10, top: 80, bottom: 120 };
const single = { key: 'loop:single', parent: '', scheduled: true, childCount: 0, left: 10, top: 120, bottom: 160 };
const targets = [parent, child, other, single];
assert.equal(validSidebarTreeDrop(parent, other, 'inside'), false);
assert.equal(validSidebarTreeDrop(parent, single, 'inside'), false);
assert.equal(validSidebarTreeDrop(other, child, 'inside'), false);
assert.equal(validSidebarTreeDrop(parent, child, 'before', parent), false);
assert.equal(validSidebarTreeDrop(parent, other, 'before'), true);
assert.equal(validSidebarTreeDrop(child, other, 'inside'), false);
assert.equal(validSidebarTreeDrop(single, other, 'inside'), false);
assert.equal(validSidebarTreeDrop(child, single, 'inside'), true);
assert.equal(validSidebarTreeDrop(other, single, 'inside'), true);
assert.equal(validSidebarTreeDrop(other, { ...child, parent: '' }, 'inside'), true);
assert.equal(validSidebarTreeDrop(other, child, 'before', parent), true);
assert.equal(validSidebarTreeDrop(other, child, 'before', { ...parent, scheduled: false }), false);
assert.equal(validSidebarTreeDrop(other, child, 'before'), false);
assert.equal(validSidebarTreeDrop(child, parent, 'after'), true);
assert.equal(validSidebarTreeDrop(child, child, 'after'), false);
assert.equal(validSidebarTreeDrop(single, parent, 'inside'), true);
assert.deepEqual(sidebarTreeDropTarget(targets, child, 20, 60), { ...parent, placement: 'after' });
assert.equal(sidebarTreeDropTarget(targets, child, 60, 100), null);
assert.deepEqual(sidebarTreeDropTarget(targets, child, 60, 82), { ...other, placement: 'before' });
assert.deepEqual(sidebarTreeDropTarget(targets, child, 60, 140), { ...single, placement: 'inside' });
assert.deepEqual(sidebarTreeDropTarget(targets, other, 60, 42), { ...child, placement: 'before' });
assert.equal(sidebarTreeDropTarget(targets, parent, 60, 140), null);
assert.equal(validSidebarTreeDrop({ ...single, group: true }, parent, 'inside'), false);

const taskGroup = {
  id: 'sidebar-group:loop:daily', sidebar_group: true, sidebar_group_name: 'Daily task',
  sidebar_key: 'loop:daily', busy: false, status: 'idle',
  sidebar_members: [
    { id: 'older', attention_state: 'unread', busy: false },
    { id: 'latest', attention_state: 'in_progress', busy: true },
  ],
};
let status = applySidebarSessionStatuses(new Map(), [taskGroup]);
assert.equal(status.has(taskGroup.id), false, 'group headers are not real session status owners');
assert.equal(sidebarSessionStatusRows([taskGroup, { id: 'latest', attention_state: 'in_progress', busy: true }]).length, 2);
let aggregate = mergeSidebarSessionStatuses([taskGroup], status)[0];
assert.equal(aggregate.attention_state, 'unread');
assert.equal(aggregate.busy, false);
status = applyStatusUpdate(status, { id: 'older', state: 'read' });
aggregate = mergeSidebarSessionStatuses([taskGroup], status)[0];
assert.equal(aggregate.attention_state, 'read', 'running children do not make their parent spin or turn green');
assert.equal(aggregate.status, 'idle');
status = applyStatusUpdate(status, { id: 'latest', state: 'unread' });
assert.equal(mergeSidebarSessionStatuses([taskGroup], status)[0].attention_state, 'unread', 'collapsed groups update directly from member events');
status = applyStatusUpdate(status, { id: 'latest', state: 'read' });
assert.equal(mergeSidebarSessionStatuses([taskGroup], status)[0].attention_state, 'read');
// 场景:点击折叠的定时任务分组头。期望:展开,并打开服务端给的最新一次执行(完整行,
// 带标题 / 模型等字段),而不是用组头自己的合成 id 去导航。
const latestRow = { id: 'latest', workspace_hash: 'w', title: '最新执行', model: 'm', active: true };
const collapsedGroup = {
  ...taskGroup, sidebar_child_count: 2,
  sidebar_latest_session_id: 'latest', sidebar_latest_session: latestRow,
};
assert.deepEqual(sidebarTreeRowClick(collapsedGroup, { expanded: false }), { toggle: true, open: latestRow });
assert.equal(sidebarParentOpenTarget(collapsedGroup), latestRow);
// 场景:分组已展开、子行已经加载。期望:再点只收起,不导航。
assert.deepEqual(sidebarTreeRowClick(collapsedGroup, { expanded: true }), { toggle: true, open: null });
// 场景:子行已加载(合并过实时状态)。期望:打开时用子行,不用组头里那份可能过时的快照。
const loadedLatest = { id: 'latest', workspace_hash: 'w', attention_state: 'in_progress' };
assert.equal(sidebarParentOpenTarget({ ...collapsedGroup, sidebar_children: [{ id: 'older' }, loadedLatest] }), loadedLatest);
// 场景:旧 daemon 只给 id 不给完整行,或给的行与 id 对不上 / 指向合成的组头 id。
// 期望:不打开任何会话,退回只展开(绝不拿组头字段拼一个半截会话)。
const idOnly = { ...collapsedGroup, sidebar_latest_session: undefined };
assert.deepEqual(sidebarTreeRowClick(idOnly, { expanded: false }), { toggle: true, open: null });
assert.equal(sidebarParentOpenTarget({ ...collapsedGroup, sidebar_latest_session: { id: 'older' } }), null);
assert.equal(sidebarParentOpenTarget({
  ...collapsedGroup, sidebar_latest_session_id: 'sidebar-group:loop:x', sidebar_latest_session: { id: 'sidebar-group:loop:x' },
}), null);
// 场景:普通会话行、置顶行。期望:只打开自己,不切换展开。
const plain = { id: 'n-1', workspace_hash: 'w' };
assert.deepEqual(sidebarTreeRowClick(plain), { toggle: false, open: plain });
assert.deepEqual(sidebarTreeRowClick({ ...plain, sidebar_child_count: 3 }, { pinned: true }).toggle, false);
// 场景:以后若有真实会话当父节点。期望:同一规则——折叠时打开服务端指定的最新子会话,
// 没指定就打开自己;展开时收起并照旧打开自己。
const sessionParent = { id: 'p', sidebar_child_count: 2, sidebar_latest_session_id: 'c2', sidebar_latest_session: { id: 'c2' } };
assert.equal(sidebarTreeRowClick(sessionParent).open.id, 'c2');
const unnamedParent = { ...sessionParent, sidebar_latest_session_id: '' };
assert.equal(sidebarTreeRowClick(unnamedParent).open, unnamedParent);
assert.equal(sidebarTreeRowClick(sessionParent, { expanded: true }).open, sessionParent);
// 场景:收起分组时判断当前打开的会话是否在组里,折叠时没加载的成员也要算。
assert.equal(sidebarParentContains(collapsedGroup, 'older'), true);
assert.equal(sidebarParentContains(collapsedGroup, 'latest'), true);
assert.equal(sidebarParentContains(collapsedGroup, 'n-1'), false);
assert.equal(sidebarParentContains(collapsedGroup, ''), false);

// 唯一未读任务在第 98 行，数组顺序和侧栏实际排序不同。
{
  const tasks = Array.from({ length: 106 }, (_, i) => ({
    id: `task-${i}`, no_workspace: true, sidebar_rank: i,
    attention_state: i === 97 ? 'unread' : 'read',
  })).reverse();
  const roots = sidebarSessionRoots(tasks);
  const target = nextUnreadTask(roots);
  assert.equal(target.sessionId, 'task-97');
  assert.equal(sidebarSessionRevealLimit(tasks, { sessionId: target.root.id, noWorkspace: true }), 100);
  assert.equal(nextUnreadTask(roots, null, target.sessionId).sessionId, 'task-97');
  assert.equal(nextUnreadTask(roots, null, '', ['task-97']), null);
}

{
  const roots = sidebarSessionRoots([
    { id: 'archive', archived: true, state: 'unread' },
    { id: 'child', parent_session_id: 's', state: 'unread' },
    { id: 'busy', busy: true, state: 'unread' },
    collapsedGroup,
    { id: 'older', sidebar_parent_key: collapsedGroup.sidebar_key, state: 'unread' },
    { id: 'manual', manual_unread: true, state: 'unread' },
  ]);
  assert.equal(nextUnreadTask(roots).sessionId, 'older');
  assert.equal(nextUnreadTask(roots, null, 'older').sessionId, 'manual');
  assert.equal(nextUnreadTask(roots, null, 'manual').sessionId, 'older');
  // 即时状态覆盖组摘要。置顶生效后、下次列表刷新前，也应跳过已经置顶的组员。
  const live = applyStatusUpdate(new Map(), { id: 'older', state: 'read' });
  assert.equal(nextUnreadTask(roots, live, 'older').sessionId, 'manual');
  const updated = applyStatusUpdate(live, { id: 'latest', state: 'unread' });
  assert.equal(nextUnreadTask(roots, updated).sessionId, 'latest');
  assert.equal(nextUnreadTask(roots, updated).root.id, collapsedGroup.id);
  assert.equal(nextUnreadTask(roots, updated, '', ['latest', 'manual']), null);
}
console.log('[pass] task locator follows sidebar order and live member attention across pages');
console.log('[pass] sidebar tree counts roots, reveals history and only accepts children under scheduled roots');
