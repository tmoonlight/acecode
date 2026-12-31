import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import {
  buildDesktopContextMenuItems,
  canRunContextMenuAction,
  clampContextMenuPosition,
  contextMenuOpenDelay,
  contextTargetsFromElement,
  DESKTOP_CONTEXT_ACTIONS,
  filterContextMenuItemsForRuntime,
  shouldOpenContextMenu,
  NATIVE_ONLY_CONTEXT_ACTIONS,
  CONTEXT_MENU_REOPEN_DELAY_MS,
  OPEN_IN_EXPLORER_TARGET_SELECTOR,
  SESSION_PIN_TARGET_SELECTOR,
  WORKSPACE_TARGET_SELECTOR,
  FILE_TARGET_SELECTOR,
  MERMAID_TARGET_SELECTOR,
  PREVIEW_TARGET_SELECTOR,
  REVIEW_TARGET_SELECTOR,
  MESSAGE_TARGET_SELECTOR,
  TOOL_TARGET_SELECTOR,
  ATTACHMENT_TARGET_SELECTOR,
  containingWorkspacePath,
  editableTargetFromElement,
  joinWorkspacePath,
  mermaidTargetFromElement,
  openInExplorerTargetFromElement,
  sessionPinTargetFromElement,
  sessionTargetFromElement,
  workspaceTargetFromElement,
} from './desktopContextMenu.js';
import { registerMermaidExportTarget } from './mermaidExport.js';

function test(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (err) {
    console.error(`[fail] ${name}`);
    throw err;
  }
}

function ids(items) {
  return items.map((item) => item.id);
}

test('presentation follows the annotation action in both reading and editing and requires no selection', () => {
  const previewPresentationTarget = { type: 'preview-presentation', element: {}, active: false };
  for (const editable of [false, true]) {
    for (const hasSelection of [false, true]) {
      const items = buildDesktopContextMenuItems({ editable, hasSelection, allowNativeActions: false,
        previewTarget: { kind: 'markdown', path: 'guide.md' }, previewPresentationTarget });
      const actions = ids(items);
      assert.equal(actions.indexOf(DESKTOP_CONTEXT_ACTIONS.TOGGLE_PREVIEW_PRESENTATION), hasSelection ? 1 : 0);
      assert.equal(items[hasSelection ? 1 : 0].target, previewPresentationTarget);
    }
  }
  for (const context of [
    {}, { previewTarget: { kind: 'image' } }, { previewTarget: { kind: 'error' } },
    { reviewTarget: { kind: 'summary' } }, { mermaidTarget: { source: 'graph LR; A-->B' } },
    { previewTabTarget: { key: 'tab', tabType: 'browser' } },
  ]) {
    assert.equal(ids(buildDesktopContextMenuItems({ ...context, previewPresentationTarget }))
      .filter(id => id === DESKTOP_CONTEXT_ACTIONS.TOGGLE_PREVIEW_PRESENTATION).length, 1);
  }
  assert.ok(!ids(buildDesktopContextMenuItems()).includes(DESKTOP_CONTEXT_ACTIONS.TOGGLE_PREVIEW_PRESENTATION));
});

function elementFor(selector, attrs) {
  return {
    closest(requested) {
      return requested === selector ? this : null;
    },
    getAttribute(name) {
      return attrs[name] || '';
    },
  };
}

function editableElement(tagName, {
  parentElement = null,
  contentEditable = null,
  disabled = false,
  readOnly = false,
  type = '',
  inheritedEditable = false,
} = {}) {
  return {
    tagName,
    parentElement,
    disabled,
    readOnly,
    type,
    isContentEditable: inheritedEditable,
    getAttribute(name) {
      return name === 'contenteditable' ? contentEditable : null;
    },
  };
}

test('editable target climbs through inherited Slate leaves to the explicit host', () => {
  const root = editableElement('DIV', { contentEditable: 'true' });
  const leaf = editableElement('SPAN', { parentElement: root, inheritedEditable: true });
  const zeroWidth = editableElement('SPAN', { parentElement: leaf, inheritedEditable: true });

  assert.equal(editableTargetFromElement(zeroWidth), root);
  assert.notEqual(editableTargetFromElement(zeroWidth), leaf);
});

test('editable target accepts explicit rich/plain hosts and skips false descendants', () => {
  const rich = editableElement('DIV', { contentEditable: '' });
  const blockedChild = editableElement('SPAN', { parentElement: rich, contentEditable: 'false' });
  const plain = editableElement('DIV', { contentEditable: 'PLAINTEXT-ONLY' });

  assert.equal(editableTargetFromElement(blockedChild), rich);
  assert.equal(editableTargetFromElement(plain), plain);
});

test('editable target preserves writable text controls and rejects unsafe controls', () => {
  const textInput = editableElement('INPUT', { type: 'text' });
  const disabledInput = editableElement('INPUT', { type: 'text', disabled: true });
  const checkbox = editableElement('INPUT', { type: 'checkbox' });
  const textarea = editableElement('TEXTAREA');
  const readOnlyTextarea = editableElement('TEXTAREA', { readOnly: true });

  assert.equal(editableTargetFromElement(textInput), textInput);
  assert.equal(editableTargetFromElement(textarea), textarea);
  assert.equal(editableTargetFromElement(disabledInput), null);
  assert.equal(editableTargetFromElement(checkbox), null);
  assert.equal(editableTargetFromElement(readOnlyTextarea), null);
  assert.equal(editableTargetFromElement(null), null);
});

// 场景:在普通区域(没有任何对象目标、也没有选中文本)右键。
// 期望:菜单一项都没有,shouldOpenContextMenu 判定不弹。
// 回归(bug 表现):以前这里会弹出只有「全选」一项的菜单,点了把整页都选中。
test('普通区域没有选区时菜单为空且不弹出', () => {
  const items = buildDesktopContextMenuItems({});
  assert.deepEqual(ids(items), []);
  assert.equal(shouldOpenContextMenu(items), false);
  assert.equal(shouldOpenContextMenu(buildDesktopContextMenuItems({ allowNativeActions: false })), false);
});

// 场景:各类对象目标(文件、消息、工具、附件、会话、项目)以及输入框,均未选中文本时右键。
// 期望:菜单里一律没有「全选」;对象自身的动作照常出现。
test('没有选区时任何菜单都不出现全选', () => {
  const contexts = [
    { editable: true },
    { openInExplorer: true },
    { fileTarget: { kind: 'file', relativePath: 'a.js', absolutePath: 'C:/r/a.js' } },
    { fileTarget: { kind: 'directory', relativePath: 'src', absolutePath: 'C:/r/src' } },
    { messageTarget: { role: 'assistant', messageId: 'm1', text: 'hi', canFork: true } },
    { toolTarget: { id: 't1', visibleOutput: 'a', fullOutput: 'b' } },
    { attachmentTarget: { id: 'a1', name: 'a.png', url: '/blob' } },
    { reviewTarget: { kind: 'summary' } },
    { previewTarget: { type: 'preview', path: 'a.md', kind: 'markdown' } },
    { workspaceTarget: { workspaceHash: 'w1', path: 'C:/r' } },
    { sessionTarget: { sessionId: 's1', title: 'T' } },
    { debug: true },
  ];
  for (const context of contexts) {
    const actions = ids(buildDesktopContextMenuItems(context));
    assert.equal(actions.includes(DESKTOP_CONTEXT_ACTIONS.SELECT_ALL), false, JSON.stringify(context));
  }
});

// 场景:先选中一段文本再右键(普通区域、输入框、对象目标上都算)。
// 期望:这是唯一保留「全选」的情况,并且跟「复制」放在同一组;会话行上仍不出全选。
test('只有先选中文本时才保留全选', () => {
  for (const context of [
    {},
    { editable: true },
    { messageTarget: { role: 'assistant', messageId: 'm1', text: 'hi' } },
  ]) {
    const items = buildDesktopContextMenuItems({ ...context, hasSelection: true });
    assert.equal(ids(items).includes(DESKTOP_CONTEXT_ACTIONS.SELECT_ALL), true, JSON.stringify(context));
    assert.equal(shouldOpenContextMenu(items), true);
  }
  assert.equal(ids(buildDesktopContextMenuItems({
    hasSelection: true,
    sessionTarget: { sessionId: 's1', title: 'T' },
  })).includes(DESKTOP_CONTEXT_ACTIONS.SELECT_ALL), false);
});

// 场景:shouldOpenContextMenu 收到非数组或空数组(例如显式打开但没有任何可用动作)。
// 期望:一律判定不弹;有一项就弹。
test('shouldOpenContextMenu 只在至少一项时放行', () => {
  assert.equal(shouldOpenContextMenu([]), false);
  assert.equal(shouldOpenContextMenu(undefined), false);
  assert.equal(shouldOpenContextMenu(null), false);
  assert.equal(shouldOpenContextMenu([{ id: DESKTOP_CONTEXT_ACTIONS.COPY }]), true);
});

test('选中文本时显示全选和复制', () => {
  assert.deepEqual(ids(buildDesktopContextMenuItems({ hasSelection: true })), [
    DESKTOP_CONTEXT_ACTIONS.SELECT_ALL,
    DESKTOP_CONTEXT_ACTIONS.COPY,
  ]);
});

test('预览选区把添加批注放在最前面', () => {
  const items = buildDesktopContextMenuItems({
    hasSelection: true,
    previewTarget: { type: 'preview', path: 'README.md', kind: 'markdown' },
  });
  assert.deepEqual(ids(items).slice(0, 5), [
    DESKTOP_CONTEXT_ACTIONS.ANNOTATE_SELECTION,
    DESKTOP_CONTEXT_ACTIONS.SHOW_IN_FILE_LIST,
    DESKTOP_CONTEXT_ACTIONS.REFRESH_DETAILS,
    DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_TEXT,
    DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_METADATA,
  ]);
  assert.equal(items[0].target.path, 'README.md');
});

test('可编辑预览仍保留添加批注并同时提供文本编辑动作', () => {
  const items = buildDesktopContextMenuItems({
    editable: true,
    hasSelection: true,
    previewTarget: { type: 'preview', path: 'src/a.js', kind: 'text' },
  });
  assert.deepEqual(ids(items), [
    DESKTOP_CONTEXT_ACTIONS.ANNOTATE_SELECTION,
    DESKTOP_CONTEXT_ACTIONS.SHOW_IN_FILE_LIST,
    DESKTOP_CONTEXT_ACTIONS.SELECT_ALL,
    DESKTOP_CONTEXT_ACTIONS.COPY,
    DESKTOP_CONTEXT_ACTIONS.PASTE,
    DESKTOP_CONTEXT_ACTIONS.CUT,
  ]);
});

test('图片预览显示复制图片动作且非图片预览不显示', () => {
  const imageItems = buildDesktopContextMenuItems({
    previewTarget: {
      type: 'preview',
      path: 'shots/result.png',
      kind: 'image',
      contentType: 'image/png',
      copyImageUrl: 'blob:preview-image',
    },
  });
  assert.deepEqual(ids(imageItems), [
    DESKTOP_CONTEXT_ACTIONS.SHOW_IN_FILE_LIST,
    DESKTOP_CONTEXT_ACTIONS.REFRESH_DETAILS,
    DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_IMAGE,
    DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_TEXT,
    DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_METADATA,
  ]);
  assert.equal(imageItems[0].target.copyImageUrl, 'blob:preview-image');
  assert.equal(imageItems.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_TEXT).enabled, false);

  const pdfItems = buildDesktopContextMenuItems({
    previewTarget: { type: 'preview', path: 'manual.pdf', kind: 'pdf' },
  });
  assert.equal(ids(pdfItems).includes(DESKTOP_CONTEXT_ACTIONS.COPY_PREVIEW_IMAGE), false);
});

test('文本框显示粘贴和剪切', () => {
  assert.deepEqual(ids(buildDesktopContextMenuItems({ editable: true })), [
    DESKTOP_CONTEXT_ACTIONS.PASTE,
    DESKTOP_CONTEXT_ACTIONS.CUT,
  ]);
});

test('debug 模式显示检查', () => {
  assert.deepEqual(ids(buildDesktopContextMenuItems({ editable: true, hasSelection: true, debug: true })), [
    DESKTOP_CONTEXT_ACTIONS.SELECT_ALL,
    DESKTOP_CONTEXT_ACTIONS.COPY,
    DESKTOP_CONTEXT_ACTIONS.PASTE,
    DESKTOP_CONTEXT_ACTIONS.CUT,
    DESKTOP_CONTEXT_ACTIONS.INSPECT,
  ]);
});

test('目录目标显示在资源管理器中打开', () => {
  assert.deepEqual(ids(buildDesktopContextMenuItems({ openInExplorer: true })), [
    DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
  ]);
});

test('未置顶会话目标显示会话动作', () => {
  const items = buildDesktopContextMenuItems({
    sessionTarget: {
      sessionId: 's1',
      title: 'T',
      sessionPath: 'C:/Users/test/.acecode/projects/hash/s1.jsonl',
      workspacePath: 'C:/repo',
      pinned: false,
      canArchive: true,
    },
  });
  assert.deepEqual(ids(items), [
    DESKTOP_CONTEXT_ACTIONS.PIN_SESSION,
    DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_UNREAD,
    DESKTOP_CONTEXT_ACTIONS.RENAME_SESSION,
    DESKTOP_CONTEXT_ACTIONS.COPY_SESSION_TITLE,
    DESKTOP_CONTEXT_ACTIONS.COPY_SESSION_ID,
    DESKTOP_CONTEXT_ACTIONS.EXPORT_SESSION,
    DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
    DESKTOP_CONTEXT_ACTIONS.ARCHIVE_SESSION,
  ]);
  assert.deepEqual(
    items.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER).target,
    { path: 'C:/repo', kind: 'workspace' },
  );
});

test('侧栏在归档下方提供红色删除，确认时显示目标标题且不改变归档', () => {
  const row = elementFor(SESSION_PIN_TARGET_SELECTOR, {
    'data-desktop-session-id': 's1',
    'data-desktop-session-workspace': 'w1',
    'data-desktop-session-title': '测试会话',
    'data-desktop-session-archive': 'true',
  });
  const sessionTarget = sessionTargetFromElement(row);
  for (const allowNativeActions of [false, true]) {
    const header = buildDesktopContextMenuItems({ sessionTarget, allowNativeActions });
    assert.ok(!ids(header).includes(DESKTOP_CONTEXT_ACTIONS.DELETE_SESSION));
    const items = buildDesktopContextMenuItems({ sessionTarget, allowNativeActions, sidebarSession: true });
    const index = ids(items).indexOf(DESKTOP_CONTEXT_ACTIONS.ARCHIVE_SESSION);
    assert.ok(index >= 0);
    assert.equal(items[index].confirm, '');
    const remove = items[index + 1];
    assert.equal(remove.id, DESKTOP_CONTEXT_ACTIONS.DELETE_SESSION);
    assert.equal(remove.target, sessionTarget);
    assert.equal(remove.danger, true);
    assert.equal(remove.separatorBefore, false);
    assert.match(remove.confirm, /测试会话.*不可撤销/);
  }
});

test('尚未落盘的会话仍可打开所属工作区', () => {
  const explorer = buildDesktopContextMenuItems({
    sessionTarget: { sessionId: 's1', title: 'T', workspacePath: 'C:/repo', sessionPath: '' },
  }).find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER);
  assert.equal(explorer.enabled, true);
  assert.deepEqual(explorer.target, { path: 'C:/repo', kind: 'workspace' });
});

test('没有工作区的任务打开它自己的工作目录', () => {
  const path = 'C:/Users/test/.acecode/cache/no-workspace/20261224_1';
  const explorer = buildDesktopContextMenuItems({
    sessionTarget: { sessionId: 's1', title: 'T', noWorkspace: true, workspacePath: path },
  }).find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER);
  assert.equal(explorer.enabled, true);
  assert.deepEqual(explorer.target, { path, kind: 'workspace' });
});

test('缺失工作目录时不回退到 JSONL 存储目录', () => {
  for (const scope of [{}, { workspacePath: '' }, { noWorkspace: true, workspacePath: '' }]) {
    const explorer = buildDesktopContextMenuItems({
      sessionTarget: {
        sessionId: 's1',
        sessionPath: 'C:/Users/test/.acecode/projects/hash/s1.jsonl',
        ...scope,
      },
    }).find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER);
    assert.equal(explorer.enabled, false);
    assert.deepEqual(explorer.target, { path: '', kind: 'workspace' });
  }
});

test('会话菜单只使用所属工作区，不使用 worktree 执行目录', () => {
  const explorer = buildDesktopContextMenuItems({
    sessionTarget: {
      sessionId: 's1',
      workspacePath: 'N:/项目/原工作区',
      working_cwd: 'N:/worktrees/task',
      worktree: { path: 'N:/worktrees/task' },
      sessionPath: 'N:/Users/test/.acecode/projects/hash/s1.jsonl',
    },
  }).find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER);
  assert.equal(explorer.enabled, true);
  assert.deepEqual(explorer.target, { path: 'N:/项目/原工作区', kind: 'workspace' });
});

test('descriptor metadata includes label keys, disabled states, and scoped confirmations', () => {
  const items = buildDesktopContextMenuItems({
    sessionTarget: { sessionId: 's1', title: '', pinned: false, canArchive: true },
    workspaceTarget: {
      workspaceHash: 'w1',
      active: true,
      expanded: true,
      canRemove: true,
    },
    attachmentTarget: { id: 'a1', mutable: true },
  });
  const copyTitle = items.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.COPY_SESSION_TITLE);
  assert.equal(copyTitle.labelKey, DESKTOP_CONTEXT_ACTIONS.COPY_SESSION_TITLE);
  assert.equal(copyTitle.enabled, false);

  const activateWorkspace = items.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.ACTIVATE_WORKSPACE);
  assert.equal(activateWorkspace.enabled, false);

  const archiveSession = items.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.ARCHIVE_SESSION);
  assert.equal(archiveSession.danger, true);
  assert.equal(archiveSession.confirm, '');

  for (const action of [
    DESKTOP_CONTEXT_ACTIONS.REMOVE_WORKSPACE,
    DESKTOP_CONTEXT_ACTIONS.REMOVE_ATTACHMENT,
  ]) {
    const item = items.find((candidate) => candidate.id === action);
    assert.equal(item.danger, true);
    assert.equal(typeof item.confirm, 'string');
    assert.equal(item.confirm.length > 0, true);
  }
});

test('已置顶会话目标显示取消置顶菜单项', () => {
  assert.deepEqual(ids(buildDesktopContextMenuItems({ sessionPinTarget: { pinned: true } })), [
    DESKTOP_CONTEXT_ACTIONS.UNPIN_SESSION,
  ]);
});

test('workspace 目标显示项目动作', () => {
  assert.deepEqual(ids(buildDesktopContextMenuItems({
    workspaceTarget: {
      workspaceHash: 'w1',
      path: 'C:/repo',
      active: false,
      expanded: false,
      canRemove: true,
    },
  })), [
    DESKTOP_CONTEXT_ACTIONS.ACTIVATE_WORKSPACE,
    DESKTOP_CONTEXT_ACTIONS.EXPAND_WORKSPACE,
    DESKTOP_CONTEXT_ACTIONS.NEW_WORKSPACE_SESSION,
    DESKTOP_CONTEXT_ACTIONS.RENAME_WORKSPACE,
    DESKTOP_CONTEXT_ACTIONS.COPY_WORKSPACE_PATH,
    DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
    DESKTOP_CONTEXT_ACTIONS.REMOVE_WORKSPACE,
  ]);
});

test('workspace 有 opencode import count 时显示导入动作', () => {
  const items = buildDesktopContextMenuItems({
    workspaceTarget: {
      workspaceHash: 'w1',
      path: 'C:/repo',
      active: false,
      expanded: false,
      opencodeImportCount: 3,
    },
  });
  assert.deepEqual(ids(items).slice(0, 4), [
    DESKTOP_CONTEXT_ACTIONS.ACTIVATE_WORKSPACE,
    DESKTOP_CONTEXT_ACTIONS.EXPAND_WORKSPACE,
    DESKTOP_CONTEXT_ACTIONS.NEW_WORKSPACE_SESSION,
    DESKTOP_CONTEXT_ACTIONS.IMPORT_OPENCODE_SESSIONS,
  ]);
});

test('workspace target parses opencode import count attribute', () => {
  const target = workspaceTargetFromElement(elementFor(WORKSPACE_TARGET_SELECTOR, {
    'data-desktop-workspace-id': 'w1',
    'data-desktop-workspace-opencode-import-count': '28',
  }));
  assert.equal(target.opencodeImportCount, 28);
});

test('file and directory targets build expected actions', () => {
  assert.deepEqual(ids(buildDesktopContextMenuItems({
    fileTarget: {
      kind: 'file',
      relativePath: 'src/a.cpp',
      absolutePath: 'C:/repo/src/a.cpp',
      locatePath: 'C:/repo/src',
    },
  })), [
    DESKTOP_CONTEXT_ACTIONS.PREVIEW_FILE,
    DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
    DESKTOP_CONTEXT_ACTIONS.COPY_RELATIVE_PATH,
    DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH,
    DESKTOP_CONTEXT_ACTIONS.LOCATE_FILE,
  ]);

  assert.deepEqual(ids(buildDesktopContextMenuItems({
    fileTarget: {
      kind: 'directory',
      relativePath: 'src',
      absolutePath: 'C:/repo/src',
      expanded: true,
      canAddContext: true,
    },
  })), [
    DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
    DESKTOP_CONTEXT_ACTIONS.COPY_RELATIVE_PATH,
    DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH,
    DESKTOP_CONTEXT_ACTIONS.ADD_DIRECTORY_CONTEXT,
    DESKTOP_CONTEXT_ACTIONS.REFRESH_FILE_TREE,
    DESKTOP_CONTEXT_ACTIONS.COLLAPSE_DIRECTORY,
  ]);
});

test('所有本地文件地址复制入口都配套同一目标的资源管理器动作', () => {
  const cases = [
    {
      name: 'workspace',
      input: {
        workspaceTarget: {
          workspaceHash: 'w1',
          path: 'C:/repo',
          active: false,
          expanded: false,
        },
      },
      copyAction: DESKTOP_CONTEXT_ACTIONS.COPY_WORKSPACE_PATH,
      explorerTarget: { path: 'C:/repo', kind: 'workspace' },
    },
    {
      name: 'file tree file',
      input: {
        fileTarget: {
          kind: 'file',
          relativePath: 'src/a.cpp',
          absolutePath: 'C:/repo/src/a.cpp',
        },
      },
      copyAction: DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH,
      explorerTarget: { path: 'C:/repo/src/a.cpp', kind: 'file' },
    },
    {
      name: 'file tree directory',
      input: {
        fileTarget: {
          kind: 'directory',
          relativePath: 'src',
          absolutePath: 'C:/repo/src',
        },
      },
      copyAction: DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH,
      explorerTarget: { path: 'C:/repo/src', kind: 'directory' },
    },
    {
      name: 'preview tab',
      input: {
        previewTabTarget: {
          tabType: 'file',
          relativePath: 'src/a.cpp',
          absolutePath: 'C:/repo/src/a.cpp',
        },
      },
      copyAction: DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH,
      explorerTarget: { path: 'C:/repo/src/a.cpp', kind: 'file' },
    },
    {
      name: 'change review',
      input: {
        reviewTarget: {
          kind: 'file',
          file: 'src/a.cpp',
          absolutePath: 'C:/repo/src/a.cpp',
        },
      },
      copyAction: DESKTOP_CONTEXT_ACTIONS.COPY_RELATIVE_PATH,
      explorerTarget: { path: 'C:/repo/src/a.cpp', kind: 'file' },
    },
    {
      name: 'attachment',
      input: {
        attachmentTarget: {
          id: 'a1',
          name: 'a.png',
          url: '/api/attachments/a1/blob',
          path: 'C:/repo/.acecode/attachments/a1.png',
        },
      },
      copyAction: DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_URL,
      explorerTarget: { path: 'C:/repo/.acecode/attachments/a1.png', kind: 'file' },
    },
  ];

  for (const testCase of cases) {
    const items = buildDesktopContextMenuItems(testCase.input);
    assert.equal(
      items.some((item) => item.id === testCase.copyAction),
      true,
      `${testCase.name} should expose its copy action`,
    );
    const explorer = items.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER);
    assert.ok(explorer, `${testCase.name} should expose Explorer reveal`);
    assert.equal(explorer.enabled, true, `${testCase.name} Explorer reveal should be enabled`);
    assert.deepEqual(explorer.target, testCase.explorerTarget);
  }
});

test('review, message, tool, and attachment targets build object actions first', () => {
  assert.deepEqual(ids(buildDesktopContextMenuItems({
    reviewTarget: { kind: 'summary', canRefresh: true },
    hasSelection: true,
  })), [
    DESKTOP_CONTEXT_ACTIONS.REFRESH_DETAILS,
    DESKTOP_CONTEXT_ACTIONS.COPY_ALL_DIFFS,
    DESKTOP_CONTEXT_ACTIONS.EXPAND_ALL_DIFFS,
    DESKTOP_CONTEXT_ACTIONS.COLLAPSE_ALL_DIFFS,
    DESKTOP_CONTEXT_ACTIONS.SELECT_ALL,
    DESKTOP_CONTEXT_ACTIONS.COPY,
  ]);
  assert.equal(ids(buildDesktopContextMenuItems({
    reviewTarget: { kind: 'summary', canRefresh: false },
  })).includes(DESKTOP_CONTEXT_ACTIONS.REFRESH_DETAILS), false);
  const reviewItems = buildDesktopContextMenuItems({
    reviewTarget: {
      kind: 'file',
      file: 'src/a.cpp',
      absolutePath: 'C:/repo/src/a.cpp',
    },
  });
  assert.deepEqual(ids(reviewItems), [
    DESKTOP_CONTEXT_ACTIONS.COPY_FILE_DIFF,
    DESKTOP_CONTEXT_ACTIONS.COPY_RELATIVE_PATH,
    DESKTOP_CONTEXT_ACTIONS.PREVIEW_FILE,
    DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
    DESKTOP_CONTEXT_ACTIONS.LOCATE_IN_FILE_TREE,
  ]);
  assert.deepEqual(
    reviewItems.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER).target,
    { path: 'C:/repo/src/a.cpp', kind: 'file' },
  );
  const deletedReviewItems = buildDesktopContextMenuItems({
    reviewTarget: {
      kind: 'file',
      file: 'src/deleted.cpp',
      absolutePath: 'C:/repo/src/deleted.cpp',
    },
  });
  // 已删除的文件仍可点:原生层会打开它原来所在的文件夹。
  assert.equal(
    deletedReviewItems.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER).enabled,
    true,
  );
  assert.deepEqual(ids(buildDesktopContextMenuItems({
    messageTarget: { role: 'assistant', messageId: 'm1', text: 'hello', canFork: true },
  })), [
    DESKTOP_CONTEXT_ACTIONS.COPY_MESSAGE_TEXT,
    DESKTOP_CONTEXT_ACTIONS.FORK_MESSAGE,
  ]);
  assert.deepEqual(ids(buildDesktopContextMenuItems({
    toolTarget: { id: 't1', visibleOutput: 'tail', fullOutput: 'all', expanded: false },
  })), [
    DESKTOP_CONTEXT_ACTIONS.COPY_VISIBLE_TOOL_OUTPUT,
    DESKTOP_CONTEXT_ACTIONS.COPY_FULL_TOOL_OUTPUT,
    DESKTOP_CONTEXT_ACTIONS.EXPAND_TOOL,
  ]);
  assert.deepEqual(ids(buildDesktopContextMenuItems({
    attachmentTarget: {
      id: 'a1',
      name: 'a.png',
      url: '/blob',
      path: 'C:/repo/.acecode/attachments/a1.png',
      previewUrl: '/blob',
      mutable: true,
    },
  })), [
    DESKTOP_CONTEXT_ACTIONS.PREVIEW_ATTACHMENT,
    DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_NAME,
    DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_URL,
    DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
    DESKTOP_CONTEXT_ACTIONS.REMOVE_ATTACHMENT,
  ]);
});

test('Mermaid 正文和预览目标共享三个导出动作', () => {
  const attrs = new Map();
  const element = {
    closest(requested) { return requested === MERMAID_TARGET_SELECTOR ? this : null; },
    setAttribute(name, value) { attrs.set(name, String(value)); },
    removeAttribute(name) { attrs.delete(name); },
  };
  const detail = {
    source: 'sequenceDiagram\nAlice->>Bob: hello',
    svg: '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100"></svg>',
    width: 200,
    height: 100,
    theme: 'light',
  };
  const registered = registerMermaidExportTarget(element, detail);
  assert.equal(mermaidTargetFromElement(element), registered);
  assert.equal(contextTargetsFromElement(element).mermaidTarget, registered);
  assert.deepEqual(ids(buildDesktopContextMenuItems({ mermaidTarget: registered })), [
    DESKTOP_CONTEXT_ACTIONS.EXPORT_MERMAID_PNG,
    DESKTOP_CONTEXT_ACTIONS.EXPORT_MERMAID_SVG,
    DESKTOP_CONTEXT_ACTIONS.EXPORT_MERMAID_SOURCE,
  ]);
});

test('native-only 动作集中分类且执行判断复用同一能力边界', () => {
  assert.deepEqual(NATIVE_ONLY_CONTEXT_ACTIONS, [
    DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
    DESKTOP_CONTEXT_ACTIONS.LOCATE_FILE,
    DESKTOP_CONTEXT_ACTIONS.EXPORT_SESSION,
    DESKTOP_CONTEXT_ACTIONS.INSPECT,
  ]);
  assert.equal(canRunContextMenuAction(DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER, {
    allowNativeActions: false,
  }), false);
  assert.equal(canRunContextMenuAction({ id: DESKTOP_CONTEXT_ACTIONS.LOCATE_FILE }, {
    allowNativeActions: false,
  }), false);
  assert.equal(canRunContextMenuAction(DESKTOP_CONTEXT_ACTIONS.EXPORT_SESSION, {
    allowNativeActions: false,
  }), false);
  assert.equal(canRunContextMenuAction(DESKTOP_CONTEXT_ACTIONS.LOCATE_IN_FILE_TREE, {
    allowNativeActions: false,
  }), true);
  assert.equal(canRunContextMenuAction(DESKTOP_CONTEXT_ACTIONS.INSPECT), true);
});

test('普通 Web 过滤 native-only 动作并保留 Web 动作顺序与分隔线', () => {
  const items = buildDesktopContextMenuItems({
    allowNativeActions: false,
    debug: true,
    hasSelection: true,
    fileTarget: {
      kind: 'file',
      relativePath: 'src/a.cpp',
      absolutePath: 'C:/repo/src/a.cpp',
      locatePath: 'C:/repo/src',
    },
  });

  assert.deepEqual(ids(items), [
    DESKTOP_CONTEXT_ACTIONS.PREVIEW_FILE,
    DESKTOP_CONTEXT_ACTIONS.COPY_RELATIVE_PATH,
    DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH,
    DESKTOP_CONTEXT_ACTIONS.SELECT_ALL,
    DESKTOP_CONTEXT_ACTIONS.COPY,
  ]);
  assert.deepEqual(items.map((item) => item.separatorBefore), [false, false, false, true, false]);
  assert.deepEqual(filterContextMenuItemsForRuntime([
    { id: DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER },
    { id: DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH },
    { id: DESKTOP_CONTEXT_ACTIONS.INSPECT },
  ], { allowNativeActions: false }).map((item) => item.id), [
    DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH,
  ]);
});

test('普通 Web 的预览标签早返回路径同样过滤资源管理器动作', () => {
  const items = buildDesktopContextMenuItems({
    allowNativeActions: false,
    previewTabTarget: {
      tabType: 'file',
      absolutePath: 'C:/repo/src/a.cpp',
      relativePath: 'src/a.cpp',
      hasOthers: true,
      hasRight: true,
    },
  });

  assert.equal(ids(items).includes(DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER), false);
  assert.equal(ids(items).includes(DESKTOP_CONTEXT_ACTIONS.COPY_ABSOLUTE_PATH), true);
  assert.equal(ids(items).includes(DESKTOP_CONTEXT_ACTIONS.COPY_RELATIVE_PATH), true);
});

test('普通 Web 会话菜单过滤原生目录选择导出并保留 Web 会话动作', () => {
  assert.deepEqual(ids(buildDesktopContextMenuItems({
    allowNativeActions: false,
    sessionTarget: {
      sessionId: 's1',
      title: 'Session 1',
      sessionPath: 'C:/repo/session.jsonl',
      pinned: false,
    },
  })), [
    DESKTOP_CONTEXT_ACTIONS.PIN_SESSION,
    DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_UNREAD,
    DESKTOP_CONTEXT_ACTIONS.RENAME_SESSION,
    DESKTOP_CONTEXT_ACTIONS.COPY_SESSION_TITLE,
    DESKTOP_CONTEXT_ACTIONS.COPY_SESSION_ID,
  ]);
});

test('聊天图片附件显示复制图片动作', () => {
  const items = buildDesktopContextMenuItems({
    attachmentTarget: {
      id: 'a1',
      name: 'a.png',
      url: '/blob',
      path: 'C:/repo/.acecode/attachments/a1.png',
      previewUrl: '/blob',
      copyImageUrl: '/blob',
      mimeType: 'image/png',
      kind: 'image',
      mutable: false,
    },
  });

  assert.deepEqual(ids(items), [
    DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_IMAGE,
    DESKTOP_CONTEXT_ACTIONS.PREVIEW_ATTACHMENT,
    DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_NAME,
    DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_URL,
    DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
  ]);
  assert.equal(items.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_IMAGE).enabled, true);
});

test('右键目标提取 open-in-explorer path 和 kind', () => {
  const element = elementFor(OPEN_IN_EXPLORER_TARGET_SELECTOR, {
    'data-desktop-open-in-explorer-path': 'C:/repo/src',
    'data-desktop-open-in-explorer-kind': 'directory',
  });
  assert.deepEqual(openInExplorerTargetFromElement(element), {
    path: 'C:/repo/src',
    kind: 'directory',
  });
});

test('没有目录元数据时不提取 open-in-explorer 目标', () => {
  assert.equal(openInExplorerTargetFromElement({ closest: () => null }), null);
});

test('右键目标提取 session pin metadata', () => {
  const element = elementFor(SESSION_PIN_TARGET_SELECTOR, {
    'data-desktop-session-id': 's1',
    'data-desktop-session-workspace': 'w1',
    'data-desktop-session-pinned': 'true',
  });
  assert.deepEqual(sessionPinTargetFromElement(element), {
    sessionId: 's1',
    workspaceHash: 'w1',
    noWorkspace: false,
    pinned: true,
  });
});

test('右键目标显式保留无工作区任务身份', () => {
  const element = elementFor(SESSION_PIN_TARGET_SELECTOR, {
    'data-desktop-session-id': 'task-1',
    'data-desktop-session-workspace': '',
    'data-desktop-session-no-workspace': 'true',
    'data-desktop-session-pinned': 'false',
  });
  assert.deepEqual(sessionPinTargetFromElement(element), {
    sessionId: 'task-1',
    workspaceHash: '',
    noWorkspace: true,
    pinned: false,
  });
  const items = buildDesktopContextMenuItems({
    sessionTarget: sessionTargetFromElement(element),
  });
  const pin = items.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.PIN_SESSION);
  assert.equal(pin.target.noWorkspace, true);
  assert.equal(pin.target.workspaceHash, '');
});

test('右键目标区分会话工作区目录与 JSONL 路径', () => {
  const element = elementFor(SESSION_PIN_TARGET_SELECTOR, {
    'data-desktop-session-id': 's1',
    'data-desktop-session-workspace': 'w1',
    'data-desktop-session-title': 'Session 1',
    'data-desktop-session-path': 'C:/Users/test/.acecode/projects/hash/s1.jsonl',
    'data-desktop-session-workspace-path': 'C:/repo',
    'data-desktop-session-pinned': 'false',
    'data-desktop-session-unread': 'true',
    'data-desktop-session-archive': 'true',
  });
  assert.deepEqual(sessionTargetFromElement(element), {
    type: 'session',
    sessionId: 's1',
    workspaceHash: 'w1',
    noWorkspace: false,
    title: 'Session 1',
    sessionPath: 'C:/Users/test/.acecode/projects/hash/s1.jsonl',
    workspacePath: 'C:/repo',
    pinned: false,
    unread: true,
    canArchive: true,
  });
});

// 场景:会话右键菜单(侧栏行 / 会话菜单按钮 / 顶栏右键共用)。期望:置顶的下一项是
// 「标记为已读 / 未读」—— 行上有未读标记时给「标记为已读」,否则(已读、运行中)给
// 「标记为未读」;两者都带同一个会话目标,由侧栏按 session id 处理。
test('会话菜单在置顶下面按未读状态切换标记为已读 / 未读', () => {
  const unreadItems = buildDesktopContextMenuItems({
    sessionTarget: { type: 'session', sessionId: 's1', workspaceHash: 'w1', title: 'T', pinned: true, unread: true },
  });
  assert.deepEqual(ids(unreadItems).slice(0, 2), [
    DESKTOP_CONTEXT_ACTIONS.UNPIN_SESSION,
    DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_READ,
  ]);
  assert.equal(ids(unreadItems).includes(DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_UNREAD), false);
  const markRead = unreadItems.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_READ);
  assert.equal(markRead.target.sessionId, 's1');
  assert.equal(markRead.target.workspaceHash, 'w1');

  const readItems = buildDesktopContextMenuItems({
    sessionTarget: { type: 'session', sessionId: 's1', title: 'T', pinned: false, unread: false },
  });
  assert.deepEqual(ids(readItems).slice(0, 2), [
    DESKTOP_CONTEXT_ACTIONS.PIN_SESSION,
    DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_UNREAD,
  ]);
  assert.equal(ids(readItems).includes(DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_READ), false);
});

test('contextTargetsFromElement 提取各类目标', () => {
  const workspace = elementFor(WORKSPACE_TARGET_SELECTOR, {
    'data-desktop-workspace-id': 'w1',
    'data-desktop-workspace-name': 'repo',
    'data-desktop-workspace-path': 'C:/repo',
    'data-desktop-workspace-active': 'true',
    'data-desktop-workspace-expanded': 'false',
    'data-desktop-workspace-remove': 'true',
  });
  assert.equal(contextTargetsFromElement(workspace).workspaceTarget.workspaceHash, 'w1');

  const file = elementFor(FILE_TARGET_SELECTOR, {
    'data-desktop-file-path': 'src/a.cpp',
    'data-desktop-file-absolute-path': 'C:/repo/src/a.cpp',
    'data-desktop-file-kind': 'file',
    'data-desktop-file-add-context': 'true',
  });
  assert.equal(contextTargetsFromElement(file).fileTarget.relativePath, 'src/a.cpp');
  assert.equal(contextTargetsFromElement(file).fileTarget.canAddContext, true);

  const preview = elementFor(PREVIEW_TARGET_SELECTOR, {
    'data-desktop-preview-cwd': 'C:/repo',
    'data-desktop-preview-path': 'shots/result.png',
    'data-desktop-preview-kind': 'image',
    'data-desktop-preview-content-type': 'image/png',
    'data-desktop-preview-copy-image-url': 'blob:preview-image',
  });
  assert.deepEqual(contextTargetsFromElement(preview).previewTarget, {
    type: 'preview',
    element: preview,
    cwd: 'C:/repo',
    path: 'shots/result.png',
    kind: 'image',
    size: '',
    contentType: 'image/png',
    copyImageUrl: 'blob:preview-image',
  });

  const review = elementFor(REVIEW_TARGET_SELECTOR, {
    'data-desktop-review-kind': 'file',
    'data-desktop-review-file': 'src/a.cpp',
    'data-desktop-review-absolute-path': 'C:/repo/src/a.cpp',
  });
  assert.equal(contextTargetsFromElement(review).reviewTarget.file, 'src/a.cpp');
  assert.equal(contextTargetsFromElement(review).reviewTarget.absolutePath, 'C:/repo/src/a.cpp');
  assert.equal(contextTargetsFromElement(review).reviewTarget.canRefresh, false);

  const refreshableReview = elementFor(REVIEW_TARGET_SELECTOR, {
    'data-desktop-review-kind': 'summary',
  });
  refreshableReview.closest = function closestReview(requested) {
    return requested === REVIEW_TARGET_SELECTOR || requested === '[data-desktop-review-refresh="true"]'
      ? this
      : null;
  };
  assert.equal(contextTargetsFromElement(refreshableReview).reviewTarget.canRefresh, true);

  const message = elementFor(MESSAGE_TARGET_SELECTOR, {
    'data-desktop-message-role': 'assistant',
    'data-desktop-message-id': 'm1',
    'data-desktop-message-item-id': '42',
    'data-desktop-message-text': 'hello',
    'data-desktop-message-can-fork': 'true',
  });
  assert.equal(contextTargetsFromElement(message).messageTarget.text, 'hello');
  // 「分叉」靠它分清 messageId 相同的几行。
  assert.equal(contextTargetsFromElement(message).messageTarget.itemId, '42');

  const tool = elementFor(TOOL_TARGET_SELECTOR, {
    'data-desktop-tool-id': 't1',
    'data-desktop-tool-visible-output': 'tail',
  });
  assert.equal(contextTargetsFromElement(tool).toolTarget.visibleOutput, 'tail');

  const attachment = elementFor(ATTACHMENT_TARGET_SELECTOR, {
    'data-desktop-attachment-id': 'a1',
    'data-desktop-attachment-name': 'a.png',
    'data-desktop-attachment-path': 'C:/repo/.acecode/attachments/a1.png',
    'data-desktop-attachment-copy-image-url': '/blob',
    'data-desktop-attachment-mime-type': 'image/png',
    'data-desktop-attachment-kind': 'image',
    'data-desktop-attachment-mutable': 'true',
  });
  assert.equal(contextTargetsFromElement(attachment).attachmentTarget.mutable, true);
  assert.equal(
    contextTargetsFromElement(attachment).attachmentTarget.path,
    'C:/repo/.acecode/attachments/a1.png',
  );
  assert.equal(contextTargetsFromElement(attachment).attachmentTarget.copyImageUrl, '/blob');
  assert.equal(contextTargetsFromElement(attachment).attachmentTarget.mimeType, 'image/png');
  assert.equal(contextTargetsFromElement(attachment).attachmentTarget.kind, 'image');
});

test('非图片附件的复制图片动作不可用但保留元数据动作', () => {
  const items = buildDesktopContextMenuItems({
    attachmentTarget: { id: 'a1', name: 'a.txt', url: '/blob', previewUrl: '', mutable: false },
  });
  assert.deepEqual(ids(items), [
    DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_IMAGE,
    DESKTOP_CONTEXT_ACTIONS.PREVIEW_ATTACHMENT,
    DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_NAME,
    DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_URL,
    DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER,
  ]);
  assert.equal(items.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_IMAGE).enabled, false);
  assert.equal(items.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.COPY_ATTACHMENT_URL).enabled, true);
  const explorer = items.find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.OPEN_IN_EXPLORER);
  assert.equal(explorer.enabled, false);
  assert.deepEqual(explorer.target, { path: undefined, kind: 'file' });
});

test('workspace 路径和相对目录拼接', () => {
  assert.equal(joinWorkspacePath('C:/repo', ''), 'C:/repo');
  assert.equal(joinWorkspacePath('C:/repo/', 'src/tool'), 'C:/repo/src/tool');
  assert.equal(joinWorkspacePath('C:/repo\\', '\\src\\tool'), 'C:/repo/src/tool');
  assert.equal(joinWorkspacePath('C:/repo', 'C:\\repo\\src\\tool'), 'C:/repo/src/tool');
  // 工作目录之外的文件本来就是完整路径,再拼一次必然打不开。
  assert.equal(joinWorkspacePath('C:/repo', '\\\\srv\\share\\a.txt'), '//srv/share/a.txt');
  assert.equal(joinWorkspacePath('/home/me/repo', '/home/me/other/a.txt'), '/home/me/other/a.txt');
  assert.equal(joinWorkspacePath('//srv/share/repo', 'src/a.txt'), '//srv/share/repo/src/a.txt');
  assert.equal(containingWorkspacePath('C:/repo', 'src/tool/a.cpp'), 'C:/repo/src/tool');
  assert.equal(containingWorkspacePath('C:/repo', 'a.cpp'), 'C:/repo');
});

test('菜单位置保持在视口内', () => {
  assert.deepEqual(clampContextMenuPosition({
    x: 390,
    y: 290,
    width: 120,
    height: 80,
    viewportWidth: 400,
    viewportHeight: 300,
  }), { left: 274, top: 214 });
});

test('已有右键菜单时重开前短暂隐藏', () => {
  assert.equal(contextMenuOpenDelay(), 0);
  assert.equal(contextMenuOpenDelay({ hasVisibleMenu: true }), CONTEXT_MENU_REOPEN_DELAY_MS);
  assert.equal(contextMenuOpenDelay({ hasPendingMenu: true }), CONTEXT_MENU_REOPEN_DELAY_MS);
});

// 场景:侧栏项目行带 data-desktop-workspace-edit(有真实项目 hash,不是 __local__ 兼容行)。
// 期望:右键菜单在「重命名项目」前出现「编辑项目」,其余项目动作顺序不变。
test('可编辑的 workspace 目标在重命名前显示编辑项目', () => {
  const actions = ids(buildDesktopContextMenuItems({
    workspaceTarget: {
      workspaceHash: 'w1',
      path: 'C:/repo',
      active: true,
      expanded: true,
      canEdit: true,
    },
  }));
  const edit = actions.indexOf(DESKTOP_CONTEXT_ACTIONS.EDIT_WORKSPACE);
  assert.notEqual(edit, -1);
  assert.equal(actions[edit + 1], DESKTOP_CONTEXT_ACTIONS.RENAME_WORKSPACE);
});

// 场景:从 DOM 属性解析 workspace 目标。期望:只有显式 data-desktop-workspace-edit="true"
// 才算可编辑,缺省(__local__ 兼容行不带该属性)时菜单里不出现「编辑项目」。
test('workspace target parses edit attribute', () => {
  const editable = workspaceTargetFromElement(elementFor(WORKSPACE_TARGET_SELECTOR, {
    'data-desktop-workspace-id': 'w1',
    'data-desktop-workspace-edit': 'true',
  }));
  assert.equal(editable.canEdit, true);
  const plain = workspaceTargetFromElement(elementFor(WORKSPACE_TARGET_SELECTOR, {
    'data-desktop-workspace-id': '__local__',
  }));
  assert.equal(plain.canEdit, false);
  assert.equal(ids(buildDesktopContextMenuItems({ workspaceTarget: plain }))
    .includes(DESKTOP_CONTEXT_ACTIONS.EDIT_WORKSPACE), false);
});

// 接线合同。
// 场景:右键(或显式打开)最终拼出来的菜单一项都没有,例如普通区域没选中文本时右键。
// 期望:DesktopContextMenu 先 preventDefault(浏览器原生菜单也不出),再用
// shouldOpenContextMenu 判空并直接返回,不调用 openWithSwitchGap 画出空白菜单框。
test('DesktopContextMenu 拼出空菜单时不弹出任何菜单', () => {
  const srcRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
  const menu = fs.readFileSync(path.join(srcRoot, 'components/DesktopContextMenu.jsx'), 'utf8')
    .replace(/\r\n?/g, '\n');
  const preventAt = menu.indexOf('event.preventDefault();\n      event.stopPropagation();\n\n      const target = rawTarget;');
  const itemsAt = menu.indexOf('const items = withMenuSeparators(applyContextMenuActionOverrides(');
  const guardAt = menu.indexOf('if (!shouldOpenContextMenu(items)) {');
  const openAt = menu.indexOf('openWithSwitchGap({\n        ...pos,');
  assert.ok(preventAt > 0 && itemsAt > preventAt, 'preventDefault 必须在拼菜单之前');
  assert.ok(guardAt > itemsAt && openAt > guardAt, '判空必须在拼完菜单之后、打开菜单之前');
  assert.match(menu.slice(guardAt, openAt), /close\(\);\s*return;/);
});

// 触发场景:在详情面板页签上点右键,当前视图里有 / 没有还能重新打开的已关闭页签。
// 期望行为:「重新打开关闭的标签页」一直在菜单里(与浏览器的标签页菜单一致),队列空时置灰;
// 页签上的 data-desktop-preview-tab-can-reopen 读成 canReopen。
test('预览标签右键菜单带「重新打开关闭的标签页」,队列空时置灰', () => {
  const reopenItem = (canReopen) => buildDesktopContextMenuItems({
    allowNativeActions: false,
    previewTabTarget: { key: 'terminal:1', tabType: 'terminal', canReopen },
  }).find((item) => item.id === DESKTOP_CONTEXT_ACTIONS.REOPEN_CLOSED_PREVIEW_TAB);
  assert.equal(reopenItem(true).enabled, true);
  assert.equal(reopenItem(false).enabled, false);
  const attrs = { 'data-desktop-preview-tab-key': 'terminal:1', 'data-desktop-preview-tab-can-reopen': 'true' };
  const element = {
    closest: (selector) => (selector.includes('data-desktop-preview-tab-key') ? element : null),
    getAttribute: (name) => attrs[name] || '',
  };
  assert.equal(contextTargetsFromElement(element).previewTabTarget.canReopen, true);
});
