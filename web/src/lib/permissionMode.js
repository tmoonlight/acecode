export const PERMISSION_MODES = [
  { id: 'default', label: '默认权限', hint: '写/执行操作前确认', color: 'ok' },
  { id: 'auto', label: '自动模式', hint: '自动编辑并运行沙盒内命令，沙盒可用时由 AI 审批', color: 'warn' },
  { id: 'yolo', label: '完全访问权限', hint: '跳过所有工具权限确认', color: 'danger' },
];

const VALID_PERMISSION_MODES = new Set(PERMISSION_MODES.map((mode) => mode.id));

export function normalizePermissionMode(mode) {
  const value = String(mode || '').trim();
  if (value === 'auto-review' || value === 'acceptEdits' || value === 'accept-edits') return 'auto';
  return VALID_PERMISSION_MODES.has(value) ? value : 'default';
}

export function permissionModeOption(mode) {
  const normalized = normalizePermissionMode(mode);
  return PERMISSION_MODES.find((item) => item.id === normalized) || PERMISSION_MODES[0];
}
