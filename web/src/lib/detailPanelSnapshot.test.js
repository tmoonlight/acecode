import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { detailPanelSnapshot, withDetailPanelSnapshot } from './detailPanelSnapshot.js';
import {
  activePreviewTab,
  openBrowserTab,
  openFileTab,
  openTerminalTab,
  updateFileTabDraft,
  visiblePreviewTabs,
} from './previewTabs.js';

function run(name, fn) { fn(); console.log(`[pass] ${name}`); }

const view = { scopeKey: 'N:/proj', sessionId: 's1' };

function stateWithThreeTabs() {
  let state = openTerminalTab({}, { ...view, ptyId: 'pty-7', title: 'C:\\Program Files\\PowerShell\\7\\pwsh.exe' });
  state = openBrowserTab(state, { ...view, pageId: 'page-1', title: '旧标题' });
  state = openFileTab(state, { ...view, cwd: 'N:/proj', path: 'docs/plan.md' });
  return state;
}

function snapshotOf(state, options = {}) {
  return detailPanelSnapshot({
    tabs: visiblePreviewTabs(state, view),
    activeKey: activePreviewTab(state, view)?.key || '',
    ...options,
  });
}

// 场景:面板显示着,当前页签是文件。期望:panel=shown、当前页签可见、路径是绝对路径,
// 终端标题只留程序名(Windows 默认把完整 exe 路径当窗口标题),浏览器网址从页面登记表取。
run('面板显示时快照带上当前页签与各页签的标识', () => {
  const snapshot = snapshotOf(stateWithThreeTabs(), {
    panelShown: true,
    browserPages: [{ pageId: 'page-1', title: 'Example Domain', url: 'https://example.com/' }],
  });
  assert.equal(snapshot.panel, 'shown');
  assert.equal(snapshot.visible, true);
  assert.deepEqual(snapshot.tabs[snapshot.active], { kind: 'file', path: 'N:/proj/docs/plan.md', root: 'N:/proj' });
  assert.deepEqual(snapshot.tabs.find((tab) => tab.kind === 'terminal'), { kind: 'terminal', pty_id: 'pty-7', title: 'pwsh' });
  assert.deepEqual(snapshot.tabs.find((tab) => tab.kind === 'browser'),
    { kind: 'browser', page_id: 'page-1', title: 'Example Domain', url: 'https://example.com/' });
});

// 场景:浏览器页签的网址带登录信息、路径、查询串,或是 data URL;未命名页面拿网址当标题。
// 期望:只留网站来源(协议、主机、端口),data URL 整个不带;像网址的标题不带,任何片段都不进快照。
run('收起面板时仍只保留网站来源，登录信息或 data URL 不进入消息', () => {
  const location = 'https://user:fixture-password@example.invalid:7443/private/fixture-link?code=fixture-code#fixture-fragment';
  for (const [url, title, expected] of [
    [location, 'Sign in', { title: 'Sign in', url: 'https://example.invalid:7443/' }],
    [location, location, { url: 'https://example.invalid:7443/' }],
    ['data:text/plain,fixture-content', 'fixture-content', {}],
    ['', location, {}],
  ]) {
    const snapshot = snapshotOf(stateWithThreeTabs(), {
      panelShown: false, browserPages: [{ pageId: 'page-1', url, title }],
    });
    assert.deepEqual(snapshot.tabs.find((tab) => tab.kind === 'browser'),
      { kind: 'browser', page_id: 'page-1', ...expected });
    assert.doesNotMatch(JSON.stringify(snapshot), /fixture-/);
  }
});

// 场景:编辑器里改了文件还没保存。期望:快照标 unsaved,AI 才能说「你有没保存的修改」。
run('文件有未保存的修改时快照标出来', () => {
  let state = stateWithThreeTabs();
  const key = activePreviewTab(state, view).key;
  state = updateFileTabDraft(state, { ...view, tabKey: key, patch: { baselineText: 'a', text: 'ab' } });
  const snapshot = snapshotOf(state, { panelShown: true });
  assert.equal(snapshot.tabs[snapshot.active].unsaved, true);
});

// 场景:面板被收起(页签都还在)。期望:panel=hidden、visible=false,页签列表照常带上,
// 服务端据此告诉模型「没有看得到的页签」,工具仍能列出页签。
run('面板收起时当前页签不算看得到', () => {
  const snapshot = snapshotOf(stateWithThreeTabs(), { panelShown: false });
  assert.equal(snapshot.panel, 'hidden');
  assert.equal(snapshot.visible, false);
  assert.equal(snapshot.tabs.length, 3);
});

// 场景:面板拉出成独立窗口(主窗口角色 host),主窗口里剩下的面板收着。期望:panel=window,
// 拉过去的文件页签标 window 且看得到;浏览器不跟去面板窗口时留在主窗口,不标 window。
run('面板拉出成独立窗口时标出哪些页签在那边', () => {
  const state = stateWithThreeTabs();
  const snapshot = snapshotOf(state, { panelShown: false, panelWindowRole: 'host', panelWindowBrowser: false });
  assert.equal(snapshot.panel, 'window');
  assert.equal(snapshot.visible, true);
  assert.equal(snapshot.tabs[snapshot.active].window, true);
  assert.equal(snapshot.tabs.find((tab) => tab.kind === 'browser').window, undefined);
});

// 场景:一个页签都没开。期望:active=-1、visible=false、tabs 为空,AI 能如实说「没有」。
run('没有页签时快照为空', () => {
  assert.deepEqual(detailPanelSnapshot({ tabs: [], activeKey: '', panelShown: true }),
    { panel: 'shown', active: -1, visible: false, tabs: [] });
});

// 场景:请求体已带快照(或不是对象)。期望:原样返回,不覆盖调用方给的值。
run('已经带了快照的请求体不再覆盖', () => {
  const snapshot = { panel: 'shown', active: -1, visible: false, tabs: [] };
  assert.deepEqual(withDetailPanelSnapshot({ text: 'hi' }, snapshot), { text: 'hi', detail_panel: snapshot });
  const own = { text: 'hi', detail_panel: null };
  assert.equal(withDetailPanelSnapshot(own, snapshot), own);
  assert.equal(withDetailPanelSnapshot('hi', snapshot), 'hi');
  assert.deepEqual(withDetailPanelSnapshot({ text: 'hi' }, null), { text: 'hi' });
});

// 架构:ChatView 里每个把用户输入发给 daemon 的调用都要经过 withDetailPanel,否则那条路径
// 发出的消息不带快照(插话、立即发送、提问期间的插话、下一步按钮、编辑重发都算)。快照也
// 不能放进 contexts:contexts 非空会关掉 /技能 展开。
run('ChatView 的发消息调用都带详情面板快照', () => {
  const root = fileURLToPath(new URL('../', import.meta.url));
  const chatView = fs.readFileSync(path.join(root, 'components/ChatView.jsx'), 'utf8');
  const calls = [...chatView.matchAll(/api\.(sendInput|steerTurn|interruptTurn|interjectQuestion)\(([^,]+),\s*([^\n]*)/g)];
  assert.ok(calls.length >= 6, `send calls: ${calls.length}`);
  for (const [line, , , rest] of calls) {
    assert.match(rest, /^withDetailPanel\(/, line);
  }
  // 编辑重发(useMessageEdit)也要带:ChatView 用到它时检查它把请求体交给 withDetailPanel。
  if (chatView.includes('useMessageEdit(')) {
    assert.match(chatView, /decoratePayload: withDetailPanel/);
    const editHook = fs.readFileSync(path.join(root, 'lib/useMessageEdit.js'), 'utf8');
    assert.match(editHook, /api\.editLastUserMessage\(request\.sessionId, decoratePayload\(/);
  }
  assert.doesNotMatch(chatView, /contexts:[^\n]*detailPanel/);
});
