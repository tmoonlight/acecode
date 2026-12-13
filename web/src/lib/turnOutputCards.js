// 回合末尾的文件卡片(仿 Codex 桌面版回复末尾的 resource-card):一轮做完后,把这一轮
// 交付的 Office / PDF 文件画成卡片,点整张卡在右侧预览打开。
//
// 每张卡片都要有本轮对同一路径的写入记录。新建、覆写和命令产物直接展示,
// 普通编辑仅在最终回复或 task_complete 总结里有链接时展示。只引用旧文件不出卡片。
// 只看会话记录里已有的数据,不发请求;文件后来被删,点开时预览显示失效页。
//
// 卡片不进 transcript 条目(会打乱「下一步」框和 footer 归属),由 ChatView 按回合
// 挂在下一条用户消息之前 / 末尾,与「已修改 N 个文件」同一个位置。
//
// 画成卡片的文件不再列进「已修改 N 个文件」(changesWithoutOutputCards)。

import { extractLocalFileLinks } from './markdown.js';
import { extensionForPath, filePreviewKind } from './filePreviewKind.js';
import { fileLinkName, resolveFileLinkAbsolutePath } from './fileLinkContextMenu.js';
import { isTaskCompleteTool, taskCompleteSummaryMarkdownText } from './transcriptProjection.js';
import { changeSetSignature, summarizeChangeGroups } from './sessionChanges.js';
import { turnFileOpenPath } from './turnFileList.js';

// 只有这几种画卡片:都有专门的预览(幻灯片 / 文档 / 表格 / PDF)。md / txt / html / csv
// 这类文件改动已经在「已修改 N 个文件」里,再画一遍会重复。要加格式只改这一处。
export const OUTPUT_CARD_EXTENSIONS = Object.freeze(['pptx', 'docx', 'xlsx', 'xlsm', 'pdf']);
const CARD_EXTENSIONS = new Set(OUTPUT_CARD_EXTENSIONS);

const TYPE_LABELS = {
  presentation: 'PowerPoint',
  word: 'Word',
  spreadsheet: 'Excel',
  pdf: 'PDF',
};

// 收起时显示的张数;更多的折在「展开查看剩余 N 个文件」后面。
export const OUTPUT_CARDS_COLLAPSED_LIMIT = 4;

const CREATED_VERBS = new Set(['created', 'wrote']);

// 流式输出时 items 每个 tick 都在变,这里会对每一轮的正文重新取链接。先用便宜的字符串
// 判断挡掉不可能有卡片的正文,解析结果按正文缓存,长会话里不重复解析 Markdown。
const LINK_HINT = new RegExp(`\\.(?:${OUTPUT_CARD_EXTENSIONS.join('|')})\\b`, 'i');
const LINK_CACHE_LIMIT = 200;
const linkCache = new Map();

export function mayContainOutputLink(text) {
  const value = String(text || '');
  return value.includes('](') && LINK_HINT.test(value);
}

export function outputLinksInText(text, extract = extractLocalFileLinks) {
  if (!mayContainOutputLink(text)) return [];
  const value = String(text);
  if (linkCache.has(value)) return linkCache.get(value);
  const links = extract(value);
  if (linkCache.size >= LINK_CACHE_LIMIT) linkCache.delete(linkCache.keys().next().value);
  linkCache.set(value, links);
  return links;
}

export function outputCardTypeLabel(path) {
  return TYPE_LABELS[filePreviewKind(path)] || '';
}

export function isOutputCardPath(path) {
  const ext = extensionForPath(path);
  // ~$ 开头的是 Office 打开文档时留下的锁文件,不是产物。
  if (fileLinkName(path).startsWith('~$')) return false;
  return CARD_EXTENSIONS.has(ext) && !!outputCardTypeLabel(path);
}

function unified(path) {
  return String(path || '').replace(/\\/g, '/');
}

// 去重键:绝对路径、正斜杠;Windows 路径大小写不敏感。还原不出绝对路径(相对路径
// 又没有工作目录)时退回原样的相对路径。
export function outputCardKey(cwd, path) {
  const absolute = resolveFileLinkAbsolutePath(cwd, path);
  const key = unified(absolute || path).replace(/\/+$/, '');
  return /^[A-Za-z]:\//.test(key) || key.startsWith('//') ? key.toLowerCase() : key;
}

// 会话的临时目录(.acecode/tmp 等)里的文件不算交付物。worktree 会话的工作目录本身
// 就在 .acecode/worktrees 下面,所以只看工作目录以下那一段。
function insideAceCodeDir(cwd, key) {
  const base = outputCardKey('', cwd);
  let rest = key;
  if (base && (key === base || key.startsWith(`${base}/`))) rest = key.slice(base.length);
  return rest.split('/').some((segment) => segment.toLowerCase() === '.acecode');
}

function toolOf(item) {
  return item?.kind === 'tool' && item.tool && typeof item.tool === 'object' ? item.tool : null;
}

function toolName(tool) {
  return String(tool?.tool || tool?.name || '').trim().toLowerCase();
}

function stringList(value) {
  return Array.isArray(value) ? value.filter((entry) => typeof entry === 'string' && entry.trim()) : [];
}

// 编辑已有文件通常只进变更列表。分开记录,等回合结束时再与回复里的链接匹配。
function collectToolPaths(turn, item) {
  const tool = toolOf(item);
  if (!tool || tool.isDone === false) return;
  const metadata = tool.metadata && typeof tool.metadata === 'object' ? tool.metadata : {};
  // bash 命令结束后探测到的文件:命令失败也算(与会话产物一致)。
  turn.toolPaths.push(...stringList(metadata.output_files));
  if (tool.success === false) return;
  const verb = String(tool.summary?.verb || '').trim().toLowerCase();
  const object = String(tool.summary?.object || '').trim();
  if (CREATED_VERBS.has(verb) && object) turn.toolPaths.push(object);
  if (verb === 'edited' && object) turn.editedPaths.push(object);
  if (toolName(tool) === 'apply_patch' && Array.isArray(metadata.files)) {
    for (const file of metadata.files) {
      if (typeof file?.path !== 'string') continue;
      if (file.type === 'add') turn.toolPaths.push(file.path);
      if (file.type === 'update' || file.type === 'move') turn.editedPaths.push(file.path);
    }
  }
}

function replyText(item) {
  if (item?.kind === 'msg' && item.role === 'assistant') return String(item.content || '');
  if (isTaskCompleteTool(item)) return taskCompleteSummaryMarkdownText(item);
  return '';
}

function makeTurn(userItem) {
  return {
    userItemId: userItem?.id || '',
    userMessageId: userItem?.messageId || '',
    lastAssistantText: '',
    summaryTexts: [],
    toolPaths: [],
    editedPaths: [],
  };
}

function finishTurn(turn, cwd) {
  const written = new Set([...turn.toolPaths, ...turn.editedPaths]
    .filter(isOutputCardPath)
    .map((path) => outputCardKey(cwd, path)));
  if (!written.size) return null;
  const files = [];
  const add = (path) => {
    const raw = String(path || '').trim();
    const key = outputCardKey(cwd, raw);
    // 链接只能取走本轮写过的文件,同一路径只取一次。
    if (!written.delete(key) || insideAceCodeDir(cwd, key)) return;
    const absolute = resolveFileLinkAbsolutePath(cwd, raw);
    const openPath = absolute || raw;
    files.push({
      key,
      path: openPath,
      name: fileLinkName(openPath) || raw,
      typeLabel: outputCardTypeLabel(raw),
    });
  };
  // 回复里写出来的文件排前面(模型挑出来交给用户的),其余工具产物按出现顺序接在后面。
  for (const text of [turn.lastAssistantText, ...turn.summaryTexts]) {
    for (const path of outputLinksInText(text)) add(path);
  }
  for (const path of turn.toolPaths) add(path);
  if (files.length === 0) return null;
  return {
    key: `${turn.userItemId || 'head'}:${files.map((file) => file.key).join('|')}`,
    userItemId: turn.userItemId,
    userMessageId: turn.userMessageId,
    files,
  };
}

// items:原始 transcript 条目(不是折叠投影后的,工具行在投影里会被收起)。回合按
// 用户消息切分,与 collectTurnChangeSetsFromItems 相同,ChatView 用同一套锚点摆放。
// skipOpenTurn:最后一轮还在进行(busy)时不算它,反正末尾那组要等回合结束才画。
export function collectTurnOutputCards(items, { cwd = '', skipOpenTurn = false } = {}) {
  if (!Array.isArray(items) || items.length === 0) return [];
  const sets = [];
  let turn = makeTurn(null);
  const flush = () => {
    const set = finishTurn(turn, cwd);
    if (set) sets.push(set);
  };
  for (const item of items) {
    if (item?.kind === 'msg' && item.role === 'user') {
      flush();
      turn = makeTurn(item);
      continue;
    }
    if (item?.kind === 'msg' && item.role === 'assistant') {
      const text = replyText(item);
      if (text.trim()) turn.lastAssistantText = text;
      continue;
    }
    if (isTaskCompleteTool(item)) {
      const text = replyText(item);
      if (text.trim()) turn.summaryTexts.push(text);
      continue;
    }
    collectToolPaths(turn, item);
  }
  if (!skipOpenTurn) flush();
  return sets;
}

// 同一轮里,画成卡片的文件从「已修改 N 个文件」里去掉;去完为空返回 null,列表整行不画。
//
// Codex 的规则(webview.asar 的 fsCW 模块 `df`,2026-12-12 在 26.1209.2770.0 核对):本轮
// 编辑过的文件全都有结束卡片时,整张改动卡片不画。Codex 的改动卡片只收 apply_patch 的
// 文件变更,它的 Office 文件靠脚本生成,本来就不在改动卡片里。ACECode 的 Office 文件多由
// 文件工具新建(pptx_edit 的 create、file_write),写之前登记了检查点,会进回合净差异,
// 也就进了「已修改」列表。只照搬「全部覆盖才隐藏」的话,一轮里既改代码又新建 PPT 时,
// PPT 会在卡片和列表里各出现一次。所以这里按文件去掉,全部覆盖时结果与 Codex 相同。
// changes:collectTurnChangeSetsFromItems 的一组;outputs:collectTurnOutputCards 的同一轮。
export function changesWithoutOutputCards(changes, outputs, cwd = '') {
  if (!changes) return null;
  const keys = new Set((outputs?.files || []).map((file) => file.key).filter(Boolean));
  const groups = Array.isArray(changes.groups) ? changes.groups : [];
  if (keys.size === 0) return changes;
  const kept = groups.filter((group) => {
    const file = typeof group?.file === 'string' ? group.file : '';
    return !file || !keys.has(outputCardKey(cwd, turnFileOpenPath(file, cwd)));
  });
  if (kept.length === groups.length) return changes;
  if (kept.length === 0) return null;
  const next = { ...changes, groups: kept, summary: summarizeChangeGroups(kept) };
  next.key = changeSetSignature(next);
  return next;
}

export function splitOutputCards(files, expanded, limit = OUTPUT_CARDS_COLLAPSED_LIMIT) {
  const list = Array.isArray(files) ? files : [];
  const collapsible = list.length > limit;
  const visible = collapsible && !expanded ? list.slice(0, limit) : list;
  return { visible, hiddenCount: list.length - visible.length, collapsible };
}
