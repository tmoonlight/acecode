import assert from 'node:assert/strict';
import { PERMISSION_MODES, normalizePermissionMode, permissionModeOption } from './permissionMode.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('permission mode normalizes daemon canonical names', () => {
  assert.equal(normalizePermissionMode('default'), 'default');
  assert.equal(normalizePermissionMode('auto'), 'auto');
  assert.equal(normalizePermissionMode('accept-edits'), 'auto');
  assert.equal(normalizePermissionMode('yolo'), 'yolo');
  assert.equal(normalizePermissionMode('auto-review'), 'auto');
  assert.equal(normalizePermissionMode(' auto-review '), 'auto');
  assert.equal(normalizePermissionMode('auto_review'), 'default');
});

run('permission mode exposes the three desktop permission options', () => {
  assert.deepEqual(
    PERMISSION_MODES.map(({ id, label }) => ({ id, label })),
    [
      { id: 'default', label: '默认权限' },
      { id: 'auto', label: '自动模式' },
      { id: 'yolo', label: '完全访问权限' },
    ],
  );
});

run('permission mode accepts legacy camelCase UI value', () => {
  assert.equal(normalizePermissionMode('acceptEdits'), 'auto');
});

run('permission mode falls back to default for invalid values', () => {
  assert.equal(normalizePermissionMode(''), 'default');
  assert.equal(normalizePermissionMode('ask'), 'default');
  assert.equal(normalizePermissionMode('plan'), 'default');
});

run('permission mode option returns display metadata', () => {
  const plan = permissionModeOption('plan');
  assert.equal(plan.label, '默认权限');
  assert.equal(plan.color, 'ok');

  const review = permissionModeOption('auto-review');
  assert.equal(review, permissionModeOption('auto'));
  assert.equal(review.label, '自动模式');
  assert.match(review.hint, /沙盒可用时由 AI 审批/);
  assert.equal(review.color, 'warn');

  const option = permissionModeOption('yolo');
  assert.equal(option.label, '完全访问权限');
  assert.equal(option.color, 'danger');
});
