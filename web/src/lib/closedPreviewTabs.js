// 详情面板「最近关闭的页签」:像浏览器的 Ctrl+Shift+T 那样把关掉的页签重新打开。
//
// 队列存在页签状态里(previews.closedTabsByView[视图键],旧的在前),所以和页签一样跟着
// 会话工作台落盘、在两个窗口之间同步、新建页移交给新会话时一起带走。只有用户自己关掉的
// 页签才记(ChatView 的 performPreviewClose);停靠 / 弹出侧边聊天、原生页面对账、空白页签
// 被卡片接替这些程序内部的关闭不记。
//
// 一个页签一条记录:一次关掉多个(全部关闭 / 关闭其它 / 关闭右侧)就压进多条,每按一次
// 重新打开一个,当时正在看的那个排在最后、最先回来。
//
// 体积:整个会话工作台是 sessionStorage 里的一个键,写超额会被静默吞掉,之后所有工作台
// 状态都不再落盘。所以记录按类型白名单新建,绝不带页签对象本身(文件页签的 edit 是整份
// 文件文本,浏览器页签的 favicon 允许 256 KiB 的 data URL);路径、网址太长的不记(截断了
// 也打不开);每个视图最多 CLOSED_PREVIEW_TABS_PER_VIEW 条,整个窗口最多
// CLOSED_PREVIEW_TABS_TOTAL 条(工作台记录不会随会话关闭收缩,窗口常常一开几天)。
// 单条记录序列化后不超过 CLOSED_PREVIEW_TAB_MAX_CHARS 个字符,整个窗口的队列因此有上限。

import {
  PREVIEW_TAB_TYPES,
  activePreviewTab,
  previewViewKey,
  terminalTabLabel,
  visiblePreviewTabs,
} from './previewTabs.js';

export const CLOSED_PREVIEW_TABS_PER_VIEW = 20;
export const CLOSED_PREVIEW_TABS_TOTAL = 100;
const MAX_TITLE = 200;
const MAX_PATH = 1024;
const MAX_URL = 2048;
const MAX_ID = 256;
// 单条记录序列化后的上限(两个路径字段 + 标题 + 短字段和 JSON 外壳都放得下;转义撑大超出的不记)。
export const CLOSED_PREVIEW_TAB_MAX_CHARS = 4096;

function text(value) {
  return value == null ? '' : String(value);
}

// 必须原样保留才能打开的字段:超长返回 null,整条不记。
function exact(value, max) {
  const value_ = text(value);
  return value_.length > max ? null : value_;
}

// 只用来显示的字段:超长截掉。
function display(value, max = MAX_TITLE) {
  const value_ = text(value).trim();
  return value_.length > max ? value_.slice(0, max) : value_;
}

function count(value) {
  const number = Number(value);
  return Number.isFinite(number) && number > 0 ? Math.floor(number) : 0;
}

function baseName(path) {
  const parts = text(path).split('/').filter(Boolean);
  return parts[parts.length - 1] || '';
}

// 只记能在内嵌浏览器里重新打开的网址;空白页(about:blank)、data:、内部页都不记。
function restorableUrl(url) {
  const value = text(url).trim();
  if (!value || value.length > MAX_URL) return '';
  return /^(?:https?|file):\/\/./i.test(value) ? value : '';
}

// 从一个页签做出一条记录;不该记(空白页签、空白浏览器页)或记不下(路径太长)返回 null。
// url:浏览器页签当前的网址(页签对象上没有,由调用方从浏览器页面登记表取)。
export function closedPreviewTabRecord(tab, { index = 0, url = '' } = {}) {
  if (!tab || typeof tab !== 'object') return null;
  const base = { type: tab.type, index: count(index) };
  switch (tab.type) {
    case PREVIEW_TAB_TYPES.FILE: {
      const cwd = exact(tab.cwd, MAX_PATH);
      const path = exact(tab.path, MAX_PATH);
      if (cwd == null || path == null) return null;
      const line = count(tab.line);
      return { ...base, cwd, path, ...(line ? { line } : {}) };
    }
    case PREVIEW_TAB_TYPES.SESSION_CHANGES: {
      const turnUserMessageId = exact(tab.turnUserMessageId, MAX_ID);
      if (turnUserMessageId == null) return null;
      return {
        ...base,
        turnUserMessageId,
        expandedFile: exact(tab.expandedFile, MAX_PATH) ?? '',
        fileCount: count(tab.fileCount),
      };
    }
    case PREVIEW_TAB_TYPES.GIT_CHANGES: {
      const cwd = exact(tab.cwd, MAX_PATH);
      const gitBase = exact(tab.base, MAX_ID);
      if (cwd == null || gitBase == null) return null;
      return {
        ...base,
        cwd,
        base: gitBase,
        expandedFile: exact(tab.expandedFile, MAX_PATH) ?? '',
        fileCount: count(tab.fileCount),
      };
    }
    case PREVIEW_TAB_TYPES.BACKGROUND_TASKS: {
      const taskId = exact(tab.taskId, MAX_ID);
      return taskId == null ? null : { ...base, taskId };
    }
    case PREVIEW_TAB_TYPES.BROWSER: {
      const address = restorableUrl(url);
      return address ? { ...base, url: address, title: display(tab.title) } : null;
    }
    case PREVIEW_TAB_TYPES.SIMULATOR: {
      const udid = exact(tab.udid, MAX_ID);
      return udid == null ? null : { ...base, udid, title: display(tab.title) };
    }
    case PREVIEW_TAB_TYPES.TERMINAL: {
      const shellId = exact(tab.shellId, MAX_ID);
      return shellId == null ? null : { ...base, shellId, title: display(tab.title) };
    }
    case PREVIEW_TAB_TYPES.SIDE_CHAT:
      return base;
    default:
      return null;
  }
}

// 同一个东西只留最新的一条:「文件」「变更」「后台任务」「侧边聊天」每个视图只有一个页签,
// 反复开关会塞满队列,恢复时还会一直撞到已经开着的那个。浏览器和终端每次都是新的,不去重。
function identity(record) {
  switch (record?.type) {
    case PREVIEW_TAB_TYPES.FILE: return `file:${record.cwd}\n${record.path}`;
    case PREVIEW_TAB_TYPES.SESSION_CHANGES:
    case PREVIEW_TAB_TYPES.GIT_CHANGES: return 'changes';
    case PREVIEW_TAB_TYPES.BACKGROUND_TASKS: return 'background-tasks';
    case PREVIEW_TAB_TYPES.SIDE_CHAT: return 'side-chat';
    case PREVIEW_TAB_TYPES.SIMULATOR: return `ios-simulator:${record.udid}`;
    default: return '';
  }
}

export function closedPreviewTabs(state, context = {}) {
  const stored = state?.closedTabsByView?.[previewViewKey(context)];
  return Array.isArray(stored) ? stored : [];
}

function withClosedTabs(source, context, records) {
  const view = previewViewKey(context);
  const next = { ...(source.closedTabsByView || {}) };
  if (records.length > 0) next[view] = records;
  else delete next[view];
  return { ...source, closedTabsByView: next };
}

// 关页签之后把它们记进队列。before 是关闭前的状态(页签对象、位置、当前页签都从它取),
// state 是关闭后的状态。browserUrl(pageId) 返回浏览器页当前的网址。
export function rememberClosedPreviewTabs(state, {
  scopeKey = '',
  sessionId = '',
  before = null,
  tabKeys = [],
  now = Date.now(),
  browserUrl = () => '',
} = {}) {
  const source = state && typeof state === 'object' ? state : {};
  const context = { scopeKey, sessionId };
  const visible = visiblePreviewTabs(before || source, context);
  const activeKey = activePreviewTab(before || source, context)?.key || '';
  const keys = new Set(Array.isArray(tabKeys) ? tabKeys : []);
  const closing = visible.filter((tab) => keys.has(tab.key));
  // 当时正在看的那个最后压进去,第一次重新打开就是它。
  closing.sort((a, b) => (a.key === activeKey) - (b.key === activeKey));
  let seq = count(source.closedTabSeq);
  const fresh = [];
  for (const tab of closing) {
    const record = closedPreviewTabRecord(tab, {
      index: visible.indexOf(tab),
      url: tab.type === PREVIEW_TAB_TYPES.BROWSER ? browserUrl(tab.pageId) : '',
    });
    if (!record) continue;
    const full = { ...record, id: `${Number(now).toString(36)}-${seq + 1}`, closedAt: Number(now) || 0 };
    if (JSON.stringify(full).length > CLOSED_PREVIEW_TAB_MAX_CHARS) continue;
    seq += 1;
    fresh.push(full);
  }
  if (fresh.length === 0) return source;
  const replaced = new Set(fresh.map(identity).filter(Boolean));
  const kept = closedPreviewTabs(source, context).filter((record) => !replaced.has(identity(record)));
  const records = [...kept, ...fresh].slice(-CLOSED_PREVIEW_TABS_PER_VIEW);
  return { ...withClosedTabs(source, context, records), closedTabSeq: seq };
}

export function lastClosedPreviewTab(state, context = {}) {
  const records = closedPreviewTabs(state, context);
  return records[records.length - 1] || null;
}

export function forgetClosedPreviewTab(state, context = {}, id = '') {
  const source = state && typeof state === 'object' ? state : {};
  const records = closedPreviewTabs(source, context);
  if (!id || !records.some((record) => record.id === id)) return source;
  return withClosedTabs(source, context, records.filter((record) => record.id !== id));
}

// 记录对应的页签已经开着了(恢复它看不到任何变化):跳过它,接着恢复下一条。
// 「文件」页签只有一个,开着别的文件时恢复 = 在里面换回这个文件,不算已经开着。
export function closedPreviewTabIsOpen(state, context = {}, record = null) {
  if (!record) return false;
  const visible = visiblePreviewTabs(state, context);
  switch (record.type) {
    case PREVIEW_TAB_TYPES.FILE:
      return visible.some((tab) => tab.type === PREVIEW_TAB_TYPES.FILE
        && text(tab.path) === record.path && text(tab.cwd) === record.cwd);
    case PREVIEW_TAB_TYPES.SESSION_CHANGES:
    case PREVIEW_TAB_TYPES.GIT_CHANGES:
    case PREVIEW_TAB_TYPES.BACKGROUND_TASKS:
    case PREVIEW_TAB_TYPES.SIDE_CHAT:
      return visible.some((tab) => tab.type === record.type);
    case PREVIEW_TAB_TYPES.SIMULATOR:
      return visible.some((tab) => tab.type === record.type && text(tab.udid) === record.udid);
    default:
      return false;
  }
}

// 重新打开的页签放回原来的位置(超出就放最后)。
export function placePreviewTabAt(state, context = {}, key = '', index = 0) {
  const source = state && typeof state === 'object' ? state : {};
  const keys = visiblePreviewTabs(source, context).map((tab) => tab.key);
  const from = keys.indexOf(key);
  if (from < 0) return source;
  const rest = keys.filter((item) => item !== key);
  const to = Math.min(count(index), rest.length);
  if (to === from) return source;
  const order = [...rest.slice(0, to), key, ...rest.slice(to)];
  return {
    ...source,
    tabOrderByView: { ...(source.tabOrderByView || {}), [previewViewKey(context)]: order },
  };
}

// 整个窗口的上限:entries 是 sessionWorkbench.entries('previews')([身份, 页签状态] 列表)。
// 返回每个身份要丢掉的记录 id(最旧的先丢);没超出返回空 Map。
export function closedPreviewTabsOverflow(entries = [], max = CLOSED_PREVIEW_TABS_TOTAL) {
  const all = [];
  for (const [owner, state] of Array.isArray(entries) ? entries : []) {
    for (const records of Object.values(state?.closedTabsByView || {})) {
      if (!Array.isArray(records)) continue;
      records.forEach((record, position) => all.push({ owner, record, position }));
    }
  }
  const drop = new Map();
  if (all.length <= max) return drop;
  all.sort((a, b) => (count(a.record?.closedAt) - count(b.record?.closedAt)) || (a.position - b.position));
  for (const { owner, record } of all.slice(0, all.length - max)) {
    if (!drop.has(owner)) drop.set(owner, new Set());
    drop.get(owner).add(record?.id);
  }
  return drop;
}

export function dropClosedPreviewTabs(state, ids) {
  const source = state && typeof state === 'object' ? state : {};
  if (!(ids instanceof Set) || ids.size === 0 || !source.closedTabsByView) return source;
  let changed = false;
  const next = {};
  for (const [view, records] of Object.entries(source.closedTabsByView)) {
    if (!Array.isArray(records)) continue;
    const kept = records.filter((record) => !ids.has(record?.id));
    if (kept.length !== records.length) changed = true;
    if (kept.length > 0) next[view] = kept;
  }
  return changed ? { ...source, closedTabsByView: next } : source;
}

// 新标签页「最近关闭」里每一行的名字。
export function closedPreviewTabLabel(record) {
  switch (record?.type) {
    case PREVIEW_TAB_TYPES.FILE: return baseName(record.path) || '文件';
    case PREVIEW_TAB_TYPES.SESSION_CHANGES: return '会话变更';
    case PREVIEW_TAB_TYPES.GIT_CHANGES: return '变更';
    case PREVIEW_TAB_TYPES.BACKGROUND_TASKS: return '后台任务';
    case PREVIEW_TAB_TYPES.SIDE_CHAT: return '侧边聊天';
    case PREVIEW_TAB_TYPES.TERMINAL: return terminalTabLabel(record.title) || '终端';
    case PREVIEW_TAB_TYPES.BROWSER: return record.title || record.url || '';
    case PREVIEW_TAB_TYPES.SIMULATOR: return record.title || 'iOS 模拟器';
    default: return '';
  }
}
