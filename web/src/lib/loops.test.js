import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import {
  LOOP_TEMPLATES,
  buildLoopPayload,
  defaultLoopForm,
  formFromLoop,
  loopAttentionLabel,
  loopRunAttention,
  loopRunPresentation,
  loopScheduleLabel,
  loopStatusDot,
  loopSessionCleanupLabel,
  loopFormForTemplate,
  loopModelLabel,
  loopModelOptions,
  mergeLoopList,
  setLoopSessionCleanup,
  validateLoopForm,
} from './loops.js';
import { loopsPath } from './api.js';

assert.equal(LOOP_TEMPLATES.length, 4);
assert.deepEqual(LOOP_TEMPLATES.map((item) => item.name), [
  '每日代码健康巡检', '定时测试与问题修复', '每周代码变更总结', '依赖与技术债巡检',
]);
const defaults = defaultLoopForm('model-a', Date.UTC(2026, 6, 13));
assert.equal(defaults.permissionMode, 'yolo');
assert.equal(defaults.useWorktree, false);
assert.equal(defaults.scheduleKind, 'period');
assert.equal(validateLoopForm(defaults), '请输入定时任务名称');

const form = { ...defaults, name: 'Review', prompt: 'Review code', workspaceHash: 'h1' };
assert.equal(validateLoopForm(form), '');
const payload = buildLoopPayload(form, [{ hash: 'h1', cwd: 'C:/repo' }]);
assert.equal(payload.workspace_cwd, 'C:/repo');
assert.equal(payload.use_worktree, false);
assert.equal(payload.permission_mode, 'yolo');
assert.equal(payload.schedule.kind, 'period');
assert.equal(Object.hasOwn(payload, 'schedule_expr'), false);

const worktreePayload = buildLoopPayload(
  { ...form, useWorktree: true },
  [{ hash: 'h1', cwd: 'C:/repo' }],
);
assert.equal(worktreePayload.use_worktree, true);
assert.equal(buildLoopPayload({ ...form, workspaceHash: '', useWorktree: true }, []).use_worktree, false);

const edited = formFromLoop({
  name: 'Existing',
  prompt: 'Review',
  workspace_hash: 'h1',
  model_name: 'model-a',
  use_worktree: true,
  schedule: { kind: 'period', period: 'daily', hour: 9, minute: 0 },
});
assert.equal(edited.useWorktree, true);

assert.equal(loopScheduleLabel({ kind: 'period', period: 'workdays', hour: 9, minute: 5 }), '工作日 09:05');
assert.match(loopScheduleLabel({ kind: 'interval', interval_value: 2, interval_unit: 'hours' }), /每 2 小时/);
assert.match(loopRunPresentation({ status: 'missed', reason: 'workspace_busy' }).reason, /不会补跑/);
assert.deepEqual(loopRunPresentation({ status: 'running' }), {
  label: '执行中', reason: '', tone: 'active', workspaceTouched: [], workspaceTouchedSummary: '',
});
assert.equal(loopRunPresentation({ status: 'waiting_user' }).label, '等待用户');
// 写边界事后检测:run 记录了 worktree 之外的改动时,给出可显示的警告摘要;
// 字段缺失 / 非数组 / 含非字符串项时不炸,过滤后为空。
const touched = loopRunPresentation({
  status: 'completed',
  workspace_touched: ['electron/src/im/chat.js', '', 7, 'docs/notes.md'],
});
assert.deepEqual(touched.workspaceTouched, ['electron/src/im/chat.js', 'docs/notes.md']);
assert.match(touched.workspaceTouchedSummary, /2 处 worktree 之外的改动/);
assert.equal(touched.tone, 'ok');
assert.equal(loopRunPresentation({ status: 'completed', workspace_touched: 'nope' }).workspaceTouchedSummary, '');
// 任务前面的圆点:最近一次运行失败、等用户确认、执行中但 30 分钟没动静(daemon 给的
// attention)都变红;红点排在启停之前 —— 模型被删导致的失败会顺带停用任务,这时
// 按启停判断会显示灰点,用户就看不到出了问题。
assert.equal(loopStatusDot({ enabled: true, latest_run: null }), 'enabled');
assert.equal(loopStatusDot({ enabled: false }), 'disabled');
assert.equal(loopStatusDot({ enabled: true, latest_run: { status: 'completed', attention: null } }), 'enabled');
assert.equal(loopStatusDot({ enabled: true, latest_run: { status: 'missed', attention: null } }), 'enabled');
assert.equal(loopStatusDot({ enabled: true, latest_run: { status: 'running', attention: null } }), 'active');
assert.equal(loopStatusDot({ enabled: true, latest_run: { status: 'running', attention: 'stalled' } }), 'attention');
assert.equal(loopStatusDot({ enabled: true, latest_run: { status: 'waiting_user', attention: 'waiting_user' } }), 'attention');
assert.equal(loopStatusDot({ enabled: false, latest_run: { status: 'failed', reason: 'model_unavailable', attention: 'failed' } }), 'attention');
// 旧 daemon 不带 attention:只能从状态认出失败和等用户,执行中照旧跳动。
assert.equal(loopRunAttention({ status: 'failed' }), 'failed');
assert.equal(loopRunAttention({ status: 'waiting_user' }), 'waiting_user');
assert.equal(loopRunAttention({ status: 'running' }), '');
assert.equal(loopRunAttention(null), '');
// 新 daemon 说没问题(null)就以它为准,不再按状态猜。
assert.equal(loopRunAttention({ status: 'failed', attention: null }), '');
// 侧栏任务行:daemon 给的 loop_run_attention 换成红点,名称按原因区分;别的值(含旧数据里
// 不认识的)不画红点。
assert.equal(loopAttentionLabel('failed'), '运行失败');
assert.equal(loopAttentionLabel('waiting_user'), '等待用户');
assert.equal(loopAttentionLabel('stalled'), '卡住');
assert.equal(loopAttentionLabel(undefined), '');
assert.equal(loopAttentionLabel('unknown'), '');
// 卡住的运行在「最近运行」和运行记录里显示「卡住」与原因,红色,和红点一致。
const stalledRun = loopRunPresentation({ status: 'running', attention: 'stalled' });
assert.equal(stalledRun.label, '卡住');
assert.match(stalledRun.reason, /30 分钟/);
assert.equal(stalledRun.tone, 'error');
assert.equal(loopRunPresentation({ status: 'waiting_user', attention: 'waiting_user' }).tone, 'error');
assert.equal(loopRunPresentation({ status: 'failed', reason: 'model_unavailable' }).tone, 'error');
// 回合以错误结束但没有错误消息时,daemon 给 turn_error,显示成中文原因;有错误消息时原样显示。
assert.equal(loopRunPresentation({ status: 'failed', reason: 'turn_error' }).reason, '运行出错结束');
assert.equal(loopRunPresentation({ status: 'failed', reason: 'HTTP 400 from openai model x' }).reason, 'HTTP 400 from openai model x');

// 定时任务页的圆点与状态文字只能用主题里定义过的颜色(ok / warn / danger / accent)。
// 回归:以前写的 bg-success / text-success / text-warning 主题里没有,绿点根本画不出来。
const loopPageSource = readFileSync(new URL('../components/LoopPage.jsx', import.meta.url), 'utf8');
assert.doesNotMatch(loopPageSource, /\b(?:bg|text)-(?:success|warning)\b/);
const globalsCss = readFileSync(new URL('../styles/globals.css', import.meta.url), 'utf8');
for (const token of ['ok', 'warn', 'danger', 'accent', 'fg-mute']) {
  assert.match(globalsCss, new RegExp(`--color-${token}:`));
}

const weekly = loopFormForTemplate(LOOP_TEMPLATES[2], 'model-a', Date.UTC(2026, 6, 13));
assert.equal(weekly.period, 'weekly');
assert.deepEqual(weekly.weekdays, [5]);

// 旧通知清理:新建表单默认两个开关都关、保留 3 个;载荷原样带上三个字段。
assert.equal(defaults.autoArchiveOldSessions, false);
assert.equal(defaults.autoDeleteOldSessions, false);
assert.equal(defaults.keepRecentSessions, 3);
assert.equal(payload.auto_archive_old_sessions, false);
assert.equal(payload.auto_delete_old_sessions, false);
assert.equal(payload.keep_recent_sessions, 3);

// 两个开关互斥:勾上一个就取消另一个;取消勾选不动另一个。
let cleanup = setLoopSessionCleanup(form, 'autoArchiveOldSessions', true);
assert.equal(cleanup.autoArchiveOldSessions, true);
cleanup = setLoopSessionCleanup(cleanup, 'autoDeleteOldSessions', true);
assert.equal(cleanup.autoDeleteOldSessions, true);
assert.equal(cleanup.autoArchiveOldSessions, false);
cleanup = setLoopSessionCleanup(cleanup, 'autoDeleteOldSessions', false);
assert.equal(cleanup.autoDeleteOldSessions, false);
assert.equal(cleanup.autoArchiveOldSessions, false);
assert.equal(setLoopSessionCleanup({...cleanup, keepRecentSessions: ''}, 'autoDeleteOldSessions', false).keepRecentSessions, 3);
assert.equal(setLoopSessionCleanup({...cleanup, keepRecentSessions: 7}, 'autoDeleteOldSessions', false).keepRecentSessions, 7);

// 输入框里的数字是字符串;载荷转成整数。表单里两个都为 true(旧数据或手改)时只发删除,
// 不让服务端因互斥直接 400。
const deleting = buildLoopPayload({ ...form, autoArchiveOldSessions: true, autoDeleteOldSessions: true, keepRecentSessions: '5' }, []);
assert.equal(deleting.auto_archive_old_sessions, false);
assert.equal(deleting.auto_delete_old_sessions, true);
assert.equal(deleting.keep_recent_sessions, 5);

// 保留个数越界或清空:表单校验拦下,不发请求。
assert.equal(validateLoopForm({ ...form, keepRecentSessions: '' }), '保留会话数需在 1 到 100 之间');
assert.equal(validateLoopForm({ ...form, keepRecentSessions: 101 }), '保留会话数需在 1 到 100 之间');
assert.equal(validateLoopForm({ ...form, keepRecentSessions: '2.5' }), '保留会话数需在 1 到 100 之间');
assert.equal(validateLoopForm({ ...form, keepRecentSessions: '10' }), '');

// 编辑已有任务:回填服务端字段;缺字段的老任务按默认值回填。
const archivedLoop = formFromLoop({
  name: 'Existing', prompt: 'Review', model_name: 'model-a',
  auto_archive_old_sessions: true, keep_recent_sessions: 7,
  schedule: { kind: 'period', period: 'daily', hour: 9, minute: 0 },
});
assert.equal(archivedLoop.autoArchiveOldSessions, true);
assert.equal(archivedLoop.autoDeleteOldSessions, false);
assert.equal(archivedLoop.keepRecentSessions, 7);
assert.equal(edited.autoArchiveOldSessions, false);
assert.equal(edited.keepRecentSessions, 3);

// 任务卡片摘要:开着才显示,带保留个数;都关时为空串(join 前被 filter 掉)。
assert.equal(loopSessionCleanupLabel({ auto_archive_old_sessions: true, keep_recent_sessions: 7 }), '自动归档旧通知（保留 7 个）');
assert.equal(loopSessionCleanupLabel({ auto_delete_old_sessions: true }), '自动删除旧通知（保留 3 个）');
assert.equal(loopSessionCleanupLabel({}), '');

// 登录账号的模型:下拉框和任务卡片显示成 Aurora 这类名字,本地保存的模型照原名。
// 回归:以前定时任务页只取本地保存的模型,只用账号登录的用户看到「暂无可用模型」,建不了任务。
assert.equal(loopModelLabel('(acecode:42) aurora'), 'Aurora');
assert.equal(loopModelLabel('(acecode:42) gpt-6-luna'), 'gpt-6-luna');
assert.equal(loopModelLabel('model-a'), 'model-a');
const accountModels = [
  { name: 'model-a' },
  { name: '(acecode:42) aurora', managed: true },
  { name: '(acecode:42) aurora', managed: true },
  { name: '' },
];
assert.deepEqual(loopModelOptions(accountModels, 'model-a'), [
  { value: 'model-a', label: 'model-a' },
  { value: '(acecode:42) aurora', label: 'Aurora' },
]);
// 编辑任务时它的模型不在列表里(账号模型还没同步过来、换了账号、模型被删):仍排在最前保留,
// 否则下拉框显示成第一个模型,用户一保存就悄悄换了模型。
assert.deepEqual(loopModelOptions(accountModels, '(acecode:7) moonlight')[0],
  { value: '(acecode:7) moonlight', label: 'Moonlight' });
assert.deepEqual(loopModelOptions(null, ''), []);
// 定时任务页要带 session_models 取模型列表,账号模型才会一起返回。
assert.match(loopPageSource, /api\.listModels\(true\)/);
assert.doesNotMatch(loopPageSource, /api\.listModels\(\)/);
// 账号模型暂时不可用:本次失败、任务不停用,文案不能说「已停用」。
assert.equal(loopRunPresentation({ status: 'failed', reason: 'account_model_unavailable' }).reason,
  '登录账号的模型暂不可用，本次未运行');

// 错过后补跑:新建表单默认勾选并随载荷提交;编辑老任务(没有这个字段)回填为勾选,
// 服务端明确关掉的回填为不勾。表单里要有这个勾选。
assert.equal(defaults.catchUpMissed, true);
assert.equal(buildLoopPayload(form, []).catch_up_missed, true);
assert.equal(buildLoopPayload({ ...form, catchUpMissed: false }, []).catch_up_missed, false);
assert.equal(formFromLoop({ name: 'Old', prompt: 'p', model_name: 'model-a', schedule: { kind: 'once', once_at_ms: 1 } }).catchUpMissed, true);
assert.equal(formFromLoop({ name: 'Off', prompt: 'p', model_name: 'model-a', catch_up_missed: false, schedule: { kind: 'once', once_at_ms: 1 } }).catchUpMissed, false);
assert.match(loopPageSource, /错过后补跑/);

// 任务列表的定时刷新(每 2 秒)按内容合并。
// 触发场景:1000 个任务的页面,某次刷新里只有一个任务的最近运行变了,或者什么都没变。
// 期望行为:没变的任务沿用原来的对象(行组件据此不重画);整份没变时返回原数组。
// 回归:以前每次刷新都换掉整份列表,1000 行全部重画,每 2 秒卡 0.3 秒。
{
  const before = [
    { id: 'a', name: 'A', schedule: { kind: 'once', once_at_ms: 1 }, latest_run: { id: 'r1', status: 'running' } },
    { id: 'b', name: 'B', schedule: { kind: 'once', once_at_ms: 2 }, latest_run: null },
  ];
  const again = structuredClone(before);
  assert.equal(mergeLoopList(before, again), before);
  again[0].latest_run.status = 'completed';
  const merged = mergeLoopList(before, again);
  assert.equal(merged[0].latest_run.status, 'completed');
  assert.equal(merged[1], before[1]);
  // 新建排到最前、删除、换顺序:内容跟着服务端走,没变的那些仍是原对象。
  const created = mergeLoopList(before, [{ id: 'c', name: 'C' }, ...structuredClone(before)]);
  assert.deepEqual(created.map((loop) => loop.id), ['c', 'a', 'b']);
  assert.equal(created[2], before[1]);
  assert.deepEqual(mergeLoopList(before, structuredClone(before).slice(1)).map((loop) => loop.id), ['b']);
  assert.deepEqual(mergeLoopList(before, structuredClone(before).reverse()).map((loop) => loop.id), ['b', 'a']);
}

// 列表接口的参数:不传 = 旧接口原样(全部任务、带提示词);定时刷新带数量、摘要和指纹。
assert.equal(loopsPath(), '/api/loops');
assert.equal(loopsPath({ summary: true, limit: 50 }), '/api/loops?summary=1&limit=50');
assert.equal(loopsPath({ summary: true, limit: 50, ifRevision: 'ab12' }), '/api/loops?summary=1&limit=50&if_revision=ab12');
assert.equal(loopsPath({ limit: 0, ifRevision: '' }), '/api/loops');

// 列表里的任务不带提示词,编辑对话框只能用单独取回的完整任务。
// 回归表现:直接拿列表那份去编辑,一保存提示词就被清空。
assert.match(loopPageSource, /const full = await api\.getLoop\(loop\.id\);\s*setDialog\(\(current\) => current \|\| \{ loop: full \}\);/);
assert.doesNotMatch(loopPageSource, /setDialog\(\{ loop \}\)/);
