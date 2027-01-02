import assert from 'node:assert/strict';
import { PERMISSION_MODES, normalizePermissionMode, permissionModeOption, visiblePermissionMode } from './permissionMode.js';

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

// 触发场景:A 会话是完全访问权限、B 会话是默认权限,从 A 切到 B,B 的权限接口还没返回。
// 期望:立刻显示 B 的:先用切换前取到的记录里带的,没有就用侧栏行自带的;读到之后只认读到的。
// 回归:一直挂着 A 的「完全访问权限」,直到接口返回。
run('切到另一个会话后不再显示上一个会话的权限', () => {
  const read = { sid: 'a', mode: 'yolo', home: 'default' };
  assert.equal(visiblePermissionMode({ sid: 'b', read, prefetched: 'default', ref: { permission_mode: 'yolo' } }), 'default');
  assert.equal(visiblePermissionMode({ sid: 'b', read, ref: { permission_mode: 'accept-edits' } }), 'auto');
  assert.equal(visiblePermissionMode({ sid: 'a', read, prefetched: 'default' }), 'yolo');
});

// 触发场景:从通知、链接打开会话,权限还没读回来,也没有别的来源。
// 期望:空串(界面不显示权限按钮)。回归:当成「默认权限」,而它可能正是完全访问权限。
run('不知道会话的权限时不谎报默认权限', () => {
  assert.equal(visiblePermissionMode({ sid: 'b', read: { sid: 'a', mode: 'yolo', home: 'default' }, ref: { sessionId: 'b' } }), '');
});

// 触发场景:从完全访问权限的会话回到首页,默认权限还没读回来。
// 期望:显示首页上次的值,不是刚才那个会话的;从没读过时是空串(不显示),不猜成默认权限。
run('回到首页显示首页自己的权限', () => {
  assert.equal(visiblePermissionMode({ sid: '', read: { sid: 'a', mode: 'yolo', home: 'auto' } }), 'auto');
  assert.equal(visiblePermissionMode({ sid: '', read: { sid: '', mode: 'auto', home: 'auto' } }), 'auto');
  assert.equal(visiblePermissionMode({ sid: '', read: { sid: null, mode: '', home: '' } }), '');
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
  assert.match(review.hint, /需要确认的操作由 AI 审批/);
  assert.equal(review.color, 'warn');

  const option = permissionModeOption('yolo');
  assert.equal(option.label, '完全访问权限');
  assert.equal(option.color, 'danger');
});
