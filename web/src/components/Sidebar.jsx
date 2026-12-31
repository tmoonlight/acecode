import { isDismissShortcut } from '../lib/shortcutBindings.js';
import { Fragment } from 'react';
// Sidebar(200px):workspace 分组 → session list。
//
// 数据源:
//   - 优先走共享 daemon 的 /api/workspaces + workspace-scoped sessions。
//   - Desktop bridge 只作为启动/注册 shared daemon 的 fallback。
//
// 收起态(view !== 'single')→ width 0,sidebar 整个折叠让出主区。

import {
  createContext,
  useCallback,
  useContext,
  useEffect,
  useId,
  useLayoutEffect,
  useMemo,
  useReducer,
  useRef,
  useState,
} from 'react';
import { createPortal } from 'react-dom';
import { beginSessionOpen } from '../lib/sessionOpenDiagnostics.js';
import { MobilePairing } from './mobilePairing/MobilePairing.jsx';
import { SidebarQuickMenu } from './SidebarQuickMenu.jsx';
import { SidebarExtensions } from './SidebarExtensions.jsx';
import { Modal } from './Modal.jsx';
import { api } from '../lib/api.js';
import { sessionWorktreeFromSources } from '../lib/sessionJump.js';
import { connection } from '../lib/connection.js';
import { channelBoundLabel, channelBoundPlatform } from '../lib/channelsSettings.js';
import { tr } from '../i18n/index.js';
import {
  DESKTOP_CONTEXT_ACTION_EVENT,
  DESKTOP_CONTEXT_ACTIONS,
  SESSION_PIN_TOGGLE_EVENT,
  CONTEXT_MENU_DELEGATE_EVENT,
  openDesktopContextMenu,
} from '../lib/desktopContextMenu.js';
import { relativeTime, clsx, formatCount } from '../lib/format.js';
import { preserveComposerFocusOnPointerDown } from '../lib/composerCaretRestore.js';
import { formatProgramVersion } from '../lib/webCoreInfo.js';
import { GIT_STATE_CHANGED_EVENT } from '../lib/gitSessionPill.js';
import {
  filterPinnedSessions,
  NO_WORKSPACE_PIN_SCOPE,
  normalizePinnedIds,
  normalizePinnedOrderItems,
  pinSessionId,
  pinPinnedOrderItem,
  pinnedSessionsForList,
  sessionPinScope,
  unpinPinnedOrderItem,
  unpinSessionId,
} from '../lib/pinnedSessions.js';
import { sessionDisplayTitle, withNewSessionDisplayTitles } from '../lib/sessionTitle.js';
import { useSessionTitleAnimation } from '../lib/useSessionTitleAnimation.js';
import { SessionTitleText } from './SessionTitleText.jsx';
import { SharedSessionBadge } from './SharedSessionBadge.jsx';
import { SidebarSharedTaskList } from './SidebarSharedTasks.jsx';
import { SidebarSectionMenu } from './SidebarSectionMenu.jsx';
import { pushTrayMenu } from '../lib/desktopTrayMenu.js';
import { desktopTaskbarBadge } from '../lib/desktopTaskbarBadge.js';
import { readWithFallback, usePreference, writeSafely } from '../lib/usePreference.js';
import { loopAttentionLabel } from '../lib/loops.js';
import { applySidebarSessionStatuses, mergeSidebarSessionStatuses, nextUnreadTask, sidebarNodeKey, sidebarParentContains, sidebarSessionRoots, sidebarSessionStatusRows, sidebarTreeDropTarget, sidebarTreeRowClick, validSidebarTreeDrop } from '../lib/sidebarSessionTree.js';
import { reorderSidebarSelection, sidebarSelectionKey } from '../lib/sidebarSessionSelection.js';
import { sessionBatchItems, sessionBatchOutcome, sessionBatchScopes } from '../lib/sidebarSessionBatch.js';
import {
  SESSION_REFERENCE_DROP_ACTIVE_CLASS,
  dispatchSessionReferenceDrop,
  sessionReferenceDropTargetAt,
  sessionReferencesFromEntries,
} from '../lib/sessionReferenceDrop.js';
import { SidebarSessionSelectionContext, useSidebarSessionSelection } from '../lib/useSidebarSessionSelection.js';
import { createWorkspaceFolderOrderController } from '../lib/workspaceFolderOrder.js';
import {
  applyWorkspaceSnapshot,
  createWorkspaceActivity,
  noteActiveWorkspaces,
  sidebarTaskDropIsReorder,
  sortSidebarTasks,
  sortSidebarWorkspaces,
} from '../lib/sidebarSort.js';
import { useSidebarSort } from '../lib/useSidebarSort.js';
import { useWorkspaceFolderReorder } from '../lib/useWorkspaceFolderReorder.js';
import '../styles/workspaceFolderReorder.css';
import {
  SESSION_LIST_CHANGED_EVENT,
  normalizeSessionListChangedDetail,
} from '../lib/sessionListEvents.js';
import { sessionHasPendingQuestion } from '../lib/pendingQuestions.js';
import { sessionHasPendingPermission } from '../lib/permissionRequestQueue.js';
import { pickExistingWorkspace } from '../lib/workspacePicker.js';
import {
  applyStatusSnapshot,
  applyStatusUpdate,
  mergeSessionStatus,
  optimisticReadStatus,
  optimisticUnreadStatus,
  statusCursor,
} from '../lib/sessionStatus.js';
import {
  applyWorkspaceStatusMembership,
  removeWorkspaceStatusMembers,
  workspaceAttentionIndicator,
  workspaceAttentionSummary,
} from '../lib/sidebarWorkspaceAttention.js';
import {
  allowSidebarSessionListRevealExpansion,
  allowSidebarWorkspaceAutoExpand,
  expandedSessionListsAfterWorkspaceCollapseAll,
  expandedSessionListsAfterWorkspaceDisclosure,
  sessionListNeedsRevealExpansion,
  sessionMatchesRevealTarget,
  SIDEBAR_SESSION_COLLAPSE_LIMIT,
  sidebarSessionMarker,
  sidebarRevealTarget,
  sidebarRevealTargetKey,
  sidebarSessionProjection,
  sidebarSessionRevealLimit,
  sidebarWorkspaceListKeys,
  upsertSidebarSession,
} from '../lib/sidebarSessions.js';
import {
  normalizeWorkspaceSessionListResponse,
  noteWorkspaceSessionLoadResult,
  retainUnrefreshedSidebarSessions,
  settleSidebarWorkspacePage,
  sidebarWorkspacePageIsCurrent,
  sidebarWorkspaceSessionListQuery,
  workspaceHasCachedSidebarSessions,
  workspaceNeedsInitialSidebarLoad,
  workspaceSessionListPlaceholder,
} from '../lib/sidebarWorkspaceSessions.js';
import {
  opencodePreviewTargets,
  pinnedRefreshTargets,
} from '../lib/sidebarAuxiliaryFetch.js';
import { createSidebarTaskListPoll } from '../lib/sidebarTaskListPoll.js';
import {
  sidebarTaskListLimit,
  sidebarTaskListSort,
  sidebarTaskOverflow,
  sidebarTaskOverflowLiveIds,
  sidebarTaskRankLimit,
  sidebarTaskRootsWithOverflow,
  sidebarTaskSectionCount,
} from '../lib/sidebarTaskPaging.js';
import {
  createSidebarSessionLoadPool,
  sidebarSessionLoadKey,
} from '../lib/sidebarSessionLoadPool.js';
import { sidebarTitleMarqueeMetrics } from '../lib/sidebarTitleMarquee.js';
import {
  SESSION_HOVER_LIFECYCLE_ACTIONS,
  activeSessionHoverOwner,
  computeSessionHoverCardPosition,
  createSessionHoverLifecycleState,
  reduceSessionHoverLifecycle,
  sessionHoverDetails,
  sessionHoverFocusIsVisible,
} from '../lib/sessionHoverDetails.js';
// hover 卡片与 GitSessionPill 共用同一份 git info 缓存(见 gitInfoCache.js)。
import { gitInfoCache } from '../lib/gitInfoCache.js';
import { sessionWorkbench } from '../lib/sessionWorkbench.js';
import {
  DEFAULT_SIDEBAR_SECTION_EXPANSION,
  SIDEBAR_DISCLOSURE_ICON,
  SIDEBAR_NAV_ITEMS,
  SIDEBAR_SECTION_IDS,
  normalizeSidebarSectionExpansion,
  sidebarSectionCounts,
  sidebarSectionIsVisible,
  sidebarSectionTitle,
  validateSidebarSectionExpansion,
} from '../lib/sidebarNavigation.js';
import {
  OPENCODE_IMPORT_HIGHLIGHT_MS,
  defaultOpencodeImportSelection,
  normalizeOpencodeImportPreview,
  opencodeImportedSessionHighlightKey,
  opencodeImportedSessionHighlightKeys,
  opencodeImportConfirmationText,
  opencodeImportProgress,
  toggleAllOpencodeImportSelection,
} from '../lib/opencodeImport.js';
import { toast } from './Toast.jsx';
import { VsIcon } from './Icon.jsx';
import { SidebarReveal } from './SidebarReveal.jsx';
import { afterSidebarReveals, settleSidebarReveals } from '../lib/sidebarReveal.js';
import { PluginNewsDot } from './PluginNewsDot.jsx';
import { EditWorkspaceModal } from './EditWorkspaceModal.jsx';
import { publishWorkspaceDirectory } from '../lib/workspaceDirectory.js';
import { WorkspaceIcon } from './WorkspaceIcon.jsx';
import { resolveWorkspaceIcon } from '../lib/workspaceIcons.js';
import { syncSidebarListDivider } from '../lib/sidebarListDivider.js';
import { commitIfChanged, useStructuralState } from '../lib/structuralState.js';
import { useStableCallback } from '../lib/useStableCallback.js';
import { pointerDragButtonReleased } from '../lib/pointerDragGuard.js';
import { notifySharedTasksChanged, sharedTaskIdOfRef } from '../lib/sharedTasks.js';
import { useSharedTasks } from '../lib/useSharedTasks.js';

const SIDEBAR_SECTIONS_STORAGE_KEY = 'acecode.sidebarSectionsExpanded.v1';
// 各工作区上次的更新时间。启动时状态快照陆续到达,先用它排,列表不会跳动。
const WORKSPACE_ACTIVITY_STORAGE_KEY = 'acecode.sidebarWorkspaceActivity.v1';
const SESSION_DRAG_START_PX = 5;
const SESSION_DRAG_EDGE_SCROLL_PX = 34;
const SESSION_DRAG_EDGE_SCROLL_STEP = 16;
const NO_WORKSPACE_SESSION_LIST_KEY = NO_WORKSPACE_PIN_SCOPE;
const SessionHoverLifecycleContext = createContext({
  activeOwner: '',
  dispatch: () => {},
});

// 侧栏显示偏好只有一个消费点在 SessionRow 深处,用 context 而不是逐层透传。
// 默认 true:漏接线时维持现状(显示时间),不会让这一列凭空消失。
const SidebarSessionTimeContext = createContext(true);

function sidebarSessionDragKey(workspaceHash, sessionId) {
  const ws = String(workspaceHash || '');
  const id = String(sessionId || '');
  return ws && id ? `${ws}\u0000${id}` : '';
}

function isNoWorkspaceSession(session) {
  return !!(session?.noWorkspace || session?.no_workspace);
}

function normalizeNoWorkspaceSession(session = {}) {
  return {
    ...session,
    noWorkspace: true,
    no_workspace: true,
    workspace_hash: '',
    workspaceHash: '',
    cwd: '',
  };
}

function normalizeWorkspaceSession(session = {}, workspace = {}) {
  if (isNoWorkspaceSession(session)) return normalizeNoWorkspaceSession(session);
  return {
    ...session,
    workspace_hash: session.workspace_hash || session.workspaceHash || workspace.hash || '',
    cwd: session.cwd || workspace.cwd || '',
  };
}

function expertReferenceForSession(session = {}) {
  const expertId = String(
    session.expert_id
    || session.expertId
    || session.expert?.id
    || '',
  );
  return {
    expertId,
    expert_id: expertId,
    expert: session.expert && typeof session.expert === 'object'
      ? session.expert
      : null,
  };
}

function sidebarSessionTarget(workspace = {}, session = {}, resumeResult = {}) {
  const noWorkspace = isNoWorkspaceSession(session) || !!workspace?.noWorkspace;
  const sessionId = resumeResult.session_id || resumeResult.sessionId || session.id || '';
  const workspaceHash = noWorkspace
    ? ''
    : (resumeResult.workspace_hash
      || resumeResult.workspaceHash
      || session.workspace_hash
      || session.workspaceHash
      || workspace.hash
      || '');
  return {
    workspaceHash,
    noWorkspace,
    contextId: resumeResult.context_id || resumeResult.contextId || 'default',
    sessionId,
    active: resumeResult.active ?? session.active ?? false,
    displayTitle: session.displayTitle || session.display_title,
    port: resumeResult.port || workspace.port,
    token: resumeResult.token || workspace.token,
    cwd: noWorkspace
      ? ''
      : (resumeResult.cwd || session.cwd || workspace.cwd || ''),
    // 会话真实工作目录,与 workspace 归属无关,所以不跟着 noWorkspace 清空。
    // 这份 target 是显式字段白名单:漏掉一个字段就等于在这条入口把它删了。
    // 已 active 的会话点进来时不会发 resume(resumeResult 为空),ref 只能从
    // 这里取值 —— 漏掉 workingCwd 的后果是侧边栏进来的会话预览根目录为空、
    // 文件链接点了没反应,而带 ?open=<id> 的入口因为会 resume 反而正常。
    workingCwd: resumeResult.working_cwd
      || resumeResult.workingCwd
      || session.working_cwd
      || session.workingCwd
      || (noWorkspace ? '' : (resumeResult.cwd || session.cwd || workspace.cwd || '')),
    worktree: sessionWorktreeFromSources(resumeResult, session) || null,
    sessionPath: session.sessionPath
      || session.session_path
      || resumeResult.sessionPath
      || resumeResult.session_path
      || '',
    title: session.title,
    summary: session.summary,
    provider: session.provider,
    model: session.model,
    model_name: session.model_name,
    model_preset: session.model_preset,
    context_window: session.context_window,
    permission_mode: session.permission_mode,
    deleted: session.deleted || session.model_deleted || session.modelDeleted || false,
    message_count: session.message_count,
    created_at: session.created_at,
    updated_at: session.updated_at,
    ...expertReferenceForSession(session),
  };
}

function sidebarNavigationIdentity(ref = {}) {
  const sessionKey = sidebarRevealTargetKey(ref);
  if (sessionKey) return `session\u0000${sessionKey}`;
  const workspaceHash = String(ref?.workspaceHash || ref?.workspace_hash || ref?.hash || '').trim();
  if (ref?.loop) return `loop\u0000${workspaceHash}`;
  if (ref?.expertComponents) return `experts\u0000${workspaceHash}`;
  if (ref?.plugins) return `plugins\u0000${workspaceHash}`;
  if (sharedTaskIdOfRef(ref)) return `shared-task:${sharedTaskIdOfRef(ref)}`;
  return [
    'home',
    isNoWorkspaceSession(ref) ? 'no-workspace' : 'workspace',
    workspaceHash,
  ].join('\u0000');
}

function sameStringArray(a = [], b = []) {
  if (a.length !== b.length) return false;
  return a.every((value, index) => value === b[index]);
}

function samePinnedOrderItems(a = [], b = []) {
  const left = normalizePinnedOrderItems(a);
  const right = normalizePinnedOrderItems(b);
  if (left.length !== right.length) return false;
  return left.every((value, index) => (
    value.workspace_hash === right[index].workspace_hash &&
    value.session_id === right[index].session_id
  ));
}

function sidebarDropTargetForPointer(clientY, rows, targetForRow) {
  if (rows.length === 0) return null;

  const first = rows[0];
  const last = rows[rows.length - 1];
  const firstRect = first.getBoundingClientRect();
  const lastRect = last.getBoundingClientRect();
  if (clientY <= firstRect.top) {
    return { ...targetForRow(first), placement: 'before' };
  }
  if (clientY >= lastRect.bottom) {
    return { ...targetForRow(last), placement: 'after' };
  }

  for (const row of rows) {
    const rect = row.getBoundingClientRect();
    if (clientY >= rect.top && clientY <= rect.bottom) {
      return {
        ...targetForRow(row),
        placement: clientY < rect.top + rect.height / 2 ? 'before' : 'after',
      };
    }
  }
  return null;
}

function pinnedDropTargetForPointer(clientY, clientX) {
  if (typeof document === 'undefined') return null;
  const rows = Array.from(document.querySelectorAll('[data-sidebar-pinned-key]'));
  if (rows.length && (clientX < rows[0].getBoundingClientRect().left - 10
    || clientX > rows[0].getBoundingClientRect().right + 10)) return null;
  const hit = document.elementFromPoint(clientX, clientY)?.closest('[data-sidebar-workspace-session-key], [data-desktop-workspace-id]');
  if (hit) return null;
  return sidebarDropTargetForPointer(clientY, rows, (row) => ({
    targetWorkspaceHash: row.dataset.sidebarPinnedWorkspace || '',
    targetId: row.dataset.sidebarPinnedId || '',
    targetKey: row.dataset.sidebarPinnedKey || '',
  }));
}

function workspaceDropTargetForPointer(clientY, workspaceHash, sourceId, clientX, sources = []) {
  if (typeof document === 'undefined') return null;
  const workspace = String(workspaceHash || '');
  const hit = document.elementFromPoint(clientX, clientY)?.closest('[data-sidebar-pinned-key], [data-sidebar-workspace-session-key], [data-desktop-workspace-id]');
  if (hit?.hasAttribute('data-sidebar-pinned-key')
    || (hit?.dataset.sidebarWorkspaceSessionWorkspace && hit.dataset.sidebarWorkspaceSessionWorkspace !== workspace)
    || (hit?.dataset.desktopWorkspaceId && hit.dataset.desktopWorkspaceId !== workspace)) return null;
  const rows = Array.from(document.querySelectorAll('[data-sidebar-workspace-session-key]'))
    .filter((row) => row.dataset.sidebarWorkspaceSessionWorkspace === workspace);
  const entries = rows.map((row) => {
    const rect = row.getBoundingClientRect();
    return {
      key: row.dataset.sidebarTreeKey,
      parent: row.dataset.sidebarTreeParent || '',
      childCount: Number(row.dataset.sidebarTreeChildren) || 0,
      scheduled: row.dataset.sidebarTreeScheduled === 'true',
      group: row.dataset.sidebarTreeGroup === 'true',
      id: row.dataset.sidebarWorkspaceSessionId,
      dragKey: row.dataset.sidebarWorkspaceSessionKey,
      top: rect.top, bottom: rect.bottom, left: rect.left, right: rect.right,
    };
  });
  if (entries.length && (clientX < Math.min(...entries.map(row => row.left)) - 10
    || clientX > Math.max(...entries.map(row => row.right)) + 10)) return null;
  const target = sidebarTreeDropTarget(entries, entries.find(row => row.id === sourceId), clientX, clientY);
  if (target && sources.length) {
    const parent = entries.find(row => row.key === target.parent);
    if (sources.some(source => !validSidebarTreeDrop(
      entries.find(row => row.id === source.id), target, target.placement, parent,
    ))) return null;
  }
  return target ? { ...target, targetWorkspaceHash: workspace, targetId: target.id, targetKey: target.dragKey } : null;
}

function pinnedOrderItemsFromDom() {
  if (typeof document === 'undefined') return [];
  return normalizePinnedOrderItems(Array.from(document.querySelectorAll('[data-sidebar-pinned-key]')).map((row) => ({
    workspace_hash: row.dataset.sidebarPinnedWorkspace || '',
    session_id: row.dataset.sidebarPinnedId || '',
  })));
}

function startSidebarSessionPointerDrag({
  event,
  session,
  title,
  entries = [{ session }],
  sessionReferences = [],
  showSessionTime = true,
  dragRef,
  conflictingDragRef,
  finishDrag,
  setDragState,
  setDragGhost,
  updateDragScroll,
  updateDragTarget,
}) {
  if (event.button !== 0 || event.shiftKey || event.ctrlKey || event.metaKey || dragRef.current || conflictingDragRef?.current) return;
  if (event.target?.closest?.('[data-sidebar-row-control="true"], input, textarea, select')) return;

  const workspaceHash = sessionPinScope(session);
  const sourceId = session?.id || session?.session_id || session?.sessionId || '';
  const sourceKey = sidebarSessionDragKey(workspaceHash, sourceId);
  if (!workspaceHash || !sourceId || !sourceKey) return;

  const pointerId = event.pointerId;
  const pointerTarget = event.currentTarget;
  const rect = pointerTarget.getBoundingClientRect();
  try {
    pointerTarget.setPointerCapture?.(pointerId);
  } catch {
    // Best effort; window-level listeners below still own cleanup.
  }

  // 拖到输入框上方时切换成「引用」:高亮输入框、不再计算侧栏内的排序落点。
  const setComposerTarget = (drag, target) => {
    if (drag.composerTarget === target) return;
    drag.composerTarget?.classList.remove(SESSION_REFERENCE_DROP_ACTIVE_CLASS);
    drag.composerTarget = target;
    target?.classList.add(SESSION_REFERENCE_DROP_ACTIVE_CLASS);
  };

  const cleanup = () => {
    if (dragRef.current) setComposerTarget(dragRef.current, null);
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onCancel);
    window.removeEventListener('keydown', onKeyDown);
    window.removeEventListener('blur', onBlur);
    pointerTarget.removeEventListener('lostpointercapture', onCancel);
    try {
      pointerTarget.releasePointerCapture?.(pointerId);
    } catch {
      // The pointer can already be released if the row unmounted.
    }
  };

  const beginDragIfNeeded = (moveEvent) => {
    const drag = dragRef.current;
    if (!drag || drag.dragging) return true;
    const dx = moveEvent.clientX - drag.startX;
    const dy = moveEvent.clientY - drag.startY;
    if (Math.hypot(dx, dy) < SESSION_DRAG_START_PX) return false;
    drag.dragging = true;
    document.body.classList.add('ace-sidebar-session-reordering');
    setDragState({
      sourceKey: drag.sourceKey,
      sourceKeys: drag.sourceKeys,
      targetKey: drag.sourceKey,
      placement: 'before',
    });
    return true;
  };

  function onMove(moveEvent) {
    const drag = dragRef.current;
    if (!drag || moveEvent.pointerId !== pointerId) return;
    // 主键早已松开(疑似 macOS「轻点以点按」的松手没送到),不按键的移动不能把行拖起来。
    if (pointerDragButtonReleased(moveEvent)) {
      finishDrag(false);
      return;
    }
    if (!beginDragIfNeeded(moveEvent)) return;
    moveEvent.preventDefault();
    const composer = drag.sessionReferences.length
      ? sessionReferenceDropTargetAt(document, moveEvent.clientX, moveEvent.clientY) : null;
    setComposerTarget(drag, composer);
    setDragGhost({
      left: moveEvent.clientX - drag.offsetX,
      top: moveEvent.clientY - drag.offsetY,
      width: drag.rect.width,
      title: drag.title,
      timeText: drag.timeText,
      titles: drag.titles,
      count: drag.entries.length,
      referenceCount: composer ? drag.sessionReferences.length : 0,
    });
    if (composer) {
      drag.targetId = '';
      drag.targetKey = '';
      drag.targetTreeKey = '';
      setDragState({ sourceKey: drag.sourceKey, sourceKeys: drag.sourceKeys, targetKey: '', placement: '' });
      return;
    }
    updateDragScroll(moveEvent.clientY);
    updateDragTarget(moveEvent.clientY, moveEvent.clientX);
  }

  function onUp(upEvent) {
    const drag = dragRef.current;
    if (!drag || upEvent.pointerId !== pointerId) return;
    if (drag.dragging) upEvent.preventDefault();
    const composer = drag.dragging ? drag.composerTarget : null;
    if (composer) {
      const references = drag.sessionReferences;
      finishDrag(false);
      dispatchSessionReferenceDrop(composer, references, { clientX: upEvent.clientX, clientY: upEvent.clientY });
      return;
    }
    finishDrag(true);
  }

  function onCancel(cancelEvent) {
    const drag = dragRef.current;
    if (!drag || cancelEvent.pointerId !== pointerId) return;
    finishDrag(false);
  }
  function onKeyDown(keyEvent) {
    if (keyEvent.key !== 'Escape') return;
    keyEvent.preventDefault();
    finishDrag(false);
  }
  function onBlur() { finishDrag(false); }

  dragRef.current = {
    workspaceHash,
    sourceId,
    sourceKey,
    entries,
    sessionReferences,
    composerTarget: null,
    sourceKeys: entries.map(entry => sidebarSessionDragKey(sessionPinScope(entry.session), entry.session.id)),
    targetWorkspaceHash: workspaceHash,
    targetId: sourceId,
    targetKey: sourceKey,
    placement: 'before',
    startX: event.clientX,
    startY: event.clientY,
    offsetY: event.clientY - rect.top,
    offsetX: event.clientX - rect.left,
    rect,
    title,
    titles: entries.slice(0, 3).map(entry => entry.session.sidebar_group
      ? entry.session.sidebar_group_name || title : sessionDisplayTitle(entry.session, entry.session.name || '')),
    timeText: showSessionTime
      ? relativeTime(session.updated_at || session.created_at)
      : '',
    dragging: false,
    cleanup,
  };
  window.addEventListener('pointermove', onMove);
  window.addEventListener('pointerup', onUp);
  window.addEventListener('pointercancel', onCancel);
  window.addEventListener('keydown', onKeyDown);
  window.addEventListener('blur', onBlur);
  pointerTarget.addEventListener('lostpointercapture', onCancel);
}

function hasDesktopBridge() {
  return typeof window.aceDesktop_listWorkspaces === 'function';
}

function hasDesktopRemoveWorkspace() {
  return typeof window.aceDesktop_removeWorkspace === 'function';
}

function parseDesktopResult(value) {
  // webview/webview 会把 native binding 返回的 JSON value 先解析成 JS 值；
  // 但开发调试 shim 可能仍返回原始字符串。两种形态都兼容。
  if (value == null) return value;
  if (typeof value !== 'string') return value;
  const text = value.trim();
  if (!text || text === 'null') return null;
  return JSON.parse(text);
}

function attentionMeta(state) {
  if (state === 'in_progress') return { label: '进行中', dot: '' };
  if (state === 'unread') return { label: '未读', dot: 'bg-ok shadow-[0_0_4px_var(--ace-ok)]' };
  return { label: '已读', dot: 'border border-fg-mute/55' };
}

// 项目行图标:「编辑项目」里选过图标就用它,否则是默认文件夹;两者都随展开 / 折叠换两态。
function SidebarWorkspaceGlyph({ icon, expanded }) {
  const customIcon = resolveWorkspaceIcon(icon);
  return customIcon
    ? <WorkspaceIcon id={customIcon.id} color={customIcon.color} open={expanded} size={16} className="shrink-0" />
    : <VsIcon name={expanded ? 'folderOpen' : 'folder'} size={18} className="shrink-0" />;
}

function SidebarDisclosure({ expanded, className = '' }) {
  const icon = SIDEBAR_DISCLOSURE_ICON;
  return (
    <VsIcon
      name={icon.name}
      size={icon.size}
      className={clsx('block shrink-0 transition-transform', className)}
      style={{ transform: expanded ? 'rotate(0deg)' : 'rotate(-90deg)' }}
    />
  );
}

function preserveHomeComposerFocus(event) {
  const composer = event.currentTarget.ownerDocument.querySelector('.ace-home-composer .ace-composer-card');
  preserveComposerFocusOnPointerDown(event, composer);
}

function SidebarNavItem({ item, onClick }) {
  return (
    <button
      type="button"
      data-tour-target={item.id === 'new-task' ? 'sidebar-new-task' : undefined}
      onPointerDown={item.id === 'new-task' ? preserveHomeComposerFocus : undefined}
      onClick={onClick}
      className="ace-sidebar-primary-text w-full flex items-center gap-[7px] pl-[9px] pr-[13px] py-[3px] rounded-md text-[14px] text-fg hover:bg-surface-hi transition text-left"
    >
      <span className="relative w-6 h-6 flex items-center justify-center shrink-0">
        <VsIcon name={item.icon} size={18} />
        {item.id === 'plugins' && <PluginNewsDot className="top-0.5 right-0.5" />}
      </span>
      <span className="flex-1 min-w-0 truncate">{item.label}</span>
    </button>
  );
}

function TaskUnreadButton({ roots, statusMap, pinnedIds, scrollRef, onReveal }) {
  const [last, setLast] = useState(null);
  const pendingId = useRef('');
  const target = useMemo(() => nextUnreadTask(roots, statusMap, last?.id, pinnedIds),
    [roots, statusMap, last, pinnedIds]);

  // 分组可能要等子行加载。只在此次请求仍有效时定位一次，后续刷新不能抢焦点。
  useLayoutEffect(() => {
    if (!pendingId.current || !target) return;
    const row = scrollRef.current?.querySelector(
      `[data-desktop-session-no-workspace="true"][data-desktop-session-pinned="false"][data-desktop-session-id="${CSS.escape(pendingId.current)}"][data-desktop-session-unread="true"]`,
    );
    if (!row) return;
    pendingId.current = '';
    settleSidebarReveals(scrollRef.current, () => row.scrollIntoView({ block: 'center' }));
    row.querySelector('.ace-sidebar-session-title-button')?.focus({ preventScroll: true });
  }, [last, target, scrollRef]);

  if (!target) return null;
  return (
    <button
      type="button"
      aria-label="定位未读任务"
      className="flex h-6 w-6 shrink-0 items-center justify-center rounded cursor-pointer focus-visible:outline-accent"
      onBlur={() => { pendingId.current = ''; }}
      onClick={(event) => {
        if (onReveal(target) === false) return;
        event.currentTarget.focus({ preventScroll: true });
        pendingId.current = target.sessionId;
        setLast({ id: target.sessionId });
      }}
    >
      <span aria-hidden="true" className="h-2 w-2 rounded-full bg-ok shadow-[0_0_4px_var(--ace-ok)]" />
    </button>
  );
}

function SidebarSectionHeader({ sectionId, count, expanded, onToggle, indicator = null, actions = null }) {
  if (!sidebarSectionIsVisible(count)) return null;
  const title = sidebarSectionTitle(sectionId, count);
  return (
    <div
      data-sidebar-section={sectionId}
      className="ace-sidebar-section-header ace-sidebar-section-text flex items-center px-0 pt-[6px] pb-1 text-[13px] font-medium text-fg-mute"
    >
      {/* 悬停背景画在整行上,折叠按钮的点击范围仍只到右侧操作按钮之前。 */}
      <div data-sidebar-section-surface className="flex min-w-0 flex-1 items-center ml-1.5 mr-0 rounded-md hover:bg-surface-hi transition">
        <button
          type="button"
          onClick={onToggle}
          className="flex min-w-0 flex-1 items-center mr-1.5 pl-[7px] pr-[6px] py-[3px] rounded-md text-left hover:text-fg transition"
          title={expanded ? `折叠${title}` : `展开${title}`}
          aria-expanded={expanded}
        >
          <span className="inline-flex min-w-0 items-center gap-0.5">
            <span className="min-w-0 truncate">{title}</span>
            <span
              data-sidebar-section-disclosure={sectionId}
              className="inline-flex w-5 h-6 items-center justify-center shrink-0"
              aria-hidden="true"
            >
              <SidebarDisclosure expanded={expanded} />
            </span>
          </span>
        </button>
        {indicator}
        {actions && (
          <span data-sidebar-section-actions={sectionId} className="ace-sidebar-section-actions ml-auto flex items-center shrink-0">
            {actions}
          </span>
        )}
      </div>
    </div>
  );
}

function SessionAttentionIndicator({ attention, meta, loopAttention = '' }) {
  // 定时任务这次运行失败、等确认或卡住:原来的绿点(未读)/ 转圈 / 空位都换成红点。
  const loopLabel = loopAttentionLabel(loopAttention);
  if (loopLabel) {
    return (
      <span
        data-sidebar-loop-attention={loopAttention}
        className="w-2 h-2 rounded-full shrink-0 box-border bg-danger shadow-[0_0_4px_var(--ace-danger)]"
        title={loopLabel}
        role="img"
        aria-label={loopLabel}
      />
    );
  }
  if (attention !== 'in_progress' && attention !== 'unread') return null;

  return attention === 'in_progress' ? (
    // 与对话流 ActivityLine 的运行中图标共用 ace-spinner,两处状态视觉保持一致。
    <span
      className="ace-spinner h-3 w-3 shrink-0"
      title={meta.label}
      role="status"
      aria-label={meta.label}
    />
  ) : (
    <span className={clsx('w-2 h-2 rounded-full shrink-0 box-border', meta.dot)} title={meta.label} />
  );
}

function SessionHoverCard({
  anchorRef,
  cardId,
  session,
  title,
}) {
  const cardRef = useRef(null);
  const baseDetails = sessionHoverDetails(session);
  const owner = sessionWorkbench.ownerFor(session);
  const cwd = baseDetails?.cwd || '';
  const [gitInfo, setGitInfo] = useState(
    () => gitInfoCache.peek(api, cwd, owner) ?? null,
  );
  const [position, setPosition] = useState(null);
  const details = sessionHoverDetails(session, gitInfo);

  useEffect(() => {
    if (!cwd) return undefined;

    let cancelled = false;
    let requestVersion = 0;
    const load = () => {
      const version = ++requestVersion;
      gitInfoCache.get(api, cwd, owner)
        .then((info) => {
          if (!cancelled && version === requestVersion) setGitInfo(info);
        })
        .catch(() => {
          if (!cancelled && version === requestVersion) setGitInfo(null);
        });
    };
    setGitInfo(gitInfoCache.peek(api, cwd, owner) ?? null);
    const handleGitStateChanged = (event) => {
      const changedCwd = String(event?.detail?.cwd || '');
      if (changedCwd && changedCwd !== cwd) return;
      gitInfoCache.invalidate(api, changedCwd || cwd, owner);
      setGitInfo(null);
      load();
    };

    load();
    window.addEventListener(GIT_STATE_CHANGED_EVENT, handleGitStateChanged);
    return () => {
      cancelled = true;
      requestVersion += 1;
      window.removeEventListener(GIT_STATE_CHANGED_EVENT, handleGitStateChanged);
    };
  }, [cwd, owner]);

  useLayoutEffect(() => {
    if (typeof document === 'undefined' || typeof window === 'undefined') return undefined;
    const updatePosition = () => {
      const anchor = anchorRef.current;
      const card = cardRef.current;
      if (!anchor || !card) return;
      const anchorRect = anchor.getBoundingClientRect();
      const cardRect = card.getBoundingClientRect();
      setPosition(computeSessionHoverCardPosition({
        anchorRect,
        cardWidth: cardRect.width,
        cardHeight: cardRect.height,
        viewportWidth: window.innerWidth || document.documentElement.clientWidth || 0,
        viewportHeight: window.innerHeight || document.documentElement.clientHeight || 0,
      }));
    };

    updatePosition();
    window.addEventListener('resize', updatePosition);
    document.addEventListener('scroll', updatePosition, true);
    return () => {
      window.removeEventListener('resize', updatePosition);
      document.removeEventListener('scroll', updatePosition, true);
    };
  }, [anchorRef, details?.branch, details?.hasWorkspace, details?.updatedAt, title]);

  if (!details || typeof document === 'undefined') return null;

  return createPortal(
    <div
      ref={cardRef}
      id={cardId}
      role="tooltip"
      className="ace-session-hover-card"
      data-ace-native-overlay="overlap"
      data-placement={position?.placement || 'right'}
      data-session-hover-details="true"
      style={{
        left: position?.left ?? 0,
        top: position?.top ?? 0,
        maxHeight: position?.maxHeight,
        visibility: position ? 'visible' : 'hidden',
      }}
    >
      <div className="ace-session-hover-title">{title}</div>
      <div className="ace-session-hover-detail-row">
        <span className="ace-session-hover-detail-label">工作目录</span>
        <span className="ace-session-hover-detail-value">
          {details.hasWorkspace ? details.cwd : '无工作区'}
        </span>
      </div>
      {details.isGitRepository && (
        <div className="ace-session-hover-detail-row">
          <span className="ace-session-hover-detail-label">Git 分支</span>
          <span className="ace-session-hover-detail-value">{details.branch}</span>
        </div>
      )}
      {details.updatedAt && (
        <div className="ace-session-hover-detail-row">
          <span className="ace-session-hover-detail-label">最近活动</span>
          <span className="ace-session-hover-detail-value">
            {relativeTime(details.updatedAt)}
          </span>
        </div>
      )}
    </div>,
    document.body,
  );
}

function SidebarSessionTitle({ title, animation }) {
  const viewportRef = useRef(null);
  const contentRef = useRef(null);
  const [metrics, setMetrics] = useState(() => sidebarTitleMarqueeMetrics(0, 0));

  useLayoutEffect(() => {
    const viewport = viewportRef.current;
    const content = contentRef.current;
    if (!viewport || !content) return undefined;

    let cancelled = false;
    const measure = () => {
      if (cancelled) return;
      const next = sidebarTitleMarqueeMetrics(content.scrollWidth, viewport.clientWidth);
      setMetrics((previous) => (
        previous.overflowing === next.overflowing
          && previous.distancePx === next.distancePx
          && previous.durationMs === next.durationMs
          ? previous
          : next
      ));
    };

    measure();
    const observer = typeof ResizeObserver === 'function'
      ? new ResizeObserver(measure)
      : null;
    observer?.observe(viewport);
    observer?.observe(content);

    const fontsReady = typeof document !== 'undefined' ? document.fonts?.ready : null;
    fontsReady?.then(measure, () => {});

    return () => {
      cancelled = true;
      observer?.disconnect();
    };
  }, [title]);

  const marqueeStyle = metrics.overflowing
    ? {
      '--ace-sidebar-title-marquee-distance': `-${metrics.distancePx}px`,
      '--ace-sidebar-title-marquee-duration': `${metrics.durationMs}ms`,
    }
    : undefined;

  return (
    <span
      ref={viewportRef}
      className={clsx(
        'ace-sidebar-session-title-viewport',
        'min-w-0 flex-1',
        metrics.overflowing && 'is-overflowing',
        metrics.overflowing && !animation?.typing && 'is-marquee-ready',
      )}
      data-sidebar-session-title-overflow={metrics.overflowing ? 'true' : 'false'}
      data-title-typing={animation?.typing ? 'true' : 'false'}
      style={marqueeStyle}
    >
      <span ref={contentRef} className="ace-sidebar-session-title-content">
        <SessionTitleText title={title} animation={animation} />
      </span>
    </span>
  );
}

function SessionRow({
  s,
  active,
  pinned = false,
  pinEnabled = true,
  pendingPermission = false,
  pendingQuestion = false,
  onSelect,
  onTogglePin,
  onArchive,
  onRename,
  onPinnedPointerDown,
  onWorkspacePointerDown,
  workspaceReorderable = false,
  dragging = false,
  dropPlacement = '',
  importHighlighted = false,
  treeExpanded = false,
  onToggleTree,
}) {
  const isGroup = s.sidebar_group === true;
  const selection = useContext(SidebarSessionSelectionContext);
  const selectionKey = sidebarSelectionKey(s);
  const selected = !!selection?.keys.has(selectionKey);
  const attention = s.attention_state || s.read_state || 'read';
  const meta = attentionMeta(attention);
  const workspaceHash = s.workspace_hash || s.workspaceHash || '';
  const noWorkspace = isNoWorkspaceSession(s);
  const pinScope = sessionPinScope(s);
  const sessionPath = s.session_path || s.sessionPath || '';
  const rowKey = (pinned || workspaceReorderable)
    ? sidebarSessionDragKey(pinScope, s.id)
    : '';
  // 侧栏与顶部标题栏显示同一个字段:服务端 title(用户改名 / 大模型生成),
  // 没有就用 summary(最近一条用户消息显示文本的 80 字节截断)。这里不再另拉
  // 消息全文做跑马灯 —— 那会让侧栏 hover 时滚出一段与顶部不一致、且长度不受限的文本。
  const title = isGroup ? s.sidebar_group_name || tr('定时任务') : sessionDisplayTitle(s, s.name || '');
  const titleAnimation = useSessionTitleAnimation(s, title);
  const sessionMarker = sidebarSessionMarker(s);
  const archiveMarkerIcon = sessionMarker === 'loop' ? 'alarm' : sessionMarker === 'worktree' ? 'worktree' : null;
  const hasTreeChildren = !pinned && Number(s.sidebar_child_count) > 0;
  const loopAttention = loopAttentionLabel(s.loop_run_attention) ? s.loop_run_attention : '';
  const showTreeArrow = hasTreeChildren && !loopAttention && attention !== 'in_progress' && attention !== 'unread';
  // 父节点收起时点开 = 展开并打开最新的子会话,展开时只收起(规则在 sidebarTreeRowClick)。
  // 展开被拒(拖动保存中)时这一下什么都不做,不会出现「会话开了、分组没展开」。
  const selectRow = (event) => {
    if (selection && !selection.click(event, s)) return;
    const click = sidebarTreeRowClick(s, { expanded: treeExpanded, pinned });
    if (click.toggle && onToggleTree?.(s) === false) return;
    if (click.open) onSelect?.(click.open);
  };
  // 被 IM 会话绑定的会话显示电脑图标(openspec add-desktop-im-channels design D12)。
  const channelPlatform = channelBoundPlatform(s);
  const channelLabel = channelBoundLabel(channelPlatform, (s.channel_bound ?? s.channelBound)?.label);
  const hoverDetails = sessionHoverDetails(s);
  const hasHoverDetails = Boolean(hoverDetails);
  const hoverCardId = useId();
  const rowRef = useRef(null);
  const pointerFocusRef = useRef(false);
  const pointerFocusResetTimerRef = useRef(null);
  const sessionHoverLifecycle = useContext(SessionHoverLifecycleContext);
  const showSessionTime = useContext(SidebarSessionTimeContext);
  const [editing, setEditing] = useState(false);
  const [draft, setDraft] = useState(title);
  const committingRef = useRef(false);
  const hoverCardVisible = hasHoverDetails
    && sessionHoverLifecycle.activeOwner === hoverCardId;

  useEffect(() => {
    if (!editing) setDraft(title);
  }, [editing, title]);

  useEffect(() => () => {
    if (pointerFocusResetTimerRef.current) {
      window.clearTimeout(pointerFocusResetTimerRef.current);
    }
    sessionHoverLifecycle.dispatch({
      type: SESSION_HOVER_LIFECYCLE_ACTIONS.CLEAR_OWNER,
      owner: hoverCardId,
    });
  }, [hoverCardId, sessionHoverLifecycle.dispatch]);

  useEffect(() => {
    if (hasHoverDetails) return;
    sessionHoverLifecycle.dispatch({
      type: SESSION_HOVER_LIFECYCLE_ACTIONS.CLEAR_OWNER,
      owner: hoverCardId,
    });
  }, [hasHoverDetails, hoverCardId, sessionHoverLifecycle.dispatch]);

  const commitRename = async () => {
    if (committingRef.current) return;
    committingRef.current = true;
    setEditing(false);
    const nextTitle = draft.trim();
    if (nextTitle === (s.title || '')) {
      setDraft(title);
      committingRef.current = false;
      return;
    }
    try {
      await onRename?.(s, nextTitle);
    } catch (e) {
      toast({ kind: 'err', text: '重命名失败:' + (e.message || '') });
      setDraft(title);
    } finally {
      committingRef.current = false;
    }
  };

  useEffect(() => {
    if (isGroup) return undefined;
    const handler = (event) => {
      const detail = event.detail || {};
      const { action, target } = detail;
      if (target?.type !== 'session' || target.sessionId !== s.id) return;
      if (target.workspaceHash && workspaceHash && target.workspaceHash !== workspaceHash) return;
      if (action === DESKTOP_CONTEXT_ACTIONS.OPEN_SESSION) {
        detail.handled = true;
        onSelect?.(s);
      } else if (action === DESKTOP_CONTEXT_ACTIONS.RENAME_SESSION) {
        detail.handled = true;
        setDraft(title);
        setEditing(true);
      } else if (action === DESKTOP_CONTEXT_ACTIONS.ARCHIVE_SESSION) {
        detail.handled = true;
        onArchive?.(s);
      }
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, [isGroup, onArchive, onSelect, s, title, workspaceHash]);

  return (
    <div
      ref={rowRef}
      data-sidebar-selection-key={selectionKey || undefined}
      data-sidebar-selected={selected ? 'true' : undefined}
      data-desktop-context-menu-delegate={!isGroup ? 'sidebar-session-selection' : undefined}
      data-desktop-session-id={!isGroup ? s.id || undefined : undefined}
      data-sidebar-group-id={isGroup ? s.id : undefined}
      data-desktop-session-workspace={workspaceHash || undefined}
      data-desktop-session-workspace-path={(noWorkspace ? s.working_cwd || s.workingCwd : s.cwd) || undefined}
      data-desktop-session-no-workspace={noWorkspace ? 'true' : undefined}
      data-desktop-session-path={sessionPath || undefined}
      data-desktop-session-pinned={pinned ? 'true' : 'false'}
      data-desktop-session-unread={attention === 'unread' ? 'true' : 'false'}
      data-desktop-session-title={title || undefined}
      data-desktop-session-archive={!isGroup ? 'true' : undefined}
      data-channel-bound={channelPlatform || undefined}
      data-sidebar-pinned-key={pinned ? rowKey || undefined : undefined}
      data-sidebar-pinned-id={pinned ? s.id || undefined : undefined}
      data-sidebar-pinned-workspace={pinned ? pinScope || undefined : undefined}
      data-sidebar-workspace-session-key={workspaceReorderable ? rowKey || undefined : undefined}
      data-sidebar-workspace-session-id={workspaceReorderable ? s.id || undefined : undefined}
      data-sidebar-workspace-session-workspace={workspaceReorderable ? pinScope || undefined : undefined}
      data-sidebar-tree-key={!pinned ? sidebarNodeKey(s) : undefined}
      data-sidebar-tree-parent={!pinned ? s.sidebar_parent_key || '' : undefined}
      data-sidebar-tree-children={!pinned ? s.sidebar_child_count || 0 : undefined}
      data-sidebar-tree-scheduled={!pinned ? sessionMarker === 'loop' : undefined}
      data-sidebar-tree-group={!pinned ? isGroup : undefined}
      aria-describedby={hoverCardVisible ? hoverCardId : undefined}
      className={clsx(
        'ace-sidebar-session-row ace-sidebar-tree-row-grid ace-sidebar-primary-text group grid grid-cols-[24px_minmax(0,1fr)_auto] items-center gap-x-[7px] ml-1.5 mr-0 my-px pl-[3px] pr-[1px] rounded-md text-[14px] transition',
        pinned && 'ace-sidebar-pinned-session-row',
        workspaceReorderable && 'ace-sidebar-workspace-session-row',
        dragging && 'is-dragging',
        dropPlacement === 'before' && 'is-drop-before',
        dropPlacement === 'after' && 'is-drop-after',
        dropPlacement === 'inside' && 'is-drop-inside',
        !pinned && s.sidebar_parent_key && 'ace-sidebar-session-tree-child',
        active && 'is-tree-active',
        selected && 'is-multi-selected',
        hasTreeChildren && 'has-tree-children',
        !pinned && importHighlighted && 'is-opencode-import-highlight',
        active
          ? 'bg-accent-soft/50 text-accent'
          : 'text-fg hover:bg-surface-hi',
        attention === 'unread' && !active && 'font-semibold',
      )}
      onMouseEnter={() => {
        if (hoverDetails) {
          sessionHoverLifecycle.dispatch({
            type: SESSION_HOVER_LIFECYCLE_ACTIONS.POINTER_ENTER,
            owner: hoverCardId,
          });
        }
      }}
      onMouseLeave={hoverDetails ? () => {
        sessionHoverLifecycle.dispatch({
          type: SESSION_HOVER_LIFECYCLE_ACTIONS.POINTER_LEAVE,
          owner: hoverCardId,
        });
      } : undefined}
      onPointerDownCapture={hoverDetails ? () => {
        pointerFocusRef.current = true;
        if (pointerFocusResetTimerRef.current) {
          window.clearTimeout(pointerFocusResetTimerRef.current);
        }
        pointerFocusResetTimerRef.current = window.setTimeout(() => {
          pointerFocusRef.current = false;
          pointerFocusResetTimerRef.current = null;
        }, 0);
        sessionHoverLifecycle.dispatch({
          type: SESSION_HOVER_LIFECYCLE_ACTIONS.KEYBOARD_LEAVE,
          owner: hoverCardId,
        });
      } : undefined}
      onFocusCapture={(event) => {
        if (hoverDetails && sessionHoverFocusIsVisible(event.target, {
          pointerInitiated: pointerFocusRef.current,
        })) {
          sessionHoverLifecycle.dispatch({
            type: SESSION_HOVER_LIFECYCLE_ACTIONS.KEYBOARD_ENTER,
            owner: hoverCardId,
          });
        }
      }}
      onBlurCapture={(event) => {
        if (!event.currentTarget.contains(event.relatedTarget)) {
          if (hoverDetails) sessionHoverLifecycle.dispatch({
            type: SESSION_HOVER_LIFECYCLE_ACTIONS.KEYBOARD_LEAVE,
            owner: hoverCardId,
          });
        }
      }}
      onPointerDown={(event) => {
        if (pinned) onPinnedPointerDown?.(event, s, title);
        else if (workspaceReorderable) onWorkspacePointerDown?.(event, s, title);
      }}
      onClick={(event) => {
        if (event.defaultPrevented) return;
        if (event.target?.closest?.('[data-sidebar-row-control="true"], input, textarea, select')) return;
        selectRow(event);
      }}
    >
      {!pinned && s.sidebar_parent_key && <span className="ace-sidebar-session-tree-connector" aria-hidden="true" />}
      <span className="ace-sidebar-session-tree-indicator relative flex w-6 h-7 items-center justify-center shrink-0">
        {showTreeArrow
          ? <VsIcon name="expandRight" size={14} aria-hidden="true"
              className={clsx('ace-sidebar-session-tree-chevron', treeExpanded && 'is-expanded')} />
          : <SessionAttentionIndicator attention={attention} meta={meta} loopAttention={loopAttention} />}
      </span>
      {editing ? (
        <form
          className="flex items-center min-w-0 py-[3px]"
          onSubmit={(e) => { e.preventDefault(); commitRename(); }}
        >
          <input
            autoFocus
            value={draft}
            onChange={(e) => setDraft(e.target.value)}
            onBlur={commitRename}
            onKeyDown={(e) => {
              if (isDismissShortcut(e)) {
                e.preventDefault();
                setEditing(false);
                setDraft(title);
              }
            }}
            className="ace-sidebar-primary-text flex-1 min-w-0 h-7 px-1 rounded border border-accent bg-surface text-[14px] outline-none"
          />
        </form>
      ) : (
        <button
          type="button"
          onClick={(e) => { e.preventDefault(); e.stopPropagation(); selectRow(e); }}
          aria-pressed={isGroup ? undefined : selected}
          aria-expanded={hasTreeChildren ? treeExpanded : undefined}
          aria-describedby={hoverCardVisible ? hoverCardId : undefined}
          aria-label={channelPlatform ? `${title},${channelLabel}` : title}
          className="ace-sidebar-session-title-button ace-sidebar-tree-content flex min-w-0 w-full items-center gap-1.5 px-0 py-[4.5px] bg-transparent text-left cursor-pointer"
        >
          {channelPlatform && (
            <span className="inline-flex shrink-0" title={channelLabel}
              data-channel-session-icon={channelPlatform}>
              <VsIcon name="computer" size={18} className="text-accent" />
            </span>
          )}
          <SidebarSessionTitle title={title} animation={titleAnimation} />
          {!isGroup && <SharedSessionBadge sessionId={s.id} />}
        </button>
      )}
      <span className="flex w-full min-w-0 items-center justify-end gap-2">
        {!editing && pendingPermission ? (
          <span
            data-sidebar-permission-prompt="true"
            className="ace-sidebar-row-idle-slot shrink-0 rounded-full border border-ok-border bg-ok-bg px-2 py-[1px] text-[11px] font-medium leading-[18px] text-ok"
            title="等待用户处理权限请求"
          >
            权限请求
          </span>
        ) : !editing && pendingQuestion ? (
          <span
            data-sidebar-pending-reply="true"
            className="ace-sidebar-row-idle-slot shrink-0 rounded-full border border-accent bg-accent px-2 py-[1px] text-[11px] font-normal leading-[18px] text-white"
            title="等待用户回复 AskUserQuestion"
          >
            {tr('sessionNavigation.pendingReply')}
          </span>
        ) : null}
        {showSessionTime && !editing && !pendingPermission && !pendingQuestion && (
          <span className="ace-sidebar-row-idle-slot ace-sidebar-meta-text whitespace-nowrap text-right text-[13px] text-fg-mute shrink-0 tabular-nums">
            {relativeTime(s.updated_at || s.created_at)}
          </span>
        )}
        {pinEnabled && !isGroup && (
          <button
            type="button"
            data-sidebar-row-control="true"
            onClick={(e) => {
              e.preventDefault();
              e.stopPropagation();
              onTogglePin?.(s, !pinned);
            }}
            className="ace-session-pin-btn ace-sidebar-row-hover-action w-[18px] h-7 rounded items-center justify-center shrink-0 transition text-fg-mute hover:text-fg hover:bg-surface-hi hidden group-hover:flex group-focus-within:flex"
            title={pinned ? '取消置顶' : '置顶'}
            aria-label={pinned ? '取消置顶' : '置顶'}
          >
            <VsIcon name={pinned ? 'pinOff' : 'pin'} size={18} />
          </button>
        )}
        {!isGroup && <button
          type="button"
          data-sidebar-row-control="true"
          onClick={(e) => {
            e.preventDefault();
            e.stopPropagation();
            onArchive?.(s);
          }}
          className={clsx(
            'ace-sidebar-row-hover-action w-[18px] h-7 rounded items-center justify-center shrink-0 text-fg-mute hover:text-fg hover:bg-surface-hi transition',
            archiveMarkerIcon
              ? 'flex'
              : 'hidden group-hover:flex group-focus-within:flex',
          )}
          title="归档"
          aria-label={sessionMarker === 'loop'
            ? '定时任务，归档'
            : sessionMarker === 'worktree'
              ? '工作树会话，归档'
              : '归档'}
        >
          {archiveMarkerIcon ? (
            <span className="relative block w-[18px] h-[18px]" aria-hidden="true">
              <VsIcon
                name={archiveMarkerIcon}
                size={18}
                className="ace-sidebar-session-source-icon absolute inset-0 opacity-100 transition-opacity"
              />
              <VsIcon
                name="archive"
                size={18}
                className="ace-sidebar-session-archive-icon absolute inset-0 opacity-0 transition-opacity"
              />
            </span>
          ) : (
            <VsIcon name="archive" size={18} />
          )}
        </button>}
        {isGroup && sessionMarker === 'loop' && (
          <VsIcon name="alarm" size={18} alt="定时任务" title="定时任务" className="shrink-0 text-fg-mute" />
        )}
      </span>
      {hoverCardVisible && (
        <SessionHoverCard
          anchorRef={rowRef}
          cardId={hoverCardId}
          session={s}
          title={title}
        />
      )}
    </div>
  );
}

function OpencodeImportSelectAllCheckbox({ checked, indeterminate, disabled, onChange }) {
  const ref = useRef(null);
  useEffect(() => {
    if (ref.current) ref.current.indeterminate = !!indeterminate;
  }, [indeterminate]);
  return (
    <input
      ref={ref}
      type="checkbox"
      checked={checked}
      disabled={disabled}
      onChange={onChange}
      className="mt-[2px] h-4 w-4 shrink-0 accent-accent"
      aria-label="全选"
    />
  );
}

function OpencodeImportDialog({
  dialog,
  onCancel,
  onConfirm,
  onClose,
  onToggleSession,
  onToggleAll,
}) {
  const phase = dialog?.phase || 'confirm';
  const status = dialog?.status || {};
  const sessions = Array.isArray(dialog?.sessions) ? dialog.sessions : [];
  const selectedIds = Array.isArray(dialog?.selectedSessionIds) ? dialog.selectedSessionIds : [];
  // hook 必须放在提前返回之前:这个组件常驻在 Sidebar 里,dialog 从 null 变成对象时若 hook
  // 数量跟着变,React 会直接抛 "Rendered more hooks than during the previous render"。
  const selectedSet = useMemo(() => new Set(selectedIds), [selectedIds]);
  if (!dialog) return null;
  const selectedCount = selectedIds.filter((id) => sessions.some((session) => session.id === id)).length;
  const progress = opencodeImportProgress({
    total: status.total ?? selectedCount,
    imported: status.imported,
    failed: status.failed,
    skipped: status.skipped,
  });
  const running = phase === 'running';
  const done = phase === 'complete';
  const errored = phase === 'error';
  const selectionDisabled = running || done || errored;
  const allSelected = sessions.length > 0 && sessions.every((session) => selectedSet.has(session.id));
  const partlySelected = !allSelected && sessions.some((session) => selectedSet.has(session.id));

  // 走共享 Modal 拿到统一的键盘约定(Esc 取消 / Tab 循环 / Enter 确认导入);导入进行中
  // 既不能 Esc 也不能点遮罩关掉,完成或出错后 Esc 等价于「完成」。
  return (
    <Modal
      onClose={running ? undefined : (phase === 'confirm' ? onCancel : onClose)}
      width="min(520px, calc(100vw - 32px))"
      layerClassName="z-[1000]"
      dismissOnBackdrop={false}
      dismissOnEscape={!running}
      labelledBy="opencode-import-title"
    >
      <div className="px-5 py-4">
        <div id="opencode-import-title" className="text-[14px] font-medium text-fg">
          {opencodeImportConfirmationText(selectedCount)}
        </div>
        <div className="mt-3 h-64 overflow-y-auto rounded-md border border-border bg-surface-alt">
          <label className="sticky top-0 z-10 flex cursor-pointer items-start gap-3 border-b border-border bg-surface-alt px-3 py-2 text-[12px] text-fg">
            <OpencodeImportSelectAllCheckbox
              checked={allSelected}
              indeterminate={partlySelected}
              disabled={selectionDisabled || sessions.length === 0}
              onChange={onToggleAll}
            />
            <span className="flex-1 min-w-0 font-medium">全选</span>
            <span className="shrink-0 tabular-nums text-fg-mute">{selectedCount}/{sessions.length}</span>
          </label>
          {sessions.map((session) => {
            const detail = [
              session.model || session.provider || '',
              session.message_count > 0
                ? formatCount(session.message_count, 'messages')
                : '',
            ].filter(Boolean).join(' · ');
            return (
              <label
                key={session.id}
                className={clsx(
                  'flex cursor-pointer items-start gap-3 border-b border-border px-3 py-2 text-[12px] last:border-b-0',
                  selectionDisabled ? 'cursor-default opacity-80' : 'hover:bg-surface-hi',
                )}
              >
                <input
                  type="checkbox"
                  checked={selectedSet.has(session.id)}
                  disabled={selectionDisabled}
                  onChange={() => onToggleSession?.(session.id)}
                  className="mt-[2px] h-4 w-4 shrink-0 accent-accent"
                />
                <span className="min-w-0 flex-1">
                  <span className="block truncate text-fg">
                    {session.title}
                    {session.archived ? <span className="ml-1 text-fg-mute">[已归档]</span> : null}
                  </span>
                  {detail ? <span className="mt-0.5 block truncate text-[11px] text-fg-mute">{detail}</span> : null}
                </span>
              </label>
            );
          })}
        </div>
        {(running || done || errored) && (
          <div className="mt-4">
            <div className="h-2 rounded-full bg-surface-hi overflow-hidden">
              <div
                className={clsx('h-full transition-all', errored ? 'bg-danger' : 'bg-accent')}
                style={{ width: `${progress.percent}%` }}
              />
            </div>
            <div className="mt-2 flex items-center justify-between text-[12px] text-fg-mute">
              <span>{progress.imported}/{progress.total}</span>
              <span>{errored ? (dialog.error || status.error || '导入失败') : `${progress.percent}%`}</span>
            </div>
            {status.current_title && running && (
              <div className="mt-2 text-[12px] text-fg-mute truncate">{status.current_title}</div>
            )}
          </div>
        )}
        <div className="mt-5 flex items-center justify-end gap-2">
          {phase === 'confirm' && (
            <>
              <button
                type="button"
                onClick={onCancel}
                className="px-3 py-1.5 rounded-md text-[12px] text-fg-mute hover:text-fg hover:bg-surface-hi"
              >
                取消
              </button>
              <button
                type="button"
                data-ace-dialog-primary="true"
                onClick={onConfirm}
                disabled={selectedCount <= 0}
                className={clsx(
                  'px-3 py-1.5 rounded-md text-[12px] bg-accent text-white hover:opacity-90',
                  selectedCount <= 0 && 'cursor-not-allowed opacity-50 hover:opacity-50',
                )}
              >
                确认导入
              </button>
            </>
          )}
          {(done || errored) && (
            <button
              type="button"
              data-ace-dialog-primary="true"
              onClick={onClose}
              className="px-3 py-1.5 rounded-md text-[12px] bg-accent text-white hover:opacity-90"
            >
              完成
            </button>
          )}
        </div>
      </div>
    </Modal>
  );
}

// 列表还没有行时的那一行文字。「加载中」晚一点才淡入:本机很快就取回来时只看到列表展开。
function SidebarListPlaceholder({ state }) {
  return (
    <div className="ace-sidebar-tree-row-grid ace-sidebar-meta-text grid grid-cols-[24px_minmax(0,1fr)_auto] items-center gap-x-[7px] mx-1.5 pl-[3px] pr-[14px] py-[4px] text-[13px] text-fg-mute italic">
      <span aria-hidden="true" />
      <span className={state === 'loading' ? 'ace-sidebar-reveal-pending' : undefined}>
        {state === 'loading' ? '加载中...' : state === 'failed' ? '加载失败' : '暂无任务'}
      </span>
    </div>
  );
}

function SessionTreeRows({ sessions, expandedGroups, dragState, children }) {
  return sessions.map((session) => {
    const key = `${sessionPinScope(session)}\u0000${sidebarNodeKey(session)}`;
    const open = expandedGroups?.has(key) ? expandedGroups.get(key) : session.sidebar_expanded === true;
    const childRows = session.sidebar_children || [];
    // 子行展开后才向服务端取,取回来之前先占一行「加载中」。
    const pending = childRows.length === 0 && session.sidebar_child_count > 0;
    return (
      <div key={session.id} className={clsx('ace-sidebar-session-tree-node',
        open && 'is-tree-expanded',
        (dragState?.sourceKeys?.includes(sidebarSessionDragKey(sessionPinScope(session), session.id))
          || dragState?.sourceKey === sidebarSessionDragKey(sessionPinScope(session), session.id)) && 'is-tree-dragging')}
        data-tree-drop={dragState?.targetKey === sidebarSessionDragKey(sessionPinScope(session), session.id) ? dragState.placement : undefined}
        data-sidebar-tree-node={sidebarNodeKey(session)}>
        {children(session, open)}
        <SidebarReveal open={open && (childRows.length > 0 || pending)} contentKey={childRows.length > 0}>
          {() => (
            <div className="ace-sidebar-session-tree-children">
              {pending
                ? <SidebarListPlaceholder state="loading" />
                : childRows.map((child) => <Fragment key={child.id}>{children(child, false)}</Fragment>)}
            </div>
          )}
        </SidebarReveal>
      </div>
    );
  });
}

// 「加载中」变成列表、多展开或收回一批行时变化,过渡据此接着走。按批(5 行)算:归档一行再
// 补一行、来了新会话这类变化要当场到位,放过渡会让正在看的位置跟着晃。
function sidebarListContentKey(projected, placeholder) {
  const rows = projected.visibleSessions.length;
  return rows ? Math.ceil(rows / SIDEBAR_SESSION_COLLAPSE_LIMIT) : placeholder;
}

function WorkspaceGroup({
  ws,
  expanded,
  onToggle,
  sessions,
  sessionListVisibleLimit,
  sessionListTotal = null,
  listExpanding = false,
  onToggleSessionList,
  activeId,
  activeTarget,
  onSelect,
  onRename,
  onActivate,
  onNewSession,
  onImportOpencode,
  onRemove,
  onEdit,
  onTogglePin,
  onArchive,
  onRenameSession,
  onWorkspacePointerDown,
  workspaceDragState = null,
  folderReorderable = false,
  folderDragState = null,
  onFolderPointerDown,
  onFolderKeyDown,
  pendingPermissionSessionIds,
  pendingQuestionSessionIds,
  sessionsPlaceholder = 'empty',
  opencodeImportCount = 0,
  opencodeImportedHighlightKeys = new Set(),
  expandedSessionGroups,
  onToggleSessionGroup,
  attention = { inProgress: false, unread: false },
}) {
  const [editing, setEditing] = useState(false);
  const [draft,   setDraft]   = useState(ws.name);
  const hasUnread = attention.unread;
  const attentionIndicator = workspaceAttentionIndicator(attention, { expanded });
  const projectedSessions = sidebarSessionProjection(
    sessions,
    sessionListVisibleLimit,
    undefined,
    sessionListTotal,
  );

  useEffect(() => {
    if (!editing) setDraft(ws.name);
  }, [editing, ws.name]);

  useEffect(() => {
    const handler = (event) => {
      const detail = event.detail || {};
      const { action, target } = detail;
      if (target?.type !== 'workspace' || target.workspaceHash !== ws.hash) return;
      switch (action) {
        case DESKTOP_CONTEXT_ACTIONS.ACTIVATE_WORKSPACE:
          detail.handled = true;
          if (!ws.active) onActivate?.(ws);
          break;
        case DESKTOP_CONTEXT_ACTIONS.EXPAND_WORKSPACE:
          detail.handled = true;
          if (!expanded) onToggle?.(ws.hash);
          break;
        case DESKTOP_CONTEXT_ACTIONS.COLLAPSE_WORKSPACE:
          detail.handled = true;
          if (expanded) onToggle?.(ws.hash);
          break;
        case DESKTOP_CONTEXT_ACTIONS.NEW_WORKSPACE_SESSION:
          detail.handled = true;
          onNewSession?.(ws);
          break;
        case DESKTOP_CONTEXT_ACTIONS.IMPORT_OPENCODE_SESSIONS:
          detail.handled = true;
          onImportOpencode?.(ws);
          break;
        case DESKTOP_CONTEXT_ACTIONS.EDIT_WORKSPACE:
          detail.handled = true;
          onEdit?.(ws);
          break;
        case DESKTOP_CONTEXT_ACTIONS.RENAME_WORKSPACE:
          detail.handled = true;
          setEditing(true);
          break;
        case DESKTOP_CONTEXT_ACTIONS.REMOVE_WORKSPACE:
          detail.handled = true;
          onRemove?.(ws);
          break;
        default:
          break;
      }
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, [expanded, onActivate, onEdit, onImportOpencode, onNewSession, onRemove, onToggle, ws]);

  const openWorkspaceContextMenu = useCallback((event) => {
    event.preventDefault();
    event.stopPropagation();
    if (typeof window === 'undefined') return;

    const button = event.currentTarget;
    const rect = button.getBoundingClientRect();
    button.dispatchEvent(new MouseEvent('contextmenu', {
      bubbles: true,
      cancelable: true,
      view: window,
      clientX: Math.min(window.innerWidth - 8, rect.right - 4),
      clientY: Math.min(window.innerHeight - 8, rect.bottom + 4),
    }));
  }, []);

  const commit = async () => {
    setEditing(false);
    const name = draft.trim();
    if (!name || name === ws.name) { setDraft(ws.name); return; }
    try { await onRename(ws.hash, name); }
    catch (e) {
      toast({ kind: 'err', text: '重命名失败:' + (e.message || '') });
      setDraft(ws.name);
    }
  };

  return (
    <div
      data-sidebar-workspace-folder-hash={ws.hash}
      className={clsx('ace-sidebar-workspace-folder-group my-px',
        folderDragState?.source === ws.hash && 'is-folder-dragging')}
    >
      {folderDragState?.target === ws.hash && (
        <div
          className="ace-sidebar-workspace-folder-insertion"
          data-placement={folderDragState.placement}
          aria-hidden="true"
        />
      )}
      <div
        data-desktop-open-in-explorer-kind="workspace"
        data-desktop-open-in-explorer-path={ws.cwd || undefined}
        data-desktop-workspace-id={ws.hash || undefined}
        data-desktop-workspace-name={ws.name || undefined}
        data-desktop-workspace-path={ws.cwd || undefined}
        data-desktop-workspace-active={ws.active ? 'true' : 'false'}
        data-desktop-workspace-expanded={expanded ? 'true' : 'false'}
        data-desktop-workspace-rename="true"
        data-desktop-workspace-remove={onRemove ? 'true' : undefined}
        data-desktop-workspace-edit={onEdit ? 'true' : undefined}
        data-desktop-workspace-opencode-import-count={opencodeImportCount > 0 ? String(opencodeImportCount) : undefined}
        data-folder-reorderable={folderReorderable && !editing ? 'true' : undefined}
        className="ace-sidebar-workspace-row ace-sidebar-tree-row-grid ace-sidebar-primary-text group grid grid-cols-[24px_minmax(0,1fr)_auto] items-center gap-x-[7px] ml-1.5 mr-0 pl-[3px] pr-[20px] py-[3px] rounded-md text-[14px] cursor-pointer transition text-fg hover:bg-surface-hi"
        role="button"
        tabIndex={0}
        aria-expanded={expanded}
        aria-keyshortcuts={folderReorderable ? 'Alt+ArrowUp Alt+ArrowDown' : undefined}
        title={folderReorderable && !editing ? tr('拖动排序，也可按 Alt+上/下方向键') : undefined}
        onPointerDown={editing ? undefined : (event) => onFolderPointerDown?.(event, ws)}
        onClick={() => onToggle(ws.hash)}
        onKeyDown={(event) => {
          if (event.target !== event.currentTarget) return;
          onFolderKeyDown?.(event, ws);
          if (event.defaultPrevented) return;
          if (event.key === 'Enter' || event.key === ' ') {
            event.preventDefault();
            onToggle(ws.hash);
          }
        }}
      >
        <span className="w-6 h-6 flex items-center justify-center shrink-0">
          <SidebarWorkspaceGlyph icon={ws.icon} expanded={expanded} />
        </span>
        {editing ? (
          <input
            autoFocus
            value={draft}
            onChange={(e) => setDraft(e.target.value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter') { e.preventDefault(); commit(); }
              if (isDismissShortcut(e)) { setEditing(false); setDraft(ws.name); }
            }}
            onBlur={commit}
            onClick={(e) => e.stopPropagation()}
            className="ace-sidebar-primary-text min-w-0 h-7 px-1 py-0 text-[14px] bg-surface border border-accent rounded outline-none"
          />
        ) : (
          <span data-sidebar-workspace-folder-label className={clsx('ace-sidebar-tree-content min-w-0 truncate', hasUnread ? 'font-semibold' : 'font-normal')}>
            {ws.name || ws.hash}
          </span>
        )}
        <span data-sidebar-workspace-actions="true" className="flex items-center justify-end gap-1 shrink-0">
          <button
            data-sidebar-workspace-menu="true"
            type="button"
            onClick={openWorkspaceContextMenu}
            className="ace-sidebar-workspace-action w-5 h-6 rounded hover:bg-surface-hi flex items-center justify-center shrink-0 opacity-0 group-hover:opacity-100 focus:opacity-100 transition"
            title="工作区菜单"
            aria-label="工作区菜单"
          ><VsIcon name="workspaceMenu" size={18} /></button>
          {/* 新建任务位平时显示汇总状态,悬停或键盘聚焦时换成按钮(globals.css 里的 ace-sidebar-workspace-attention)。 */}
          <span className="relative flex shrink-0">
            {attentionIndicator && (
              <span
                data-sidebar-workspace-attention={attentionIndicator}
                className="ace-sidebar-workspace-attention pointer-events-none absolute inset-0 flex items-center justify-center"
              >
                {attentionIndicator === 'in_progress'
                  ? <span className="ace-spinner h-3 w-3 shrink-0" role="status" aria-label="进行中" />
                  : <span className="w-1.5 h-1.5 rounded-full shrink-0 bg-ok shadow-[0_0_4px_var(--ace-ok)]" role="img" aria-label="有未读任务" />}
              </span>
            )}
            <button
              data-sidebar-workspace-new-task="true"
              type="button"
              onPointerDown={preserveHomeComposerFocus}
              onClick={(e) => { e.stopPropagation(); onNewSession(ws); }}
              className="ace-sidebar-workspace-action w-6 h-6 rounded hover:bg-surface-hi flex items-center justify-center shrink-0 opacity-0 group-hover:opacity-100 transition"
              title="在此工作区新建任务"
              aria-label="在此工作区新建任务"
            ><VsIcon name="newSession" size={18} /></button>
          </span>
        </span>
      </div>
      <SidebarReveal open={expanded} contentKey={sidebarListContentKey(projectedSessions, sessionsPlaceholder)}>
        {() => (
        <div className="mt-px mb-[9px]">
          {sessions.length === 0 ? (
            <SidebarListPlaceholder state={sessionsPlaceholder} />
          ) : (
            <>
              <SessionTreeRows sessions={projectedSessions.visibleSessions} expandedGroups={expandedSessionGroups} dragState={workspaceDragState}>{(s, treeExpanded) => {
                const rowKey = sidebarSessionDragKey(ws.hash, s.id);
                return (
                  <SessionRow
                    key={s.id}
                    s={s}
                    treeExpanded={treeExpanded}
                    onToggleTree={onToggleSessionGroup}
                    workspaceReorderable
                    active={sessionMatchesRevealTarget(s, activeTarget) || (!activeTarget?.sessionId && s.id === activeId)}
                    pendingPermission={sessionHasPendingPermission(s, pendingPermissionSessionIds)}
                    pendingQuestion={sessionHasPendingQuestion(s, pendingQuestionSessionIds)}
                    dragging={workspaceDragState?.sourceKeys?.includes(rowKey) || workspaceDragState?.sourceKey === rowKey}
                    dropPlacement={workspaceDragState?.targetKey === rowKey ? workspaceDragState.placement : ''}
                    onWorkspacePointerDown={onWorkspacePointerDown}
                    onSelect={onSelect}
                    onTogglePin={onTogglePin}
                    onArchive={onArchive}
                    onRename={onRenameSession}
                    importHighlighted={opencodeImportedHighlightKeys.has(opencodeImportedSessionHighlightKey(ws.hash, s.id))}
                  />
                );
              }}</SessionTreeRows>
              {projectedSessions.collapsible && (
                <div className="ace-sidebar-tree-row-grid grid grid-cols-[24px_minmax(0,1fr)_auto] items-center gap-x-[7px] mx-1.5 pl-[3px] pr-[14px]">
                  <span aria-hidden="true" />
                  <button
                    type="button"
                    onClick={() => onToggleSessionList?.(ws.hash, projectedSessions.action)}
                    className="ace-sidebar-tree-content ace-sidebar-meta-text px-0 py-[5px] rounded-md text-left text-[13px] text-fg-mute hover:text-fg transition-colors"
                  >
                    {listExpanding ? '加载中...' : projectedSessions.action === 'expand' ? '展开显示' : '折叠显示'}
                  </button>
                </div>
              )}
            </>
          )}
        </div>
        )}
      </SidebarReveal>
    </div>
  );
}

function NoWorkspaceSessionGroup({
  sessions,
  sessionsPlaceholder = 'empty',
  sessionListVisibleLimit,
  sessionListTotal = null,
  listExpanding = false,
  onToggleSessionList,
  activeId,
  activeTarget,
  onSelect,
  onTogglePin,
  onArchive,
  onRenameSession,
  pendingPermissionSessionIds,
  pendingQuestionSessionIds,
  expandedSessionGroups,
  onToggleSessionGroup,
  onWorkspacePointerDown,
  workspaceDragState,
}) {
  // 任务按页取:手里只有前几行,还有多少行没取要看服务端给的总数。
  const projectedSessions = sidebarSessionProjection(
    sessions,
    sessionListVisibleLimit,
    undefined,
    sessionListTotal,
  );

  return (
    <SidebarReveal open contentKey={sidebarListContentKey(projectedSessions, sessionsPlaceholder)}>
    <div className="mt-px mb-[10px]">
      {sessions.length === 0 ? (
        <SidebarListPlaceholder state={sessionsPlaceholder} />
      ) : (
        <>
          <SessionTreeRows sessions={projectedSessions.visibleSessions} expandedGroups={expandedSessionGroups} dragState={workspaceDragState}>{(s, treeExpanded) => (
            <SessionRow
              key={`no-workspace-${s.id}`}
              s={s}
              treeExpanded={treeExpanded}
              onToggleTree={onToggleSessionGroup}
              workspaceReorderable
              onWorkspacePointerDown={onWorkspacePointerDown}
              dragging={workspaceDragState?.sourceKeys?.includes(sidebarSessionDragKey(sessionPinScope(s), s.id))
                || workspaceDragState?.sourceKey === sidebarSessionDragKey(sessionPinScope(s), s.id)}
              dropPlacement={workspaceDragState?.targetKey === sidebarSessionDragKey(sessionPinScope(s), s.id) ? workspaceDragState.placement : ''}
              active={sessionMatchesRevealTarget(s, activeTarget) || (!activeTarget?.sessionId && s.id === activeId)}
              pendingPermission={sessionHasPendingPermission(s, pendingPermissionSessionIds)}
              pendingQuestion={sessionHasPendingQuestion(s, pendingQuestionSessionIds)}
              onSelect={onSelect}
              onTogglePin={onTogglePin}
              onArchive={onArchive}
              onRename={onRenameSession}
            />
          )}</SessionTreeRows>
          {projectedSessions.collapsible && (
            <div className="ace-sidebar-tree-row-grid grid grid-cols-[24px_minmax(0,1fr)_auto] items-center gap-x-[7px] mx-1.5 pl-[3px] pr-[14px]">
              <span aria-hidden="true" />
              <button
                type="button"
                onClick={() => onToggleSessionList?.(NO_WORKSPACE_SESSION_LIST_KEY, projectedSessions.action)}
                className="ace-sidebar-tree-content ace-sidebar-meta-text px-0 py-[5px] rounded-md text-left text-[13px] text-fg-mute hover:text-fg transition-colors"
              >
                {listExpanding ? '加载中...' : projectedSessions.action === 'expand' ? '展开显示' : '折叠显示'}
              </button>
            </div>
          )}
        </>
      )}
    </div>
    </SidebarReveal>
  );
}

export function Sidebar({
  activeId,
  activeRef,
  onSelect,
  onBeforeNavigate,
  onSessionLoadStateChange,
  sessionLoadResetSequence = 0,
  collapsed,
  width = 200,
  onOpenHome,
  onNewTask,
  onNewLoop,
  appVersion = '',
  workspaceActivationRequest = null,
  workspaceEditRequest = null,
  onOpenSettingsSection,
  office,
  onOpenExpertComponents,
  onOpenPlugins,
  onOpenSharedTask,
  onSharedTaskRemoved,
  onOpenFeedback,
  onOpenSearch,
  onAbout,
  onCheckUpdates,
  onExit,
  updateChecking = false,
  updateStatus = null,
  updateStarting = false,
  updateRunning = false,
  updateReady = false,
  updateFailed = false,
  updateProgress = 0,
  onStartUpdate,
  pendingPermissionSessionIds = new Set(),
  pendingQuestionSessionIds = new Set(),
  showSessionTime = true,
}) {
  const [sessionHoverState, dispatchSessionHover] = useReducer(
    reduceSessionHoverLifecycle,
    undefined,
    createSessionHoverLifecycleState,
  );
  const sessionHoverContextValue = useMemo(() => ({
    activeOwner: activeSessionHoverOwner(sessionHoverState),
    dispatch: dispatchSessionHover,
  }), [sessionHoverState]);
  // 5 秒刷新路径上的状态一律「内容没变就不调用 setState」:空闲时刷新不再触发渲染。
  // 侧栏的 useCallback 会把每次渲染的作用域串成链留在内存里,挂机一两天就把
  // 渲染进程撑爆;只在 updater 里返回旧值也不行,React 会把 update 留在队列里
  // (lib/structuralState.js)。带 ref 的状态经 commitIfChanged 写入,所有写入方都同步 ref。
  // 依赖会变的状态或 props 的回调一律用 useStableCallback,不用 useCallback(fn, [会变的依赖]):
  // 后者在不同渲染里交替重建,把旧渲染的作用域串成链(lib/useStableCallback.js)。
  const [workspaces,  setWorkspaces]  = useStructuralState([]);
  const workspacesRef = useRef(workspaces);
  workspacesRef.current = workspaces;
  const [workspaceOrderSaving, setWorkspaceOrderSaving] = useState(false);
  const workspaceOrderRefreshRef = useRef(null);
  const workspaceOrderControllerRef = useRef(null);
  if (!workspaceOrderControllerRef.current) {
    workspaceOrderControllerRef.current = createWorkspaceFolderOrderController({
      getWorkspaces: () => workspacesRef.current,
      setWorkspaces: (next) => {
        workspacesRef.current = next;
        setWorkspaces(next);
      },
      save: (hashes) => api.setWorkspaceOrder(hashes),
      onSavingChange: setWorkspaceOrderSaving,
      onError: (error) => {
        toast({ kind: 'err', text: error?.code === 'WORKSPACE_ORDER_CONFLICT'
          ? tr('工作区列表已变化，请重新拖动排序') : tr('保存工作区顺序失败，请重试') });
        workspaceOrderRefreshRef.current?.().catch(() => {});
      },
    });
  }
  const [sessions,    setSessions]    = useStructuralState([]);
  const [statusBySession, setStatusBySession] = useStructuralState(() => new Map());
  // 每个工作区有哪些主任务(来自状态快照),折叠的工作区没加载会话行也能汇总状态。
  const [workspaceStatusMembers, setWorkspaceStatusMembers] = useStructuralState(() => new Map());
  const [sidebarSort, changeSidebarSort] = useSidebarSort();
  const [workspaceActivity, setWorkspaceActivity] = useStructuralState(
    () => createWorkspaceActivity(readWithFallback(WORKSPACE_ACTIVITY_STORAGE_KEY, {})),
  );
  useEffect(() => {
    writeSafely(WORKSPACE_ACTIVITY_STORAGE_KEY, Object.fromEntries(workspaceActivity));
  }, [workspaceActivity]);
  const [pinnedByWorkspace, setPinnedByWorkspace] = useState(() => new Map());
  const [pinnedOrderItems, setPinnedOrderItems] = useState([]);
  const [sessionLoadingWorkspaces, setSessionLoadingWorkspaces] = useStructuralState(() => new Set());
  // 最近一次列表请求失败、之后还没成功过的工作区:展开后显示「加载失败」而不是一直「加载中」。
  const [sessionFailedWorkspaces, setSessionFailedWorkspaces] = useStructuralState(() => new Set());
  const [sessionLoadedWorkspaces, setSessionLoadedWorkspaces] = useState(() => new Set());
  const [sessionFullyLoadedWorkspaces, setSessionFullyLoadedWorkspaces] = useState(() => new Set());
  const [sessionListTotals, setSessionListTotals] = useStructuralState(() => new Map());
  // 「任务」分区排在已取那一页后面的未读 / 运行中任务(只有状态和位置),见 lib/sidebarTaskPaging.js。
  const [taskOverflow, setTaskOverflow] = useStructuralState([]);
  const taskOverflowRef = useRef(taskOverflow);
  taskOverflowRef.current = taskOverflow;
  const taskSortRef = useRef(sidebarSort.tasks);
  taskSortRef.current = sidebarSort.tasks;
  const [expanded,    setExpanded]    = useState(new Set());
  const [expandedSessionLists, setExpandedSessionLists] = useState(new Map());
  // 点了「展开显示」、多出来的行还没取回来的列表:按钮换成「加载中」。
  const [expandingSessionLists, setExpandingSessionLists] = useState(() => new Set());
  const [expandedSessionGroups, setExpandedSessionGroups] = useState(() => new Map());
  const expandedSessionGroupsRef = useRef(expandedSessionGroups);
  expandedSessionGroupsRef.current = expandedSessionGroups;
  const treeNavigationRef = useRef(null);
  const treeReloadRef = useRef(null);
  const treeApplyRef = useRef(null);
  const treeSavingRef = useRef(false);
  const treeRevisionRef = useRef(0);
  const treeRevealRequestedRef = useRef('');
  const expandedSessionListsRef = useRef(expandedSessionLists);
  expandedSessionListsRef.current = expandedSessionLists;
  const [storedSectionExpansion, setSectionExpansion] = usePreference(
    SIDEBAR_SECTIONS_STORAGE_KEY,
    DEFAULT_SIDEBAR_SECTION_EXPANSION,
    validateSidebarSectionExpansion,
  );
  // 老版本存下的偏好没有后加分区(共享任务)的键,读的时候补默认值。
  const sectionExpansion = normalizeSidebarSectionExpansion(storedSectionExpansion);
  const sharedTasks = useSharedTasks();
  const [activeWorkspaceHash, setActiveWorkspaceHash] = useStructuralState('');
  const refreshSelectionRef = useRef(null);
  const refreshingRef = useRef(false);
  const pendingRefreshHashRef = useRef('');
  const archiveOperationsRef = useRef(new Set());
  const expandedRef = useRef(new Set());
  const sessionLoadedWorkspacesRef = useRef(new Set());
  const sessionFullyLoadedWorkspacesRef = useRef(new Set());
  const sessionsRef = useRef([]);
  const workspaceSessionLoadSeqRef = useRef(new Map());
  const pendingWorkspaceLoadsRef = useRef(new Map());
  // 已经探过 opencode 导入预览的 workspace。探测结果近乎静态,没必要每轮
  // 对全部 workspace 重问一遍(见 lib/sidebarAuxiliaryFetch.js)。
  const opencodePreviewProbedRef = useRef(new Set());
  sessionLoadedWorkspacesRef.current = sessionLoadedWorkspaces;
  sessionFullyLoadedWorkspacesRef.current = sessionFullyLoadedWorkspaces;
  sessionsRef.current = sessions;
  const workspaceCollapseAllRef = useRef(false);
  const userCollapsedWorkspacesRef = useRef(new Set());
  const sessionListDisclosureCompactRef = useRef(new Set());
  const pinnedByWorkspaceRef = useRef(new Map());
  const pinnedOrderItemsRef = useRef([]);
  const retainedSessionIdsRef = useRef(new Set());
  const sidebarScrollRef = useRef(null);
  const sidebarFixedNavRef = useRef(null);
  const pinnedDragRef = useRef(null);
  const workspaceDragRef = useRef(null);
  const suppressSessionClickRef = useRef(false);
  const batchOperationRef = useRef(false);
  const sessionSelection = useSidebarSessionSelection(sidebarScrollRef, sessions, suppressSessionClickRef);
  const [pinnedDragState, setPinnedDragState] = useState(null);
  const [workspaceDragState, setWorkspaceDragState] = useState(null);
  const [sessionDragGhost, setSessionDragGhost] = useState(null);
  const folderReorder = useWorkspaceFolderReorder({
    workspaces,
    scrollRef: sidebarScrollRef,
    disabled: collapsed || !sectionExpansion.workspaces || workspaceOrderSaving || sidebarSort.workspaces !== 'manual',
    onReorder: (next) => workspaceOrderControllerRef.current.reorder(next),
    conflictingDragRefs: [pinnedDragRef, workspaceDragRef],
  });
  const folderGestureRef = folderReorder.gestureRef;
  const [opencodeImportPreviews, setOpencodeImportPreviews] = useState(() => new Map());
  const opencodeImportPreviewsRef = useRef(new Map());
  const [opencodeImportDialog, setOpencodeImportDialog] = useState(null);
  const [editingWorkspace, setEditingWorkspace] = useState(null);
  const opencodeImportPollRef = useRef(0);
  const [opencodeImportedHighlightKeys, setOpencodeImportedHighlightKeys] = useState(() => new Set());
  const opencodeImportedHighlightTimersRef = useRef(new Map());
  const revealedSectionTargetRef = useRef('');
  const sessionRevealTargetRef = useRef('');
  const revealedSessionTargetRef = useRef('');
  const handledWorkspaceActivationRequestRef = useRef(0);
  const handledWorkspaceEditRequestRef = useRef(0);
  // 已加载的工作区列表共享给摘要面板(自定义图标、附加文件夹),它不另请求 /api/workspaces。
  useEffect(() => { publishWorkspaceDirectory(workspaces); }, [workspaces]);
  const handledSessionLoadResetSequenceRef = useRef(sessionLoadResetSequence);
  const [sessionSelectionIntent, setSessionSelectionIntent] = useState(null);
  const sessionSelectionIntentRef = useRef(null);
  const sessionSelectionSequenceRef = useRef(0);
  const onSessionLoadStateChangeRef = useRef(onSessionLoadStateChange);
  onSessionLoadStateChangeRef.current = onSessionLoadStateChange;
  const sessionLoadPoolRef = useRef(null);
  if (!sessionLoadPoolRef.current) {
    sessionLoadPoolRef.current = createSidebarSessionLoadPool({
      onChange: (snapshot) => {
        const intent = sessionSelectionIntentRef.current;
        if (!intent) return;
        let phase = '';
        if (snapshot.pendingKey === intent.loadKey) phase = 'queued';
        else if (snapshot.runningKeys.includes(intent.loadKey)) phase = 'loading';
        onSessionLoadStateChangeRef.current?.(phase ? {
          phase,
          sessionId: intent.target.sessionId,
          workspaceHash: intent.target.workspaceHash,
          noWorkspace: intent.target.noWorkspace,
          title: intent.target.displayTitle || intent.target.title || '',
        } : null);
      },
    });
  }
  const revealTarget = useMemo(() => sidebarRevealTarget(activeRef), [activeRef]);
  refreshSelectionRef.current = { activeWorkspaceHash, revealTarget };
  const selectedRevealTarget = useMemo(
    () => sidebarRevealTarget(sessionSelectionIntent?.target || activeRef),
    [activeRef, sessionSelectionIntent],
  );
  treeNavigationRef.current = selectedRevealTarget;
  // 「任务」分区定时刷新的内容指纹:没变就不重传,见 lib/sidebarTaskListPoll.js。
  const taskListPollRef = useRef(null);
  if (!taskListPollRef.current) taskListPollRef.current = createSidebarTaskListPoll();
  // 取「任务」分区时的行数:和工作区一样只取展开显示的那几行(「名称」排序取全部)。
  const taskListLimit = useCallback(() => sidebarTaskListLimit({
    sort: taskSortRef.current,
    visibleCount: expandedSessionListsRef.current.get(NO_WORKSPACE_SESSION_LIST_KEY),
    pinnedIds: pinnedByWorkspaceRef.current.get(NO_WORKSPACE_PIN_SCOPE),
  }), []);
  const sidebarTreeOptions = useCallback((scope, limit) => {
    const prefix = `${scope}\u0000`;
    const target = treeNavigationRef.current;
    const targetScope = target?.noWorkspace ? NO_WORKSPACE_PIN_SCOPE : target?.workspaceHash;
    return {
      limit,
      sort: scope === NO_WORKSPACE_PIN_SCOPE ? sidebarTaskListSort(taskSortRef.current) : undefined,
      expanded: [...expandedSessionGroupsRef.current].filter(([key, open]) => open && key.startsWith(prefix))
        .map(([key]) => key.slice(prefix.length)),
      reveal: targetScope === scope && revealedSessionTargetRef.current !== sidebarRevealTargetKey(target)
        ? target?.sessionId : undefined,
    };
  }, []);
  // paged:这份结果是按页取的。取全部的结果(「名称」排序的任务)里 visibleRoots 就是
  // 总数,不能拿它去抬高展开的行数。
  const acceptSidebarTreePage = useCallback((scope, page, { paged = true } = {}) => {
    if (!page?.sidebarTree) return;
    // 每轮刷新都会走到这里;没有新展开的分组时不能调用 setState。
    commitIfChanged(expandedSessionGroupsRef, setExpandedSessionGroups, (prev) => {
      let next = prev;
      for (const session of page.sessions) {
        if (!session.sidebar_expanded || !session.sidebar_child_count) continue;
        const key = `${scope}\u0000${sidebarNodeKey(session)}`;
        if (next.get(key) !== true) {
          if (next === prev) next = new Map(prev);
          next.set(key, true);
        }
      }
      return next;
    });
    const requestedRoots = (expandedSessionListsRef.current.get(scope) || 5)
      + normalizePinnedIds(pinnedByWorkspaceRef.current.get(scope) || []).length;
    if (paged && page.visibleRoots > requestedRoots) {
      setExpandedSessionLists((prev) => {
        const next = new Map(prev).set(scope, Math.ceil(page.visibleRoots / 5) * 5);
        expandedSessionListsRef.current = next;
        return next;
      });
    }
  }, []);
  const toggleSessionGroup = useCallback((session) => {
    if (suppressSessionClickRef.current || treeSavingRef.current) return false;
    const scope = sessionPinScope(session);
    const key = `${scope}\u0000${sidebarNodeKey(session)}`;
    const previous = expandedSessionGroupsRef.current;
    const open = previous.has(key) ? previous.get(key) : session.sidebar_expanded === true;
    // 用户收起了当前会话所在的分组:就当它已经定位过。否则刚点开分组(会打开最新子会话)
    // 又马上收起时,子行还没画出来,下一次刷新仍带 reveal,服务端会把分组强制展开回去。
    const target = treeNavigationRef.current;
    if (open && sidebarParentContains(session, target?.sessionId)) {
      revealedSessionTargetRef.current = sidebarRevealTargetKey(target);
    }
    const next = new Map(previous).set(key, !open);
    expandedSessionGroupsRef.current = next;
    setExpandedSessionGroups(next);
    treeRevisionRef.current += 1;
    treeReloadRef.current?.(scope);
  }, []);
  const activeNavigationIdentity = useMemo(
    () => sidebarNavigationIdentity(activeRef),
    [activeRef],
  );

  const clearSessionHover = useCallback(() => {
    dispatchSessionHover({ type: SESSION_HOVER_LIFECYCLE_ACTIONS.CLEAR_ALL });
  }, []);

  // 任务列表滚离顶部时,固定导航下方显出分隔线;回到顶部隐去(lib/sidebarListDivider.js)。
  const handleSidebarListScroll = useCallback(() => {
    clearSessionHover();
    syncSidebarListDivider(sidebarFixedNavRef.current, sidebarScrollRef.current);
  }, [clearSessionHover]);

  useLayoutEffect(() => {
    syncSidebarListDivider(sidebarFixedNavRef.current, sidebarScrollRef.current);
  }, [collapsed]);

  useEffect(() => {
    if (collapsed) clearSessionHover();
  }, [clearSessionHover, collapsed]);

  useEffect(() => {
    const handlePointerDown = () => {
      dispatchSessionHover({ type: SESSION_HOVER_LIFECYCLE_ACTIONS.CLEAR_KEYBOARD });
    };
    const handleVisibilityChange = () => {
      if (document.hidden || document.visibilityState === 'hidden') clearSessionHover();
    };

    window.addEventListener('pointerdown', handlePointerDown, true);
    window.addEventListener('blur', clearSessionHover);
    document.addEventListener('visibilitychange', handleVisibilityChange);
    return () => {
      window.removeEventListener('pointerdown', handlePointerDown, true);
      window.removeEventListener('blur', clearSessionHover);
      document.removeEventListener('visibilitychange', handleVisibilityChange);
    };
  }, [clearSessionHover]);

  const replaceSessionSelectionIntent = useCallback((nextIntent) => {
    sessionSelectionIntentRef.current = nextIntent;
    setSessionSelectionIntent(nextIntent);
  }, []);

  const cancelSessionSelection = useCallback(({ cancelPending = true } = {}) => {
    sessionSelectionSequenceRef.current += 1;
    if (cancelPending) sessionLoadPoolRef.current?.cancelPending();
    sessionSelectionIntentRef.current = null;
    setSessionSelectionIntent(null);
    onSessionLoadStateChangeRef.current?.(null);
  }, []);

  const updateExpanded = useCallback((updater) => {
    commitIfChanged(expandedRef, setExpanded, updater);
  }, []);

  const toggleSidebarSection = useCallback((sectionId) => {
    setSectionExpansion((prev) => {
      const current = normalizeSidebarSectionExpansion(prev);
      return { ...current, [sectionId]: !current[sectionId] };
    });
  }, [setSectionExpansion]);

  // 共享任务(别人分享给我的会话)不是本机会话:打开走页面导航,不走会话的恢复流程。
  const openSharedTask = useStableCallback((task) => {
    cancelSessionSelection();
    sessionSelection.clear();
    onOpenSharedTask?.(task);
  });
  const removeSharedTask = useStableCallback(async (task) => {
    try {
      await api.deletePeer(task.id);
    } catch (e) {
      toast({ kind: 'err', text: '移除失败:' + (e?.message || '') });
      return;
    }
    notifySharedTasksChanged();
    onSharedTaskRemoved?.(task);
  });

  const syncRetainedSessionIds = useCallback((ids) => {
    const next = new Set(Array.from(ids || []).filter(Boolean));
    const prev = retainedSessionIdsRef.current;
    for (const sessionId of prev) {
      if (!next.has(sessionId)) connection.releaseSession(sessionId);
    }
    for (const sessionId of next) {
      if (!prev.has(sessionId)) connection.retainSession(sessionId);
    }
    retainedSessionIdsRef.current = next;
  }, []);

  useEffect(() => () => {
    syncRetainedSessionIds([]);
  }, [syncRetainedSessionIds]);

  useEffect(() => {
    const intent = sessionSelectionIntentRef.current;
    if (!intent) return;
    const revealedIntent = sidebarRevealTargetKey(revealTarget) === intent.revealKey;
    if (revealedIntent && activeRef?.resumePending !== true) {
      cancelSessionSelection({ cancelPending: false });
      return;
    }
    if (!revealedIntent && activeNavigationIdentity !== intent.baselineNavigationIdentity) {
      cancelSessionSelection();
    }
  }, [activeNavigationIdentity, activeRef?.resumePending, cancelSessionSelection, revealTarget]);

  useEffect(() => {
    if (handledSessionLoadResetSequenceRef.current === sessionLoadResetSequence) return;
    handledSessionLoadResetSequenceRef.current = sessionLoadResetSequence;
    cancelSessionSelection();
  }, [cancelSessionSelection, sessionLoadResetSequence]);

  useEffect(() => () => {
    sessionSelectionSequenceRef.current += 1;
    sessionSelectionIntentRef.current = null;
    sessionLoadPoolRef.current?.dispose();
    onSessionLoadStateChangeRef.current?.(null);
  }, []);

  const setPinnedMap = useCallback((updater) => {
    commitIfChanged(pinnedByWorkspaceRef, setPinnedByWorkspace, (prev) => {
      const rawNext = typeof updater === 'function' ? updater(prev) : updater;
      return rawNext instanceof Map ? new Map(rawNext) : new Map(Object.entries(rawNext || {}));
    });
  }, []);

  const setOpencodeImportPreview = useCallback((hash, preview) => {
    if (!hash) return;
    const normalized = normalizeOpencodeImportPreview(preview || {});
    commitIfChanged(opencodeImportPreviewsRef, setOpencodeImportPreviews,
      (prev) => new Map(prev).set(hash, normalized));
  }, []);

  const refreshOpencodeImportPreview = useCallback(async (ws) => {
    if (!ws?.hash || ws.hash === '__local__') return null;
    try {
      const preview = normalizeOpencodeImportPreview(await api.getOpencodeImportPreview(ws.hash));
      setOpencodeImportPreview(ws.hash, preview);
      return preview;
    } catch {
      const preview = normalizeOpencodeImportPreview({ available: false, count: 0 });
      setOpencodeImportPreview(ws.hash, preview);
      return preview;
    }
  }, [setOpencodeImportPreview]);

  useEffect(() => () => {
    if (opencodeImportPollRef.current) {
      window.clearTimeout(opencodeImportPollRef.current);
      opencodeImportPollRef.current = 0;
    }
  }, []);

  useEffect(() => () => {
    for (const timer of opencodeImportedHighlightTimersRef.current.values()) {
      window.clearTimeout(timer);
    }
    opencodeImportedHighlightTimersRef.current.clear();
  }, []);

  const setPinnedOrder = useCallback((updater) => {
    commitIfChanged(pinnedOrderItemsRef, setPinnedOrderItems, (prev) => (
      normalizePinnedOrderItems(typeof updater === 'function' ? updater(prev) : updater)));
  }, []);

  const setPinnedWorkspaceIds = useCallback((workspaceHash, ids) => {
    if (!workspaceHash) return;
    const normalized = normalizePinnedIds(ids);
    setPinnedMap((prev) => {
      const next = new Map(prev);
      if (normalized.length) next.set(workspaceHash, normalized);
      else next.delete(workspaceHash);
      return next;
    });
  }, [setPinnedMap]);

  const savePinnedScopeIds = useCallback((pinScope, ids) => {
    if (pinScope === NO_WORKSPACE_PIN_SCOPE) {
      return api.setNoWorkspacePinnedSessions(ids);
    }
    return api.setPinnedSessions(pinScope, ids);
  }, []);

  const applyPinnedReorder = useCallback(async ({
    workspaceHash,
    sourceId,
    sourceItems,
    targetWorkspaceHash,
    targetId,
    placement,
  }) => {
    if (!workspaceHash || !sourceId || !targetWorkspaceHash || !targetId || treeSavingRef.current || batchOperationRef.current) return;
    const previousMap = new Map(pinnedByWorkspaceRef.current);
    const previousOrder = normalizePinnedOrderItems(pinnedOrderItemsRef.current);
    const baseOrder = pinnedOrderItemsFromDom();
    const currentOrder = baseOrder.length ? baseOrder : previousOrder;
    const targetItem = { workspace_hash: targetWorkspaceHash, session_id: targetId };
    const sources = sourceItems || [{ workspace_hash: workspaceHash, session_id: sourceId }];
    const orderKey = item => sidebarSessionDragKey(item.workspace_hash, item.session_id);
    const nextOrder = reorderSidebarSelection(currentOrder, sources.map(orderKey), orderKey(targetItem), placement, orderKey);
    const orderChanged = !samePinnedOrderItems(currentOrder, nextOrder);
    if (!orderChanged) return;
    const scopes = [...new Set(sources.map(item => item.workspace_hash))];
    const updates = scopes.map(scope => {
      const previous = normalizePinnedIds(previousMap.get(scope) || []);
      const ordered = nextOrder.filter(item => item.workspace_hash === scope).map(item => item.session_id);
      return { scope, previous, next: [...ordered, ...previous.filter(id => !ordered.includes(id))] };
    }).filter(item => !sameStringArray(item.previous, item.next));

    treeSavingRef.current = true;
    treeRevisionRef.current += 1;
    updates.forEach(item => setPinnedWorkspaceIds(item.scope, item.next));
    setPinnedOrder(nextOrder);
    const savedScopes = [];
    try {
      for (const item of updates) {
        const saved = await savePinnedScopeIds(item.scope, item.next);
        savedScopes.push(item);
        setPinnedWorkspaceIds(item.scope, normalizePinnedIds(saved?.session_ids || item.next));
      }
      const saved = await api.setPinnedSessionOrder(nextOrder);
      setPinnedOrder(normalizePinnedOrderItems(saved?.items || nextOrder));
    } catch (e) {
      for (const item of savedScopes) {
        await savePinnedScopeIds(item.scope, item.previous).catch(() => {});
      }
      updates.forEach(item => setPinnedWorkspaceIds(item.scope, item.previous));
      setPinnedOrder(previousOrder);
      toast({ kind: 'err', text: '置顶排序失败:' + (e.message || '') });
    } finally {
      treeSavingRef.current = false;
    }
  }, [savePinnedScopeIds, setPinnedOrder, setPinnedWorkspaceIds]);

  const updatePinnedDragTarget = useCallback((clientY, clientX) => {
    const drag = pinnedDragRef.current;
    if (!drag) return;
    const target = pinnedDropTargetForPointer(clientY, clientX);
    if (!target || drag.sourceKeys.includes(target.targetKey) || drag.entries.some(entry => !entry.pinned)) {
      drag.targetId = '';
      drag.targetKey = '';
      setPinnedDragState({ sourceKey: drag.sourceKey, sourceKeys: drag.sourceKeys, targetKey: '', placement: '' });
      return;
    }
    drag.targetWorkspaceHash = target.targetWorkspaceHash;
    drag.targetId = target.targetId;
    drag.targetKey = target.targetKey;
    drag.placement = target.placement;
    setPinnedDragState({
      sourceKey: drag.sourceKey,
      sourceKeys: drag.sourceKeys,
      targetKey: target.targetKey,
      placement: target.placement,
    });
  }, []);

  const updateSessionDragScroll = useCallback((clientY) => {
    const scrollEl = sidebarScrollRef.current;
    if (!scrollEl) return;
    const rect = scrollEl.getBoundingClientRect();
    if (clientY < rect.top + SESSION_DRAG_EDGE_SCROLL_PX) {
      scrollEl.scrollTop -= SESSION_DRAG_EDGE_SCROLL_STEP;
    } else if (clientY > rect.bottom - SESSION_DRAG_EDGE_SCROLL_PX) {
      scrollEl.scrollTop += SESSION_DRAG_EDGE_SCROLL_STEP;
    }
  }, []);

  const finishPinnedDrag = useCallback((commit) => {
    const drag = pinnedDragRef.current;
    if (!drag) return;
    drag.cleanup?.();
    pinnedDragRef.current = null;
    document.body.classList.remove('ace-sidebar-session-reordering');
    setPinnedDragState(null);
    setSessionDragGhost(null);
    if (drag.dragging) {
      suppressSessionClickRef.current = true;
      window.setTimeout(() => {
        suppressSessionClickRef.current = false;
      }, 80);
    }
    if (commit && drag.dragging) {
      applyPinnedReorder({
        workspaceHash: drag.workspaceHash,
        sourceId: drag.sourceId,
        sourceItems: drag.entries.map(entry => ({ workspace_hash: sessionPinScope(entry.session), session_id: entry.session.id })),
        targetWorkspaceHash: drag.targetWorkspaceHash || drag.workspaceHash,
        targetId: drag.targetId,
        placement: drag.placement || 'before',
      });
    }
  }, [applyPinnedReorder]);

  const workspaceNameForHash = useStableCallback(hash => (
    workspaces.find(workspace => workspace.hash === hash)?.name || ''
  ));

  const handlePinnedPointerDown = useStableCallback((event, session, title) => {
    if (folderGestureRef.current || treeSavingRef.current || batchOperationRef.current
      || event.button !== 0 || event.shiftKey || event.ctrlKey || event.metaKey
      || event.target?.closest?.('[data-sidebar-row-control="true"], input, textarea, select')) return;
    clearSessionHover();
    const entries = sessionSelection.dragEntries(session, true);
    startSidebarSessionPointerDrag({
      showSessionTime,
      event,
      session,
      title,
      entries,
      sessionReferences: sessionReferencesFromEntries(entries, { workspaceNameFor: workspaceNameForHash }),
      dragRef: pinnedDragRef,
      conflictingDragRef: workspaceDragRef,
      finishDrag: finishPinnedDrag,
      setDragState: setPinnedDragState,
      setDragGhost: setSessionDragGhost,
      updateDragScroll: updateSessionDragScroll,
      updateDragTarget: updatePinnedDragTarget,
    });
  });

  const updateWorkspaceDragTarget = useStableCallback((clientY, clientX) => {
    const drag = workspaceDragRef.current;
    if (!drag) return;
    drag.lastX = clientX ?? drag.lastX ?? drag.startX;
    const compatible = drag.entries.every(entry => !entry.pinned && sessionPinScope(entry.session) === drag.workspaceHash);
    const target = compatible
      ? workspaceDropTargetForPointer(clientY, drag.workspaceHash, drag.sourceId, drag.lastX, drag.entries.map(entry => entry.session)) : null;
    if (!target || (drag.workspaceHash === NO_WORKSPACE_PIN_SCOPE && sidebarSort.tasks !== 'manual'
      && sidebarTaskDropIsReorder(target, drag.entries.map(entry => entry.session)))) {
      drag.targetId = '';
      drag.targetKey = '';
      drag.targetTreeKey = '';
      setWorkspaceDragState({ sourceKey: drag.sourceKey, sourceKeys: drag.sourceKeys, targetKey: '', placement: '' });
      return;
    }
    drag.targetWorkspaceHash = drag.workspaceHash;
    drag.targetId = target.targetId;
    drag.targetKey = target.targetKey;
    drag.placement = target.placement;
    drag.targetTreeKey = target.key;
    setWorkspaceDragState({
      sourceKey: drag.sourceKey,
      sourceKeys: drag.sourceKeys,
      targetKey: target.targetKey,
      placement: target.placement,
    });
  });

  const finishWorkspaceDrag = useCallback((commit) => {
    const drag = workspaceDragRef.current;
    if (!drag) return;
    drag.cleanup?.();
    workspaceDragRef.current = null;
    document.body.classList.remove('ace-sidebar-session-reordering');
    setWorkspaceDragState(null);
    setSessionDragGhost(null);
    if (drag.dragging) {
      suppressSessionClickRef.current = true;
      window.setTimeout(() => {
        suppressSessionClickRef.current = false;
      }, 80);
    }
    if (commit && drag.dragging && drag.targetTreeKey && drag.targetId && !treeSavingRef.current) {
      const sources = drag.entries.map(entry => entry.session);
      const source = sources[0];
      if (!source) return;
      treeSavingRef.current = true;
      treeRevisionRef.current += 1;
      workspaceSessionLoadSeqRef.current.set(drag.workspaceHash, (workspaceSessionLoadSeqRef.current.get(drag.workspaceHash) || 0) + 1);
      const scope = drag.workspaceHash;
      const opts = sidebarTreeOptions(scope, scope === NO_WORKSPACE_PIN_SCOPE ? taskListLimit() : (expandedSessionListsRef.current.get(scope) || 5));
      api.moveSidebarSession(scope === NO_WORKSPACE_PIN_SCOPE ? '' : scope, {
        ...(sources.length > 1 ? { sources: sources.map(sidebarNodeKey) } : { source: sidebarNodeKey(source) }),
        target: drag.targetTreeKey, placement: drag.placement,
      }, opts).then((raw) => {
        const page = normalizeWorkspaceSessionListResponse(raw);
        treeApplyRef.current?.(scope, page, opts);
        const moved = page.sessions.find(row => sidebarNodeKey(row) === sidebarNodeKey(source) || row.id === source.id);
        const root = moved?.sidebar_parent_key
          ? page.sessions.find(row => sidebarNodeKey(row) === moved.sidebar_parent_key) : moved;
        if (root && root.sidebar_rank >= 5) {
          setExpandedSessionLists(prev => {
            const next = new Map(prev).set(scope, Math.ceil((root.sidebar_rank + 1) / 5) * 5);
            expandedSessionListsRef.current = next;
            return next;
          });
        }
      }).catch(() => {
        toast({ kind: 'err', text: tr('保存会话分组失败，请重试') });
      }).finally(() => { treeSavingRef.current = false; });
    }
  }, [sidebarTreeOptions, taskListLimit]);

  const handleWorkspacePointerDown = useStableCallback((event, session, title) => {
    if (folderGestureRef.current || treeSavingRef.current || batchOperationRef.current
      || event.button !== 0 || event.shiftKey || event.ctrlKey || event.metaKey
      || event.target?.closest?.('[data-sidebar-row-control="true"], input, textarea, select')) return;
    clearSessionHover();
    const entries = sessionSelection.dragEntries(session, false);
    startSidebarSessionPointerDrag({
      showSessionTime,
      event,
      session,
      title,
      entries,
      sessionReferences: sessionReferencesFromEntries(entries, { workspaceNameFor: workspaceNameForHash }),
      dragRef: workspaceDragRef,
      conflictingDragRef: pinnedDragRef,
      finishDrag: finishWorkspaceDrag,
      setDragState: setWorkspaceDragState,
      setDragGhost: setSessionDragGhost,
      updateDragScroll: updateSessionDragScroll,
      updateDragTarget: updateWorkspaceDragTarget,
    });
  });

  useEffect(() => () => {
    pinnedDragRef.current?.cleanup?.();
    workspaceDragRef.current?.cleanup?.();
    pinnedDragRef.current = null;
    workspaceDragRef.current = null;
    document.body.classList.remove('ace-sidebar-session-reordering');
  }, []);

  const togglePinnedSession = useStableCallback(async (session, nextPinned, { silent = false, batch = false } = {}) => {
    if ((batchOperationRef.current && !batch) || treeSavingRef.current) return false;
    const id = session?.id || session?.sessionId || session?.session_id || '';
    const pinScope = sessionPinScope(session, activeWorkspaceHash);
    if (!id || !pinScope) return false;

    const previous = normalizePinnedIds(pinnedByWorkspaceRef.current.get(pinScope) || []);
    const shouldPin = typeof nextPinned === 'boolean' ? nextPinned : !previous.includes(id);
    if (shouldPin === previous.includes(id)) return true;
    const next = shouldPin ? pinSessionId(previous, id) : unpinSessionId(previous, id);
    const previousOrder = normalizePinnedOrderItems(pinnedOrderItemsRef.current);
    const orderItem = { workspace_hash: pinScope, session_id: id };
    const nextOrder = shouldPin
      ? pinPinnedOrderItem(previousOrder, orderItem)
      : unpinPinnedOrderItem(previousOrder, orderItem);
    setPinnedWorkspaceIds(pinScope, next);
    setPinnedOrder(nextOrder);

    let pinStateSaved = false;
    try {
      // 全局 order PUT 会按当前各 scope pin store 剪枝。先保存 scope,
      // 再保存 order,避免新置顶项在并发竞态里被服务端当成无效条目丢掉。
      const saved = await savePinnedScopeIds(pinScope, next);
      pinStateSaved = true;
      const savedOrder = await api.setPinnedSessionOrder(nextOrder);
      setPinnedWorkspaceIds(pinScope, normalizePinnedIds(saved?.session_ids || next));
      setPinnedOrder(normalizePinnedOrderItems(savedOrder?.items || nextOrder));
      if (!silent) toast({ kind: 'ok', text: shouldPin ? '已置顶' : '已取消置顶' });
      return true;
    } catch (e) {
      if (pinStateSaved) {
        await savePinnedScopeIds(pinScope, previous).catch(() => {});
      }
      setPinnedWorkspaceIds(pinScope, previous);
      setPinnedOrder(previousOrder);
      if (!silent) toast({ kind: 'err', text: (shouldPin ? '置顶失败:' : '取消置顶失败:') + (e.message || '') });
      return false;
    }
  });

  const setSessionWorkspaceLoading = useCallback((hashes, loading) => {
    const normalized = Array.from(new Set(Array.from(hashes || []).filter(Boolean)));
    if (normalized.length === 0) return;
    setSessionLoadingWorkspaces((prev) => {
      const next = new Set(prev);
      for (const hash of normalized) {
        if (loading) next.add(hash);
        else next.delete(hash);
      }
      return next;
    });
  }, []);

  const noteSessionWorkspaceLoadResult = useCallback((hash, ok) => {
    setSessionFailedWorkspaces((prev) => noteWorkspaceSessionLoadResult(prev, hash, ok));
  }, []);

  const setSessionWorkspacesLoaded = useCallback((hashes, loaded) => {
    const normalized = Array.from(new Set(Array.from(hashes || []).filter(Boolean)));
    if (normalized.length === 0) return;
    commitIfChanged(sessionLoadedWorkspacesRef, setSessionLoadedWorkspaces, (prev) => {
      const next = new Set(prev);
      for (const hash of normalized) {
        if (loaded) next.add(hash);
        else next.delete(hash);
      }
      return next;
    });
  }, []);

  const markWorkspaceSessionsFullyLoaded = useCallback((hash, fullyLoaded) => {
    const workspaceHash = String(hash || '').trim();
    if (!workspaceHash) return;
    commitIfChanged(sessionFullyLoadedWorkspacesRef, setSessionFullyLoadedWorkspaces, (prev) => {
      const next = new Set(prev);
      if (fullyLoaded) next.add(workspaceHash);
      else next.delete(workspaceHash);
      return next;
    });
  }, []);

  const applyWorkspaceSessionList = useCallback((workspace, page, { appendNewSessions = false } = {}) => {
    const hash = workspace?.hash || '';
    if (!hash) return;
    acceptSidebarTreePage(hash, page);
    const list = page?.sessions;
    const total = page?.total;
    const incoming = (Array.isArray(list) ? list : [])
      .filter((session) => !isNoWorkspaceSession(session))
      .map((session) => normalizeWorkspaceSession(session, workspace));
    const knownTotal = page?.sidebarTree ? page.total : Number.isFinite(total) && total >= incoming.length
      ? Math.floor(total)
      : incoming.length;
    setSessionListTotals((prev) => {
      const next = new Map(prev);
      next.set(hash, knownTotal);
      return next;
    });
    setSessions((prev) => retainUnrefreshedSidebarSessions(prev, incoming, {
      refreshedWorkspaceHashes: [hash],
      pinnedByWorkspace: pinnedByWorkspaceRef.current,
      refreshNoWorkspace: false,
      appendNewSessions,
    }));
    setStatusBySession((prev) => applySidebarSessionStatuses(prev, incoming));
    setSessionWorkspacesLoaded([hash], true);
    noteSessionWorkspaceLoadResult(hash, true);
    // 后端截断时 total 只是上界,拿 length 比它会把「已全量」判错;has_more
    // 才是权威信号。
    markWorkspaceSessionsFullyLoaded(hash, page?.hasMore === false);
  }, [acceptSidebarTreePage, markWorkspaceSessionsFullyLoaded, noteSessionWorkspaceLoadResult, setSessionWorkspacesLoaded]);

  // 一份「任务」分区的结果里会话行之外的部分:总数、是否取全、排在这一页后面的未读 /
  // 运行中任务。request 是取这份结果时用的参数。返回会话行和页外任务,由调用方合进列表。
  const acceptTaskPage = useCallback((page, request) => {
    const scope = NO_WORKSPACE_PIN_SCOPE;
    acceptSidebarTreePage(scope, page, { paged: Number(request?.limit) > 0 });
    const incoming = page.sessions.filter(isNoWorkspaceSession).map(normalizeNoWorkspaceSession);
    const overflow = sidebarTaskOverflow(page, request).map(normalizeNoWorkspaceSession);
    taskOverflowRef.current = overflow;
    setTaskOverflow(overflow);
    setSessionListTotals((prev) => new Map(prev).set(scope, page.total));
    markWorkspaceSessionsFullyLoaded(scope, page.hasMore === false);
    // 任务栏角标数的是全部未读任务,页外的也算。
    desktopTaskbarBadge.replaceScope('', sidebarSessionStatusRows([...incoming, ...overflow]));
    return { incoming, overflow };
  }, [acceptSidebarTreePage, markWorkspaceSessionsFullyLoaded]);

  const loadWorkspaceSessions = useStableCallback(async (hash, { visibleCount, silent = false } = {}) => {
    const workspaceHash = String(hash || '').trim();
    if (!workspaceHash) return;
    const workspace = workspaces.find((item) => item.hash === workspaceHash)
      || { hash: workspaceHash };
    const wantedRows = visibleCount ?? expandedSessionListsRef.current.get(workspaceHash) ?? SIDEBAR_SESSION_COLLAPSE_LIMIT;
    const appendNewSessions = wantedRows > SIDEBAR_SESSION_COLLAPSE_LIMIT;
    const query = sidebarWorkspaceSessionListQuery({
      visibleCount: wantedRows,
      pinnedIds: pinnedByWorkspaceRef.current.get(workspaceHash),
    });
    const cached = silent || sessionLoadedWorkspacesRef.current.has(workspaceHash);
    if (workspaceNeedsInitialSidebarLoad({
      hasCachedSessions: workspaceHasCachedSidebarSessions(sessionsRef.current, workspaceHash),
      hasLoaded: cached,
    })) {
      setSessionWorkspaceLoading([workspaceHash], true);
    }

    const sequence = (workspaceSessionLoadSeqRef.current.get(workspaceHash) || 0) + 1;
    workspaceSessionLoadSeqRef.current.set(workspaceHash, sequence);
    const pagePromise = (async () => {
      return normalizeWorkspaceSessionListResponse(
        await api.listSidebarSessions(workspaceHash, sidebarTreeOptions(workspaceHash, query.limit)),
      );
    })();
    pendingWorkspaceLoadsRef.current.set(workspaceHash, { sequence, query, promise: pagePromise });
    try {
      const payload = await pagePromise;
      if (workspaceSessionLoadSeqRef.current.get(workspaceHash) !== sequence) return;
      applyWorkspaceSessionList(workspace, payload, { appendNewSessions });
    } catch {
      // 失败不致命(下一轮刷新会重试),但要记下来:否则这个工作区一直显示「加载中」。
      if (workspaceSessionLoadSeqRef.current.get(workspaceHash) === sequence) {
        noteSessionWorkspaceLoadResult(workspaceHash, false);
      }
    } finally {
      if (pendingWorkspaceLoadsRef.current.get(workspaceHash)?.sequence === sequence) {
        pendingWorkspaceLoadsRef.current.delete(workspaceHash);
      }
      if (workspaceSessionLoadSeqRef.current.get(workspaceHash) === sequence) {
        setSessionWorkspaceLoading([workspaceHash], false);
      }
    }
  });

  // request:取这份结果时用的参数(任务分区据此判断是不是按页取的)。
  treeApplyRef.current = (scope, page, request) => {
    if (scope !== NO_WORKSPACE_PIN_SCOPE) {
      applyWorkspaceSessionList(workspaces.find(workspace => workspace.hash === scope) || { hash: scope }, page);
      return;
    }
    const { incoming, overflow } = acceptTaskPage(page, request);
    // 这份结果不是定时刷新取来的:界面上的任务列表不再等于上次定时刷新的那一份。
    taskListPollRef.current.invalidate();
    setSessions(previous => retainUnrefreshedSidebarSessions(previous, incoming, {
      refreshNoWorkspace: true, pinnedByWorkspace: pinnedByWorkspaceRef.current,
    }));
    setStatusBySession((prev) => applySidebarSessionStatuses(prev, [...incoming, ...overflow]));
  };
  // 按当前展开的行数和排序方式取一次「任务」分区。quiet:失败不提示,下一轮定时刷新会重试。
  const loadTaskPage = useStableCallback(async ({ quiet = false } = {}) => {
    const scope = NO_WORKSPACE_PIN_SCOPE;
    const revision = treeRevisionRef.current;
    const sequence = (workspaceSessionLoadSeqRef.current.get(scope) || 0) + 1;
    workspaceSessionLoadSeqRef.current.set(scope, sequence);
    const request = sidebarTreeOptions(scope, taskListLimit());
    try {
      const data = await api.listSidebarSessions('', request);
      // 晚到的旧结果不能盖掉更新的一份(5 行的结果盖掉刚展开的 10 行)。
      if (revision === treeRevisionRef.current && sidebarWorkspacePageIsCurrent(
        workspaceSessionLoadSeqRef.current.get(scope), sequence,
      )) treeApplyRef.current(scope, normalizeWorkspaceSessionListResponse(data), request);
    } catch {
      if (!quiet) toast({ kind: 'err', text: tr('读取会话分组失败，请重试') });
    }
  });
  treeReloadRef.current = (scope) => (scope !== NO_WORKSPACE_PIN_SCOPE
    ? loadWorkspaceSessions(scope, { silent: true })
    : loadTaskPage());
  // 换排序方式后马上按新的方式取一次:顺序由服务端排,行数也可能不同(「名称」取全部)。
  const loadedTaskSortRef = useRef(sidebarSort.tasks);
  useEffect(() => {
    if (loadedTaskSortRef.current === sidebarSort.tasks) return;
    loadedTaskSortRef.current = sidebarSort.tasks;
    loadTaskPage({ quiet: true });
  }, [sidebarSort.tasks, loadTaskPage]);

  const toggleSessionListExpanded = useStableCallback((hash, action) => {
    if (!hash) return;
    const collapsing = action === 'collapse';
    // 手动选择批次优先于当前会话的自动揭示，直到发生新的会话导航。
    sessionListDisclosureCompactRef.current.add(hash);
    if (collapsing) {
      // 在路上的任务结果是按折叠前的行数取的,回来会把列表重新撑开:让它作废。
      if (hash === NO_WORKSPACE_SESSION_LIST_KEY) {
        workspaceSessionLoadSeqRef.current.set(hash, (workspaceSessionLoadSeqRef.current.get(hash) || 0) + 1);
      }
      setExpandedSessionLists((prev) => {
        const next = new Map(prev);
        next.delete(hash);
        expandedSessionListsRef.current = next;
        return next;
      });
      return;
    }
    const visibleCount = (expandedSessionListsRef.current.get(hash) ?? SIDEBAR_SESSION_COLLAPSE_LIMIT)
      + SIDEBAR_SESSION_COLLAPSE_LIMIT;
    expandedSessionListsRef.current = new Map(expandedSessionListsRef.current).set(hash, visibleCount);
    setExpandedSessionLists(expandedSessionListsRef.current);
    if (sessionFullyLoadedWorkspaces.has(hash)) return;
    // 很快就取回来时不换按钮文字,免得闪一下。
    const markExpanding = (expanding) => setExpandingSessionLists((prev) => {
      if (prev.has(hash) === expanding) return prev;
      const next = new Set(prev);
      if (expanding) next.add(hash);
      else next.delete(hash);
      return next;
    });
    const slow = window.setTimeout(() => markExpanding(true), 150);
    // 任务也按页取:多展开的那几行要现取。
    const loading = hash === NO_WORKSPACE_SESSION_LIST_KEY
      ? loadTaskPage({ quiet: true })
      : loadWorkspaceSessions(hash, { visibleCount, silent: sessionLoadedWorkspaces.has(hash) });
    loading.catch(() => {}).finally(() => {
      window.clearTimeout(slow);
      markExpanding(false);
    });
  });

  useEffect(() => {
    const handler = (event) => {
      const detail = event.detail || {};
      togglePinnedSession({
        id: detail.sessionId,
        workspace_hash: detail.workspaceHash,
        no_workspace: !!detail.noWorkspace,
      }, detail.pinned);
    };
    window.addEventListener(SESSION_PIN_TOGGLE_EVENT, handler);
    return () => window.removeEventListener(SESSION_PIN_TOGGLE_EVENT, handler);
  }, [togglePinnedSession]);

  // polled:5 秒定时器触发的刷新。只有它可以对「任务」分区带内容指纹。
  const refresh = useCallback(async (preferredHash = null, { polled = false } = {}) => {
    if (treeSavingRef.current || batchOperationRef.current || archiveOperationsRef.current.size > 0) return;
    const treeRevision = treeRevisionRef.current;
    const { activeWorkspaceHash, revealTarget } = refreshSelectionRef.current;
    const revealWorkspaceHash = revealTarget.noWorkspace ? '' : revealTarget.workspaceHash;
    const requestedHash = preferredHash == null
      ? (revealTarget.noWorkspace ? '' : (revealWorkspaceHash || activeWorkspaceHash))
      : preferredHash;
    if (refreshingRef.current) {
      pendingRefreshHashRef.current = requestedHash || (revealTarget.noWorkspace ? '' : activeWorkspaceHash) || pendingRefreshHashRef.current;
      return;
    }
    refreshingRef.current = true;
    const workspaceOrderRefresh = workspaceOrderControllerRef.current.captureRefresh();
    try {
      const activeNoWorkspace = !!revealTarget.noWorkspace && !requestedHash;
      let workspaceArr = [];
      try {
        const list = await api.listWorkspaces();
        // 更新时间单独存:留在 workspaces 里,每轮回复都会换掉整份列表。
        workspaceArr = Array.isArray(list)
          ? list.map(({ active_updated_at: _, ...w }) => ({ ...w, daemon_state: w.daemon_state || 'running' }))
          : [];
        if (Array.isArray(list)) setWorkspaceActivity((prev) => noteActiveWorkspaces(prev, list));
      } catch {
        workspaceArr = [];
      }

      if (workspaceArr.length === 0 && hasDesktopBridge()) {
        try {
          const list = parseDesktopResult(await window.aceDesktop_listWorkspaces());
          workspaceArr = Array.isArray(list) ? list : [];
        } catch {
          workspaceArr = [];
        }
      }

      if (workspaceArr.length === 0 && !hasDesktopBridge()) {
        workspaceArr = [{ hash: '__local__', cwd: '', name: '当前会话',
                          daemon_state: 'running', active: true }];
      }
      if (treeRevision !== treeRevisionRef.current) return;

      const availableHashes = new Set(workspaceArr.map((w) => w.hash).filter(Boolean));
      const canAutoExpandWorkspace = (hash) => allowSidebarWorkspaceAutoExpand(hash, {
        workspaceCollapseAll: workspaceCollapseAllRef.current,
        userCollapsedWorkspaces: userCollapsedWorkspacesRef.current,
      });
      const chosen = activeNoWorkspace
        ? ''
        : ((requestedHash && availableHashes.has(requestedHash))
          ? requestedHash
          : (workspaceArr.find((w) => w.active)?.hash || workspaceArr[0]?.hash || ''));
      const withActive = workspaceArr.map((w) => ({ ...w, active: !!chosen && w.hash === chosen }));
      const expandedHashes = new Set(expandedRef.current);
      if (canAutoExpandWorkspace(chosen)) expandedHashes.add(chosen);
      if (canAutoExpandWorkspace(revealWorkspaceHash) && availableHashes.has(revealWorkspaceHash)) {
        expandedHashes.add(revealWorkspaceHash);
      }
      setActiveWorkspaceHash(chosen);
      workspaceOrderControllerRef.current.acceptRefresh(withActive, workspaceOrderRefresh);
      const earlyVisibleWorkspaceHashes = withActive
        .filter((w) => w.active || w.hash === '__local__' || expandedHashes.has(w.hash) || w.hash === revealWorkspaceHash)
        .map((w) => w.hash)
        .filter(Boolean);

      // refresh 由 5 秒定时器驱动,所以这两处扇出决定了侧边栏的稳态请求量。
      // 对全部 workspace 各发一次会占满浏览器仅有的 6 条并发连接,把用户点击
      // 展开时那个会话列表请求挤到队尾 —— 服务端只要十几毫秒,排队却要 400ms+。
      const opencodeTargets = new Set(opencodePreviewTargets(
        withActive, earlyVisibleWorkspaceHashes, opencodePreviewProbedRef.current));
      withActive
        .filter((w) => w.hash && opencodeTargets.has(w.hash))
        .forEach((w) => {
          opencodePreviewProbedRef.current.add(w.hash);
          refreshOpencodeImportPreview(w).catch(() => {});
        });
      const loadWorkspacePage = async (workspace, query) => {
        return {
          workspace,
          ...normalizeWorkspaceSessionListResponse(
            await api.listSidebarSessions(
              workspace.hash,
              sidebarTreeOptions(workspace.hash, query.limit),
            ),
          ),
        };
      };
      // 会话行是侧边栏的主体，不能等待置顶等辅助数据后才开始请求。
      const startWorkspacePageLoad = (workspace) => {
        const pendingFull = pendingWorkspaceLoadsRef.current.get(workspace.hash);
        if (pendingFull && sidebarWorkspacePageIsCurrent(
          workspaceSessionLoadSeqRef.current.get(workspace.hash), pendingFull.sequence,
        )) {
          // 用户的全量请求尚未完成时，后台摘要不能推进代次使它失效。
          return {
            sequence: pendingFull.sequence,
            query: pendingFull.query,
            result: settleSidebarWorkspacePage(pendingFull.promise.then((page) => ({ workspace, ...page }))),
          };
        }
        const sequence = (workspaceSessionLoadSeqRef.current.get(workspace.hash) || 0) + 1;
        workspaceSessionLoadSeqRef.current.set(workspace.hash, sequence);
        const query = sidebarWorkspaceSessionListQuery({
          visibleCount: expandedSessionListsRef.current.get(workspace.hash),
          pinnedIds: pinnedByWorkspaceRef.current.get(workspace.hash),
        });
        return {
          sequence,
          query,
          result: settleSidebarWorkspacePage(loadWorkspacePage(workspace, query)).then((result) => {
            if (result.ok && treeRevision === treeRevisionRef.current && sidebarWorkspacePageIsCurrent(
              workspaceSessionLoadSeqRef.current.get(workspace.hash), sequence,
            )) {
              applyWorkspaceSessionList(workspace, result.page);
              setSessionWorkspaceLoading([workspace.hash], false);
            } else if (!result.ok && treeRevision === treeRevisionRef.current && sidebarWorkspacePageIsCurrent(
              workspaceSessionLoadSeqRef.current.get(workspace.hash), sequence,
            )) {
              noteSessionWorkspaceLoadResult(workspace.hash, false);
            }
            return result;
          }),
        };
      };
      const earlyVisibleWorkspaces = withActive.filter((workspace) => (
        earlyVisibleWorkspaceHashes.includes(workspace.hash)
      ));
      const earlyWorkspacePages = new Map(earlyVisibleWorkspaces.map((workspace) => [
        workspace.hash,
        startWorkspacePageLoad(workspace),
      ]));
      const noWorkspaceOptions = sidebarTreeOptions(NO_WORKSPACE_PIN_SCOPE, taskListLimit());
      // 之后发出的任务请求(展开显示、拖动、归档、换排序)会让这一份作废,见下面取用的地方。
      const taskSequence = (workspaceSessionLoadSeqRef.current.get(NO_WORKSPACE_PIN_SCOPE) || 0) + 1;
      workspaceSessionLoadSeqRef.current.set(NO_WORKSPACE_PIN_SCOPE, taskSequence);
      const noWorkspaceListPromise = api.listSidebarSessions(
        '', taskListPollRef.current.requestOptions(noWorkspaceOptions, { polled }),
      ).catch(() => null);

      const pinnedTargets = new Set(pinnedRefreshTargets(withActive, earlyVisibleWorkspaceHashes));
      const [pinnedPairs, noWorkspacePinnedIds] = await Promise.all([
        Promise.all(withActive.map(async (w) => {
          if (!w.hash) return [w.hash, []];
          // 不在本轮目标里的沿用缓存值,绝不能清空 —— 否则展开折叠已久的
          // workspace 时置顶标记会先消失再回来。
          if (!pinnedTargets.has(w.hash)) {
            return [w.hash, normalizePinnedIds(pinnedByWorkspaceRef.current.get(w.hash) || [])];
          }
          try {
            const state = await api.getPinnedSessions(w.hash);
            return [w.hash, normalizePinnedIds(state?.session_ids || [])];
          } catch {
            return [w.hash, normalizePinnedIds(pinnedByWorkspaceRef.current.get(w.hash) || [])];
          }
        })),
        api.getNoWorkspacePinnedSessions()
          .then((state) => normalizePinnedIds(state?.session_ids || []))
          .catch(() => normalizePinnedIds(
            pinnedByWorkspaceRef.current.get(NO_WORKSPACE_PIN_SCOPE) || [],
          )),
      ]);
      if (treeRevision !== treeRevisionRef.current) return;
      const nextPinnedMap = new Map();
      for (const [hash, ids] of pinnedPairs) {
        if (hash && ids.length) nextPinnedMap.set(hash, ids);
      }
      if (noWorkspacePinnedIds.length) {
        nextPinnedMap.set(NO_WORKSPACE_PIN_SCOPE, noWorkspacePinnedIds);
      }
      setPinnedMap(nextPinnedMap);
      try {
        const orderState = await api.getPinnedSessionOrder();
        if (treeRevision !== treeRevisionRef.current) return;
        setPinnedOrder(normalizePinnedOrderItems(orderState?.items || []));
      } catch {
        setPinnedOrder(pinnedOrderItemsRef.current);
      }
      const pinnedWorkspaceHashes = new Set(Array.from(nextPinnedMap.entries())
        .filter(([, ids]) => ids.length > 0)
        .map(([hash]) => hash));

      updateExpanded((prev) => {
        const next = new Set(prev);
        for (const w of withActive) {
          if (w.active && canAutoExpandWorkspace(w.hash)) next.add(w.hash);
        }
        if (canAutoExpandWorkspace(revealWorkspaceHash) && availableHashes.has(revealWorkspaceHash)) {
          next.add(revealWorkspaceHash);
        }
        return next;
      });
      desktopTaskbarBadge.retainWorkspaces(withActive.map((w) => w.hash));
      // 全部工作区都订阅状态:折叠的工作区不加载会话行,它的进行中 / 未读汇总只能靠
      // 订阅时 daemon 推的状态快照(WebSocket 消息,不占浏览器的 HTTP 连接)。
      withActive.forEach((w) => connection.subscribeWorkspaceStatus(w.hash));

      const visibleWorkspaces = withActive.filter((w) => w.active || w.hash === '__local__' || expandedHashes.has(w.hash) || pinnedWorkspaceHashes.has(w.hash) || w.hash === revealWorkspaceHash);
      const visibleWorkspaceHashes = visibleWorkspaces.map((w) => w.hash).filter(Boolean);
      const visibleWorkspaceHashSet = new Set(visibleWorkspaceHashes);
      const hiddenWorkspaceHashes = withActive
        .map((w) => w.hash)
        .filter((hash) => hash && !visibleWorkspaceHashSet.has(hash));
      setSessionWorkspaceLoading(hiddenWorkspaceHashes, false);
      const initiallyLoadingWorkspaceHashes = visibleWorkspaceHashes.filter((hash) => (
        workspaceNeedsInitialSidebarLoad({
          hasCachedSessions: workspaceHasCachedSidebarSessions(sessionsRef.current, hash),
          hasLoaded: sessionLoadedWorkspacesRef.current.has(hash),
        })
      ));
      setSessionWorkspaceLoading(initiallyLoadingWorkspaceHashes, true);
      let refreshedWorkspaceHashes = [];
      let settledPages = [];
      try {
        settledPages = await Promise.all(visibleWorkspaces.map(async (workspace) => {
          let request = earlyWorkspacePages.get(workspace.hash)
            || startWorkspacePageLoad(workspace);
          let result = await request.result;
          const neededQuery = sidebarWorkspaceSessionListQuery({
            visibleCount: expandedSessionListsRef.current.get(workspace.hash),
            pinnedIds: nextPinnedMap.get(workspace.hash),
          });
          // 先用缓存置顶数启动请求；本轮发现更多置顶项时补足普通五条。
          // 补请求也必须尊重较新的用户全量请求，不能重新抢走它的代次。
          if (result.ok && result.page.hasMore && request.query.limit !== undefined
            && neededQuery.limit > request.query.limit && sidebarWorkspacePageIsCurrent(
              workspaceSessionLoadSeqRef.current.get(workspace.hash), request.sequence,
            )) {
            request = startWorkspacePageLoad(workspace);
            result = await request.result;
          }
          return { workspace, sequence: request.sequence, result };
        }));
        // 所有等待结束后再检查代次，不能让这里较慢的请求造成旧摘要回写。
        const noWorkspaceResponse = await noWorkspaceListPromise;
        if (treeRevision !== treeRevisionRef.current) return;
        // 「没变」、请求失败、已经被更新的任务请求取代(晚到的 5 行不能盖掉刚展开的 10 行),
        // 都走同一条路:任务行保持原样,下面不替换、不重算。
        const taskResponseCurrent = sidebarWorkspacePageIsCurrent(
          workspaceSessionLoadSeqRef.current.get(NO_WORKSPACE_PIN_SCOPE), taskSequence);
        const noWorkspaceRaw = taskResponseCurrent && noWorkspaceResponse
          && !taskListPollRef.current.consumeUnchanged(noWorkspaceResponse)
          ? normalizeWorkspaceSessionListResponse(noWorkspaceResponse) : null;
        const taskPage = noWorkspaceRaw ? acceptTaskPage(noWorkspaceRaw, noWorkspaceOptions) : null;
        if (taskPage) taskListPollRef.current.noteApplied(noWorkspaceOptions, noWorkspaceResponse);
        const perWorkspace = settledPages.flatMap(({ workspace, sequence, result }) => {
          if (!result.ok || treeRevision !== treeRevisionRef.current) return [];
          if (sequence !== undefined && !sidebarWorkspacePageIsCurrent(
            workspaceSessionLoadSeqRef.current.get(workspace.hash), sequence,
          )) return [];
          return [result.page];
        });
        refreshedWorkspaceHashes = perWorkspace
          .map((item) => item.workspace?.hash)
          .filter(Boolean);
        const noWorkspaceIncoming = taskPage?.incoming || [];
        const taskOverflowIncoming = taskPage?.overflow || [];
        const incomingWorkspaceSessions = perWorkspace.flatMap((item) => (
          (Array.isArray(item.sessions) ? item.sessions : [])
            .filter((session) => !isNoWorkspaceSession(session))
            .map((session) => normalizeWorkspaceSession(session, item.workspace))
        ));
        setSessionListTotals((prev) => {
          const next = new Map(prev);
          for (const item of perWorkspace) {
            if (item.workspace?.hash) next.set(item.workspace.hash, item.total);
          }
          return next;
        });
        for (const item of perWorkspace) {
          markWorkspaceSessionsFullyLoaded(item.workspace?.hash, item.hasMore === false);
        }
        const incoming = [
          ...incomingWorkspaceSessions,
          ...noWorkspaceIncoming,
        ];
        setSessions((prev) => retainUnrefreshedSidebarSessions(prev, incoming, {
          refreshedWorkspaceHashes,
          pinnedByWorkspace: pinnedByWorkspaceRef.current,
          refreshNoWorkspace: !!taskPage,
        }));
        setStatusBySession((prev) => applySidebarSessionStatuses(prev, [...incoming, ...taskOverflowIncoming]));
        // 「任务」这一轮没有新数据(内容没变,或请求失败)时,原来的任务行还留在界面上,
        // 其中活跃会话的实时连接也要留着:只按这一轮拿到的行算,会把它们断开。
        const liveRows = taskPage
          ? incoming
          : [...incoming, ...sessionsRef.current.filter(isNoWorkspaceSession)];
        syncRetainedSessionIds([
          ...liveRows.filter((s) => s.active && s.id).map((s) => s.id),
          // 排在已取那一页后面、正在运行的任务没有行,实时连接同样要留着。
          ...sidebarTaskOverflowLiveIds(taskPage ? taskOverflowIncoming : taskOverflowRef.current),
        ]);
      }
      catch { /* 鉴权失败不致命 */ }
      finally {
        setSessionWorkspacesLoaded(refreshedWorkspaceHashes, true);
        // 激活已加载空工作区也会设置 loading；只按本轮当前请求清理，
        // 既不能遗漏已有标记，也不能清掉较新全量请求正在使用的标记。
        setSessionWorkspaceLoading(settledPages
          .filter(({ workspace, sequence }) => sidebarWorkspacePageIsCurrent(
            workspaceSessionLoadSeqRef.current.get(workspace.hash), sequence,
          ))
          .map(({ workspace }) => workspace.hash), false);
      }
    } finally {
      refreshingRef.current = false;
      const pendingHash = pendingRefreshHashRef.current;
      pendingRefreshHashRef.current = '';
      if (pendingHash) setTimeout(() => refresh(pendingHash).catch(() => {}), 0);
    }
  }, [acceptTaskPage, applyWorkspaceSessionList, markWorkspaceSessionsFullyLoaded, noteSessionWorkspaceLoadResult, refreshOpencodeImportPreview, setPinnedMap, setPinnedOrder, setSessionWorkspaceLoading, setSessionWorkspacesLoaded, sidebarTreeOptions, syncRetainedSessionIds, taskListLimit, updateExpanded]);
  workspaceOrderRefreshRef.current = refresh;

  const invalidateArchiveLists = useCallback((scope) => {
    // Archive mutates the tree as well as the session list. Old polling and
    // disclosure requests must not resurrect a row after the mutation.
    treeRevisionRef.current += 1;
    workspaceSessionLoadSeqRef.current.set(scope,
      (workspaceSessionLoadSeqRef.current.get(scope) || 0) + 1);
  }, []);

  const refreshArchivedScope = useCallback(async (scope) => {
    const sequence = (workspaceSessionLoadSeqRef.current.get(scope) || 0) + 1;
    workspaceSessionLoadSeqRef.current.set(scope, sequence);
    const isCurrent = () => workspaceSessionLoadSeqRef.current.get(scope) === sequence;
    const noWorkspace = scope === NO_WORKSPACE_PIN_SCOPE;
    const query = sidebarWorkspaceSessionListQuery({
      visibleCount: expandedSessionListsRef.current.get(scope),
      pinnedIds: pinnedByWorkspaceRef.current.get(scope),
    });
    const request = sidebarTreeOptions(scope, noWorkspace ? taskListLimit() : query.limit);
    try {
      const data = await api.listSidebarSessions(noWorkspace ? '' : scope, request);
      if (isCurrent()) treeApplyRef.current(scope, normalizeWorkspaceSessionListResponse(data), request);
      // A newer request owns the final state if this request was superseded.
      return true;
    } catch {
      return !isCurrent();
    } finally {
      if (isCurrent()) setSessionWorkspaceLoading([scope], false);
    }
  }, [setSessionWorkspaceLoading, sidebarTreeOptions, taskListLimit]);

  const notifyArchiveChanged = useCallback(() => {
    window.dispatchEvent(new CustomEvent('ace-session-archive-changed', {
      detail: { source: archiveOperationsRef.current },
    }));
  }, []);

  const archiveSession = useStableCallback(async (session, { silent = false, batch = false } = {}) => {
    if ((batchOperationRef.current && !batch) || treeSavingRef.current) return false;
    const id = session?.id || session?.sessionId || session?.session_id || '';
    const noWorkspace = isNoWorkspaceSession(session);
    const workspaceHash = noWorkspace ? '' : (session?.workspace_hash || session?.workspaceHash || activeWorkspaceHash || '');
    const pinScope = noWorkspace ? NO_WORKSPACE_PIN_SCOPE : workspaceHash;
    if (!id) return false;
    const loadKey = sidebarSessionLoadKey({ sessionId: id, workspaceHash, noWorkspace });
    if (archiveOperationsRef.current.has(loadKey)) return false;
    archiveOperationsRef.current.add(loadKey);
    sessionLoadPoolRef.current?.invalidate(loadKey);
    if (sessionSelectionIntentRef.current?.loadKey === loadKey) {
      cancelSessionSelection();
    }
    const removeArchivedRow = () => setSessions((prev) => prev.filter((item) => (
      sidebarSessionLoadKey({ sessionId: item.id || item.session_id || item.sessionId,
        workspaceHash: item.workspace_hash || item.workspaceHash || '',
        noWorkspace: isNoWorkspaceSession(item) }) !== loadKey
    )));

    try {
      if (workspaceHash && workspaceHash !== '__local__') {
        await api.archiveWorkspaceSession(workspaceHash, id);
      } else {
        await api.archiveSession(id);
      }
      invalidateArchiveLists(pinScope);

      const previousPinned = normalizePinnedIds(pinnedByWorkspaceRef.current.get(pinScope) || []);
      if (pinScope && previousPinned.includes(id)) {
        // Pinned rows have no backfill. Remove the row together with its pin so
        // it never flashes in the ordinary list while pin persistence waits.
        removeArchivedRow();
        const nextPinned = unpinSessionId(previousPinned, id);
        const previousOrder = normalizePinnedOrderItems(pinnedOrderItemsRef.current);
        const nextOrder = unpinPinnedOrderItem(previousOrder, { workspace_hash: pinScope, session_id: id });
        setPinnedWorkspaceIds(pinScope, nextPinned);
        setPinnedOrder(nextOrder);
        try {
          const saved = await savePinnedScopeIds(pinScope, nextPinned);
          const savedOrder = await api.setPinnedSessionOrder(nextOrder);
          setPinnedWorkspaceIds(pinScope, normalizePinnedIds(saved?.session_ids || nextPinned));
          setPinnedOrder(normalizePinnedOrderItems(savedOrder?.items || nextOrder));
        } catch {
          // Archiving already succeeded; stale pinned state will be pruned on next refresh.
        }
      }

      desktopTaskbarBadge.removeSession(id);
      setWorkspaceStatusMembers((prev) => removeWorkspaceStatusMembers(prev, [id]));
      // Replace the page in one render, including its backfill row. Removing
      // locally first makes every subsequent workspace move up and then down.
      if (!await refreshArchivedScope(pinScope)) {
        removeArchivedRow();
      }
      if (sessionMatchesRevealTarget(session, treeNavigationRef.current)) {
        onOpenHome?.(noWorkspace
          ? { noWorkspace: true, name: '不使用工作区' }
          : {
              hash: workspaceHash,
              workspaceHash,
              cwd: session.cwd || '',
              name: session.workspaceName || session.workspace_name || '',
            });
      }
      if (!silent) toast({ kind: 'ok', icon: 'archive', text: tr('已归档的聊天'), duration: 8000, dismissible: true, actions: [
        { label: tr('查看'), onClick: () => onOpenSettingsSection?.('archived') },
        {
          label: tr('撤销'), primary: true, errorText: tr('撤销归档失败：'),
          onClick: async () => {
            const restored = workspaceHash && workspaceHash !== '__local__'
              ? await api.unarchiveWorkspaceSession(workspaceHash, id)
              : await api.unarchiveSession(id);
            invalidateArchiveLists(pinScope);
            if (!await refreshArchivedScope(pinScope)) {
              setSessions((prev) => upsertSidebarSession(prev, { ...session, ...restored, archived: false }));
            }
            notifyArchiveChanged();
          },
        },
      ] });
      notifyArchiveChanged();
      return true;
    } catch (e) {
      if (!silent) toast({ kind: 'err', text: '归档失败:' + (e.message || '') });
      return false;
    } finally {
      archiveOperationsRef.current.delete(loadKey);
    }
  });

  const renameSession = useStableCallback(async (session, title) => {
    const id = session?.id || session?.sessionId || session?.session_id || '';
    const noWorkspace = isNoWorkspaceSession(session);
    const workspaceHash = noWorkspace ? '' : (session?.workspace_hash || session?.workspaceHash || activeWorkspaceHash || '');
    if (!id) return;

    const updated = workspaceHash && workspaceHash !== '__local__'
      ? await api.setSessionTitle(id, title, workspaceHash)
      : await api.setSessionTitle(id, title);
    const nextTitle = updated?.title ?? title;
    const nextSource = updated?.title_source ?? (nextTitle ? 'user' : '');
    setSessions((prev) => prev.map((item) => {
      const itemId = item.id || item.session_id || item.sessionId;
      const itemWorkspace = item.workspace_hash || item.workspaceHash || '';
      if (itemId !== id) return item;
      if (workspaceHash && itemWorkspace && itemWorkspace !== workspaceHash) return item;
      return {
        ...item,
        ...updated,
        id,
        title: nextTitle,
        title_source: nextSource,
        workspace_hash: updated?.workspace_hash || workspaceHash || itemWorkspace,
      };
    }));
    toast({ kind: 'ok', text: title.trim() ? '已重命名' : '已清除标题' });
    refresh(workspaceHash).catch(() => {});
  });

  useEffect(() => {
    refresh();
    const t = setInterval(() => refresh(null, { polled: true }).catch(() => {}), 5000);
    return () => clearInterval(t);
  }, [refresh, revealTarget.workspaceHash, revealTarget.noWorkspace]);

  useEffect(() => {
    const handler = (event) => {
      if (event.detail?.source === archiveOperationsRef.current) return;
      refresh().catch(() => {});
    };
    window.addEventListener('ace-session-archive-changed', handler);
    return () => window.removeEventListener('ace-session-archive-changed', handler);
  }, [refresh]);

  useEffect(() => {
    const handler = (event) => {
      const detail = normalizeSessionListChangedDetail(event.detail || {});
      const noWorkspace = !!(
        detail.noWorkspace || detail.session?.noWorkspace || detail.session?.no_workspace
      );
      const workspaceHash = noWorkspace ? '' : (detail.workspaceHash || activeWorkspaceHash);
      if (workspaceHash) {
        updateExpanded((prev) => new Set(prev).add(workspaceHash));
        connection.subscribeWorkspaceStatus(workspaceHash);
      }
      if (detail.session) {
        const session = noWorkspace
          ? normalizeNoWorkspaceSession(detail.session)
          : {
              ...detail.session,
              workspace_hash: detail.session.workspace_hash || detail.session.workspaceHash || workspaceHash,
            };
        setSessions((prev) => upsertSidebarSession(prev, session, {
          promoteToTop: detail.reason === 'session-created',
        }));
        setStatusBySession((prev) => applyStatusUpdate(prev, {
          ...session,
          session_id: session.id || detail.sessionId,
          state: session.attention_state || session.read_state || 'read',
        }));
      }
      // 通道换绑可能涉及任何项目的会话:按当前选中的项目照常刷新,传空串会把选中的项目换成第一个。
      refresh(detail.reason === 'channel-binding-changed' ? null : workspaceHash).catch(() => {});
    };
    window.addEventListener(SESSION_LIST_CHANGED_EVENT, handler);
    return () => window.removeEventListener(SESSION_LIST_CHANGED_EVENT, handler);
  }, [activeWorkspaceHash, refresh, updateExpanded]);

  const renderedSessions = useMemo(
    () => withNewSessionDisplayTitles(mergeSidebarSessionStatuses(sessions, statusBySession)),
    [sessions, statusBySession],
  );
  const noWorkspaceSessions = useMemo(
    () => sortSidebarTasks(
      renderedSessions.filter(isNoWorkspaceSession).map(normalizeNoWorkspaceSession),
      sidebarSort.tasks,
    ),
    [renderedSessions, sidebarSort.tasks],
  );
  const workspaceSessions = useMemo(
    () => renderedSessions.filter((session) => !isNoWorkspaceSession(session)),
    [renderedSessions],
  );
  // 只用于显示;workspaces 始终是手动顺序,拖动与保存都以它为准。
  const sortedWorkspaces = useMemo(
    () => sortSidebarWorkspaces(workspaces, {
      mode: sidebarSort.workspaces,
      updatedAt: workspaceActivity,
      sessions: workspaceSessions,
    }),
    [workspaces, sidebarSort.workspaces, workspaceActivity, workspaceSessions],
  );
  const pinnedSessions = useMemo(
    () => pinnedSessionsForList(renderedSessions, pinnedByWorkspace, pinnedOrderItems),
    [pinnedByWorkspace, pinnedOrderItems, renderedSessions],
  );
  useEffect(() => {
    const target = selectedRevealTarget;
    if (!target.sessionId) return;
    const key = sidebarRevealTargetKey(target);
    if (revealedSessionTargetRef.current === key) return;
    const row = renderedSessions.find(session => sessionMatchesRevealTarget(session, target));
    const scope = target.noWorkspace ? NO_WORKSPACE_PIN_SCOPE : target.workspaceHash;
    if (!scope) return;
    if (row?.sidebar_parent_key) {
      const groupKey = `${scope}\u0000${row.sidebar_parent_key}`;
      if (expandedSessionGroupsRef.current.get(groupKey) !== true) {
        const next = new Map(expandedSessionGroupsRef.current).set(groupKey, true);
        expandedSessionGroupsRef.current = next;
        setExpandedSessionGroups(next);
        treeReloadRef.current?.(scope);
      }
    } else if (!row && treeRevealRequestedRef.current !== key) {
      treeRevealRequestedRef.current = key;
      treeReloadRef.current?.(scope);
    }
  }, [selectedRevealTarget, renderedSessions]);
  const unpinnedNoWorkspaceSessions = useMemo(
    () => filterPinnedSessions(noWorkspaceSessions, pinnedByWorkspace),
    [noWorkspaceSessions, pinnedByWorkspace],
  );
  const taskRoots = useMemo(() => sidebarSessionRoots(unpinnedNoWorkspaceSessions), [unpinnedNoWorkspaceSessions]);
  // 未读定位还要走排在已取那一页后面的未读任务(它们没有行,只有状态和位置)。
  const taskUnreadRoots = useMemo(
    () => sidebarTaskRootsWithOverflow(taskRoots, taskOverflow),
    [taskRoots, taskOverflow],
  );
  const taskListFullyLoaded = sessionFullyLoadedWorkspaces.has(NO_WORKSPACE_SESSION_LIST_KEY);
  const taskListTotal = sessionListTotals.get(NO_WORKSPACE_SESSION_LIST_KEY);
  const taskCount = sidebarTaskSectionCount({
    loaded: taskRoots.length, total: taskListTotal, fullyLoaded: taskListFullyLoaded,
  });
  const revealUnreadTask = useStableCallback(({ root }) => {
    const key = NO_WORKSPACE_SESSION_LIST_KEY;
    // 还没有行的任务按它在整个列表里的位置展开,再把那几行取回来。
    const loaded = unpinnedNoWorkspaceSessions.some(session => sidebarNodeKey(session) === sidebarNodeKey(root));
    const limit = loaded
      ? sidebarSessionRevealLimit(unpinnedNoWorkspaceSessions, { sessionId: root.id, noWorkspace: true })
      : sidebarTaskRankLimit(root.sidebar_rank);
    const grow = (expandedSessionListsRef.current.get(key) ?? SIDEBAR_SESSION_COLLAPSE_LIMIT) < limit;
    if (grow) {
      expandedSessionListsRef.current = new Map(expandedSessionListsRef.current).set(key, limit);
      setExpandedSessionLists(expandedSessionListsRef.current);
    }
    let reloaded = false;
    if (root.sidebar_group) {
      const open = expandedSessionGroupsRef.current.get(`${key}\u0000${sidebarNodeKey(root)}`) ?? root.sidebar_expanded;
      if (!open) {
        // 展开分组本身会按新的行数重取一次。
        if (toggleSessionGroup(root) === false) return false;
        reloaded = true;
      }
    }
    if (!sectionExpansion.tasks) setSectionExpansion(prev => ({ ...prev, tasks: true }));
    if (grow && !loaded && !reloaded) loadTaskPage({ quiet: true });
  });
  const sectionCounts = useMemo(
    () => sidebarSectionCounts({
      pinnedSessions,
      noWorkspaceSessions: taskRoots,
      taskCount,
      workspaces,
      sharedTasks,
    }),
    [pinnedSessions, taskRoots, taskCount, workspaces, sharedTasks],
  );

  useEffect(() => {
    if (!selectedRevealTarget.sessionId) {
      sessionRevealTargetRef.current = '';
      revealedSessionTargetRef.current = '';
      return undefined;
    }
    const listKey = selectedRevealTarget.noWorkspace ? NO_WORKSPACE_SESSION_LIST_KEY : selectedRevealTarget.workspaceHash;
    const targetKey = sidebarRevealTargetKey(selectedRevealTarget);
    if (sessionRevealTargetRef.current !== targetKey) {
      sessionRevealTargetRef.current = targetKey;
      revealedSessionTargetRef.current = '';
      if (listKey) sessionListDisclosureCompactRef.current.delete(listKey);
      if (!selectedRevealTarget.noWorkspace && selectedRevealTarget.workspaceHash) {
        userCollapsedWorkspacesRef.current.delete(selectedRevealTarget.workspaceHash);
      }
    }
    const pinnedTarget = pinnedSessions.some((session) => sessionMatchesRevealTarget(session, selectedRevealTarget));
    const targetSection = pinnedTarget
      ? SIDEBAR_SECTION_IDS.PINNED
      : (selectedRevealTarget.noWorkspace ? SIDEBAR_SECTION_IDS.TASKS : SIDEBAR_SECTION_IDS.WORKSPACES);
    const sectionTargetKey = `${targetSection}\u0000${selectedRevealTarget.workspaceHash || ''}\u0000${selectedRevealTarget.sessionId}`;
    if (revealedSectionTargetRef.current !== sectionTargetKey) {
      revealedSectionTargetRef.current = sectionTargetKey;
      setSectionExpansion((prev) => (
        prev[targetSection] ? prev : { ...prev, [targetSection]: true }
      ));
    }
    const sourceSessions = filterPinnedSessions(selectedRevealTarget.noWorkspace
      ? noWorkspaceSessions
      : workspaceSessions.filter((session) => (
        !selectedRevealTarget.workspaceHash ||
        (session.workspace_hash || session.workspaceHash || '') === selectedRevealTarget.workspaceHash
      )), pinnedByWorkspace);

    if (
      allowSidebarWorkspaceAutoExpand(selectedRevealTarget.workspaceHash, {
        noWorkspace: selectedRevealTarget.noWorkspace,
        workspaceCollapseAll: workspaceCollapseAllRef.current,
        userCollapsedWorkspaces: userCollapsedWorkspacesRef.current,
      })
    ) {
      updateExpanded((prev) => {
        if (prev.has(selectedRevealTarget.workspaceHash)) return prev;
        return new Set(prev).add(selectedRevealTarget.workspaceHash);
      });
    }

    if (
      allowSidebarSessionListRevealExpansion({
        listKey,
        noWorkspace: selectedRevealTarget.noWorkspace,
        workspaceCollapseAll: workspaceCollapseAllRef.current,
        disclosureCompactKeys: sessionListDisclosureCompactRef.current,
      })
      && sessionListNeedsRevealExpansion(
        sourceSessions,
        selectedRevealTarget,
        expandedSessionLists.get(listKey),
      )
    ) {
      setExpandedSessionLists((prev) => {
        const visibleLimit = sidebarSessionRevealLimit(sourceSessions, selectedRevealTarget);
        if ((prev.get(listKey) ?? SIDEBAR_SESSION_COLLAPSE_LIMIT) >= visibleLimit) return prev;
        return new Map(prev).set(listKey, visibleLimit);
      });
    }

    if (revealedSessionTargetRef.current === targetKey) return undefined;
    if (typeof window === 'undefined' || typeof document === 'undefined') return undefined;
    const frame = window.requestAnimationFrame(() => {
      const scrollRoot = sidebarScrollRef.current;
      if (!scrollRoot) return;
      const rows = Array.from(scrollRoot.querySelectorAll('.ace-sidebar-session-row[data-desktop-session-id]'));
      const matches = rows.filter((row) => {
        if (row.getAttribute('data-desktop-session-id') !== selectedRevealTarget.sessionId) return false;
        // 正在收起的分组里的行马上就没了。
        if (row.closest('[inert]')) return false;
        const rowWorkspace = row.getAttribute('data-desktop-session-workspace') || '';
        if (selectedRevealTarget.noWorkspace) return !rowWorkspace;
        if (!selectedRevealTarget.workspaceHash) return !!rowWorkspace;
        return rowWorkspace === selectedRevealTarget.workspaceHash;
      });
      const row = matches.find((item) => item.getAttribute('data-desktop-session-pinned') !== 'true') || matches[0];
      if (!row) return;
      if (sessionRevealTargetRef.current !== targetKey) return;
      revealedSessionTargetRef.current = targetKey;
      afterSidebarReveals(scrollRoot, () => {
        if (sessionRevealTargetRef.current === targetKey) row.scrollIntoView?.({ block: 'nearest' });
      });
    });
    return () => window.cancelAnimationFrame?.(frame);
  }, [expandedSessionLists, noWorkspaceSessions, pinnedByWorkspace, pinnedSessions, selectedRevealTarget, setSectionExpansion, updateExpanded, workspaceSessions]);

  // 把已加载的跨 workspace sessions / pinned order / workspaceName 推到桌面 tray 菜单。
  // pushTrayMenu 内部 100ms debounce + 无 bridge 时 no-op。
  // 设计:openspec/changes/enhance-desktop-tray-menu。
  useEffect(() => {
    const activeWs = workspaces.find((w) => w.hash === activeWorkspaceHash);
    pushTrayMenu({
      sessions: renderedSessions,
      pinnedByWorkspace,
      pinnedOrderItems,
      workspaceName: activeWs?.name || '',
      workspaces,
    });
  }, [renderedSessions, pinnedByWorkspace, pinnedOrderItems, activeWorkspaceHash, workspaces]);

  useEffect(() => {
    const handler = (e) => {
      const msg = e.detail || {};
      if (msg.type === 'session_status_snapshot') {
        setStatusBySession((prev) => applyStatusSnapshot(prev, msg.payload || {}));
      } else if (msg.type === 'session_status' || msg.type === 'mark_session_read_ack'
        || msg.type === 'mark_session_unread_ack') {
        setStatusBySession((prev) => applyStatusUpdate(prev, msg.payload || {}));
      } else if (msg.type === 'session_updated') {
        const payload = msg.payload || {};
        const sid = payload.session_id || msg.session_id || '';
        if (!sid) return;
        setSessions((prev) => prev.map((session) => {
          if ((session.id || session.session_id || session.sessionId) !== sid) return session;
          const hasTitle = Object.prototype.hasOwnProperty.call(payload, 'title');
          // summary 与 title 同为显示标题的来源(无标题时显示 summary),daemon 在
          // 用户消息落盘后单独推 {summary};ChatView 的 transcript 对同一事件做同样合并。
          const hasSummary = Object.prototype.hasOwnProperty.call(payload, 'summary');
          return {
            ...session,
            title: hasTitle ? (payload.title || '') : session.title,
            title_source: hasTitle
              ? String(payload.title_source || '')
              : (session.title_source || ''),
            summary: hasSummary
              ? (typeof payload.summary === 'string' ? payload.summary : '')
              : session.summary,
            workspace_hash: payload.workspace_hash || session.workspace_hash,
            cwd: payload.cwd || session.cwd,
          };
        }));
      }
      setWorkspaceStatusMembers((prev) => applyWorkspaceStatusMembership(prev, msg));
      setWorkspaceActivity((prev) => applyWorkspaceSnapshot(prev, msg));
      desktopTaskbarBadge.handleMessage(msg);
    };
    connection.addEventListener('message', handler);
    return () => {
      connection.removeEventListener('message', handler);
      desktopTaskbarBadge.dispose();
    };
  }, []);

  // 用户对当前打开的会话点了「标记为未读」:切到别的会话之前,不要被下面「打开即已读」
  // 的 effect 立刻改回已读(否则菜单点了等于没点)。切走再回来照常自动已读。
  // 这个 effect 必须声明在自动已读的 effect 之前,切换会话的同一次提交里先清掉标记。
  const manualUnreadActiveRef = useRef('');
  const manualUnreadRevisionRef = useRef(0);
  useEffect(() => {
    if (manualUnreadActiveRef.current && manualUnreadActiveRef.current !== activeId) {
      manualUnreadActiveRef.current = '';
      manualUnreadRevisionRef.current += 1;
    }
  }, [activeId]);

  const markSessionRead = useStableCallback((session) => {
    if (!session?.id) return;
    if (manualUnreadActiveRef.current === session.id) {
      manualUnreadActiveRef.current = '';
      manualUnreadRevisionRef.current += 1;
    }
    const merged = mergeSessionStatus(session, statusBySession);
    const cursor = statusCursor(merged);
    if (connection.markSessionRead({
      sessionId: merged.id,
      workspaceHash: merged.workspace_hash || '',
      cursor,
    }) === false) return false;
    const optimistic = optimisticReadStatus(merged);
    if (optimistic) desktopTaskbarBadge.updateStatus(optimistic);
    if (optimistic) setStatusBySession((prev) => applyStatusUpdate(prev, optimistic));
    return true;
  });

  const markSessionUnread = useStableCallback((session) => {
    if (!session?.id) return;
    const merged = mergeSessionStatus(session, statusBySession);
    const previousManualUnread = manualUnreadActiveRef.current;
    if (merged.id === activeId) {
      manualUnreadActiveRef.current = merged.id;
      manualUnreadRevisionRef.current += 1;
    }
    if (connection.markSessionUnread({
      sessionId: merged.id,
      workspaceHash: merged.workspace_hash || '',
    }) === false) {
      manualUnreadActiveRef.current = previousManualUnread;
      return false;
    }
    const optimistic = optimisticUnreadStatus(merged);
    if (optimistic) desktopTaskbarBadge.updateStatus(optimistic);
    if (optimistic) setStatusBySession((prev) => applyStatusUpdate(prev, optimistic));
    return true;
  });

  const applySessionBatchPins = useStableCallback((outcome) => {
    for (const [scope, ids] of outcome.pinnedScopes) setPinnedWorkspaceIds(scope, ids);
    if (outcome.pinnedOrder) setPinnedOrder(outcome.pinnedOrder);
  });

  const applySessionBatchStatuses = useStableCallback((action, outcome) => {
    const statuses = outcome.statuses;
    if (!statuses.length) return;
    const ids = new Set(outcome.succeeded.map(({ entry }) => entry.session.id));
    if (action === 'read' && ids.has(manualUnreadActiveRef.current)) manualUnreadActiveRef.current = '';
    statuses.forEach(status => desktopTaskbarBadge.updateStatus(status));
    setStatusBySession(prev => statuses.reduce((map, status) => applyStatusUpdate(map, status), prev));
  });

  // 归档或删除后的列表收尾:每个作用域只刷新一次。已置顶的行没有补位,与置顶一起立刻移除,
  // 免得在普通列表里闪一下(同单项归档)。
  const finishSessionBatchRemoval = useStableCallback(async (action, outcome) => {
    const removed = outcome.succeeded.map(({ entry }) => entry);
    const loadKeyOf = item => sidebarSessionLoadKey({
      sessionId: item.id || item.session_id || item.sessionId,
      workspaceHash: item.workspace_hash || item.workspaceHash || '',
      noWorkspace: isNoWorkspaceSession(item),
    });
    const removeRows = (rows) => {
      const keys = new Set(rows.map(entry => loadKeyOf(entry.session)));
      if (keys.size) setSessions(prev => prev.filter(item => !keys.has(loadKeyOf(item))));
    };
    removeRows(removed.filter(entry => entry.pinned));
    applySessionBatchPins(outcome);
    if (!removed.length) return;
    removed.forEach(entry => desktopTaskbarBadge.removeSession(entry.session.id));
    setWorkspaceStatusMembers(prev => removeWorkspaceStatusMembers(prev, removed.map(entry => entry.session.id)));
    const scopes = sessionBatchScopes(removed);
    scopes.forEach(scope => invalidateArchiveLists(scope));
    const refreshed = await Promise.all(scopes.map(scope => refreshArchivedScope(scope)));
    if (refreshed.some(ok => !ok)) removeRows(removed);
    const revealed = removed.find(entry => sessionMatchesRevealTarget(entry.session, treeNavigationRef.current));
    if (revealed) {
      const session = revealed.session;
      onOpenHome?.(isNoWorkspaceSession(session)
        ? { noWorkspace: true, name: '不使用工作区' }
        : {
            hash: session.workspace_hash || session.workspaceHash || '',
            workspaceHash: session.workspace_hash || session.workspaceHash || '',
            cwd: session.cwd || '',
            name: session.workspaceName || session.workspace_name || '',
          });
    }
    notifyArchiveChanged();
    if (action !== 'archive' || outcome.failed.length) return;
    const archived = removed;
    toast({ kind: 'ok', icon: 'archive', text: tr('已归档 {{count}} 个会话', { count: archived.length }), duration: 8000, dismissible: true, actions: [
      { label: tr('查看'), onClick: () => onOpenSettingsSection?.('archived') },
      {
        label: tr('撤销'), primary: true, errorText: tr('撤销归档失败：'),
        onClick: async () => {
          const restored = await api.batchSessions('unarchive', sessionBatchItems('unarchive', archived));
          scopes.forEach(scope => invalidateArchiveLists(scope));
          const ok = await Promise.all(scopes.map(scope => refreshArchivedScope(scope)));
          if (ok.some(item => !item)) {
            const restoredOutcome = sessionBatchOutcome(restored, archived);
            setSessions(prev => restoredOutcome.succeeded.reduce((list, { entry, result }) => (
              upsertSidebarSession(list, { ...entry.session, ...(result.session || {}), archived: false })
            ), prev));
          }
          notifyArchiveChanged();
        },
      },
    ] });
  });

  const runSessionBatch = useStableCallback(async (action, entries) => {
    if (batchOperationRef.current || treeSavingRef.current || !entries.length) return;
    batchOperationRef.current = true;
    treeRevisionRef.current += 1;
    // WS status broadcasts can arrive before the HTTP response. Protect the
    // current chat before sending, and never reapply the guard after navigation.
    const previousManualUnread = manualUnreadActiveRef.current;
    const protectedUnreadId = action === 'unread' && entries.some(({ session }) => session.id === activeId)
      ? activeId : '';
    if (protectedUnreadId) {
      manualUnreadActiveRef.current = protectedUnreadId;
      manualUnreadRevisionRef.current += 1;
    }
    const unreadRevision = manualUnreadRevisionRef.current;
    let protectedUnreadSucceeded = false;
    const removing = action === 'archive' || action === 'purge';
    const removalKeys = [];
    if (removing) {
      for (const { session } of entries) {
        const loadKey = sidebarSessionLoadKey({
          sessionId: session.id,
          workspaceHash: isNoWorkspaceSession(session) ? '' : (session.workspace_hash || session.workspaceHash || ''),
          noWorkspace: isNoWorkspaceSession(session),
        });
        removalKeys.push(loadKey);
        archiveOperationsRef.current.add(loadKey);
        sessionLoadPoolRef.current?.invalidate(loadKey);
        if (sessionSelectionIntentRef.current?.loadKey === loadKey) cancelSessionSelection();
      }
    }
    try {
      const response = await api.batchSessions(action, sessionBatchItems(action, entries, {
        cursorFor: session => statusCursor(mergeSessionStatus(session, statusBySession)),
      }));
      const outcome = sessionBatchOutcome(response, entries);
      protectedUnreadSucceeded = outcome.succeeded.some(({ entry }) => entry.session.id === protectedUnreadId);
      if (removing) await finishSessionBatchRemoval(action, outcome);
      else if (action === 'read' || action === 'unread') applySessionBatchStatuses(action, outcome);
      else applySessionBatchPins(outcome);
      if (outcome.failedKeys.length) sessionSelection.retain(outcome.failedKeys);
      if (action === 'purge') {
        const success = outcome.succeeded.length;
        const failed = outcome.failed.length;
        toast({
          kind: failed ? 'err' : 'ok',
          text: failed
            ? (entries.length === 1
                ? '彻底删除失败:' + outcome.failed[0].error
                : `已删除 ${success} 个会话，${failed} 个删除失败`)
            : `已删除 ${success} 个会话`,
        });
      } else if (outcome.failed.length || !removing) {
        toast({
          kind: outcome.failed.length ? 'err' : 'ok',
          text: outcome.failed.length
            ? tr('批量操作：成功 {{success}} 项，失败 {{failed}} 项', { success: outcome.succeeded.length, failed: outcome.failed.length })
            : tr('已处理 {{count}} 个会话', { count: entries.length }),
        });
      }
    } catch (e) {
      sessionSelection.retain(entries.map(entry => entry.key));
      toast({ kind: 'err', text: (action === 'purge' ? '彻底删除失败:' : tr('批量操作失败：')) + (e?.message || '') });
    } finally {
      if (protectedUnreadId && !protectedUnreadSucceeded && manualUnreadActiveRef.current === protectedUnreadId
        && manualUnreadRevisionRef.current === unreadRevision) {
        manualUnreadActiveRef.current = previousManualUnread;
        // Removing a ref-only guard must also recheck any status received while waiting.
        setStatusBySession(prev => new Map(prev));
      }
      batchOperationRef.current = false;
      removalKeys.forEach(key => archiveOperationsRef.current.delete(key));
      if (action === 'pin' || action === 'unpin') {
        for (const scope of sessionBatchScopes(entries)) {
          treeReloadRef.current?.(scope);
        }
      }
    }
  });

  const handleSelectionContextMenu = useStableCallback((event) => {
    const detail = event.detail;
    if (detail?.name !== 'sidebar-session-selection' || !sidebarScrollRef.current?.contains(detail.element)) return;
    clearSessionHover();
    const key = detail.element.dataset.sidebarSelectionKey;
    const selected = sessionSelection.entries();
    if (!selected.some(entry => entry.key === key)) {
      const session = sessionsRef.current.find(item => sidebarSelectionKey(item) === key);
      if (session) sessionSelection.selectOnly(session);
      return; // The existing single-session menu owns this row.
    }
    if (selected.length < 2) return;
    detail.handled = true;
    const allPinned = selected.every(entry => entry.pinned);
    const anyPinned = selected.some(entry => entry.pinned);
    const unread = entry => mergeSessionStatus(entry.session, statusBySession).attention_state === 'unread';
    const allUnread = selected.every(unread);
    const anyUnread = selected.some(unread);
    const item = (action, label, icon) => ({
      id: `sidebar-batch-${action}`, label: `${tr(label)} (${selected.length})`, icon,
      enabled: !batchOperationRef.current && !treeSavingRef.current,
      onSelect: () => runSessionBatch(action, selected),
    });
    openDesktopContextMenu({
      x: detail.x, y: detail.y, placement: 'pointer', target: detail.element,
      trigger: detail.element.querySelector('.ace-sidebar-session-title-button'),
      includeContextActions: false,
      leadingItems: [
        item(allPinned ? 'unpin' : 'pin', allPinned ? '取消置顶' : '置顶', allPinned ? 'pinOff' : 'pin'),
        ...(!allPinned && anyPinned ? [item('unpin', '取消置顶', 'pinOff')] : []),
        item(allUnread ? 'read' : 'unread', allUnread ? '标记为已读' : '标记为未读', allUnread ? 'check' : 'StatusNotStarted'),
        ...(!allUnread && anyUnread ? [item('read', '标记为已读', 'check')] : []),
        { ...item('archive', '归档', 'archive'), separatorBefore: true, danger: true },
        {
          ...item('purge', '删除', 'delete'), danger: true,
          confirm: `彻底删除选中的 ${selected.length} 个会话？此操作不可撤销。`,
        },
      ],
    });
  });
  useEffect(() => {
    window.addEventListener(CONTEXT_MENU_DELEGATE_EVENT, handleSelectionContextMenu);
    return () => window.removeEventListener(CONTEXT_MENU_DELEGATE_EVENT, handleSelectionContextMenu);
  }, [handleSelectionContextMenu]);

  const clearSidebarSelection = useStableCallback((event) => {
    if (event.key === 'Escape' && !event.defaultPrevented && !pinnedDragRef.current && !workspaceDragRef.current) {
      sessionSelection.clear();
    }
  });
  useEffect(() => {
    window.addEventListener('keydown', clearSidebarSelection);
    return () => window.removeEventListener('keydown', clearSidebarSelection);
  }, [clearSidebarSelection]);

  const lastAutoReadSessionRef = useRef('');
  useEffect(() => {
    if (!activeId) return;
    // 当前打开的任务排在已取那一页后面时没有行,用页外任务带回来的状态。
    const session = sessions.find((s) => s.id === activeId)
      || sidebarSessionStatusRows(taskOverflow).find((row) => row.id === activeId);
    if (!session) return;
    const navigated = !!lastAutoReadSessionRef.current && lastAutoReadSessionRef.current !== activeId;
    lastAutoReadSessionRef.current = activeId;
    if (manualUnreadActiveRef.current === activeId) return;
    const merged = mergeSessionStatus(session, statusBySession);
    if (merged.attention_state === 'unread' && (!merged.manual_unread || navigated)) markSessionRead(merged);
  }, [activeId, sessions, taskOverflow, statusBySession, markSessionRead]);

  // 侧栏单项删除和会话菜单里的「标记为已读 / 未读」。
  // 置顶、隐藏在折叠项目里的会话也可能不在当前列表里,缺的字段用菜单目标补齐;
  // 标记已读时游标为 0 表示「读到最新」,由 daemon 取当前最新游标。
  useEffect(() => {
    const handler = (event) => {
      const detail = event.detail || {};
      const { action, target } = detail;
      if (action === DESKTOP_CONTEXT_ACTIONS.DELETE_SESSION && target?.type === 'session') {
        // 确认期间列表可能刷新，只删除菜单记录的目标，不读取当前选择或仅按 ID 匹配。
        const key = sidebarSelectionKey({ ...target, id: target.sessionId });
        const session = key && sessions.find(item => sidebarSelectionKey(item) === key);
        if (!session || detail.handled) return;
        detail.handled = true;
        void runSessionBatch('purge', [{ key, session, pinned: target.pinned }]);
        return;
      }
      if (action !== DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_READ
        && action !== DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_UNREAD) return;
      if (target?.type !== 'session' || !target.sessionId) return;
      detail.handled = true;
      const known = sessions.find((s) => s.id === target.sessionId) || {};
      const session = {
        ...known,
        id: target.sessionId,
        workspace_hash: target.workspaceHash || known.workspace_hash || '',
      };
      if (action === DESKTOP_CONTEXT_ACTIONS.MARK_SESSION_READ) markSessionRead(session);
      else markSessionUnread(session);
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, [sessions, markSessionRead, markSessionUnread, runSessionBatch]);

  const onToggle = (hash) => {
    if (!hash) return;
    const next = new Set(expandedRef.current);
    const willExpand = !next.has(hash);
    if (willExpand) {
      next.add(hash);
      userCollapsedWorkspacesRef.current.delete(hash);
    } else {
      next.delete(hash);
      userCollapsedWorkspacesRef.current.add(hash);
    }
    expandedRef.current = next;
    sessionListDisclosureCompactRef.current.add(hash);
    setExpanded(next);
    setExpandedSessionLists((previous) => (
      expandedSessionListsAfterWorkspaceDisclosure(previous, hash)
    ));
    if (willExpand) {
      const cached = sessionLoadedWorkspaces.has(hash)
        || workspaceHasCachedSidebarSessions(sessions, hash);
      loadWorkspaceSessions(hash, { silent: cached }).catch(() => {});
    }
  };

  const onActivate = useStableCallback(async (ws) => {
    if (onBeforeNavigate && !await onBeforeNavigate({ home: true, workspaceHash: ws.hash || '', cwd: ws.cwd || '' })) return;
    cancelSessionSelection();
    workspaceCollapseAllRef.current = false;
    const workspaceHash = ws.hash || '';
    const wasCollapsed = !!workspaceHash && !expandedRef.current.has(workspaceHash);
    if (workspaceHash) {
      userCollapsedWorkspacesRef.current.delete(workspaceHash);
      if (wasCollapsed) {
        sessionListDisclosureCompactRef.current.add(workspaceHash);
        setExpandedSessionLists((previous) => (
          expandedSessionListsAfterWorkspaceDisclosure(previous, workspaceHash)
        ));
      }
    }
    setSessionWorkspaceLoading([ws.hash], true);
    setActiveWorkspaceHash(ws.hash);
    updateExpanded((prev) => new Set(prev).add(ws.hash));
    if (!hasDesktopBridge()) {
      setWorkspaces((prev) => prev.map((item) => ({ ...item, active: item.hash === ws.hash })));
      onOpenHome?.(ws);
      refresh(ws.hash).catch(() => {});
      return;
    }
    // 切换没成功(比如项目文件夹已经被删)时页面不会跳转、也没有人再刷新这一行:
    // 自己清掉上面置的加载标记,并把这个工作区的会话列表取回来。
    const settleFailedActivation = () => {
      setSessionWorkspaceLoading([ws.hash], false);
      loadWorkspaceSessions(ws.hash, { silent: sessionLoadedWorkspacesRef.current.has(ws.hash) }).catch(() => {});
    };
    try {
      const r = parseDesktopResult(await window.aceDesktop_activateWorkspace(ws.hash));
      if (r.error) { toast({ kind: 'err', text: '切换失败:' + r.error }); settleFailedActivation(); return; }
      const currentPort = Number(location.port || (location.protocol === 'https:' ? 443 : 80));
      if (r.port && Number(r.port) !== currentPort) {
        location.href = `http://127.0.0.1:${r.port}/?token=${encodeURIComponent(r.token)}`;
      } else {
        onOpenHome?.({ ...ws, port: r.port || ws.port, token: r.token || ws.token });
        refresh(ws.hash).catch(() => {});
      }
    } catch (e) { toast({ kind: 'err', text: '切换异常:' + (e.message || '') }); settleFailedActivation(); }
  });

  useEffect(() => {
    const requestId = Number(workspaceActivationRequest?.requestId || 0);
    const workspaceHash = String(workspaceActivationRequest?.workspaceHash || '');
    if (!requestId || !workspaceHash) return;
    if (handledWorkspaceActivationRequestRef.current === requestId) return;
    const workspace = workspaces.find((item) => item.hash === workspaceHash);
    if (!workspace) return;

    handledWorkspaceActivationRequestRef.current = requestId;
    setSectionExpansion((previous) => (
      previous[SIDEBAR_SECTION_IDS.WORKSPACES]
        ? previous
        : { ...previous, [SIDEBAR_SECTION_IDS.WORKSPACES]: true }
    ));
    Promise.resolve(onActivate(workspace)).finally(() => {
      window.requestAnimationFrame?.(() => {
        const rows = Array.from(document.querySelectorAll('[data-desktop-workspace-id]'));
        const row = rows.find((item) => (
          item.getAttribute('data-desktop-workspace-id') === workspaceHash
        ));
        afterSidebarReveals(sidebarScrollRef.current, () => row?.scrollIntoView?.({ block: 'nearest' }));
      });
    });
  }, [onActivate, setSectionExpansion, workspaceActivationRequest, workspaces]);

  // 摘要面板的齿轮:与工作区行右键「编辑」打开同一个编辑框(同一份保存/移除逻辑)。
  useEffect(() => {
    const requestId = Number(workspaceEditRequest?.requestId || 0);
    const workspaceHash = String(workspaceEditRequest?.workspaceHash || '');
    if (!requestId || !workspaceHash) return;
    if (handledWorkspaceEditRequestRef.current === requestId) return;
    const workspace = workspaces.find((item) => item.hash === workspaceHash);
    if (!workspace) return;
    handledWorkspaceEditRequestRef.current = requestId;
    setEditingWorkspace(workspace);
  }, [workspaceEditRequest, workspaces]);

  const openOpencodeImportDialog = useCallback(async (ws) => {
    if (!ws?.hash) return;
    let preview = opencodeImportPreviewsRef.current.get(ws.hash);
    if (!preview) {
      preview = await refreshOpencodeImportPreview(ws);
    }
    const count = Number(preview?.count || 0);
    if (count <= 0) {
      toast({ kind: 'info', text: '没有可导入的 opencode 会话' });
      return;
    }
    const sessions = Array.isArray(preview?.sessions) ? preview.sessions : [];
    const selectedSessionIds = defaultOpencodeImportSelection(sessions);
    setOpencodeImportDialog({
      workspace: ws,
      count: selectedSessionIds.length,
      sessions,
      selectedSessionIds,
      phase: 'confirm',
      status: { total: selectedSessionIds.length, imported: 0, failed: 0, skipped: 0 },
      error: '',
    });
  }, [refreshOpencodeImportPreview]);

  const toggleOpencodeImportSession = useCallback((sessionId) => {
    if (!sessionId) return;
    setOpencodeImportDialog((prev) => {
      if (!prev || prev.phase !== 'confirm') return prev;
      const selected = new Set(Array.isArray(prev.selectedSessionIds) ? prev.selectedSessionIds : []);
      if (selected.has(sessionId)) selected.delete(sessionId);
      else selected.add(sessionId);
      const selectedSessionIds = Array.from(selected);
      return {
        ...prev,
        count: selectedSessionIds.length,
        selectedSessionIds,
        status: { ...(prev.status || {}), total: selectedSessionIds.length },
      };
    });
  }, []);

  const toggleAllOpencodeImportSessions = useCallback(() => {
    setOpencodeImportDialog((prev) => {
      if (!prev || prev.phase !== 'confirm') return prev;
      const selectedSessionIds = toggleAllOpencodeImportSelection(
        Array.isArray(prev.sessions) ? prev.sessions : [],
        Array.isArray(prev.selectedSessionIds) ? prev.selectedSessionIds : [],
      );
      return {
        ...prev,
        count: selectedSessionIds.length,
        selectedSessionIds,
        status: { ...(prev.status || {}), total: selectedSessionIds.length },
      };
    });
  }, []);

  const flashOpencodeImportedSessions = useCallback((workspaceHash, sessionIds) => {
    const keys = opencodeImportedSessionHighlightKeys(workspaceHash, sessionIds);
    if (keys.length === 0) return;

    setOpencodeImportedHighlightKeys((prev) => {
      const next = new Set(prev);
      for (const key of keys) next.add(key);
      return next;
    });

    for (const key of keys) {
      const existing = opencodeImportedHighlightTimersRef.current.get(key);
      if (existing) window.clearTimeout(existing);
      const timer = window.setTimeout(() => {
        opencodeImportedHighlightTimersRef.current.delete(key);
        setOpencodeImportedHighlightKeys((prev) => {
          if (!prev.has(key)) return prev;
          const next = new Set(prev);
          next.delete(key);
          return next;
        });
      }, OPENCODE_IMPORT_HIGHLIGHT_MS);
      opencodeImportedHighlightTimersRef.current.set(key, timer);
    }
  }, []);

  const pollOpencodeImportJob = useCallback((ws, jobId) => {
    if (!ws?.hash || !jobId) return;
    if (opencodeImportPollRef.current) {
      window.clearTimeout(opencodeImportPollRef.current);
      opencodeImportPollRef.current = 0;
    }

    const tick = async () => {
      try {
        const status = await api.getOpencodeImportJob(ws.hash, jobId);
        const state = status?.state || 'running';
        setOpencodeImportDialog((prev) => prev
          ? {
              ...prev,
              phase: state === 'complete' ? 'complete' : (state === 'failed' ? 'error' : 'running'),
              status,
              error: status?.error || '',
            }
          : prev);
        if (state === 'pending' || state === 'running') {
          opencodeImportPollRef.current = window.setTimeout(tick, 400);
          return;
        }
        if (state === 'complete') {
          toast({ kind: 'ok', text: 'opencode 会话导入完成' });
        } else {
          toast({ kind: 'err', text: 'opencode 会话导入失败:' + (status?.error || '') });
        }
        await refresh(ws.hash);
        if (state === 'complete') {
          flashOpencodeImportedSessions(ws.hash, status?.session_ids || []);
        }
        await refreshOpencodeImportPreview(ws);
      } catch (e) {
        setOpencodeImportDialog((prev) => prev
          ? { ...prev, phase: 'error', error: e.message || '导入失败' }
          : prev);
      }
    };

    tick();
  }, [flashOpencodeImportedSessions, refresh, refreshOpencodeImportPreview]);

  const confirmOpencodeImport = useStableCallback(async () => {
    const ws = opencodeImportDialog?.workspace;
    if (!ws?.hash) return;
    const selectedSessionIds = Array.isArray(opencodeImportDialog?.selectedSessionIds)
      ? opencodeImportDialog.selectedSessionIds
      : [];
    if (selectedSessionIds.length <= 0) {
      toast({ kind: 'info', text: '请选择要导入的 opencode 会话' });
      return;
    }
    if (opencodeImportPollRef.current) {
      window.clearTimeout(opencodeImportPollRef.current);
      opencodeImportPollRef.current = 0;
    }
    setOpencodeImportDialog((prev) => prev ? { ...prev, phase: 'running', error: '' } : prev);
    try {
      const status = await api.startOpencodeImport(ws.hash, selectedSessionIds);
      const jobId = status?.job_id;
      if (!jobId) throw new Error('missing import job id');
      setOpencodeImportDialog((prev) => prev ? { ...prev, status: status || prev.status } : prev);
      pollOpencodeImportJob(ws, jobId);
    } catch (e) {
      setOpencodeImportDialog((prev) => prev
        ? { ...prev, phase: 'error', error: e.message || '启动导入失败' }
        : prev);
    }
  });

  const closeOpencodeImportDialog = useCallback(() => {
    if (opencodeImportPollRef.current) {
      window.clearTimeout(opencodeImportPollRef.current);
      opencodeImportPollRef.current = 0;
    }
    setOpencodeImportDialog(null);
  }, []);

  const resumeSidebarSession = async (ws, session) => {
    const noWorkspace = isNoWorkspaceSession(session) || !!ws?.noWorkspace;
    try {
      let resumed;
      if (noWorkspace) {
        resumed = await api.resumeSession(session.id);
      } else if (ws?.hash && ws.hash !== '__local__') {
        resumed = await api.resumeWorkspaceSession(ws.hash, session.id);
      } else {
        resumed = await api.resumeSession(session.id);
      }
      refresh().catch(() => {});
      return { ...(resumed || {}), active: true };
    } catch (error) {
      if (noWorkspace || !hasDesktopBridge() || !ws?.hash) throw error;
      const resumed = parseDesktopResult(
        await window.aceDesktop_resumeSession(ws.hash, session.id),
      );
      if (!resumed || typeof resumed !== 'object') {
        throw new Error('desktop resume returned an invalid response');
      }
      if (resumed?.error) throw new Error(resumed.error);
      refresh().catch(() => {});
      return { ...(resumed || {}), active: true };
    }
  };

  const selectSession = async (ws, session) => {
    if (!session?.id) return;
    beginSessionOpen(session.id);
    const target = sidebarSessionTarget(ws, session);
    const loadKey = sidebarSessionLoadKey(target);
    const revealKey = sidebarRevealTargetKey(target);
    if (!loadKey || !revealKey) return;
    if (onBeforeNavigate && !await onBeforeNavigate(target)) return;

    const sequence = ++sessionSelectionSequenceRef.current;
    const intent = {
      sequence,
      loadKey,
      revealKey,
      target,
      baselineNavigationIdentity: activeNavigationIdentity,
    };
    replaceSessionSelectionIntent(intent);
    if (!target.noWorkspace) {
      workspaceCollapseAllRef.current = false;
      if (target.workspaceHash) {
        userCollapsedWorkspacesRef.current.delete(target.workspaceHash);
        sessionListDisclosureCompactRef.current.delete(target.workspaceHash);
      }
    }

    if (target.noWorkspace) {
      setActiveWorkspaceHash('');
      setWorkspaces((prev) => prev.map((item) => ({ ...item, active: false })));
    }
    markSessionRead({
      ...(target.noWorkspace ? normalizeNoWorkspaceSession(session) : session),
      id: target.sessionId,
      workspace_hash: target.workspaceHash,
      cwd: target.cwd,
    });
    // 会话历史可直接从磁盘读取，不需要等运行时恢复完成。先切换主内容，
    // 把耗时的 Provider / hook 恢复留在后台，避免一次点击被阻塞数秒。
    onSelect?.({
      ...target,
      // 运行时尚未恢复时不要提前声明 active，否则 ChatView 会立即
      // 建立实时连接，而 daemon 尚未注册该会话并返回 unknown session。
      active: session.active === true,
      resumePending: session.active !== true,
      ...expertReferenceForSession(session),
    }, { preserveSidebarSessionLoading: true });

    if (session.active) {
      sessionLoadPoolRef.current.cancelPending();
      onSessionLoadStateChangeRef.current?.(null);
      return;
    }

    let result;
    try {
      result = await sessionLoadPoolRef.current.request(
        loadKey,
        () => resumeSidebarSession(ws, session),
      );
    } catch (error) {
      if (sessionSelectionIntentRef.current?.sequence !== sequence) return;
      cancelSessionSelection({ cancelPending: false });
      onSelect?.({
        ...target,
        active: false,
        resumePending: false,
        resumeFailed: true,
        ...expertReferenceForSession(session),
      }, { preserveSidebarSessionLoading: true });
      toast({ kind: 'err', text: '恢复失败:' + (error?.message || '') });
      return;
    }
    if (result.status === 'superseded') return;
    if (sessionSelectionIntentRef.current?.sequence !== sequence) return;
    const resumedTarget = sidebarSessionTarget(ws, session, result.value || {});
    onSelect?.({
      ...resumedTarget,
      active: true,
      resumePending: false,
      ...expertReferenceForSession(session),
    }, { preserveSidebarSessionLoading: true });
    onSessionLoadStateChangeRef.current?.(null);
  };

  const onRename = async (hash, name) => {
    if (!hasDesktopBridge()) throw new Error('not in desktop mode');
    const r = parseDesktopResult(await window.aceDesktop_renameWorkspace(hash, name));
    if (!r.ok) throw new Error(r.error || 'rename failed');
    setWorkspaces((prev) => prev.map((w) => w.hash === hash ? { ...w, name } : w));
    await refresh(hash);
  };

  const removeWorkspace = async (ws) => {
    if (!ws?.hash) return false;
    if (sessionSelectionIntentRef.current?.target?.workspaceHash === ws.hash) {
      cancelSessionSelection();
    }
    try {
      // Desktop 壳顺带维护活动项目;没有桥接的网页模式(「编辑项目」里的移除)走 REST。
      let bridgeActiveHash = '';
      if (hasDesktopRemoveWorkspace()) {
        const r = parseDesktopResult(await window.aceDesktop_removeWorkspace(ws.hash));
        if (!r?.ok) throw new Error(r?.error || 'remove failed');
        bridgeActiveHash = r.active_workspace_hash || '';
      } else {
        await api.removeWorkspace(ws.hash);
      }

      const remaining = workspaces.filter((w) => w.hash !== ws.hash);
      const nextHash = bridgeActiveHash
        || ((ws.active || activeWorkspaceHash === ws.hash) ? (remaining[0]?.hash || '') : activeWorkspaceHash);

      setWorkspaces(remaining.map((w) => ({ ...w, active: w.hash === nextHash })));
      setSessions((prev) => prev.filter((s) => (s.workspace_hash || s.workspaceHash || '') !== ws.hash));
      setPinnedMap((prev) => {
        const next = new Map(prev);
        next.delete(ws.hash);
        return next;
      });
      updateExpanded((prev) => {
        const next = new Set(prev);
        next.delete(ws.hash);
        if (nextHash) next.add(nextHash);
        return next;
      });
      setActiveWorkspaceHash(nextHash);
      toast({ kind: 'ok', text: '已从桌面工作区列表移除' });
      await refresh(nextHash);
      return true;
    } catch (e) {
      toast({ kind: 'err', text: '移除工作区失败:' + (e.message || '') });
      return false;
    }
  };

  const saveEditedWorkspace = async (saved) => {
    if (!saved?.hash) return;
    setWorkspaces((prev) => prev.map((w) => (w.hash === saved.hash
      ? { ...w, name: saved.name, icon: saved.icon ?? null, extra_folders: saved.extra_folders || [] }
      : w)));
    await refresh();
  };

  const openNewTaskInWorkspace = useStableCallback(async (ws) => {
    const workspaceHash = ws?.hash || '';
    if (!workspaceHash) return;
    if (onBeforeNavigate && !await onBeforeNavigate({ home: true, workspaceHash, cwd: ws.cwd || '' })) return;
    cancelSessionSelection();
    workspaceCollapseAllRef.current = false;
    const wasCollapsed = !expandedRef.current.has(workspaceHash);
    userCollapsedWorkspacesRef.current.delete(workspaceHash);
    if (wasCollapsed) {
      sessionListDisclosureCompactRef.current.add(workspaceHash);
      setExpandedSessionLists((previous) => (
        expandedSessionListsAfterWorkspaceDisclosure(previous, workspaceHash)
      ));
    }
    setActiveWorkspaceHash(workspaceHash);
    updateExpanded((prev) => new Set(prev).add(workspaceHash));
    setWorkspaces((prev) => prev.map((item) => ({
      ...item,
      active: item.hash === workspaceHash,
    })));
    onOpenHome?.(ws, { composerFeedback: true });
  });

  const onAddWorkspace = async () => {
    try {
      const ws = await pickExistingWorkspace({ api });
      if (ws == null) return;
      await refresh(ws.hash);
      await onActivate(ws);
    } catch (e) {
      toast({ kind: 'err', text: '添加工作区失败:' + (e.message || '') });
    }
  };

  const collapseAllWorkspaces = useStableCallback(() => {
    workspaceCollapseAllRef.current = true;
    updateExpanded(new Set());
    for (const hash of sidebarWorkspaceListKeys(workspaces)) {
      userCollapsedWorkspacesRef.current.add(hash);
      sessionListDisclosureCompactRef.current.add(hash);
    }
    setExpandedSessionLists((previous) => (
      expandedSessionListsAfterWorkspaceCollapseAll(previous, workspaces)
    ));
  });

  const sidebarNavCallbacks = {
    onNewTask: () => {
      cancelSessionSelection();
      onNewTask?.();
    },
    onNewLoop: () => {
      cancelSessionSelection();
      onNewLoop?.();
    },
    onOpenPlugins: () => {
      cancelSessionSelection();
      onOpenPlugins?.();
    },
  };
  const appVersionLabel = typeof appVersion === 'string' && appVersion.trim()
    ? formatProgramVersion(appVersion.trim())
    : '';
  const updateAvailable = !!updateStatus?.update_available || updateRunning || updateReady;
  const boundedUpdateProgress = Number.isFinite(Number(updateProgress))
    ? Math.max(0, Math.min(100, Math.round(Number(updateProgress))))
    : 0;
  const updateLabel = updateReady ? '已更新' : updateRunning ? '更新中' : updateFailed ? '更新失败' : '新版本';
  const [updatePageVisible, setUpdatePageVisible] = useState(() => !document.hidden);
  useEffect(() => {
    const changed = () => setUpdatePageVisible(!document.hidden);
    document.addEventListener('visibilitychange', changed);
    return () => document.removeEventListener('visibilitychange', changed);
  }, []);
  const updateTitle = updateAvailable
    ? updateReady
      ? '升级已安装，点击查看重启选项'
      : updateRunning
      ? `升级正在进行，${boundedUpdateProgress}%，点击查看进度`
      : updateFailed
      ? '自动更新失败，点击重试'
      : `发现新版 v${updateStatus.latest_version || ''}, 点击升级`
    : '';
  const workspaceForSession = (session) => {
    const hash = session.workspace_hash || session.workspaceHash || '';
    return workspaces.find((w) => w.hash === hash) || {
      hash,
      cwd: session.cwd || '',
      name: hash || 'workspace',
      daemon_state: 'running',
    };
  };

  return (
    <>
      <SessionHoverLifecycleContext.Provider value={sessionHoverContextValue}>
      <SidebarSessionTimeContext.Provider value={showSessionTime}>
      <SidebarSessionSelectionContext.Provider value={sessionSelection}>
      <aside
        data-tour-target="sidebar"
        data-collapsed={collapsed ? 'true' : 'false'}
        className={[
          'ace-sidebar border-r border-border flex flex-col font-sans shrink-0 overflow-hidden',
          collapsed ? 'w-0 min-w-0' : '',
        ].join(' ')}
        style={collapsed ? undefined : { width, minWidth: width }}
      >
      <div className="ace-sidebar-content flex-1 flex flex-col min-h-0">
        <div className="ace-sidebar-main flex-1 flex flex-col min-h-0">
          <div ref={sidebarFixedNavRef} className="ace-sidebar-fixed-nav shrink-0 overflow-y-auto pb-2">
            {SIDEBAR_NAV_ITEMS.map((item) => (
              item.action === 'extensions' ? (
                <SidebarExtensions
                  key={item.id}
                  workspaceHash={activeRef?.workspaceHash || activeRef?.workspace_hash || ''}
                  onOpenSettingsSection={(section) => {
                    cancelSessionSelection();
                    onOpenSettingsSection?.(section);
                  }}
                  onOpenExpertComponents={() => {
                    cancelSessionSelection();
                    onOpenExpertComponents?.();
                  }}
                />
              ) : (
                <SidebarNavItem
                  key={item.id}
                  item={item}
                  onClick={sidebarNavCallbacks[item.callback]}
                />
              )
            ))}
          </div>
          <div
            ref={sidebarScrollRef}
            className="ace-sidebar-scroll flex-1 overflow-y-auto pb-2"
            onScroll={handleSidebarListScroll}
            onPointerDown={(event) => {
              if (event.button === 0 && !event.target?.closest?.('.ace-sidebar-session-row, button, input, textarea, select')) {
                sessionSelection.clear();
              }
            }}
          >
            <SidebarSectionHeader
              sectionId={SIDEBAR_SECTION_IDS.PINNED}
              count={sectionCounts.pinned}
              expanded={sectionExpansion.pinned}
              onToggle={() => toggleSidebarSection(SIDEBAR_SECTION_IDS.PINNED)}
            />
            <SidebarReveal open={sidebarSectionIsVisible(sectionCounts.pinned) && sectionExpansion.pinned}>
              {() => (
              <div className="my-1">
                {pinnedSessions.map((s) => {
                  const pinScope = sessionPinScope(s);
                  const rowKey = sidebarSessionDragKey(pinScope, s.id);
                  return (
                    <SessionRow
                      key={`pinned-${pinScope}-${s.id}`}
                      s={s}
                      pinned
                      active={sessionMatchesRevealTarget(s, selectedRevealTarget) || (!selectedRevealTarget.sessionId && s.id === activeId)}
                      pendingPermission={sessionHasPendingPermission(s, pendingPermissionSessionIds)}
                      pendingQuestion={sessionHasPendingQuestion(s, pendingQuestionSessionIds)}
                      dragging={pinnedDragState?.sourceKeys?.includes(rowKey) || pinnedDragState?.sourceKey === rowKey}
                      dropPlacement={pinnedDragState?.targetKey === rowKey ? pinnedDragState.placement : ''}
                      onPinnedPointerDown={handlePinnedPointerDown}
                      onSelect={(session) => {
                        if (suppressSessionClickRef.current) return;
                        selectSession(workspaceForSession(session), session);
                      }}
                      onTogglePin={togglePinnedSession}
                      onArchive={archiveSession}
                      onRename={renameSession}
                    />
                  );
                })}
              </div>
              )}
            </SidebarReveal>
            <SidebarSectionHeader
              sectionId={SIDEBAR_SECTION_IDS.TASKS}
              count={sectionCounts.tasks}
              expanded={sectionExpansion.tasks}
              onToggle={() => toggleSidebarSection(SIDEBAR_SECTION_IDS.TASKS)}
              indicator={(
                <TaskUnreadButton
                  roots={taskUnreadRoots}
                  statusMap={statusBySession}
                  pinnedIds={pinnedByWorkspace.get(NO_WORKSPACE_PIN_SCOPE)}
                  scrollRef={sidebarScrollRef}
                  onReveal={revealUnreadTask}
                />
              )}
              actions={(
                <SidebarSectionMenu
                  sectionId={SIDEBAR_SECTION_IDS.TASKS}
                  label="任务选项"
                  sort={sidebarSort.tasks}
                  onSortChange={(mode) => changeSidebarSort(SIDEBAR_SECTION_IDS.TASKS, mode)}
                />
              )}
            />
            <SidebarReveal open={sidebarSectionIsVisible(sectionCounts.tasks) && sectionExpansion.tasks}>
              {() => (
              <NoWorkspaceSessionGroup
                sessions={unpinnedNoWorkspaceSessions}
                sessionsPlaceholder="empty"
                sessionListVisibleLimit={expandedSessionLists.get(NO_WORKSPACE_SESSION_LIST_KEY)}
                sessionListTotal={taskListFullyLoaded ? taskRoots.length : taskListTotal}
                listExpanding={expandingSessionLists.has(NO_WORKSPACE_SESSION_LIST_KEY)}
                expandedSessionGroups={expandedSessionGroups}
                onToggleSessionGroup={toggleSessionGroup}
                onWorkspacePointerDown={handleWorkspacePointerDown}
                workspaceDragState={workspaceDragState}
                onToggleSessionList={toggleSessionListExpanded}
                activeId={activeId}
                activeTarget={selectedRevealTarget}
                onSelect={(session) => { if (!suppressSessionClickRef.current) selectSession({ noWorkspace: true }, session); }}
                onTogglePin={togglePinnedSession}
                onArchive={archiveSession}
                onRenameSession={renameSession}
                pendingPermissionSessionIds={pendingPermissionSessionIds}
                pendingQuestionSessionIds={pendingQuestionSessionIds}
              />
              )}
            </SidebarReveal>
            <SidebarSectionHeader
              sectionId={SIDEBAR_SECTION_IDS.WORKSPACES}
              count={sectionCounts.workspaces}
              expanded={sectionExpansion.workspaces}
              onToggle={() => toggleSidebarSection(SIDEBAR_SECTION_IDS.WORKSPACES)}
              actions={(
                <>
                  <SidebarSectionMenu
                    sectionId={SIDEBAR_SECTION_IDS.WORKSPACES}
                    label="工作区选项"
                    sort={sidebarSort.workspaces}
                    onSortChange={(mode) => changeSidebarSort(SIDEBAR_SECTION_IDS.WORKSPACES, mode)}
                    onCollapseAll={collapseAllWorkspaces}
                  />
                  <button
                    data-tour-target="sidebar-add-project"
                    type="button"
                    onClick={onAddWorkspace}
                    className="w-6 h-6 rounded text-fg-mute hover:text-fg flex items-center justify-center shrink-0 transition"
                    title="添加工作区"
                    aria-label="添加工作区"
                  >
                    <VsIcon name="folderAdd" size={18} />
                  </button>
                </>
              )}
            />
            <SidebarReveal open={sidebarSectionIsVisible(sectionCounts.workspaces) && sectionExpansion.workspaces}>
              {() => (
              <div
                className="my-1"
                ref={folderReorder.listRef}
                data-sidebar-workspace-folder-list
                aria-busy={workspaceOrderSaving}
                onClickCapture={folderReorder.onClickCapture}
              >
                {sortedWorkspaces.map((ws) => {
                  const items = filterPinnedSessions(
                    workspaceSessions.filter((s) => s.workspace_hash ? s.workspace_hash === ws.hash : !!ws.active),
                    pinnedByWorkspace,
                  );
                  return (
                    <WorkspaceGroup
                      key={ws.hash}
                      ws={ws}
                      expanded={expanded.has(ws.hash)}
                      onToggle={onToggle}
                      sessions={items}
                      attention={workspaceAttentionSummary({
                        rows: items,
                        memberIds: workspaceStatusMembers.get(ws.hash),
                        statusMap: statusBySession,
                        pinnedIds: pinnedByWorkspace.get(ws.hash),
                      })}
                      sessionListVisibleLimit={expandedSessionLists.get(ws.hash)}
                      sessionListTotal={sessionFullyLoadedWorkspaces.has(ws.hash) ? sidebarSessionRoots(items).length : sessionListTotals.get(ws.hash)}
                      listExpanding={expandingSessionLists.has(ws.hash)}
                      expandedSessionGroups={expandedSessionGroups}
                      onToggleSessionGroup={toggleSessionGroup}
                      onToggleSessionList={toggleSessionListExpanded}
                      activeId={activeId}
                      activeTarget={selectedRevealTarget}
                      onSelect={(session) => {
                        if (suppressSessionClickRef.current) return;
                        selectSession(ws, session);
                      }}
                      onRename={onRename}
                      onActivate={onActivate}
                      onNewSession={openNewTaskInWorkspace}
                      onImportOpencode={openOpencodeImportDialog}
                      onRemove={hasDesktopRemoveWorkspace() ? removeWorkspace : undefined}
                      onEdit={ws.hash && ws.hash !== '__local__' ? setEditingWorkspace : undefined}
                      onTogglePin={togglePinnedSession}
                      onArchive={archiveSession}
                      onRenameSession={renameSession}
                      onWorkspacePointerDown={handleWorkspacePointerDown}
                      workspaceDragState={workspaceDragState}
                      folderReorderable={sidebarSort.workspaces === 'manual' && workspaces.length > 1 && !workspaceOrderSaving && ws.hash !== '__local__'}
                      folderDragState={folderReorder.drag}
                      onFolderPointerDown={folderReorder.onPointerDown}
                      onFolderKeyDown={folderReorder.onKeyDown}
                      pendingPermissionSessionIds={pendingPermissionSessionIds}
                      pendingQuestionSessionIds={pendingQuestionSessionIds}
                      sessionsPlaceholder={workspaceSessionListPlaceholder({
                        loading: sessionLoadingWorkspaces.has(ws.hash),
                        loaded: sessionLoadedWorkspaces.has(ws.hash),
                        failed: sessionFailedWorkspaces.has(ws.hash),
                      })}
                      opencodeImportCount={opencodeImportPreviews.get(ws.hash)?.count || 0}
                      opencodeImportedHighlightKeys={opencodeImportedHighlightKeys}
                    />
                  );
                })}
              </div>
              )}
            </SidebarReveal>
            <SidebarSectionHeader
              sectionId={SIDEBAR_SECTION_IDS.SHARED}
              count={sectionCounts.shared}
              expanded={sectionExpansion.shared}
              onToggle={() => toggleSidebarSection(SIDEBAR_SECTION_IDS.SHARED)}
            />
            <SidebarReveal open={sidebarSectionIsVisible(sectionCounts.shared) && sectionExpansion.shared}>
              {() => (
              <SidebarSharedTaskList
                tasks={sharedTasks}
                activeTaskId={sharedTaskIdOfRef(activeRef)}
                onOpen={openSharedTask}
                onRemove={removeSharedTask}
              />
              )}
            </SidebarReveal>
          </div>
          {sessionDragGhost && createPortal(
            <div
              className="ace-sidebar-session-drag-stack"
              data-ace-native-overlay="overlap"
              aria-hidden="true"
              style={{
                left: sessionDragGhost.left,
                top: sessionDragGhost.top,
                width: sessionDragGhost.width,
              }}
            >
              {sessionDragGhost.count > 1 && <span className="ace-sidebar-session-drag-count">{sessionDragGhost.count}</span>}
              {sessionDragGhost.titles.map((title, index) => (
                <div className="ace-sidebar-session-drag-ghost" key={index} style={{ marginLeft: index * 5 }}>
                  <VsIcon name="chat" size={16} className="shrink-0 text-fg-mute" />
                  <span className="flex-1 min-w-0 truncate">{title}</span>
                  {sessionDragGhost.count === 1 && <span className="text-[10px] text-fg-mute shrink-0">{sessionDragGhost.timeText}</span>}
                </div>
              ))}
              {sessionDragGhost.referenceCount > 0 && (
                <div className="ace-sidebar-session-drag-hint" data-session-reference-drop-hint="true">
                  {tr('松开以引用 {{count}} 个会话', { count: sessionDragGhost.referenceCount })}
                </div>
              )}
            </div>, document.body
          )}
        </div>
        <div className="ace-sidebar-footer shrink-0 pl-[9px] pr-1.5 py-2 flex items-center gap-1">
          {!collapsed && (
            <SidebarQuickMenu
              data-tour-target="sidebar-settings"
              sidebarWidth={width}
              versionLabel={appVersionLabel}
              updateChecking={updateChecking}
              onBeforeOpen={cancelSessionSelection}
              onNewSession={onNewTask}
              onOpenLoop={onNewLoop}
              onOpenSearch={onOpenSearch}
              onSettings={() => onOpenSettingsSection?.('general')}
              office={office}
              onAppearance={() => onOpenSettingsSection?.('appearance')}
              onAbout={onAbout}
              onOpenFeedback={onOpenFeedback}
              onCheckUpdates={onCheckUpdates}
              onExit={onExit}
            />
          )}
          <div className="flex-1" />
          {!collapsed && updateAvailable && (
            <button
              type="button"
              title={updateTitle}
              aria-label={updateTitle || '更新'}
              onClick={() => {
                cancelSessionSelection();
                onStartUpdate?.();
              }}
              disabled={updateStarting || updateChecking}
              className={clsx(
                'ace-sidebar-update-button relative h-6 shrink-0 min-w-[44px] overflow-hidden px-3 rounded-full text-[12px] font-semibold leading-none shadow-sm transition',
                updateRunning ? 'bg-transparent text-accent' : 'bg-accent text-white',
                !updateRunning && !updateReady && !updateStarting && updatePageVisible && 'ace-sidebar-update-attention',
                'hover:opacity-90 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-accent/20',
                (updateStarting || updateChecking) && 'opacity-60 cursor-not-allowed hover:opacity-60',
              )}
            >
              <span className={updateRunning ? 'invisible' : ''}>{updateLabel}</span>
              {updateRunning && (
                <>
                  <span
                    aria-hidden="true"
                    className="absolute inset-0 bg-accent"
                    style={{ clipPath: `inset(0 ${100 - boundedUpdateProgress}% 0 0)` }}
                  />
                  <span
                    aria-hidden="true"
                    className="absolute inset-0 flex items-center justify-center text-accent"
                  >
                    {updateLabel}
                  </span>
                  <span
                    aria-hidden="true"
                    className="absolute inset-0 flex items-center justify-center text-white"
                    style={{ clipPath: `inset(0 ${100 - boundedUpdateProgress}% 0 0)` }}
                  >
                    {updateLabel}
                  </span>
                </>
              )}
            </button>
          )}
          {!collapsed && <MobilePairing workspaces={workspaces} onBeforeOpen={cancelSessionSelection} />}
        </div>
      </div>
      </aside>
      </SidebarSessionSelectionContext.Provider>
      </SidebarSessionTimeContext.Provider>
      </SessionHoverLifecycleContext.Provider>
      {folderReorder.drag && createPortal(
        <div
          data-sidebar-workspace-folder-drag-preview
          data-ace-native-overlay="overlap"
          className="ace-sidebar-workspace-folder-preview ace-sidebar-primary-text text-[13px]"
          aria-hidden="true"
          inert=""
          style={{
            width: folderReorder.drag.width,
            height: folderReorder.drag.height,
            transform: `translate3d(${folderReorder.drag.left}px, ${folderReorder.drag.top}px, 0)`,
          }}
        >
          <SidebarWorkspaceGlyph
            icon={workspaces.find((w) => w.hash === folderReorder.drag.source)?.icon}
            expanded={expanded.has(folderReorder.drag.source)}
          />
          <span className="min-w-0 truncate">{folderReorder.drag.name}</span>
        </div>, document.body,
      )}
      <OpencodeImportDialog
        dialog={opencodeImportDialog}
        onCancel={closeOpencodeImportDialog}
        onConfirm={confirmOpencodeImport}
        onClose={closeOpencodeImportDialog}
        onToggleSession={toggleOpencodeImportSession}
        onToggleAll={toggleAllOpencodeImportSessions}
      />
      {editingWorkspace && (
        <EditWorkspaceModal
          key={editingWorkspace.hash}
          api={api}
          workspace={editingWorkspace}
          onClose={() => setEditingWorkspace(null)}
          onSaved={saveEditedWorkspace}
          onRemove={removeWorkspace}
        />
      )}
    </>
  );
}
