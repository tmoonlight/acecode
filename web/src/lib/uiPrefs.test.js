import assert from 'node:assert/strict';
import {
  DEFAULT_FONT_SIZE,
  DEFAULT_UI_PREFS,
  effectiveFontSize,
  effectiveMessageAutoCollapse,
  effectiveSidePanelListCollapsed,
  effectiveShowAceCodeAvatar,
  expandRightPanel,
  revealRightPanelDetails,
  rightPanelHidden,
  summaryPanelHidden,
  toggleRightPanel,
  FONT_SIZE_VALUES,
  validateUiPrefs,
} from './uiPrefs.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('消息折叠偏好兼容旧缓存，只有显式 false 关闭，非法缓存被拒绝', () => {
  assert.equal(DEFAULT_UI_PREFS.messageAutoCollapse, true);
  assert.equal(effectiveMessageAutoCollapse({}), true);
  assert.equal(effectiveMessageAutoCollapse({ messageAutoCollapse: false }), false);
  assert.equal(validateUiPrefs({ ...DEFAULT_UI_PREFS, messageAutoCollapse: false }), true);
  assert.equal(validateUiPrefs({ ...DEFAULT_UI_PREFS, messageAutoCollapse: 'false' }), false);
});

run('DEFAULT_UI_PREFS keeps ACECode avatar hidden by default', () => {
  assert.equal(DEFAULT_UI_PREFS.showAceCodeAvatar, false);
  assert.equal(effectiveShowAceCodeAvatar(DEFAULT_UI_PREFS), false);
});

run('DEFAULT_UI_PREFS uses medium font size by default', () => {
  assert.equal(DEFAULT_FONT_SIZE, 'medium');
  assert.equal(DEFAULT_UI_PREFS.fontSize, 'medium');
  assert.equal(effectiveFontSize(DEFAULT_UI_PREFS), 'medium');
});

run('DEFAULT_UI_PREFS keeps the right navigation list expanded by default', () => {
  assert.equal(DEFAULT_UI_PREFS.sidePanelListCollapsed, false);
  assert.equal(effectiveSidePanelListCollapsed(DEFAULT_UI_PREFS), false);
});

run('摘要面板默认收起，兼容缺少字段的旧偏好并尊重两个已保存的开关值', () => {
  const legacy = { view: 'single', sidePanelCollapsed: false };
  assert.equal(summaryPanelHidden(DEFAULT_UI_PREFS), true);
  assert.equal(validateUiPrefs(legacy), true);
  assert.equal(summaryPanelHidden(legacy), true);
  for (const summaryPanelCollapsed of [true, false]) {
    const saved = { ...legacy, summaryPanelCollapsed };
    assert.equal(validateUiPrefs(saved), true);
    assert.equal(summaryPanelHidden(saved), summaryPanelCollapsed);
  }
});

run('validateUiPrefs accepts old objects without showAceCodeAvatar', () => {
  assert.equal(validateUiPrefs({
    view: 'single',
    sidePanelCollapsed: false,
    sidebarCollapsed: true,
    sidePanelMaximized: false,
  }), true);
});

// 触发场景:右侧面板没收起,但当前没有页签可看(列表在页签里面,没有页签就什么都不显示)。
// 期望行为:算作隐藏;此时再「打开」不改任何偏好(由调用方开一个空白页签),
//           列表的收起偏好原样保留。
// 回归表现:开合右侧面板把用户收起的列表又强制带出来。
run('right panel without tabs counts as hidden and toggling keeps the list preference', () => {
  const before = { ...DEFAULT_UI_PREFS, sidePanelCollapsed: false, sidePanelListCollapsed: true, sidePanelMaximized: true };
  assert.equal(rightPanelHidden(before, false), true);
  assert.strictEqual(toggleRightPanel(before, false), before);
  for (const sidePanelListCollapsed of [true, false]) {
    assert.equal(rightPanelHidden({ ...before, sidePanelListCollapsed }, false), true);
    assert.equal(rightPanelHidden({ ...before, sidePanelListCollapsed }, true), false);
  }
});

// 触发场景:右侧面板开着(有页签),用户收起它,之后再打开。
// 期望行为:收起只动总开关;再打开时列表的收起偏好还是用户原来选的。
run('right panel closes and reopens without touching the list preference', () => {
  const before = { ...DEFAULT_UI_PREFS, sidePanelCollapsed: false, sidePanelListCollapsed: true };
  assert.equal(rightPanelHidden(before, true), false);
  const closed = toggleRightPanel(before, true);
  assert.equal(closed.sidePanelCollapsed, true);
  assert.equal(closed.sidePanelListCollapsed, true);
  assert.equal(rightPanelHidden(closed, true), true);
  assert.deepEqual(toggleRightPanel(closed, false), before);
});

// 触发场景:右侧面板里有页签,用户用顶栏按钮把整个右侧收起,再点一次打开。
// 期望行为:只展开总开关,列表保持收起前的样子(收着就还收着,用户自己展开过的就跟着回来),
//       其它布局偏好不动;本来就没收起时原样返回同一个对象。
// 回归表现:每次重新打开都把列表强制带出来(只看详情的用户每次都得再收一遍)。
run('reopening the right panel from the top bar keeps the list as it was', () => {
  for (const sidePanelListCollapsed of [true, false]) {
    const closed = { ...DEFAULT_UI_PREFS, sidePanelCollapsed: true, sidePanelListCollapsed, sidePanelMaximized: true };
    const opened = expandRightPanel(closed);
    assert.deepEqual(opened, { ...closed, sidePanelCollapsed: false });
    assert.equal(closed.sidePanelCollapsed, true);
    assert.strictEqual(expandRightPanel(opened), opened);
  }
  // 展开后有页签可看才不算隐藏;没有页签时仍算隐藏,要由调用方开出页签。
  const detailsOnly = expandRightPanel({ ...DEFAULT_UI_PREFS, sidePanelCollapsed: true, sidePanelListCollapsed: true });
  assert.equal(rightPanelHidden(detailsOnly, true), false);
  assert.equal(rightPanelHidden(detailsOnly, false), true);
});

// 触发场景:右侧面板收着时点了对话里的文件链接,要把详情露出来。
// 期望行为:只展开总开关;列表(文件树 / 变更列表)的收起偏好原样保留。
run('opening details from a fully hidden right panel keeps the list preference', () => {
  for (const sidePanelListCollapsed of [false, true, undefined]) {
    const before = { ...DEFAULT_UI_PREFS, sidePanelListCollapsed, sidePanelMaximized: true };
    const after = revealRightPanelDetails(before);
    assert.deepEqual(after, { ...before, sidePanelCollapsed: false });
    assert.equal(rightPanelHidden(after, true), false);
    assert.equal(before.sidePanelCollapsed, true);
    assert.strictEqual(revealRightPanelDetails(after), after);
  }
});

run('opening details preserves an already visible or independently hidden list', () => {
  for (const sidePanelListCollapsed of [false, true, undefined]) {
    const before = { ...DEFAULT_UI_PREFS, sidePanelCollapsed: false, sidePanelListCollapsed };
    assert.strictEqual(revealRightPanelDetails(before), before);
    assert.equal(rightPanelHidden(before, true), false);
  }
});

run('validateUiPrefs accepts legacy objects without sidePanelListCollapsed', () => {
  const legacy = {
    view: 'single',
    sidePanelCollapsed: false,
    sidebarCollapsed: true,
    sidePanelMaximized: false,
  };
  assert.equal(validateUiPrefs(legacy), true);
  assert.equal(effectiveSidePanelListCollapsed(legacy), false);
});

run('validateUiPrefs accepts and resolves list-only collapse state', () => {
  const collapsed = {
    ...DEFAULT_UI_PREFS,
    sidePanelListCollapsed: true,
  };
  assert.equal(validateUiPrefs(collapsed), true);
  assert.equal(effectiveSidePanelListCollapsed(collapsed), true);
});

run('validateUiPrefs rejects non-boolean sidePanelListCollapsed', () => {
  assert.equal(validateUiPrefs({
    ...DEFAULT_UI_PREFS,
    sidePanelListCollapsed: 'false',
  }), false);
});

run('validateUiPrefs accepts legacy objects without fontSize', () => {
  assert.equal(validateUiPrefs({
    view: 'single',
    sidePanelCollapsed: false,
    sidebarCollapsed: true,
    sidePanelMaximized: false,
    showAceCodeAvatar: false,
  }), true);
});

run('validateUiPrefs accepts small, medium, and large font sizes', () => {
  for (const fontSize of FONT_SIZE_VALUES) {
    assert.equal(validateUiPrefs({
      ...DEFAULT_UI_PREFS,
      fontSize,
    }), true);
  }
});

run('validateUiPrefs rejects invalid fontSize values', () => {
  assert.equal(validateUiPrefs({
    ...DEFAULT_UI_PREFS,
    fontSize: 'huge',
  }), false);
});

run('effectiveFontSize returns medium for missing and invalid values', () => {
  assert.equal(effectiveFontSize({
    view: 'single',
    sidePanelCollapsed: false,
  }), 'medium');
  assert.equal(effectiveFontSize({
    ...DEFAULT_UI_PREFS,
    fontSize: 'huge',
  }), 'medium');
});

run('effectiveShowAceCodeAvatar treats missing value as hidden', () => {
  assert.equal(effectiveShowAceCodeAvatar({
    view: 'single',
    sidePanelCollapsed: false,
  }), false);
});

run('effectiveShowAceCodeAvatar ignores explicit true and stays hidden', () => {
  assert.equal(effectiveShowAceCodeAvatar({
    ...DEFAULT_UI_PREFS,
    showAceCodeAvatar: true,
  }), false);
});

run('validateUiPrefs rejects non-boolean showAceCodeAvatar', () => {
  assert.equal(validateUiPrefs({
    ...DEFAULT_UI_PREFS,
    showAceCodeAvatar: 'false',
  }), false);
});
