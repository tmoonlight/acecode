import assert from 'node:assert/strict';
import fs from 'node:fs';
import { DEFAULT_SINGLE_LAYOUT, solveSingleContentLayout } from './singleLayout.js';
import { clampPopupWidth, popupWidthRange, solveResponsiveSidebars, SIDEBAR_RESTORE_MARGIN } from './responsiveSidebars.js';

const defaults = {
  widths: DEFAULT_SINGLE_LAYOUT,
  preferences: { sidebarCollapsed: false, sidePanelCollapsed: false, sidePanelListCollapsed: false },
};
const solve = (width, options = {}) => solveResponsiveSidebars({ ...defaults, shellWidth: width, ...options });
// 右侧面板只有详情页签这一块(列表在页签里面):有页签可看才算在。列表展开时它的宽度算在
// 面板里:详情最窄 420 + 列表 280 = 700。
const withTabs = (width, options = {}) => solve(width, { previewAvailable: true, ...options });
const RIGHT_WITH_LIST = 420 + 280;
for (const width of [300, 412]) {
  const mobile = solve(width, { touch: true });
  assert.equal(mobile.canDockRight, false);
  assert.equal(mobile.canDockLeft, false);
  assert.equal(mobile.rightDocked, false);
}
assert.equal(solve(960, { touch: true }).canDockRight, true);
function run(name, test) { test(); console.log(`[pass] ${name}`); }

run('popup resize bounds leave an outside click area and preserve the saved width across viewport clamps', () => {
  const savedWidth = 620;
  const range = popupWidthRange(800, 420);
  assert.deepEqual(range, { min: 420, max: 776 });
  assert.equal(clampPopupWidth(100, range), 420);
  assert.equal(clampPopupWidth(1000, range), 776);
  assert.equal(clampPopupWidth(savedWidth, popupWidthRange(480, 420)), 456);
  assert.equal(clampPopupWidth(savedWidth, range), savedWidth);
  assert.deepEqual(popupWidthRange(320, 420), { min: 296, max: 296 });
  assert.deepEqual(popupWidthRange(0, 160), { min: 0, max: 0 });
});

run('resizing either popup never changes the docked layout decision', () => {
  for (const width of [700, 800, 1100, 1400]) {
    const initial = solve(width, { previewAvailable: true });
    for (const sidebarPopup of [160, 400, 650]) for (const rightPanelPopup of [420, 600, 900]) {
      assert.deepEqual(solve(width, { previewAvailable: true,
        widths: { ...DEFAULT_SINGLE_LAYOUT, sidebarPopup, rightPanelPopup } }), initial);
    }
  }
});

run('transcript pressure only collapses the left sidebar, including a wide custom left bar', () => {
  for (const sidebar of [160, 270, 360]) {
    const widths = { ...DEFAULT_SINGLE_LAYOUT, sidebar };
    let previous = withTabs(1920, { widths });
    assert.equal(previous.leftDocked, true);
    assert.equal(previous.rightDocked, true);
    for (let width = 1920; width >= 320; width -= 1) {
      previous = withTabs(width, { widths, previous });
      assert.equal(previous.rightAutoCollapsed, false);
      assert.equal(previous.rightDocked, true);
      assert.equal(previous.canDockRight, true);
      const transcript = width - (previous.leftDocked ? sidebar : 0)
        - RIGHT_WITH_LIST - 6;
      assert.ok(transcript >= Math.min(350, width - RIGHT_WITH_LIST - 6));
    }
  }
});

run('left collapse uses 350px of transcript with either manual right-panel state for every font size', () => {
  for (const fontSize of ['small', 'medium', 'large']) {
    for (const sidePanelCollapsed of [false, true]) {
      const options = { fontSize, preferences: { ...defaults.preferences, sidePanelCollapsed } };
      const threshold = 270 + (sidePanelCollapsed ? 0 : RIGHT_WITH_LIST) + 350 + 6;
      assert.equal(withTabs(threshold, options).leftDocked, true);
      assert.equal(withTabs(threshold - 1, options).leftDocked, false);
      assert.equal(withTabs(threshold - 1, options).rightDocked, !sidePanelCollapsed);
    }
  }
});

run('restore uses predicted expanded geometry plus hysteresis, without oscillation', () => {
  const threshold = 270 + RIGHT_WITH_LIST + 356;
  let state = withTabs(threshold - 1);
  assert.equal(state.leftDocked, false);
  for (let i = 0; i < 30; i++) {
    state = withTabs(threshold + (i % 2 ? 1 : -1), { previous: state });
    assert.equal(state.leftDocked, false);
  }
  state = withTabs(threshold + SIDEBAR_RESTORE_MARGIN, { previous: state });
  assert.equal(state.leftDocked, true);
  state = withTabs(threshold, { previous: state });
  assert.equal(state.leftDocked, true);
});

run('all persisted open/closed combinations survive shrink, grow and a fresh load', () => {
  for (const sidebarCollapsed of [true, false]) for (const sidePanelCollapsed of [true, false]) {
    const preferences = Object.freeze({ sidebarCollapsed, sidePanelCollapsed, sidePanelListCollapsed: false });
    const options = { preferences, previewAvailable: true };
    let previous = solve(1920, options);
    for (const width of [1100, 800, 500, 320, 500, 800, 1100, 1920]) {
      previous = solve(width, { ...options, previous });
      if (sidebarCollapsed) assert.equal(previous.leftDocked, false);
      assert.equal(previous.rightDocked, !sidePanelCollapsed);
    }
    assert.equal(previous.leftDocked, !sidebarCollapsed);
    assert.equal(previous.rightDocked, !sidePanelCollapsed);
    assert.deepEqual(previous, solve(1920, options));
  }
});

run('previews and subagent transcripts contribute real width, while auto-fit can retain readable chat', () => {
  assert.equal(solve(1300).leftDocked, true);
  assert.equal(solve(1300, { previewAvailable: true }).leftDocked, false);
  assert.equal(solve(1300, { previewAvailable: true }).rightDocked, true);
  // 子代理记录占 380:对话区保底变成 736。没有页签时右侧不在,只看左栏;有页签时再加右侧。
  assert.equal(solve(1000, { subagentOpen: true }).leftDocked, false);
  assert.equal(solve(1006, { subagentOpen: true }).leftDocked, true);
  assert.equal(solve(1006, { subagentOpen: true }).rightDocked, false);
  assert.equal(withTabs(1700, { subagentOpen: true }).leftDocked, false);
  assert.equal(withTabs(1700, { subagentOpen: true }).rightDocked, true);
  const state = solve(1920, { previewAvailable: true, previewAutoFit: true });
  assert.equal(state.rightDocked, true);
  const layout = solveSingleContentLayout({ contentWidth: 1920 - 270, previewPanelVisible: true,
    minimumChatWidth: state.minimumChatWidth, previewPanelAutoFit: true });
  assert.ok(layout.chatWidth - 6 >= 350);
});

run('only the left panel requires enough width to expand in place', () => {
  const preferences = { sidebarCollapsed: true, sidePanelCollapsed: true };
  assert.equal(solve(600, { preferences }).canDockLeft, false);
  assert.equal(solve(600, { preferences }).canDockRight, true);
  assert.equal(solve(1920, { preferences }).canDockLeft, true);
  assert.equal(solve(1920, { preferences }).canDockRight, true);
  assert.equal(withTabs(1300, { preferences: { ...preferences, sidePanelCollapsed: false } }).canDockLeft, false);
});

run('manually hidden right content reserves no width, while visible details still count', () => {
  const closed = { ...defaults.preferences, sidePanelCollapsed: true };
  assert.equal(solve(700, { preferences: closed, previewAvailable: true }).leftDocked, true);
  const listClosed = { ...defaults.preferences, sidePanelListCollapsed: true };
  assert.equal(solve(700, { preferences: listClosed }).leftDocked, true);
  assert.equal(solve(1000, { preferences: listClosed, previewAvailable: true }).leftDocked, false);
  assert.equal(solve(1100, { preferences: listClosed, previewAvailable: true }).leftDocked, true);
  // 没有页签:右侧不在,列表的宽度也不占位(列表在页签里面)。
  assert.equal(solve(626).leftDocked, true);
  assert.equal(solve(626).rightDocked, false);
  const stale = withTabs(480, { previous: { rightAutoCollapsed: true } });
  assert.equal(stale.rightAutoCollapsed, false);
  assert.equal(stale.rightDocked, true);
});

// 触发场景:右侧面板开着,但开着的页签里没有带列表的(只有终端、新标签页这类),列表的
//           「收起」偏好是展开。
// 期望行为:列表那一栏不占宽度,左栏按「只有详情」的宽度判定(270 + 420 + 356 = 1046);
//           开了文件 / 变更页签之后才把列表的 280 算进去(1326)。
// 回归表现:只开了一个终端页签,左侧会话列表却提前 280px 被挤掉。
run('the list column only reserves width while a tab that has a list is open', () => {
  assert.equal(withTabs(1046, { listAvailable: false }).leftDocked, true);
  assert.equal(withTabs(1045, { listAvailable: false }).leftDocked, false);
  assert.equal(withTabs(1046, { listAvailable: true }).leftDocked, false);
  assert.equal(withTabs(1326, { listAvailable: true }).leftDocked, true);
  // 列表收着时两者没有区别。
  const listClosed = { ...defaults.preferences, sidePanelListCollapsed: true };
  assert.equal(withTabs(1046, { preferences: listClosed, listAvailable: true }).leftDocked, true);
});

run('explicit maximized preview and disabled layout retain their existing behavior', () => {
  const maximized = solve(800, { previewAvailable: true,
    preferences: { ...defaults.preferences, sidePanelMaximized: true } });
  assert.equal(maximized.active, false);
  assert.equal(maximized.rightDocked, true);
  assert.equal(solve(320, { enabled: false }).leftDocked, true);
});

run('the native window minimum allows reaching a transcript-only layout for every supported sidebar width', () => {
  const header = fs.readFileSync(new URL('../../../src/apps/desktop/web_host.hpp', import.meta.url), 'utf8');
  const minimum = Number(header.match(/kMinimumDesktopWindowWidth\s*=\s*(\d+)/)?.[1]);
  assert.ok(minimum > 0, 'read the production native window minimum');
  for (const sidebar of [160, 270, 360]) {
    const state = solve(minimum, { widths: { ...DEFAULT_SINGLE_LAYOUT, sidebar },
      preferences: { ...defaults.preferences, sidePanelCollapsed: true } });
    assert.equal(state.leftDocked, false, `native minimum ${minimum} must allow the ${sidebar}px left sidebar to collapse`);
    assert.equal(state.rightDocked, false, 'native resizing must reach a transcript-only layout');
  }
});

run('摘要面板最先让位:放不下时先收它,左侧会话列表和右侧面板保持原判定', () => {
  // 默认宽度:左栏 270 + 摘要 280 + 右侧面板 700(详情最窄 420 + 列表 280)+ 对话保底 356 = 1606。
  const preferences = { ...defaults.preferences, summaryPanelCollapsed: false };
  const withSummary = (width, options = {}) => withTabs(width, { summaryAvailable: true, preferences, ...options });
  const full = withSummary(1606);
  assert.equal(full.summaryDocked, true);
  assert.equal(full.leftDocked, true);
  // 场景:差 1px 放不下三栏 → 只收摘要面板,左栏与右侧面板不受影响,开关改走悬浮。
  const tight = withSummary(1605);
  assert.equal(tight.summaryDocked, false);
  assert.equal(tight.summaryAutoCollapsed, true);
  assert.equal(tight.canDockSummary, false);
  assert.equal(tight.leftDocked, true);
  assert.equal(tight.rightDocked, true);
  // 场景:窄到左栏都要收起 → 摘要面板一定也收起(它的优先级更低)。
  const narrow = withSummary(900);
  assert.equal(narrow.leftDocked, false);
  assert.equal(narrow.summaryDocked, false);
  // 场景:左栏是用户自己收起的 → 摘要面板按「没有左栏」的空间判定。
  const leftClosed = { ...preferences, sidebarCollapsed: true };
  assert.equal(withSummary(1335, { preferences: leftClosed }).summaryDocked, false);
  assert.equal(withSummary(1336, { preferences: leftClosed }).summaryDocked, true);
  // 场景:刚被挤掉后回弹需要多 64px 余量,避免在临界宽度来回闪。
  assert.equal(withSummary(1606, { previous: { summaryAutoCollapsed: true } }).summaryDocked, false);
  assert.equal(withSummary(1670, { previous: { summaryAutoCollapsed: true } }).summaryDocked, true);
  // 场景:手机抽屉布局 → 摘要面板不停靠。
  assert.equal(withSummary(1400, { touch: true, shellWidth: 400 }).summaryDocked, false);
});

run('摘要面板关掉或当前页面没有它时,不占位也不影响左栏判定', () => {
  assert.equal(solve(1400, { summaryAvailable: true }).summaryDocked, false);
  const hidden = solve(1400, { summaryAvailable: true,
    preferences: { ...defaults.preferences, summaryPanelCollapsed: true } });
  // 用户主动关掉:不停靠、不算「被挤掉」,但空间足够时开关仍可直接停靠。
  assert.equal(hidden.summaryDocked, false);
  assert.equal(hidden.summaryAutoCollapsed, false);
  assert.equal(hidden.canDockSummary, true);
  // 循环任务 / 专家组件页没有摘要面板:任何宽度都不停靠。
  const preferences = { ...defaults.preferences, summaryPanelCollapsed: false };
  const unavailable = solve(1400, { preferences });
  assert.equal(unavailable.summaryDocked, false);
  assert.equal(unavailable.canDockSummary, false);
  // 摘要面板不参与左栏判定:同一宽度下有无摘要,左栏结论相同。
  for (const width of [700, 900, 1100, 1185, 1400]) {
    assert.equal(solve(width, { summaryAvailable: true, preferences }).leftDocked, solve(width).leftDocked);
  }
});
