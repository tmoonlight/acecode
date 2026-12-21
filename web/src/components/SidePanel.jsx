// 详情面板页签里的列表(右侧那一栏)。它不再是独立的面板,而是跟着当前页签走:
//   - 「文件」页签: lazy 加载的文件树,点文件在当前页签切换,已打开的文件直接激活
//   - 「变更」页签: 变更文件列表(Git 仓库是 git 级视图,否则是会话内 tool_end.hunks 的聚合;
//     按回合打开的变更页签只列那一回合的文件),点文件在左边的详情里定位到它
// 其它类型的页签没有列表。显示哪一种由 mode 决定,见 PreviewDetailsPanel。
// bash/shell 直接改文件但没有结构化 hunks 时不会进入会话变更列表,空态文案会明示。
//
// 展开项、目录缓存与滚动位置按会话保存(sessionWorkbench),同 cwd 的会话也独立恢复;
// 组件随页签切换卸载再挂载不丢状态。卸载期间错过的文件树刷新在下次挂载时补上。

import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import { createPortal } from 'react-dom';
import { ApiError, createApi } from '../lib/api.js';
import { aggregateHunksFromMessages, summarizeChangeGroups } from '../lib/sessionChanges.js';
import {
  CHANGE_LIST_VIEW_FLAT,
  CHANGE_LIST_VIEW_TREE,
  DEFAULT_CHANGE_LIST_VIEW_BY_CWD,
  changeListViewForCwd,
  updateChangeListViewForCwd,
} from '../lib/changeFileTree.js';
import {
  containingWorkspacePath,
  DESKTOP_CONTEXT_ACTION_EVENT,
  DESKTOP_CONTEXT_ACTIONS,
  joinWorkspacePath,
} from '../lib/desktopContextMenu.js';
import {
  addFileTreeRevealTarget,
  fileTreeLocatePlan,
  fileTreeLocateReloadPaths,
  mergeRevealedEntries,
  missingRevealChildren,
  pruneFileTreeRevealTargets,
} from '../lib/fileTreeLocate.js';
import {
  buildReviewStatusMap,
  entriesWithReviewStatuses,
  fileChangeStatusTitle,
  normalizeTreePath,
  statusForTreeEntry,
} from '../lib/fileTreeChangeStatus.js';
import {
  beginFileTreeDirectoryRequest,
  fileTreeDirectoryRequestKey,
  fileTreeReloadPaths,
  finishFileTreeDirectoryRequest,
  reconcileFileTreeDirectory,
} from '../lib/fileTreeRefresh.js';
import { toggleFileTreeDirectories } from '../lib/fileTreeSelection.js';
import { FILE_TREE_SELECTION_DELEGATE, useFileTreeSelection } from '../lib/useFileTreeSelection.js';
import { fileTreeExternalDropSupported } from '../lib/fileTreeExternalDrop.js';
import { useFileTreeExternalDrop } from '../lib/useFileTreeExternalDrop.js';
import { clsx } from '../lib/format.js';
import { FileTypeIcon, VsIcon } from './Icon.jsx';
import { ChangeCompactList } from './ChangeReview.jsx';
import { openFileTreeBatchMenu } from './fileTreeBatchMenu.js';
import { FileTreeImportConflictDialog } from './FileTreeImportConflictDialog.jsx';
import { GitChangesPanel } from './GitChangesPanel.jsx';
import { GIT_STATE_CHANGED_EVENT } from '../lib/gitSessionPill.js';
import { gitInfoCache } from '../lib/gitInfoCache.js';
import { useWorkbenchState } from '../lib/useWorkbenchState.js';
import { useWorkbenchScroll } from '../lib/useWorkbenchScroll.js';
import { sessionWorkbench } from '../lib/sessionWorkbench.js';

const CHANGE_VIEW_OPTIONS = [
  { key: CHANGE_LIST_VIEW_FLAT, label: '扁平列表', icon: 'list' },
  { key: CHANGE_LIST_VIEW_TREE, label: '树状目录', icon: 'folder' },
];

// 切 cwd / 没有 cwd 时给 FileTree 传一个稳定的空 Map / Set,避免每次渲染
// 都 new 一份导致 useEffect deps 抖动 / 子组件 useCallback 失效。
const EMPTY_TREE_CACHE    = new Map();
const EMPTY_EXPANDED_DIRS = new Set();
const EMPTY_REVIEW_STATUS = new Map();
const EMPTY_REVEAL_TARGETS = [];

function treeParentPath(path) {
  const normalized = normalizeTreePath(path);
  const idx = normalized.lastIndexOf('/');
  return idx < 0 ? '' : normalized.slice(0, idx);
}

function isPathWithinTreeBranch(path, parentPath) {
  const normalized = normalizeTreePath(path);
  const parent = normalizeTreePath(parentPath);
  if (!normalized) return false;
  if (!parent) return false;
  return normalized === parent || normalized.startsWith(`${parent}/`);
}

function TreeIndent({ depth, activeGuideIndex = -1 }) {
  const count = Math.max(0, Number(depth) || 0);
  if (count === 0) return null;
  return (
    <span className="ace-file-tree-indent" aria-hidden="true">
      {Array.from({ length: count }, (_, index) => (
        <span
          key={index}
          className={clsx(
            'ace-file-tree-guide',
            index === activeGuideIndex && 'ace-file-tree-guide-active',
          )}
        />
      ))}
    </span>
  );
}

function TreeArrowIcon({ open }) {
  return (
    <VsIcon
      name={open ? 'expandDown' : 'expandRight'}
      size={14}
      className="ace-file-tree-arrow"
    />
  );
}

// ────────────────────────────────────────────────────────────
// 文件 tab — lazy 文件树
// ────────────────────────────────────────────────────────────
// treeCache / expandedDirs 由父组件按 cwd-key 维护(见 SidePanel 主组件),
// 这样 tab 切换 / session 切换都能保留同一 cwd 的缓存,而 cwd 切换时直接读不到
// 不会有任何"清缓存"的并发写者 — 之前父子两边各写一次 treeCache 的 child-first
// effect 竞争(loadDir('') 守卫读到旧 treeCache 直接 bail,父级 setTreeCache(new Map())
// 又跑得更晚把刚拉的根清掉)在这个数据结构下不复存在。
function FileTree({ owner, api, cwd, treeCache, setTreeCache, expandedDirs, setExpandedDirs,
                    selectedPath, selectedPathRevision = 0, highlightPath = '', visible = true,
                    locateRequest = null, revealTargets = EMPTY_REVEAL_TARGETS, setRevealTargets,
                    onPickFile, onRefreshTree, refreshToken, reviewStatusByPath }) {
  const [loading, setLoading] = useState(new Set()); // cwd/path request key 集合
  const [errors, setErrors]   = useState(new Map()); // cwd/path request key → 错误文案
  const treeRef = useRef(null);
  const highlightedRowRef = useRef(null);
  useEffect(() => () => {
    highlightedRowRef.current?.classList.remove('ace-file-locate-highlight');
  }, []);
  useWorkbenchScroll(owner, `treeScroll:${cwd}`, treeRef, treeCache.size > 0);
  const treeCacheRef = useRef(treeCache);
  const revealTargetsRef = useRef(revealTargets);
  const inFlightRequestsRef = useRef(new Set());
  const mountedRef = useRef(true);
  treeCacheRef.current = treeCache;
  revealTargetsRef.current = revealTargets;
  const selectedNormalizedPath = normalizeTreePath(selectedPath);
  const revealKey = JSON.stringify([selectedNormalizedPath, selectedPathRevision]);
  const revealedSelectionRef = useRef(sessionWorkbench.get(owner, `treeReveal:${cwd}`, ''));
  const highlightedRequestRef = useRef(sessionWorkbench.get(owner, `treeHighlight:${cwd}`, 0));
  const selectedParentPath = selectedNormalizedPath ? treeParentPath(selectedNormalizedPath) : '';
  const selectedParentGuideIndex = selectedParentPath
    ? selectedParentPath.split('/').filter(Boolean).length - 1
    : -1;

  useEffect(() => {
    mountedRef.current = true;
    return () => {
      mountedRef.current = false;
    };
  }, []);

  const loadDir = useCallback(async (path, options = {}) => {
    const force = !!options.force;
    const hasCachedEntries = treeCacheRef.current.has(path);
    if (!force && hasCachedEntries) return;

    const requestKey = beginFileTreeDirectoryRequest(inFlightRequestsRef.current, cwd, path);
    if (requestKey === null) return;
    if (!hasCachedEntries) {
      setLoading((prev) => {
        if (prev.has(requestKey)) return prev;
        const next = new Set(prev);
        next.add(requestKey);
        return next;
      });
      setErrors((prev) => {
        if (!prev.has(requestKey)) return prev;
        const next = new Map(prev);
        next.delete(requestKey);
        return next;
      });
    }

    try {
      let entries = await api.listFiles(cwd, path);
      // 定位过的目标路径上被默认隐藏的那一项(`.` 开头、build / dist 这类):从完整列表里单独补上。
      const reveal = missingRevealChildren(path, entries, revealTargetsRef.current);
      if (reveal.length) {
        const full = await api.listFiles(cwd, path, true, true).catch(() => null);
        if (Array.isArray(full)) {
          entries = mergeRevealedEntries(entries, full, reveal);
          const gone = missingRevealChildren(path, full, reveal);
          if (gone.length) setRevealTargets?.((prev) => pruneFileTreeRevealTargets(prev, gone));
        }
      }
      setTreeCache((prev) => reconcileFileTreeDirectory(prev, path, entries));
      if (!hasCachedEntries && mountedRef.current) {
        setErrors((prev) => {
          if (!prev.has(requestKey)) return prev;
          const next = new Map(prev);
          next.delete(requestKey);
          return next;
        });
      }
    } catch (err) {
      if (!hasCachedEntries && mountedRef.current) {
        const msg = err instanceof ApiError ? `加载失败 (HTTP ${err.status})` : '加载失败';
        setErrors((prev) => {
          if (prev.get(requestKey) === msg) return prev;
          const next = new Map(prev);
          next.set(requestKey, msg);
          return next;
        });
      }
    } finally {
      finishFileTreeDirectoryRequest(inFlightRequestsRef.current, requestKey);
      if (!hasCachedEntries && mountedRef.current) {
        setLoading((prev) => {
          if (!prev.has(requestKey)) return prev;
          const next = new Set(prev);
          next.delete(requestKey);
          return next;
        });
      }
    }
  }, [api, cwd, setTreeCache, setRevealTargets]);

  // 明确的定位请求(「在文件列表展示」、聊天里的定位):根目录和每一级父目录都重新列一次,
  // 缓存可能早于目标被创建;再记下目标,让路径上默认隐藏的那一项露出来。声明在挂载拉根
  // 目录的 effect 之前,目标先记下,请求再发出。
  const locateToken = Number(locateRequest?.token || 0);
  const locateLoadedRef = useRef(sessionWorkbench.get(owner, `treeLocateLoaded:${cwd}`, 0));
  useEffect(() => {
    if (!cwd || !locateToken || locateLoadedRef.current === locateToken) return;
    const plan = fileTreeLocatePlan(locateRequest?.path || '', cwd, {
      includeSelf: locateRequest?.includeSelf !== false,
    });
    if (!plan) return;
    locateLoadedRef.current = locateToken;
    sessionWorkbench.set(owner, `treeLocateLoaded:${cwd}`, locateToken);
    revealTargetsRef.current = addFileTreeRevealTarget(revealTargetsRef.current, plan.selectedPath);
    setRevealTargets?.((prev) => addFileTreeRevealTarget(prev, plan.selectedPath));
    for (const path of fileTreeLocateReloadPaths(plan)) loadDir(path, { force: true });
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [cwd, locateToken]);

  // 首次 mount + cwd 变 → 拉根。refreshToken 变时不清 UI 状态,而是后台重拉
  // 根和已展开目录,避免 agent 飙字 / tool 完成时把深层目录折回初始状态。
  const lastRefreshToken = useRef(refreshToken);
  useEffect(() => {
    const force = refreshToken !== lastRefreshToken.current;
    lastRefreshToken.current = refreshToken;
    if (!cwd) return;
    const paths = force ? fileTreeReloadPaths(expandedDirs) : [''];
    for (const path of paths) loadDir(path, { force });
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [cwd, refreshToken]);

  useEffect(() => {
    if (!cwd || expandedDirs.size === 0) return;
    for (const path of expandedDirs) loadDir(path);
  }, [cwd, expandedDirs, loadDir]);

  const toggleDir = useCallback((path) => {
    const shouldExpand = !expandedDirs.has(path);
    setExpandedDirs((prev) => {
      if (prev.has(path) === shouldExpand) return prev;
      const next = new Set(prev);
      if (shouldExpand) next.add(path);
      else next.delete(path);
      return next;
    });
    if (shouldExpand) loadDir(path, { force: true });
  }, [expandedDirs, loadDir, setExpandedDirs]);

  // 多选:Shift / Ctrl 点击、多选后的右键菜单、拖到输入框或控制台。
  const selection = useFileTreeSelection({
    owner,
    cwd,
    treeRef,
    treeCache,
    expandedDirs,
    activePath: selectedPath,
    onBatchMenu: ({ entries, x, y, element }) => openFileTreeBatchMenu({
      entries,
      x,
      y,
      element,
      cwd,
      expandedDirs,
      onPreviewFiles: async (files) => {
        for (const file of files) {
          if (await onPickFile(file) === false) break;
        }
      },
      onSetDirectoriesExpanded: (paths, expand) => {
        if (expand) paths.forEach(path => loadDir(path, { force: true }));
        setExpandedDirs(prev => toggleFileTreeDirectories(prev, paths, expand));
      },
    }),
  });

  // 从系统拖文件 / 文件夹进来(桌面版):复制进落点所在的文件夹。
  const [externalDropAllowed, setExternalDropAllowed] = useState(false);
  useEffect(() => {
    if (!fileTreeExternalDropSupported() || typeof api.health !== 'function') return undefined;
    let alive = true;
    api.health().then(
      (health) => { if (alive) setExternalDropAllowed(health?.desktop_managed === true); },
      () => {},
    );
    return () => { alive = false; };
  }, [api]);
  const externalDrop = useFileTreeExternalDrop({
    enabled: externalDropAllowed && !!cwd,
    api,
    cwd,
    treeRef,
    expandedDirs,
    onExpandDir: (path) => {
      loadDir(path, { force: true });
      setExpandedDirs(prev => toggleFileTreeDirectories(prev, [path], true));
    },
    onImported: ({ dir, openFile }) => {
      if (dir) setExpandedDirs(prev => toggleFileTreeDirectories(prev, [dir], true));
      onRefreshTree?.();
      if (openFile) onPickFile?.(openFile);
    },
  });

  useEffect(() => {
    const handler = (event) => {
      const detail = event.detail || {};
      const { action, target } = detail;
      if (target?.type !== 'file') return;
      const path = target.relativePath || target.path || '';
      if (!path) return;
      if (action === DESKTOP_CONTEXT_ACTIONS.PREVIEW_FILE && target.kind !== 'directory') {
        detail.handled = true;
        onPickFile?.({ path, name: path.split(/[\\/]/).pop() || path });
      } else if (action === DESKTOP_CONTEXT_ACTIONS.REFRESH_FILE_TREE) {
        detail.handled = true;
        onRefreshTree?.();
      } else if (action === DESKTOP_CONTEXT_ACTIONS.EXPAND_DIRECTORY && target.kind === 'directory') {
        detail.handled = true;
        loadDir(path, { force: true });
        setExpandedDirs((prev) => {
          if (prev.has(path)) return prev;
          const next = new Set(prev);
          next.add(path);
          return next;
        });
      } else if (action === DESKTOP_CONTEXT_ACTIONS.COLLAPSE_DIRECTORY && target.kind === 'directory') {
        detail.handled = true;
        setExpandedDirs((prev) => {
          if (!prev.has(path)) return prev;
          const next = new Set(prev);
          next.delete(path);
          return next;
        });
      }
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, [loadDir, onPickFile, onRefreshTree, setExpandedDirs]);

  useLayoutEffect(() => {
    if (!selectedNormalizedPath || !visible) return;
    if (revealedSelectionRef.current === revealKey) return;
    // Wait for the list to finish mounting/showing. Do not consume the request
    // during a cancelled mount (including React's StrictMode effect replay).
    const frame = requestAnimationFrame(() => {
      const tree = treeRef.current;
      if (!tree) return;
      const row = Array.from(tree.querySelectorAll('[data-desktop-file-path]'))
        .find((node) => normalizeTreePath(node.getAttribute('data-desktop-file-path')) === selectedNormalizedPath);
      if (!row) return;
      const treeRect = tree.getBoundingClientRect();
      if (!treeRect.width || !treeRect.height) return;
      highlightedRowRef.current?.classList.remove('ace-file-locate-highlight');
      const rowRect = row.getBoundingClientRect();
      const margin = 20;
      if (rowRect.top < treeRect.top + margin) {
        tree.scrollTop = Math.max(0, tree.scrollTop + rowRect.top - treeRect.top - margin);
      } else if (rowRect.bottom > treeRect.bottom - margin) {
        tree.scrollTop = Math.max(0, tree.scrollTop + rowRect.bottom - treeRect.bottom + margin);
      }
      revealedSelectionRef.current = revealKey;
      sessionWorkbench.set(owner, `treeReveal:${cwd}`, revealKey);
      if (highlightPath && normalizeTreePath(highlightPath) === selectedNormalizedPath
          && highlightedRequestRef.current !== selectedPathRevision) {
        // Commit removal before restarting, including repeated requests for one row.
        void row.offsetWidth;
        row.classList.add('ace-file-locate-highlight');
        highlightedRowRef.current = row;
        highlightedRequestRef.current = selectedPathRevision;
        sessionWorkbench.set(owner, `treeHighlight:${cwd}`, selectedPathRevision);
      }
    });
    return () => cancelAnimationFrame(frame);
  }, [selectedNormalizedPath, selectedPathRevision, revealKey, treeCache, expandedDirs, owner, cwd, highlightPath, visible]);

  // 递归渲染 — 每个目录的子项展开时插入到该目录节点之后
  const renderEntries = (parentPath, depth) => {
    const entries = treeCache.get(parentPath);
    const requestKey = fileTreeDirectoryRequestKey(cwd, parentPath);
    const err = errors.get(requestKey);
    if (!entries && loading.has(requestKey)) {
      return (
        <div className="ace-file-tree-message text-fg-mute">
          <TreeIndent depth={depth} />
          <span className="ace-file-tree-arrow-spacer" aria-hidden="true" />
          <span>加载中…</span>
        </div>
      );
    }
    if (!entries && err) {
      return (
        <div className="ace-file-tree-message text-danger">
          <TreeIndent depth={depth} />
          <span className="ace-file-tree-arrow-spacer" aria-hidden="true" />
          <span>{err}</span>
        </div>
      );
    }
    if (!entries) return null;
    // /api/files 是行可见性的唯一来源。会话变更只能标记实际条目，不能重新
    // 创建已经不存在的文件。
    const displayEntries = entriesWithReviewStatuses(entries, reviewStatusByPath);
    if (displayEntries.length === 0) {
      return (
        <div className="ace-file-tree-message text-fg-mute italic">
          <TreeIndent depth={depth} />
          <span className="ace-file-tree-arrow-spacer" aria-hidden="true" />
          <span>(空目录)</span>
        </div>
      );
    }
    return displayEntries.map((e) => {
      const isDir = e.kind === 'dir';
      const isOpen = isDir && expandedDirs.has(e.path);
      const isActive = !!selectedNormalizedPath
        && normalizeTreePath(e.path) === selectedNormalizedPath;
      const absolutePath = joinWorkspacePath(cwd, e.path);
      const explorerPath = isDir ? absolutePath : '';
      const locatePath = isDir ? '' : containingWorkspacePath(cwd, e.path);
      const reviewStatus = e.review_status || statusForTreeEntry(e, reviewStatusByPath);
      const statusTitle = fileChangeStatusTitle(reviewStatus, isDir);
      const rowEntry = { path: e.path, name: e.name, directory: isDir };
      const activeGuideIndex = selectedParentGuideIndex >= 0
        && depth > selectedParentGuideIndex
        && isPathWithinTreeBranch(e.path, selectedParentPath)
        ? selectedParentGuideIndex
        : -1;
      return (
        <div
          key={e.path}
          data-file-tree-drop-dir={isDir ? e.path : undefined}
          className={isDir && externalDrop.targetDir === e.path ? 'ace-file-tree-drop-target' : undefined}
        >
          <button
            type="button"
            data-desktop-open-in-explorer-kind={isDir ? 'directory' : undefined}
            data-desktop-open-in-explorer-path={explorerPath || undefined}
            data-desktop-file-path={e.path || undefined}
            data-desktop-file-absolute-path={absolutePath || undefined}
            data-desktop-file-locate-path={locatePath || undefined}
            data-desktop-file-kind={isDir ? 'directory' : 'file'}
            data-desktop-file-selected={isActive ? 'true' : 'false'}
            data-desktop-file-expanded={isDir ? (isOpen ? 'true' : 'false') : undefined}
            data-desktop-file-preview={isDir ? undefined : 'true'}
            data-desktop-file-add-context="true"
            data-desktop-context-menu-delegate={FILE_TREE_SELECTION_DELEGATE}
            data-file-multi-selected={selection.keys.has(e.path) ? 'true' : undefined}
            data-review-status={reviewStatus || undefined}
            className={clsx(
              'ace-file-row w-full flex items-center gap-1 text-left text-[12px] py-[3px] pr-2',
              'hover:bg-surface-hi cursor-pointer',
              isActive && 'bg-accent-soft text-accent',
            )}
            onClick={async (event) => {
              // Shift / Ctrl 点击只改选区,不展开目录、不打开文件。
              if (!selection.click(event, rowEntry)) return;
              if (isDir) toggleDir(e.path);
              // 取消替换时保留原文件的选中行,清掉鼠标按下时的新选区。
              else if (await onPickFile(e) === false) selection.clear();
            }}
            onPointerDown={(event) => selection.pointerDown(event, rowEntry)}
            onMouseDown={(event) => {
              if (!event.shiftKey) return;
              // Shift 点击默认会把页面上已有的文字选区一路拉到这里;拦下后手动给焦点,键盘操作才落在文件树上。
              event.preventDefault();
              event.currentTarget.focus({ preventScroll: true });
            }}
            onAnimationEnd={(event) => {
              if (event.target === event.currentTarget) event.currentTarget.classList.remove('ace-file-locate-highlight');
            }}
            title={reviewStatus ? `${e.path} - ${statusTitle}` : e.path}
          >
            <TreeIndent depth={depth} activeGuideIndex={activeGuideIndex} />
            {isDir ? (
              <TreeArrowIcon open={isOpen} />
            ) : (
              <span className="ace-file-tree-arrow-spacer" aria-hidden="true" />
            )}
            {isDir ? (
              <span className="ace-file-name truncate">{e.name}</span>
            ) : (
              <span className="ace-file-leaf-content">
                <FileTypeIcon path={e.path || e.name} size={20} />
                <span className="ace-file-name truncate">{e.name}</span>
              </span>
            )}
            {reviewStatus && (
              <span
                className="ace-file-status-badge"
                data-status={reviewStatus}
                title={statusTitle}
                aria-label={statusTitle}
              >
                {reviewStatus}
              </span>
            )}
          </button>
          {isDir && isOpen && renderEntries(e.path, depth + 1)}
        </div>
      );
    });
  };

  if (!cwd) {
    return <div className="ace-empty-state">无 cwd,请先选择会话</div>;
  }
  return (
    <>
      <div
        className="ace-file-tree flex-1 overflow-y-auto py-1"
        ref={treeRef}
        data-multi-select={selection.multiple ? 'true' : undefined}
        data-file-tree-external-drop={externalDropAllowed ? 'true' : undefined}
        data-external-drop-root={externalDrop.targetDir === '' ? 'true' : undefined}
        aria-busy={externalDrop.busy ? 'true' : undefined}
        onKeyDown={selection.keyDown}
        onClick={(event) => {
          if (event.target === event.currentTarget) selection.clear();
        }}
        {...externalDrop.dropProps}
      >
        {renderEntries('', 0)}
      </div>
      {(externalDrop.busy || externalDrop.error) && (
        <div
          className="shrink-0 flex items-center gap-2 px-3 py-1.5 border-t border-border text-[12px]"
          role={externalDrop.error && !externalDrop.busy ? 'alert' : 'status'}
        >
          {externalDrop.busy ? (
            <>
              <span className="ace-spinner w-3 h-3" aria-hidden="true" />
              <span className="text-fg-mute">正在复制…</span>
            </>
          ) : (
            <>
              <span className="flex-1 min-w-0 text-danger break-all">{externalDrop.error}</span>
              <button
                type="button"
                className="ace-side-panel-refresh-btn shrink-0"
                onClick={externalDrop.dismissError}
                title="关闭"
                aria-label="关闭"
              >
                <VsIcon name="close" size={14} />
              </button>
            </>
          )}
        </div>
      )}
      <FileTreeImportConflictDialog
        conflict={externalDrop.conflict}
        onResolve={externalDrop.resolveConflict}
      />
      {selection.ghost && createPortal(
        <div
          ref={selection.ghostRef}
          className="ace-file-drag-ghost"
          data-ace-native-overlay="overlap"
          aria-hidden="true"
        >
          {selection.ghost.count > 1 && <span className="ace-file-drag-count">{selection.ghost.count}</span>}
          {selection.ghost.rows.map((row) => (
            <div className="ace-file-drag-row" key={row.path}>
              {row.directory
                ? <VsIcon name="folder" size={16} className="shrink-0" />
                : <FileTypeIcon path={row.path} size={16} className="shrink-0" />}
              <span className="truncate">{row.name}</span>
            </div>
          ))}
        </div>,
        document.body,
      )}
    </>
  );
}

// ────────────────────────────────────────────────────────────
// 审查 tab — 聚合 messages.hunks
// ────────────────────────────────────────────────────────────
function ChangesList({
  owner,
  messages,
  groups,
  summary,
  cwd,
  viewMode,
  selectedFile,
  selectedFileRevision = 0,
  onOpenFile,
}) {
  const fallbackGroups = useMemo(() => aggregateHunksFromMessages(messages || []), [messages]);
  const reviewGroups = groups || fallbackGroups;
  const reviewSummary = summary || summarizeChangeGroups(reviewGroups);
  return (
    <ChangeCompactList
      owner={owner}
      groups={reviewGroups}
      summary={reviewSummary}
      cwd={cwd}
      viewMode={viewMode}
      selectedFile={selectedFile}
      selectedFileRevision={selectedFileRevision}
      onOpenFile={onOpenFile}
    />
  );
}

// ────────────────────────────────────────────────────────────
// 主组件
// ────────────────────────────────────────────────────────────
export function SidePanel({
  owner,
  sessionRef,
  sessionId,
  cwd,
  // 'files' | 'changes':跟着当前页签的类型。
  mode = 'files',
  // 变更列表的数据源:'git'(Git 变更页签)或 'session'(会话变更页签)。
  changesKind = 'git',
  messages,
  changeGroups = null,
  changeSummary = null,
  // 会话变更页签正在看的那一份(按回合打开时只有那一回合);不传就用会话全量。
  listChangeGroups = null,
  listChangeSummary = null,
  fileRefreshKey = '',
  fileLocateRequest = null,
  filesEnabled = true,
  collapsed = false,
  busy = false,
  // 「文件」页签里正在看的文件(相对 cwd);不在这个工作区里时为空。
  activeFilePath = '',
  onOpenFilePreview,
  onOpenSessionChangePreview,
  onOpenGitChangePreview,
  onGitBaseChange,
  selectedChangeFile = '',
  selectedChangeFileRevision = 0,
  selectedGitChangeFile = '',
}) {
  const api = useMemo(() => createApi(sessionRef || null), [sessionRef?.port, sessionRef?.token, sessionRef?.workspaceHash]);
  const activeTab = mode === 'files' && filesEnabled ? 'files' : (mode === 'changes' ? 'changes' : '');
  const [storedChangeListViewsByCwd, setStoredChangeListViewsByCwd] = useWorkbenchState(
    owner, 'changeListViews', DEFAULT_CHANGE_LIST_VIEW_BY_CWD,
  );
  const defaultChangeListView = filesEnabled
    ? CHANGE_LIST_VIEW_TREE
    : CHANGE_LIST_VIEW_FLAT;
  const changeListView = changeListViewForCwd(
    storedChangeListViewsByCwd,
    cwd,
    defaultChangeListView,
  );
  const setCurrentChangeListView = useCallback((viewMode) => {
    setStoredChangeListViewsByCwd((current) => (
      updateChangeListViewForCwd(current, cwd, viewMode)
    ));
  }, [cwd, setStoredChangeListViewsByCwd]);
  const [selectedPath, setSelectedPath] = useWorkbenchState(owner, `selectedFile:${cwd}`, null);
  const [fileRefreshToken, setFileRefreshToken] = useState(0);
  // git 仓库检测(redesign-sidepanel-git-changes):is_repo 时「变更」tab
  // 整体切到 git 级视图;非仓库保留会话级 hunks 聚合。按 cwd 拉一次;
  // checkout 事件(分支可能变)时重拉。
  const [gitInfo, setGitInfo] = useState(null);
  useEffect(() => {
    let cancelled = false;
    setGitInfo(null);
    if (!cwd) return undefined;
    // 共享缓存(见 lib/gitInfoCache.js):与 GitSessionPill、Sidebar hover
    // 卡片读同一个 cwd,共用一份 30s TTL + 在途去重,避免同一份 git info
    // 被三个组件各打一次(daemon 侧每次 5~7 个 git 子进程)。
    const load = () => {
      gitInfoCache.get(api, cwd, owner)
        .then((info) => { if (!cancelled) setGitInfo(info); })
        .catch(() => { if (!cancelled) setGitInfo(null); });
    };
    load();
    const handler = (event) => {
      const changedCwd = event?.detail?.cwd || '';
      if (changedCwd && changedCwd !== cwd) return;
      // 先失效再读,不依赖与 gitInfoCache 模块级监听器的触发顺序。
      gitInfoCache.invalidate(api, cwd, owner);
      load();
    };
    window.addEventListener(GIT_STATE_CHANGED_EVENT, handler);
    return () => {
      cancelled = true;
      window.removeEventListener(GIT_STATE_CHANGED_EVENT, handler);
    };
  }, [api, cwd, owner]);
  // 每会话独立拥有目录缓存；会话内部再按 cwd 分开，支持 worktree 切换。
  const [treeCacheByCwd, setTreeCacheByCwd] = useWorkbenchState(owner, 'treeCache', () => new Map());
  const [expandedDirsByCwd, setExpandedDirsByCwd] = useWorkbenchState(owner, 'expandedDirs', () => new Map());
  // 定位过的文件:它们路径上默认隐藏的目录要一直露出来(见 lib/fileTreeLocate.js)。
  const [revealTargetsByCwd, setRevealTargetsByCwd] = useWorkbenchState(owner, 'treeRevealTargets', () => new Map());

  const cwdKey = cwd || '';
  const treeCache    = treeCacheByCwd.get(cwdKey) || EMPTY_TREE_CACHE;
  const expandedDirs = expandedDirsByCwd.get(cwdKey) || EMPTY_EXPANDED_DIRS;
  const revealTargets = revealTargetsByCwd.get(cwdKey) || EMPTY_REVEAL_TARGETS;
  const fallbackChangeGroups = useMemo(
    () => (changeGroups ? null : aggregateHunksFromMessages(messages || [])),
    [changeGroups, messages],
  );
  const effectiveChangeGroups = changeGroups || fallbackChangeGroups || [];
  const effectiveChangeSummary = changeSummary || summarizeChangeGroups(effectiveChangeGroups);
  const reviewStatusByPath = useMemo(
    () => buildReviewStatusMap(effectiveChangeGroups, cwd),
    [effectiveChangeGroups, cwd],
  );

  const setTreeCache = useCallback((updater) => {
    setTreeCacheByCwd(prev => {
      const cur = prev.get(cwdKey) || new Map();
      const next = typeof updater === 'function' ? updater(cur) : updater;
      if (next === cur) return prev;
      const n = new Map(prev);
      n.set(cwdKey, next);
      return n;
    });
  }, [cwdKey, setTreeCacheByCwd]);
  const setExpandedDirs = useCallback((updater) => {
    setExpandedDirsByCwd(prev => {
      const cur = prev.get(cwdKey) || new Set();
      const next = typeof updater === 'function' ? updater(cur) : updater;
      if (next === cur) return prev;
      const n = new Map(prev);
      n.set(cwdKey, next);
      return n;
    });
  }, [cwdKey, setExpandedDirsByCwd]);
  const setRevealTargets = useCallback((updater) => {
    setRevealTargetsByCwd(prev => {
      const cur = prev.get(cwdKey) || EMPTY_REVEAL_TARGETS;
      const next = typeof updater === 'function' ? updater(cur) : updater;
      if (next === cur) return prev;
      const n = new Map(prev);
      n.set(cwdKey, next);
      return n;
    });
  }, [cwdKey, setRevealTargetsByCwd]);

  const refreshFileTree = useCallback(() => {
    if (!filesEnabled || !cwdKey) return;
    setFileRefreshToken(prev => prev + 1);
  }, [cwdKey, filesEnabled]);
  const collapseFileTree = useCallback(() => {
    if (!filesEnabled || !cwdKey) return;
    setExpandedDirs((prev) => (prev.size === 0 ? prev : new Set()));
  }, [cwdKey, filesEnabled, setExpandedDirs]);

  // 上次处理到的刷新键记在会话工作台里:列表随页签切换卸载期间错过的刷新(智能体新建了
  // 文件),下次挂载时发现键变了就补一次。
  const refreshSeenField = `fileRefreshSeen:${cwdKey}`;
  useEffect(() => {
    const nextKey = String(fileRefreshKey || '');
    const seen = sessionWorkbench.get(owner, refreshSeenField, null);
    if (seen === nextKey) return;
    sessionWorkbench.set(owner, refreshSeenField, nextKey);
    // 第一次见到(还没有记录)不算错过:文件树挂载时本来就会加载。
    if (seen === null || !nextKey) return;
    refreshFileTree();
  }, [fileRefreshKey, owner, refreshFileTree, refreshSeenField]);

  const lastFileLocateToken = useRef(sessionWorkbench.get(owner, `fileLocateApplied:${cwd}`, 0));
  useEffect(() => {
    const token = Number(fileLocateRequest?.token || 0);
    const path = fileLocateRequest?.path || '';
    if (!token || token === lastFileLocateToken.current || !path || !filesEnabled) return;
    const plan = fileTreeLocatePlan(path, cwd, { includeSelf: fileLocateRequest.includeSelf !== false });
    if (!plan) return;
    lastFileLocateToken.current = token;
    sessionWorkbench.set(owner, `fileLocateApplied:${cwd}`, token);
    setSelectedPath(plan.selectedPath);
    setExpandedDirs((prev) => {
      const next = new Set(prev);
      for (const dir of plan.expandedDirs) next.add(dir);
      return next;
    });
  }, [owner, cwd, fileLocateRequest, filesEnabled, setExpandedDirs]);

  // 文件树随页签挂载。跨过浏览器等没有文件树的页签后也要跟随新文件,
  // 回到同一文件时则保留用户显式定位的目录。
  useEffect(() => {
    const field = `activeFilePath:${cwd}`;
    if (sessionWorkbench.get(owner, field, '') === activeFilePath) return;
    sessionWorkbench.set(owner, field, activeFilePath);
    if (activeFilePath) setSelectedPath(activeFilePath);
  }, [activeFilePath, cwd, owner, setSelectedPath]);

  // 返回 false = 预览没有打开(被取消),批量预览据此停下。
  const onPickFile = useCallback(async (entry) => {
    if (!filesEnabled) return false;
    if (await onOpenFilePreview?.(entry.path) === false) return false;
    setSelectedPath(entry.path);
    return true;
  }, [filesEnabled, onOpenFilePreview]);

  const sessionListGroups = listChangeGroups || effectiveChangeGroups;
  const sessionListSummary = listChangeGroups
    ? (listChangeSummary || summarizeChangeGroups(listChangeGroups))
    : effectiveChangeSummary;

  return (
    // 宽度由 PreviewDetailsPanel 里的列表栏控制,这里 100% 占满。
    <div className="ace-side-panel" data-list-mode={activeTab || undefined} style={{ width: '100%', minWidth: 0 }}>
      <div className="ace-side-tabs">
        {activeTab === 'changes' && (
          <div className="ace-change-view-toggle" role="group" aria-label="变更文件展示方式">
            {CHANGE_VIEW_OPTIONS.map((option) => (
              <button
                key={option.key}
                type="button"
                className="ace-change-view-toggle-btn"
                title={option.label}
                aria-label={option.label}
                aria-pressed={changeListView === option.key}
                onClick={() => setCurrentChangeListView(option.key)}
              >
                <VsIcon name={option.icon} size={14} />
              </button>
            ))}
          </div>
        )}
        <span className="ace-side-tabs-spacer" />
        {activeTab === 'files' && (
          <button
            type="button"
            onClick={refreshFileTree}
            className="ace-side-panel-refresh-btn"
            title="刷新文件列表"
            aria-label="刷新文件列表"
          >
            <VsIcon name="refresh" size={16} />
          </button>
        )}
        {activeTab === 'files' && (
          <button
            type="button"
            onClick={collapseFileTree}
            className="ace-side-panel-collapse-tree-btn"
            title="全部折叠文件树"
            aria-label="全部折叠文件树"
          >
            <VsIcon name="collapseAll" size={16} />
          </button>
        )}
      </div>

      <div className="flex-1 flex flex-col overflow-hidden">
        {activeTab === 'files' && (
          <FileTree
            key={cwd}
            owner={owner}
            api={api}
            cwd={cwd}
            treeCache={treeCache}
            setTreeCache={setTreeCache}
            expandedDirs={expandedDirs}
            setExpandedDirs={setExpandedDirs}
            selectedPath={selectedPath}
            selectedPathRevision={fileLocateRequest?.token || 0}
            highlightPath={fileLocateRequest?.emphasize ? fileLocateRequest.path : ''}
            visible={!collapsed}
            locateRequest={fileLocateRequest}
            revealTargets={revealTargets}
            setRevealTargets={setRevealTargets}
            onPickFile={onPickFile}
            onRefreshTree={refreshFileTree}
            refreshToken={fileRefreshToken}
            reviewStatusByPath={reviewStatusByPath || EMPTY_REVIEW_STATUS}
          />
        )}
        {activeTab === 'changes' && changesKind === 'git' && gitInfo?.is_repo && (
          <GitChangesPanel
            key={cwd}
            owner={owner}
            api={api}
            cwd={cwd}
            gitInfo={gitInfo}
            busy={busy}
            visible={!collapsed && activeTab === 'changes'}
            viewMode={changeListView}
            selectedFile={selectedGitChangeFile}
            onOpenFile={onOpenGitChangePreview}
            onOpenFilePreview={onOpenFilePreview}
            onBaseChange={onGitBaseChange}
          />
        )}
        {activeTab === 'changes' && changesKind !== 'git' && (
          <ChangesList
            owner={owner}
            messages={messages}
            groups={sessionListGroups}
            summary={sessionListSummary}
            cwd={cwd}
            viewMode={changeListView}
            selectedFile={selectedChangeFile}
            selectedFileRevision={selectedChangeFileRevision}
            onOpenFile={onOpenSessionChangePreview}
          />
        )}
      </div>
    </div>
  );
}
