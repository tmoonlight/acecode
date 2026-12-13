import { normalizeTreePath } from './fileTreeChangeStatus.js';

export const PREVIEW_TAB_TYPES = Object.freeze({
  FILE: 'file',
  SESSION_CHANGES: 'session-changes',
  GIT_CHANGES: 'git-changes',
  BROWSER: 'browser',
  SIMULATOR: 'ios-simulator',
  BACKGROUND_TASKS: 'background-tasks',
  // 加号打开的空白页签,以及由它变成的终端 / 侧边聊天页签。三者按视图存在
  // toolTabsByView 里,和文件页签一样只跟着当前视图走。
  NEW_TAB: 'new-tab',
  TERMINAL: 'terminal',
  SIDE_CHAT: 'side-chat',
});

export function defaultBrowserTabTitle() {
  return '新标签页';
}

export function normalizeBrowserTabTitle(title) {
  const value = String(title ?? '');
  return value.trim() ? value : defaultBrowserTabTitle();
}

export function defaultSimulatorTabTitle() {
  return 'iOS 模拟器';
}

export function normalizeBrowserTabFavicon(favicon) {
  const value = String(favicon ?? '').trim();
  if (!value || value.length > 256 * 1024) return '';
  return /^(?:https?:\/\/|data:image\/)/i.test(value) ? value : '';
}

function normalizePreviewCwd(cwd = '') {
  let normalized = String(cwd || '').replace(/\\/g, '/');
  if (/^\/\/\?\/UNC\//i.test(normalized)) {
    normalized = normalized.replace(/^\/\/\?\/UNC\//i, '//');
  } else {
    normalized = normalized.replace(/^\/\/\?\//, '');
  }
  const isUnc = normalized.startsWith('//');
  normalized = normalized.replace(/\/+/g, '/');
  if (isUnc) normalized = `/${normalized}`;
  if (normalized === '/' || /^[A-Za-z]:\/$/.test(normalized)) return normalized;
  return normalized.replace(/\/+$/g, '');
}

function isAbsolutePreviewPath(path = '') {
  const normalized = normalizePreviewCwd(path);
  return normalized.startsWith('/') || /^[A-Za-z]:\//.test(normalized);
}

function relativePathWithin(absolutePath, cwd) {
  const target = normalizePreviewCwd(absolutePath);
  const root = normalizePreviewCwd(cwd);
  if (!target || !root) return null;
  const caseInsensitive = (
    (/^[A-Za-z]:\//.test(target) && /^[A-Za-z]:\//.test(root))
    || (target.startsWith('//') && root.startsWith('//'))
  );
  const targetKey = caseInsensitive ? target.toLowerCase() : target;
  const rootKey = caseInsensitive ? root.toLowerCase() : root;
  if (targetKey === rootKey) return '';
  const prefix = rootKey.endsWith('/') ? rootKey : `${rootKey}/`;
  if (!targetKey.startsWith(prefix)) return null;
  return target.slice(prefix.length);
}

export function sessionWorkingCwd({ worktree = null, cwd = '', fallbackCwd = '' } = {}) {
  return normalizePreviewCwd(worktree?.path || cwd || fallbackCwd || '');
}

export function previewScopeKey({ cwd = '', workspaceHash = '', worktreePath = '' } = {}) {
  const normalizedWorktree = normalizePreviewCwd(worktreePath);
  if (normalizedWorktree) return `worktree:${normalizedWorktree}`;
  return workspaceHash || normalizePreviewCwd(cwd) || '';
}

// sessionId is also the local tab-owner key. ChatView passes its unique draft
// owner before creation; the scope fallback supports standalone preview callers.
export function previewTabContext({ scopeKey = '', sessionId = '' } = {}) {
  return { scopeKey, sessionId: sessionId || (scopeKey ? `@workspace:${scopeKey}` : '') };
}

export function previewFileLocation({ cwd = '', path = '' } = {}) {
  const normalizedCwd = normalizePreviewCwd(cwd);
  if (isAbsolutePreviewPath(path)) {
    const absolutePath = normalizePreviewCwd(path);
    const relativePath = relativePathWithin(absolutePath, normalizedCwd);
    if (relativePath != null) {
      return { cwd: normalizedCwd, path: normalizeTreePath(relativePath) };
    }

    const slash = absolutePath.lastIndexOf('/');
    if (slash >= 0 && slash < absolutePath.length - 1) {
      const parent = slash === 0
        ? '/'
        : (/^[A-Za-z]:\//.test(absolutePath) && slash === 2
          ? absolutePath.slice(0, 3)
          : absolutePath.slice(0, slash));
      return { cwd: parent, path: absolutePath.slice(slash + 1) };
    }
  }

  const normalizedPath = normalizeTreePath(path);
  if (!normalizedPath) return { cwd: normalizedCwd, path: '' };
  if (normalizedCwd) return { cwd: normalizedCwd, path: normalizedPath };
  return { cwd: normalizedCwd, path: normalizedPath };
}

export function previewAbsolutePath({ cwd = '', path = '' } = {}) {
  if (isAbsolutePreviewPath(path)) return normalizePreviewCwd(path);
  const normalizedCwd = normalizePreviewCwd(cwd);
  const normalizedPath = normalizeTreePath(path);
  if (!normalizedCwd) return normalizedPath;
  if (!normalizedPath) return normalizedCwd;
  return normalizedCwd.endsWith('/')
    ? `${normalizedCwd}${normalizedPath}`
    : `${normalizedCwd}/${normalizedPath}`;
}

export function visiblePreviewTabs(state, { scopeKey = '', sessionId = '' } = {}) {
  const source = state && typeof state === 'object' ? state : {};
  const fileTabs = fileTabsForView(source, scopeKey, sessionId);
  const changeTab = sessionId ? source.changeTabsBySession?.[sessionId] : null;
  const storedBrowserTabs = sessionId ? source.browserTabsBySession?.[sessionId] : null;
  const browserTabs = Array.isArray(storedBrowserTabs)
    ? storedBrowserTabs
    : (storedBrowserTabs ? [storedBrowserTabs] : []);
  const simulatorTabs = sessionId ? simulatorTabsForSession(source, sessionId) : [];
  const taskTab = sessionId ? source.taskTabsBySession?.[sessionId] : null;
  const naturalTabs = [
    ...fileTabs,
    ...(changeTab ? [changeTab] : []),
    ...(taskTab ? [taskTab] : []),
    ...browserTabs,
    ...simulatorTabs,
    ...toolTabsForView(source, scopeKey, sessionId),
  ];
  return applyVisibleTabOrder(naturalTabs, source.tabOrderByView?.[viewKey(scopeKey, sessionId)]);
}

function viewKey(scopeKey, sessionId) {
  return JSON.stringify([scopeKey || '', sessionId || '']);
}

// 视图键:页签状态里按视图存的各张表(文件页签、工具页签、顺序、最近关闭)都用它。
export function previewViewKey({ scopeKey = '', sessionId = '' } = {}) {
  return viewKey(scopeKey, sessionId);
}

function fileTabsForView(source, scopeKey, sessionId) {
  const stored = source?.fileTabsByView?.[viewKey(scopeKey, sessionId)];
  return Array.isArray(stored) ? stored : [];
}

function toolTabsForView(source, scopeKey, sessionId) {
  const stored = source?.toolTabsByView?.[viewKey(scopeKey, sessionId)];
  return Array.isArray(stored) ? stored : [];
}

function withToolTabs(source, scopeKey, sessionId, tabs) {
  const next = { ...(source.toolTabsByView || {}) };
  if (tabs.length > 0) next[viewKey(scopeKey, sessionId)] = tabs;
  else delete next[viewKey(scopeKey, sessionId)];
  return next;
}

function applyVisibleTabOrder(tabs, order) {
  if (!Array.isArray(order) || order.length === 0 || tabs.length <= 1) return tabs.slice();
  const tabsByKey = new Map(tabs.map((tab) => [tab.key, tab]));
  const used = new Set();
  const ordered = [];
  order.forEach((key) => {
    if (used.has(key) || !tabsByKey.has(key)) return;
    used.add(key);
    ordered.push(tabsByKey.get(key));
  });
  tabs.forEach((tab) => {
    if (used.has(tab.key)) return;
    used.add(tab.key);
    ordered.push(tab);
  });
  return ordered;
}

function removeKeysFromOrders(orderMap, keysToRemove) {
  const keys = new Set(keysToRemove.filter(Boolean));
  if (!orderMap || keys.size === 0) return orderMap || {};
  const next = {};
  Object.entries(orderMap).forEach(([key, order]) => {
    if (!Array.isArray(order)) return;
    const filtered = order.filter((tabKey) => !keys.has(tabKey));
    if (filtered.length > 0) next[key] = filtered;
  });
  return next;
}

function activeKeyFor(state, scopeKey, sessionId) {
  const source = state && typeof state === 'object' ? state : {};
  const activeByView = source.activeTabByView?.[viewKey(scopeKey, sessionId)];
  if (activeByView) return activeByView;
  if (sessionId && source.activeTabBySession?.[sessionId]) return source.activeTabBySession[sessionId];
  return '';
}

export function activePreviewTab(state, context = {}) {
  const tabs = visiblePreviewTabs(state, context);
  const activeKey = activeKeyFor(state, context.scopeKey || '', context.sessionId || '');
  return tabs.find((tab) => tab.key === activeKey) || tabs[0] || null;
}

// 新建入口只移交给刚创建的会话，键也一起重建；已有会话不会隐式读工作区页签。
// 浏览器页签只在 native 页面已归属新会话时(新建页预留的 id 被 daemon 采用)才跟过去,
// 否则随草稿一起关掉,由调用方关闭对应的 native 页面。
export function transferPreviewTabs(state, from, to, { browserPages = false } = {}) {
  const tabs = visiblePreviewTabs(state, from);
  const active = activePreviewTab(state, from)?.key;
  const keys = new Map();
  let next = state;
  for (const tab of tabs) {
    if (tab.type === PREVIEW_TAB_TYPES.BROWSER) {
      if (!browserPages) continue;
      next = openBrowserTab(next, { ...to, pageId: tab.pageId, title: tab.title, favicon: tab.favicon });
      keys.set(tab.key, tab.key);
    } else if (tab.type === PREVIEW_TAB_TYPES.FILE) {
      // 直接移交快照,避免把一同移交的空文件页当成打开新文件的占位页。
      const owner = viewKey(to.scopeKey, to.sessionId);
      const files = fileTabsForView(next, to.scopeKey, to.sessionId);
      const key = tab.path
        ? previewFileTabKey({ ...to, cwd: tab.cwd, path: tab.path })
        : emptyFileTabKey(files, to);
      keys.set(tab.key, key);
      next = {
        ...next,
        fileTabsByView: {
          ...next.fileTabsByView,
          [owner]: [...files.filter((file) => file.key !== key),
            { ...tab, key, scopeKey: to.scopeKey, sessionId: to.sessionId }],
        },
      };
    } else if (tab.type === PREVIEW_TAB_TYPES.GIT_CHANGES) {
      next = openGitChangesTab(next, { ...tab, ...to });
      keys.set(tab.key, gitChangesTabKey(to.sessionId));
    } else if (tab.type === PREVIEW_TAB_TYPES.NEW_TAB || tab.type === PREVIEW_TAB_TYPES.TERMINAL) {
      // 空白页与终端页签原样跟过去(终端的归属由调用方一并移交)。
      next = {
        ...next,
        toolTabsByView: withToolTabs(next, to.scopeKey, to.sessionId,
          [...toolTabsForView(next, to.scopeKey, to.sessionId), tab]),
      };
      keys.set(tab.key, tab.key);
    }
  }
  next = closeVisiblePreviewTabs(next, from);
  const target = viewKey(to.scopeKey, to.sessionId);
  // 最近关闭的页签跟着视图走:新建页发出首条消息后,在新会话里仍能重新打开。
  const source = viewKey(from.scopeKey, from.sessionId);
  const closed = next.closedTabsByView?.[source];
  let closedTabsByView = next.closedTabsByView;
  if (Array.isArray(closed) && closed.length > 0 && source !== target) {
    closedTabsByView = { ...closedTabsByView, [target]: [...(closedTabsByView[target] || []), ...closed] };
    delete closedTabsByView[source];
  }
  return {
    ...next,
    ...(closedTabsByView ? { closedTabsByView } : {}),
    tabOrderByView: { ...next.tabOrderByView, [target]: tabs.map((tab) => keys.get(tab.key)).filter(Boolean) },
    activeTabByView: { ...next.activeTabByView, [target]: keys.get(active) || '' },
  };
}

export function previewTabHasUnsavedDraft(tab) {
  if (tab?.type !== PREVIEW_TAB_TYPES.FILE || !tab.edit) return false;
  const baseline = String(tab.edit.baselineText ?? '');
  const text = String(tab.edit.text ?? baseline);
  return text !== baseline;
}

export function previewTabsWithUnsavedDrafts(tabs) {
  return (Array.isArray(tabs) ? tabs : []).filter(previewTabHasUnsavedDraft);
}

export function visibleUnsavedPreviewTabs(state, context = {}) {
  return previewTabsWithUnsavedDrafts(visiblePreviewTabs(state, context));
}

// 跨工作区打开的文件可能只有 basename。完整路径也用于匹配旧版保存的相对路径键。
export function previewFileIdentity({ cwd = '', path = '' } = {}) {
  if (!path) return '';
  const absolute = previewAbsolutePath({ cwd, path });
  return /^(?:[a-z]:\/|\/\/)/i.test(absolute) ? absolute.toLowerCase() : absolute;
}

function sessionChangesTabKey(sessionId) {
  return `session-changes:${sessionId}`;
}

function gitChangesTabKey(sessionId) {
  return `git-changes:${sessionId}`;
}

function browserTabKey(pageId) {
  return `browser:${pageId}`;
}

function isBrowserTabKey(tabKey) {
  return typeof tabKey === 'string' && tabKey.startsWith('browser:');
}

// iOS 模拟器页签按 udid 区分;udid 为空的是手动打开、尚未选定设备的选择页。
function simulatorTabKey(udid) {
  return `ios-simulator:${udid || ''}`;
}

function isSimulatorTabKey(tabKey) {
  return typeof tabKey === 'string' && tabKey.startsWith('ios-simulator:');
}

function backgroundTasksTabKey(sessionId) {
  return `background-tasks:${sessionId}`;
}

export function previewBrowserTabKey(pageId) {
  return browserTabKey(pageId);
}

export function previewTerminalTabKey(ptyId) {
  return `terminal:${ptyId}`;
}

// 侧边聊天每个会话只有一份,页签也只有一个。
export function previewSideChatTabKey(sessionId) {
  return `side-chat:${sessionId}`;
}

function isToolTabKey(tabKey) {
  return typeof tabKey === 'string'
    && (tabKey.startsWith('new-tab:') || tabKey.startsWith('terminal:') || tabKey.startsWith('side-chat:'));
}

function isBackgroundTasksTabKey(tabKey) {
  return typeof tabKey === 'string' && tabKey.startsWith('background-tasks:');
}

// 会话级页签(变更 / 后台任务 / 浏览器 / 模拟器)的激活态同时记在 activeTabBySession。
function isSessionScopedTabKey(tabKey) {
  return isChangeTabKey(tabKey) || isBackgroundTasksTabKey(tabKey)
    || isBrowserTabKey(tabKey) || isSimulatorTabKey(tabKey);
}

// session-changes 与 git-changes 是同一个「变更」概念的两种数据源(非 git
// 仓库走会话内 hunks 聚合,git 仓库走 numstat/diff),同一 session 二选一,
// 因此共用 `changeTabsBySession` 这一个槽位。close / activate 只需按 tab.key
// 的前缀区分,存储/查询逻辑不必翻倍。
function isChangeTabKey(tabKey) {
  return typeof tabKey === 'string'
    && (tabKey.startsWith('session-changes:') || tabKey.startsWith('git-changes:'));
}

function nextActiveAfterClose(tabs, closedKey, activeKey) {
  if (activeKey !== closedKey && tabs.some((tab) => tab.key === activeKey)) return activeKey;
  const index = tabs.findIndex((tab) => tab.key === closedKey);
  if (index < 0) return tabs[0]?.key || '';
  return tabs[index + 1]?.key || tabs[index - 1]?.key || '';
}

export function previewFileTabKey({ scopeKey = '', sessionId = '', cwd = '', path = '' } = {}) {
  return `file:${viewKey(scopeKey, sessionId)}:${previewFileIdentity({ cwd, path })}`;
}

// 连续点「＋ → 文件」时,尚未选文件的页签也各自占一个位置。
function emptyFileTabKey(files, context) {
  const keys = new Set(files.map((file) => file.key));
  let key = previewFileTabKey(context);
  for (let index = 1; keys.has(key); index += 1) {
    key = `file:empty:${previewViewKey(context)}:${index}`;
  }
  return key;
}

function navigationFileTab(source, context, files) {
  const activeKey = activeKeyFor(source, context.scopeKey, context.sessionId);
  return files.find((tab) => tab.key === activeKey)
    || files.find((tab) => !tab.path)
    || files[files.length - 1];
}

// 替换时保留原页签在混合排序中的位置。显式新增时才追加。
function putFileTab(source, { scopeKey, sessionId }, tab, previous = null) {
  const view = viewKey(scopeKey, sessionId);
  const files = fileTabsForView(source, scopeKey, sessionId);
  const activeTabByView = { ...source.activeTabByView, [view]: tab.key };
  if (previous === tab) return { ...source, activeTabByView };
  const next = {
    ...source,
    activeTabByView,
    fileTabsByView: {
      ...source.fileTabsByView,
      [view]: previous ? files.map((file) => file === previous ? tab : file) : [...files, tab],
    },
  };
  if (previous?.key === tab.key) return next;
  const order = visiblePreviewTabs(source, tab).map((item) => item === previous ? tab.key : item.key);
  if (!previous) order.push(tab.key);
  return { ...next, tabOrderByView: { ...source.tabOrderByView, [view]: order } };
}

export function openFileTab(state, {
  scopeKey = '', sessionId = '', cwd = '', path = '', line = null, newTab = false,
} = {}) {
  const location = previewFileLocation({ cwd, path });
  if (!scopeKey || !location.path) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const context = { scopeKey, sessionId };
  const files = fileTabsForView(source, scopeKey, sessionId);
  const identity = previewFileIdentity(location);
  const existing = files.find((tab) => previewFileIdentity(tab) === identity);
  const target = newTab ? null : navigationFileTab(source, context, files);
  const focusLine = Number.isFinite(line) && line > 0 ? Math.floor(line) : null;
  if (existing) {
    // 重复点击同一行也要触发滚动,无行号的打开则保留原来的定位和草稿。
    const selected = focusLine == null ? existing
      : { ...existing, line: focusLine, lineRevision: (existing.lineRevision || 0) + 1 };
    const next = target && !target.path && target.key === activeKeyFor(source, scopeKey, sessionId)
      ? closePreviewTab(source, { ...context, tabKey: target.key }) : source;
    return putFileTab(next, context, selected, existing);
  }
  return putFileTab(source, context, {
    ...context,
    ...location,
    key: previewFileTabKey({ ...context, ...location }),
    type: PREVIEW_TAB_TYPES.FILE,
    title: location.path.split('/').pop(),
    ...(focusLine != null ? { line: focusLine, lineRevision: 1 } : {}),
  }, target);
}

// 「文件」卡片新增待选文件页。定位只展示文件树,优先回到对应文件。
export function openFilesTab(state, { scopeKey = '', sessionId = '', cwd = '', locatePath = null } = {}) {
  if (!scopeKey) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const files = fileTabsForView(source, scopeKey, sessionId);
  const context = { scopeKey, sessionId };
  if (locatePath != null && files.length) {
    const identity = previewFileIdentity({ cwd, path: locatePath });
    const target = files.find((tab) => previewFileIdentity(tab) === identity)
      || navigationFileTab(source, context, files);
    return activatePreviewTab(source, { scopeKey, sessionId, tabKey: target.key });
  }
  return putFileTab(source, context, {
    key: emptyFileTabKey(files, context),
    type: PREVIEW_TAB_TYPES.FILE,
    scopeKey,
    sessionId,
    cwd,
    path: '',
    title: '',
  });
}

export function updateFileTabDraft(state, {
  scopeKey = '',
  sessionId = '',
  tabKey = '',
  patch = {},
} = {}) {
  if (!scopeKey || !tabKey) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const tabs = source.fileTabsByView?.[viewKey(scopeKey, sessionId)] || [];
  const index = tabs.findIndex((tab) => tab.key === tabKey && tab.type === PREVIEW_TAB_TYPES.FILE);
  if (index < 0) return source;

  const current = tabs[index].edit && typeof tabs[index].edit === 'object'
    ? tabs[index].edit
    : {};
  const nextEdit = {
    ...current,
    ...(patch && typeof patch === 'object' ? patch : {}),
  };
  const baselineText = String(nextEdit.baselineText ?? '');
  const text = String(nextEdit.text ?? baselineText);
  nextEdit.baselineText = baselineText;
  nextEdit.text = text;
  nextEdit.editing = nextEdit.editing === true;
  nextEdit.saving = nextEdit.saving === true;
  nextEdit.externalChanged = nextEdit.externalChanged === true;
  nextEdit.dirty = text !== baselineText;

  const nextTabs = tabs.slice();
  nextTabs[index] = { ...tabs[index], edit: nextEdit };
  return {
    ...source,
    fileTabsByView: {
      ...(source.fileTabsByView || {}),
      [viewKey(scopeKey, sessionId)]: nextTabs,
    },
  };
}

export function discardFileTabDraft(state, { scopeKey = '', sessionId = '', tabKey = '' } = {}) {
  if (!scopeKey || !tabKey) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const tabs = source.fileTabsByView?.[viewKey(scopeKey, sessionId)] || [];
  if (!tabs.some((tab) => tab.key === tabKey && tab.edit)) return source;
  return {
    ...source,
    fileTabsByView: {
      ...(source.fileTabsByView || {}),
      [viewKey(scopeKey, sessionId)]: tabs.map((tab) => {
        if (tab.key !== tabKey || !tab.edit) return tab;
        const baselineText = String(tab.edit.baselineText ?? '');
        return {
          ...tab,
          edit: {
            ...tab.edit,
            text: baselineText,
            editing: true,
            saving: false,
            dirty: false,
            externalChanged: false,
            error: '',
          },
        };
      }),
    },
  };
}

export function openSessionChangesTab(state, {
  scopeKey = '',
  sessionId = '',
  expandedFile = '',
  fileCount = 0,
  turnUserMessageId = '',
} = {}) {
  if (!sessionId) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const key = sessionChangesTabKey(sessionId);
  const previousTab = source.changeTabsBySession?.[sessionId];
  const tab = {
    key,
    type: PREVIEW_TAB_TYPES.SESSION_CHANGES,
    sessionId,
    turnUserMessageId: String(turnUserMessageId || ''),
    expandedFile: normalizeTreePath(expandedFile),
    expandedFileRevision: (Number(previousTab?.expandedFileRevision) || 0) + 1,
    reloadRevision: Number(previousTab?.reloadRevision) || 0,
    fileCount: Number.isFinite(Number(fileCount)) ? Number(fileCount) : 0,
  };
  return {
    ...source,
    changeTabsBySession: {
      ...(source.changeTabsBySession || {}),
      [sessionId]: tab,
    },
    activeTabBySession: {
      ...(source.activeTabBySession || {}),
      [sessionId]: key,
    },
    activeTabByView: {
      ...(source.activeTabByView || {}),
      [viewKey(scopeKey, sessionId)]: key,
    },
  };
}

// 后台任务页签:每个会话一个。taskId 是页签里正在看的任务(空 = 任务列表),
// 记在页签状态里,切到别的页签再切回来仍停在原处;从外部定位某个任务时传 taskId。
export function openBackgroundTasksTab(state, { scopeKey = '', sessionId = '', taskId } = {}) {
  if (!sessionId) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const key = backgroundTasksTabKey(sessionId);
  const previous = source.taskTabsBySession?.[sessionId];
  const tab = {
    key,
    type: PREVIEW_TAB_TYPES.BACKGROUND_TASKS,
    sessionId,
    taskId: taskId === undefined ? String(previous?.taskId || '') : String(taskId || ''),
  };
  return {
    ...source,
    taskTabsBySession: { ...(source.taskTabsBySession || {}), [sessionId]: tab },
    ...withSessionActiveTab(source, scopeKey, sessionId, key),
  };
}

// 页签内切换「列表 / 某个任务」,不改变激活页签。
export function updateBackgroundTasksTab(state, { sessionId = '', taskId = '' } = {}) {
  const source = state && typeof state === 'object' ? state : {};
  const previous = sessionId ? source.taskTabsBySession?.[sessionId] : null;
  const nextTaskId = String(taskId || '');
  if (!previous || previous.taskId === nextTaskId) return source;
  return {
    ...source,
    taskTabsBySession: {
      ...(source.taskTabsBySession || {}),
      [sessionId]: { ...previous, taskId: nextTaskId },
    },
  };
}

const EMPTY_CHANGE_SUMMARY = Object.freeze({
  fileCount: 0,
  totalAdditions: 0,
  totalDeletions: 0,
  hasChanges: false,
});

export function resolveSessionChangesTabContent(activeTab, {
  changeGroups = [],
  changeSummary = null,
  turnChangeSets = [],
} = {}) {
  const turnUserMessageId = String(activeTab?.turnUserMessageId || '');
  if (!turnUserMessageId) {
    return {
      groups: Array.isArray(changeGroups) ? changeGroups : [],
      summary: changeSummary,
      turnUserMessageId: '',
    };
  }

  const turn = Array.isArray(turnChangeSets)
    ? turnChangeSets.find((set) => set?.userMessageId === turnUserMessageId)
    : null;
  if (!turn) {
    return {
      groups: [],
      summary: EMPTY_CHANGE_SUMMARY,
      turnUserMessageId,
    };
  }
  return {
    groups: Array.isArray(turn.groups) ? turn.groups : [],
    summary: turn.summary && typeof turn.summary === 'object'
      ? turn.summary
      : EMPTY_CHANGE_SUMMARY,
    turnUserMessageId,
  };
}

export function openBrowserTab(state, {
  scopeKey = '',
  sessionId = '',
  pageId = '',
  title,
  favicon,
} = {}) {
  if (!sessionId || !pageId) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const key = browserTabKey(pageId);
  const stored = source.browserTabsBySession?.[sessionId];
  const existingTabs = Array.isArray(stored) ? stored : (stored ? [stored] : []);
  const existing = existingTabs.find((tab) => tab.pageId === pageId || tab.key === key);
  const normalizedTitle = normalizeBrowserTabTitle(title);
  const normalizedFavicon = normalizeBrowserTabFavicon(favicon);
  const nextTabs = existing
    ? (title === undefined && favicon === undefined
      ? existingTabs
      : existingTabs.map((tab) => {
        if (tab !== existing) return tab;
        const nextTitle = title === undefined ? tab.title : normalizedTitle;
        const nextFavicon = favicon === undefined ? (tab.favicon || '') : normalizedFavicon;
        return tab.title === nextTitle && (tab.favicon || '') === nextFavicon
          ? tab
          : { ...tab, title: nextTitle, favicon: nextFavicon };
      }))
    : [...existingTabs, {
      key,
      type: PREVIEW_TAB_TYPES.BROWSER,
      sessionId,
      pageId,
      title: normalizedTitle,
      favicon: normalizedFavicon,
    }];
  return {
    ...source,
    browserTabsBySession: {
      ...(source.browserTabsBySession || {}),
      [sessionId]: nextTabs,
    },
    activeTabBySession: {
      ...(source.activeTabBySession || {}),
      [sessionId]: key,
    },
    activeTabByView: {
      ...(source.activeTabByView || {}),
      [viewKey(scopeKey, sessionId)]: key,
    },
  };
}

export function updateBrowserTabMetadata(state, options = {}) {
  const { sessionId = '', pageId = '', title, favicon } = options;
  if (!sessionId || !pageId) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const stored = source.browserTabsBySession?.[sessionId];
  const tabs = Array.isArray(stored) ? stored : (stored ? [stored] : []);
  const key = browserTabKey(pageId);
  const hasTitle = Object.prototype.hasOwnProperty.call(options, 'title');
  const hasFavicon = Object.prototype.hasOwnProperty.call(options, 'favicon');
  if (!hasTitle && !hasFavicon) return source;
  const normalizedTitle = hasTitle ? normalizeBrowserTabTitle(title) : '';
  const normalizedFavicon = hasFavicon ? normalizeBrowserTabFavicon(favicon) : '';
  let changed = false;
  const nextTabs = tabs.map((tab) => {
    if (tab.pageId !== pageId && tab.key !== key) return tab;
    const nextTitle = hasTitle ? normalizedTitle : tab.title;
    const nextFavicon = hasFavicon ? normalizedFavicon : (tab.favicon || '');
    if (tab.title === nextTitle && (tab.favicon || '') === nextFavicon) return tab;
    changed = true;
    return { ...tab, title: nextTitle, favicon: nextFavicon };
  });
  if (!changed) return source;
  return {
    ...source,
    browserTabsBySession: {
      ...(source.browserTabsBySession || {}),
      [sessionId]: nextTabs,
    },
  };
}

// 把登记表里某会话的页面集合同步成该会话的浏览器页签:补缺、去已关闭、同步
// 标题与图标。不改动激活页签与顺序(激活由调用方决定);已不存在的页签经
// closePreviewTab 关闭,激活回退语义与手工关闭一致。输入未变化时返回原状态。
export function syncBrowserTabsForSession(state, { scopeKey = '', sessionId = '', pages = [] } = {}) {
  if (!sessionId) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const wanted = new Map();
  for (const page of Array.isArray(pages) ? pages : []) {
    const pageId = String(page?.pageId || page?.page_id || '');
    if (pageId && !wanted.has(pageId)) wanted.set(pageId, page);
  }
  const stored = source.browserTabsBySession?.[sessionId];
  const existingTabs = Array.isArray(stored) ? stored : (stored ? [stored] : []);
  let next = source;
  for (const tab of existingTabs) {
    if (wanted.has(tab.pageId)) continue;
    next = closePreviewTab(next, { scopeKey, sessionId, tabKey: tab.key });
  }
  for (const [pageId, page] of wanted) {
    const current = next.browserTabsBySession?.[sessionId];
    const tabs = Array.isArray(current) ? current : (current ? [current] : []);
    const existing = tabs.find((tab) => tab.pageId === pageId);
    if (existing) {
      next = updateBrowserTabMetadata(next, {
        sessionId,
        pageId,
        ...(page.title !== undefined ? { title: page.title } : {}),
        ...(page.favicon !== undefined ? { favicon: page.favicon } : {}),
      });
      continue;
    }
    next = {
      ...next,
      browserTabsBySession: {
        ...(next.browserTabsBySession || {}),
        [sessionId]: [...tabs, {
          key: browserTabKey(pageId),
          type: PREVIEW_TAB_TYPES.BROWSER,
          sessionId,
          pageId,
          title: normalizeBrowserTabTitle(page.title),
          favicon: normalizeBrowserTabFavicon(page.favicon),
        }],
      },
    };
  }
  return next;
}

export function updateBrowserTabTitle(state, options = {}) {
  return updateBrowserTabMetadata(state, {
    ...options,
    title: options.title,
  });
}

export function updateBrowserTabFavicon(state, options = {}) {
  return updateBrowserTabMetadata(state, {
    ...options,
    favicon: options.favicon,
  });
}

// 加号:每点一次开一个新的空白页签并激活。序号记在状态里,键不会重复。
export function openNewTab(state, { scopeKey = '', sessionId = '' } = {}) {
  const source = state && typeof state === 'object' ? state : {};
  const seq = (Number(source.toolTabSeq) || 0) + 1;
  const key = `new-tab:${seq}`;
  return {
    ...source,
    toolTabSeq: seq,
    toolTabsByView: withToolTabs(source, scopeKey, sessionId, [
      ...toolTabsForView(source, scopeKey, sessionId),
      { key, type: PREVIEW_TAB_TYPES.NEW_TAB },
    ]),
    activeTabByView: {
      ...(source.activeTabByView || {}),
      [viewKey(scopeKey, sessionId)]: key,
    },
  };
}

// 顶栏的右侧面板按钮把收着的面板打开时用:当前视图一个页签都没有,就开一个空白页签
// (打开看到的是「新标签页」,不是空面板);已经有页签时原样返回同一个对象。
export function openNewTabWhenEmpty(state, context = {}) {
  return visiblePreviewTabs(state, context).length > 0 ? state : openNewTab(state, context);
}

// shellId:建终端时选的终端类型(空 = 默认终端),重新打开关闭的终端页签时照它再建一个。
export function openTerminalTab(state, { scopeKey = '', sessionId = '', ptyId = '', title = '', shellId = '' } = {}) {
  if (!ptyId) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const key = previewTerminalTabKey(ptyId);
  const tabs = toolTabsForView(source, scopeKey, sessionId);
  const nextTabs = tabs.some((tab) => tab.key === key) ? tabs : [...tabs, {
    key,
    type: PREVIEW_TAB_TYPES.TERMINAL,
    ptyId: String(ptyId),
    title: String(title || '').trim(),
    exited: false,
    ...(shellId ? { shellId: String(shellId) } : {}),
  }];
  return {
    ...source,
    toolTabsByView: withToolTabs(source, scopeKey, sessionId, nextTabs),
    activeTabByView: {
      ...(source.activeTabByView || {}),
      [viewKey(scopeKey, sessionId)]: key,
    },
  };
}

// 终端页签上显示的名字。Windows 的 shell 默认把窗口标题设成自己的完整路径
// (C:\Program Files\PowerShell\7\pwsh.exe),页签上只留程序名;其它标题原样显示。
export function terminalTabLabel(title) {
  const value = String(title || '').trim();
  const match = /^(?:[A-Za-z]:)?[\\/](?:.*[\\/])?([^\\/]+)\.exe$/i.exec(value);
  return match ? match[1] : value;
}

// 终端里的程序改了标题、或进程退出时更新页签;内容没变返回原状态。
export function updateTerminalTab(state, { scopeKey = '', sessionId = '', ptyId = '', title, exited } = {}) {
  const source = state && typeof state === 'object' ? state : {};
  const key = previewTerminalTabKey(ptyId);
  const tabs = toolTabsForView(source, scopeKey, sessionId);
  const current = tabs.find((tab) => tab.key === key);
  if (!current) return source;
  const nextTitle = title === undefined ? current.title : (String(title || '').trim().slice(0, 200) || current.title);
  const nextExited = exited === undefined ? current.exited === true : exited === true;
  if (nextTitle === current.title && nextExited === (current.exited === true)) return source;
  return {
    ...source,
    toolTabsByView: withToolTabs(source, scopeKey, sessionId, tabs.map((tab) => (
      tab === current ? { ...tab, title: nextTitle, exited: nextExited } : tab
    ))),
  };
}

// 所有视图里终端页签占着的终端 id。控制台停靠区恢复终端时要跳过它们,
// 否则同一个终端会在两处各连一次。
export function previewTerminalPtyIds(state) {
  const ids = new Set();
  for (const tabs of Object.values(state?.toolTabsByView || {})) {
    if (!Array.isArray(tabs)) continue;
    for (const tab of tabs) {
      if (tab?.type === PREVIEW_TAB_TYPES.TERMINAL && tab.ptyId) ids.add(tab.ptyId);
    }
  }
  return ids;
}

export function sideChatPreviewTab(state, { scopeKey = '', sessionId = '' } = {}) {
  return toolTabsForView(state, scopeKey, sessionId)
    .find((tab) => tab.type === PREVIEW_TAB_TYPES.SIDE_CHAT) || null;
}

export function openSideChatTab(state, { scopeKey = '', sessionId = '' } = {}) {
  if (!sessionId) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const key = previewSideChatTabKey(sessionId);
  const tabs = toolTabsForView(source, scopeKey, sessionId);
  const nextTabs = tabs.some((tab) => tab.key === key)
    ? tabs
    : [...tabs, { key, type: PREVIEW_TAB_TYPES.SIDE_CHAT }];
  return {
    ...source,
    toolTabsByView: withToolTabs(source, scopeKey, sessionId, nextTabs),
    activeTabByView: {
      ...(source.activeTabByView || {}),
      [viewKey(scopeKey, sessionId)]: key,
    },
  };
}

// 空白页签里点了卡片:目标页签接替空白页签的位置并激活,空白页签关掉。
// 两个页签有一个不在当前视图里就原样返回(目标没开成时空白页签要留着)。
export function replacePreviewTab(state, { scopeKey = '', sessionId = '', fromKey = '', toKey = '' } = {}) {
  const source = state && typeof state === 'object' ? state : {};
  if (!fromKey || !toKey || fromKey === toKey) return source;
  const keys = visiblePreviewTabs(source, { scopeKey, sessionId }).map((tab) => tab.key);
  if (!keys.includes(fromKey) || !keys.includes(toKey)) return source;
  const order = keys.filter((key) => key !== toKey).map((key) => (key === fromKey ? toKey : key));
  const closed = closePreviewTab(source, { scopeKey, sessionId, tabKey: fromKey });
  return activatePreviewTab({
    ...closed,
    tabOrderByView: {
      ...(closed.tabOrderByView || {}),
      [viewKey(scopeKey, sessionId)]: order,
    },
  }, { scopeKey, sessionId, tabKey: toKey });
}

export function simulatorTabsForSession(state, sessionId = '') {
  const stored = sessionId ? state?.simulatorTabsBySession?.[sessionId] : null;
  return Array.isArray(stored) ? stored : [];
}

function withSimulatorTabs(source, sessionId, tabs) {
  const next = { ...(source.simulatorTabsBySession || {}) };
  if (tabs.length > 0) next[sessionId] = tabs;
  else delete next[sessionId];
  return next;
}

function withSessionActiveTab(source, scopeKey, sessionId, key) {
  return {
    activeTabBySession: {
      ...(source.activeTabBySession || {}),
      [sessionId]: key,
    },
    activeTabByView: {
      ...(source.activeTabByView || {}),
      [viewKey(scopeKey, sessionId)]: key,
    },
  };
}

// 打开(或聚焦)某台模拟器的页签。focus=false 只在缺失时补开,不抢当前激活页签。
export function openSimulatorTab(state, {
  scopeKey = '',
  sessionId = '',
  udid = '',
  title,
  focus = true,
} = {}) {
  if (!sessionId) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const key = simulatorTabKey(udid);
  const tabs = simulatorTabsForSession(source, sessionId);
  const existing = tabs.find((tab) => tab.key === key);
  const nextTitle = String(title || '').trim();
  let nextTabs = tabs;
  if (!existing) {
    nextTabs = [...tabs, {
      key,
      type: PREVIEW_TAB_TYPES.SIMULATOR,
      sessionId,
      udid: String(udid || ''),
      title: nextTitle || defaultSimulatorTabTitle(),
    }];
  } else if (nextTitle && existing.title !== nextTitle) {
    nextTabs = tabs.map((tab) => (tab === existing ? { ...tab, title: nextTitle } : tab));
  }
  if (nextTabs === tabs && !focus) return source;
  return {
    ...source,
    simulatorTabsBySession: withSimulatorTabs(source, sessionId, nextTabs),
    ...(focus ? withSessionActiveTab(source, scopeKey, sessionId, key) : {}),
  };
}

// 把一个模拟器页签换成另一台设备(选择页选定设备、工具栏切换设备)。位置与激活态
// 跟着走;目标设备已有页签时关掉当前这个并聚焦已有的。
export function retargetSimulatorTab(state, {
  scopeKey = '',
  sessionId = '',
  tabKey = '',
  udid = '',
  title,
} = {}) {
  if (!sessionId || !tabKey || !udid) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const tabs = simulatorTabsForSession(source, sessionId);
  const index = tabs.findIndex((tab) => tab.key === tabKey);
  if (index < 0) return source;
  const nextKey = simulatorTabKey(udid);
  if (nextKey === tabKey) return openSimulatorTab(source, { scopeKey, sessionId, udid, title });
  if (tabs.some((tab) => tab.key === nextKey)) {
    const closed = closePreviewTab(source, { scopeKey, sessionId, tabKey });
    return openSimulatorTab(closed, { scopeKey, sessionId, udid, title });
  }
  const nextTabs = tabs.slice();
  nextTabs[index] = {
    key: nextKey,
    type: PREVIEW_TAB_TYPES.SIMULATOR,
    sessionId,
    udid,
    title: String(title || '').trim() || defaultSimulatorTabTitle(),
  };
  const renameOrder = (orderMap) => Object.fromEntries(Object.entries(orderMap || {})
    .map(([view, order]) => [view, Array.isArray(order)
      ? order.map((key) => (key === tabKey ? nextKey : key))
      : order]));
  const wasActive = activePreviewTab(source, { scopeKey, sessionId })?.key === tabKey;
  return {
    ...source,
    simulatorTabsBySession: withSimulatorTabs(source, sessionId, nextTabs),
    tabOrderByView: renameOrder(source.tabOrderByView),
    ...(wasActive ? withSessionActiveTab(source, scopeKey, sessionId, nextKey) : {}),
  };
}

export function closeSimulatorTab(state, { scopeKey = '', sessionId = '', udid = '' } = {}) {
  return closePreviewTab(state, { scopeKey, sessionId, tabKey: simulatorTabKey(udid) });
}

// git 级变更详情页签(仿 openSessionChangesTab):同一 session 单页签,
// 点不同文件只更新 expandedFile + 自增 revision(触发详情栏滚动/展开),
// cwd/base 决定详情栏拉哪一份 diff。
export function openGitChangesTab(state, {
  scopeKey = '',
  sessionId = '',
  cwd = '',
  base,
  expandedFile = '',
  fileCount,
} = {}) {
  if (!sessionId) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const key = gitChangesTabKey(sessionId);
  const previousTab = source.changeTabsBySession?.[sessionId];
  const previousIsGit = previousTab?.type === PREVIEW_TAB_TYPES.GIT_CHANGES;
  // base 缺省(在详情栏内点文件仅换展开文件时)保留页签原 base,别把比较基线清空。
  const nextBase = base !== undefined ? base : (previousIsGit ? previousTab?.base : '') || '';
  const nextFileCount = fileCount !== undefined
    ? (Number.isFinite(Number(fileCount)) ? Number(fileCount) : 0)
    : (previousIsGit ? (previousTab?.fileCount || 0) : 0);
  const tab = {
    key,
    type: PREVIEW_TAB_TYPES.GIT_CHANGES,
    sessionId,
    cwd: cwd || (previousIsGit ? previousTab?.cwd : '') || '',
    base: nextBase,
    expandedFile: normalizeTreePath(expandedFile),
    expandedFileRevision: (Number(previousIsGit ? previousTab?.expandedFileRevision : 0) || 0) + 1,
    reloadRevision: Number(previousIsGit ? previousTab?.reloadRevision : 0) || 0,
    fileCount: nextFileCount,
  };
  return {
    ...source,
    changeTabsBySession: {
      ...(source.changeTabsBySession || {}),
      [sessionId]: tab,
    },
    activeTabBySession: {
      ...(source.activeTabBySession || {}),
      [sessionId]: key,
    },
    activeTabByView: {
      ...(source.activeTabByView || {}),
      [viewKey(scopeKey, sessionId)]: key,
    },
  };
}

// 详情刷新与文件树刷新是两套独立生命周期。同一路径/同一变更页签需要在不
// 关闭 tab 的前提下重新读取，因此只递增目标 tab 自己的 reloadRevision。
export function refreshPreviewTab(state, {
  scopeKey = '',
  sessionId = '',
  tabKey = '',
} = {}) {
  if (!tabKey) return state || {};
  const source = state && typeof state === 'object' ? state : {};

  if (tabKey.startsWith('file:')) {
    const tabs = source.fileTabsByView?.[viewKey(scopeKey, sessionId)] || [];
    if (!tabs.some((tab) => tab.key === tabKey)) return source;
    return {
      ...source,
      fileTabsByView: {
        ...(source.fileTabsByView || {}),
        [viewKey(scopeKey, sessionId)]: tabs.map((tab) => (tab.key === tabKey
          ? (previewTabHasUnsavedDraft(tab)
            ? {
              ...tab,
              edit: {
                ...tab.edit,
                externalChanged: true,
                error: tab.edit?.error || '',
              },
            }
            : { ...tab, reloadRevision: (Number(tab.reloadRevision) || 0) + 1 })
          : tab)),
      },
    };
  }

  if (isChangeTabKey(tabKey) && sessionId) {
    const tab = source.changeTabsBySession?.[sessionId];
    if (!tab || tab.key !== tabKey) return source;
    return {
      ...source,
      changeTabsBySession: {
        ...(source.changeTabsBySession || {}),
        [sessionId]: {
          ...tab,
          reloadRevision: (Number(tab.reloadRevision) || 0) + 1,
        },
      },
    };
  }

  return source;
}

// 更新已打开的 git 变更页签的 base / fileCount,不动 expandedFile / revision
// (基线切换或文件数刷新时用)。页签不存在或不是 git 类型则原样返回。
export function updateGitChangesTab(state, {
  sessionId = '',
  base,
  fileCount,
} = {}) {
  if (!sessionId) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const existing = source.changeTabsBySession?.[sessionId];
  if (!existing || existing.type !== PREVIEW_TAB_TYPES.GIT_CHANGES) return source;
  const nextTab = { ...existing };
  if (base !== undefined) nextTab.base = base;
  if (fileCount !== undefined) {
    nextTab.fileCount = Number.isFinite(Number(fileCount)) ? Number(fileCount) : existing.fileCount;
  }
  return {
    ...source,
    changeTabsBySession: {
      ...(source.changeTabsBySession || {}),
      [sessionId]: nextTab,
    },
  };
}

export function updateSessionChangesTab(state, {
  sessionId = '',
  fileCount = 0,
} = {}) {
  if (!sessionId) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const existing = source.changeTabsBySession?.[sessionId];
  // 只更新会话级 hunks 页签;git 页签共用同一槽位,别被会话变更计数误改
  // (git 文件数由 GitChangesPanel 自己经 updateGitChangesTab 推送)。
  if (!existing || existing.type !== PREVIEW_TAB_TYPES.SESSION_CHANGES) return source;
  return {
    ...source,
    changeTabsBySession: {
      ...(source.changeTabsBySession || {}),
      [sessionId]: {
        ...existing,
        fileCount: existing.turnUserMessageId
          ? existing.fileCount
          : (Number.isFinite(Number(fileCount)) ? Number(fileCount) : 0),
      },
    },
  };
}

export function reorderPreviewTab(state, {
  scopeKey = '',
  sessionId = '',
  sourceKey = '',
  targetKey = '',
  placement = 'before',
} = {}) {
  const source = state && typeof state === 'object' ? state : {};
  if (!sourceKey || !targetKey || sourceKey === targetKey) return source;
  const tabs = visiblePreviewTabs(source, { scopeKey, sessionId });
  const keys = tabs.map((tab) => tab.key);
  if (!keys.includes(sourceKey) || !keys.includes(targetKey)) return source;

  const withoutSource = keys.filter((key) => key !== sourceKey);
  const targetIndex = withoutSource.indexOf(targetKey);
  if (targetIndex < 0) return source;
  const insertIndex = placement === 'after' ? targetIndex + 1 : targetIndex;
  const nextOrder = [
    ...withoutSource.slice(0, insertIndex),
    sourceKey,
    ...withoutSource.slice(insertIndex),
  ];

  return {
    ...source,
    tabOrderByView: {
      ...(source.tabOrderByView || {}),
      [viewKey(scopeKey, sessionId)]: nextOrder,
    },
  };
}

export function closePreviewTab(state, { scopeKey = '', sessionId = '', tabKey = '' } = {}) {
  if (!tabKey) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const visibleBeforeClose = visiblePreviewTabs(source, { scopeKey, sessionId });
  if (!visibleBeforeClose.some((tab) => tab.key === tabKey)) return source;
  const activeKey = activePreviewTab(source, { scopeKey, sessionId })?.key;
  if (tabKey.startsWith('file:')) {
    const tabs = source.fileTabsByView?.[viewKey(scopeKey, sessionId)] || [];
    const nextTabs = tabs.filter((tab) => tab.key !== tabKey);
    const nextFileTabs = { ...(source.fileTabsByView || {}) };
    if (nextTabs.length > 0) nextFileTabs[viewKey(scopeKey, sessionId)] = nextTabs;
    else delete nextFileTabs[viewKey(scopeKey, sessionId)];
    const nextVisibleActive = nextActiveAfterClose(visibleBeforeClose, tabKey, activeKey);
    return {
      ...source,
      fileTabsByView: nextFileTabs,
      activeTabByView: {
        ...(source.activeTabByView || {}),
        [viewKey(scopeKey, sessionId)]: nextVisibleActive,
      },
      tabOrderByView: removeKeysFromOrders(source.tabOrderByView, [tabKey]),
    };
  }
  if (isChangeTabKey(tabKey)) {
    const nextChangeTabs = { ...(source.changeTabsBySession || {}) };
    delete nextChangeTabs[sessionId];
    const nextActive = { ...(source.activeTabBySession || {}) };
    delete nextActive[sessionId];
    const nextActiveByView = { ...(source.activeTabByView || {}) };
    nextActiveByView[viewKey(scopeKey, sessionId)] = nextActiveAfterClose(
      visibleBeforeClose,
      tabKey,
      activeKey,
    );
    return {
      ...source,
      changeTabsBySession: nextChangeTabs,
      activeTabBySession: nextActive,
      activeTabByView: nextActiveByView,
      tabOrderByView: removeKeysFromOrders(source.tabOrderByView, [tabKey]),
    };
  }
  if (isBackgroundTasksTabKey(tabKey) && sessionId) {
    const nextTaskTabs = { ...(source.taskTabsBySession || {}) };
    delete nextTaskTabs[sessionId];
    const nextActive = { ...(source.activeTabBySession || {}) };
    const nextVisibleActive = nextActiveAfterClose(visibleBeforeClose, tabKey, activeKey);
    if (isSessionScopedTabKey(nextVisibleActive)) nextActive[sessionId] = nextVisibleActive;
    else delete nextActive[sessionId];
    return {
      ...source,
      taskTabsBySession: nextTaskTabs,
      activeTabBySession: nextActive,
      activeTabByView: {
        ...(source.activeTabByView || {}),
        [viewKey(scopeKey, sessionId)]: nextVisibleActive,
      },
      tabOrderByView: removeKeysFromOrders(source.tabOrderByView, [tabKey]),
    };
  }
  if (isBrowserTabKey(tabKey) && sessionId) {
    const nextBrowserTabs = { ...(source.browserTabsBySession || {}) };
    const stored = nextBrowserTabs[sessionId];
    const tabs = Array.isArray(stored) ? stored : (stored ? [stored] : []);
    const remaining = tabs.filter((tab) => tab.key !== tabKey);
    if (remaining.length > 0) nextBrowserTabs[sessionId] = remaining;
    else delete nextBrowserTabs[sessionId];
    const nextActive = { ...(source.activeTabBySession || {}) };
    const nextActiveByView = { ...(source.activeTabByView || {}) };
    const nextVisibleActive = nextActiveAfterClose(
      visibleBeforeClose,
      tabKey,
      activeKey,
    );
    nextActiveByView[viewKey(scopeKey, sessionId)] = nextVisibleActive;
    if (isSessionScopedTabKey(nextVisibleActive)) {
      nextActive[sessionId] = nextVisibleActive;
    } else {
      delete nextActive[sessionId];
    }
    return {
      ...source,
      browserTabsBySession: nextBrowserTabs,
      activeTabBySession: nextActive,
      activeTabByView: nextActiveByView,
      tabOrderByView: removeKeysFromOrders(source.tabOrderByView, [tabKey]),
    };
  }
  if (isToolTabKey(tabKey)) {
    const remaining = toolTabsForView(source, scopeKey, sessionId).filter((tab) => tab.key !== tabKey);
    const nextVisibleActive = nextActiveAfterClose(visibleBeforeClose, tabKey, activeKey);
    const nextActive = { ...(source.activeTabBySession || {}) };
    if (sessionId) {
      if (isSessionScopedTabKey(nextVisibleActive)) nextActive[sessionId] = nextVisibleActive;
      else delete nextActive[sessionId];
    }
    return {
      ...source,
      toolTabsByView: withToolTabs(source, scopeKey, sessionId, remaining),
      activeTabBySession: nextActive,
      activeTabByView: {
        ...(source.activeTabByView || {}),
        [viewKey(scopeKey, sessionId)]: nextVisibleActive,
      },
      tabOrderByView: removeKeysFromOrders(source.tabOrderByView, [tabKey]),
    };
  }
  if (isSimulatorTabKey(tabKey) && sessionId) {
    const remaining = simulatorTabsForSession(source, sessionId).filter((tab) => tab.key !== tabKey);
    const nextActive = { ...(source.activeTabBySession || {}) };
    const nextVisibleActive = nextActiveAfterClose(visibleBeforeClose, tabKey, activeKey);
    if (isSessionScopedTabKey(nextVisibleActive)) nextActive[sessionId] = nextVisibleActive;
    else delete nextActive[sessionId];
    return {
      ...source,
      simulatorTabsBySession: withSimulatorTabs(source, sessionId, remaining),
      activeTabBySession: nextActive,
      activeTabByView: {
        ...(source.activeTabByView || {}),
        [viewKey(scopeKey, sessionId)]: nextVisibleActive,
      },
      tabOrderByView: removeKeysFromOrders(source.tabOrderByView, [tabKey]),
    };
  }
  return source;
}

export function closeVisiblePreviewTabs(state, { scopeKey = '', sessionId = '' } = {}) {
  const source = state && typeof state === 'object' ? state : {};
  const closedKeys = visiblePreviewTabs(source, { scopeKey, sessionId }).map((tab) => tab.key);
  const nextFileTabs = { ...(source.fileTabsByView || {}) };
  const nextActiveByView = { ...(source.activeTabByView || {}) };
  delete nextFileTabs[viewKey(scopeKey, sessionId)];
  delete nextActiveByView[viewKey(scopeKey, sessionId)];
  const nextToolTabs = withToolTabs(source, scopeKey, sessionId, []);

  const nextChangeTabs = { ...(source.changeTabsBySession || {}) };
  const nextBrowserTabs = { ...(source.browserTabsBySession || {}) };
  const nextSimulatorTabs = { ...(source.simulatorTabsBySession || {}) };
  const nextTaskTabs = { ...(source.taskTabsBySession || {}) };
  const nextActiveBySession = { ...(source.activeTabBySession || {}) };
  if (sessionId) {
    delete nextChangeTabs[sessionId];
    delete nextTaskTabs[sessionId];
    delete nextBrowserTabs[sessionId];
    delete nextSimulatorTabs[sessionId];
    delete nextActiveBySession[sessionId];
  }

  return {
    ...source,
    fileTabsByView: nextFileTabs,
    toolTabsByView: nextToolTabs,
    changeTabsBySession: nextChangeTabs,
    browserTabsBySession: nextBrowserTabs,
    simulatorTabsBySession: nextSimulatorTabs,
    taskTabsBySession: nextTaskTabs,
    activeTabBySession: nextActiveBySession,
    activeTabByView: nextActiveByView,
    tabOrderByView: removeKeysFromOrders(source.tabOrderByView, closedKeys),
  };
}

export function closeVisiblePreviewTabsConfirmationMessage(tabCount = 0) {
  const count = Number(tabCount);
  if (!Number.isFinite(count) || count <= 0) return '';
  return `关闭预览面板会关闭当前预览区域的全部 ${count} 个标签页。是否继续？`;
}

export function closeOtherPreviewTabs(state, { scopeKey = '', sessionId = '', tabKey = '' } = {}) {
  if (!tabKey) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const visible = visiblePreviewTabs(source, { scopeKey, sessionId });
  if (!visible.some((tab) => tab.key === tabKey)) return source;
  const closedKeys = visible.filter((tab) => tab.key !== tabKey).map((tab) => tab.key);
  if (closedKeys.length === 0) return source;
  let next = source;
  for (const key of closedKeys) {
    next = closePreviewTab(next, { scopeKey, sessionId, tabKey: key });
  }
  return {
    ...next,
    activeTabByView: {
      ...(next.activeTabByView || {}),
      [viewKey(scopeKey, sessionId)]: tabKey,
    },
  };
}

export function closePreviewTabsToRight(state, { scopeKey = '', sessionId = '', tabKey = '' } = {}) {
  if (!tabKey) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  const visible = visiblePreviewTabs(source, { scopeKey, sessionId });
  const index = visible.findIndex((tab) => tab.key === tabKey);
  if (index < 0 || index >= visible.length - 1) return source;
  const closedKeys = visible.slice(index + 1).map((tab) => tab.key);
  let next = source;
  for (const key of closedKeys) {
    next = closePreviewTab(next, { scopeKey, sessionId, tabKey: key });
  }
  return next;
}

export function activatePreviewTab(state, { scopeKey = '', sessionId = '', tabKey = '' } = {}) {
  if (!tabKey) return state || {};
  const source = state && typeof state === 'object' ? state : {};
  if (!visiblePreviewTabs(source, { scopeKey, sessionId }).some((tab) => tab.key === tabKey)) return source;
  if (isSessionScopedTabKey(tabKey) && sessionId) {
    return {
      ...source,
      activeTabBySession: {
        ...(source.activeTabBySession || {}),
        [sessionId]: tabKey,
      },
      activeTabByView: {
        ...(source.activeTabByView || {}),
        [viewKey(scopeKey, sessionId)]: tabKey,
      },
    };
  }
  if (scopeKey || isToolTabKey(tabKey)) {
    return {
      ...source,
      activeTabByView: {
        ...(source.activeTabByView || {}),
        [viewKey(scopeKey, sessionId)]: tabKey,
      },
    };
  }
  return source;
}
