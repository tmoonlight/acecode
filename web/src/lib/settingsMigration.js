// 设置 > 迁移:从 Claude Code / Codex / OpenCode 搬到 ACECode 的页面逻辑(纯函数)。
// 接口与规则见 docs/settings-migration.md;组件在 components/MigrationSettings.jsx。

export const MIGRATION_SOURCES = [
  { id: 'claude', title: 'Claude Code' },
  { id: 'codex', title: 'Codex' },
  { id: 'opencode', title: 'OpenCode' },
];

export const MIGRATION_STEPS = ['选择', '确认', '迁移', '完成'];

const KINDS = [
  { kind: 'model', label: '模型' },
  { kind: 'mcp', label: 'MCP 服务器' },
  { kind: 'instructions', label: '全局指令' },
  { kind: 'skill', label: '技能' },
  { kind: 'command', label: '命令' },
  { kind: 'hook', label: '钩子' },
  { kind: 'session', label: '会话' },
];

const STATUS_TEXT = {
  exists: '已存在',
  active: '已生效',
  imported: '已迁移',
};

const REASON_TEXT = {
  folder_missing: '文件夹不存在',
  no_folder: '没有项目文件夹',
  no_key: '缺少密钥',
  unsupported: '不支持',
  source_missing: '记录文件不存在',
  empty: '内容为空',
  exists: '已存在',
  imported: '已迁移',
  invalid: '配置无效',
  read_failed: '读取失败',
  write_failed: '写入失败',
  NAME_TAKEN: '名称已被占用',
};

export function migrationErrorText(error) {
  const body = error?.body && typeof error.body === 'object' ? error.body : {};
  if (body.error === 'LOCAL_ONLY') return '只能在运行 ACECode 的这台电脑上迁移';
  if (body.error === 'MIGRATION_RUNNING') return '已有一次迁移正在进行';
  return (typeof body.message === 'string' && body.message) || error?.message || '操作失败';
}

export function migrationKindLabel(kind) {
  return KINDS.find((entry) => entry.kind === kind)?.label || kind;
}

export function isSelectable(item) {
  return item?.status === 'ready';
}

// 不能勾选的项旁边显示的状态文字;可迁移的项返回空串。
export function itemStatusText(item) {
  if (!item || item.status === 'ready') return '';
  if (item.status === 'unavailable') return REASON_TEXT[item.reason] || '无法迁移';
  return STATUS_TEXT[item.status] || item.status;
}

// 行内副标题:会话带上项目与日期;「已生效」的目录显示里面有几项。
export function itemDetailText(item, now = Date.now()) {
  if (!item) return '';
  if (item.kind === 'session') {
    const where = item.placement === 'no_workspace' ? '无工作区' : item.detail;
    return [where, formatSessionTime(item.updated_at, now)].filter(Boolean).join(' · ');
  }
  if (item.status === 'active' && /^\d+$/.test(item.detail || '')) return `${item.detail} 个`;
  return item.detail || '';
}

export function reasonText(reason) {
  if (!reason) return '';
  return REASON_TEXT[reason] || reason;
}

export function initialSelection(items = []) {
  return new Set(items.filter((item) => isSelectable(item) && item.selected).map((item) => item.id));
}

// 按类别分组,保持类别顺序;会话组默认只露出「最近」的那些。
export function groupMigrationItems(items = [], { showAllSessions = false } = {}) {
  return KINDS.map(({ kind, label }) => {
    const all = items.filter((item) => item.kind === kind);
    if (!all.length) return null;
    const visible = kind === 'session' && !showAllSessions
      ? all.filter((item) => item.recent || item.status === 'ready' && item.selected)
      : all;
    return {
      kind,
      label,
      items: visible,
      hidden: all.length - visible.length,
      selectable: all.filter(isSelectable),
    };
  }).filter(Boolean);
}

// 组标题上的勾选框:none / some / all,只看可勾的项。
export function groupCheckState(group, selected) {
  const candidates = group.items.filter(isSelectable);
  if (!candidates.length) return 'none';
  const count = candidates.filter((item) => selected.has(item.id)).length;
  if (count === 0) return 'none';
  return count === candidates.length ? 'all' : 'some';
}

export function toggleGroupSelection(selected, group, on) {
  const next = new Set(selected);
  for (const item of group.items) {
    if (!isSelectable(item)) continue;
    if (on) next.add(item.id);
    else next.delete(item.id);
  }
  return next;
}

export function toggleItemSelection(selected, item) {
  const next = new Set(selected);
  if (!isSelectable(item)) return next;
  if (next.has(item.id)) next.delete(item.id);
  else next.add(item.id);
  return next;
}

const TARGET_TEXT = {
  model: '设置 > 模型',
  mcp: '设置 > MCP 服务器',
  skill: '设置 > 技能',
  command: '斜杠命令',
  session: '对应的项目',
};

// 确认页:每类迁几项、写到哪里。全局指令的目标文件由服务端放在 detail 里。
export function selectionSummary(items = [], selected = new Set()) {
  return KINDS.map(({ kind, label }) => {
    const chosen = items.filter((item) => item.kind === kind && selected.has(item.id) && isSelectable(item));
    if (!chosen.length) return null;
    const secret = chosen.filter((item) => item.secret).length;
    if (kind === 'session') {
      // 会新登记几个项目、几条放进「无工作区」是要用户知道的决策信息。
      const newProjects = new Set(chosen.filter((item) => item.placement === 'new_project')
        .map((item) => item.project || item.cwd)).size;
      const noWorkspace = chosen.filter((item) => item.placement === 'no_workspace').length;
      const parts = [];
      if (chosen.length > noWorkspace) parts.push(TARGET_TEXT.session);
      if (newProjects) parts.push(`新建 ${newProjects} 个项目`);
      if (noWorkspace) parts.push(`${noWorkspace} 个放进无工作区`);
      return { kind, label, count: chosen.length, target: parts.join(' · '), secret, newProjects, noWorkspace };
    }
    const target = kind === 'instructions' ? (chosen[0].detail || '') : (TARGET_TEXT[kind] || '');
    return { kind, label, count: chosen.length, target, secret };
  }).filter(Boolean);
}

export function selectedIds(items = [], selected = new Set()) {
  return items.filter((item) => selected.has(item.id) && isSelectable(item)).map((item) => item.id);
}

export function jobProgress(job) {
  const total = Math.max(0, Number(job?.total) || 0);
  const done = Math.min(total, Math.max(0, Number(job?.done) || 0));
  return {
    done,
    total,
    percent: total ? Math.round((done / total) * 100) : 100,
    current: job?.current || '',
    finished: job?.state === 'complete',
  };
}

export function groupOutcomes(results = []) {
  const groups = { migrated: [], skipped: [], failed: [] };
  for (const result of results) {
    const key = groups[result?.outcome] ? result.outcome : 'failed';
    groups[key].push(result);
  }
  return groups;
}

// 卡片:检测到的显示读取位置,迁移中的任务显示进度。
export function sourceCardView(source) {
  const job = source?.job;
  const running = job?.state === 'running';
  if (!source?.detected) {
    return { detail: '未检测到', button: { label: '迁移', disabled: true }, running: false };
  }
  if (running) {
    const progress = jobProgress(job);
    return {
      detail: `${progress.done} / ${progress.total}`,
      button: { label: '查看进度', disabled: false },
      running: true,
    };
  }
  return { detail: source.root || '', button: { label: '迁移', disabled: false }, running: false };
}

export function formatSessionTime(ms, now = Date.now()) {
  const value = Number(ms) || 0;
  if (!value) return '';
  const date = new Date(value);
  const sameYear = date.getFullYear() === new Date(now).getFullYear();
  const pad = (n) => String(n).padStart(2, '0');
  const day = `${pad(date.getMonth() + 1)}-${pad(date.getDate())}`;
  return sameYear ? day : `${date.getFullYear()}-${day}`;
}
