import { effectiveLocale } from '../i18n/index.js';
import { formatDateTime, formatNumber } from './format.js';
import { accountModelLabel } from './sessionModel.js';
import { keepIfStructurallyEqual } from './structuralState.js';

export const DEFAULT_KEEP_RECENT_SESSIONS = 3;
export const MAX_KEEP_RECENT_SESSIONS = 100;

function validKeepCount(value) {
  const keep = Number(value);
  return Number.isInteger(keep) && keep >= 1 && keep <= MAX_KEEP_RECENT_SESSIONS;
}

// 「我的定时任务」一批显示这么多个,滚到末尾再加一批。
export const LOOP_LIST_BATCH = 50;

// 把新取回的任务列表并进页面现有的列表:没变的任务沿用原来的对象,这样只有真正变了的
// 那几行会重画;整份都没变时返回原数组,页面完全不动。
export function mergeLoopList(previous = [], incoming = []) {
  const known = new Map(previous.map((loop) => [loop.id, loop]));
  const next = incoming.map((loop) => (
    known.has(loop?.id) ? keepIfStructurallyEqual(known.get(loop.id), loop) : loop
  ));
  const same = next.length === previous.length && next.every((loop, index) => loop === previous[index]);
  return same ? previous : next;
}

export const LOOP_TEMPLATES = [
  {
    id: 'daily-review',
    name: '每日代码健康巡检',
    description: '检查最近改动、潜在缺陷和缺失测试，并给出可执行建议。',
    prompt: '检查工作区最近的代码改动，找出潜在缺陷、兼容性风险和缺失测试。修复明确且安全的问题，运行相关测试，并总结结果。',
    form: { scheduleKind: 'period', period: 'daily', time: '09:00' },
  },
  {
    id: 'test-fix',
    name: '定时测试与问题修复',
    description: '运行核心测试，定位并修复可可靠复现的问题。',
    prompt: '运行项目的核心测试，调查失败或不稳定用例。修复能够可靠复现且属于项目代码的问题，并报告测试覆盖与遗留风险。',
    form: { scheduleKind: 'interval', intervalValue: 6, intervalUnit: 'hours' },
  },
  {
    id: 'weekly-summary',
    name: '每周代码变更总结',
    description: '汇总代码变化、未完成事项和下一步建议。',
    prompt: '汇总本周工作区中的重要代码变化、已解决问题、仍未完成的事项和技术风险。输出简洁的开发周报与下一步建议，不修改代码。',
    form: { scheduleKind: 'period', period: 'weekly', weekdays: [5], time: '17:00' },
  },
  {
    id: 'debt-audit',
    name: '依赖与技术债巡检',
    description: '检查过期依赖、安全风险和可控范围内的技术债。',
    prompt: '检查项目依赖的可用更新、已知安全风险和范围明确的技术债。只实施低风险修复，验证构建和测试，并说明其余需要人工决策的事项。',
    form: { scheduleKind: 'period', period: 'weekly', weekdays: [1], time: '10:00' },
  },
];

export function defaultLoopForm(modelName = '', now = Date.now()) {
  return {
    name: '',
    prompt: '',
    workspaceHash: '',
    useWorktree: false,
    permissionMode: 'yolo',
    modelName,
    scheduleKind: 'period',
    period: 'daily',
    weekdays: [1],
    time: '09:00',
    intervalValue: 1,
    intervalUnit: 'hours',
    onceAt: toLocalInput(now + 60 * 60 * 1000),
    validFrom: '',
    validUntil: '',
    autoArchiveOldSessions: false,
    autoDeleteOldSessions: false,
    keepRecentSessions: DEFAULT_KEEP_RECENT_SESSIONS,
    catchUpMissed: true,
    enabled: true,
  };
}

export function loopFormForTemplate(template, modelName = '', now = Date.now()) {
  const base = defaultLoopForm(modelName, now);
  if (!template) return base;
  return {
    ...base,
    ...(template.form || {}),
    name: template.name || '',
    prompt: template.prompt || '',
  };
}

export function formFromLoop(loop) {
  const schedule = loop?.schedule || {};
  const [hour, minute] = [schedule.hour ?? 9, schedule.minute ?? 0];
  return {
    ...defaultLoopForm(loop?.model_name || ''),
    name: loop?.name || '',
    prompt: loop?.prompt || '',
    workspaceHash: loop?.workspace_hash || '',
    useWorktree: !!loop?.workspace_hash && loop?.use_worktree === true,
    permissionMode: loop?.permission_mode === 'default' ? 'default' : 'yolo',
    modelName: loop?.model_name || '',
    scheduleKind: schedule.kind || 'period',
    period: schedule.period || 'daily',
    weekdays: Array.isArray(schedule.weekdays) ? schedule.weekdays : [1],
    time: `${String(hour).padStart(2, '0')}:${String(minute).padStart(2, '0')}`,
    intervalValue: schedule.interval_value || 1,
    intervalUnit: schedule.interval_unit || 'hours',
    onceAt: schedule.once_at_ms ? toLocalInput(schedule.once_at_ms) : '',
    validFrom: schedule.valid_from_ms ? toLocalInput(schedule.valid_from_ms) : '',
    validUntil: schedule.valid_until_ms ? toLocalInput(schedule.valid_until_ms) : '',
    autoDeleteOldSessions: loop?.auto_delete_old_sessions === true,
    autoArchiveOldSessions: loop?.auto_archive_old_sessions === true && loop?.auto_delete_old_sessions !== true,
    keepRecentSessions: Number.isInteger(loop?.keep_recent_sessions)
      ? loop.keep_recent_sessions
      : DEFAULT_KEEP_RECENT_SESSIONS,
    catchUpMissed: loop?.catch_up_missed !== false,
    enabled: loop?.enabled !== false,
  };
}

// 登录账号的模型名形如「(acecode:123) aurora」,显示成与输入框模型菜单一样的 Aurora。
export function loopModelLabel(name) {
  return accountModelLabel(String(name || ''));
}

// 定时任务表单的模型选项。任务现在用的模型不在列表里时(账号模型列表还没同步过来、
// 换了账号、模型被删)也留着它,否则下拉框会显示成另一个模型,一保存就悄悄换掉。
export function loopModelOptions(models = [], selectedName = '') {
  const options = [];
  const seen = new Set();
  for (const model of Array.isArray(models) ? models : []) {
    const name = String(model?.name || '');
    if (!name || seen.has(name)) continue;
    seen.add(name);
    options.push({ value: name, label: loopModelLabel(name) });
  }
  const selected = String(selectedName || '');
  if (selected && !seen.has(selected)) options.unshift({ value: selected, label: loopModelLabel(selected) });
  return options;
}

export function toLocalInput(timestamp) {
  const date = new Date(timestamp);
  if (!Number.isFinite(date.getTime())) return '';
  const offset = date.getTimezoneOffset() * 60000;
  return new Date(date.getTime() - offset).toISOString().slice(0, 16);
}

function localInputMs(value) {
  if (!value) return null;
  const timestamp = new Date(value).getTime();
  return Number.isFinite(timestamp) ? timestamp : null;
}

export function validateLoopForm(form) {
  if (!String(form?.name || '').trim()) return '请输入定时任务名称';
  if (!String(form?.prompt || '').trim()) return '请输入提示词';
  if (!String(form?.modelName || '').trim()) return '请选择模型';
  if (form.scheduleKind === 'interval' && Number(form.intervalValue) < 1) return '执行间隔必须大于 0';
  if (form.scheduleKind === 'once' && !localInputMs(form.onceAt)) return '请选择执行时间';
  const from = localInputMs(form.validFrom);
  const until = localInputMs(form.validUntil);
  if (from && until && until <= from) return '结束时间必须晚于开始时间';
  if (form.period === 'weekly' && (!Array.isArray(form.weekdays) || form.weekdays.length === 0)) {
    return '请至少选择一个星期';
  }
  const keep = Number(form.keepRecentSessions ?? DEFAULT_KEEP_RECENT_SESSIONS);
  if (!validKeepCount(keep)) {
    return '保留会话数需在 1 到 100 之间';
  }
  return '';
}

export function buildLoopPayload(form, workspaces = []) {
  const workspace = workspaces.find((item) => item.hash === form.workspaceHash);
  const [hour, minute] = String(form.time || '09:00').split(':').map(Number);
  const schedule = {
    kind: form.scheduleKind,
    valid_from_ms: localInputMs(form.validFrom),
    valid_until_ms: localInputMs(form.validUntil),
  };
  if (form.scheduleKind === 'period') {
    Object.assign(schedule, {
      period: form.period,
      weekdays: form.period === 'weekly' ? [...form.weekdays].sort((a, b) => a - b) : [],
      hour: Number.isFinite(hour) ? hour : 9,
      minute: Number.isFinite(minute) ? minute : 0,
    });
  } else if (form.scheduleKind === 'interval') {
    Object.assign(schedule, {
      interval_value: Number(form.intervalValue),
      interval_unit: form.intervalUnit,
      anchor_ms: Date.now(),
    });
  } else {
    schedule.once_at_ms = localInputMs(form.onceAt);
  }
  return {
    name: String(form.name).trim(),
    prompt: String(form.prompt).trim(),
    workspace_hash: workspace?.hash || '',
    workspace_cwd: workspace?.cwd || '',
    use_worktree: !!workspace && form.useWorktree === true,
    model_name: form.modelName,
    permission_mode: form.permissionMode === 'default' ? 'default' : 'yolo',
    auto_archive_old_sessions: form.autoArchiveOldSessions === true && form.autoDeleteOldSessions !== true,
    auto_delete_old_sessions: form.autoDeleteOldSessions === true,
    keep_recent_sessions: Number(form.keepRecentSessions ?? DEFAULT_KEEP_RECENT_SESSIONS),
    catch_up_missed: form.catchUpMissed !== false,
    schedule,
    enabled: form.enabled !== false,
  };
}

// 自动归档与自动删除互斥:打开一个就关掉另一个。
export function setLoopSessionCleanup(form, key, checked) {
  const next = { ...form, [key]: checked === true };
  if (checked === true) {
    if (key === 'autoArchiveOldSessions') next.autoDeleteOldSessions = false;
    if (key === 'autoDeleteOldSessions') next.autoArchiveOldSessions = false;
  }
  if (!next.autoArchiveOldSessions && !next.autoDeleteOldSessions && !validKeepCount(next.keepRecentSessions)) {
    next.keepRecentSessions = DEFAULT_KEEP_RECENT_SESSIONS;
  }
  return next;
}

export function loopSessionCleanupLabel(loop = {}) {
  const keep = Number.isInteger(loop.keep_recent_sessions)
    ? loop.keep_recent_sessions
    : DEFAULT_KEEP_RECENT_SESSIONS;
  if (loop.auto_delete_old_sessions === true) return `自动删除旧通知（保留 ${keep} 个）`;
  if (loop.auto_archive_old_sessions === true) return `自动归档旧通知（保留 ${keep} 个）`;
  return '';
}

export function loopScheduleLabel(schedule = {}) {
  const locale = effectiveLocale();
  const time = `${String(schedule.hour ?? 9).padStart(2, '0')}:${String(schedule.minute ?? 0).padStart(2, '0')}`;
  if (schedule.kind === 'once') return `单次 · ${formatDate(schedule.once_at_ms)}`;
  if (schedule.kind === 'interval') {
    const units = { minutes: '分钟', hours: '小时', days: '天' };
    return `每 ${formatNumber(schedule.interval_value || 1, {}, locale)} ${units[schedule.interval_unit] || '小时'}`;
  }
  if (schedule.period === 'workdays') return `工作日 ${time}`;
  if (schedule.period === 'weekly') {
    const labels = Array.from({ length: 7 }, (_, day) =>
      new Intl.DateTimeFormat(locale, { weekday: 'short', timeZone: 'UTC' })
        .format(new Date(Date.UTC(2026, 5, 7 + day))));
    const weekdays = (schedule.weekdays || []).map((day) => labels[day]);
    const list = new Intl.ListFormat(locale, { style: 'short', type: 'conjunction' })
      .format(weekdays);
    return `每周${list} ${time}`;
  }
  return `每天 ${time}`;
}

export function formatDate(value) {
  if (!value) return '—';
  const date = new Date(Number(value));
  if (!Number.isFinite(date.getTime())) return '—';
  return formatDateTime(date, {
    month: '2-digit',
    day: '2-digit',
    hour: '2-digit',
    minute: '2-digit',
  });
}

// 这次运行要不要让用户来看:'failed' / 'waiting_user' / 'stalled'(执行中但 30 分钟没动静),
// 没有要看的返回 ''。daemon 按读取时刻算好放在 attention 里;旧 daemon 没有这个字段,
// 只能从状态认出失败和等用户。
export function loopRunAttention(run) {
  if (!run || typeof run !== 'object') return '';
  if (Object.hasOwn(run, 'attention')) return typeof run.attention === 'string' ? run.attention : '';
  if (run.status === 'failed') return 'failed';
  if (run.status === 'waiting_user') return 'waiting_user';
  return '';
}

// 侧栏任务行红点的无障碍名称;不是要注意的状态返回 ''。
export function loopAttentionLabel(attention) {
  if (attention === 'failed') return '运行失败';
  if (attention === 'waiting_user') return '等待用户';
  if (attention === 'stalled') return '卡住';
  return '';
}

// 任务前面的圆点:最近一次运行有问题时一律是 attention(红),排在启停之前 —— 模型被删
// 导致的失败会顺带停用任务,这时最该让用户看到红点。
export function loopStatusDot(loop = {}) {
  const run = loop?.latest_run || null;
  if (loopRunAttention(run)) return 'attention';
  if (run?.status === 'running') return 'active';
  return loop?.enabled ? 'enabled' : 'disabled';
}

export function loopRunPresentation(run = {}) {
  const labels = {
    scheduled: '等待执行', running: '执行中', waiting_user: '等待用户',
    completed: '已完成', failed: '失败', missed: '已错过',
  };
  const reasons = {
    workspace_busy: '工作空间在该时间已有定时任务运行，已错过且不会补跑',
    daemon_offline: 'daemon 未运行，已错过且不会补跑',
    daemon_interrupted: 'daemon 退出时运行被中断',
    model_unavailable: '所选模型已不可用，定时任务已停用',
    account_model_unavailable: '登录账号的模型暂不可用，本次未运行',
    workspace_unavailable: '工作空间不可用',
    turn_error: '运行出错结束',
  };
  // 写边界事后检测:run 结束时主 checkout 里新出现的、落在 worktree 之外的改动。
  // 非空说明有写入绕过了边界(bash 脚本 / 动态目标),UI 要显式警告而不是当成功。
  const workspaceTouched = Array.isArray(run.workspace_touched)
    ? run.workspace_touched.filter((item) => typeof item === 'string' && item)
    : [];
  const attention = loopRunAttention(run);
  const stalled = attention === 'stalled';
  return {
    label: stalled ? '卡住' : labels[run.status] || run.status || '未知',
    reason: reasons[run.reason] || run.reason || (stalled ? '超过 30 分钟没有新进展' : ''),
    tone: attention ? 'error' : run.status === 'completed' ? 'ok' : run.status === 'missed' ? 'warn' : 'active',
    workspaceTouched,
    workspaceTouchedSummary: workspaceTouched.length
      ? `主 checkout 在运行期间出现 ${workspaceTouched.length} 处 worktree 之外的改动`
      : '',
  };
}
