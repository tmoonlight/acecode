import assert from 'node:assert/strict';
import { test } from 'node:test';
import {
  groupCheckState,
  groupMigrationItems,
  groupOutcomes,
  initialSelection,
  itemDetailText,
  itemStatusText,
  jobProgress,
  migrationErrorText,
  selectedIds,
  selectionSummary,
  sourceCardView,
  toggleGroupSelection,
  toggleItemSelection,
} from './settingsMigration.js';

const items = [
  { id: 'model:a', kind: 'model', name: 'gpt', status: 'ready', selected: false, secret: true },
  { id: 'mcp:docs', kind: 'mcp', name: 'docs', status: 'ready', selected: true },
  { id: 'mcp:old', kind: 'mcp', name: 'old', status: 'exists', selected: false },
  { id: 'instructions:x', kind: 'instructions', name: '~/.claude/CLAUDE.md', status: 'ready', selected: true, detail: '~/.acecode/AGENTS.md' },
  { id: 'skill:active', kind: 'skill', name: '~/.claude/skills', status: 'active', selected: false },
  { id: 'session:1', kind: 'session', name: '最近', status: 'ready', selected: true, recent: true },
  { id: 'session:2', kind: 'session', name: '已迁', status: 'imported', selected: false, recent: true },
  { id: 'session:3', kind: 'session', name: '很早', status: 'ready', selected: false, recent: false },
  { id: 'session:4', kind: 'session', name: '文件夹没了', status: 'unavailable', reason: 'folder_missing', recent: false },
];

test('初始勾选只取服务端标了 selected 且可迁移的项', () => {
  // 场景:带密钥的模型服务端默认不勾;已存在 / 已生效 / 已迁移的项不能勾。
  // 期望:初始集合只有 docs、全局指令和最近的那条会话。
  assert.deepEqual([...initialSelection(items)].sort(), ['instructions:x', 'mcp:docs', 'session:1']);
});

test('会话组默认只露出最近的会话,其余数进 hidden', () => {
  // 场景:4 条会话里 2 条是最近的。
  // 期望:默认只显示最近 2 条、hidden=2;展开后 4 条全显示;类别按 模型 → MCP → … → 会话 排序。
  const groups = groupMigrationItems(items);
  assert.deepEqual(groups.map((g) => g.kind), ['model', 'mcp', 'instructions', 'skill', 'session']);
  const sessions = groups.find((g) => g.kind === 'session');
  assert.deepEqual(sessions.items.map((i) => i.id), ['session:1', 'session:2']);
  assert.equal(sessions.hidden, 2);
  const all = groupMigrationItems(items, { showAllSessions: true }).find((g) => g.kind === 'session');
  assert.equal(all.items.length, 4);
  assert.equal(all.hidden, 0);
});

test('组勾选框三态与整组切换只动可勾的项', () => {
  // 场景:MCP 组里一项可勾、一项已存在。
  // 期望:选中可勾项后组状态是 all;整组取消后集合里不留 MCP;已存在的项始终不进集合。
  const mcp = groupMigrationItems(items).find((g) => g.kind === 'mcp');
  assert.equal(groupCheckState(mcp, new Set(['mcp:docs'])), 'all');
  assert.equal(groupCheckState(mcp, new Set()), 'none');
  const cleared = toggleGroupSelection(new Set(['mcp:docs', 'model:a']), mcp, false);
  assert.deepEqual([...cleared], ['model:a']);
  const filled = toggleGroupSelection(new Set(), mcp, true);
  assert.deepEqual([...filled], ['mcp:docs']);
  const sessions = groupMigrationItems(items, { showAllSessions: true }).find((g) => g.kind === 'session');
  assert.equal(groupCheckState(sessions, new Set(['session:1'])), 'some');
  assert.deepEqual([...toggleItemSelection(new Set(), items[2])], []);
});

test('确认摘要按类别计数,带出目标位置与密钥个数', () => {
  // 场景:勾了带密钥的模型、docs、全局指令、一条会话,外加一个不可迁移的 id。
  // 期望:不可迁移的 id 不计;全局指令的目标取 detail;模型行带 1 个密钥。
  const selected = new Set(['model:a', 'mcp:docs', 'instructions:x', 'session:1', 'mcp:old']);
  const summary = selectionSummary(items, selected);
  assert.deepEqual(summary.map((row) => [row.kind, row.count]), [
    ['model', 1], ['mcp', 1], ['instructions', 1], ['session', 1],
  ]);
  assert.equal(summary.find((row) => row.kind === 'instructions').target, '~/.acecode/AGENTS.md');
  assert.equal(summary.find((row) => row.kind === 'model').secret, 1);
  assert.deepEqual(selectedIds(items, selected), ['model:a', 'mcp:docs', 'instructions:x', 'session:1']);
});

test('状态文字、进度与结果分组', () => {
  // 场景:各种不可迁移状态、一次进行中的任务、混合结果。
  // 期望:原因码翻成中文;进度不越界;未知结果算失败。
  assert.equal(itemStatusText(items[0]), '');
  assert.equal(itemStatusText(items[2]), '已存在');
  assert.equal(itemStatusText(items[4]), '已生效');
  assert.equal(itemStatusText(items[8]), '文件夹不存在');
  assert.deepEqual(jobProgress({ total: 4, done: 9, state: 'running', current: 'x' }),
    { done: 4, total: 4, percent: 100, current: 'x', finished: false });
  assert.equal(jobProgress({ total: 0, done: 0, state: 'complete' }).finished, true);
  const grouped = groupOutcomes([{ outcome: 'migrated' }, { outcome: 'skipped' }, { outcome: 'weird' }]);
  assert.equal(grouped.migrated.length, 1);
  assert.equal(grouped.skipped.length, 1);
  assert.equal(grouped.failed.length, 1);
});

test('来源卡片:未检测到不可点,后台迁移中显示进度', () => {
  // 场景:三种来源状态。
  // 期望:未检测到时按钮不可用;迁移中按钮变成「查看进度」并显示 done / total;平时显示读取位置。
  assert.equal(sourceCardView({ detected: false }).button.disabled, true);
  const running = sourceCardView({ detected: true, root: '~/.codex', job: { state: 'running', total: 10, done: 3 } });
  assert.equal(running.button.label, '查看进度');
  assert.equal(running.detail, '3 / 10');
  assert.equal(sourceCardView({ detected: true, root: '~/.claude' }).detail, '~/.claude');
});

test('错误文字', () => {
  // 场景:远程访问被拒、已有迁移在跑、普通异常。
  assert.equal(migrationErrorText({ body: { error: 'LOCAL_ONLY' } }), '只能在运行 ACECode 的这台电脑上迁移');
  assert.equal(migrationErrorText({ body: { error: 'MIGRATION_RUNNING' } }), '已有一次迁移正在进行');
  assert.equal(migrationErrorText(new Error('boom')), 'boom');
});

test('行内副标题', () => {
  // 场景:已生效的技能目录 detail 是数量;会话带项目与日期。
  // 期望:数量显示成「N 个」;会话显示「项目 · 月-日」;其它原样。
  assert.equal(itemDetailText({ kind: 'skill', status: 'active', detail: '5' }), '5 个');
  const now = new Date(2026, 11, 16).getTime();
  assert.equal(itemDetailText({ kind: 'session', detail: '~/repo', updated_at: new Date(2026, 10, 3).getTime() }, now), '~/repo · 11-03');
  assert.equal(itemDetailText({ kind: 'mcp', status: 'ready', detail: 'npx' }), 'npx');
});

test('会话确认行带出新建项目数与放进无工作区的条数', () => {
  // 场景:4 条会话:一条进已有项目、两条进同一个新项目、一条是草稿目录里的对话。
  // 期望:新项目按文件夹去重计 1 个,无工作区 1 条;放进无工作区的行副标题显示「无工作区」。
  // 回归:本机按默认勾选迁移时自动登记了 72 个项目(大多是草稿目录),用户在确认页看不到。
  const sessions = [
    { id: 's1', kind: 'session', status: 'ready', placement: 'workspace', project: 'C:/a' },
    { id: 's2', kind: 'session', status: 'ready', placement: 'new_project', project: 'C:/b' },
    { id: 's3', kind: 'session', status: 'ready', placement: 'new_project', project: 'C:/b' },
    { id: 's4', kind: 'session', status: 'ready', placement: 'no_workspace', detail: '~/AppData/x', updated_at: 0 },
  ];
  const [row] = selectionSummary(sessions, new Set(['s1', 's2', 's3', 's4']));
  assert.equal(row.newProjects, 1);
  assert.equal(row.noWorkspace, 1);
  assert.equal(row.target, '对应的项目 · 新建 1 个项目 · 1 个放进无工作区');
  assert.equal(itemDetailText(sessions[3]), '无工作区');
});
