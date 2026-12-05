// 单会话视图右侧固定 280px 工作区面板。设计稿:
// project/components/single-session.jsx::FilePanel + Wireframes v2.html L185-207。
//
// 右侧工作区面板只负责导航和紧凑信息列表。
//   - 变更: 当前 session 内 tool_end.hunks 前端聚合的紧凑文件列表
//   - 文件: lazy 加载文件树,点击文件后通知 ChatView 打开中间预览面板
// bash/shell 直接改文件但没有结构化 hunks 时不会进入"变更"列表,空态文案会明示。
//
// tab、展开项、目录缓存与滚动位置按会话保存；同 cwd 的会话也独立恢复。
//
// 仅在 single 视图挂载(由 ChatView 的 showSidePanel prop 控制),grid 视图
// 整面板不渲染。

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
import { fileTreeLocatePlan } from '../lib/fileTreeLocate.js';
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
import { clsx } from '../lib/format.js';
import {
  SIDE_PANEL_CONTEXT_EFFECTS,
  sidePanelContextActionEffect,
} from '../lib/sidePanelContextActions.js';
import { FileTypeIcon, VsIcon } from './Icon.jsx';
import { PanelWindowButton } from './PanelWindowButton.jsx';
import { ChangeCompactList } from './ChangeReview.jsx';
import { openFileTreeBatchMenu } from './fileTreeBatchMenu.js';
import { GitChangesPanel } from './GitChangesPanel.jsx';
import { GIT_STATE_CHANGED_EVENT } from '../lib/gitSessionPill.js';
import { gitInfoCache } from '../lib/gitInfoCache.js';
import { useWorkbenchState } from '../lib/useWorkbenchState.js';
import { useWorkbenchScroll } from '../lib/useWorkbenchScroll.js';
import { sessionWorkbench } from '../lib/sessionWorkbench.js';

const TABS = [
  { key: 'changes', label: '变更' },
  { key: 'files',   label: '文件' },
];

const CHANGE_VIEW_OPTIONS = [
  { key: CHANGE_LIST_VIEW_FLAT, label: '扁平列表', icon: 'list' },
  { key: CHANGE_LIST_VIEW_TREE, label: '树状目录', icon: 'folder' },
];

// 切 cwd / 没有 cwd 时给 FileTree 传一个稳定的空 Map / Set,避免每次渲染
// 都 new 一份导致 useEffect deps 抖动 / 子组件 useCallback 失效。
const EMPTY_TREE_CACHE    = new Map();
const EMPTY_EXPANDED_DIRS = new Set();
const EMPTY_REVIEW_STATUS = new Map();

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
  const inFlightRequestsRef = useRef(new Set());
  const mountedRef = useRef(true);
  treeCacheRef.current = treeCache;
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
      const entries = await api.listFiles(cwd, path);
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
  }, [api, cwd, setTreeCache]);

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
        <div key={e.path}>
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
            onClick={(event) => {
              // Shift / Ctrl 点击只改选区,不展开目录、不打开文件。
              if (!selection.click(event, rowEntry)) return;
              if (isDir) toggleDir(e.path);
              else onPickFile(e);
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
        onKeyDown={selection.keyDown}
        onClick={(event) => {
          if (event.target === event.currentTarget) selection.clear();
        }}
      >
        {renderEntries('', 0)}
      </div>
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
  messages,
  changeGroups = null,
  changeSummary = null,
  fileRefreshKey = '',
  reviewRequest = 0,
  fileLocateRequest = null,
  filesEnabled = true,
  width = 280,
  collapsed = false,
  busy = false,
  onToggleCollapse,
  panelWindowAction = null,
  onOpenFilePreview,
  onOpenSessionChangePreview,
  onOpenGitChangePreview,
  onGitBaseChange,
  selectedChangeFile = '',
  selectedChangeFileRevision = 0,
  selectedGitChangeFile = '',
}) {
  const api = useMemo(() => createApi(sessionRef || null), [sessionRef?.port, sessionRef?.token, sessionRef?.workspaceHash]);
  const [activeTab, setActiveTab] = useWorkbenchState(owner, `sidePanelTab:${cwd}`, filesEnabled ? 'files' : 'changes');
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
  const visibleTabs = useMemo(
    () => TABS.filter((tab) => filesEnabled || tab.key !== 'files'),
    [filesEnabled],
  );

  // 每会话独立拥有目录缓存；会话内部再按 cwd 分开，支持 worktree 切换。
  const [treeCacheByCwd, setTreeCacheByCwd] = useWorkbenchState(owner, 'treeCache', () => new Map());
  const [expandedDirsByCwd, setExpandedDirsByCwd] = useWorkbenchState(owner, 'expandedDirs', () => new Map());

  const cwdKey = cwd || '';
  const treeCache    = treeCacheByCwd.get(cwdKey) || EMPTY_TREE_CACHE;
  const expandedDirs = expandedDirsByCwd.get(cwdKey) || EMPTY_EXPANDED_DIRS;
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

  const refreshFileTree = useCallback(() => {
    if (!filesEnabled || !cwdKey) return;
    setFileRefreshToken(prev => prev + 1);
  }, [cwdKey, filesEnabled]);
  const collapseFileTree = useCallback(() => {
    if (!filesEnabled || !cwdKey) return;
    setExpandedDirs((prev) => (prev.size === 0 ? prev : new Set()));
  }, [cwdKey, filesEnabled, setExpandedDirs]);

  const lastFileRefreshKey = useRef(fileRefreshKey);
  useEffect(() => {
    if (!filesEnabled && activeTab === 'files') setActiveTab('changes');
  }, [activeTab, filesEnabled]);

  useEffect(() => {
    const nextKey = String(fileRefreshKey || '');
    if (!nextKey) {
      lastFileRefreshKey.current = nextKey;
      return;
    }
    if (nextKey === lastFileRefreshKey.current) return;
    lastFileRefreshKey.current = nextKey;
    refreshFileTree();
  }, [fileRefreshKey, refreshFileTree]);

  const previousReviewRequest = useRef(reviewRequest);
  useEffect(() => {
    if (!reviewRequest || previousReviewRequest.current === reviewRequest) return;
    previousReviewRequest.current = reviewRequest;
    setActiveTab('changes');
  }, [reviewRequest]);

  const lastFileLocateToken = useRef(sessionWorkbench.get(owner, `fileLocateApplied:${cwd}`, 0));
  useEffect(() => {
    const token = Number(fileLocateRequest?.token || 0);
    const path = fileLocateRequest?.path || '';
    if (!token || token === lastFileLocateToken.current || !path || !filesEnabled) return;
    const plan = fileTreeLocatePlan(path, cwd, { includeSelf: fileLocateRequest.includeSelf !== false });
    if (!plan) return;
    lastFileLocateToken.current = token;
    sessionWorkbench.set(owner, `fileLocateApplied:${cwd}`, token);
    setActiveTab('files');
    setSelectedPath(plan.selectedPath);
    setExpandedDirs((prev) => {
      const next = new Set(prev);
      for (const dir of plan.expandedDirs) next.add(dir);
      return next;
    });
  }, [owner, cwd, fileLocateRequest, filesEnabled, setExpandedDirs]);

  const lastSelectedChange = useRef([selectedChangeFile, selectedChangeFileRevision]);
  useEffect(() => {
    const previous = lastSelectedChange.current;
    lastSelectedChange.current = [selectedChangeFile, selectedChangeFileRevision];
    if (!selectedChangeFile || (previous[0] === selectedChangeFile && previous[1] === selectedChangeFileRevision)) return;
    setActiveTab('changes');
  }, [selectedChangeFile, selectedChangeFileRevision]);

  // 返回 false = 预览没有打开(被取消),批量预览据此停下。
  const onPickFile = useCallback(async (entry) => {
    if (!filesEnabled) return false;
    if (await onOpenFilePreview?.(entry.path) === false) return false;
    setSelectedPath(entry.path);
    return true;
  }, [filesEnabled, onOpenFilePreview]);

  useEffect(() => {
    const handler = (event) => {
      const detail = event.detail || {};
      const { action, target } = detail;
      const effect = sidePanelContextActionEffect({ action, target, filesEnabled, cwd });
      if (!effect) return;

      if (effect.type === SIDE_PANEL_CONTEXT_EFFECTS.OPEN_FILE_PREVIEW) {
        detail.handled = true;
        void onPickFile({ path: effect.normalizedFilePath });
      } else if (effect.type === SIDE_PANEL_CONTEXT_EFFECTS.LOCATE_IN_FILE_TREE) {
        detail.handled = true;
        const plan = fileTreeLocatePlan(effect.normalizedFilePath, cwd);
        if (!plan) return;
        setSelectedPath(plan.selectedPath);
        setExpandedDirs((prev) => {
          const next = new Set(prev);
          for (const dir of plan.expandedDirs) next.add(dir);
          return next;
        });
        setActiveTab('files');
      } else if (effect.type === SIDE_PANEL_CONTEXT_EFFECTS.REFRESH_FILE_TREE) {
        detail.handled = true;
        refreshFileTree();
      }
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, [cwd, filesEnabled, onPickFile, refreshFileTree, setExpandedDirs]);

  return (
    // 宽度由父级 wrapper(.ace-side-panel-shell)控制,这里 100% 占满。width prop
    // 仍接收用于 wrapper 同步(ChatView 把同一值给 wrapper inline style)。
    <div className="ace-side-panel" style={{ width: '100%', minWidth: 0 }}>
      <div className="ace-side-tabs">
        <div className="ace-side-tabs-list">
          {visibleTabs.map((t) => (
            <button
              key={t.key}
              type="button"
              role="tab"
              aria-selected={activeTab === t.key}
              className="ace-side-tab"
              onClick={() => {
                if (activeTab === t.key && t.key === 'files') refreshFileTree();
                setActiveTab(t.key);
              }}
            >
              {t.label}
            </button>
          ))}
        </div>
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
        {filesEnabled && activeTab === 'files' && (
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
        {filesEnabled && activeTab === 'files' && (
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
        {panelWindowAction && (
          <PanelWindowButton action={panelWindowAction} className="ace-side-panel-window-btn" size={16} />
        )}
        {onToggleCollapse && (
          <button
            type="button"
            onClick={onToggleCollapse}
            className="ace-side-panel-collapse-btn ace-list-panel-toggle"
            title={collapsed ? '展开列表面板' : '收起列表面板'}
            aria-label={collapsed ? '展开列表面板' : '收起列表面板'}
            aria-expanded={!collapsed}
            aria-pressed={!collapsed}
          >
            <VsIcon name="listPanel" size={16} />
          </button>
        )}
      </div>

      <div className="flex-1 flex flex-col overflow-hidden">
        {filesEnabled && activeTab === 'files' && (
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
            onPickFile={onPickFile}
            onRefreshTree={refreshFileTree}
            refreshToken={fileRefreshToken}
            reviewStatusByPath={reviewStatusByPath || EMPTY_REVIEW_STATUS}
          />
        )}
        {activeTab === 'changes' && (gitInfo?.is_repo ? (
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
        ) : (
          <ChangesList
            owner={owner}
            messages={messages}
            groups={effectiveChangeGroups}
            summary={effectiveChangeSummary}
            cwd={cwd}
            viewMode={changeListView}
            selectedFile={selectedChangeFile}
            selectedFileRevision={selectedChangeFileRevision}
            onOpenFile={onOpenSessionChangePreview}
          />
        ))}
      </div>
    </div>
  );
}
