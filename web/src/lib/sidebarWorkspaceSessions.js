import { normalizePinnedIds } from './pinnedSessions.js';
import {
  reconcileSidebarSessions,
  SIDEBAR_SESSION_COLLAPSE_LIMIT,
} from './sidebarSessions.js';

function sessionId(session) {
  return String(session?.id || session?.session_id || session?.sessionId || '').trim();
}

function sessionWorkspace(session) {
  return String(session?.workspace_hash || session?.workspaceHash || '').trim();
}

function isNoWorkspaceSession(session) {
  return !!(session?.noWorkspace || session?.no_workspace);
}

function sessionKey(session) {
  const id = sessionId(session);
  return id ? `${sessionWorkspace(session)}\u0000${id}` : '';
}

function pinnedIdsForWorkspace(pinnedByWorkspace, workspaceHash) {
  const hash = String(workspaceHash || '').trim();
  if (!hash) return new Set();
  if (pinnedByWorkspace instanceof Map) {
    return new Set(normalizePinnedIds(pinnedByWorkspace.get(hash) || []));
  }
  if (pinnedByWorkspace && typeof pinnedByWorkspace === 'object') {
    return new Set(normalizePinnedIds(pinnedByWorkspace[hash] || []));
  }
  return new Set();
}

// 分页响应在读满一页后就停止扫描项目目录,所以 total 只有 total_exact 为
// true 时才是精确值,否则是个上界(偏大方向)。判断「这个 workspace 还有没
// 加载完的会话」一律以 has_more 为准,不要拿 sessions.length 和 total 比。
export function normalizeWorkspaceSessionListResponse(data) {
  if (Array.isArray(data)) {
    return { sessions: data, total: data.length, totalExact: true, hasMore: false };
  }
  const sessions = Array.isArray(data?.sessions) ? data.sessions : [];
  const rawTotal = Number(data?.total);
  if (data?.sidebar_tree === true) {
    return {
      sessions, total: Math.max(0, rawTotal || 0), totalExact: true,
      hasMore: data.has_more === true, sidebarTree: true,
      visibleRoots: Number(data.visible_roots) || 0,
      // 「任务」分区按页取时,排在这一页后面的未读 / 运行中任务(sidebarTaskPaging.js)。
      overflow: Array.isArray(data.overflow) ? data.overflow : [],
    };
  }
  const total = Number.isFinite(rawTotal) && rawTotal >= sessions.length
    ? Math.floor(rawTotal)
    : sessions.length;
  const totalExact = data?.total_exact !== false;
  const hasMore = typeof data?.has_more === 'boolean'
    ? data.has_more
    : sessions.length < total;
  return { sessions, total, totalExact, hasMore };
}

export function sidebarWorkspaceSessionListQuery({ visibleCount = SIDEBAR_SESSION_COLLAPSE_LIMIT, pinnedIds = [] } = {}) {
  const count = Math.max(SIDEBAR_SESSION_COLLAPSE_LIMIT, Math.floor(Number(visibleCount) || 0));
  return { limit: count + normalizePinnedIds(pinnedIds).length };
}

// 已缓存的会话或已经完成过一次加载的空工作区都不应在后台刷新时重新显示
// 「加载中」。只有首次打开且没有任何可展示数据时才显示该状态。
export function workspaceNeedsInitialSidebarLoad({ hasCachedSessions = false, hasLoaded = false } = {}) {
  return !hasCachedSessions && !hasLoaded;
}

// 展开的工作区里一行会话都没有时显示什么:'loading' | 'failed' | 'empty'。
//
// loading:这个工作区有请求在进行;loaded:至少成功取到过一次列表;
// failed:最近一次请求失败、之后还没有成功过。
//
// 原先只有「加载中 / 暂无任务」两种,判定是 loading || !loaded —— 请求失败时
// loaded 永远置不上,这一行就一直停在「加载中」,用户分不清是慢还是坏了。
// 失败过的工作区在重试期间仍显示失败(侧栏每 5 秒自动重试,来回切换文案会闪),
// 直到某次成功。
export function workspaceSessionListPlaceholder({ loading = false, loaded = false, failed = false } = {}) {
  if (failed && !loaded) return 'failed';
  return loading || !loaded ? 'loading' : 'empty';
}

// 在「失败过的工作区」集合上记一次请求结果;内容没变时返回原集合(调用方据此
// 跳过 setState)。
export function noteWorkspaceSessionLoadResult(failedHashes, hash, ok) {
  const current = failedHashes instanceof Set ? failedHashes : new Set();
  const key = String(hash || '').trim();
  if (!key || current.has(key) === !ok) return current;
  const next = new Set(current);
  if (ok) next.delete(key);
  else next.add(key);
  return next;
}

export function settleSidebarWorkspacePage(promise) {
  return Promise.resolve(promise).then(
    (page) => ({ ok: true, page }),
    (error) => ({ ok: false, error }),
  );
}

export function sidebarWorkspacePageIsCurrent(currentSequence, requestSequence) {
  return Number(currentSequence) === Number(requestSequence);
}

export function retainUnrefreshedSidebarSessions(
  previousSessions = [],
  incomingSessions = [],
  options = {},
) {
  const previous = Array.isArray(previousSessions) ? previousSessions : [];
  const incoming = Array.isArray(incomingSessions) ? incomingSessions : [];
  const refreshed = new Set(
    Array.from(options.refreshedWorkspaceHashes || []).map((hash) => String(hash || '').trim()).filter(Boolean),
  );
  const refreshNoWorkspace = options.refreshNoWorkspace === true;
  const incomingKeys = new Set();
  for (const session of incoming) {
    const key = sessionKey(session);
    if (key) incomingKeys.add(key);
  }

  const retained = [];
  for (const session of previous) {
    const key = sessionKey(session);
    if (!key || incomingKeys.has(key)) continue;
    if (isNoWorkspaceSession(session)) {
      if (!refreshNoWorkspace) retained.push(session);
      continue;
    }
    const hash = sessionWorkspace(session);
    if (!hash || !refreshed.has(hash)) {
      retained.push(session);
      continue;
    }
    if (pinnedIdsForWorkspace(options.pinnedByWorkspace, hash).has(sessionId(session))) {
      retained.push(session);
    }
  }

  let baseline = previous;
  if (options.appendNewSessions === true) {
    // 首次补齐的旧历史追加到已显示列表后，避免被当作新会话前置。
    baseline = [...previous];
    const baselineKeys = new Set(previous.map(sessionKey).filter(Boolean));
    for (const session of incoming) {
      const key = sessionKey(session);
      if (!key || baselineKeys.has(key)) continue;
      baselineKeys.add(key);
      baseline.push(session);
    }
  }
  return reconcileSidebarSessions(baseline, [...incoming, ...retained]);
}

export function workspaceHasCachedSidebarSessions(sessions = [], workspaceHash = '') {
  const hash = String(workspaceHash || '').trim();
  if (!hash) return false;
  return (Array.isArray(sessions) ? sessions : []).some((session) => (
    !isNoWorkspaceSession(session) && sessionWorkspace(session) === hash
  ));
}
