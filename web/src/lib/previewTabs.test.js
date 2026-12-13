import assert from 'node:assert/strict';
import {
  PREVIEW_TAB_TYPES,
  activePreviewTab,
  activatePreviewTab,
  closePreviewTab,
  closeOtherPreviewTabs,
  closePreviewTabsToRight,
  closeVisiblePreviewTabs,
  closeVisiblePreviewTabsConfirmationMessage,
  closeSimulatorTab,
  defaultBrowserTabTitle,
  defaultSimulatorTabTitle,
  discardFileTabDraft,
  normalizeBrowserTabFavicon,
  openFileTab,
  openFilesTab,
  openBackgroundTasksTab,
  openBrowserTab,
  openGitChangesTab,
  openNewTab,
  openNewTabWhenEmpty,
  openSessionChangesTab,
  openSideChatTab,
  openSimulatorTab,
  openTerminalTab,
  previewAbsolutePath,
  previewBrowserTabKey,
  previewSideChatTabKey,
  previewTerminalPtyIds,
  previewTerminalTabKey,
  replacePreviewTab,
  sideChatPreviewTab,
  terminalTabLabel,
  updateTerminalTab,
  previewFileLocation,
  previewScopeKey,
  previewTabContext,
  previewTabHasUnsavedDraft,
  previewTabsWithUnsavedDrafts,
  refreshPreviewTab,
  reorderPreviewTab,
  resolveSessionChangesTabContent,
  retargetSimulatorTab,
  sessionWorkingCwd,
  simulatorTabsForSession,
  syncBrowserTabsForSession,
  transferPreviewTabs,
  updateBrowserTabFavicon,
  updateBrowserTabMetadata,
  updateBackgroundTasksTab,
  updateBrowserTabTitle,
  updateGitChangesTab,
  updateFileTabDraft,
  updateSessionChangesTab,
  visibleUnsavedPreviewTabs,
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

// 同一工作区的两个会话各自打开多个文件,A 的第一个文件有未保存的修改。
// 期望行为:B 这边排序、激活、关闭都不影响 A 的页签、当前页签和草稿;拿 A 的页签键在 B 里操作无效。
run('same workspace sessions keep independent order, active item and drafts', () => {
  const a = { scopeKey: 'shared', sessionId: 'a', cwd: '/same' };
  const b = { ...a, sessionId: 'b' };
  let state = openFileTab({}, { ...a, path: '1.txt' });
  for (let index = 2; index <= 5; index += 1) {
    state = openFileTab(openFilesTab(state, a), { ...a, path: `${index}.txt` });
  }
  assert.equal(visiblePreviewTabs(state, b).length, 0);
  state = openFileTab(state, { ...b, path: '1.txt' });
  state = openNewTab(state, b);
  state = updateFileTabDraft(state, { ...a, tabKey: visiblePreviewTabs(state, a)[0].key, patch: { text: 'A edit', baselineText: '' } });
  const originalA = visiblePreviewTabs(state, a);
  assert.equal(originalA.length, 5);
  const originalActiveA = activePreviewTab(state, a);
  const bTabs = visiblePreviewTabs(state, b);
  for (const operation of [closePreviewTab, closeOtherPreviewTabs, closePreviewTabsToRight, activatePreviewTab]) {
    assert.equal(operation(state, { ...b, tabKey: originalA[0].key }), state, 'foreign tab actions cannot change this session');
  }
  assert.equal(bTabs[0].edit, undefined);
  state = reorderPreviewTab(state, { ...b, sourceKey: bTabs[1].key, targetKey: bTabs[0].key, placement: 'before' });
  state = activatePreviewTab(state, { ...b, tabKey: bTabs[0].key });
  assert.deepEqual(visiblePreviewTabs(state, b).map((tab) => tab.type), ['new-tab', 'file']);
  assert.deepEqual(visiblePreviewTabs(state, a), originalA);
  assert.deepEqual(activePreviewTab(state, a), originalActiveA);
  const rightClosed = closePreviewTabsToRight(state, { ...b, tabKey: bTabs[1].key });
  assert.equal(visiblePreviewTabs(rightClosed, b).length, 1);
  assert.deepEqual(visiblePreviewTabs(rightClosed, a), originalA);
  const othersClosed = closeOtherPreviewTabs(state, { ...b, tabKey: bTabs[0].key });
  assert.equal(visiblePreviewTabs(othersClosed, b).length, 1);
  assert.deepEqual(visiblePreviewTabs(othersClosed, a), originalA);
  state = closePreviewTab(state, { ...b, tabKey: bTabs[1].key });
  assert.equal(visiblePreviewTabs(state, b).length, 1);
  state = closeVisiblePreviewTabs(state, b);
  assert.equal(visiblePreviewTabs(state, b).length, 0);
  assert.deepEqual(visiblePreviewTabs(state, a), originalA);
  assert.equal(visibleUnsavedPreviewTabs(state, a).length, 1);
});

run('workspace previews open and close without a real session', () => {
  const context = previewTabContext({ scopeKey: 'workspace-a' });
  let state = openFileTab({}, { ...context, cwd: '/project', path: 'README.md' });
  state = openGitChangesTab(state, { ...context, cwd: '/project', expandedFile: 'README.md' });
  assert.equal(visiblePreviewTabs(state, context).length, 2);
  assert.equal(activePreviewTab(state, context).type, 'git-changes');
  const changed = updateGitChangesTab(state, { ...context, base: 'HEAD~1' });
  assert.equal(activePreviewTab(changed, context).base, 'HEAD~1');
  assert.equal(visiblePreviewTabs(state, previewTabContext({ scopeKey: 'workspace-b' })).length, 0);
  assert.equal(visiblePreviewTabs(closeVisiblePreviewTabs(changed, context), context).length, 0);
});

run('new sessions only receive home previews through explicit transfer', () => {
  const home = previewTabContext({ scopeKey: 'workspace-a' });
  const session = previewTabContext({ scopeKey: 'workspace-a', sessionId: 'real-session' });
  assert.deepEqual(session, { scopeKey: 'workspace-a', sessionId: 'real-session' });
  const state = openFileTab({}, { ...home, cwd: '/project', path: 'README.md' });
  assert.equal(visiblePreviewTabs(state, session).length, 0);
  const transferred = transferPreviewTabs(state, home, session);
  assert.equal(visiblePreviewTabs(transferred, session)[0].path, 'README.md');
  assert.equal(visiblePreviewTabs(transferred, home).length, 0);
  assert.deepEqual(previewTabContext(), { scopeKey: '', sessionId: '' });
});

// 场景:新建任务页(草稿身份 draft:x)开了文件页签和浏览器页签,随后发送首条消息建会话。
// 期望:daemon 采用了预留 id(页面已归属新会话)时,浏览器页签随文件页签一起迁到新会话,
// 顺序与激活页签保持不变,草稿视图清空;没采用时浏览器页签随草稿关掉,不挂到新会话上。
run('new sessions take draft browser tabs only when the native page already belongs to them', () => {
  const home = previewTabContext({ scopeKey: 'workspace-a', sessionId: 'draft:x' });
  const session = previewTabContext({ scopeKey: 'workspace-a', sessionId: 'real-session' });
  let state = openFileTab({}, { ...home, cwd: '/project', path: 'README.md' });
  state = openBrowserTab(state, { ...home, pageId: 'page-1', title: 'Docs', favicon: 'https://x.test/icon.png' });
  state = activatePreviewTab(state, { ...home, tabKey: 'browser:page-1' });

  const moved = transferPreviewTabs(state, home, session, { browserPages: true });
  assert.deepEqual(visiblePreviewTabs(moved, session).map((tab) => [tab.type, tab.title]), [
    ['file', 'README.md'],
    ['browser', 'Docs'],
  ]);
  const browserTab = visiblePreviewTabs(moved, session)[1];
  assert.equal(browserTab.sessionId, 'real-session');
  assert.equal(browserTab.favicon, 'https://x.test/icon.png');
  assert.equal(activePreviewTab(moved, session).key, 'browser:page-1');
  assert.equal(visiblePreviewTabs(moved, home).length, 0);

  const dropped = transferPreviewTabs(state, home, session);
  assert.deepEqual(visiblePreviewTabs(dropped, session).map((tab) => tab.type), ['file']);
  assert.equal(visiblePreviewTabs(dropped, home).length, 0);
});

run('openFileTab scopes files by workspace and reuses duplicate paths', () => {
  let state = {};
  state = openFileTab(state, { scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/a', path: 'src\\main.cpp' });
  state = openFileTab(state, { scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/a', path: 'src/main.cpp' });
  state = openFileTab(state, { scopeKey: 'workspace-b', sessionId: 's2', cwd: 'C:/b', path: 'src/main.cpp' });

  assert.equal(visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' }).length, 1);
  assert.equal(visiblePreviewTabs(state, { scopeKey: 'workspace-b', sessionId: 's2' }).length, 1);
  assert.equal(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).path, 'src/main.cpp');
});

run('file preview drafts remain tab-scoped and derive the unsaved state from text', () => {
  let state = openFileTab({}, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/a', path: 'notes.md',
  });
  const tabKey = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).key;
  state = updateFileTabDraft(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    tabKey,
    patch: {
      editing: true,
      baselineText: '# 原文\n',
      text: '# 草稿\n',
      readId: 'read-1',
    },
  });

  const active = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(active.edit.text, '# 草稿\n');
  assert.equal(active.edit.dirty, true);
  assert.equal(previewTabHasUnsavedDraft(active), true);
  assert.deepEqual(previewTabsWithUnsavedDrafts([active]), [active]);
  assert.deepEqual(
    visibleUnsavedPreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' }),
    [active],
  );

  state = updateFileTabDraft(state, {
    scopeKey: 'workspace-a', sessionId: 's1', tabKey, patch: { baselineText: '# 草稿\n' },
  });
  assert.equal(
    previewTabHasUnsavedDraft(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' })),
    false,
  );
});

run('discarding a file draft restores the latest baseline and keeps direct editing open', () => {
  let state = openFileTab({}, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/a', path: 'a.txt',
  });
  const tabKey = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).key;
  state = updateFileTabDraft(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    tabKey,
    patch: { editing: true, baselineText: 'saved', text: 'draft', error: 'conflict' },
  });
  state = discardFileTabDraft(state, { scopeKey: 'workspace-a', sessionId: 's1', tabKey });
  const tab = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tab.edit.text, 'saved');
  assert.equal(tab.edit.editing, true);
  assert.equal(tab.edit.dirty, false);
  assert.equal(tab.edit.error, '');
});

run('automatic file refresh preserves dirty drafts and marks possible disk changes', () => {
  let state = openFileTab({}, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/a', path: 'a.txt',
  });
  const tabKey = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).key;
  state = updateFileTabDraft(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    tabKey,
    patch: { editing: true, baselineText: 'saved', text: 'draft' },
  });
  state = refreshPreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1', tabKey });
  const tab = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tab.edit.text, 'draft');
  assert.equal(tab.edit.externalChanged, true);
  assert.equal(tab.reloadRevision || 0, 0);
});

run('openBrowserTab keeps distinct page-backed Browser tabs and deduplicates state events', () => {
  let state = openFileTab({}, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/a', path: 'a.txt',
  });
  state = openBrowserTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', pageId: 'page-1',
  });
  state = openBrowserTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', pageId: 'page-2',
  });
  state = openBrowserTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', pageId: 'page-2',
  });

  const tabs = visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.deepEqual(tabs.map((tab) => tab.type), ['file', 'browser', 'browser']);
  assert.deepEqual(tabs.filter((tab) => tab.type === 'browser').map((tab) => tab.pageId), [
    'page-1', 'page-2',
  ]);
  assert.equal(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).pageId, 'page-2');
  assert.deepEqual(
    tabs.filter((tab) => tab.type === 'browser').map((tab) => tab.title),
    [defaultBrowserTabTitle(), defaultBrowserTabTitle()],
  );
  assert.equal(state.browserTabsBySession.s1.length, 2);
});

run('Browser tab titles sync by page id without activating or reordering background tabs', () => {
  let state = openBrowserTab({}, {
    scopeKey: 'workspace-a', sessionId: 's1', pageId: 'page-1', title: 'First page',
  });
  state = openBrowserTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', pageId: 'page-2', title: 'Second page',
  });
  const activeBefore = activePreviewTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1',
  }).key;
  const orderBefore = visiblePreviewTabs(state, {
    scopeKey: 'workspace-a', sessionId: 's1',
  }).map((tab) => tab.key);

  state = updateBrowserTabTitle(state, {
    sessionId: 's1', pageId: 'page-1', title: 'Updated first page',
  });

  const tabs = visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tabs.find((tab) => tab.pageId === 'page-1').title, 'Updated first page');
  assert.equal(tabs.find((tab) => tab.pageId === 'page-2').title, 'Second page');
  assert.equal(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).key, activeBefore);
  assert.deepEqual(tabs.map((tab) => tab.key), orderBefore);
});

run('Browser tab title fallback is 新标签页 and activation without a title preserves the current title', () => {
  let state = openBrowserTab({}, {
    scopeKey: 'workspace-a', sessionId: 's1', pageId: 'page-1', title: 'Example Domain',
  });
  state = openBrowserTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', pageId: 'page-1',
  });
  assert.equal(
    activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).title,
    'Example Domain',
  );

  state = updateBrowserTabTitle(state, {
    sessionId: 's1', pageId: 'page-1', title: '  ',
  });
  assert.equal(
    activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).title,
    defaultBrowserTabTitle(),
  );
});

run('Browser favicons sync by page id, reject unsafe schemes, and preserve tab order', () => {
  const firstIcon = 'data:image/svg+xml;base64,PHN2Zy8+';
  const secondIcon = 'https://example.org/favicon.ico';
  let state = openBrowserTab({}, {
    scopeKey: 'workspace-a', sessionId: 's1', pageId: 'page-1', favicon: firstIcon,
  });
  state = openBrowserTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', pageId: 'page-2', favicon: secondIcon,
  });
  const activeBefore = activePreviewTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1',
  }).key;
  const orderBefore = visiblePreviewTabs(state, {
    scopeKey: 'workspace-a', sessionId: 's1',
  }).map((tab) => tab.key);

  state = updateBrowserTabMetadata(state, {
    sessionId: 's1', pageId: 'page-1', title: 'Icon page', favicon: 'https://example.com/icon.png',
  });
  let tabs = visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tabs.find((tab) => tab.pageId === 'page-1').favicon, 'https://example.com/icon.png');
  assert.equal(tabs.find((tab) => tab.pageId === 'page-1').title, 'Icon page');
  assert.equal(tabs.find((tab) => tab.pageId === 'page-2').favicon, secondIcon);
  assert.equal(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).key, activeBefore);
  assert.deepEqual(tabs.map((tab) => tab.key), orderBefore);

  state = updateBrowserTabFavicon(state, {
    sessionId: 's1', pageId: 'page-1', favicon: 'javascript:alert(1)',
  });
  tabs = visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tabs.find((tab) => tab.pageId === 'page-1').favicon, '');
  assert.equal(normalizeBrowserTabFavicon('file:///favicon.ico'), '');
});

run('closing one Browser tab preserves sibling Browser and file tabs', () => {
  let state = openFileTab({}, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/a', path: 'a.txt',
  });
  state = openBrowserTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', pageId: 'page-1',
  });
  state = openBrowserTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', pageId: 'page-2',
  });
  const browser = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  state = closePreviewTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', tabKey: browser.key,
  });

  assert.deepEqual(state.browserTabsBySession.s1.map((tab) => tab.pageId), ['page-1']);
  assert.deepEqual(
    visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' }).map((tab) => tab.type),
    ['file', 'browser'],
  );
});

// 触发场景:视图里有「文件」页签和一个会话变更页签,只刷新文件页签。
// 期望行为:只有文件页签的 reloadRevision 加一,变更页签的不动。
run('refreshPreviewTab increments only the requested file tab reload revision', () => {
  const context = { scopeKey: 'w', sessionId: 's1' };
  let state = openFileTab({}, { ...context, cwd: 'C:/repo', path: 'a.js' });
  state = openSessionChangesTab(state, { ...context, expandedFile: 'a.js', fileCount: 1 });
  const aKey = visiblePreviewTabs(state, context).find((tab) => tab.path === 'a.js').key;

  state = refreshPreviewTab(state, { ...context, tabKey: aKey });
  const after = visiblePreviewTabs(state, context);
  assert.equal(after.find((tab) => tab.path === 'a.js').reloadRevision, 1);
  assert.equal(after.find((tab) => tab.type === 'session-changes').reloadRevision, 0);
});

run('refreshPreviewTab increments change-tab revision and preserves it when selecting a file', () => {
  let state = openSessionChangesTab({}, {
    scopeKey: 'w', sessionId: 's1', expandedFile: 'a.js', fileCount: 1,
  });
  let tab = activePreviewTab(state, { scopeKey: 'w', sessionId: 's1' });
  state = refreshPreviewTab(state, { scopeKey: 'w', sessionId: 's1', tabKey: tab.key });
  state = openSessionChangesTab(state, {
    scopeKey: 'w', sessionId: 's1', expandedFile: 'b.js', fileCount: 2,
  });
  tab = activePreviewTab(state, { scopeKey: 'w', sessionId: 's1' });
  assert.equal(tab.reloadRevision, 1);
  assert.equal(tab.expandedFile, 'b.js');
});

run('refreshPreviewTab leaves state identity unchanged for unknown tabs', () => {
  const state = { fileTabsByScope: {} };
  assert.equal(refreshPreviewTab(state, { scopeKey: 'w', sessionId: 's1', tabKey: 'file:w:missing' }), state);
  assert.equal(refreshPreviewTab(state, { scopeKey: 'w', sessionId: 's1', tabKey: 'unknown' }), state);
});

// 场景:聊天正文 foo.cpp:42 链接带行号打开文件预览。
// 期望:新 tab 记录 line + lineRevision=1;同 tab 再次带行号打开时 line 更新且
// revision 递增(重复点击同一链接也要重新触发滚动);不带行号的打开(文件树
// 点击)不清已有定位、revision 不动。
run('openFileTab records focus line and bumps revision on repeat', () => {
  let state = {};
  state = openFileTab(state, { scopeKey: 'w', sessionId: 's1', cwd: 'C:/a', path: 'src/a.cpp', line: 42 });
  let tab = activePreviewTab(state, { scopeKey: 'w', sessionId: 's1' });
  assert.equal(tab.line, 42);
  assert.equal(tab.lineRevision, 1);

  // 同一链接再点一次:line 相同,revision 必须递增才能重新滚动
  state = openFileTab(state, { scopeKey: 'w', sessionId: 's1', cwd: 'C:/a', path: 'src/a.cpp', line: 42 });
  tab = activePreviewTab(state, { scopeKey: 'w', sessionId: 's1' });
  assert.equal(tab.lineRevision, 2);

  // 换行号:line 更新
  state = openFileTab(state, { scopeKey: 'w', sessionId: 's1', cwd: 'C:/a', path: 'src/a.cpp', line: 7 });
  tab = activePreviewTab(state, { scopeKey: 'w', sessionId: 's1' });
  assert.equal(tab.line, 7);
  assert.equal(tab.lineRevision, 3);

  // 不带行号重开(文件树点击):保留定位,revision 不动
  state = openFileTab(state, { scopeKey: 'w', sessionId: 's1', cwd: 'C:/a', path: 'src/a.cpp' });
  tab = activePreviewTab(state, { scopeKey: 'w', sessionId: 's1' });
  assert.equal(tab.line, 7);
  assert.equal(tab.lineRevision, 3);
});

// 边界:非法行号(0/负数/NaN/非数字)一律当作未带行号,tab 不携带 line 字段。
run('openFileTab ignores invalid line values', () => {
  for (const bad of [0, -3, NaN, 'x']) {
    const state = openFileTab({}, { scopeKey: 'w', sessionId: 's1', cwd: 'C:/a', path: 'src/a.cpp', line: bad });
    const tab = activePreviewTab(state, { scopeKey: 'w', sessionId: 's1' });
    assert.equal(tab.line, undefined, `line=${bad} 应被忽略`);
    assert.equal(tab.lineRevision, undefined, `lineRevision(line=${bad}) 应被忽略`);
  }
});

run('previewFileLocation splits absolute Windows paths when cwd is unavailable', () => {
  assert.deepEqual(
    previewFileLocation({ cwd: '', path: 'C:\\Users\\shao\\ttt\\hello.txt' }),
    { cwd: 'C:/Users/shao/ttt', path: 'hello.txt' },
  );
  assert.deepEqual(
    previewFileLocation({ cwd: 'C:/repo', path: 'src/main.cpp' }),
    { cwd: 'C:/repo', path: 'src/main.cpp' },
  );
  assert.deepEqual(
    previewFileLocation({ cwd: '/home/shao/repo/', path: 'src/main.cpp' }),
    { cwd: '/home/shao/repo', path: 'src/main.cpp' },
  );
});

run('sessionWorkingCwd prefers an active worktree and keeps workspace fallback behavior', () => {
  assert.equal(
    sessionWorkingCwd({
      worktree: { path: 'N:\\repo\\.acecode\\worktrees\\ses-123\\' },
      cwd: 'N:/repo',
      fallbackCwd: 'N:/daemon',
    }),
    'N:/repo/.acecode/worktrees/ses-123',
  );
  assert.equal(
    sessionWorkingCwd({ worktree: { name: 'ses-legacy' }, cwd: 'N:/repo/' }),
    'N:/repo',
  );
  assert.equal(
    sessionWorkingCwd({ worktree: { path: '\\\\?\\N:\\repo\\worktree\\' } }),
    'N:/repo/worktree',
  );
  assert.equal(
    sessionWorkingCwd({ worktree: { path: '\\\\server\\share\\repo\\worktree\\' } }),
    '//server/share/repo/worktree',
  );
  assert.equal(sessionWorkingCwd({ fallbackCwd: '/srv/repo/' }), '/srv/repo');
});

run('previewFileLocation resolves absolute links under the worktree without duplicating the root', () => {
  const worktree = 'N:/repo/.acecode/worktrees/ses-123';
  assert.deepEqual(
    previewFileLocation({
      cwd: worktree,
      path: 'n:\\repo\\.acecode\\worktrees\\ses-123\\docs\\design.md',
    }),
    { cwd: worktree, path: 'docs/design.md' },
  );
  assert.deepEqual(
    previewFileLocation({ cwd: '/srv/repo/wt', path: '/srv/repo/wt/docs/design.md' }),
    { cwd: '/srv/repo/wt', path: 'docs/design.md' },
  );
  assert.deepEqual(
    previewFileLocation({
      cwd: '//SERVER/share/repo/wt',
      path: '\\\\server\\share\\repo\\wt\\docs\\design.md',
    }),
    { cwd: '//SERVER/share/repo/wt', path: 'docs/design.md' },
  );
});

run('previewAbsolutePath produces the same canonical target for relative and absolute links', () => {
  const worktree = 'N:/repo/.acecode/worktrees/ses-123';
  const absolute = `${worktree}/docs/design.md`;
  assert.equal(previewAbsolutePath({ cwd: worktree, path: 'docs/design.md' }), absolute);
  assert.equal(previewAbsolutePath({ cwd: worktree, path: absolute }), absolute);
  assert.equal(
    previewAbsolutePath({ cwd: worktree, path: 'N:\\repo\\.acecode\\worktrees\\ses-123\\docs\\design.md' }),
    absolute,
  );
});

run('previewScopeKey isolates worktree file tabs from the shared workspace scope', () => {
  const workspaceScope = previewScopeKey({ cwd: 'N:/repo', workspaceHash: 'workspace-1' });
  const worktreeScope = previewScopeKey({
    cwd: 'N:/repo/.acecode/worktrees/ses-123',
    workspaceHash: 'workspace-1',
    worktreePath: 'N:\\repo\\.acecode\\worktrees\\ses-123',
  });
  assert.equal(workspaceScope, 'workspace-1');
  assert.equal(worktreeScope, 'worktree:N:/repo/.acecode/worktrees/ses-123');

  let state = openFileTab({}, {
    scopeKey: workspaceScope,
    sessionId: 'main-session',
    cwd: 'N:/repo',
    path: 'docs/design.md',
  });
  state = openFileTab(state, {
    scopeKey: worktreeScope,
    sessionId: 'worktree-session',
    cwd: 'N:/repo/.acecode/worktrees/ses-123',
    path: 'docs/design.md',
  });
  assert.equal(visiblePreviewTabs(state, {
    scopeKey: workspaceScope,
    sessionId: 'main-session',
  }).length, 1);
  assert.equal(visiblePreviewTabs(state, {
    scopeKey: worktreeScope,
    sessionId: 'worktree-session',
  }).length, 1);
});

run('openSessionChangesTab scopes change tab by session id', () => {
  let state = {};
  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'src/a.cpp',
    fileCount: 2,
  });
  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's2',
    expandedFile: 'src/b.cpp',
    fileCount: 3,
  });

  assert.equal(visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' }).length, 1);
  assert.equal(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).expandedFile, 'src/a.cpp');
  assert.equal(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's2' }).expandedFile, 'src/b.cpp');
});

run('openSessionChangesTab reuses the same session tab and updates clicked file', () => {
  let state = {};
  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'src/a.cpp',
    fileCount: 2,
  });
  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'src/b.cpp',
    fileCount: 3,
  });

  const tabs = visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tabs.length, 1);
  assert.equal(tabs[0].expandedFile, 'src/b.cpp');
  assert.equal(tabs[0].fileCount, 3);
});

run('openSessionChangesTab increments expanded file revision for repeated clicks', () => {
  let state = {};
  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'src/a.cpp',
    fileCount: 2,
  });
  const firstRevision = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).expandedFileRevision;

  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'src/a.cpp',
    fileCount: 2,
  });

  const active = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(active.expandedFile, 'src/a.cpp');
  assert.equal(active.expandedFileRevision, firstRevision + 1);
});

run('轮次变更页签在详情内切文件时保持 user message UUID，全会话入口会清除它', () => {
  let state = {};
  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'src/a.cpp',
    fileCount: 2,
    turnUserMessageId: 'user-turn-1',
  });
  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'src/b.cpp',
    fileCount: 2,
    turnUserMessageId: 'user-turn-1',
  });

  let active = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(active.expandedFile, 'src/b.cpp');
  assert.equal(active.turnUserMessageId, 'user-turn-1');

  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'src/global.cpp',
    fileCount: 5,
  });
  active = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(active.expandedFile, 'src/global.cpp');
  assert.equal(active.turnUserMessageId, '');
  assert.equal(active.fileCount, 5);
});

run('resolveSessionChangesTabContent 只返回页签 UUID 对应轮次的 groups 与 summary', () => {
  const globalGroups = [{ file: 'global.cpp' }];
  const globalSummary = { fileCount: 9, totalAdditions: 9, totalDeletions: 0, hasChanges: true };
  const turn = {
    userMessageId: 'user-turn-2',
    groups: [{ file: 'turn.cpp' }],
    summary: { fileCount: 1, totalAdditions: 2, totalDeletions: 1, hasChanges: true },
  };

  assert.deepEqual(resolveSessionChangesTabContent(
    { turnUserMessageId: 'user-turn-2' },
    { changeGroups: globalGroups, changeSummary: globalSummary, turnChangeSets: [turn] },
  ), {
    groups: turn.groups,
    summary: turn.summary,
    turnUserMessageId: 'user-turn-2',
  });
  assert.deepEqual(resolveSessionChangesTabContent(
    { turnUserMessageId: '' },
    { changeGroups: globalGroups, changeSummary: globalSummary, turnChangeSets: [turn] },
  ), {
    groups: globalGroups,
    summary: globalSummary,
    turnUserMessageId: '',
  });
  assert.deepEqual(resolveSessionChangesTabContent(
    { turnUserMessageId: 'missing-turn' },
    { changeGroups: globalGroups, changeSummary: globalSummary, turnChangeSets: [turn] },
  ), {
    groups: [],
    summary: { fileCount: 0, totalAdditions: 0, totalDeletions: 0, hasChanges: false },
    turnUserMessageId: 'missing-turn',
  });
});

run('file tab can become active when session change tab also exists', () => {
  let state = {};
  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'src/a.cpp',
    fileCount: 1,
  });
  state = openFileTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    cwd: 'C:/a',
    path: 'README.md',
  });

  const active = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(active.type, 'file');
  assert.equal(active.path, 'README.md');
});

// 触发场景:视图里有「文件」页签和一个空白页签,先关后一个再关前一个。
// 期望行为:关掉当前页签后激活相邻的那个;全部关完后没有页签、也没有当前页签。
run('closePreviewTab activates nearest remaining tab and hides when empty', () => {
  let state = {};
  state = openFileTab(state, { scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/a', path: 'a.txt' });
  state = openNewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  const first = visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' })[0];
  const second = visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' })[1];

  state = closePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1', tabKey: second.key });
  assert.equal(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).key, first.key);

  state = closePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1', tabKey: first.key });
  assert.equal(visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' }).length, 0);
  assert.equal(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }), null);
});

run('closeVisiblePreviewTabs clears current visible scope and session', () => {
  let state = {};
  state = openFileTab(state, { scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/a', path: 'a.txt' });
  state = openSessionChangesTab(state, { scopeKey: 'workspace-a', sessionId: 's1', expandedFile: 'a.txt', fileCount: 1 });
  state = openFileTab(state, { scopeKey: 'workspace-b', sessionId: 's2', cwd: 'C:/b', path: 'b.txt' });

  state = closeVisiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' }).length, 0);
  assert.equal(visiblePreviewTabs(state, { scopeKey: 'workspace-b', sessionId: 's2' }).length, 1);
});

run('closeVisiblePreviewTabsConfirmationMessage warns about all visible tabs', () => {
  assert.equal(
    closeVisiblePreviewTabsConfirmationMessage(3),
    '关闭预览面板会关闭当前预览区域的全部 3 个标签页。是否继续？',
  );
  assert.equal(closeVisiblePreviewTabsConfirmationMessage(0), '');
  assert.equal(closeVisiblePreviewTabsConfirmationMessage(-1), '');
});

run('updateSessionChangesTab updates global count without replacing expanded file or scoped turn count', () => {
  let state = {};
  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'src/a.cpp',
    fileCount: 1,
  });
  state = updateSessionChangesTab(state, { sessionId: 's1', fileCount: 4 });
  const tab = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tab.fileCount, 4);
  assert.equal(tab.expandedFile, 'src/a.cpp');

  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'src/turn.cpp',
    fileCount: 2,
    turnUserMessageId: 'user-turn-3',
  });
  state = updateSessionChangesTab(state, { sessionId: 's1', fileCount: 10 });
  const scopedTab = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(scopedTab.fileCount, 2);
  assert.equal(scopedTab.turnUserMessageId, 'user-turn-3');
});

// ── git 级「变更」页签(git-changes 类型)──────────────────────────
// 场景:git 仓库会话点变更文件,应在中间详情栏开一个 git 变更页签,
// 携带 cwd/base/expandedFile,行为对齐 openSessionChangesTab。

run('openGitChangesTab 创建携带 cwd/base/expandedFile 的 git 变更页签', () => {
  let state = {};
  state = openGitChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    cwd: 'C:/repo',
    base: 'origin/main',
    expandedFile: 'src/a.cpp',
    fileCount: 5,
  });
  const tab = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tab.type, 'git-changes');
  assert.equal(tab.key, 'git-changes:s1');
  assert.equal(tab.cwd, 'C:/repo');
  assert.equal(tab.base, 'origin/main');
  assert.equal(tab.expandedFile, 'src/a.cpp');
  assert.equal(tab.fileCount, 5);
  assert.equal(tab.expandedFileRevision, 1);
});

run('openGitChangesTab 重复点击自增 revision 触发详情栏滚动/展开', () => {
  let state = {};
  state = openGitChangesTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/repo', base: 'HEAD', expandedFile: 'a.cpp',
  });
  const first = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).expandedFileRevision;
  state = openGitChangesTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/repo', base: 'HEAD', expandedFile: 'a.cpp',
  });
  const tab = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tab.expandedFileRevision, first + 1);
});

// 场景:详情栏内点另一个文件时只带 expandedFile、不带 base(undefined),
// 必须保留页签原比较基线,否则详情栏会拿空 base 去拉 diff 而崩。
run('openGitChangesTab base 缺省时保留页签原有 base', () => {
  let state = {};
  state = openGitChangesTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/repo', base: 'origin/main', expandedFile: 'a.cpp',
  });
  state = openGitChangesTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', expandedFile: 'b.cpp', // 不传 base/cwd
  });
  const tab = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tab.base, 'origin/main');
  assert.equal(tab.cwd, 'C:/repo');
  assert.equal(tab.expandedFile, 'b.cpp');
});

// 场景:SidePanel 切基线,已打开的 git 页签同步 base,但不改 expandedFile/revision。
run('updateGitChangesTab 只换 base 不动 expandedFile 与 revision', () => {
  let state = {};
  state = openGitChangesTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/repo', base: 'HEAD', expandedFile: 'a.cpp',
  });
  const rev = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).expandedFileRevision;
  state = updateGitChangesTab(state, { sessionId: 's1', base: 'origin/dev' });
  const tab = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tab.base, 'origin/dev');
  assert.equal(tab.expandedFile, 'a.cpp');
  assert.equal(tab.expandedFileRevision, rev);
});

// 回归:session-changes 与 git-changes 共用 changeTabsBySession 槽位,
// 每回合触发的 updateSessionChangesTab(会话 hunks 计数)绝不能误改 git 页签,
// 否则 git 页签 fileCount 会被会话计数覆盖、类型语义被污染。
run('updateSessionChangesTab 不污染同槽位的 git 页签', () => {
  let state = {};
  state = openGitChangesTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/repo', base: 'HEAD', expandedFile: 'a.cpp', fileCount: 7,
  });
  state = updateSessionChangesTab(state, { sessionId: 's1', fileCount: 99 });
  const tab = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  assert.equal(tab.type, 'git-changes');
  assert.equal(tab.fileCount, 7);
});

run('closePreviewTab 关闭 git 变更页签后详情栏清空', () => {
  let state = {};
  state = openGitChangesTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/repo', base: 'HEAD', expandedFile: 'a.cpp',
  });
  const key = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).key;
  state = closePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1', tabKey: key });
  assert.equal(visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' }).length, 0);
  assert.equal(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }), null);
});

run('activatePreviewTab 能在 file 页签之外重新激活 git 变更页签', () => {
  let state = {};
  state = openGitChangesTab(state, {
    scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/repo', base: 'HEAD', expandedFile: 'a.cpp',
  });
  const gitKey = activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).key;
  state = openFileTab(state, { scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/repo', path: 'README.md' });
  assert.equal(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).type, 'file');
  state = activatePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1', tabKey: gitKey });
  assert.equal(activePreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' }).type, 'git-changes');
});

// 触发场景:视图里依次有「文件」页签和两个空白页签,把最后一个拖到最前面。
// 期望行为:显示顺序变成 [第三个, 第一个, 第二个]。
run('reorderPreviewTab reorders visible tabs', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1' };
  let state = openFileTab({}, { ...context, cwd: 'C:/a', path: 'a.txt' });
  state = openNewTab(state, context);
  state = openNewTab(state, context);
  const tabs = visiblePreviewTabs(state, context);

  state = reorderPreviewTab(state, {
    ...context,
    sourceKey: tabs[2].key,
    targetKey: tabs[0].key,
    placement: 'before',
  });

  assert.deepEqual(
    visiblePreviewTabs(state, context).map((tab) => tab.key),
    [tabs[2].key, tabs[0].key, tabs[1].key],
  );
});

run('reorderPreviewTab lets session-change tab participate in visible order', () => {
  let state = {};
  state = openFileTab(state, { scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/a', path: 'a.txt' });
  state = openSessionChangesTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    expandedFile: 'a.txt',
    fileCount: 1,
  });
  const tabs = visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  const fileTab = tabs.find((tab) => tab.type === 'file');
  const changeTab = tabs.find((tab) => tab.type === 'session-changes');

  state = reorderPreviewTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    sourceKey: changeTab.key,
    targetKey: fileTab.key,
    placement: 'before',
  });

  assert.deepEqual(
    visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' }).map((tab) => tab.type),
    ['session-changes', 'file'],
  );
  assert.equal(state.changeTabsBySession.s1.sessionId, 's1');
});

// 触发场景:拖过顺序之后再激活中间那个页签。
// 期望行为:激活不改变拖出来的顺序。
run('activatePreviewTab preserves reordered visible order', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1' };
  let state = openFileTab({}, { ...context, cwd: 'C:/a', path: 'a.txt' });
  state = openNewTab(state, context);
  state = openNewTab(state, context);
  const tabs = visiblePreviewTabs(state, context);
  state = reorderPreviewTab(state, {
    ...context,
    sourceKey: tabs[2].key,
    targetKey: tabs[0].key,
    placement: 'before',
  });
  state = activatePreviewTab(state, { ...context, tabKey: tabs[1].key });

  assert.equal(activePreviewTab(state, context).key, tabs[1].key);
  assert.deepEqual(
    visiblePreviewTabs(state, context).map((tab) => tab.key),
    [tabs[2].key, tabs[0].key, tabs[1].key],
  );
});

// 触发场景:拖过顺序之后关掉被拖动的那个页签。
// 期望行为:剩下的页签保持相对顺序,记下的顺序里不再有被关页签的键。
run('closePreviewTab removes closed keys from stored visible order', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1' };
  let state = openFileTab({}, { ...context, cwd: 'C:/a', path: 'a.txt' });
  state = openNewTab(state, context);
  state = openNewTab(state, context);
  const tabs = visiblePreviewTabs(state, context);
  state = reorderPreviewTab(state, {
    ...context,
    sourceKey: tabs[2].key,
    targetKey: tabs[0].key,
    placement: 'before',
  });

  state = closePreviewTab(state, { ...context, tabKey: tabs[2].key });

  assert.deepEqual(
    visiblePreviewTabs(state, context).map((tab) => tab.key),
    [tabs[0].key, tabs[1].key],
  );
  assert.equal(
    Object.values(state.tabOrderByView || {}).some((order) => order.includes(tabs[2].key)),
    false,
  );
});

// 触发场景:拖过顺序之后关闭视图里的全部页签。
// 期望行为:页签清空,记下的顺序也清空。
run('closeVisiblePreviewTabs clears visible order keys', () => {
  let state = {};
  state = openFileTab(state, { scopeKey: 'workspace-a', sessionId: 's1', cwd: 'C:/a', path: 'a.txt' });
  state = openNewTab(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  const tabs = visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' });
  state = reorderPreviewTab(state, {
    scopeKey: 'workspace-a',
    sessionId: 's1',
    sourceKey: tabs[1].key,
    targetKey: tabs[0].key,
    placement: 'before',
  });

  state = closeVisiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' });

  assert.equal(visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's1' }).length, 0);
  assert.deepEqual(state.tabOrderByView, {});
});

// 场景:native 页面归属登记表 → 会话页签同步(syncBrowserTabsForSession)。
// 触发:会话 s1 已有 p1 页签(激活中)与文件页签;登记表现在说 s1 拥有 p1、p2。
// 期望:p2 补进页签末尾但不抢激活;p1 标题按登记表更新;再次同步同样输入返回
// 原状态引用(effect 里 setState 不会空转);登记表少了 p1 → p1 页签关闭且激活
// 回退到相邻页签;别的会话的页签不受影响。
run('syncBrowserTabsForSession adds missing pages, drops vanished ones and keeps activation', () => {
  const context = previewTabContext({ scopeKey: 'workspace-a', sessionId: 's1' });
  let state = openFileTab({}, { ...context, cwd: '/project', path: 'README.md' });
  state = openBrowserTab(state, { ...context, pageId: 'p1', title: '首页' });
  state = openBrowserTab(state, { scopeKey: 'workspace-b', sessionId: 's2', pageId: 'p-other' });
  assert.equal(activePreviewTab(state, context).pageId, 'p1');

  const synced = syncBrowserTabsForSession(state, {
    ...context,
    pages: [
      { pageId: 'p1', title: '首页(已加载)', favicon: 'https://a.example/favicon.ico' },
      { pageId: 'p2', title: '' },
    ],
  });
  const tabs = visiblePreviewTabs(synced, context);
  assert.deepEqual(tabs.map((tab) => tab.key), [visiblePreviewTabs(state, context)[0].key, 'browser:p1', 'browser:p2']);
  assert.equal(tabs[1].title, '首页(已加载)');
  assert.equal(tabs[1].favicon, 'https://a.example/favicon.ico');
  assert.equal(tabs[2].title, '新标签页', '空标题回退默认名');
  assert.equal(activePreviewTab(synced, context).pageId, 'p1', '补缺不抢激活');
  assert.equal(visiblePreviewTabs(synced, { scopeKey: 'workspace-b', sessionId: 's2' }).length, 1);

  const again = syncBrowserTabsForSession(synced, {
    ...context,
    pages: [
      { pageId: 'p1', title: '首页(已加载)', favicon: 'https://a.example/favicon.ico' },
      { pageId: 'p2', title: '' },
    ],
  });
  assert.equal(again, synced, '输入未变化必须返回原状态引用');

  const dropped = syncBrowserTabsForSession(synced, { ...context, pages: [{ pageId: 'p2', title: '' }] });
  assert.deepEqual(visiblePreviewTabs(dropped, context).map((tab) => tab.key), [tabs[0].key, 'browser:p2']);
  assert.equal(activePreviewTab(dropped, context).pageId, 'p2', '激活页被关闭后回退到相邻页签');

  // 没有 sessionId 的调用是 no-op;pages 里没有 id 的条目忽略。
  assert.equal(syncBrowserTabsForSession(dropped, { scopeKey: 'workspace-a', pages: [] }), dropped);
  const emptied = syncBrowserTabsForSession(dropped, { ...context, pages: [{ title: 'no id' }] });
  assert.deepEqual(visiblePreviewTabs(emptied, context).map((tab) => tab.key), [tabs[0].key]);
});

run('closing or reconciling a background tab preserves the active file', () => {
  const context = { scopeKey: 'same', sessionId: 'a' };
  let state = openFileTab({}, { ...context, path: 'active.txt' });
  const activeKey = activePreviewTab(state, context).key;
  state = openGitChangesTab(state, { ...context, cwd: '/same', base: 'HEAD' });
  state = openBrowserTab(state, { ...context, pageId: 'background' });
  state = activatePreviewTab(state, { ...context, tabKey: activeKey });
  state = syncBrowserTabsForSession(state, { ...context, pages: [] });
  assert.equal(activePreviewTab(state, context).key, activeKey);
  state = closePreviewTab(state, { ...context, tabKey: visiblePreviewTabs(state, context)[1].key });
  assert.equal(activePreviewTab(state, context).key, activeKey);
});

run('iOS simulator tabs are per session, keyed by udid and follow tool focus rules', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1' };
  let state = openFileTab({}, { ...context, path: 'main.swift' });
  const fileKey = activePreviewTab(state, context).key;

  // Background open (a non-attach tool result) adds the tab without stealing focus.
  state = openSimulatorTab(state, { ...context, udid: 'U1', title: 'iPhone 17', focus: false });
  assert.deepEqual(visiblePreviewTabs(state, context).map((tab) => tab.key), [fileKey, 'ios-simulator:U1']);
  assert.equal(activePreviewTab(state, context).key, fileKey);
  assert.equal(openSimulatorTab(state, { ...context, udid: 'U1', focus: false }), state, 'already open: unchanged');

  // attach focuses it.
  state = openSimulatorTab(state, { ...context, udid: 'U1' });
  const simulator = activePreviewTab(state, context);
  assert.equal(simulator.type, PREVIEW_TAB_TYPES.SIMULATOR);
  assert.equal(simulator.udid, 'U1');
  assert.equal(simulator.title, 'iPhone 17');
  assert.equal(state.activeTabBySession.s1, 'ios-simulator:U1');

  // Other sessions never see it.
  assert.deepEqual(visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's2' }), []);
  assert.equal(openSimulatorTab(state, { scopeKey: 'workspace-a', udid: 'U1' }), state, 'needs a session');

  // A manual chooser tab without a device gets the default title, then retargets in place.
  state = openSimulatorTab(state, { ...context });
  assert.equal(activePreviewTab(state, context).key, 'ios-simulator:');
  assert.equal(activePreviewTab(state, context).title, defaultSimulatorTabTitle());
  state = reorderPreviewTab(state, { ...context, sourceKey: 'ios-simulator:', targetKey: fileKey, placement: 'before' });
  state = retargetSimulatorTab(state, { ...context, tabKey: 'ios-simulator:', udid: 'U2', title: 'iPad Pro' });
  assert.deepEqual(visiblePreviewTabs(state, context).map((tab) => tab.key), ['ios-simulator:U2', fileKey, 'ios-simulator:U1']);
  assert.equal(activePreviewTab(state, context).key, 'ios-simulator:U2');
  assert.equal(activePreviewTab(state, context).title, 'iPad Pro');

  // Retargeting onto a device that already has a tab closes the old one and focuses the existing tab.
  state = retargetSimulatorTab(state, { ...context, tabKey: 'ios-simulator:U2', udid: 'U1' });
  assert.deepEqual(simulatorTabsForSession(state, 's1').map((tab) => tab.udid), ['U1']);
  assert.equal(activePreviewTab(state, context).key, 'ios-simulator:U1');
  assert.equal(retargetSimulatorTab(state, { ...context, tabKey: 'ios-simulator:missing', udid: 'U3' }), state);

  // detach closes it and the file tab becomes active again.
  state = closeSimulatorTab(state, { ...context, udid: 'U1' });
  assert.deepEqual(visiblePreviewTabs(state, context).map((tab) => tab.key), [fileKey]);
  assert.equal(activePreviewTab(state, context).key, fileKey);
  assert.equal(state.simulatorTabsBySession.s1, undefined);
  assert.equal(state.activeTabBySession.s1, undefined);
});

run('simulator tabs take part in activation and bulk close like other session tabs', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1' };
  let state = openBrowserTab({}, { ...context, pageId: 'p1' });
  state = openSimulatorTab(state, { ...context, udid: 'U1' });
  state = activatePreviewTab(state, { ...context, tabKey: 'browser:p1' });
  assert.equal(activePreviewTab(state, context).key, 'browser:p1');
  state = activatePreviewTab(state, { ...context, tabKey: 'ios-simulator:U1' });
  assert.equal(state.activeTabBySession.s1, 'ios-simulator:U1');
  // Closing the active simulator tab falls back to the neighbouring browser tab.
  const closed = closePreviewTab(state, { ...context, tabKey: 'ios-simulator:U1' });
  assert.equal(activePreviewTab(closed, context).key, 'browser:p1');
  assert.equal(closed.activeTabBySession.s1, 'browser:p1');
  const others = closeOtherPreviewTabs(state, { ...context, tabKey: 'ios-simulator:U1' });
  assert.deepEqual(visiblePreviewTabs(others, context).map((tab) => tab.key), ['ios-simulator:U1']);
  const all = closeVisiblePreviewTabs(state, context);
  assert.deepEqual(visiblePreviewTabs(all, context), []);
  assert.equal(all.simulatorTabsBySession.s1, undefined);
});

// 场景:后台任务不再是对话区旁边的独立面板,改成详情栏里的页签(每个会话一个)。
// 期望:打开即激活;从外部定位某个任务时页签记住 taskId,页签内返回列表清空 taskId,
// 重新打开不传 taskId 时保留当前所看的任务;切换、关闭、全部关闭与其他会话级页签一致,
// 页签不跨会话出现。
run('后台任务页签:每会话一个,记住正在看的任务,关闭行为同其他会话级页签', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1' };
  let state = openFileTab({}, { ...context, cwd: 'C:/repo', path: 'a.txt' });
  const fileKey = activePreviewTab(state, context).key;
  state = openBackgroundTasksTab(state, context);
  let active = activePreviewTab(state, context);
  assert.equal(active.type, PREVIEW_TAB_TYPES.BACKGROUND_TASKS);
  assert.equal(active.key, 'background-tasks:s1');
  assert.equal(active.taskId, '');
  assert.equal(state.activeTabBySession.s1, 'background-tasks:s1');

  state = openBackgroundTasksTab(state, { ...context, taskId: 'child-1' });
  assert.equal(visiblePreviewTabs(state, context).filter((tab) => tab.type === PREVIEW_TAB_TYPES.BACKGROUND_TASKS).length, 1);
  assert.equal(activePreviewTab(state, context).taskId, 'child-1');

  state = activatePreviewTab(state, { ...context, tabKey: fileKey });
  state = openBackgroundTasksTab(state, context);
  assert.equal(activePreviewTab(state, context).taskId, 'child-1', '不带 taskId 重新打开时停在原来的任务');

  const back = updateBackgroundTasksTab(state, { sessionId: 's1', taskId: '' });
  assert.equal(activePreviewTab(back, context).taskId, '');
  assert.equal(updateBackgroundTasksTab(back, { sessionId: 's1', taskId: '' }), back);
  assert.equal(updateBackgroundTasksTab(back, { sessionId: 'other', taskId: 'x' }), back);

  assert.deepEqual(visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's2' }), []);

  const closed = closePreviewTab(state, { ...context, tabKey: 'background-tasks:s1' });
  assert.deepEqual(visiblePreviewTabs(closed, context).map((tab) => tab.key), [fileKey]);
  assert.equal(closed.taskTabsBySession.s1, undefined);
  assert.equal(activePreviewTab(closed, context).key, fileKey);

  const all = closeVisiblePreviewTabs(state, context);
  assert.deepEqual(visiblePreviewTabs(all, context), []);
  assert.equal(all.taskTabsBySession.s1, undefined);
});

// 触发场景:详情面板里已有一个文件页签,连点两次加号。
// 期望行为:每点一次多一个空白页签(键不重复),新开的那个被激活;别的视图看不到它们。
run('加号:每点一次开一个新的空白页签并激活', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1' };
  let state = openFileTab({}, { ...context, cwd: '/repo', path: 'a.js' });
  const fileKey = activePreviewTab(state, context).key;
  state = openNewTab(state, context);
  const first = activePreviewTab(state, context);
  assert.equal(first.type, PREVIEW_TAB_TYPES.NEW_TAB);
  state = openNewTab(state, context);
  const second = activePreviewTab(state, context);
  assert.notEqual(second.key, first.key);
  assert.deepEqual(visiblePreviewTabs(state, context).map((tab) => tab.key), [fileKey, first.key, second.key]);
  assert.deepEqual(visiblePreviewTabs(state, { scopeKey: 'workspace-a', sessionId: 's2' }), []);

  // 关掉激活的空白页签,激活态回到相邻页签;关掉全部后不留残余。
  const closed = closePreviewTab(state, { ...context, tabKey: second.key });
  assert.equal(activePreviewTab(closed, context).key, first.key);
  const all = closeVisiblePreviewTabs(state, context);
  assert.deepEqual(visiblePreviewTabs(all, context), []);
  assert.deepEqual(all.toolTabsByView, {});
});

// 触发场景:右侧面板收着,用户点顶栏的右侧面板按钮把它打开。
// 期望行为:当前视图一个页签都没有时,打开的是一个激活的空白页签(只影响这个视图);
// 已经有页签(哪怕只是一个空白页签)时状态原样返回,不再多开。
// 回归表现:每开合一次右侧面板就多出一个空白页签。
run('右侧面板打开时:没有页签才开一个空白页签', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1' };
  const opened = openNewTabWhenEmpty({}, context);
  const tabs = visiblePreviewTabs(opened, context);
  assert.equal(tabs.length, 1);
  assert.equal(tabs[0].type, PREVIEW_TAB_TYPES.NEW_TAB);
  assert.equal(activePreviewTab(opened, context).key, tabs[0].key);
  assert.deepEqual(visiblePreviewTabs(opened, { scopeKey: 'workspace-a', sessionId: 's2' }), []);

  assert.strictEqual(openNewTabWhenEmpty(opened, context), opened);
  const withFile = openFileTab({}, { ...context, cwd: '/repo', path: 'a.js' });
  assert.strictEqual(openNewTabWhenEmpty(withFile, context), withFile);

  // 别的视图有页签不算数:这个视图自己是空的,照样开。
  const other = { scopeKey: 'workspace-a', sessionId: 's2' };
  const both = openNewTabWhenEmpty(withFile, other);
  assert.equal(visiblePreviewTabs(both, other).length, 1);
  assert.equal(visiblePreviewTabs(both, context).length, 1);
});

// 触发场景:页签顺序是 [文件 a, 空白页, 终端 b],在空白页里点卡片打开了一个目标页签。
// 期望行为:目标页签接替空白页的位置(排在 a 与 b 之间)并激活,空白页消失。
// 回归表现:目标页签追加在最右边,空白页还留着。
run('空白页签里点卡片:目标页签接替空白页签的位置', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1' };
  let state = openFileTab({}, { ...context, cwd: '/repo', path: 'a.js' });
  const a = activePreviewTab(state, context).key;
  state = openTerminalTab(state, { ...context, ptyId: 'pty-0', title: 'cmd' });
  const b = activePreviewTab(state, context).key;
  state = openNewTab(state, context);
  const blank = activePreviewTab(state, context).key;
  // 把空白页拖到 a 与 b 之间。
  state = reorderPreviewTab(state, { ...context, sourceKey: blank, targetKey: b, placement: 'before' });
  assert.deepEqual(visiblePreviewTabs(state, context).map((tab) => tab.key), [a, blank, b]);

  // 终端
  const terminalKey = previewTerminalTabKey('pty-1');
  const withTerminal = replacePreviewTab(
    openTerminalTab(state, { ...context, ptyId: 'pty-1', title: 'PowerShell' }),
    { ...context, fromKey: blank, toKey: terminalKey },
  );
  assert.deepEqual(visiblePreviewTabs(withTerminal, context).map((tab) => tab.key), [a, terminalKey, b]);
  assert.equal(activePreviewTab(withTerminal, context).key, terminalKey);
  assert.equal(activePreviewTab(withTerminal, context).ptyId, 'pty-1');

  // 浏览器(存在另一个槽位里的页签类型同样适用)
  const browserKey = previewBrowserTabKey('page-1');
  const withBrowser = replacePreviewTab(
    openBrowserTab(state, { ...context, pageId: 'page-1' }),
    { ...context, fromKey: blank, toKey: browserKey },
  );
  assert.deepEqual(visiblePreviewTabs(withBrowser, context).map((tab) => tab.key), [a, browserKey, b]);
  assert.equal(activePreviewTab(withBrowser, context).key, browserKey);

  // 目标没开成(键不存在)或空白页已被关掉:状态原样返回,空白页不丢。
  assert.equal(replacePreviewTab(state, { ...context, fromKey: blank, toKey: 'terminal:missing' }), state);
  assert.equal(replacePreviewTab(state, { ...context, fromKey: 'new-tab:999', toKey: a }), state);
  assert.equal(replacePreviewTab(state, { ...context, fromKey: blank, toKey: blank }), state);
});

run('ordinary navigation switches in place and preserves the other file and mixed tab order', () => {
  const view = { scopeKey: 'workspace-a', sessionId: 's1', cwd: '/repo' };
  let state = openFileTab({}, { ...view, path: 'one.js', line: 4 });
  state = openFileTab(state, { ...view, path: 'a.js' });
  assert.deepEqual(visiblePreviewTabs(state, view).map((tab) => tab.path), ['a.js']);
  const a = activePreviewTab(state, view);
  assert.equal(a.line, undefined);
  state = updateFileTabDraft(state, { ...view, tabKey: a.key, patch: { text: 'edited', baselineText: '' } });
  state = openNewTab(state, view);
  const tool = activePreviewTab(state, view).key;
  state = openFileTab(openFilesTab(state, view), { ...view, path: 'b.js', line: 7 });
  const b = activePreviewTab(state, view);
  state = reorderPreviewTab(state, { ...view, sourceKey: b.key, targetKey: a.key, placement: 'before' });
  state = openFileTab(state, { ...view, path: 'src/c.js' });
  const c = activePreviewTab(state, view);
  assert.deepEqual(visiblePreviewTabs(state, view).map((tab) => tab.key), [c.key, a.key, tool]);
  assert.equal(c.path, 'src/c.js');
  assert.equal(c.line, undefined);
  assert.equal(c.edit, undefined);
  assert.equal(updateFileTabDraft(state, { ...view, tabKey: b.key, patch: { text: 'late' } }), state);
  state = openFileTab(state, { ...view, path: '/repo/a.js', line: 9 });
  assert.equal(activePreviewTab(state, view).edit.text, 'edited');
  assert.equal(activePreviewTab(state, view).line, 9);
  assert.deepEqual(visiblePreviewTabs(state, view).map((tab) => tab.key), [c.key, a.key, tool]);
  state = openFileTab(state, { ...view, path: 'restored.js', newTab: true });
  assert.equal(visiblePreviewTabs(state, view).length, 4);
  assert.equal(visibleUnsavedPreviewTabs(state, view).length, 1);
});

run('consecutive files cards remain independent through transfer; tools never get overwritten', () => {
  const view = { scopeKey: 'repo', sessionId: 'draft' };
  const to = { scopeKey: 'repo', sessionId: 'live' };
  let state = openFilesTab(openFilesTab({}, view), view);
  state = transferPreviewTabs(state, view, to);
  const tabs = visiblePreviewTabs(state, to);
  assert.equal(tabs.length, 2);
  assert.notEqual(tabs[0].key, tabs[1].key);
  assert.equal(activePreviewTab(state, to).key, tabs[1].key);
  state = openFileTab(state, { ...to, path: 'b.js' });
  state = openNewTab(state, to);
  state = openFileTab(state, { ...to, path: 'a.js' });
  assert.deepEqual(visiblePreviewTabs(state, to).map((tab) => tab.path ?? tab.type), ['a.js', 'b.js', 'new-tab']);
});

run('same basename in two roots keeps separate drafts across session transfer', () => {
  const view = { scopeKey: 'workspace-a', sessionId: 'home' };
  let state = openFileTab({}, { ...view, cwd: 'C:/one', path: 'index.js' });
  const left = activePreviewTab(state, view);
  state = updateFileTabDraft(state, { ...view, tabKey: left.key, patch: { text: 'one' } });
  state = openFileTab(openFilesTab(state, view), { ...view, cwd: 'C:/two', path: 'index.js' });
  const right = activePreviewTab(state, view);
  assert.notEqual(left.key, right.key);
  state = updateFileTabDraft(state, { ...view, tabKey: right.key, patch: { text: 'two' } });
  state = openFileTab(state, { ...view, cwd: 'c:/ONE', path: 'INDEX.js', line: 9 });
  assert.equal(activePreviewTab(state, view).key, left.key);
  const to = { ...view, sessionId: 'real' };
  const moved = transferPreviewTabs(state, view, to);
  assert.deepEqual(visibleUnsavedPreviewTabs(moved, to).map((tab) => tab.edit.text), ['one', 'two']);
  assert.equal(activePreviewTab(moved, to).line, 9);
  assert.equal(visiblePreviewTabs(moved, view).length, 0);
});

run('a new files card fills its own slot and locating a file reuses the matching tab', () => {
  const view = { scopeKey: 'workspace-a', sessionId: 's1', cwd: '/repo' };
  let state = openFileTab({}, { ...view, path: 'a.js' });
  state = openFilesTab(state, view);
  assert.equal(activePreviewTab(state, view).path, '');
  assert.equal(visiblePreviewTabs(state, view).length, 2);
  state = openFileTab(state, { ...view, path: 'b.js' });
  assert.deepEqual(visiblePreviewTabs(state, view).map((tab) => tab.path), ['a.js', 'b.js']);
  state = openFilesTab(state, { ...view, locatePath: 'a.js' });
  assert.equal(activePreviewTab(state, view).path, 'a.js');
  state = openFileTab(openFilesTab(state, view), { ...view, path: 'b.js' });
  assert.equal(activePreviewTab(state, view).path, 'b.js');
  assert.equal(visiblePreviewTabs(state, view).length, 2);
  assert.equal(openFilesTab({}, { scopeKey: '', sessionId: 's1' }).fileTabsByView, undefined);
});

run('legacy relative file keys remain selectable without duplicates', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1', cwd: '/repo' };
  const view = JSON.stringify(['workspace-a', 's1']);
  const legacy = {
    fileTabsByView: { [view]: [
      { key: 'file:x:a.js', type: 'file', cwd: '/repo', path: 'a.js' },
      { key: 'file:x:b.js', type: 'file', cwd: '/repo', path: 'b.js' },
    ] },
    activeTabByView: { [view]: 'file:x:b.js' },
  };
  assert.equal(activePreviewTab(legacy, context).path, 'b.js');
  const state = openFileTab(legacy, { ...context, path: 'a.js' });
  assert.deepEqual(visiblePreviewTabs(state, context).map((tab) => tab.path), ['a.js', 'b.js']);
  assert.equal(activePreviewTab(state, context).key, 'file:x:a.js');
});
// 触发场景:终端页签里的程序改了标题,随后进程退出;另一个视图里也开着终端页签。
// 期望行为:标题与退出标记落在对应页签上,内容没变时返回原状态;
//           previewTerminalPtyIds 汇总所有视图的终端(控制台停靠区恢复时据此跳过)。
run('终端页签:标题与退出状态可更新,并能汇总被页签占用的终端', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1' };
  const other = { scopeKey: 'workspace-a', sessionId: 's2' };
  let state = openTerminalTab({}, { ...context, ptyId: 'pty-1', title: 'cmd' });
  state = openTerminalTab(state, { ...other, ptyId: 'pty-2' });
  assert.equal(openTerminalTab(state, { ...context, ptyId: '' }), state);
  assert.deepEqual([...previewTerminalPtyIds(state)].sort(), ['pty-1', 'pty-2']);

  const renamed = updateTerminalTab(state, { ...context, ptyId: 'pty-1', title: '  vim  ' });
  assert.equal(activePreviewTab(renamed, context).title, 'vim');
  assert.equal(updateTerminalTab(renamed, { ...context, ptyId: 'pty-1', title: 'vim' }), renamed);
  assert.equal(updateTerminalTab(renamed, { ...context, ptyId: 'pty-1', title: '   ' }), renamed, '空白标题保留原标题');
  const exited = updateTerminalTab(renamed, { ...context, ptyId: 'pty-1', exited: true });
  assert.equal(activePreviewTab(exited, context).exited, true);
  assert.equal(activePreviewTab(exited, context).title, 'vim');
  assert.equal(updateTerminalTab(exited, { ...context, ptyId: 'missing', title: 'x' }), exited);

  const closed = closePreviewTab(exited, { ...context, tabKey: previewTerminalTabKey('pty-1') });
  assert.deepEqual([...previewTerminalPtyIds(closed)], ['pty-2']);
});

// 触发场景:PowerShell / cmd 启动后把终端标题设成自己的完整路径。
// 期望行为:页签上只显示程序名;不是可执行文件路径的标题(目录、TUI 程序自己起的名字)原样显示。
// 回归表现:页签上显示被截断的 "C:\Progra…",看不出是哪个终端。
run('终端页签名:可执行文件的完整路径只留程序名', () => {
  assert.equal(terminalTabLabel('C:\\Program Files\\PowerShell\\7\\pwsh.exe'), 'pwsh');
  assert.equal(terminalTabLabel('C:\\WINDOWS\\system32\\cmd.exe'), 'cmd');
  assert.equal(terminalTabLabel('C:/Program Files/Git/bin/bash.EXE'), 'bash');
  assert.equal(terminalTabLabel('MINGW64:/n/Users/shao/acecode'), 'MINGW64:/n/Users/shao/acecode');
  assert.equal(terminalTabLabel('npm run dev'), 'npm run dev');
  assert.equal(terminalTabLabel('  vim  '), 'vim');
  assert.equal(terminalTabLabel(''), '');
});

// 触发场景:在空白页签里点「侧边聊天」卡片,之后又点了一次(另一个空白页签)。
// 期望行为:每个会话视图只有一个侧边聊天页签;再次打开只是激活它。
//           sideChatPreviewTab 用来判断侧边聊天是否停靠在页签里(与悬浮窗口互斥)。
run('侧边聊天页签:每个视图只有一个,存在即表示停靠在详情面板里', () => {
  const context = { scopeKey: 'workspace-a', sessionId: 's1' };
  assert.equal(sideChatPreviewTab({}, context), null);
  assert.deepEqual(openSideChatTab({}, { scopeKey: 'workspace-a', sessionId: '' }), {});
  let state = openFileTab({}, { ...context, cwd: '/repo', path: 'a.js' });
  const fileKey = activePreviewTab(state, context).key;
  state = openSideChatTab(state, context);
  const key = previewSideChatTabKey('s1');
  assert.equal(sideChatPreviewTab(state, context).key, key);
  assert.equal(activePreviewTab(state, context).key, key);
  state = activatePreviewTab(state, { ...context, tabKey: fileKey });
  state = openSideChatTab(state, context);
  assert.equal(visiblePreviewTabs(state, context).filter((tab) => tab.type === PREVIEW_TAB_TYPES.SIDE_CHAT).length, 1);
  assert.equal(activePreviewTab(state, context).key, key);
  assert.equal(sideChatPreviewTab(state, { scopeKey: 'workspace-a', sessionId: 's2' }), null);

  // 弹出成窗口 = 关掉页签:激活态回到文件页签。
  const undocked = closePreviewTab(state, { ...context, tabKey: key });
  assert.equal(sideChatPreviewTab(undocked, context), null);
  assert.equal(activePreviewTab(undocked, context).key, fileKey);
});

// 触发场景:新建任务页(草稿视图)开着一个空白页签和一个终端页签,发出首条消息后
//           草稿视图移交给刚创建的会话。
// 期望行为:两个页签原样跟到新会话(终端 id 不变,终端归属由调用方另行移交),
//           顺序与激活态保留,草稿视图清空。
run('草稿视图移交给新会话时空白页签与终端页签跟着走', () => {
  const draft = { scopeKey: 'workspace-a', sessionId: 'draft:1' };
  const session = { scopeKey: 'workspace-a', sessionId: 's-new' };
  let state = openNewTab({}, draft);
  const blank = activePreviewTab(state, draft).key;
  state = openTerminalTab(state, { ...draft, ptyId: 'pty-9', title: 'bash' });
  const moved = transferPreviewTabs(state, draft, session);
  assert.deepEqual(visiblePreviewTabs(moved, draft), []);
  assert.deepEqual(visiblePreviewTabs(moved, session).map((tab) => tab.key), [blank, previewTerminalTabKey('pty-9')]);
  assert.equal(activePreviewTab(moved, session).ptyId, 'pty-9');
  assert.deepEqual([...previewTerminalPtyIds(moved)], ['pty-9']);
});
