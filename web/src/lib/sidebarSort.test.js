import assert from 'node:assert/strict';
import { sidebarSessionProjection } from './sidebarSessions.js';
import { sidebarSessionRoots } from './sidebarSessionTree.js';
import {
  applyWorkspaceSnapshot,
  createSidebarSortPreferences,
  createWorkspaceActivity,
  noteActiveWorkspaces,
  normalizeSidebarSort,
  sidebarTaskDropIsReorder,
  sortSidebarTasks,
  sortSidebarWorkspaces,
} from './sidebarSort.js';

async function test(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const list = (...names) => names.map((name) => ({ hash: `h-${name}`, name }));
const names = (workspaces) => workspaces.map((workspace) => workspace.name);
const at = (hour) => `2026-12-18T0${hour}:00:00Z`;

await test('sidebar sort falls back to manual for unknown modes', () => {
  for (const value of [null, undefined, '', 'name', {}, { workspaces: 'size', tasks: 1 }]) {
    assert.deepEqual(normalizeSidebarSort(value), { workspaces: 'manual', tasks: 'manual' });
  }
  assert.deepEqual(normalizeSidebarSort({ workspaces: 'recent', tasks: 'name' }), { workspaces: 'recent', tasks: 'name' });
});

await test('sidebar sort survives a daemon port change', async () => {
  let saved = null;
  const desktopApi = {
    getSidebarSort: async () => saved,
    async setSidebarSort(next, { ifAbsent } = {}) {
      if (!ifAbsent || !saved) saved = next;
      return saved;
    },
  };
  // 每次换端口都是新的来源,localStorage 是空的。
  const origin = () => {
    const values = new Map();
    return { getItem: (key) => values.get(key) ?? null, setItem: (key, value) => values.set(key, value) };
  };
  const first = createSidebarSortPreferences({ storage: origin(), desktopApi });
  await first.restore();
  assert.equal(saved, null);
  first.change({ workspaces: 'recent', tasks: 'name' });
  await first.flush();
  const second = createSidebarSortPreferences({ storage: origin(), desktopApi });
  await second.restore();
  assert.deepEqual(second.getSnapshot(), { workspaces: 'recent', tasks: 'name' });
});

await test('a choice made while the saved value is still loading wins', async () => {
  let finishRead;
  let saved = { workspaces: 'name', tasks: 'name' };
  const store = createSidebarSortPreferences({
    storage: null,
    desktopApi: {
      getSidebarSort: () => new Promise((resolve) => { finishRead = () => resolve(saved); }),
      setSidebarSort: async (next) => { await null; saved = next; return next; },
    },
  });
  const restoring = store.restore();
  store.change({ workspaces: 'recent', tasks: 'manual' });
  finishRead();
  await restoring;
  await store.flush();
  assert.deepEqual(store.getSnapshot(), { workspaces: 'recent', tasks: 'manual' });
});

await test('automatic workspace order never touches the manual order', () => {
  const manual = Object.freeze(list('b', 'c', 'a'));
  assert.equal(sortSidebarWorkspaces(manual, { mode: 'manual' }), manual);
  assert.deepEqual(names(sortSidebarWorkspaces(manual, { mode: 'name' })), ['a', 'b', 'c']);
  assert.deepEqual(names(manual), ['b', 'c', 'a']);
  const sorted = list('a', 'b');
  assert.equal(sortSidebarWorkspaces(sorted, { mode: 'name' }), sorted);
});

await test('names sort case-insensitively, by number and by pinyin', () => {
  assert.deepEqual(names(sortSidebarWorkspaces(list('p10', 'Beta', 'p2', 'alpha'), { mode: 'name' })),
    ['alpha', 'Beta', 'p2', 'p10']);
  assert.deepEqual(names(sortSidebarWorkspaces(list('中国', '安全', '北京'), { mode: 'name' })),
    ['安全', '北京', '中国']);
});

await test('recent workspaces come first and undated ones keep the manual order', () => {
  const updatedAt = new Map([['h-old', Date.parse(at(1))], ['h-new', Date.parse(at(2))]]);
  const manual = list('empty2', 'old', 'empty1', 'new');
  assert.deepEqual(names(sortSidebarWorkspaces(manual, { mode: 'recent', updatedAt })),
    ['new', 'old', 'empty2', 'empty1']);
  // 会话行上显示的时间更新时,以它为准。
  assert.deepEqual(names(sortSidebarWorkspaces(manual, {
    mode: 'recent', updatedAt, sessions: [{ id: 's', workspace_hash: 'h-old', updated_at: at(3) }],
  })), ['old', 'new', 'empty2', 'empty1']);
});

await test('task order drives paging while scheduled groups keep their own order', () => {
  const manual = Object.freeze([
    { id: '1', title: 'b', updated_at: at(1), sidebar_key: 'session:1', sidebar_rank: 0 },
    { id: 'g', sidebar_group: true, sidebar_group_name: 'c', title: 'x', updated_at: at(3), sidebar_key: 'loop:g', sidebar_rank: 1, sidebar_child_count: 2 },
    { id: 'g1', title: 'z', updated_at: at(1), sidebar_key: 'session:g1', sidebar_parent_key: 'loop:g', sidebar_rank: 0 },
    { id: 'g2', title: 'a', updated_at: at(3), sidebar_key: 'session:g2', sidebar_parent_key: 'loop:g', sidebar_rank: 1 },
    { id: '3', title: 'a', created_at: at(2), sidebar_key: 'session:3', sidebar_rank: 2 },
  ]);
  const roots = (sessions) => sidebarSessionRoots(sessions).map((row) => row.id);
  assert.equal(sortSidebarTasks(manual, 'manual'), manual);
  assert.deepEqual(roots(sortSidebarTasks(manual, 'name')), ['3', '1', 'g']);
  const recent = sortSidebarTasks(manual, 'recent');
  assert.deepEqual(roots(recent), ['g', '3', '1']);
  assert.deepEqual(sidebarSessionProjection(recent, 2, 2).visibleSessions.map((row) => row.id), ['g', '3']);
  assert.deepEqual(sidebarSessionRoots(recent)[0].sidebar_children.map((row) => row.id), ['g1', 'g2']);
  assert.deepEqual(roots(manual), ['1', 'g', '3']);
});

await test('automatic task order only refuses moves between top-level rows', () => {
  const root = { id: 'a' };
  const child = { id: 'b', sidebar_parent_key: 'loop:g' };
  assert.equal(sidebarTaskDropIsReorder({ key: 'x', parent: '', placement: 'before' }, [root]), true);
  assert.equal(sidebarTaskDropIsReorder({ key: 'loop:g', parent: '', placement: 'inside' }, [root]), false);
  assert.equal(sidebarTaskDropIsReorder({ key: 'x', parent: 'loop:g', placement: 'after' }, [root]), false);
  assert.equal(sidebarTaskDropIsReorder({ key: 'x', parent: '', placement: 'after' }, [child]), false);
});

await test('a snapshot supplies the newest main-task time and ignores subagents', () => {
  const snapshot = (sessions) => ({ type: 'session_status_snapshot', payload: { workspace_hash: 'w', sessions } });
  const start = createWorkspaceActivity({ w: 999, other: 5 });
  const next = applyWorkspaceSnapshot(start, snapshot([
    { session_id: 'a', updated_at: at(1) },
    { session_id: 'b', updated_at: at(3) },
    { session_id: 'child', parent_session_id: 'a', updated_at: at(9) },
  ]));
  assert.deepEqual([...next], [['w', Date.parse(at(3))], ['other', 5]]);
  assert.deepEqual([...applyWorkspaceSnapshot(next, snapshot([]))], [['other', 5]]);
  // 标记已读 / 未读也会推单条状态,不能当成更新。
  assert.equal(applyWorkspaceSnapshot(next, {
    type: 'session_status', payload: { session_id: 'a', workspace_hash: 'w', timestamp_ms: Date.parse(at(8)) },
  }), next);
});

await test('sessions running in the daemon move their workspace forward, never back', () => {
  const start = createWorkspaceActivity({ a: Date.parse(at(2)), b: Date.parse(at(2)) });
  const next = noteActiveWorkspaces(start, [
    { hash: 'a', active_updated_at: at(4) }, { hash: 'b', active_updated_at: at(1) }, { hash: 'c' },
  ]);
  assert.deepEqual([...next], [['a', Date.parse(at(4))], ['b', Date.parse(at(2))]]);
});

await test('a damaged activity cache is ignored', () => {
  for (const cached of [null, [], 'x', { w: 'bad', v: -1 }]) {
    assert.equal(createWorkspaceActivity(cached).size, 0);
  }
});
