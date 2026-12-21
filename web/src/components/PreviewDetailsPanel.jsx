import { Suspense, lazy, useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import { createPortal } from 'react-dom';
import { useWorkbenchState } from '../lib/useWorkbenchState.js';
import { useWorkbenchScroll } from '../lib/useWorkbenchScroll.js';
import { usePreviewTextZoom } from '../lib/usePreviewTextZoom.js';
import { useAppShortcuts } from '../lib/useAppShortcuts.js';
import { clsx } from '../lib/format.js';
import { resolveFileLinkAbsolutePath } from '../lib/fileLinkContextMenu.js';
import {
  PREVIEW_TAB_TYPES,
  previewAbsolutePath,
  previewTabHasUnsavedDraft,
  resolveSessionChangesTabContent,
  terminalTabLabel,
} from '../lib/previewTabs.js';
import {
  previewTabListOverflows,
  scrollLeftForVisibleTab,
} from '../lib/previewTabScroll.js';
import { DESKTOP_CONTEXT_ACTION_EVENT, DESKTOP_CONTEXT_ACTIONS } from '../lib/desktopContextMenu.js';
import { closedPreviewTabLabel } from '../lib/closedPreviewTabs.js';
import { detachedPanelWindowPosition, pointerOutsideWindow } from '../lib/previewTabDetach.js';
import { FilePreviewContent } from './FilePreviewContent.jsx';
import { FileBreadcrumbs } from './FileBreadcrumbs.jsx';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { AgentBrowserPanel } from './AgentBrowserPanel.jsx';
import { IosSimulatorIcon, IosSimulatorPanel } from './IosSimulatorPanel.jsx';
import { SessionChangeDetails } from './ChangeReview.jsx';
import { GitChangeDetails } from './GitChangeReview.jsx';
import { FileTypeIcon, VsIcon } from './Icon.jsx';
import { PanelWindowButton } from './PanelWindowButton.jsx';
import { PreviewNewTab } from './PreviewNewTab.jsx';
import { isInteractiveTarget } from './WindowControls.jsx';

// 终端页签带着 xterm,第一次打开终端时才加载。
const PreviewTerminal = lazy(() => import('./PreviewTerminal.jsx')
  .then((module) => ({ default: module.PreviewTerminal })));

function fileName(path) {
  const name = String(path || '').split(/[\\/]/).filter(Boolean).pop();
  return name || String(path || '文件');
}

function tabLabel(tab) {
  if (!tab) return '';
  if (tab.type === PREVIEW_TAB_TYPES.SESSION_CHANGES) {
    const count = Number(tab.fileCount || 0);
    return `会话变更(${count} 文件)`;
  }
  if (tab.type === PREVIEW_TAB_TYPES.GIT_CHANGES) {
    const count = Number(tab.fileCount || 0);
    return count > 0 ? `变更(${count} 文件)` : '变更';
  }
  if (tab.type === PREVIEW_TAB_TYPES.BACKGROUND_TASKS) return '后台任务';
  if (tab.type === PREVIEW_TAB_TYPES.NEW_TAB) return '新标签页';
  if (tab.type === PREVIEW_TAB_TYPES.SIDE_CHAT) return '侧边聊天';
  if (tab.type === PREVIEW_TAB_TYPES.TERMINAL) {
    return (terminalTabLabel(tab.title) || '终端') + (tab.exited ? ' (已退出)' : '');
  }
  if (tab.type === PREVIEW_TAB_TYPES.FILE) return fileName(tab.path);
  return tab.title || fileName(tab.path);
}

// 页签自带右侧列表的类型:文件页签是文件树,变更页签是变更文件列表。
export function previewTabListMode(tab) {
  if (tab?.type === PREVIEW_TAB_TYPES.FILE) return 'files';
  if (tab?.type === PREVIEW_TAB_TYPES.GIT_CHANGES || tab?.type === PREVIEW_TAB_TYPES.SESSION_CHANGES) return 'changes';
  return '';
}

// 页签标题前的图标。文件 / 浏览器 / 模拟器各有自己的图标组件,其余按类型取。
const TAB_TYPE_ICONS = {
  [PREVIEW_TAB_TYPES.SESSION_CHANGES]: 'diff',
  [PREVIEW_TAB_TYPES.GIT_CHANGES]: 'diff',
  [PREVIEW_TAB_TYPES.BACKGROUND_TASKS]: 'embedding',
  [PREVIEW_TAB_TYPES.NEW_TAB]: 'newTab',
  [PREVIEW_TAB_TYPES.TERMINAL]: 'terminal',
  [PREVIEW_TAB_TYPES.SIDE_CHAT]: 'chat',
};

// 新标签页「最近关闭」列表最多列几条;更早的仍可用 Ctrl+Shift+T 逐个打开。
const RECENTLY_CLOSED_ROWS = 5;

// 「最近关闭」每一行前面的图标,与页签上的一致(浏览器不存图标,用地球)。
function ClosedTabIcon({ record }) {
  if (record.type === PREVIEW_TAB_TYPES.FILE) {
    return record.path
      ? <FileTypeIcon path={record.path} size={16} />
      : <VsIcon name="folderOpen" size={16} />;
  }
  if (record.type === PREVIEW_TAB_TYPES.SIMULATOR) return <IosSimulatorIcon size={16} />;
  if (record.type === PREVIEW_TAB_TYPES.BROWSER) return <VsIcon name="globe" size={16} />;
  return <VsIcon name={TAB_TYPE_ICONS[record.type] || 'newTab'} size={16} />;
}

function BrowserTabIcon({ favicon }) {
  const [failed, setFailed] = useState(false);

  useEffect(() => {
    setFailed(false);
  }, [favicon]);

  if (!favicon || failed) {
    return <VsIcon name="globe" size={16} className="ace-preview-details-tab-icon" />;
  }
  return (
    <img
      src={favicon}
      alt=""
      aria-hidden="true"
      draggable="false"
      referrerPolicy="no-referrer"
      className="ace-preview-details-tab-icon ace-preview-details-tab-favicon"
      onError={() => setFailed(true)}
    />
  );
}

function wheelDeltaForTabs(event, pageWidth) {
  const deltaX = Number(event.deltaX) || 0;
  const deltaY = Number(event.deltaY) || 0;
  let delta = Math.abs(deltaX) > Math.abs(deltaY) ? deltaX : deltaY;
  if (!delta) return 0;
  if (event.deltaMode === 1) delta *= 16;
  else if (event.deltaMode === 2) delta *= Math.max(1, pageWidth);
  return delta;
}

const TAB_DRAG_START_PX = 5;
const TAB_EDGE_SCROLL_PX = 36;
const TAB_EDGE_SCROLL_STEP = 16;

// 页面铺满整个窗口:越出它就是到了窗口外。
function windowViewport() {
  return { width: window.innerWidth, height: window.innerHeight };
}

function PreviewTabScrollbar({ scrollRef, onOverflowChange }) {
  const dragRef = useRef(null);
  const cleanupDragRef = useRef(null);
  const [metrics, setMetrics] = useState({ overflow: false, left: 0, width: 0 });

  const updateMetrics = useCallback(() => {
    const el = scrollRef.current;
    if (!el) return;
    const client = el.clientWidth;
    const scroll = el.scrollWidth;
    const overflow = previewTabListOverflows({
      clientWidth: client,
      scrollWidth: scroll,
    });
    onOverflowChange?.(overflow);
    if (!overflow) {
      setMetrics((prev) => (
        !prev.overflow && prev.left === 0 && prev.width === 0
          ? prev
          : { overflow: false, left: 0, width: 0 }
      ));
      return;
    }
    const maxScroll = Math.max(1, scroll - client);
    const width = Math.max(24, Math.round((client / scroll) * client));
    const maxLeft = Math.max(0, client - width);
    const left = Math.round((el.scrollLeft / maxScroll) * maxLeft);
    setMetrics((prev) => (
      prev.overflow && prev.left === left && prev.width === width
        ? prev
        : { overflow: true, left, width }
    ));
  }, [onOverflowChange, scrollRef]);

  useEffect(() => {
    const el = scrollRef.current;
    if (!el) return undefined;
    updateMetrics();
    el.addEventListener('scroll', updateMetrics, { passive: true });
    const resizeObserver = typeof ResizeObserver !== 'undefined'
      ? new ResizeObserver(updateMetrics)
      : null;
    resizeObserver?.observe(el);
    return () => {
      el.removeEventListener('scroll', updateMetrics);
      resizeObserver?.disconnect();
    };
  }, [scrollRef, updateMetrics]);

  useEffect(() => {
    updateMetrics();
  });

  useEffect(() => () => {
    cleanupDragRef.current?.();
  }, []);

  const onPointerDown = useCallback((event) => {
    const el = scrollRef.current;
    if (!el || !metrics.overflow) return;
    event.preventDefault();
    cleanupDragRef.current?.();
    const rect = event.currentTarget.getBoundingClientRect();
    const thumb = event.currentTarget.querySelector('.ace-preview-details-tab-scrollbar-thumb');
    const thumbRect = thumb?.getBoundingClientRect();
    const onThumb = thumbRect
      && event.clientX >= thumbRect.left
      && event.clientX <= thumbRect.right;
    const pointerOffset = onThumb && thumbRect
      ? event.clientX - thumbRect.left
      : metrics.width / 2;
    dragRef.current = {
      trackLeft: rect.left,
      trackWidth: rect.width,
      thumbWidth: metrics.width,
      pointerOffset,
    };
    document.body.classList.add('ace-tab-scroll-dragging');
    const onMove = (moveEvent) => {
      const drag = dragRef.current;
      if (!drag) return;
      const maxLeft = Math.max(1, drag.trackWidth - drag.thumbWidth);
      const nextLeft = Math.min(
        Math.max(0, moveEvent.clientX - drag.trackLeft - drag.pointerOffset),
        maxLeft,
      );
      const maxScroll = Math.max(1, el.scrollWidth - el.clientWidth);
      el.scrollLeft = (nextLeft / maxLeft) * maxScroll;
    };
    const onUp = () => {
      dragRef.current = null;
      document.body.classList.remove('ace-tab-scroll-dragging');
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onUp);
      window.removeEventListener('pointercancel', onUp);
      cleanupDragRef.current = null;
    };
    cleanupDragRef.current = onUp;
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
    onMove(event);
  }, [metrics.overflow, metrics.width, scrollRef]);

  if (!metrics.overflow) return null;

  return (
    <div
      className="ace-preview-details-tab-scrollbar"
      data-ace-no-window-drag="true"
      aria-hidden="true"
      onPointerDown={onPointerDown}
    >
      <div
        className="ace-preview-details-tab-scrollbar-thumb"
        style={{
          transform: `translateX(${metrics.left}px)`,
          width: `${metrics.width}px`,
        }}
      />
    </div>
  );
}

export function PreviewDetailsPanel({
  owner,
  api,
  sessionId,
  cwd,
  workspaceCwd = cwd,
  tabs = [],
  activeTab = null,
  changeGroups = [],
  changeSummary = null,
  sessionChangesReady = true,
  turnChangeSets = [],
  maximized = false,
  presenting = false,
  busy = false,
  selectionContexts = [],
  // 当前页签右侧的列表(文件树 / 变更列表),由 ChatView 渲染好传进来;listVisible 为假时
  // 只是藏起来,不卸载。listCollapsible:当前页签的列表能开合;为真时页签栏右端固定有一个
  // 列表按钮,展开 / 收起都点它(列表自己的头部不再放这个按钮)。
  listPane = null,
  listVisible = false,
  listCollapsible = false,
  listWidth = 280,
  onListResizeStart,
  onListResizeKeyDown,
  // 页签栏操作区第一个按钮:「在新窗口中打开 / 放回主窗口」。面板窗口自己画标题条时由窗口外壳放在
  // 最小化按钮左边,这里不传。
  panelWindowAction = null,
  // 面板窗口没有系统标题栏时页签栏就是标题条:空白处拖动窗口、双击最大化,右边留出一段
  // 页签占不到的空隙。{ onDragStart(event), onToggleMaximize() }
  windowChrome = null,
  onActivateTab,
  onCloseTab,
  onCloseOthers,
  onCloseToRight,
  onCloseAll,
  // 最近关闭、还能重新打开的页签(最近关的在前,见 lib/closedPreviewTabs.js);
  // onReopenClosedTab(id, { replaceKey }) id 为空重新打开最近关的那个。
  reopenableTabs = [],
  onReopenClosedTab,
  onRefreshTab,
  onEditFileTab,
  onReorderTab,
  // 把页签拖到窗口外松手:整个面板拉出成独立窗口。(tabKey, position) position 是新窗口左上角
  // 的屏幕坐标,可能为 null。只在主窗口、面板还能拉出时传。
  onDragTabOutOfWindow = null,
  onToggleMaximize,
  onTogglePresentation,
  onToggleSidePanelList,
  onOpenBrowser,
  onRetargetSimulatorTab,
  onHide,
  // 加号:开一个空白页签。空白页签里的卡片回调都带上该页签的 key,目标内容接替它;
  // 传 null 的卡片禁用。
  onOpenNewTab,
  // 加号右边箭头菜单的「打开外部文件」:选一个文件(可以在工作区以外)在「文件」页签打开。
  // 传 null 时不显示箭头。
  onOpenExternalFile = null,
  onNewTabFile = null,
  onNewTabSlides = null,
  onNewTabTerminal = null,
  onNewTabSideChat = null,
  onNewTabChanges = null,
  onNewTabBrowser = null,
  newTabBrowserAvailable = false,
  onTerminalTabChange,
  // 侧边聊天页签的内容由 ChatView 渲染好传进来(只在该页签激活时非空)。
  sideChatContent = null,
  agentBrowserActive = false,
  nativeSurfacesVisible = true,
  onAddBrowserContext,
  onSelectChangeFile,
  onSelectGitChangeFile,
  onOpenFilePreview,
  onLocateFile,
  browserRecentFiles = [],
  onReplaceBrowserTabWithFile,
  // 后台任务页签的内容由 ChatView 渲染好传进来(只在该页签激活时非空)。
  backgroundTasksContent = null,
}) {
  const tabListRef = useRef(null);
  const [fileActionsHost, setFileActionsHost] = useState(null);
  const { panelRef, zoom: textZoom } = usePreviewTextZoom(owner);
  const tabDragRef = useRef(null);
  const tabAutoScrollFrameRef = useRef(null);
  const suppressTabClickRef = useRef(false);
  const [tabDragState, setTabDragState] = useState(null);
  const [tabDragGhost, setTabDragGhost] = useState(null);
  const [tabsOverflow, setTabsOverflow] = useState(false);
  const addGroupRef = useRef(null);
  const [addMenuOpen, setAddMenuOpen] = useState(false);
  const [wrapPreview, setWrapPreview] = useWorkbenchState(owner, 'fileWrap', false);
  useWorkbenchScroll(owner, 'previewTabScroll', tabListRef, tabs.length);
  const active = activeTab || tabs[0] || null;

  useAppShortcuts({
    revealPreviewFile: () => {
      if (active?.type !== PREVIEW_TAB_TYPES.FILE || !onLocateFile
          || !panelRef.current?.getClientRects().length) return false;
      onLocateFile({ cwd: active.cwd || cwd, path: active.path });
    },
  });

  // 预览标签右键菜单复用全局 DesktopContextMenu:菜单项命中 close_* action 后,
  // 由 DesktopContextMenu 通过 DESKTOP_CONTEXT_ACTION_EVENT 派发回来,这里执行关闭逻辑。
  useEffect(() => {
    const handler = (event) => {
      const detail = event.detail || {};
      const { action, target } = detail;
      if (action === DESKTOP_CONTEXT_ACTIONS.SHOW_IN_FILE_LIST) {
        if (detail.handled || !target?.element || !panelRef.current?.contains(target.element)) return;
        detail.handled = true; // Outside-workspace files are intentionally silent.
        if (target.type === 'preview-tab') {
          const tab = tabs.find((item) => item.key === target.key);
          if (tab?.type === PREVIEW_TAB_TYPES.FILE) onLocateFile?.({ cwd: tab.cwd || cwd, path: tab.path });
        } else if (target.type === 'preview') {
          onLocateFile?.({ cwd: target.cwd || cwd, path: target.path });
        }
        return;
      }
      if (action === DESKTOP_CONTEXT_ACTIONS.TOGGLE_PREVIEW_PRESENTATION) {
        if (target?.element !== panelRef.current || !onTogglePresentation) return;
        detail.handled = true;
        onTogglePresentation();
        return;
      }
      if (target?.type !== 'preview-tab') return;
      const tabKey = target.key;
      if (!tabKey) return;
      if (action === DESKTOP_CONTEXT_ACTIONS.CLOSE_PREVIEW_TAB) {
        detail.handled = true;
        onCloseTab?.(tabKey);
      } else if (action === DESKTOP_CONTEXT_ACTIONS.CLOSE_OTHER_PREVIEW_TABS) {
        detail.handled = true;
        onCloseOthers?.(tabKey);
      } else if (action === DESKTOP_CONTEXT_ACTIONS.CLOSE_PREVIEW_TABS_TO_RIGHT) {
        detail.handled = true;
        onCloseToRight?.(tabKey);
      } else if (action === DESKTOP_CONTEXT_ACTIONS.CLOSE_ALL_PREVIEW_TABS) {
        detail.handled = true;
        onCloseAll?.();
      } else if (action === DESKTOP_CONTEXT_ACTIONS.REOPEN_CLOSED_PREVIEW_TAB) {
        detail.handled = true;
        void onReopenClosedTab?.();
      }
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, [cwd, tabs, onLocateFile, onCloseAll, onCloseOthers, onCloseTab, onCloseToRight, onReopenClosedTab, onTogglePresentation, panelRef]);

  const renderedBody = useMemo(() => {
    if (!active) return null;
    if (active.type === PREVIEW_TAB_TYPES.BROWSER) {
      return (
        <AgentBrowserPanel
          key={active.pageId}
          pageId={active.pageId}
          api={api}
          sessionId={sessionId}
          agentActive={agentBrowserActive && active.pageId === agentBrowserActive}
          surfaceEnabled={nativeSurfacesVisible}
          onAddContext={onAddBrowserContext}
          recentFiles={browserRecentFiles}
          onOpenRecentFile={onReplaceBrowserTabWithFile
            ? (path) => onReplaceBrowserTabWithFile(active.key, path)
            : undefined}
        />
      );
    }
    if (active.type === PREVIEW_TAB_TYPES.BACKGROUND_TASKS) {
      return backgroundTasksContent;
    }
    if (active.type === PREVIEW_TAB_TYPES.SIDE_CHAT) {
      return sideChatContent;
    }
    if (active.type === PREVIEW_TAB_TYPES.NEW_TAB) {
      const tabKey = active.key;
      return (
        <PreviewNewTab
          key={tabKey}
          api={api}
          browserAvailable={newTabBrowserAvailable}
          onOpenFile={onNewTabFile && (() => onNewTabFile(tabKey))}
          onOpenSlides={onNewTabSlides && ((theme) => onNewTabSlides(tabKey, theme))}
          onOpenTerminal={onNewTabTerminal && ((shellId) => onNewTabTerminal(tabKey, shellId))}
          onOpenSideChat={onNewTabSideChat && (() => onNewTabSideChat(tabKey))}
          onOpenChanges={onNewTabChanges && (() => onNewTabChanges(tabKey))}
          onOpenBrowser={onNewTabBrowser && (() => onNewTabBrowser(tabKey))}
          recentlyClosed={reopenableTabs.slice(0, RECENTLY_CLOSED_ROWS).map((record) => ({
            id: record.id,
            label: closedPreviewTabLabel(record),
            icon: <ClosedTabIcon record={record} />,
          }))}
          onReopenClosed={onReopenClosedTab && ((id) => onReopenClosedTab(id, { replaceKey: tabKey }))}
        />
      );
    }
    if (active.type === PREVIEW_TAB_TYPES.TERMINAL) {
      const ptyId = active.ptyId;
      return (
        <Suspense fallback={null}>
          <PreviewTerminal
            key={ptyId}
            ptyId={ptyId}
            onTitle={(title) => onTerminalTabChange?.(ptyId, { title })}
            onExit={() => onTerminalTabChange?.(ptyId, { exited: true })}
          />
        </Suspense>
      );
    }
    if (active.type === PREVIEW_TAB_TYPES.SIMULATOR) {
      return (
        <IosSimulatorPanel
          key={active.key}
          api={api}
          sessionId={active.sessionId}
          udid={active.udid || ''}
          onSelectDevice={(udid, title) => onRetargetSimulatorTab?.(active.key, udid, title)}
        />
      );
    }
    if (active.type === PREVIEW_TAB_TYPES.SESSION_CHANGES) {
      const scopedChanges = resolveSessionChangesTabContent(active, {
        changeGroups,
        changeSummary,
        turnChangeSets,
      });
      return (
        <SessionChangeDetails
          owner={owner}
          viewKey={active.key}
          ready={sessionChangesReady}
          key={active.key}
          groups={scopedChanges.groups}
          summary={scopedChanges.summary}
          cwd={cwd}
          expandedFile={active.expandedFile || ''}
          expandedFileRevision={active.expandedFileRevision || 0}
          reloadRevision={active.reloadRevision || 0}
          onSelectFile={(filePath) => onSelectChangeFile?.(
            filePath,
            scopedChanges.turnUserMessageId,
          )}
          onOpenFilePreview={onOpenFilePreview}
          onRefresh={() => onRefreshTab?.(active.key)}
        />
      );
    }
    if (active.type === PREVIEW_TAB_TYPES.GIT_CHANGES) {
      return (
        <GitChangeDetails
          key={active.key}
          owner={owner}
          api={api}
          cwd={active.cwd || cwd}
          base={active.base || ''}
          expandedFile={active.expandedFile || ''}
          expandedFileRevision={active.expandedFileRevision || 0}
          reloadRevision={active.reloadRevision || 0}
          busy={busy}
          onSelectFile={onSelectGitChangeFile}
          onOpenFilePreview={onOpenFilePreview}
          onRefresh={() => onRefreshTab?.(active.key)}
        />
      );
    }
    if (active.type === PREVIEW_TAB_TYPES.FILE && !active.path) {
      return <div className="ace-preview-files-empty">选择一个文件</div>;
    }
    const activeCwd = active.type === PREVIEW_TAB_TYPES.FILE ? (active.cwd || cwd) : cwd;
    return (
      <FilePreviewContent
        actionsHost={fileActionsHost}
        textZoom={textZoom}
        key={active.key}
        owner={owner}
        api={api}
        sessionId={sessionId}
        cwd={activeCwd}
        path={active.path}
        focusLine={active.line || null}
        focusLineRevision={active.lineRevision || 0}
        reloadRevision={active.reloadRevision || 0}
        wrapPreview={wrapPreview}
        selectionContexts={selectionContexts}
        editState={active.edit || null}
        onEditStateChange={(patch) => onEditFileTab?.(active.key, patch)}
        onToggleWrapPreview={() => setWrapPreview((prev) => !prev)}
        onOpenBrowser={onOpenBrowser}
        onOpenFile={onOpenFilePreview}
        onAddContext={onAddBrowserContext}
        onRefresh={() => onRefreshTab?.(active.key)}
      />
    );
  }, [active, agentBrowserActive, api, backgroundTasksContent, browserRecentFiles, busy, changeGroups, changeSummary, cwd, fileActionsHost, nativeSurfacesVisible, newTabBrowserAvailable, onAddBrowserContext, onEditFileTab, onNewTabBrowser, onNewTabChanges, onNewTabFile, onNewTabSideChat, onNewTabTerminal, onOpenBrowser, onOpenFilePreview, onRefreshTab, onReopenClosedTab, onReplaceBrowserTabWithFile, onRetargetSimulatorTab, onSelectChangeFile, onSelectGitChangeFile, onTerminalTabChange, owner, reopenableTabs, selectionContexts, sessionChangesReady, sessionId, setWrapPreview, sideChatContent, textZoom, turnChangeSets, wrapPreview]);

  const handleTabWheel = useCallback((event) => {
    const el = tabListRef.current;
    if (!el) return;
    const maxScroll = Math.max(0, el.scrollWidth - el.clientWidth);
    if (maxScroll <= 1) return;
    const delta = wheelDeltaForTabs(event, el.clientWidth);
    if (!delta) return;
    const previous = el.scrollLeft;
    const next = Math.min(Math.max(0, previous + delta), maxScroll);
    if (next === previous) return;
    event.preventDefault();
    el.scrollLeft = next;
  }, []);

  const stopTabAutoScroll = useCallback(() => {
    if (tabAutoScrollFrameRef.current != null) {
      window.cancelAnimationFrame(tabAutoScrollFrameRef.current);
      tabAutoScrollFrameRef.current = null;
    }
  }, []);

  const suppressNextTabClick = useCallback(() => {
    suppressTabClickRef.current = true;
    window.setTimeout(() => {
      suppressTabClickRef.current = false;
    }, 0);
  }, []);

  const updateTabDragGhost = useCallback((clientX, clientY) => {
    const drag = tabDragRef.current;
    if (!drag?.dragging) return;
    setTabDragGhost({
      left: clientX - drag.offsetX,
      top: clientY - drag.offsetY,
      width: drag.width,
      label: drag.label,
      isFileTab: drag.isFileTab,
      path: drag.path,
    });
  }, []);

  const insertionTargetForPointer = useCallback((clientX) => {
    const list = tabListRef.current;
    if (!list) return null;
    const tabEls = Array.from(list.querySelectorAll('.ace-preview-details-tab[data-preview-tab-key]'));
    if (tabEls.length === 0) return null;

    const firstRect = tabEls[0].getBoundingClientRect();
    if (clientX <= firstRect.left) {
      return { targetKey: tabEls[0].dataset.previewTabKey, placement: 'before' };
    }

    const lastEl = tabEls[tabEls.length - 1];
    const lastRect = lastEl.getBoundingClientRect();
    if (clientX >= lastRect.right) {
      return { targetKey: lastEl.dataset.previewTabKey, placement: 'after' };
    }

    for (const tabEl of tabEls) {
      const rect = tabEl.getBoundingClientRect();
      if (clientX >= rect.left && clientX <= rect.right) {
        return {
          targetKey: tabEl.dataset.previewTabKey,
          placement: clientX < rect.left + rect.width / 2 ? 'before' : 'after',
        };
      }
    }

    for (const tabEl of tabEls) {
      const rect = tabEl.getBoundingClientRect();
      if (clientX < rect.left + rect.width / 2) {
        return { targetKey: tabEl.dataset.previewTabKey, placement: 'before' };
      }
    }
    return { targetKey: lastEl.dataset.previewTabKey, placement: 'after' };
  }, []);

  const updateDragTarget = useCallback((clientX) => {
    const drag = tabDragRef.current;
    if (!drag) return;
    const target = insertionTargetForPointer(clientX);
    if (!target) return;
    drag.targetKey = target.targetKey;
    drag.placement = target.placement;
    setTabDragState({
      sourceKey: drag.sourceKey,
      targetKey: target.targetKey,
      placement: target.placement,
    });
  }, [insertionTargetForPointer]);

  const ensureTabAutoScroll = useCallback(() => {
    if (tabAutoScrollFrameRef.current != null) return;
    const tick = () => {
      const drag = tabDragRef.current;
      if (!drag?.dragging || !drag.autoScrollDir) {
        tabAutoScrollFrameRef.current = null;
        return;
      }
      const list = tabListRef.current;
      if (list) {
        list.scrollLeft += drag.autoScrollDir * TAB_EDGE_SCROLL_STEP;
        updateDragTarget(drag.lastClientX);
      }
      tabAutoScrollFrameRef.current = window.requestAnimationFrame(tick);
    };
    tabAutoScrollFrameRef.current = window.requestAnimationFrame(tick);
  }, [updateDragTarget]);

  const updateTabAutoScroll = useCallback((clientX) => {
    const drag = tabDragRef.current;
    const list = tabListRef.current;
    if (!drag || !list) return;
    const rect = list.getBoundingClientRect();
    let dir = 0;
    if (clientX < rect.left + TAB_EDGE_SCROLL_PX && list.scrollLeft > 0) dir = -1;
    else if (
      clientX > rect.right - TAB_EDGE_SCROLL_PX
      && list.scrollLeft < list.scrollWidth - list.clientWidth - 1
    ) dir = 1;
    drag.autoScrollDir = dir;
    if (dir) ensureTabAutoScroll();
  }, [ensureTabAutoScroll]);

  // 拖动中指针到了窗口外(面板能拉出时):松手就是拉出整个面板,不显示插入位置、也不滚页签栏。
  const trackTabDragMove = useCallback((moveEvent) => {
    const drag = tabDragRef.current;
    if (!drag) return;
    updateTabDragGhost(moveEvent.clientX, moveEvent.clientY);
    if (onDragTabOutOfWindow && pointerOutsideWindow(moveEvent, windowViewport())) {
      drag.autoScrollDir = 0;
      if (drag.outside) return;
      drag.outside = true;
      setTabDragState({ sourceKey: drag.sourceKey, targetKey: null, placement: 'before' });
      return;
    }
    drag.outside = false;
    updateDragTarget(moveEvent.clientX);
    updateTabAutoScroll(moveEvent.clientX);
  }, [onDragTabOutOfWindow, updateDragTarget, updateTabAutoScroll, updateTabDragGhost]);

  // releaseEvent:松手的那个事件。落在窗口外时拉出整个面板(同步调用,浏览器里打开窗口要趁
  // 这次按键的用户操作还有效),否则按落点排序。
  const finishTabDrag = useCallback((commit, releaseEvent = null) => {
    const drag = tabDragRef.current;
    if (!drag) return;
    drag.cleanup?.();
    tabDragRef.current = null;
    document.body.classList.remove('ace-preview-tab-reordering');
    setTabDragState(null);
    setTabDragGhost(null);
    if (drag.dragging) suppressNextTabClick();
    if (!commit || !drag.dragging) return;
    if (onDragTabOutOfWindow && releaseEvent && pointerOutsideWindow(releaseEvent, windowViewport())) {
      onDragTabOutOfWindow(drag.sourceKey, detachedPanelWindowPosition(releaseEvent, drag));
      return;
    }
    if (drag.targetKey) onReorderTab?.(drag.sourceKey, drag.targetKey, drag.placement || 'before');
  }, [onDragTabOutOfWindow, onReorderTab, suppressNextTabClick]);

  const handleTabPointerDown = useCallback((event, tabKey) => {
    if (event.button !== 0) return;
    if (tabDragRef.current) return;
    if (event.target?.closest?.('.ace-preview-details-tab-close')) return;

    finishTabDrag(false);
    const tab = tabs.find((item) => item.key === tabKey);
    if (!tab) return;
    const pointerId = event.pointerId;
    const pointerTarget = event.currentTarget;
    const rect = pointerTarget.getBoundingClientRect();
    const label = tabLabel(tab);
    const isFileTab = tab.type === PREVIEW_TAB_TYPES.FILE;
    try {
      pointerTarget.setPointerCapture?.(pointerId);
    } catch {
      // Best effort only; window-level listeners below still own the drag.
    }

    const cleanup = () => {
      stopTabAutoScroll();
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onUp);
      window.removeEventListener('pointercancel', onCancel);
      try {
        pointerTarget.releasePointerCapture?.(pointerId);
      } catch {
        // The pointer may already be released if the element unmounted.
      }
    };

    const beginDragIfNeeded = (moveEvent) => {
      const drag = tabDragRef.current;
      if (!drag || drag.dragging) return true;
      const dx = moveEvent.clientX - drag.startX;
      const dy = moveEvent.clientY - drag.startY;
      if (Math.hypot(dx, dy) < TAB_DRAG_START_PX) return false;
      drag.dragging = true;
      document.body.classList.add('ace-preview-tab-reordering');
      setTabDragState({
        sourceKey: drag.sourceKey,
        targetKey: drag.sourceKey,
        placement: 'before',
      });
      updateTabDragGhost(moveEvent.clientX, moveEvent.clientY);
      return true;
    };

    function onMove(moveEvent) {
      const drag = tabDragRef.current;
      if (!drag || moveEvent.pointerId !== pointerId) return;
      drag.lastClientX = moveEvent.clientX;
      if (!beginDragIfNeeded(moveEvent)) return;
      moveEvent.preventDefault();
      trackTabDragMove(moveEvent);
    }

    function onUp(upEvent) {
      const drag = tabDragRef.current;
      if (!drag || upEvent.pointerId !== pointerId) return;
      if (drag.dragging) upEvent.preventDefault();
      finishTabDrag(true, upEvent);
    }

    function onCancel(cancelEvent) {
      const drag = tabDragRef.current;
      if (!drag || cancelEvent.pointerId !== pointerId) return;
      finishTabDrag(false);
    }

    tabDragRef.current = {
      sourceKey: tabKey,
      targetKey: tabKey,
      placement: 'before',
      startX: event.clientX,
      startY: event.clientY,
      lastClientX: event.clientX,
      offsetX: event.clientX - rect.left,
      offsetY: event.clientY - rect.top,
      width: Math.max(104, rect.width || (rect.right - rect.left) || 104),
      label,
      isFileTab,
      path: isFileTab ? (tab.path || '') : '',
      dragging: false,
      outside: false,
      autoScrollDir: 0,
      cleanup,
    };
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onCancel);
  }, [
    finishTabDrag,
    stopTabAutoScroll,
    tabs,
    trackTabDragMove,
    updateTabDragGhost,
  ]);

  const handleTabMouseDown = useCallback((event, tabKey) => {
    if (event.button === 1) {
      // Middle mouse button: suppress the browser's autoscroll cursor.
      // The actual close is triggered on auxclick (see tab button below);
      // preventDefault on mousedown only blocks the default autoscroll
      // action and does not prevent the subsequent auxclick from firing.
      event.preventDefault();
      return;
    }
    if (event.button !== 0) return;
    if (tabDragRef.current) return;
    if (event.target?.closest?.('.ace-preview-details-tab-close')) return;

    finishTabDrag(false);
    const tab = tabs.find((item) => item.key === tabKey);
    if (!tab) return;
    const rect = event.currentTarget.getBoundingClientRect();
    const label = tabLabel(tab);
    const isFileTab = tab.type === PREVIEW_TAB_TYPES.FILE;

    const cleanup = () => {
      stopTabAutoScroll();
      window.removeEventListener('mousemove', onMove);
      window.removeEventListener('mouseup', onUp);
    };

    const beginDragIfNeeded = (moveEvent) => {
      const drag = tabDragRef.current;
      if (!drag || drag.dragging) return true;
      const dx = moveEvent.clientX - drag.startX;
      const dy = moveEvent.clientY - drag.startY;
      if (Math.hypot(dx, dy) < TAB_DRAG_START_PX) return false;
      drag.dragging = true;
      document.body.classList.add('ace-preview-tab-reordering');
      setTabDragState({
        sourceKey: drag.sourceKey,
        targetKey: drag.sourceKey,
        placement: 'before',
      });
      updateTabDragGhost(moveEvent.clientX, moveEvent.clientY);
      return true;
    };

    function onMove(moveEvent) {
      const drag = tabDragRef.current;
      if (!drag) return;
      drag.lastClientX = moveEvent.clientX;
      if (!beginDragIfNeeded(moveEvent)) return;
      moveEvent.preventDefault();
      trackTabDragMove(moveEvent);
    }

    function onUp(upEvent) {
      const drag = tabDragRef.current;
      if (!drag) return;
      if (drag.dragging) upEvent.preventDefault();
      finishTabDrag(true, upEvent);
    }

    tabDragRef.current = {
      sourceKey: tabKey,
      targetKey: tabKey,
      placement: 'before',
      startX: event.clientX,
      startY: event.clientY,
      lastClientX: event.clientX,
      offsetX: event.clientX - rect.left,
      offsetY: event.clientY - rect.top,
      width: Math.max(104, rect.width || (rect.right - rect.left) || 104),
      label,
      isFileTab,
      path: isFileTab ? (tab.path || '') : '',
      dragging: false,
      outside: false,
      autoScrollDir: 0,
      cleanup,
    };
    window.addEventListener('mousemove', onMove);
    window.addEventListener('mouseup', onUp);
  }, [
    finishTabDrag,
    stopTabAutoScroll,
    tabs,
    trackTabDragMove,
    updateTabDragGhost,
  ]);

  useEffect(() => () => {
    const drag = tabDragRef.current;
    drag?.cleanup?.();
    tabDragRef.current = null;
    document.body.classList.remove('ace-preview-tab-reordering');
    stopTabAutoScroll();
  }, [stopTabAutoScroll]);

  useLayoutEffect(() => {
    const el = tabListRef.current;
    if (!el || !active?.key) return;
    const activeTabEl = el.querySelector('.ace-preview-details-tab[aria-selected="true"]');
    if (!activeTabEl) return;
    const next = scrollLeftForVisibleTab({
      scrollLeft: el.scrollLeft,
      clientWidth: el.clientWidth,
      scrollWidth: el.scrollWidth,
      tabOffsetLeft: activeTabEl.offsetLeft,
      tabOffsetWidth: activeTabEl.offsetWidth,
    });
    if (next !== el.scrollLeft) el.scrollLeft = next;
  }, [active?.key, tabs]);

  if (!active || tabs.length === 0) return null;

  // 面板窗口里页签栏兼作标题条:按在空白处(不是页签、按钮、滚动条)拖动窗口,双击最大化 / 还原。
  const handleStripMouseDown = (event) => {
    if (event.button !== 0 || isInteractiveTarget(event.target)) return;
    event.preventDefault();
    if (event.detail >= 2) windowChrome?.onToggleMaximize?.();
    else windowChrome?.onDragStart?.(event);
  };

  // 加号不弹菜单:直接开一个空白页签,由页签里的卡片选要打开什么。
  const addButton = (
    <button
      type="button"
      className="ace-preview-details-add"
      title="新标签页"
      aria-label="新标签页"
      onClick={() => onOpenNewTab?.()}
    >
      <VsIcon name="add" size={16} />
    </button>
  );
  // 加号右边并排的箭头(与底部控制台加号旁的下拉同一形态),加号本身的行为不变。
  const addControls = onOpenExternalFile ? (
    <div ref={addGroupRef} className="ace-preview-details-add-group">
      {addButton}
      <button
        type="button"
        className="ace-preview-details-add-caret"
        title="更多打开方式"
        aria-label="更多打开方式"
        aria-haspopup="menu"
        aria-expanded={addMenuOpen}
        onClick={() => setAddMenuOpen((value) => !value)}
      >
        <VsIcon name="expandDown" size={12} />
      </button>
      {addMenuOpen && (
        <AnchoredMenu
          anchorRef={addGroupRef}
          onClose={() => setAddMenuOpen(false)}
          width={184}
          className="ace-console-shell-menu"
          role="menu"
        >
          <button
            type="button"
            role="menuitem"
            className="ace-console-shell-item"
            onClick={() => {
              setAddMenuOpen(false);
              onOpenExternalFile();
            }}
          >
            <VsIcon name="folderOpen" size={14} className="shrink-0" />
            <span className="ace-console-shell-label">打开外部文件</span>
          </button>
        </AnchoredMenu>
      )}
    </div>
  ) : addButton;

  return (
    <div ref={panelRef} className="ace-preview-details-panel" data-maximized={maximized ? 'true' : 'false'}
      data-preview-presentation={onTogglePresentation ? (presenting ? 'active' : 'available') : undefined}
      style={{ '--ace-preview-text-zoom': textZoom }}>
      <div
        className="ace-preview-details-tabs"
        data-window-chrome={windowChrome ? 'true' : undefined}
        onMouseDown={windowChrome ? handleStripMouseDown : undefined}
      >
        <div
          className={clsx(
            'ace-preview-details-tab-scroll-shell',
            !tabsOverflow && 'is-add-inline',
          )}
          onWheel={handleTabWheel}
        >
          <div ref={tabListRef} className="ace-preview-details-tab-list" role="tablist" aria-label="预览标签页">
            {tabs.map((tab, tabIndex) => {
              const selected = active.key === tab.key;
              const label = tabLabel(tab);
              const isFileTab = tab.type === PREVIEW_TAB_TYPES.FILE;
              const hasFile = isFileTab && !!tab.path;
              const isBrowserTab = tab.type === PREVIEW_TAB_TYPES.BROWSER;
              const isSimulatorTab = tab.type === PREVIEW_TAB_TYPES.SIMULATOR;
              const typeIcon = TAB_TYPE_ICONS[tab.type];
              const dirty = previewTabHasUnsavedDraft(tab);
              const tabAbsolutePath = hasFile
                ? previewAbsolutePath({ cwd: tab.cwd || cwd || '', path: tab.path || '' })
                : '';
              return (
                <button
                  key={tab.key}
                  type="button"
                  role="tab"
                  aria-selected={selected}
                  data-preview-tab-key={tab.key}
                  data-desktop-preview-tab-key={tab.key}
                  data-desktop-preview-tab-type={isFileTab ? 'file' : tab.type}
                  data-desktop-preview-tab-path={hasFile ? tab.path : undefined}
                  data-desktop-preview-tab-absolute-path={hasFile ? tabAbsolutePath : undefined}
                  data-desktop-preview-tab-has-others={tabs.length > 1 ? 'true' : 'false'}
                  data-desktop-preview-tab-has-right={tabIndex < tabs.length - 1 ? 'true' : 'false'}
                  data-desktop-preview-tab-can-reopen={reopenableTabs.length > 0 ? 'true' : 'false'}
                  data-preview-tab-dirty={dirty ? 'true' : undefined}
                  className={clsx(
                    'ace-preview-details-tab',
                    selected && 'is-active',
                    tabDragState?.sourceKey === tab.key && 'is-dragging',
                    tabDragState?.targetKey === tab.key
                      && tabDragState.placement === 'before'
                      && 'is-drop-before',
                    tabDragState?.targetKey === tab.key
                      && tabDragState.placement === 'after'
                      && 'is-drop-after',
                  )}
                  title={tabAbsolutePath || tab.path || label}
                  onPointerDown={(event) => handleTabPointerDown(event, tab.key)}
                  onMouseDown={(event) => handleTabMouseDown(event, tab.key)}
                  onAuxClick={(event) => {
                    if (event.button === 1) {
                      event.preventDefault();
                      onCloseTab?.(tab.key);
                    }
                  }}
                  onClick={(event) => {
                    if (suppressTabClickRef.current) {
                      event.preventDefault();
                      event.stopPropagation();
                      return;
                    }
                    onActivateTab?.(tab.key);
                  }}
                >
                  {hasFile && (
                    <FileTypeIcon
                      path={tab.path}
                      fallback="BlankPage"
                      size={16}
                      className="ace-preview-details-tab-icon"
                    />
                  )}
                  {isFileTab && !hasFile && (
                    <VsIcon name="folderOpen" size={16} className="ace-preview-details-tab-icon" />
                  )}
                  {isBrowserTab && (
                    <BrowserTabIcon favicon={tab.favicon} />
                  )}
                  {isSimulatorTab && (
                    <IosSimulatorIcon size={16} className="ace-preview-details-tab-icon" />
                  )}
                  {typeIcon && (
                    <VsIcon name={typeIcon} size={16} className="ace-preview-details-tab-icon" />
                  )}
                  <span className="ace-preview-details-tab-label">{label}</span>
                  {dirty && <span className="ace-preview-details-tab-dirty-dot" aria-hidden="true" />}
                  {selected && (
                    <span
                      role="button"
                      tabIndex={-1}
                      className="ace-preview-details-tab-close"
                      title="关闭标签页"
                      aria-label={`关闭 ${label}`}
                      onPointerDown={(event) => {
                        event.stopPropagation();
                      }}
                      onMouseDown={(event) => {
                        event.stopPropagation();
                      }}
                      onClick={(event) => {
                        event.preventDefault();
                        event.stopPropagation();
                        onCloseTab?.(tab.key);
                      }}
                    >
                      <VsIcon name="close" size={15} />
                    </span>
                  )}
                </button>
              );
            })}
          </div>
          {!tabsOverflow && addControls}
          <PreviewTabScrollbar
            scrollRef={tabListRef}
            onOverflowChange={setTabsOverflow}
          />
        </div>
        {tabsOverflow && addControls}
        {windowChrome && <div className="ace-preview-details-drag-gap" aria-hidden="true" />}
        <div className="ace-preview-details-actions">
          {panelWindowAction && (
            <PanelWindowButton action={panelWindowAction} className="ace-preview-details-action" size={16} />
          )}
          {onToggleMaximize && (
            <button
              type="button"
              className="ace-preview-details-action"
              onClick={onToggleMaximize}
              title={maximized ? '还原预览面板' : '最大化预览面板'}
              aria-label={maximized ? '还原预览面板' : '最大化预览面板'}
              aria-pressed={maximized}
            >
              <VsIcon name={maximized ? 'screenNormal' : 'screenFull'} size={14} />
            </button>
          )}
          {onHide && (
            <button
              type="button"
              className="ace-preview-details-action"
              onClick={onHide}
              title="隐藏详情面板"
              aria-label="隐藏详情面板"
            >
              <VsIcon name="close" size={14} />
            </button>
          )}
          {listCollapsible && onToggleSidePanelList && (
            <button
              type="button"
              className="ace-preview-details-action ace-list-panel-toggle"
              onClick={onToggleSidePanelList}
              title={listVisible ? '收起列表' : '展开列表'}
              aria-label={listVisible ? '收起列表' : '展开列表'}
              aria-expanded={listVisible ? 'true' : 'false'}
              aria-pressed={listVisible ? 'true' : 'false'}
            >
              <VsIcon name="listPanel" size={16} />
            </button>
          )}
        </div>
      </div>
      <div className="ace-preview-details-main">
        <div className="ace-preview-details-content">
          {active.type === PREVIEW_TAB_TYPES.FILE && active.path && (
            <div className="ace-file-detail-bar" data-desktop-open-in-explorer-kind="file"
              data-desktop-open-in-explorer-path={resolveFileLinkAbsolutePath(active.cwd || cwd, active.path)}>
              <FileBreadcrumbs api={api} workspaceCwd={workspaceCwd} cwd={active.cwd || cwd}
                path={active.path} onOpenFile={onOpenFilePreview} />
              <div className="ace-file-detail-actions" ref={setFileActionsHost} />
            </div>
          )}
          <div className="ace-preview-details-body">
            {renderedBody}
          </div>
        </div>
        {listPane && listVisible && (
          <div
            role="separator"
            aria-label="调整列表宽度"
            aria-orientation="vertical"
            tabIndex={0}
            className="ace-resize-handle ace-resize-handle-right"
            onPointerDown={onListResizeStart}
            onMouseDown={onListResizeStart}
            onKeyDown={onListResizeKeyDown}
            title="拖动调整列表宽度"
          />
        )}
        {listPane && (
          <div
            className="ace-preview-details-list"
            data-list-visible={listVisible ? 'true' : 'false'}
            style={{ width: listWidth }}
            hidden={!listVisible}
          >
            {listPane}
          </div>
        )}
      </div>
      {tabDragGhost && createPortal(
        <div
          className="ace-preview-details-tab-drag-ghost"
          data-ace-native-overlay="overlap"
          style={{
            left: tabDragGhost.left,
            top: tabDragGhost.top,
            width: tabDragGhost.width,
          }}
        >
          {tabDragGhost.isFileTab && tabDragGhost.path && (
            <FileTypeIcon
              path={tabDragGhost.path}
              fallback="BlankPage"
              size={16}
              className="ace-preview-details-tab-icon"
            />
          )}
          <span className="ace-preview-details-tab-label">{tabDragGhost.label}</span>
        </div>,
        document.body,
      )}
    </div>
  );
}
