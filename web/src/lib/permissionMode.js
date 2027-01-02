export const PERMISSION_MODES = [
  { id: 'default', label: '默认权限', hint: '写/执行操作前确认', color: 'ok' },
  { id: 'auto', label: '自动模式', hint: '自动编辑并运行沙盒内命令，需要确认的操作由 AI 审批', color: 'warn' },
  { id: 'yolo', label: '完全访问权限', hint: '跳过所有工具权限确认', color: 'danger' },
];

const VALID_PERMISSION_MODES = new Set(PERMISSION_MODES.map((mode) => mode.id));

export function normalizePermissionMode(mode) {
  const value = String(mode || '').trim();
  if (value === 'auto-review' || value === 'acceptEdits' || value === 'accept-edits') return 'auto';
  return VALID_PERMISSION_MODES.has(value) ? value : 'default';
}

// 输入框该显示哪个权限。read = {sid, mode, home} 是最近一次读到或选定的,mode 只认它自己的会话
// (sid 为空是首页,即新会话的默认权限);home 是首页上次的值,回首页先显示它,从没读过是空串。
// 会话的还没读回来时用切换前取到的记录里带的,再不行用导航目标自带的,绝不显示上一个会话的;
// 都没有时返回空串(不显示权限按钮),不能当成「默认权限」:它可能正是完全访问权限。
export function visiblePermissionMode({ sid, read, prefetched, ref } = {}) {
  if (read?.sid === sid) return read.mode;
  if (!sid) return read?.home || '';
  const known = prefetched || ref?.permission_mode;
  return known ? normalizePermissionMode(known) : '';
}

export function permissionModeOption(mode) {
  const normalized = normalizePermissionMode(mode);
  return PERMISSION_MODES.find((item) => item.id === normalized) || PERMISSION_MODES[0];
}
