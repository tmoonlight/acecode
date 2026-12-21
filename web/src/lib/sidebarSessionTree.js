import { applyStatusUpdate, mergeSessionsWithStatus, sessionAttentionState } from './sessionStatus.js';

export function sidebarSessionStatusRows(sessions = []) {
  const rows = new Map();
  for (const session of sessions) {
    if (!session.sidebar_group) rows.set(session.id, session);
  }
  for (const session of sessions) {
    if (session.sidebar_group) {
      for (const member of session.sidebar_members || []) rows.set(member.id, { ...rows.get(member.id), ...member });
    }
  }
  return Array.from(rows.values());
}

export function applySidebarSessionStatuses(statusMap, sessions) {
  return sidebarSessionStatusRows(sessions).reduce((map, session) => applyStatusUpdate(map, {
    ...session, session_id: session.id,
    state: session.attention_state || session.read_state || session.state,
    cursor: session.status_cursor ?? session.cursor,
  }), statusMap);
}

// 分组所在的列表:同一个分组键只在一个列表(某个工作区,或「任务」分区)里有意义。
function treeScope(session) {
  return session.no_workspace || session.noWorkspace
    ? '\u0000' : String(session.workspace_hash || session.workspaceHash || '');
}

// 组头是否未读。服务端只在组头上列未读的和正在内存里的成员(sidebar_members):一个定时
// 任务跑过几千次时,不会把每次运行的状态都带过来。分组展开时每个成员还有自己的行,所以
// 两处都算 —— 一个已读的子行刚变成未读,组头要当场跟着变,不等下一次取列表。
// 折叠着的分组里,已读又不在内存里的成员不在页面上;它要变成未读得先有人动它,下一次
// 取列表(最多 5 秒)服务端就会把它列出来。
export function mergeSidebarSessionStatuses(sessions, statusMap) {
  const merged = mergeSessionsWithStatus(sessions, statusMap);
  const unreadGroups = new Set();
  sessions.forEach((session, index) => {
    if (session.sidebar_parent_key && !session.sidebar_group && sessionAttentionState(merged[index]) === 'unread') {
      unreadGroups.add(`${treeScope(session)}\u0001${session.sidebar_parent_key}`);
    }
  });
  return merged.map((session, index) => {
    if (!session.sidebar_group) return session;
    const unread = unreadGroups.has(`${treeScope(sessions[index])}\u0001${sidebarNodeKey(session)}`)
      || (session.sidebar_members || []).some(member => (
        sessionAttentionState(statusMap?.get(member.id) || member) === 'unread'
      ));
    return { ...session, busy: false, status: 'idle', attention_state: unread ? 'unread' : 'read', read_state: unread ? 'unread' : 'read' };
  });
}

export function sidebarNodeKey(session) {
  return session?.sidebar_key || `session:${session?.id || ''}`;
}

// 分组里可能未读的成员:展开时是已加载的子行(按显示顺序),折叠时是服务端列在组头上的
// 那几个(未读的和在内存里的)。两边都有的只算一次。
function groupMembers(root) {
  const listed = root.sidebar_members || [];
  const children = root.sidebar_children || [];
  if (!children.length) return listed;
  const loaded = new Set(children.map(child => child.id));
  return [...children, ...listed.filter(member => !loaded.has(member.id))];
}

// 根节点决定分页顺序。每个成员只定位一次，不管它在组头的成员摘要里还是已加载的子行里。
export function nextUnreadTask(roots, statusMap, afterId = '', pinnedIds = []) {
  const pinned = new Set(pinnedIds);
  let first = null;
  let takeNext = !afterId;
  for (const root of roots) {
    const members = root.sidebar_group ? groupMembers(root) : [root];
    for (const member of members) {
      const id = member.id;
      if (!id || pinned.has(id) || member.archived || member.parent_session_id) continue;
      if (sessionAttentionState(statusMap?.get(id) || member) !== 'unread') continue;
      if (takeNext) return { sessionId: id, root };
      if (!first) first = { sessionId: id, root };
      if (id === afterId) takeNext = true;
    }
  }
  return first;
}

export function sidebarSessionRoots(sessions = []) {
  const roots = [];
  const children = new Map();
  for (const session of sessions) {
    const parent = session.sidebar_parent_key || '';
    if (parent) {
      if (!children.has(parent)) children.set(parent, []);
      children.get(parent).push(session);
    } else roots.push(session);
  }
  const sort = (rows) => rows.sort((a, b) => (
    Number.isFinite(a.sidebar_rank) && Number.isFinite(b.sidebar_rank)
      ? a.sidebar_rank - b.sidebar_rank : 0
  ));
  return sort(roots).map((session) => children.has(sidebarNodeKey(session)) || session.sidebar_child_count > 0
    ? { ...session, sidebar_children: sort(children.get(sidebarNodeKey(session)) || []) }
    : session);
}

// 点开父节点时要打开的子会话。父节点(现在是定时任务分组,以后任何把会话折成一组的
// 父节点都一样)由服务端在 sidebar_latest_session_id 给出 id、sidebar_latest_session
// 给出那条会话的完整行;这里只认这两个字段,不按父节点的种类分支。子行已加载时用子行
// (它合并过实时状态);都拿不到就返回 null,调用方退回只展开。
export function sidebarParentOpenTarget(row) {
  const id = row?.sidebar_latest_session_id;
  if (typeof id !== 'string' || !id || id.startsWith('sidebar-group:')) return null;
  const loaded = (row.sidebar_children || []).find(child => child?.id === id && !child.sidebar_group);
  if (loaded) return loaded;
  const latest = row.sidebar_latest_session;
  return latest && typeof latest === 'object' && latest.id === id && !latest.sidebar_group ? latest : null;
}

// 侧栏一行被点击:普通会话只打开自己;父节点收起时展开并打开最新的子会话,已展开时
// 只收起、不导航。分组头不是真会话,自己永远不被打开。置顶行没有树结构,只打开自己。
export function sidebarTreeRowClick(row, { expanded = false, pinned = false } = {}) {
  const group = row?.sidebar_group === true;
  const parent = !pinned && (group || Number(row?.sidebar_child_count) > 0);
  const self = group ? null : row;
  if (!parent) return { toggle: false, open: self };
  if (expanded) return { toggle: true, open: self };
  return { toggle: true, open: sidebarParentOpenTarget(row) || self };
}

// 这个父节点下是否有这条会话,用于收起时判断当前打开的会话是否就在里面。分组折叠时
// 页面只知道最新的那次(点组头打开的就是它)和服务端列出来的成员(未读的、在内存里的);
// 当前会话是组里别的成员时,服务端会为了定位它把分组展开,那时它在已加载的子行里。
export function sidebarParentContains(row, sessionId) {
  if (!sessionId) return false;
  return row?.sidebar_latest_session_id === sessionId
    || (row?.sidebar_members || []).some(member => member?.id === sessionId)
    || (row?.sidebar_children || []).some(child => child?.id === sessionId);
}

export function sidebarTreeTarget(sessions, sessionId) {
  const session = sessions.find(row => row.id === sessionId);
  if (!session?.sidebar_parent_key) return session;
  return sessions.find(row => sidebarNodeKey(row) === session.sidebar_parent_key) || session;
}

export function validSidebarTreeDrop(source, target, placement, targetParent = null) {
  if (!source || !target || source.key === target.key) return false;
  if (!['before', 'after', 'inside'].includes(placement)) return false;
  const parent = placement === 'inside' ? target.key : target.parent;
  if (placement === 'inside' && target.parent) return false;
  if (parent === source.key) return false;
  if (parent && (source.group || source.childCount > 0)) return false;
  if (parent) {
    const receiver = placement === 'inside' ? target : targetParent;
    if (receiver?.key !== parent || !receiver.scheduled || receiver.parent) return false;
  }
  return true;
}

export function sidebarTreeDropTarget(rows, source, clientX, clientY) {
  if (!rows.length || !source) return null;
  let target = rows.find(row => clientY >= row.top && clientY <= row.bottom);
  let placement;
  if (target) {
    if (target.parent && clientX < target.left) {
      target = rows.find(row => row.key === target.parent) || target;
      placement = 'after';
    } else {
      const ratio = (clientY - target.top) / Math.max(1, target.bottom - target.top);
      placement = ratio < 0.25 ? 'before' : ratio > 0.75 ? 'after' : 'inside';
    }
  } else {
    target = rows.find(row => !row.parent && clientY < row.top);
    placement = target ? 'before' : 'after';
    if (!target) target = [...rows].reverse().find(row => !row.parent);
  }
  const targetParent = target?.parent ? rows.find(row => row.key === target.parent) : null;
  return validSidebarTreeDrop(source, target, placement, targetParent) ? { ...target, placement } : null;
}
