// 右侧文件树接收从系统(资源管理器 / 访达 / 文件管理器)拖进来的文件和文件夹,照 VS Code 资源管理器:
// 落在文件夹行上 = 放进这个文件夹,落在文件行上 = 放进它所在的文件夹,落在空白处 = 放进工作区根目录;
// 悬停在收起的文件夹上一会儿自动展开。复制由 daemon 按本机路径完成(POST /api/files/import),
// 只在桌面版开放。各平台拿到路径的方式不同,三条路共用这里的落点规则
// (docs/web-chat/file-tree-external-drop.md):
//   - Windows 新版 WebView2:树自己收到 drop 事件,记下落点,把 File 交给桌面壳换成路径,
//     路径经 window.__aceFileTreeAcceptFileDrop 回来,凭刚才记下的落点认领(不看悬停);
//   - macOS、Windows 旧版运行时:系统拖放被原生层接走,带着松手坐标交给 macNativeFileDrag.js 的
//     路由,路由按坐标命中这棵树,交给 registerNativeFileTreeDrop 登记的接收函数;
//   - Linux:drop 事件里的 text/uri-list 直接给出 file:// 路径。
import { isDesktopShell } from './desktopShellMode.js';
import { normalizeTreePath } from './fileTreeChangeStatus.js';
import { isPanelWindow } from './panelWindow.js';

// 能接收的树容器带这个属性(值 "true")。
export const FILE_TREE_EXTERNAL_DROP_ATTR = 'data-file-tree-external-drop';
// 每个文件夹行和它展开出来的子项包在一个带这个属性的元素里,值是文件夹的相对路径;
// 「(空目录)」「加载中…」这类提示行据此也算在文件夹里面。
export const FILE_TREE_DROP_DIR_ATTR = 'data-file-tree-drop-dir';
// 悬停在收起的文件夹上多久自动展开(VS Code 同为 500ms)。
export const FILE_TREE_EXTERNAL_DROP_EXPAND_MS = 500;
// dragleave 之后多久才清掉高亮:在相邻两行之间移动时先 leave 后 enter,立即清会闪(VS Code 同为 100ms)。
export const FILE_TREE_EXTERNAL_DROP_LEAVE_MS = 100;
// Windows 上 drop 之后等桌面壳送回路径的时限,与输入框 / 控制台的认领窗口一致。
export const FILE_TREE_EXTERNAL_DROP_CLAIM_MS = 1500;

const TREE_SELECTOR = `[${FILE_TREE_EXTERNAL_DROP_ATTR}="true"]`;
const ROW_SELECTOR = '[data-desktop-file-path]';
const DIR_SELECTOR = `[${FILE_TREE_DROP_DIR_ATTR}]`;

// 只有桌面版主窗口能拿到被拖文件的本机路径:普通浏览器拿不到;拉出去的面板窗口收不到桌面壳
// 送回的路径(它只送给主窗口)。daemon 那边另外要求 desktop_managed,由调用方查 /api/health。
export function fileTreeExternalDropSupported(win = globalThis.window) {
  return isDesktopShell(win) && !isPanelWindow(win);
}

export function treeParentDir(path) {
  const normalized = normalizeTreePath(path);
  const index = normalized.lastIndexOf('/');
  return index > 0 ? normalized.slice(0, index) : '';
}

// element:拖放命中的元素 → { tree, dir, row, folderRow } 或 null(不在可接收的树里)。
// row:直接命中的那一行;folderRow:命中的是文件夹行本身(悬停自动展开只看这种)。
export function fileTreeExternalDropTargetFrom(element) {
  if (!element?.closest) return null;
  if (element.closest('[data-ace-native-overlay]')) return null;
  const tree = element.closest(TREE_SELECTOR);
  if (!tree) return null;
  const row = element.closest(ROW_SELECTOR);
  if (row && tree.contains(row)) {
    const path = normalizeTreePath(row.getAttribute('data-desktop-file-path'));
    const folderRow = row.getAttribute('data-desktop-file-kind') === 'directory';
    return { tree, dir: folderRow ? path : treeParentDir(path), row, folderRow };
  }
  const folder = element.closest(DIR_SELECTOR);
  if (folder && tree.contains(folder)) {
    return { tree, dir: normalizeTreePath(folder.getAttribute(FILE_TREE_DROP_DIR_ATTR)), row: null, folderRow: false };
  }
  return { tree, dir: '', row: null, folderRow: false };
}

// 拖进来的是不是系统里的文件(包括 macOS / Windows 旧版运行时由路由合成的悬停事件,
// 它们带一个空的占位 File)。页面里拖文字、链接、图片(带 text/html)不算:它们没有本机路径。
export function dataTransferHasExternalFiles(dataTransfer) {
  if (!dataTransfer) return false;
  const types = Array.from(dataTransfer.types || []);
  if (types.includes('text/html')) return false;
  if (types.includes('Files')) return true;
  return types.includes('text/uri-list') && /^file:/i.test(safeGetData(dataTransfer, 'text/uri-list'));
}

function safeGetData(dataTransfer, type) {
  try { return String(dataTransfer.getData?.(type) || '').trim(); }
  catch { return ''; }
}

// ── 坐标路由用的接收登记(macOS / Windows 旧版运行时) ──

const nativeReceivers = new WeakMap();

export function registerNativeFileTreeDrop(treeElement, receiver) {
  if (!treeElement) return () => {};
  nativeReceivers.set(treeElement, receiver);
  return () => {
    if (nativeReceivers.get(treeElement) === receiver) nativeReceivers.delete(treeElement);
  };
}

export function nativeFileTreeDropReceiver(treeElement) {
  const receiver = treeElement ? nativeReceivers.get(treeElement) : null;
  return typeof receiver === 'function' ? receiver : null;
}

// ── Windows 新版 WebView2:桌面壳送回路径时不带坐标,由刚 drop 过的那棵树认领 ──

const claimReceivers = new Set();
let installedClaim = null;

// receiver(paths) 返回 true 表示认领。桌面壳先问树:树只凭 drop 时记下的落点认领,
// 认领了就不再交给输入框和控制台(它们凭悬停记录判断,悬停记录可能还没过期)。
export function registerWindowsFileTreeClaim(receiver, win = globalThis.window) {
  if (!win || typeof receiver !== 'function') return () => {};
  claimReceivers.add(receiver);
  if (!installedClaim || win.__aceFileTreeAcceptFileDrop !== installedClaim) {
    installedClaim = (payload) => {
      let paths = payload;
      if (typeof paths === 'string') {
        try { paths = JSON.parse(paths); } catch { return false; }
      }
      if (!Array.isArray(paths) || paths.length === 0) return false;
      for (const claim of Array.from(claimReceivers)) {
        try { if (claim(paths) === true) return true; } catch { /* 下一个 */ }
      }
      return false;
    };
    win.__aceFileTreeAcceptFileDrop = installedClaim;
  }
  return () => {
    claimReceivers.delete(receiver);
    if (claimReceivers.size > 0 || win.__aceFileTreeAcceptFileDrop !== installedClaim) return;
    try { delete win.__aceFileTreeAcceptFileDrop; }
    catch { win.__aceFileTreeAcceptFileDrop = undefined; }
    installedClaim = null;
  };
}

// drop 时记下的落点在时限内、且还没被用过才算数。
export function claimPendingDrop(pending, now = Date.now(), windowMs = FILE_TREE_EXTERNAL_DROP_CLAIM_MS) {
  if (!pending || pending.claimed) return null;
  if (!Number.isFinite(pending.ts) || now - pending.ts > windowMs || now < pending.ts) return null;
  return pending;
}

// ── 结果整理 ──

export const FILE_IMPORT_FAILURE_TEXT = {
  invalid: '路径无效',
  missing: '找不到了',
  into_itself: '不能复制到它自己里面',
  type_mismatch: '同名的一个是文件、一个是文件夹',
  io: '复制失败',
};

// /api/files/import 的 items → 界面要用的几样:打开哪个文件、要报的失败。
export function summarizeFileImport(items) {
  const list = Array.isArray(items) ? items : [];
  const imported = list.filter(item => item?.status === 'imported');
  const failures = list
    .filter(item => item?.status === 'failed' || (item?.status === 'imported' && item.entries_failed > 0))
    .map(item => ({
      name: item.source_name || item.name || '',
      text: item.status === 'imported'
        ? `${item.entries_failed} 个文件没复制成`
        : (FILE_IMPORT_FAILURE_TEXT[item.reason] || FILE_IMPORT_FAILURE_TEXT.io),
    }));
  // 只拖进来一个文件时直接打开它(VS Code 的 explorer.autoOpenDroppedFile 默认行为)。
  const single = list.length === 1 && imported.length === 1 && imported[0].kind === 'file'
    ? imported[0]
    : null;
  return {
    importedCount: imported.length,
    openFile: single?.path ? { path: single.path, name: single.name } : null,
    failures,
  };
}

export function fileImportFailureMessage(failures, limit = 3) {
  const list = Array.isArray(failures) ? failures : [];
  if (list.length === 0) return '';
  const shown = list.slice(0, limit).map(item => `${item.name}:${item.text}`);
  const rest = list.length - shown.length;
  return rest > 0 ? `${shown.join(';')};另有 ${rest} 项` : shown.join(';');
}
