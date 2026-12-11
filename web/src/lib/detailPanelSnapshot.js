// 发消息时附带的「详情面板快照」:发送那一刻右侧详情面板里开着哪些页签、哪个是当前的、
// 用户此刻看不看得到它。随请求的 detail_panel 字段发给 daemon(不放 contexts:那样会关掉
// /技能 展开),由服务端净化、记下,并只在「看得到的页签」变了时给模型加一行
// (src/domain/session/detail_panel_context.hpp);完整列表由 detail_panel_read 工具按需读。

import { PREVIEW_TAB_TYPES, previewAbsolutePath, previewTabHasUnsavedDraft, terminalTabLabel } from './previewTabs.js';
import { panelWindowTabs } from './panelWindow.js';

const MAX_TABS = 24;

function put(entry, key, value) {
  if (typeof value === 'string' ? value.trim() : value != null && value !== false) entry[key] = value;
}

function snapshotTab(tab, pagesById) {
  const entry = {};
  switch (tab?.type) {
    case PREVIEW_TAB_TYPES.FILE:
      entry.kind = 'file';
      put(entry, 'path', tab.path ? previewAbsolutePath({ cwd: tab.cwd, path: tab.path }) : '');
      put(entry, 'root', tab.cwd || '');
      put(entry, 'unsaved', previewTabHasUnsavedDraft(tab));
      break;
    case PREVIEW_TAB_TYPES.SESSION_CHANGES:
    case PREVIEW_TAB_TYPES.GIT_CHANGES:
      entry.kind = 'changes';
      entry.scope = tab.type === PREVIEW_TAB_TYPES.GIT_CHANGES ? 'git' : 'session';
      put(entry, 'root', tab.cwd || '');
      put(entry, 'base', tab.base || '');
      put(entry, 'file', tab.expandedFile || '');
      if (Number.isInteger(tab.fileCount) && tab.fileCount >= 0) entry.file_count = tab.fileCount;
      break;
    case PREVIEW_TAB_TYPES.BROWSER: {
      const page = pagesById.get(tab.pageId);
      entry.kind = 'browser';
      put(entry, 'page_id', tab.pageId || '');
      const location = page?.url || '';
      if (location) {
        try {
          const url = new URL(location);
          if (!['http:', 'https:'].includes(url.protocol)) break;
          entry.url = url.origin + '/';
        } catch { break; }
      }
      const title = (page?.title || tab.title || '').trim();
      // Untitled pages may use their address, or part of it, as their title.
      if (!location.includes(title) && !title.includes('://') &&
          !/^[a-z][a-z\d+.-]*:\S|^\S*[?#]\S+$/i.test(title)) put(entry, 'title', title);
      break;
    }
    case PREVIEW_TAB_TYPES.TERMINAL:
      entry.kind = 'terminal';
      put(entry, 'pty_id', tab.ptyId || '');
      put(entry, 'title', terminalTabLabel(tab.title));
      put(entry, 'exited', tab.exited === true);
      break;
    case PREVIEW_TAB_TYPES.SIMULATOR:
      entry.kind = 'simulator';
      put(entry, 'title', tab.title || '');
      put(entry, 'udid', tab.udid || '');
      break;
    case PREVIEW_TAB_TYPES.BACKGROUND_TASKS:
      entry.kind = 'tasks';
      put(entry, 'task_id', tab.taskId || '');
      break;
    case PREVIEW_TAB_TYPES.SIDE_CHAT:
      entry.kind = 'side_chat';
      break;
    case PREVIEW_TAB_TYPES.NEW_TAB:
      entry.kind = 'new_tab';
      break;
    default:
      return null;
  }
  return entry;
}

// tabs:当前视图的全部页签(面板拉出时也传全部,不是按窗口过滤后的);activeKey:两个
// 窗口共用的当前页签;panelShown:主窗口里的详情面板此刻显示着;panelWindowRole 为
// 'host' 表示面板已拉出成独立窗口,拉过去的页签标 window。
export function detailPanelSnapshot({
  tabs = [],
  activeKey = '',
  panelShown = false,
  panelWindowRole = '',
  panelWindowBrowser = false,
  browserPages = [],
} = {}) {
  const list = Array.isArray(tabs) ? tabs : [];
  const windowKeys = panelWindowRole === 'host'
    ? new Set(panelWindowTabs(list, 'panel', { browser: panelWindowBrowser }).map((tab) => tab.key))
    : new Set();
  const pagesById = new Map((Array.isArray(browserPages) ? browserPages : [])
    .filter((page) => page?.pageId)
    .map((page) => [page.pageId, page]));
  const entries = [];
  let active = -1;
  for (const tab of list) {
    if (entries.length >= MAX_TABS) break;
    const entry = snapshotTab(tab, pagesById);
    if (!entry) continue;
    if (windowKeys.has(tab.key)) entry.window = true;
    if (tab.key && tab.key === activeKey) active = entries.length;
    entries.push(entry);
  }
  const activeEntry = active >= 0 ? entries[active] : null;
  return {
    panel: panelWindowRole === 'host' ? 'window' : (panelShown ? 'shown' : 'hidden'),
    active,
    visible: !!activeEntry && (activeEntry.window === true || panelShown === true),
    tabs: entries,
  };
}

// 给要发出的请求体带上快照;已经带了(或没有快照)就原样返回。
export function withDetailPanelSnapshot(payload, snapshot) {
  if (!snapshot || !payload || typeof payload !== 'object' || Array.isArray(payload)) return payload;
  if (Object.prototype.hasOwnProperty.call(payload, 'detail_panel')) return payload;
  return { ...payload, detail_panel: snapshot };
}
