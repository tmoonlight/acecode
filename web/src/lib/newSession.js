import { withNewSessionDisplayTitles } from './sessionTitle.js';

function pickWorkspaceHash(source) {
  if (!source || typeof source !== 'object') return '';
  return source.workspaceHash || source.workspace_hash || source.hash || '';
}

function isRealWorkspaceHash(hash) {
  return !!hash && hash !== '__local__';
}

export function sessionRefFromCreateResponse(response, fallbackRef = {}, health = null) {
  const r = response && typeof response === 'object' ? response : {};
  const fallback = fallbackRef && typeof fallbackRef === 'object' ? fallbackRef : {};
  const sessionId = r.session_id || r.id || '';
  if (!sessionId) {
    throw new Error('create session returned no session_id');
  }

  const workspaceHash = r.workspace_hash || pickWorkspaceHash(fallback);
  const noWorkspace = !!(r.no_workspace || r.noWorkspace || fallback.no_workspace || fallback.noWorkspace);
  const next = {
    sessionId,
    contextId: r.context_id || fallback.contextId || 'default',
    cwd: noWorkspace ? '' : (r.cwd || fallback.cwd || health?.cwd || ''),
    // 会话真实工作目录:与 workspace 归属无关,no-workspace 会话同样有。
    // 注意这里刻意不回退到 health.cwd —— 那是 daemon 进程自己的目录,对
    // no-workspace 会话毫无关系,回退过去只会让文件预览跑到无关目录报
    // 「文件不存在」,比干脆打不开更难排查。
    workingCwd: r.working_cwd
      || r.workingCwd
      || fallback.workingCwd
      || (noWorkspace ? '' : (r.cwd || fallback.cwd || health?.cwd || '')),
  };
  if (noWorkspace) next.noWorkspace = true;
  else if (workspaceHash) next.workspaceHash = workspaceHash;
  if (r.title || fallback.title) next.title = r.title || fallback.title;
  if (r.summary || fallback.summary) next.summary = r.summary || fallback.summary;
  if (r.message_count != null) next.message_count = r.message_count;
  else if (fallback.message_count != null) next.message_count = fallback.message_count;
  if (r.created_at || fallback.created_at) next.created_at = r.created_at || fallback.created_at;
  if (r.updated_at || fallback.updated_at) next.updated_at = r.updated_at || fallback.updated_at;

  for (const key of ['workspaceName', 'port', 'token']) {
    if (r[key] != null) next[key] = r[key];
    else if (fallback[key] != null) next[key] = fallback[key];
  }
  // fallback 是新建前正开着的会话:它的模型和权限不属于新会话,不能拿来充数。
  for (const key of ['context_window', 'model', 'model_name', 'model_preset', 'provider', 'deleted', 'permission_mode']) {
    if (r[key] != null) next[key] = r[key];
  }

  return next;
}

async function resolveDisplayTitle(apiClient, sessionRef) {
  const sessionId = sessionRef?.sessionId || sessionRef?.id || '';
  if (!sessionId) return '';

  const workspaceHash = pickWorkspaceHash(sessionRef);
  const list = isRealWorkspaceHash(workspaceHash)
    ? (typeof apiClient.listWorkspaceSessions === 'function'
        ? await apiClient.listWorkspaceSessions(workspaceHash)
        : [])
    : (typeof apiClient.listSessions === 'function'
        ? await apiClient.listSessions()
        : []);
  const sessions = Array.isArray(list) ? [...list] : [];
  if (!sessions.some((s) => (s?.id || s?.session_id || s?.sessionId) === sessionId)) {
    sessions.push({
      ...sessionRef,
      id: sessionId,
      workspace_hash: workspaceHash,
    });
  }
  const decorated = withNewSessionDisplayTitles(sessions);
  const found = decorated.find((s) => (s?.id || s?.session_id || s?.sessionId) === sessionId);
  return found?.displayTitle || found?.display_title || '';
}

export async function createNewSessionForActiveWorkspace(apiClient, activeRef = {}, health = null) {
  if (!apiClient || typeof apiClient.createSession !== 'function') {
    throw new Error('api client unavailable');
  }

  const noWorkspace = !!(activeRef?.noWorkspace || activeRef?.no_workspace);
  const workspaceHash = noWorkspace ? '' : pickWorkspaceHash(activeRef);
  const response = isRealWorkspaceHash(workspaceHash)
    ? await apiClient.createWorkspaceSession(workspaceHash, {})
    : await apiClient.createSession(noWorkspace ? { no_workspace: true } : {});
  const ref = sessionRefFromCreateResponse(response, activeRef, health);
  try {
    const displayTitle = await resolveDisplayTitle(apiClient, ref);
    if (displayTitle) ref.displayTitle = displayTitle;
  } catch {
    // The session was already created; failing to refresh the friendly title
    // should not block switching to it.
  }
  return ref;
}
