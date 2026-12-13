import assert from 'node:assert/strict';
import {
  CLOSED_PREVIEW_TABS_PER_VIEW,
  CLOSED_PREVIEW_TABS_TOTAL,
  CLOSED_PREVIEW_TAB_MAX_CHARS,
  closedPreviewTabIsOpen,
  closedPreviewTabLabel,
  closedPreviewTabRecord,
  closedPreviewTabs,
  closedPreviewTabsOverflow,
  dropClosedPreviewTabs,
  forgetClosedPreviewTab,
  lastClosedPreviewTab,
  placePreviewTabAt,
  rememberClosedPreviewTabs,
} from './closedPreviewTabs.js';
import {
  PREVIEW_TAB_TYPES,
  closePreviewTab,
  closeVisiblePreviewTabs,
  openBrowserTab,
  openFileTab,
  openFilesTab,
  openGitChangesTab,
  openNewTab,
  openSideChatTab,
  openTerminalTab,
  previewBrowserTabKey,
  previewTerminalTabKey,
  transferPreviewTabs,
  updateFileTabDraft,
  visiblePreviewTabs,
} from './previewTabs.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const view = { scopeKey: 'ws', sessionId: 's1' };

// 关掉 keys 里的页签并记进队列(与 ChatView 的 performPreviewClose 同一顺序:先关、再记)。
function closeAndRemember(state, keys, { now = 1000, urls = {} } = {}) {
  let closed = state;
  for (const key of keys) closed = closePreviewTab(closed, { ...view, tabKey: key });
  return rememberClosedPreviewTabs(closed, {
    ...view,
    before: state,
    tabKeys: keys,
    now,
    browserUrl: (pageId) => urls[pageId] || '',
  });
}

// 触发场景:文件页签里改了一半没保存(用户在确认框选了不保存),浏览器页签的图标是一张大 data URL。
// 期望行为:记录按白名单新建,只留重新打开要用的字段,不带文件文本和图标(它们会把会话工作台
// 撑爆 sessionStorage,之后所有状态都不再落盘)。
run('records keep only the fields needed to reopen the tab', () => {
  let state = openFileTab({}, { ...view, cwd: '/repo', path: 'src/a.js', line: 12 });
  const fileKey = visiblePreviewTabs(state, view)[0].key;
  state = updateFileTabDraft(state, { ...view, tabKey: fileKey, patch: { baselineText: 'x'.repeat(5000), text: 'y' } });
  state = openBrowserTab(state, { ...view, pageId: 'p1', title: '文档', favicon: `data:image/png;base64,${'A'.repeat(100000)}` });
  const next = closeAndRemember(state, [fileKey, previewBrowserTabKey('p1')], { urls: { p1: 'https://example.com/docs' } });
  const records = closedPreviewTabs(next, view);
  assert.equal(records.length, 2);
  const file = records.find((record) => record.type === PREVIEW_TAB_TYPES.FILE);
  assert.deepEqual(Object.keys(file).sort(), ['closedAt', 'cwd', 'id', 'index', 'line', 'path', 'type']);
  assert.equal(file.path, 'src/a.js');
  assert.equal(file.line, 12);
  const browser = records.find((record) => record.type === PREVIEW_TAB_TYPES.BROWSER);
  assert.equal(browser.url, 'https://example.com/docs');
  assert.equal(browser.favicon, undefined);
  assert.ok(JSON.stringify(next.closedTabsByView).length < 1000);
});

// 触发场景:关掉空白页签、还停在空白页的浏览器页签(新标签页「最近」里点文件接替它时也会走关闭),
// 以及路径长得离谱的文件页签。
// 期望行为:都不进队列 —— 前两个重新打开也是空白,最后一个截断后打不开。
run('blank tabs and over-long paths are not recorded', () => {
  let state = openNewTab({}, view);
  state = openBrowserTab(state, { ...view, pageId: 'blank', title: '新标签页' });
  const newTabKey = visiblePreviewTabs(state, view)[0].key;
  let next = closeAndRemember(state, [newTabKey, previewBrowserTabKey('blank')], { urls: { blank: 'about:blank' } });
  assert.equal(closedPreviewTabs(next, view).length, 0);
  assert.equal(next.closedTabsByView, undefined, 'nothing recorded leaves the state shape untouched');

  const long = openFileTab({}, { ...view, cwd: '/repo', path: `${'d/'.repeat(600)}a.js` });
  next = closeAndRemember(long, [visiblePreviewTabs(long, view)[0].key]);
  assert.equal(closedPreviewTabs(next, view).length, 0);
  assert.equal(closedPreviewTabRecord({ type: PREVIEW_TAB_TYPES.BROWSER, title: 'x' }, { url: 'data:text/html,hi' }), null);
});

// 触发场景:点「全部关闭」一次关掉三个页签,当时正在看排在最前面的文件页签。
// 期望行为:三个各记一条;正在看的那个最后压进去,第一次重新打开就是它;记录带着原来的位置。
run('closing several tabs records each one and the active one comes back first', () => {
  let state = openFileTab({}, { ...view, cwd: '/repo', path: 'a.js' });
  state = openTerminalTab(state, { ...view, ptyId: 't1', title: 'pwsh', shellId: 'pwsh' });
  state = openGitChangesTab(state, { ...view, cwd: '/repo', base: 'HEAD', expandedFile: 'a.js', fileCount: 3 });
  state = openFileTab(state, { ...view, cwd: '/repo', path: 'a.js' }); // 激活排在最前面的文件页签
  const keys = visiblePreviewTabs(state, view).map((tab) => tab.key);
  let closed = closeVisiblePreviewTabs(state, view);
  closed = rememberClosedPreviewTabs(closed, { ...view, before: state, tabKeys: keys, now: 5 });
  const records = closedPreviewTabs(closed, view);
  assert.deepEqual(records.map((record) => record.type), [
    PREVIEW_TAB_TYPES.GIT_CHANGES, PREVIEW_TAB_TYPES.TERMINAL, PREVIEW_TAB_TYPES.FILE,
  ]);
  assert.equal(lastClosedPreviewTab(closed, view).path, 'a.js');
  assert.equal(lastClosedPreviewTab(closed, view).index, 0);
  assert.deepEqual(records.map((record) => record.index), [1, 2, 0]);
  assert.equal(records[0].base, 'HEAD');
  assert.equal(records[1].shellId, 'pwsh');
  assert.equal(new Set(records.map((record) => record.id)).size, 3, 'ids are unique');
});

// 触发场景:「变更」「侧边聊天」这种每个视图只有一个的页签反复开、关。
// 期望行为:队列里只留最新的一条,不会被同一个页签塞满。
run('single-instance tabs keep only their newest record', () => {
  let state = {};
  for (let round = 0; round < 5; round += 1) {
    state = openSideChatTab(state, view);
    state = closeAndRemember(state, [visiblePreviewTabs(state, view)[0].key], { now: round + 1 });
  }
  assert.equal(closedPreviewTabs(state, view).length, 1);
  assert.equal(lastClosedPreviewTab(state, view).closedAt, 5);
});

// 触发场景:一个视图里先后关掉很多个页签。
// 期望行为:最多留 CLOSED_PREVIEW_TABS_PER_VIEW 条,丢最旧的。
run('each view keeps a bounded number of records', () => {
  let state = {};
  for (let index = 0; index < CLOSED_PREVIEW_TABS_PER_VIEW + 7; index += 1) {
    state = openFileTab(state, { ...view, cwd: '/repo', path: `f${index}.js` });
    state = closeAndRemember(state, [visiblePreviewTabs(state, view)[0].key], { now: index + 1 });
  }
  const records = closedPreviewTabs(state, view);
  assert.equal(records.length, CLOSED_PREVIEW_TABS_PER_VIEW);
  assert.equal(records[0].path, 'f7.js');
  assert.equal(lastClosedPreviewTab(state, view).path, `f${CLOSED_PREVIEW_TABS_PER_VIEW + 6}.js`);
});

// 触发场景:路径、标题都顶到上限的记录填满一个视图。
// 期望行为:单条序列化后不超过 CLOSED_PREVIEW_TAB_MAX_CHARS,整个窗口的队列(总条数上限)因此有确定的
// 体积上限;用转义把单条撑过上限的直接不记。
run('serialized history stays under the documented budget', () => {
  let state = {};
  for (let index = 0; index < CLOSED_PREVIEW_TABS_PER_VIEW; index += 1) {
    state = openFileTab(state, { ...view, cwd: `/${'c'.repeat(1020)}`, path: `${'p'.repeat(1000)}${index}.js` });
    state = closeAndRemember(state, [visiblePreviewTabs(state, view)[0].key], { now: index + 1 });
  }
  const records = closedPreviewTabs(state, view);
  assert.equal(records.length, CLOSED_PREVIEW_TABS_PER_VIEW);
  for (const record of records) assert.ok(JSON.stringify(record).length <= CLOSED_PREVIEW_TAB_MAX_CHARS);
  assert.ok(CLOSED_PREVIEW_TABS_TOTAL * CLOSED_PREVIEW_TAB_MAX_CHARS <= 512 * 1024, 'whole-window budget stays small');

  const quoted = openFileTab({}, { ...view, cwd: '/r', path: `${'"'.repeat(1020)}.js` });
  const next = closeAndRemember(quoted, [visiblePreviewTabs(quoted, view)[0].key]);
  assert.equal(closedPreviewTabs(next, view).length, 1, 'escaping that still fits is kept');
  const bothLong = openFileTab({}, { ...view, cwd: `/${'"'.repeat(1020)}`, path: `${'"'.repeat(1020)}.js` });
  assert.equal(closedPreviewTabs(closeAndRemember(bothLong, [visiblePreviewTabs(bothLong, view)[0].key]), view).length, 0);
});

// 触发场景:窗口开了很久,逛过很多会话,每个会话都关过页签。
// 期望行为:整个窗口超过 CLOSED_PREVIEW_TABS_TOTAL 条时,按关闭时间丢掉最旧的,不管它在哪个会话。
run('the whole window keeps a bounded number of records, oldest first', () => {
  const entries = [];
  for (let owner = 0; owner < 12; owner += 1) {
    const records = [];
    for (let index = 0; index < 10; index += 1) {
      records.push({ id: `${owner}-${index}`, type: 'file', closedAt: owner * 100 + index });
    }
    entries.push([`session:${owner}`, { closedTabsByView: { view: records } }]);
  }
  const drop = closedPreviewTabsOverflow(entries, CLOSED_PREVIEW_TABS_TOTAL);
  const dropped = [...drop.values()].reduce((sum, ids) => sum + ids.size, 0);
  assert.equal(dropped, 120 - CLOSED_PREVIEW_TABS_TOTAL);
  assert.deepEqual([...drop.keys()], ['session:0', 'session:1']);
  const trimmed = dropClosedPreviewTabs(entries[0][1], drop.get('session:0'));
  assert.equal(trimmed.closedTabsByView.view, undefined, 'an emptied view is removed');
  assert.equal(closedPreviewTabsOverflow(entries.slice(0, 2)).size, 0, 'under the cap nothing is dropped');
  assert.equal(dropClosedPreviewTabs(entries[5][1], new Set(['nope'])), entries[5][1]);
});

// 触发场景:重新打开时,队尾那条对应的页签其实已经开着(比如又手动开了「变更」)。
// 期望行为:判定为已打开,调用方跳过它、去掉它,接着恢复下一条;「文件」页签开着别的文件时不算。
run('reopen skips records whose tab is already open', () => {
  let state = openFileTab({}, { ...view, cwd: '/repo', path: 'a.js' });
  const fileRecord = { type: PREVIEW_TAB_TYPES.FILE, cwd: '/repo', path: 'a.js' };
  assert.equal(closedPreviewTabIsOpen(state, view, fileRecord), true);
  assert.equal(closedPreviewTabIsOpen(state, view, { ...fileRecord, path: 'b.js' }), false);
  state = openFileTab(openFilesTab(state, view), { ...view, cwd: '/elsewhere', path: 'a.js' });
  assert.equal(closedPreviewTabIsOpen(state, view, fileRecord), true);
  assert.equal(closedPreviewTabIsOpen(state, view, { ...fileRecord, cwd: '/third' }), false);
  assert.equal(closedPreviewTabIsOpen(state, view, { ...fileRecord, cwd: '/', path: 'repo/a.js' }), true);
  state = openGitChangesTab(state, { ...view, cwd: '/repo' });
  assert.equal(closedPreviewTabIsOpen(state, view, { type: PREVIEW_TAB_TYPES.GIT_CHANGES }), true);
  assert.equal(closedPreviewTabIsOpen(state, view, { type: PREVIEW_TAB_TYPES.TERMINAL, shellId: '' }), false);
  const withRecord = { ...state, closedTabsByView: { [JSON.stringify(['ws', 's1'])]: [{ id: 'a' }, { id: 'b' }] } };
  assert.equal(lastClosedPreviewTab(withRecord, view).id, 'b');
  assert.deepEqual(closedPreviewTabs(forgetClosedPreviewTab(withRecord, view, 'b'), view).map((r) => r.id), ['a']);
  assert.equal(forgetClosedPreviewTab(withRecord, view, 'zzz'), withRecord);
});

// 触发场景:关掉排在第 1 位的终端后又开了别的页签,再按 Ctrl+Shift+T。
// 期望行为:新建出来的终端页签放回第 1 位;原来的位置超出现有页签数时放最后。
run('reopened tabs go back to their original position', () => {
  let state = openFileTab({}, { ...view, cwd: '/repo', path: 'a.js' });
  state = openNewTab(state, view);
  state = openTerminalTab(state, { ...view, ptyId: 't2' });
  const key = previewTerminalTabKey('t2');
  const placed = placePreviewTabAt(state, view, key, 1);
  assert.equal(visiblePreviewTabs(placed, view)[1].key, key);
  const last = placePreviewTabAt(state, view, key, 99);
  assert.equal(visiblePreviewTabs(last, view).at(-1).key, key);
  assert.equal(placePreviewTabAt(state, view, 'missing', 0), state);
});

// 触发场景:在新建任务页关了几个页签,随后发出首条消息,页签移交给新会话。
// 期望行为:最近关闭的队列也搬到新会话的视图下,在新会话里仍能重新打开。
run('history follows the draft view to the new session', () => {
  const home = { scopeKey: 'ws', sessionId: 'draft:1' };
  let state = openFileTab({}, { ...home, cwd: '/repo', path: 'a.js' });
  const key = visiblePreviewTabs(state, home)[0].key;
  state = rememberClosedPreviewTabs(closePreviewTab(state, { ...home, tabKey: key }), { ...home, before: state, tabKeys: [key] });
  const moved = transferPreviewTabs(state, home, view);
  assert.equal(closedPreviewTabs(moved, home).length, 0);
  assert.equal(lastClosedPreviewTab(moved, view).path, 'a.js');
});

run('labels name what will come back', () => {
  assert.equal(closedPreviewTabLabel({ type: PREVIEW_TAB_TYPES.FILE, path: 'src/a.js' }), 'a.js');
  assert.equal(closedPreviewTabLabel({ type: PREVIEW_TAB_TYPES.FILE, path: '' }), '文件');
  assert.equal(closedPreviewTabLabel({ type: PREVIEW_TAB_TYPES.TERMINAL, title: 'C:\\Program Files\\PowerShell\\7\\pwsh.exe' }), 'pwsh');
  assert.equal(closedPreviewTabLabel({ type: PREVIEW_TAB_TYPES.BROWSER, title: '', url: 'https://a.b/' }), 'https://a.b/');
});
