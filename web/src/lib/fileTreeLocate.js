import { normalizeTreePath, normalizeWorkspaceRelativePath } from './fileTreeChangeStatus.js';
import { fileBreadcrumbs } from './fileBreadcrumbs.js';

// Preview cwd may be an external file's parent; only the actual workspace
// decides whether revealing it may change the file list.
export function previewFileLocatePlan({ workspaceCwd = '', cwd = workspaceCwd, path = '' } = {}) {
  const location = fileBreadcrumbs({ workspaceCwd, cwd, path });
  return location ? fileTreeLocatePlan(location.relativePath) : null;
}

export function pathAncestors(path) {
  const parts = normalizeTreePath(path).split('/').filter(Boolean);
  const result = [];
  for (let i = 1; i < parts.length; i += 1) {
    result.push(parts.slice(0, i).join('/'));
  }
  return result;
}

// 把聊天里的文件/目录链接收成文件树可消费的定位计划:
// selectedPath 是 cwd 相对路径;expandedDirs 含祖先,目录再带上自身以便展开子项。
export function fileTreeLocatePlan(path, cwd = '', { includeSelf = false } = {}) {
  const selectedPath = normalizeWorkspaceRelativePath(path, cwd);
  if (!selectedPath) return null;
  const expandedDirs = pathAncestors(selectedPath);
  if (includeSelf) expandedDirs.push(selectedPath);
  return { selectedPath, expandedDirs };
}

// 定位时必须重新列出的目录:根目录加计划里要展开的每一级。目录列表有缓存,父目录
// 列出之后才新建的子目录不在缓存里(展开过又收起、全部折叠、在别处新建),不重拉就停在那一层。
export function fileTreeLocateReloadPaths(plan) {
  if (!plan) return [];
  return [...new Set(['', ...(plan.expandedDirs || []).map(normalizeTreePath).filter(Boolean)])];
}

// 文件树默认不列 `.` 开头的项和 build / dist / node_modules 这类目录。用户明确定位到其中的
// 文件时,只露出通往目标的那一条:记下目标路径,之后每次列目录都按它补上缺的那一项,
// 刷新后也还在。只留最近的几个。
export const FILE_TREE_REVEAL_TARGET_LIMIT = 20;

export function addFileTreeRevealTarget(targets, path, limit = FILE_TREE_REVEAL_TARGET_LIMIT) {
  const list = Array.isArray(targets) ? targets : [];
  const target = normalizeTreePath(path);
  if (!target || list[list.length - 1] === target) return list;
  const next = list.filter((item) => item !== target);
  next.push(target);
  return next.length > limit ? next.slice(next.length - limit) : next;
}

// dirPath 的子项里,位于某个定位目标路径上、但这次普通列表里没有的那些(cwd 相对路径)。
export function missingRevealChildren(dirPath, entries, targets) {
  const dir = normalizeTreePath(dirPath);
  const present = new Set((Array.isArray(entries) ? entries : []).map((entry) => normalizeTreePath(entry?.path)));
  const missing = [];
  for (const raw of Array.isArray(targets) ? targets : []) {
    const target = normalizeTreePath(raw);
    if (!target || target === dir || (dir && !target.startsWith(`${dir}/`))) continue;
    const name = (dir ? target.slice(dir.length + 1) : target).split('/')[0];
    const child = dir ? `${dir}/${name}` : name;
    if (!present.has(child) && !missing.includes(child)) missing.push(child);
  }
  return missing;
}

// 完整列表里也没有的子项(已删除、或是服务端不列的目录联接):经过它的目标不再记着,
// 免得之后每次列这个目录都多发一次请求。
export function pruneFileTreeRevealTargets(targets, goneChildPaths) {
  const list = Array.isArray(targets) ? targets : [];
  const gone = (Array.isArray(goneChildPaths) ? goneChildPaths : []).map(normalizeTreePath).filter(Boolean);
  if (!gone.length) return list;
  const next = list.filter((raw) => {
    const target = normalizeTreePath(raw);
    return !gone.some((child) => target === child || target.startsWith(`${child}/`));
  });
  return next.length === list.length ? list : next;
}

// 从带隐藏项的完整列表里只取 childPaths 这几项并进普通列表;顺序沿用服务端的排序。
// 两次请求之间出现、只在普通列表里的项接在最后,不丢。
export function mergeRevealedEntries(entries, fullEntries, childPaths) {
  const normal = Array.isArray(entries) ? entries : [];
  const wanted = new Set((Array.isArray(childPaths) ? childPaths : []).map(normalizeTreePath));
  if (!wanted.size || !Array.isArray(fullEntries)) return normal;
  const keyOf = (entry) => normalizeTreePath(entry?.path);
  const normalPaths = new Set(normal.map(keyOf));
  const extras = fullEntries.filter((entry) => wanted.has(keyOf(entry)) && !normalPaths.has(keyOf(entry)));
  if (!extras.length) return normal;
  const keep = new Set([...normalPaths, ...extras.map(keyOf)]);
  const merged = fullEntries.filter((entry) => keep.has(keyOf(entry)));
  const mergedPaths = new Set(merged.map(keyOf));
  for (const entry of normal) if (!mergedPaths.has(keyOf(entry))) merged.push(entry);
  return merged;
}
