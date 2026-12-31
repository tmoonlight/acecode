const ACTIVE_STATES = new Set(['pending', 'running']);

const PHASE_LABELS = {
  checking: '正在检查更新',
  downloading: '正在下载安装包',
  verifying: '正在校验安装包',
  extracting: '正在解压安装包',
  installing: '正在安装更新',
  complete: '升级安装完成',
};

const PHASE_PROGRESS = {
  checking: 5,
  verifying: 78,
  extracting: 86,
  installing: 95,
  complete: 100,
};

export function updateJobIsActive(job) {
  return ACTIVE_STATES.has(job?.state);
}

function parseVersion(value) {
  const match = String(value || '').trim()
    .match(/^v?(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.-]+))?(?:\+.*)?$/);
  return match && { core: match.slice(1, 4).map(Number), pre: match[4] ? match[4].split('.') : [] };
}

// 语义化版本比较;任一边解析不出来就当作「不更新」。
export function updateVersionIsNewer(candidate, current) {
  const a = parseVersion(candidate);
  const b = parseVersion(current);
  if (!a || !b) return false;
  for (let i = 0; i < 3; i += 1) if (a.core[i] !== b.core[i]) return a.core[i] > b.core[i];
  if (!a.pre.length || !b.pre.length) return !a.pre.length && b.pre.length > 0;
  for (let i = 0; i < Math.max(a.pre.length, b.pre.length); i += 1) {
    const x = a.pre[i];
    const y = b.pre[i];
    if (x === y) continue;
    if (x === undefined || y === undefined) return y === undefined;
    const numericX = /^\d+$/.test(x);
    const numericY = /^\d+$/.test(y);
    if (numericX && numericY) return Number(x) > Number(y);
    if (numericX !== numericY) return numericY;
    return x > y;
  }
  return false;
}

// 已装好、等重启的包是否被更新的版本超过了。回滚是用户主动装旧版,不算被超过。
export function updateSupersedesInstalled(status, job) {
  return job?.state === 'succeeded' && !!job?.restart_required && !updateJobIsRollback(job)
    && status?.status === 'available'
    && updateVersionIsNewer(status.latest_version, job.target_version);
}

// 回滚任务由 daemon 标 rollback: true(target_version 比当前低)。
export function updateJobIsRollback(job) {
  return job?.rollback === true;
}

export function updateJobPhaseLabel(job) {
  const rollback = updateJobIsRollback(job);
  if (job?.state === 'cancelled') return rollback ? '回滚已取消' : '升级已取消';
  if (job?.cancel_requested) return rollback ? '正在取消回滚' : '正在取消升级';
  if (job?.state === 'failed') return rollback ? '回滚失败' : '升级失败';
  if (job?.state === 'succeeded') return rollback ? '回滚完成' : '升级安装完成';
  return PHASE_LABELS[job?.phase] || (rollback ? '正在准备回滚' : '正在准备升级');
}

// 版本更新记录里的「回滚到此版本」只在没有任务在跑、也没有等待重启的安装时出现。
export function updateDialogAllowsRollback(mode, { starting = false, restarting = false } = {}) {
  return !starting && !restarting
    && ['confirm', 'up_to_date', 'failure', 'cancelled'].includes(mode);
}

export function updateJobCanCancel(job) {
  return updateJobIsActive(job)
    && job?.can_cancel !== false
    && !job?.cancel_requested;
}

export function updateJobProgress(job) {
  if (!job) return 0;
  if (job.state === 'succeeded') return 100;
  if (job.phase === 'downloading') {
    const raw = Number(job.percent);
    const bounded = Number.isFinite(raw) ? Math.max(0, Math.min(100, raw)) : 0;
    return Math.round(10 + bounded * 0.6);
  }
  return PHASE_PROGRESS[job.phase] ?? 0;
}

function boundedUpdateProgress(value) {
  const numeric = Number(value);
  return Number.isFinite(numeric) ? Math.max(0, Math.min(100, numeric)) : 0;
}

export function nondecreasingUpdateProgress(previous, next) {
  return Math.max(boundedUpdateProgress(previous), boundedUpdateProgress(next));
}

export function updateRestartMessage(job) {
  if (job?.state !== 'succeeded' || !job?.restart_required) return '';
  if (updateJobIsRollback(job)) return '回滚已安装。请完全退出并重新启动 ACECode。';
  return '升级已安装。请完全退出并重新启动 ACECode；当前窗口仍在运行旧版本。';
}

export function normalizeUpdateReleases(releases) {
  if (!Array.isArray(releases)) return [];
  const normalized = [];
  for (const release of releases) {
    if (!release || typeof release !== 'object') continue;
    const version = typeof release.version === 'string' ? release.version.trim() : '';
    const notes = typeof release.notes === 'string' ? release.notes.trim() : '';
    if (!version || !notes) continue;
    normalized.push({
      version,
      published_at: typeof release.published_at === 'string'
        ? release.published_at.trim()
        : '',
      notes,
      rollback_available: release.rollback_available === true,
    });
  }
  return normalized;
}

export function formatUpdatePublishedDate(value) {
  const text = typeof value === 'string' ? value.trim() : '';
  if (!text) return '';
  const isoDate = text.match(/^(\d{4}-\d{2}-\d{2})(?:T|$)/);
  return isoDate ? isoDate[1] : text;
}

export function desktopUpdateRestartAvailable(
  win = typeof window !== 'undefined' ? window : undefined,
) {
  return typeof win?.aceDesktop_restartApp === 'function';
}

function parseDesktopRestartResult(raw) {
  if (typeof raw !== 'string') return raw;
  const text = raw.trim();
  return text ? JSON.parse(text) : null;
}

export async function requestDesktopUpdateRestart(
  win = typeof window !== 'undefined' ? window : undefined,
) {
  if (!desktopUpdateRestartAvailable(win)) {
    throw new Error('当前运行模式不支持自动重启，请完全退出后重新启动 ACECode');
  }
  const result = parseDesktopRestartResult(await win.aceDesktop_restartApp());
  if (!result || result.ok !== true) {
    throw new Error(String(result?.error || 'ACECode 无法自动重启'));
  }
  return result;
}

export function updateDialogMode(job, updateStatus = null) {
  if (updateStatus?.status === 'store_managed') return 'store_managed';
  if (!job) {
    return updateStatus?.status === 'up_to_date' ? 'up_to_date' : 'confirm';
  }
  if (updateJobIsActive(job)) return 'running';
  if (job.state === 'succeeded') return 'success';
  if (job.state === 'cancelled') return 'cancelled';
  if (job.state === 'failed') return 'failure';
  return 'confirm';
}
