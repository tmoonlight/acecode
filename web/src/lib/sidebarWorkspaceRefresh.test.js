import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';
import { setImmediate as nextTask } from 'node:timers/promises';
import { parseSync } from '@babel/core';
import * as workspaceSessions from './sidebarWorkspaceSessions.js';
import * as sidebarSessions from './sidebarSessions.js';
import * as sidebarTree from './sidebarSessionTree.js';
import * as sessionBatch from './sidebarSessionBatch.js';
import { sidebarSessionLoadKey } from './sidebarSessionLoadPool.js';
import { sidebarSelectionKey } from './sidebarSessionSelection.js';
import * as pinnedSessions from './pinnedSessions.js';
import * as auxiliaryFetch from './sidebarAuxiliaryFetch.js';
import { createSidebarTaskListPoll } from './sidebarTaskListPoll.js';
import * as taskPaging from './sidebarTaskPaging.js';
import { applyStatusUpdate } from './sessionStatus.js';
import { createWorkspaceFolderOrderController } from './workspaceFolderOrder.js';
import { noteActiveWorkspaces } from './sidebarSort.js';
import { commitIfChanged, structurallyEqual } from './structuralState.js';

// Execute the production callbacks, including the await boundaries and state
// setters. Testing only the sequence helper cannot expose a check before a later
// await, or a background request invalidating a pending user full-list request.
const source = readFileSync(new URL('../components/Sidebar.jsx', import.meta.url), 'utf8');
const ast = parseSync(source, { configFile: false, babelrc: false, parserOpts: { plugins: ['jsx'] } });
const component = ast.program.body.map((node) => node.declaration || node)
  .find((node) => node.id?.name === 'Sidebar');
assert.ok(component, 'Missing production Sidebar');
const declarations = component.body.body.flatMap((statement) => statement.declarations || []);

function installCallback(context, name) {
  const declaration = declarations.find((node) => node.id.name === name);
  assert.ok(['useCallback', 'useStableCallback'].includes(declaration?.init.callee?.name),
    `Missing production callback ${name}`);
  const callback = declaration.init.arguments[0];
  vm.runInContext(`${name} = (${source.slice(callback.start, callback.end)})`, context);
}

function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((yes, no) => { resolve = yes; reject = no; });
  return { promise, resolve, reject };
}

function sessions(count, prefix = 'session') {
  return Array.from({ length: count }, (_, i) => ({
    id: `${prefix}-${i}`, workspace_hash: 'w', title: `${prefix} ${i}`,
    updated_at: new Date(Date.UTC(2026, 8, 20, 0, count - i)).toISOString(),
  }));
}

const compactPage = () => ({ sessions: sessions(5), total: 20, has_more: true });

function fixture({
  initialSessions = sessions(5), loaded = true, noWorkspace, pinned, cachedPinnedIds = [],
  workspaceList, otherWorkspaces = [], noWorkspaceResponses = [], taskSort = 'manual',
} = {}) {
  const workspace = { hash: 'w', cwd: '/fixture', active: true };
  const state = {
    sessions: initialSessions,
    loading: new Set(), loaded: new Set(loaded ? ['w'] : []), fullyLoaded: new Set(), failed: new Set(),
    totals: new Map(), statuses: new Map(), workspaces: [workspace, ...otherWorkspaces],
    expandedSessionLists: new Map(),
    retainedSyncs: [],
    noWorkspaceQueries: [],
    taskOverflow: [],
    expandedSessionGroups: new Map(),
    badgeScopes: [],
  };
  const requests = [];
  const context = vm.createContext({
    Map, Set, Array, Promise, setTimeout,
    window: { setTimeout, clearTimeout }, setExpandingSessionLists() {},
    ...workspaceSessions, ...sidebarSessions, ...sidebarTree, ...pinnedSessions, ...auxiliaryFetch, ...taskPaging,
    applyStatusUpdate, commitIfChanged, setWorkspaceActivity() {}, noteActiveWorkspaces,
    workspaces: state.workspaces, activeWorkspaceHash: 'w',
    revealTarget: { noWorkspace: false, workspaceHash: 'w' },
    api: {
      listWorkspaces: () => workspaceList?.promise || Promise.resolve([workspace, ...otherWorkspaces]),
      listSidebarSessions: (hash, query) => {
        if (!hash) {
          state.noWorkspaceQueries.push(query);
          if (noWorkspaceResponses.length) {
            // 函数项在取用时才执行(用来给出一个失败的请求)。
            const next = noWorkspaceResponses.shift();
            return typeof next === 'function' ? next() : Promise.resolve(next);
          }
          return noWorkspace?.promise || Promise.resolve([]);
        }
        const request = { hash, query, ...deferred() };
        requests.push(request);
        return request.promise;
      },
      getPinnedSessions: () => pinned?.promise || Promise.resolve({ session_ids: cachedPinnedIds }),
      getNoWorkspacePinnedSessions: async () => ({ session_ids: [] }),
      getPinnedSessionOrder: async () => ({ items: [] }),
    },
    hasDesktopBridge: () => false,
    desktopTaskbarBadge: {
      retainWorkspaces() {},
      replaceScope(scope, rows) { state.badgeScopes.push({ scope, ids: rows.map((row) => row.id) }); },
    },
    toast() {}, tr: (text) => text,
    desktopTaskbarBadgeAvailable: () => false,
    connection: { subscribeWorkspaceStatus() {} },
    refreshOpencodeImportPreview: async () => {},
    syncRetainedSessionIds(ids) { state.retainedSyncs.push(ids); }, cancelSessionSelection() {}, onOpenHome() {}, onBeforeNavigate: null,
    sidebarTreeOptions: (scope, limit) => ({ limit }),
    setPinnedMap: (value) => { context.pinnedByWorkspaceRef.current = value; },
    setPinnedOrder: (value) => { context.pinnedOrderItemsRef.current = value; },
    updateExpanded: (updater) => { context.expandedRef.current = updater(context.expandedRef.current); },
    setActiveWorkspaceHash: (value) => { context.activeWorkspaceHash = value; },
  });
  const refs = {
    sessionsRef: state.sessions,
    expandedSessionListsRef: state.expandedSessionLists,
    sessionLoadedWorkspacesRef: state.loaded,
    sessionFullyLoadedWorkspacesRef: state.fullyLoaded,
    workspaceSessionLoadSeqRef: new Map(),
    pendingWorkspaceLoadsRef: new Map(),
    refreshingRef: false, pendingRefreshHashRef: '',
    treeSavingRef: false, treeRevisionRef: 0, batchOperationRef: false,
    archiveOperationsRef: new Set(),
    refreshSelectionRef: { activeWorkspaceHash: 'w', revealTarget: { noWorkspace: false, workspaceHash: 'w' } },
    expandedRef: new Set(['w']),
    workspaceCollapseAllRef: false, userCollapsedWorkspacesRef: new Set(),
    sessionListDisclosureCompactRef: new Set(),
    opencodePreviewProbedRef: new Set(),
    pinnedByWorkspaceRef: new Map([['w', cachedPinnedIds]]), pinnedOrderItemsRef: [],
    taskListPollRef: createSidebarTaskListPoll(),
    taskSortRef: taskSort, taskOverflowRef: state.taskOverflow,
    expandedSessionGroupsRef: state.expandedSessionGroups,
  };
  for (const [name, current] of Object.entries(refs)) context[name] = { current };
  // structural = 生产代码里用 useStructuralState 声明的状态:内容不变时不写入。
  // state.writes 记录真正写入 React 状态的次数。
  state.writes = {};
  for (const [setter, key, ref, structural] of [
    ['setSessions', 'sessions', 'sessionsRef', true],
    ['setSessionLoadingWorkspaces', 'loading', undefined, true],
    ['setSessionFailedWorkspaces', 'failed', undefined, true],
    ['setSessionLoadedWorkspaces', 'loaded', 'sessionLoadedWorkspacesRef'],
    ['setSessionFullyLoadedWorkspaces', 'fullyLoaded', 'sessionFullyLoadedWorkspacesRef'],
    ['setSessionListTotals', 'totals', undefined, true],
    ['setStatusBySession', 'statuses', undefined, true],
    ['setWorkspaces', 'workspaces', undefined, true],
    ['setExpandedSessionLists', 'expandedSessionLists', 'expandedSessionListsRef'],
    ['setExpandedSessionGroups', 'expandedSessionGroups', 'expandedSessionGroupsRef'],
    ['setTaskOverflow', 'taskOverflow', 'taskOverflowRef', true],
  ]) {
    context[setter] = (update) => {
      const next = typeof update === 'function' ? update(state[key]) : update;
      if (structural && structurallyEqual(state[key], next)) return;
      state.writes[key] = (state.writes[key] || 0) + 1;
      state[key] = next;
      if (ref) context[ref].current = state[key];
      if (key === 'workspaces') context.workspaces = state[key];
      if (key === 'fullyLoaded') context.sessionFullyLoadedWorkspaces = state[key];
      if (key === 'loaded') context.sessionLoadedWorkspaces = state[key];
    };
  }
  context.sessionFullyLoadedWorkspaces = state.fullyLoaded;
  context.sessionLoadedWorkspaces = state.loaded;
  context.NO_WORKSPACE_SESSION_LIST_KEY = pinnedSessions.NO_WORKSPACE_PIN_SCOPE;
  context.workspaceOrderControllerRef = { current: createWorkspaceFolderOrderController({
    getWorkspaces: () => state.workspaces,
    setWorkspaces: context.setWorkspaces,
    save: async (hashes) => ({ hashes }),
  }) };
  for (const name of ['isNoWorkspaceSession', 'normalizeNoWorkspaceSession', 'normalizeWorkspaceSession']) {
    const node = ast.program.body.find((item) => item.type === 'FunctionDeclaration' && item.id.name === name);
    assert.ok(node, `Missing production helper ${name}`);
    vm.runInContext(source.slice(node.start, node.end), context);
  }
  context.treeApplyRef = { current: null };
  for (const name of [
    'setSessionWorkspaceLoading', 'noteSessionWorkspaceLoadResult', 'setSessionWorkspacesLoaded',
    'markWorkspaceSessionsFullyLoaded', 'taskListLimit', 'acceptSidebarTreePage',
    'applyWorkspaceSessionList', 'acceptTaskPage', 'loadWorkspaceSessions', 'loadTaskPage',
    'toggleSessionListExpanded', 'refresh', 'onActivate',
    'invalidateArchiveLists', 'refreshArchivedScope',
  ]) installCallback(context, name);
  // 整页替换的那条路(拖动、归档、展开显示都走它)在组件里是一条赋值语句,同样执行生产代码。
  const applyAssignment = component.body.body.map((statement) => statement.expression)
    .find((expression) => expression?.type === 'AssignmentExpression'
      && source.slice(expression.left.start, expression.left.end) === 'treeApplyRef.current');
  assert.ok(applyAssignment, 'Missing production treeApplyRef assignment');
  vm.runInContext(`treeApplyRef.current = (${source.slice(applyAssignment.right.start, applyAssignment.right.end)})`, context);
  return { context, state, requests, workspace };
}

const tests = [];
function test(name, run) { tests.push({ name, run }); }

test('an old compact result cannot overwrite a full load while waiting for no-workspace sessions', async () => {
  const noWorkspace = deferred();
  const { context, state, requests } = fixture({ noWorkspace });
  const refresh = context.refresh();
  await nextTask();
  assert.equal(requests.length, 1);
  assert.equal(requests[0].query.limit, 5);
  requests[0].resolve({ ...compactPage(), total: 99 });
  await nextTask();
  const full = context.loadWorkspaceSessions('w', { visibleCount: 20 });
  requests[1].resolve(sessions(20));
  await full;
  assert.equal(state.sessions.length, 20, 'user full load commits before the old refresh resumes');
  noWorkspace.resolve([]);
  await refresh;
  assert.equal(state.sessions.length, 20);
  assert.equal(state.totals.get('w'), 20);
  assert.equal(state.fullyLoaded.has('w'), true);
});

test('a periodic refresh reuses a pending user full load instead of superseding it with five rows', async () => {
  const { context, state, requests } = fixture();
  const full = context.loadWorkspaceSessions('w', { visibleCount: 20 });
  const refresh = context.refresh();
  await nextTask();
  // Resolve a compact request too on the unfixed PR, exposing the resulting
  // five-row list without hanging the regression test.
  requests.slice(1).forEach((request) => request.resolve(compactPage()));
  requests[0].resolve(sessions(20));
  await Promise.all([full, refresh]);
  assert.equal(state.sessions.length, 20);
  assert.equal(state.fullyLoaded.has('w'), true);
  assert.equal(requests.length, 1, 'background refresh must share the full request');
});

test('reactivating an already loaded empty workspace exits loading after the current request settles', async () => {
  const { context, state, requests, workspace } = fixture({ initialSessions: [] });
  const productionRefresh = context.refresh;
  let refresh;
  context.refresh = (...args) => { refresh = productionRefresh(...args); return refresh; };
  await context.onActivate(workspace);
  await nextTask();
  assert.equal(state.loading.has('w'), true);
  assert.equal(requests.length, 1);
  requests[0].resolve([]);
  await refresh;
  assert.equal(state.loading.has('w'), false);
  assert.equal(state.loaded.has('w'), true);
  assert.equal(state.sessions.length, 0);
});

test('an old refresh cannot clear the loading indicator of a newer pending full request', async () => {
  const { context, state, requests } = fixture({ initialSessions: [], loaded: false });
  const refresh = context.refresh();
  await nextTask();
  const full = context.loadWorkspaceSessions('w', { visibleCount: 20 });
  requests[0].resolve(compactPage());
  await refresh;
  assert.equal(state.loading.has('w'), true, 'new full request still owns loading');
  requests[1].resolve(sessions(20));
  await full;
  assert.equal(state.loading.has('w'), false);
  assert.equal(state.sessions.length, 20);
});

test('a failed current request also clears activation loading for an already loaded empty workspace', async () => {
  const { context, state, requests, workspace } = fixture({ initialSessions: [] });
  const productionRefresh = context.refresh;
  let refresh;
  context.refresh = (...args) => { refresh = productionRefresh(...args); return refresh; };
  await context.onActivate(workspace);
  await nextTask();
  assert.equal(requests.length, 1);
  requests[0].reject(new Error('unavailable'));
  await refresh;
  assert.equal(state.loading.has('w'), false);
  assert.equal(state.loaded.has('w'), true);
  assert.equal(state.sessions.length, 0);
});

test('a failed shared full request retains cached rows and permits a later retry', async () => {
  const { context, state, requests } = fixture();
  const full = context.loadWorkspaceSessions('w', { visibleCount: 20 });
  const refresh = context.refresh();
  await nextTask();
  requests.slice(1).forEach((request) => request.reject(new Error('unavailable')));
  requests[0].reject(new Error('unavailable'));
  await Promise.all([full, refresh]);
  assert.equal(state.sessions.length, 5);
  assert.equal(state.fullyLoaded.has('w'), false);
  assert.equal(state.loading.has('w'), false);
  const beforeRetry = requests.length;
  const retry = context.loadWorkspaceSessions('w', { visibleCount: 20 });
  assert.equal(requests.length, beforeRetry + 1);
  requests.at(-1).resolve(sessions(20));
  await retry;
  assert.equal(state.sessions.length, 20);
  assert.equal(state.fullyLoaded.has('w'), true);
});

test('settling an earlier full request does not remove a later full request from refresh sharing', async () => {
  const { context, state, requests } = fixture();
  const first = context.loadWorkspaceSessions('w', { visibleCount: 20 });
  const second = context.loadWorkspaceSessions('w', { visibleCount: 20 });
  requests[0].resolve(sessions(10));
  await first;
  assert.equal(state.sessions.length, 5, 'superseded full result is discarded');
  const refresh = context.refresh();
  await nextTask();
  requests.slice(2).forEach((request) => request.resolve(compactPage()));
  requests[1].resolve(sessions(20));
  await Promise.all([second, refresh]);
  assert.equal(state.sessions.length, 20);
  assert.equal(requests.length, 2, 'refresh shares the second full request');
});

test('visible session requests still start before slow pinned metadata resolves', async () => {
  const pinned = deferred();
  const { context, state, requests } = fixture({ pinned, initialSessions: [], loaded: false });
  const refresh = context.refresh();
  await nextTask();
  assert.equal(requests.length, 1, 'retain the early request benefit of PR #64');
  requests[0].resolve(compactPage());
  await nextTask();
  assert.equal(state.sessions.length, 5, 'render rows while pinned request is still pending');
  pinned.resolve({ session_ids: [] });
  await refresh;
  assert.equal(state.sessions.length, 5);
  assert.equal(state.totals.get('w'), 20);
});

test('early compact requests include cached pinned slots so five ordinary rows remain', async () => {
  const { context, state, requests } = fixture({ cachedPinnedIds: ['session-0', 'session-1'] });
  const refresh = context.refresh();
  await nextTask();
  assert.equal(requests[0].query.limit, 7);
  requests[0].resolve({ sessions: sessions(7), total: 20, has_more: true });
  await refresh;
  assert.equal(requests.length, 1);
  assert.equal(pinnedSessions.filterPinnedSessions(state.sessions, context.pinnedByWorkspaceRef.current).length, 5);
});

test('new pinned slots trigger a supplemental compact request after the early request', async () => {
  const pinned = deferred();
  const { context, state, requests } = fixture({ pinned });
  const refresh = context.refresh();
  await nextTask();
  assert.equal(requests[0].query.limit, 5);
  requests[0].resolve(compactPage());
  pinned.resolve({ session_ids: ['session-0', 'session-1'] });
  await nextTask();
  assert.equal(requests.length, 2);
  assert.equal(requests[1].query.limit, 7);
  requests[1].resolve({ sessions: sessions(7), total: 20, has_more: true });
  await refresh;
  assert.equal(pinnedSessions.filterPinnedSessions(state.sessions, context.pinnedByWorkspaceRef.current).length, 5);
});

test('a newer full result prevents stale compact pinned supplementation', async () => {
  const pinned = deferred();
  const { context, state, requests } = fixture({ pinned });
  const refresh = context.refresh();
  await nextTask();
  requests[0].resolve(compactPage());
  const full = context.loadWorkspaceSessions('w', { visibleCount: 20 });
  requests[1].resolve(sessions(20));
  await full;
  pinned.resolve({ session_ids: ['session-0', 'session-1'] });
  await refresh;
  assert.equal(requests.length, 2, 'do not start a third request for a superseded compact page');
  assert.equal(state.sessions.length, 20);
  assert.equal(state.fullyLoaded.has('w'), true);
});

test('a pending full request is shared even when pinned metadata grows', async () => {
  const pinned = deferred();
  const { context, state, requests } = fixture({ pinned });
  const full = context.loadWorkspaceSessions('w', { visibleCount: 20 });
  const refresh = context.refresh();
  await nextTask();
  pinned.resolve({ session_ids: ['session-0', 'session-1'] });
  await nextTask();
  assert.equal(requests.length, 1);
  requests[0].resolve(sessions(20));
  await Promise.all([full, refresh]);
  assert.equal(state.sessions.length, 20);
  assert.equal(requests.length, 1);
});

test('first full history load retains manual order and expansion advances in five-row batches', async () => {
  const initialSessions = sessions(5).reverse();
  const { context, state, requests } = fixture({ initialSessions });
  context.toggleSessionListExpanded('w');
  assert.equal(state.expandedSessionLists.get('w'), 10);
  assert.equal(requests.length, 1);
  requests[0].resolve(sessions(20));
  await nextTask();
  assert.deepEqual(state.sessions.slice(0, 5).map((item) => item.id), initialSessions.map((item) => item.id));
  context.toggleSessionListExpanded('w');
  assert.equal(state.expandedSessionLists.get('w'), 15);
  assert.equal(requests.length, 1, 'already full history is reused by later expansion batches');
  context.toggleSessionListExpanded('w', 'collapse');
  assert.equal(state.expandedSessionLists.has('w'), false);
});

test('refresh uses the real workspace order controller to preserve a concurrent folder reorder', async () => {
  const workspaceList = deferred();
  const other = { hash: 'other', cwd: '/other', active: false };
  const { context, state, requests, workspace } = fixture({ workspaceList, otherWorkspaces: [other] });
  const refresh = context.refresh();
  assert.equal(await context.workspaceOrderControllerRef.current.reorder([other, workspace]), true);
  workspaceList.resolve([workspace, other]);
  await nextTask();
  assert.deepEqual(state.workspaces.map((item) => item.hash), ['other', 'w']);
  assert.equal(requests.length, 1);
  requests[0].resolve(compactPage());
  await refresh;
  assert.deepEqual(state.workspaces.map((item) => item.hash), ['other', 'w']);
});


test('expansion and subsequent refresh request only the displayed batches', async () => {
  const { context, state, requests } = fixture();
  context.toggleSessionListExpanded('w');
  assert.equal(requests[0].query.limit, 10);
  requests[0].resolve({ sessions: sessions(10), total: 30, has_more: true });
  await nextTask();
  context.toggleSessionListExpanded('w');
  assert.equal(requests[1].query.limit, 15);
  requests[1].resolve({ sessions: sessions(15), total: 30, has_more: true });
  await nextTask();
  const refresh = context.refresh();
  await nextTask();
  assert.equal(requests[2].query.limit, 15);
  requests[2].resolve({ sessions: sessions(15), total: 30, has_more: true });
  await refresh;
  assert.equal(state.sessions.length, 15);
  assert.ok(requests.every(request => Number.isFinite(request.query.limit)));
});

// 场景:Desktop 挂机,侧栏每 5 秒刷新一次,服务端数据完全没变。
// 期望:第二轮刷新不写入任何侧栏状态(连 setState 都不调用),各状态仍是第一轮的
// 同一个引用,React 因此不渲染、也不在 hook 队列里留下 update。
// 回归 bug:每轮都写回新的 Map / 数组触发渲染,侧栏的 useCallback 把每次渲染的作用域
// 串成链留在内存里(实测空闲首页每次约 70 KB),渲染进程一两天涨到上限后显示
// 「内存不足」错误页,只能手动刷新。只在 updater 里返回旧值也不行:React 18 会把这类
// update 挂在 hook 队列里直到组件下次渲染,组件空闲时队列照样无限增长。
test('an idle periodic refresh with unchanged data writes no sidebar state', async () => {
  const { context, state, requests } = fixture();
  const first = context.refresh();
  await nextTask();
  requests[0].resolve(compactPage());
  await first;
  const keys = ['sessions', 'statuses', 'totals', 'loading', 'loaded', 'fullyLoaded', 'workspaces', 'expandedSessionLists'];
  const before = Object.fromEntries(keys.map((key) => [key, state[key]]));
  const writesBefore = { ...state.writes };
  const second = context.refresh();
  await nextTask();
  assert.equal(requests.length, 2);
  requests[1].resolve(compactPage());
  await second;
  for (const key of keys) assert.equal(state[key], before[key], `${key} must keep its reference`);
  assert.deepEqual(state.writes, writesBefore, 'an idle refresh must not call any state setter');
});

// 场景:有人把刷新路径上的状态改回普通 useState。
// 期望:直接失败 —— 上面那条用例里的测试替身按 useStructuralState 的语义写回,
// 只有生产声明也是 useStructuralState 时它才代表真实行为。
test('sidebar refresh state is declared with useStructuralState', () => {
  for (const name of ['workspaces', 'sessions', 'statusBySession', 'sessionLoadingWorkspaces', 'sessionListTotals', 'activeWorkspaceHash']) {
    const declaration = declarations.find((node) => (
      node.id.type === 'ArrayPattern' && node.id.elements[0]?.name === name));
    assert.equal(declaration?.init.callee?.name, 'useStructuralState', name);
  }
});

test('runtime promotion and internal workspace selection do not change refresh dependencies', () => {
  const refresh = declarations.find(node => node.id.name === 'refresh');
  const dependencies = source.slice(refresh.init.arguments[1].start, refresh.init.arguments[1].end);
  assert.doesNotMatch(dependencies, /activeWorkspaceHash|revealTarget/);
  assert.match(source, /\[refresh, revealTarget.workspaceHash, revealTarget.noWorkspace\]/);
});

test('sidebar default session list is explicitly scoped to no-workspace tasks', () => {
  assert.match(source, /const noWorkspaceOptions = sidebarTreeOptions\(NO_WORKSPACE_PIN_SCOPE, taskListLimit\(\)\);/);
  assert.match(source, /api\.listSidebarSessions\(\s*'', taskListPollRef\.current\.requestOptions\(noWorkspaceOptions, \{ polled \}\),/);
  assert.doesNotMatch(source, /api.listSessions\(\)/);
});

test('archive replaces a compact page atomically and rejects a pre-archive polling result', async () => {
  const { context, state, requests } = fixture();
  const staleRefresh = context.refresh();
  await nextTask();
  context.invalidateArchiveLists('w');
  const replacement = sessions(6).slice(1);
  const archiveRefresh = context.refreshArchivedScope('w');
  assert.equal(state.sessions[0].id, 'session-0', 'keep the complete page until its replacement arrives');
  requests[1].resolve({ sessions: replacement, total: 19, has_more: true });
  assert.equal(await archiveRefresh, true);
  assert.equal(state.sessions.length, 5);
  assert.ok(state.sessions.every(session => session.id !== 'session-0'));
  requests[0].resolve(compactPage());
  await staleRefresh;
  assert.equal(state.sessions.length, 5);
  assert.ok(state.sessions.every(session => session.id !== 'session-0'));
  assert.equal(state.totals.get('w'), 19);
  assert.equal(state.retainedSyncs.length, 0, 'discarded refresh must not release current status subscriptions');
});

test('multi-select purge confirms once, removes only successes and retains failed rows', async () => {
  const { context, state, requests } = fixture();
  const selected = state.sessions.slice(0, 2).map(session => ({
    session, key: sidebarSelectionKey(session), pinned: false,
  }));
  const calls = [], toasts = [], badges = [], homes = [];
  let menu, retained;
  Object.assign(context, sessionBatch, {
    sidebarSessionLoadKey, sidebarScrollRef: { current: { contains: () => true } },
    sessionLoadPoolRef: { current: null }, sessionSelectionIntentRef: { current: null },
    manualUnreadActiveRef: { current: '' }, manualUnreadRevisionRef: { current: 0 },
    treeNavigationRef: { current: { sessionId: 'session-0', workspaceHash: 'w' } },
    statusBySession: new Map(), mergeSessionStatus: row => row,
    sessionSelection: { entries: () => selected, retain: keys => { retained = [...keys]; } },
    clearSessionHover() {}, openDesktopContextMenu: options => { menu = options.leadingItems; },
    toast: value => toasts.push(value), onOpenHome: value => homes.push(value),
    notifyArchiveChanged() {}, setWorkspaceStatusMembers() {},
  });
  context.desktopTaskbarBadge.removeSession = id => badges.push(id);
  context.api.batchSessions = async (action, items) => {
    calls.push({ action, items });
    return { results: [{ ...items[0], ok: true }, { ...items[1], ok: false, error: 'busy' }] };
  };
  for (const name of ['applySessionBatchPins', 'finishSessionBatchRemoval', 'runSessionBatch', 'handleSelectionContextMenu']) {
    installCallback(context, name);
  }
  context.handleSelectionContextMenu({ detail: {
    name: 'sidebar-session-selection',
    element: { dataset: { sidebarSelectionKey: selected[0].key }, querySelector: () => null },
  } });
  const [archive, remove] = menu.slice(-2);
  assert.equal(archive.label, '归档 (2)');
  assert.equal(remove.label, '删除 (2)');
  assert.equal(remove.danger, true);
  assert.match(remove.confirm, /2 个会话.*不可撤销/);
  assert.equal(calls.length, 0);
  const pending = remove.onSelect();
  await nextTask();
  assert.deepEqual(calls, [{ action: 'purge', items: sessionBatch.sessionBatchItems('purge', selected) }]);
  assert.equal(requests.length, 1);
  requests[0].resolve(state.sessions.slice(1));
  await pending;
  assert.deepEqual(badges, ['session-0']);
  assert.equal(homes[0].hash, 'w');
  assert.equal(state.sessions[0].id, 'session-1');
  assert.deepEqual(retained, [selected[1].key]);
  assert.equal(toasts[0].kind, 'err');
  assert.match(toasts[0].text, /已删除 1 个会话，1 个删除失败/);
  assert.equal(toasts[0].actions, undefined);
  assert.equal(context.archiveOperationsRef.current.size, 0);
});

test('concurrent archives keep the newest page when their responses arrive out of order', async () => {
  const { context, state, requests } = fixture();
  context.invalidateArchiveLists('w');
  const first = context.refreshArchivedScope('w');
  context.invalidateArchiveLists('w');
  const second = context.refreshArchivedScope('w');
  requests[1].resolve({ sessions: sessions(7).slice(2), total: 18, has_more: true });
  await second;
  requests[0].resolve({ sessions: sessions(6).slice(1), total: 19, has_more: true });
  await first;
  assert.equal(state.sessions.length, 5);
  assert.ok(state.sessions.every(session => !['session-0', 'session-1'].includes(session.id)));
  assert.equal(state.totals.get('w'), 18);
});

test('only the latest failed archive refresh requests a local removal fallback', async () => {
  const { context, requests } = fixture();
  const first = context.refreshArchivedScope('w');
  const second = context.refreshArchivedScope('w');
  requests[0].reject(new Error('old failure'));
  requests[1].reject(new Error('latest failure'));
  assert.equal(await first, true);
  assert.equal(await second, false);
});

test('archive invalidation also rejects pinned metadata collected before the mutation', async () => {
  const pinned = deferred();
  const { context, requests } = fixture({ pinned });
  const refresh = context.refresh();
  await nextTask();
  context.invalidateArchiveLists('w');
  context.pinnedByWorkspaceRef.current = new Map([['w', []]]);
  requests[0].resolve(compactPage());
  pinned.resolve({ session_ids: ['session-0'] });
  await refresh;
  assert.deepEqual(context.pinnedByWorkspaceRef.current.get('w'), []);
});

// 触发场景:工作区第一次加载会话列表就失败(daemon 报错 / 超时),5 秒后的下一轮
// 刷新成功。
// 期望行为:失败后这个工作区记为「加载失败」、不再处于加载中(界面显示「加载失败」);
// 之后成功则移出失败集合并显示会话。
// 回归:原先失败只清 loading、不留任何痕迹,而界面按「还没成功过」一律显示
// 「加载中...」,请求失败的项目看起来永远在加载。
test('a failed first load is recorded as failed until a later load succeeds', async () => {
  const { context, state, requests } = fixture({ initialSessions: [], loaded: false });
  const placeholder = () => context.workspaceSessionListPlaceholder({
    loading: state.loading.has('w'), loaded: state.loaded.has('w'), failed: state.failed.has('w'),
  });
  const first = context.refresh();
  await nextTask();
  assert.equal(placeholder(), 'loading');
  requests[0].reject(new Error('unavailable'));
  await first;
  assert.equal(state.loading.has('w'), false);
  assert.equal(state.failed.has('w'), true);
  assert.equal(placeholder(), 'failed');

  const retry = context.loadWorkspaceSessions('w');
  assert.equal(placeholder(), 'failed', 'retrying keeps the failed text instead of flickering');
  requests[1].resolve(sessions(3));
  await retry;
  assert.equal(state.failed.has('w'), false);
  assert.equal(state.sessions.length, 3);
  assert.equal(placeholder(), 'empty', 'a loaded workspace never falls back to the failed text');
});

// 触发场景:桌面版里点一个文件夹已经被删掉的项目,桌面壳拒绝切换
// (workspace path is not available),页面不跳转。
// 期望行为:提示切换失败;这个项目的加载标记被清掉,并照常取回它的会话列表
// (会话记录还在,只是文件夹没了)。
// 回归:原先切换失败直接 return,刚置上的加载标记没人清,要等下一轮 5 秒刷新
// 才消失;残留项目点一下就一直「加载中」。
test('a rejected desktop activation clears loading and still loads that workspace', async () => {
  const { context, state, requests, workspace } = fixture({ initialSessions: [], loaded: false });
  const toasts = [];
  context.hasDesktopBridge = () => true;
  context.parseDesktopResult = (value) => value;
  context.toast = (item) => toasts.push(item);
  context.window = { aceDesktop_activateWorkspace: async () => ({ error: 'workspace path is not available: /fixture' }) };
  await context.onActivate(workspace);
  assert.equal(toasts.length, 1);
  assert.equal(toasts[0].kind, 'err');
  assert.equal(requests.length, 1, 'the list is fetched without waiting for the next poll');
  requests[0].resolve(sessions(2));
  await nextTask();
  assert.equal(state.loading.has('w'), false);
  assert.equal(state.loaded.has('w'), true);
  assert.equal(state.sessions.length, 2);
});

// 场景:「任务」分区有几千个无工作区会话,侧栏每 5 秒刷新一次。第一次刷新拿到完整
// 的任务列表(带内容指纹 r1);之后两次定时刷新时服务端的内容没变;再之后有一个
// 任务被改了名(指纹变成 r2)。
// 期望:定时刷新带上 r1;服务端答「没变」时任务行原样保留,会话列表和状态一次都
// 不写入(界面不重算);内容变了的那次拿到完整结果并替换,之后带的指纹换成 r2。
// 回归:原来每 5 秒把全部任务(3000 个时 3.9 MB)整份取回、解析、逐行比对一遍。
test('a polled refresh skips an unchanged task list and applies a changed one', async () => {
  const task = (id, title) => ({ id, no_workspace: true, title, updated_at: '2026-09-20T00:00:00Z' });
  const first = { sessions: [task('task-a', 'A'), task('task-b', 'B')], sidebar_tree: true, total: 2, revision: 'r1' };
  const renamed = { sessions: [task('task-a', 'A renamed'), task('task-b', 'B')], sidebar_tree: true, total: 2, revision: 'r2' };
  const { context, state, requests } = fixture({
    noWorkspaceResponses: [first, { unchanged: true, revision: 'r1' }, { unchanged: true, revision: 'r1' }, renamed,
      { unchanged: true, revision: 'r2' }],
  });
  const run = async (options) => {
    const done = options ? context.refresh(null, options) : context.refresh();
    await nextTask();
    requests.splice(0).forEach((request) => request.resolve(compactPage()));
    await done;
  };
  const taskTitles = () => state.sessions.filter((session) => session.no_workspace).map((session) => session.title);

  await run();
  assert.deepEqual(taskTitles(), ['A', 'B']);
  assert.equal(state.noWorkspaceQueries[0].ifRevision, undefined, 'the first load has nothing to compare with');

  const rowsBefore = state.sessions;
  const writesBefore = { sessions: state.writes.sessions, statuses: state.writes.statuses };
  await run({ polled: true });
  await run({ polled: true });
  assert.equal(state.noWorkspaceQueries[1].ifRevision, 'r1');
  assert.equal(state.noWorkspaceQueries[2].ifRevision, 'r1');
  assert.equal(state.sessions, rowsBefore, 'an unchanged answer must not replace the session list');
  assert.deepEqual({ sessions: state.writes.sessions, statuses: state.writes.statuses }, writesBefore);
  assert.deepEqual(taskTitles(), ['A', 'B'], 'task rows stay while the server reports no change');

  await run({ polled: true });
  assert.equal(state.noWorkspaceQueries[3].ifRevision, 'r1');
  assert.deepEqual(taskTitles(), ['A renamed', 'B']);
  await run({ polled: true });
  assert.equal(state.noWorkspaceQueries[4].ifRevision, 'r2');
  assert.deepEqual(taskTitles(), ['A renamed', 'B']);
});

// 场景:一个无工作区任务正开着(active),侧栏靠 retainSession 保持它的实时连接。之后
// 几次定时刷新服务端都答「没变」,又有一次请求失败。
// 期望:这几轮里它一直在「要保持连接」的名单上。
// 回归(加内容指纹时差点引入):名单只按这一轮拿到的行算,而「没变」的那一轮没有
// 任务行,开着的任务会被断开实时连接,状态要等下一次完整刷新才更新。
test('an unchanged or failed task poll keeps live connections of open tasks', async () => {
  const open = { id: 'task-open', no_workspace: true, active: true, title: 'open', updated_at: '2026-09-20T00:00:00Z' };
  const idle = { id: 'task-idle', no_workspace: true, title: 'idle', updated_at: '2026-09-19T00:00:00Z' };
  const { context, state, requests } = fixture({
    noWorkspaceResponses: [
      { sessions: [open, idle], sidebar_tree: true, total: 2, revision: 'r1' },
      { unchanged: true, revision: 'r1' },
      () => Promise.reject(new Error('offline')),
    ],
  });
  const run = async (options) => {
    const done = options ? context.refresh(null, options) : context.refresh();
    await nextTask();
    requests.splice(0).forEach((request) => request.resolve(compactPage()));
    await done;
  };
  await run();
  assert.deepEqual([...state.retainedSyncs.at(-1)], ['task-open']);
  await run({ polled: true });
  assert.deepEqual([...state.retainedSyncs.at(-1)], ['task-open'], 'unchanged answer');
  await run({ polled: true });
  assert.deepEqual([...state.retainedSyncs.at(-1)], ['task-open'], 'failed request');
});

// 场景:用户刚做了一个操作(改名、新建、归档),代码随后调用不带 polled 的 refresh();
// 或者定时刷新的参数变了(展开了一个分组)。
// 期望:这两种刷新都不带指纹,拿服务端完整的一份 —— 操作之后界面上可能有先行改动,
// 必须用完整结果对齐;参数不同的结果本来就不是同一份。
test('a refresh after a user action, or with other options, always asks for the full task list', async () => {
  const task = { id: 'task-a', no_workspace: true, title: 'A', updated_at: '2026-09-20T00:00:00Z' };
  const page = (revision) => ({ sessions: [task], sidebar_tree: true, total: 1, revision });
  const { context, state, requests } = fixture({ noWorkspaceResponses: [page('r1'), page('r1'), page('r1')] });
  const run = async (options) => {
    const done = options ? context.refresh(null, options) : context.refresh();
    await nextTask();
    requests.splice(0).forEach((request) => request.resolve(compactPage()));
    await done;
  };
  await run({ polled: true });
  await run();
  assert.equal(state.noWorkspaceQueries[1].ifRevision, undefined, 'an explicit refresh never sends the fingerprint');
  context.sidebarTreeOptions = (scope, limit) => ({ limit, expanded: ['loop:daily'] });
  await run({ polled: true });
  assert.equal(state.noWorkspaceQueries[2].ifRevision, undefined, 'different options are a different list');
  // 生产代码里,不经过定时刷新替换任务列表的那条路(拖动、归档、定位)要作废指纹。
  assert.match(source, /treeApplyRef\.current = \(scope, page, request\) => \{[\s\S]*?taskListPollRef\.current\.invalidate\(\);/);
  assert.match(source, /setInterval\(\(\) => refresh\(null, \{ polled: true \}\)\.catch/);
});

const TASKS = pinnedSessions.NO_WORKSPACE_PIN_SCOPE;
const taskRow = (index, extra = {}) => ({
  id: `task-${index}`, no_workspace: true, title: `task ${index}`, sidebar_key: `session:task-${index}`,
  sidebar_rank: index, updated_at: new Date(Date.UTC(2026, 8, 20, 0, 5000 - index)).toISOString(), ...extra,
});
const taskPage = (count, extra = {}) => ({
  sessions: Array.from({ length: count }, (_, index) => taskRow(index)),
  sidebar_tree: true, total: 3000, has_more: true, visible_roots: count, ...extra,
});
const taskRows = (state) => state.sessions.filter((session) => session.no_workspace);

// 场景:「任务」分区有 3000 个任务,手动排序。侧栏刷新时只取展开显示的那 5 行;服务端
// 另外告诉页面:排在这一页后面的 task-40 未读、task-99 正在运行(overflow)。之后一轮
// 定时刷新服务端答「没变」。
// 期望:请求带 limit=5(不是取全部);分区的任务总数取服务端的 3000,且没有被当成
// 「已取全」;页外的两个任务不进会话行(不会被画出来),但未读状态进了状态表和任务栏
// 角标的统计,正在运行的 task-99 留在「要保持实时连接」的名单上 ——「没变」的那一轮也在。
// 回归:原来每 5 秒取全部任务(3000 个时 3.9 MB),页面靠全量列表知道每个任务的状态。
test('the task section loads one page and learns about unread and live tasks beyond it', async () => {
  const overflow = [
    { id: 'task-40', no_workspace: true, sidebar_key: 'session:task-40', sidebar_rank: 40, attention_state: 'unread', status_cursor: 3, read_cursor: 1, active: false },
    { id: 'task-99', no_workspace: true, sidebar_key: 'session:task-99', sidebar_rank: 99, attention_state: 'read', active: true },
  ];
  const { context, state, requests } = fixture({
    noWorkspaceResponses: [{ ...taskPage(5), overflow, revision: 'r1' }, { unchanged: true, revision: 'r1' }],
  });
  const run = async (options) => {
    const done = options ? context.refresh(null, options) : context.refresh();
    await nextTask();
    requests.splice(0).forEach((request) => request.resolve(compactPage()));
    await done;
  };
  await run();
  assert.equal(state.noWorkspaceQueries[0].limit, 5, 'only the displayed batch is requested');
  assert.equal(taskRows(state).length, 5);
  assert.equal(state.totals.get(TASKS), 3000);
  assert.equal(state.fullyLoaded.has(TASKS), false);
  assert.deepEqual(state.taskOverflow.map((row) => row.id), ['task-40', 'task-99']);
  assert.equal(taskRows(state).some((row) => row.id === 'task-40' || row.id === 'task-99'), false,
    'tasks beyond the page are not rows');
  assert.equal(state.statuses.get('task-40')?.state, 'unread');
  assert.deepEqual(state.badgeScopes.at(-1), { scope: '', ids: ['task-0', 'task-1', 'task-2', 'task-3', 'task-4', 'task-40', 'task-99'] });
  assert.deepEqual([...state.retainedSyncs.at(-1)], ['task-99']);
  await run({ polled: true });
  assert.equal(state.noWorkspaceQueries[1].ifRevision, 'r1');
  assert.deepEqual([...state.retainedSyncs.at(-1)], ['task-99'], 'an unchanged poll keeps the live task beyond the page');
  assert.equal(state.taskOverflow.length, 2);
});

// 场景:定时刷新按 5 行发出了任务请求,还没回来;用户这时点了「展开显示」,页面马上按
// 10 行再取一次并先回来;之后那份 5 行的旧结果才到。再往后是一轮定时刷新。
// 期望:展开显示发的请求带 limit=10;10 行显示出来之后,晚到的 5 行结果被丢掉,列表仍是
// 10 行;那份被丢掉的结果不算「已用到界面上」,下一轮定时刷新不带它的指纹。
// 回归(按页取才会出现):任务请求原来只看「树有没有被改过」,而展开显示不改树,晚到的
// 小页会把刚展开的行冲掉,要等 5 秒后的下一轮才回来。
test('a late five-row task poll cannot overwrite the page the user just expanded', async () => {
  const poll = deferred();
  const { context, state, requests } = fixture({
    noWorkspaceResponses: [() => poll.promise, { ...taskPage(10), revision: 'r10' }, { ...taskPage(10), revision: 'r10' }],
  });
  const refresh = context.refresh(null, { polled: true });
  await nextTask();
  requests.splice(0).forEach((request) => request.resolve(compactPage()));
  await nextTask();
  context.toggleSessionListExpanded(TASKS, 'expand');
  await nextTask();
  assert.equal(state.noWorkspaceQueries[1].limit, 10, 'the expanded batch is fetched right away');
  assert.equal(taskRows(state).length, 10);
  poll.resolve({ ...taskPage(5), revision: 'r5' });
  await refresh;
  assert.equal(taskRows(state).length, 10, 'the stale five-row answer is dropped');
  const next = context.refresh(null, { polled: true });
  await nextTask();
  requests.splice(0).forEach((request) => request.resolve(compactPage()));
  await next;
  assert.equal(state.noWorkspaceQueries[2].limit, 10);
  assert.equal(state.noWorkspaceQueries[2].ifRevision, undefined, 'a dropped answer leaves no fingerprint behind');
});

// 场景一:用户点了「折叠显示」,而一份按 20 行取的任务结果还在路上。
// 场景二:要定位的任务排在第 38 位,服务端为了让它可见把这一页放大到了 40 行。
// 场景三:任务按「名称」排序(中文按拼音排,只能在页面上排),此时取的是全部 3000 个任务。
// 期望:一、折叠之后晚到的 20 行结果作废,列表不会被重新撑开;二、展开行数跟着服务端
// 抬到 40,下一轮照 40 行取,那一行不会又消失;三、请求不带 limit,3000 行都在手里并
// 记为「已取全」,但展开显示的行数不能被抬到 3000(那样会一次画出全部任务)。
test('collapse, reveal and name sort each keep the displayed task batch right', async () => {
  const late = deferred();
  let { context, state, requests } = fixture({ noWorkspaceResponses: [() => late.promise] });
  context.setExpandedSessionLists(new Map([[TASKS, 20]]));
  const refresh = context.refresh();
  await nextTask();
  requests.splice(0).forEach((request) => request.resolve(compactPage()));
  context.toggleSessionListExpanded(TASKS, 'collapse');
  late.resolve(taskPage(20));
  await refresh;
  assert.equal(state.expandedSessionLists.has(TASKS), false, 'the list stays collapsed');
  assert.equal(taskRows(state).length, 0, 'the answer fetched for 20 rows is dropped');

  ({ context, state, requests } = fixture({ noWorkspaceResponses: [taskPage(40), taskPage(40)] }));
  for (let round = 0; round < 2; round += 1) {
    const done = context.refresh();
    await nextTask();
    requests.splice(0).forEach((request) => request.resolve(compactPage()));
    await done;
  }
  assert.equal(state.noWorkspaceQueries[0].limit, 5);
  assert.equal(state.expandedSessionLists.get(TASKS), 40);
  assert.equal(state.noWorkspaceQueries[1].limit, 40, 'the next poll keeps the revealed rows');

  ({ context, state, requests } = fixture({
    taskSort: 'name',
    noWorkspaceResponses: [taskPage(3000, { has_more: false })],
  }));
  const done = context.refresh();
  await nextTask();
  requests.splice(0).forEach((request) => request.resolve(compactPage()));
  await done;
  assert.equal(state.noWorkspaceQueries[0].limit, 0, 'name order is sorted by the page, so it needs every task');
  assert.equal(taskRows(state).length, 3000);
  assert.equal(state.fullyLoaded.has(TASKS), true);
  assert.equal(state.expandedSessionLists.has(TASKS), false, 'a full list must not expand the visible batch to every task');
});

let failures = 0;
for (const { name, run } of tests) {
  try {
    await run();
    console.log(`[pass] ${name}`);
  } catch (error) {
    failures += 1;
    console.error(`[fail] ${name}\n${error.stack}`);
  }
}
assert.equal(failures, 0, `${failures} sidebar request timing regressions`);
