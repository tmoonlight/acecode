// 主聊天视图:头部(会话名 + 状态 badge)+ 消息流 +
// 内嵌会话控制的 InputBar。
//
// 消息流是 items 数组,每个 item 形如:
//   { kind: 'msg' | 'tool' | 'task_complete', id, role?, content?, ts?, streaming?, tool? }
// 工具事件用 toolBlocks 单独的 Map 存进度态,完成时 tool 卡片切到 summary。
//
// 没有 sessionId 时显示 Codex 风格新任务主页(首条消息提交时才创建 session)。

import { previewFileLocatePlan } from '../lib/fileTreeLocate.js';
import { navigateTranscriptFile } from '../lib/transcriptFileNavigation.js';
import { openTargetInExplorer } from './openTargetInExplorer.js';
import {
  Component,
  Fragment,
  Suspense,
  lazy,
  useCallback,
  useContext,
  useEffect,
  useLayoutEffect,
  useMemo,
  useRef,
  useState,
  useSyncExternalStore,
} from 'react';
import { flushSync } from 'react-dom';
import { appendComposerImageAttachments, appendPasteFileAttachments } from '../lib/composerImagePresentation.js';
import {
  PASTED_TEXT_UPLOAD_TIMEOUT_MS,
  WORKSPACE_DRAFT_STORE,
  appendPastedTextPart,
  appendPastedTextToSubmission,
  homeDraftAttachmentScope,
  inputHistoryTextForPayload,
  legacyFoldUploadPending,
  legacyTextNeedsFold,
  normalizePastedText,
  pastedTextFileMeta,
  pastedTextFileName,
  pastedTextUploadBody,
  payloadWithImportedPastes,
  planPastedTextInsertion,
  reconcileHomeDraftUpload,
  registerPastedTextFile,
  removePastedTextPart,
  replacePasteBlock,
  replacePastedTextPart,
  sessionTitleSeedForPayload,
  workspaceDraftPasteRefs,
} from '../lib/pastedText.js';
import { createApi } from '../lib/api.js';
import { announceTurnCompleted, cancelUserTurn, pluginEffectWorkspace } from '../lib/pluginEffects.js';
import { connection } from '../lib/connection.js';
import { tr } from '../i18n/index.js';
import {
  fileSourcePath,
  fileSourceReference,
} from '../lib/composerFileTransfer.js';
import {
  clearComposerAttachmentReservations,
  composerAttachmentFilesForLocalIds,
  createComposerAttachmentReservations,
  releaseComposerAttachmentFile,
  reserveComposerAttachmentFiles,
} from '../lib/composerAttachmentReservations.js';
import { InputBar } from './InputBar.jsx';
import { normalizeComposerPayload } from '../lib/composerSubmission.js';
import {
  ANNOTATION_UNDO_WINDOW_MS, annotationOutboxFor, setAnnotationObserveRelay,
} from '../lib/annotationOutbox.js';
import { useAnnotationOutbox } from '../lib/useAnnotationOutbox.js';
import {
  annotationSendOutcome, localizedAnnotationSendError, prepareAnnotationSubmission,
  registerAnnotationSubmitter, requestAnnotationSubmit,
} from '../lib/annotationSubmission.js';
import { PageAnnotationPendingCard } from './PageAnnotationPendingCard.jsx';
import { PageAnnotationEditDialog } from './PageAnnotationEditDialog.jsx';
import { requestAnnotationEdit } from '../lib/annotationEdit.js';
import { runPageAnnotationCommand } from '../lib/pageAnnotations.js';
import { uploadComposerAttachment } from '../lib/composerAttachmentUpload.js';
import InteractiveHomeLogo from './InteractiveHomeLogo.jsx';
import { HomeSceneYear } from './HomeThemeScene.jsx';
import { useHomeScene } from './ComposerWeatherEffect.jsx';
import CustomHomeIcon from './CustomHomeIcon.jsx';
import { customHomeTitle } from '../lib/homeAppearance.js';
import { MessageEditContext, MessageEditDialog } from './MessageEditor.jsx';
import { SelectionActionPopover } from './SelectionActionPopover.jsx';
import { DOCUMENT_SELECTION_EVENT } from '../lib/documents/documentContext.js';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { ExpertPickerDialog } from './ExpertCatalog.jsx';
import { QueueCardList } from './QueueCardList.jsx';
import { SteeredMessages } from './SteeredMessages.jsx';
import { TaskSuggestionCards } from './TaskSuggestionCards.jsx';
import { SideChatPanel, SideChatWindow } from './SideChatWindow.jsx';
import { sideChatSessionKey, sideChatSessions } from '../lib/sideChatSessions.js';
import '../styles/side-chat.css';
import { GitSessionPill } from './GitSessionPill.jsx';
import { SessionTitleBar } from './SessionTitleBar.jsx';
import { SessionTitleActions } from './SessionTitleActions.jsx';
import { openSessionSharing } from '../lib/sharingEvents.js';
import { sessionTitleActionStates } from '../lib/sessionTitleActions.js';
import { LspIndicator } from './LspIndicator.jsx';
import { QuestionPicker } from './QuestionPicker.jsx';
import { PermissionCard } from './PermissionCard.jsx';
import { NextStepCard } from './NextStepCard.jsx';
import { useFollowUpPrompt } from '../lib/useFollowUpPrompt.js';
import { StickyUserContext } from './StickyUserContext.jsx';
import { AttachmentTextLoaderContext } from './AttachmentTextLoaderContext.jsx';
import { SkillCatalogContext } from './SkillCatalogContext.jsx';
import { InlineVisualBridgeContext } from './InlineVisualBridgeContext.jsx';
import { SessionContentLoading } from './SessionContentLoading.jsx';
import { SessionStartLoading } from './SessionStartLoading.jsx';
import { sessionContentLoadingPhase } from '../lib/sessionContentLoading.js';
import { SidePanel } from './SidePanel.jsx';
import { BackgroundTasksView } from './SubagentPanel.jsx';
import { SummaryPanel } from './SummaryPanel.jsx';
import { mergeWithdrawnContexts, withdrawnSteerComposerState } from '../lib/steerWithdrawal.js';
import { SessionImageGallery } from './ImageGallery.jsx';
import { TranscriptItems } from './TranscriptItems.jsx';
import { TranscriptHistoryBoundary } from './TranscriptHistoryBoundary.jsx';
import { useConversationTurns } from '../lib/useConversationTurns.js';
import { useTranscriptHistory } from '../lib/useTranscriptHistory.js';
import { PreviewDetailsPanel, previewTabListMode } from './PreviewDetailsPanel.jsx';
import { Modal } from './Modal.jsx';
import { AdvisorDialog } from './AdvisorDialog.jsx';
import { CreateProjectModal } from './CreateProjectModal.jsx';
import { ChangeGlassDock } from './ChangeReview.jsx';
import { TurnFileList } from './TurnFileList.jsx';
import { TurnOutputCards } from './TurnOutputCards.jsx';
import { changesWithoutOutputCards, collectTurnOutputCards } from '../lib/turnOutputCards.js';
import { toast } from './Toast.jsx';
import { playThemeSound } from '../lib/themeSounds.js';
import { useMessageEdit } from '../lib/useMessageEdit.js';
import { clsx, formatBytes } from '../lib/format.js';
import {
  aggregateHunksFromMessages,
  changeGroupsSignature,
  collectHunkMessagesFromItems,
  collectTurnChangeSetsFromItems,
  latestTurnSuccessfulChangedFiles,
  summarizeChangeGroups,
} from '../lib/sessionChanges.js';
import {
  collectAgentBrowserRecentFiles,
  recentFilesSignature,
} from '../lib/agentBrowserRecentFiles.js';
import { forkMessagePosition, forkRestoredPrompt } from '../lib/sessionFork.js';
import { stableBySignature } from '../lib/changeReviewStability.js';
import {
  acceptedQueuedInputEvent,
  acceptedUserInputEvent,
  beginQueuedGuidance,
  buildQueuedMessageItems,
  cancelQueuedInput,
  cancelQueuedSteerSendNow,
  cancelSteersPromotedBy,
  completeQueuedInputsForTranscript,
  createChatInputQueueState,
  enqueueQueuedInput,
  shouldDrainQueuedInput,
  shouldPauseQueuedInputAfterAbort,
  finishQueuedGuidance,
  hasSendingQueuedInput,
  isQueuedInputPaused,
  markQueuedGuidanceAccepted,
  markQueuedInputCompleted,
  markQueuedInputFailed,
  markQueuedInputSending,
  markQueuedSteerSendingNow,
  markSessionSteersPromoted,
  nextQueuedInput,
  pauseQueuedInput,
  QUEUED_INPUT_STATE,
  queuedInputPause,
  queuedInputRequestPayload,
  releaseUndeliveredSteers,
  resumeQueuedInput,
  retryQueuedInput,
  STEER_LANE,
  steeredMessageItems,
  updateQueuedInputContent,
} from '../lib/chatInputQueue.js';
import {
  effectiveSwarmMode,
  normalizeSwarmMode,
  reconcileSwarmChoice,
  swarmModeForSubmission,
} from '../lib/swarmMode.js';
import { findStickyUserContext, sameStickyUserContext, scrollTopForStickySourceRow } from '../lib/stickyUserContext.js';
import { fetchCompletedTurnHistory, loadTranscriptHistory, useSessionTranscript } from '../lib/sessionTranscript.js';
import { sessionJumpMessagePosition } from '../lib/sessionJump.js';
import { trailingUserMessageRetryId } from '../lib/trailingUserMessageRetry.js';
import { createSingleWriterStore } from '../lib/singleWriterStore.js';
import { projectCollapsedTranscriptItems } from '../lib/transcriptProjection.js';
import {
  INITIAL_TAIL_ITEMS,
  reconcileTranscriptWindowAnchorKey,
  windowTranscriptItems,
} from '../lib/transcriptWindow.js';
import {
  CONVERSATION_FIND_OPEN_EVENT,
  FIND_HISTORY_ITEM_LIMIT,
  conversationFindScope,
} from '../lib/globalFind.js';
import { buildComposerHistoryEntries } from '../lib/inputHistoryNavigation.js';
import {
  completedTurnSelfHealEnabled,
  createCompletedTurnSelfHealScheduler,
  reconcileLatestCompletedTurn,
} from '../lib/transcriptSelfHeal.js';
import { usePreference } from '../lib/usePreference.js';
import { pickExistingWorkspace } from '../lib/workspacePicker.js';
import { gitInfoCache, refreshWorkspaceGitInfo } from '../lib/gitInfoCache.js';
import { buildBaseCandidates } from '../lib/gitChanges.js';
import { createPendingActionGuard } from '../lib/pendingActionGuard.js';
import { homeComposerDraft } from '../lib/homeComposerDrafts.js';
import {
  appendComposerText, composerContentAttachments, composerContentFromText, composerContentSignature,
  composerContentSubmissionText, composerContentText, normalizeComposerContent,
  reconcileComposerContentAttachments,
} from '../lib/composerContent.js';
import { inlineVisualSendText } from '../lib/inlineVisualFrame.js';
import { openExternalUrl } from '../lib/externalUrl.js';
import {
  composerDraftSnapshot, composerDraftFingerprint, composerDraftEditFingerprint, mergeComposerAttachmentResources,
  removeComposerAttachmentReference,
  completeDetachedComposerUpload,
  composerContentForGuidance,
} from '../lib/composerDraft.js';
import { homeComposerScopedWorkspace } from '../lib/aiThemeCreation.js';
import {
  createPendingNewSessionFirstUserMessage,
  withPendingNewSessionFirstUserMessage,
} from '../lib/newSessionFirstUserMessage.js';
import {
  DEFAULT_HOME_WORKSPACE_SELECTION,
  HOME_WORKSPACE_SELECTION_STORAGE_KEY,
  homeWorkspaceOptionForHash,
  noHomeWorkspaceOption,
  readDesktopHomeWorkspaceHash,
  resolveHomeWorkspaceHash,
  validateHomeWorkspaceSelection,
  writeDesktopHomeWorkspaceHash,
} from '../lib/homeWorkspaceSelection.js';
import { bindDesktopComposerAutoFocus } from '../lib/composerCaretRestore.js';
import { useSubagentTasks } from '../lib/useSubagentTasks.js';
import { useBackgroundTasks } from '../lib/useBackgroundTasks.js';
import { indexBackgroundTasks, isCommandTask } from '../lib/backgroundTasks.js';
import { taskDisplayTitle } from '../lib/subagentTasks.js';
import { selectConversationActivity } from '../lib/conversationActivity.js';
import { normalizeTokenBudget } from '../lib/tokenBudget.js';
import { pickModelLoad } from '../lib/modelLoad.js';
import {
  expertDispatchDraftFromRef,
  normalizeExperts,
  normalizeExpertSwitchReceipt,
  resolveCanonicalExpertSwitchPoll,
  shouldApplyExpertSwitchResponse,
  shouldRequestExpertSwitch,
} from '../lib/expertComponents.js';
import { resolveRecentExperts } from '../lib/recentExperts.js';
import {
  modelDisplayLabel,
  isEmptyModelState,
  modelSelectValue,
  normalizeModelOptions,
  normalizeModelState,
  resolveHomeModelName,
  retainedModelOptions,
  selectedModelName,
  sessionModelReloadFeedback,
  sessionPickerOptions,
  sessionRefModelState,
  visibleSessionModelState,
  withCreateSessionPreferences,
} from '../lib/sessionModel.js';
import { sessionHistoryPrefetch, sessionModelPrefetch } from '../lib/sessionSwitch.js';
import { composerReasoningOptions, nextReasoningEffort } from '../lib/modelReasoning.js';
import { useAppShortcuts } from '../lib/useAppShortcuts.js';
import { DesktopAccountContext } from '../lib/useDesktopAccount.js';
import { requestSavedModelReasoningSync } from '../lib/modelReasoningSync.js';
import { normalizePermissionMode, permissionModeOption, visiblePermissionMode } from '../lib/permissionMode.js';
import { VsIcon } from './Icon.jsx';
import { HomeIntentPromptCards } from './HomeIntentPromptCards.jsx';
import { commandWorkspaceHashForInput } from '../lib/slashCommandWorkspace.js';
import { consoleCwdForContext, ptyCreateOptions } from '../lib/consoleDock.js';
import { disposePreviewTerminal } from '../lib/previewTerminalRegistry.js';
import {
  inputRouteForPayload,
  sessionCreateOptionsForText,
} from '../lib/builtinCommandRouting.js';
import { buildCurrentSessionDesktopFeedbackPayload } from '../lib/desktopFeedback.js';
import { buildWorktreeIntent, sessionStartedForWorktree } from '../lib/gitSessionPill.js';
import { fileTreeRefreshKeyFromItems } from '../lib/fileTreeRefresh.js';
import { buildAssistantRunDirectives } from '../lib/assistantRunDirectives.js';
import { sumTurnUsages, turnUsageByItemId } from '../lib/turnUsage.js';
import { notifySessionListChanged } from '../lib/sessionListEvents.js';
import {
  MIN_CHAT_WIDTH,
  MIN_PREVIEW_PANEL_WIDTH,
  MIN_SIDE_PANEL_WIDTH,
  MAX_SUMMARY_PANEL_WIDTH,
  MIN_SUMMARY_PANEL_WIDTH,
  normalizeSummaryPanelWidth,
  solveSingleContentLayout,
} from '../lib/singleLayout.js';
import {
  activeConversationTurnIndex as resolveActiveConversationTurnIndex,
  activatedConversationTurnIndex as resolveActivatedConversationTurnIndex,
  conversationTurnRow,
  shouldShowConversationTurnScrubber,
} from '../lib/conversationTurnScrubber.js';
import {
  PREVIEW_TAB_TYPES,
  activePreviewTab,
  activatePreviewTab,
  closeOtherPreviewTabs,
  closePreviewTab,
  closePreviewTabsToRight,
  closeSimulatorTab,
  closeVisiblePreviewTabs,
  defaultBrowserTabTitle,
  discardFileTabDraft,
  openFileTab,
  openFilesTab,
  openBrowserTab,
  openGitChangesTab,
  openSessionChangesTab,
  openSimulatorTab,
  openBackgroundTasksTab,
  openNewTab,
  openNewTabWhenEmpty,
  openSideChatTab,
  openTerminalTab,
  updateBackgroundTasksTab,
  updateTerminalTab,
  previewBrowserTabKey,
  previewFileLocation,
  previewSideChatTabKey,
  previewTerminalTabKey,
  replacePreviewTab,
  resolveSessionChangesTabContent,
  sideChatPreviewTab,
  previewScopeKey,
  previewTabContext,
  refreshPreviewTab,
  reorderPreviewTab,
  retargetSimulatorTab,
  sessionWorkingCwd,
  simulatorTabsForSession,
  syncBrowserTabsForSession,
  updateGitChangesTab,
  updateFileTabDraft,
  updateSessionChangesTab,
  visiblePreviewTabs,
} from '../lib/previewTabs.js';
import {
  pickPreviewFile,
} from '../lib/desktopPreviewFilePicker.js';
import {
  SIDE_PANEL_CONTEXT_EFFECTS,
  sidePanelContextActionEffect,
} from '../lib/sidePanelContextActions.js';
import {
  iosSimulatorHostLikelySupported,
  iosSimulatorTabAction,
  latestIosSimulatorEvent,
} from '../lib/iosSimulator.js';
import {
  editableFileConflict,
  editableFileError,
  saveEditableFileDraftBatch,
} from '../lib/editableFileDraft.js';
import { createUnsavedFileGuard, runAfterFileApproval } from '../lib/unsavedFileGuard.js';
import { sessionWorkbench } from '../lib/sessionWorkbench.js';
import {
  closedPreviewTabIsOpen,
  closedPreviewTabLabel,
  closedPreviewTabs,
  closedPreviewTabsOverflow,
  dropClosedPreviewTabs,
  forgetClosedPreviewTab,
  placePreviewTabAt,
  rememberClosedPreviewTabs,
} from '../lib/closedPreviewTabs.js';
import { useStableCallback } from '../lib/useStableCallback.js';
import { useSessionStartMask } from '../lib/useSessionStartMask.js';
import {
  activeNextStep,
  readDismissedNextSteps,
  withDismissedNextStep,
  writeDismissedNextSteps,
} from '../lib/nextStepBox.js';
import { useWorkbenchState } from '../lib/useWorkbenchState.js';
import { ResponsiveSidebar } from './ResponsiveSidebar.jsx';
import { clampPopupWidth, popupWidthRange } from '../lib/responsiveSidebars.js';
import { transferPreviewTabs } from '../lib/previewTabs.js';
import { detailPanelSnapshot, withDetailPanelSnapshot } from '../lib/detailPanelSnapshot.js';
import {
  focusPanelWindow, panelWindowActiveTab, panelWindowDocumentTitle, panelWindowTabs,
} from '../lib/panelWindow.js';
import {
  AGENT_BROWSER_STATE_EVENT,
  agentBrowserActivityFromItems,
  agentBrowserOwnerForSession,
  closeAgentBrowserPage,
  createAgentBrowserPage,
  hasNativeAgentBrowser,
  reserveDraftBrowserSessionId,
  runAgentBrowserBridgeAction,
  selectAgentBrowserPage,
  waitForAgentBrowserPageReady,
} from '../lib/agentBrowser.js';
import {
  agentBrowserPageStore,
  agentBrowserPageStoreSnapshot,
  agentBrowserPageStoreSubscribe,
  agentBrowserPagesForSession,
  agentBrowserSessionTargetPageId,
  claimUnownedAgentBrowserPage,
  reconcileAgentBrowserPageStore,
} from '../lib/agentBrowserPages.js';
import { nextAutoPreviewRefresh } from '../lib/previewRefresh.js';
import {
  CHAT_TAIL_FOLLOW_STATE,
  chatScrollMetrics,
  nextChatTailFollowState,
  observeChatTailContent,
  shouldAutoFollowChatTail,
  shouldShowChatScrollToBottom,
} from '../lib/chatScrollFollow.js';
import {
  activityAnchorViewportTop,
  matchesProgrammaticActivityScroll,
  scrollTopForPreservedActivityAnchor,
} from '../lib/activityExpansionAnchor.js';
import {
  closeDesktopContextMenu,
  openDesktopContextMenu,
  CONTEXT_MENU_DELEGATE_EVENT,
  DESKTOP_CONTEXT_ACTION_EVENT,
  DESKTOP_CONTEXT_ACTIONS,
  SESSION_HEADER_CONTEXT_MENU_DELEGATE,
} from '../lib/desktopContextMenu.js';
import { resolveSessionTitleRename, sessionTitleRenameWorkspaceHash } from '../lib/sessionTitleRename.js';
import { normalizeReferencePath } from '../lib/pathReference.js';
import {
  createSelectionAnnotation,
  mergeSelectionAnnotations,
  normalizeComposerContext,
  SELECTION_PREVIEW_SELECTOR,
  selectionAnnotationPresentationMap,
  selectionContextFingerprint,
  selectionContextFromWindowSelection,
  selectionContextsFromTranscriptItems,
  upsertSelectionContext,
} from '../lib/selectionChatContext.js';
import {
  selectionPointerViewportRect,
  selectionRangeViewportRect,
  selectionTargetViewportRect,
} from '../lib/selectionActionPopover.js';
import { clearPreviewSelection } from '../lib/inactiveSelection.js';
import { busySendAction } from '../lib/inputBarState.js';
import {
  CHANGE_DOCK_DISMISSALS_STORAGE_KEY,
  dismissChangeDockSignature,
  dismissedDockSignatureFor,
  dockDismissalKey,
  hasCompletedTurnResult,
  isTodoDockSuppressed,
  todoDockSignature,
  validateDockDismissals,
} from '../lib/changeDockDismissal.js';

const LazyConversationTurnScrubber = lazy(
  () => import('./ConversationTurnScrubber.jsx'),
);
const LazyTrajectoryView = lazy(
  () => import('./trajectory/TrajectoryView.jsx').then((module) => ({
    default: module.TrajectoryView,
  })),
);

class ConversationTurnScrubberBoundary extends Component {
  state = { failed: false };

  static getDerivedStateFromError() {
    return { failed: true };
  }

  render() {
    return this.state.failed ? null : this.props.children;
  }
}

// 「最近关闭」整个窗口的上限:逛过的会话越多,工作台里的记录越多(它不随会话关闭收缩),
// 超出时按关闭时间丢掉最旧的,不管在哪个会话里。
function trimClosedPreviewHistory() {
  for (const [owner, ids] of closedPreviewTabsOverflow(sessionWorkbench.entries('previews'))) {
    sessionWorkbench.set(owner, 'previews', (state) => dropClosedPreviewTabs(state, ids), () => ({}));
  }
}

function isEditableElement(el) {
  if (!el || el === document.body || el === document.documentElement) return false;
  const tag = String(el.tagName || '').toLowerCase();
  return tag === 'input' || tag === 'textarea' || tag === 'select' || !!el.isContentEditable;
}

function fileToBase64(file) {
  return new Promise((resolve, reject) => {
    const reader = new FileReader();
    reader.onerror = () => reject(reader.error || new Error('read failed'));
    reader.onload = () => {
      const text = String(reader.result || '');
      const comma = text.indexOf(',');
      resolve(comma >= 0 ? text.slice(comma + 1) : text);
    };
    reader.readAsDataURL(file);
  });
}

// swarmMode: 要随这条消息写给服务端的会话级蜂群模式(swarmModeForSubmission),null = 不写。

// 粘贴文本分类结果为文件块时,按字节区间造 File(一次 TextEncoder 编码,各段直接
// subarray,不再重复编码);描述挂在 File 上(WeakMap),任何持有 File 的路径都能取回。
function pastedTextFilesForPlan(plan, now = new Date()) {
  const multi = plan.chunks.length > 1;
  return plan.chunks.map((chunk, index) => registerPastedTextFile(
    new File(
      [plan.bytes.subarray(chunk.start, chunk.end)],
      pastedTextFileName(now, multi ? index + 1 : 0),
      { type: 'text/plain' },
    ),
    chunk.paste,
  ));
}

function largePasteNotice(plan) {
  return `粘贴内容较大（${formatBytes(plan.byteLength)}），将分 ${plan.chunks.length} 段上传`;
}

function payloadWithAttachmentIds(payload, attachments = []) {
  const nextAttachments = Array.from(payload?.attachments || []);
  const seen = new Set(nextAttachments.map((item) => String(item?.id || '')).filter(Boolean));
  for (const attachment of Array.from(attachments || [])) {
    const id = String(attachment?.id || '');
    if (!id || seen.has(id)) continue;
    seen.add(id);
    nextAttachments.push({ id });
  }
  return {
    ...payload, attachments: nextAttachments,
    ...(payload.composer_content ? {
      composer_content: reconcileComposerContentAttachments(payload.composer_content, attachments),
    } : {}),
  };
}

function payloadHasExtras(payload) {
  return (Array.isArray(payload?.attachments) && payload.attachments.length > 0) ||
    (Array.isArray(payload?.contexts) && payload.contexts.length > 0) ||
    (Array.isArray(payload?.session_references) && payload.session_references.length > 0);
}

function nextSelectionContextId() {
  return `selection-${Date.now()}-${Math.random().toString(16).slice(2)}`;
}

function finiteMessageOrdinal(value) {
  const n = Number(value);
  return Number.isInteger(n) && n >= 0 ? n : null;
}

function searchJumpOrdinalFromRef(ref) {
  const match = ref?.searchMatch || ref?.search_match || null;
  return finiteMessageOrdinal(
    match?.messageOrdinal ??
    match?.message_ordinal ??
    ref?.messageOrdinal ??
    ref?.message_ordinal,
  );
}

function scrollTopForCenteredRow(container, row) {
  if (!container || !row) return 0;
  const containerRect = container.getBoundingClientRect();
  const rowRect = row.getBoundingClientRect();
  const target = container.scrollTop +
    rowRect.top - containerRect.top -
    Math.max(0, (container.clientHeight - rowRect.height) / 2);
  return Math.max(0, target);
}

function searchJumpTargetRow(container, ordinal, position = null) {
  if (!container || (ordinal === null && position === null)) return null;
  return Array.from(container.querySelectorAll('[data-chat-row="true"][data-chat-user-message="true"]'))
    .find((row) => row.getAttribute(position !== null ? 'data-chat-message-position' : 'data-chat-message-ordinal') === String(position ?? ordinal)) || null;
}

function collectRowMetrics(container) {
  if (!container) return [];
  const containerRect = container.getBoundingClientRect();
  return Array.from(container.querySelectorAll('[data-chat-row="true"]')).map((node) => {
    const rect = node.getBoundingClientRect();
    return {
      id: node.getAttribute('data-chat-item-id') || '',
      position: node.getAttribute('data-chat-user-message') === 'true'
        ? node.getAttribute('data-chat-message-position') || '' : '',
      top: rect.top - containerRect.top + container.scrollTop,
      bottom: rect.bottom - containerRect.top + container.scrollTop,
    };
  });
}

function currentTurnActivityId(items, activeTurnId, sessionId) {
  const list = Array.isArray(items) ? items : [];
  for (let i = list.length - 1; i >= 0; i -= 1) {
    const item = list[i];
    if (item?.kind !== 'msg' || item.role !== 'user') continue;
    const id = item.id ?? item.messageId;
    if (id !== undefined && id !== null && String(id).trim()) return `user:${id}`;
  }
  return String(activeTurnId || sessionId || 'pending');
}

function ChatFileDropOverlay({ active }) {
  if (!active) return null;
  return (
    <div
      className="ace-chat-file-drop-overlay"
      data-chat-file-drop-overlay="true"
    >
      <div
        className="ace-chat-file-drop-prompt"
        role="status"
        aria-live="polite"
        aria-atomic="true"
      >
        {tr('fileDrop.releaseToAdd')}
      </div>
    </div>
  );
}

function chatFileDropEventIsInsideScope(event) {
  const scope = event?.currentTarget;
  const target = event?.target;
  return !!scope && !!target && scope.contains(target);
}

function normalizeSessionRef(sessionRef, sessionId) {
  if (sessionRef && typeof sessionRef === 'object') return sessionRef;
  if (typeof sessionRef === 'string' && sessionRef) return { sessionId: sessionRef };
  if (sessionId) return { sessionId };
  return null;
}

function sidebarSessionContextTarget(sessionId = '', workspaceHash = '', fallbackTarget = null) {
  if (!sessionId || typeof document === 'undefined') return fallbackTarget;
  const rows = Array.from(document.querySelectorAll('.ace-sidebar-session-row[data-desktop-session-id]'));
  const exact = rows.find((row) => (
    row.getAttribute('data-desktop-session-id') === sessionId
    && (!workspaceHash || row.getAttribute('data-desktop-session-workspace') === workspaceHash)
  ));
  if (exact) return exact;
  return rows.find((row) => row.getAttribute('data-desktop-session-id') === sessionId) || fallbackTarget;
}

function newSessionRefFrom(ref, sessionId) {
  const next = { sessionId };
  if (!ref || typeof ref !== 'object') return next;
  for (const key of ['workspaceHash', 'workspaceName', 'contextId', 'port', 'token', 'cwd']) {
    if (ref[key] != null) next[key] = ref[key];
  }
  return next;
}

function hasDesktopBridge() {
  return typeof window.aceDesktop_listWorkspaces === 'function';
}

function parseDesktopResult(value) {
  if (value == null) return value;
  if (typeof value !== 'string') return value;
  const text = value.trim();
  if (!text || text === 'null') return null;
  return JSON.parse(text);
}

function pathBaseName(path = '') {
  const normalized = String(path || '').replace(/\\/g, '/').replace(/\/+$/, '');
  if (!normalized) return '';
  return normalized.split('/').filter(Boolean).pop() || normalized;
}

function normalizeWorkspaceOption(workspace, fallbackIndex = 0) {
  if (!workspace || typeof workspace !== 'object') return null;
  const hash = workspace.hash || workspace.workspaceHash || workspace.workspace_hash || '';
  const cwd = workspace.cwd || '';
  const name = workspace.name || workspace.workspaceName || pathBaseName(cwd) || hash || `项目 ${fallbackIndex + 1}`;
  return {
    hash,
    cwd,
    name,
    active: !!workspace.active,
    contextId: workspace.contextId || workspace.context_id || 'default',
    port: workspace.port,
    token: workspace.token,
  };
}

function fallbackWorkspaceOption(ref, health) {
  const hash = ref?.workspaceHash || ref?.workspace_hash || '';
  const cwd = ref?.cwd || health?.cwd || '';
  return {
    hash: hash || '__local__',
    cwd,
    name: ref?.workspaceName || ref?.name || pathBaseName(cwd) || '当前项目',
    active: true,
    contextId: ref?.contextId || 'default',
    port: ref?.port,
    token: ref?.token,
  };
}

function isRealWorkspaceHash(hash) {
  return !!hash && hash !== '__local__';
}

const EXPERT_SWITCH_CANONICAL_POLL_ATTEMPTS = 6;
const EXPERT_SWITCH_CANONICAL_POLL_INTERVAL_MS = 160;
const FORK_ACTION_KEY = 'fork-session';

const NO_PINNED_SELECTIONS = Object.freeze([]);

export function ChatView({ titleTarget, actionsTarget, children, auxiliaryTitle = null, sessionRef, sessionId, homeLogoEffectEnabled = true, homeCorner = null, homeTitleNoWorkspace = '', homeTitleWorkspace = '', homeIconUrl = '', homeIconHidden = false, homeIconSize, homeIconShape, homeIntentSuggestions = [], onHomeIntentPrompt, homeComposerDrafts = {}, homeComposerAttentionRequest = 0, onHomeComposerDraftLoad, onHomeComposerDraftChange, onHomeComposerDraftAccepted, onHomeComposerDraftPatch, modelProfileRevision = 0, settingsOpen = false, onSessionPromoted, onSessionExpertChanged, onHomeWorkspaceChange, onCommandWorkspaceChange, onConsoleCwdChange, onFindInConversation, onOpenModelSettings, health, autoFocusOnDesktopWindowFocus = false, onPermissionRequest, onQuestionRequest, permissionRequests = [], onPermissionDecision, questionRequest, onQuestionResolve, onPermissionModeChanged, onSubagentTasksChange, recentExpertIds = [], onRememberExpert, onInitialDraftConsumed, showSidePanel = false, responsiveSidebars = null, rightPanelPopupWidth, onRightPanelPopupResize, sidePanelWidth = 280, onSidePanelResize, previewPanelWidth = 640, previewPanelAutoFit = false, onPreviewPanelResize, onPreviewPanelVisibleChange, onPreviewListReservedChange, onRegisterPreviewLeaveGuard, onRegisterRightPanelOpener, onExpandRightPanel, sidePanelCollapsed = false, sidePanelListCollapsed = false, onToggleSidePanel, onRevealPreviewPanel, onToggleSidePanelList, onRevealSidePanelList, sidePanelMaximized = false, onToggleSidePanelMaximized, previewPresenting = false, onTogglePreviewPresentation, showAceCodeAvatar = false, showSessionTime = true, messageAutoCollapse = true, followUpPrompts = true, busySendMode = 'steer', confirmMessageEdit = true, nextStepBox = true, showThinking = false, onConfirmMessageEditChange, sideChatRetention = '30m', summaryPanelWidth, onSummaryPanelResize, onEditWorkspace, summaryPanelOpen = false, onToggleSummaryPanel, nativeSurfacesVisible = true, panelWindow = null }) {
  const ref = useMemo(() => normalizeSessionRef(sessionRef, sessionId), [sessionRef, sessionId]);
  const sid = ref?.sessionId || ref?.id || '';
  // 详情面板拉出成独立窗口时:'panel' = 本页面就是那个面板窗口;'host' = 本页面是主窗口、
  // 这个会话的面板在别的窗口里;空串 = 没拉出。见 lib/panelWindow.js。
  const panelWindowRole = panelWindow?.role === 'panel' ? 'panel' : (panelWindow?.attached && sid ? 'host' : '');
  const panelWindowRoleRef = useRef(panelWindowRole);
  panelWindowRoleRef.current = panelWindowRole;
  const panelWindowRef = useRef(panelWindow);
  panelWindowRef.current = panelWindow;
  // 浏览器页签在不在面板窗口里(两边都拿得到桌面壳的内嵌浏览器时才跟过去)。
  const panelWindowBrowser = !!panelWindowRole && panelWindow?.browser === true;
  const workbenchOwner = sessionWorkbench.ownerFor(ref);
  const sessionRuntimeUnavailable = ref?.resumePending === true || ref?.resumeFailed === true;
  const stagedExpertDraft = expertDispatchDraftFromRef(ref);
  const readOnlyExternalSession = !!(
    ref?.readOnly || ref?.read_only
  );
  const sidRef = useRef(sid);
  // 离开这个会话时撤销插件特效的「用户回合」标记:回合在别处结束的,切回来加载历史时不补放。
  useEffect(() => () => cancelUserTurn(sid), [sid]);
  const api = useMemo(() => createApi(ref), [ref?.port, ref?.token, ref?.workspaceHash]);
  // 模型池负载:每 30s 轮询一次缓存快照,失败静默(监控不可用不影响主流程)。
  useEffect(() => {
    let alive = true;
    const fetchPool = () => {
      api.modelPoolStatus()
        .then((r) => { if (alive) setPoolModels(Array.isArray(r?.models) ? r.models : []); })
        .catch(() => {});
    };
    fetchPool();
    const id = window.setInterval(fetchPool, 30000);
    return () => { alive = false; window.clearInterval(id); };
  }, [api]);
  const completedTurnSelfHealScheduleRef = useRef(null);

  const transcript = useSessionTranscript(ref, {
    live: !readOnlyExternalSession,
    refreshIntervalMs: readOnlyExternalSession ? 1500 : 0,
    onPermissionRequest,
    onQuestionRequest: (payload) => {
      onQuestionRequest?.(payload);
    },
    onTurnCompleted: (payload) => {
      completedTurnSelfHealScheduleRef.current?.schedule();
      announceTurnCompleted(payload?.session_id, pluginEffectWorkspace(ref));
    },
    onError: (reason) => toast({
      kind: 'err',
      text: String(reason || '').startsWith('加载会话失败:')
        ? String(reason || '')
        : '错误:' + (reason || ''),
    }),
  });
  const {
    items,
    busy,
    activeTurnId,
    turns,
    title,
    status: transcriptStatus,
    loadState: transcriptLoadState,
    streamingId,
    abortPending,
    lastTurnOutcome,
    lastTerminalTurnId,
    trajectoryPartial,
    pendingReasoning,
    tokenUsage,
    goal,
    todos,
    todoSummary,
    activity,
    applyEvent,
    loadEarlier,
  } = transcript;
  // 面板窗口的标题跟着会话标题走(主窗口的标题由外壳管,这里不碰)。
  useEffect(() => {
    if (panelWindowRole === 'panel') document.title = panelWindowDocumentTitle(title);
  }, [panelWindowRole, title]);

  // 后台任务(spawn_subagent 子会话):数据 hook 常驻(运行中任务保持 WS
  // 订阅,权限/问题请求才能冒泡到主会话 UI)。任务列表在详情栏的「后台任务」页签里,
  // 只由用户打开(三点菜单、智能体分组卡片、摘要面板),派子代理不自动弹出。
  // 子会话跟随父会话所在工作区:Desktop 的 daemon 同时服务多个工作区,子会话
  // 不在内存里时(Desktop 重启后、网状 agent 被换出)只能按这个工作区读盘。
  const subagentWorkspaceHash = isRealWorkspaceHash(ref?.workspaceHash || ref?.workspace_hash)
    ? (ref?.workspaceHash || ref?.workspace_hash)
    : '';
  // 技能预览框「打开文件夹」按技能名找 SKILL.md:项目级技能要按本会话所在工作区查。
  const loadSkillCatalog = useStableCallback(() => api.listSkills(subagentWorkspaceHash));
  const subagentTasks = useSubagentTasks(sid);
  // 后台命令(bash run_in_background / 超时或插话转入后台)。与子代理合成一个列表给
  // 后台任务面板、摘要面板和对话里的工具行;新任务在前。
  const backgroundTasks = useBackgroundTasks(sid, api);
  const backgroundTaskList = useMemo(
    () => [...subagentTasks.tasks, ...backgroundTasks.tasks]
      .sort((a, b) => (b.createdAtMs || 0) - (a.createdAtMs || 0)),
    [subagentTasks.tasks, backgroundTasks.tasks],
  );
  // 对话里的后台任务状态挂在发起它的工具行上(折在「已处理」里时由折叠条带炫光),
  // 对话末尾不另画进度行。
  const backgroundTaskIndex = useMemo(
    () => indexBackgroundTasks(backgroundTaskList),
    [backgroundTaskList],
  );
  // 当前视图可见的待答问题。提问挂起期间 composer dock 由提问框整体替换
  // (方案 A),所以它只驱动渲染,不再参与 submit 的分支判定。
  const questionForView = useMemo(() => {
    if (!questionRequest) return null;
    const reqSid = questionRequest.session_id || '';
    const ownerSid = questionRequest.owner_session_id || '';
    if (sid && ownerSid === sid) return questionRequest;
    if (!reqSid || (sid && reqSid === sid)) return questionRequest;
    // 后台任务(spawn_subagent 子会话)的 AskUserQuestion 冒泡到主会话回答,
    // transcript 窄条不承载交互(答案 payload 自带 session_id,路由回子会话)。
    if (sid && subagentTasks.tasks.some((t) => t.id === reqSid)) return questionRequest;
    return null;
  }, [questionRequest, sid, subagentTasks.tasks]);

  const questionOriginLabel = useMemo(() => {
    if (questionForView?.origin_label) return questionForView.origin_label;
    const reqSid = questionForView?.session_id || '';
    if (!reqSid || reqSid === sid) return '';
    const task = subagentTasks.tasks.find((t) => t.id === reqSid);
    return task ? `来自后台任务:${taskDisplayTitle(task)}` : '';
  }, [questionForView, sid, subagentTasks.tasks]);

  const [trajectoryOpen, setTrajectoryOpen] = useState(false);
  useEffect(() => {
    setTrajectoryOpen(false);
  }, [sid]);
  // sessionId → 任务,给分组卡片解析实时标题/运行态。
  const subagentTasksById = useMemo(
    () => new Map(subagentTasks.tasks.map((t) => [t.id, t])),
    [subagentTasks.tasks]);
  // 上报给 App:子任务 id → 标题映射,用于 question 请求的可见性放宽与
  // 权限/问题弹窗的「来自后台任务」来源标记。
  const onSubagentTasksChangeRef = useRef(onSubagentTasksChange);
  useEffect(() => { onSubagentTasksChangeRef.current = onSubagentTasksChange; }, [onSubagentTasksChange]);
  useEffect(() => {
    onSubagentTasksChangeRef.current?.({
      parentId: sid,
      titles: Object.fromEntries(
        subagentTasks.tasks.map((t) => [t.id, taskDisplayTitle(t)])),
    });
  }, [sid, subagentTasks.tasks]);
  const selfHealEnabled = completedTurnSelfHealEnabled(health);
  const selfHealRuntimeRef = useRef({
    sid: '',
    api: null,
    enabled: false,
    isLive: false,
  });
  const selfHealTranscriptRef = useRef({
    getState: null,
    updateState: null,
  });
  const selfHealSchedulerRef = useRef(null);
  if (!selfHealSchedulerRef.current) {
    selfHealSchedulerRef.current = createCompletedTurnSelfHealScheduler({
      getEnabled: () => selfHealRuntimeRef.current.enabled === true,
      getSessionId: () => selfHealRuntimeRef.current.sid,
      getIsLive: () => selfHealRuntimeRef.current.isLive === true,
      getState: () => selfHealTranscriptRef.current.getState?.() || null,
      isVisible: () => (
        typeof document === 'undefined' || document.visibilityState !== 'hidden'
      ),
      fetchCanonicalHistory: (sessionId) => (
        fetchCompletedTurnHistory(selfHealRuntimeRef.current.api, sessionId, selfHealTranscriptRef.current.getState?.())
      ),
      applyCanonicalHistory: (data, snapshot) => {
        const updateState = selfHealTranscriptRef.current.updateState;
        if (!updateState) return { replaced: false, reason: 'missing_state', state: null };
        // 读取当前状态、加载权威历史、比对最近一轮、覆写必须在同一次提交内完成。
        // 拆成“先 getState 再 updateState”会让这中间到达的流式增量被这份旧快照
        // 覆盖掉 —— 那正是长会话喷字丢片段的成因。
        let result = null;
        updateState((current) => {
          if (!current) {
            result = { replaced: false, reason: 'missing_state', state: current };
            return current;
          }
          const canonical = loadTranscriptHistory(current, data || {}).state;
          result = reconcileLatestCompletedTurn(current, canonical, snapshot);
          return result.replaced ? result.state : current;
        });
        return result || { replaced: false, reason: 'missing_state', state: null };
      },
    });
  }
  completedTurnSelfHealScheduleRef.current = selfHealSchedulerRef.current;
  useEffect(() => {
    selfHealRuntimeRef.current = {
      sid,
      api,
      enabled: selfHealEnabled,
      isLive: transcript.isLive === true,
    };
  }, [api, selfHealEnabled, sid, transcript.isLive]);
  useEffect(() => {
    selfHealTranscriptRef.current = {
      getState: transcript.getState,
      updateState: transcript.updateState,
    };
  }, [transcript.getState, transcript.updateState]);
  useEffect(() => () => {
    selfHealSchedulerRef.current?.cancel();
  }, [sid]);
  const [history,  setHistory]  = useState([]);
  const [homeWorkspaces, setHomeWorkspaces] = useState([]);
  const [homeWorkspaceHash, setHomeWorkspaceHash] = useState('');
  const [homeWorkspaceSelection, setHomeWorkspaceSelection] = usePreference(
    HOME_WORKSPACE_SELECTION_STORAGE_KEY,
    DEFAULT_HOME_WORKSPACE_SELECTION,
    validateHomeWorkspaceSelection,
  );
  const [homeSubmitting, setHomeSubmitting] = useState(false);
  // 新建会话 / 首条消息里建 worktree 的等待:迟迟没完成才出遮罩(见 sessionStartMask.js)。
  const sessionStartMask = useSessionStartMask({ sessionId: sid, auxiliaryPage: !!children });
  const [pendingNewSessionFirstUserMessage, setPendingNewSessionFirstUserMessage] = useState(null);
  useEffect(() => {
    setPendingNewSessionFirstUserMessage((pending) => (
      pending && pending.sessionId !== sid ? null : pending
    ));
  }, [sid]);
  const [forkingItemId, setForkingItemId] = useState('');
  const forkActionGuardRef = useRef(createPendingActionGuard());
  const [projectDropdownOpen, setProjectDropdownOpen] = useState(false);
  const projectAnchorRef = useRef(null);
  const [createProjectOpen, setCreateProjectOpen] = useState(false);
  const [modelOptions, setModelOptions] = useState([]);
  const modelOptionsRef = useRef(modelOptions);
  modelOptionsRef.current = modelOptions;
  const desktopAccount = useContext(DesktopAccountContext);
  const homeScene = useHomeScene();
  const modelReadRevision = useRef(0);
  const [advisorSid, setAdvisorSid] = useState('');
  useEffect(() => { setAdvisorSid((target) => target === sid ? target : ''); }, [sid]);
  const [modelListLoaded, setModelListLoaded] = useState(false);
  const [homeModelName, setHomeModelName] = useState('');
  const [homeReasoningEffort, setHomeReasoningEffort] = useState(null);
  const [reasoningSwitching, setReasoningSwitching] = useState(false);
  const reasoningRequestRef = useRef(0);
  const [experts, setExperts] = useState([]);
  const [homeExpertId, setHomeExpertId] = useState(() => String(
    ref?.expertId || ref?.expert_id || ref?.expert?.id || '',
  ));
  const [sessionExpertId, setSessionExpertId] = useState(() => String(
    ref?.expertId || ref?.expert_id || ref?.expert?.id || '',
  ));
  const [sessionExpertSnapshot, setSessionExpertSnapshot] = useState(
    () => (ref?.expert && typeof ref.expert === 'object' ? ref.expert : null),
  );
  const [expertSwitching, setExpertSwitching] = useState(false);
  const [expertDetaching, setExpertDetaching] = useState(false);
  const [pendingExpert, setPendingExpert] = useState(null);
  const pendingExpertRef = useRef(null);
  const latestExpertSwitchRequestRef = useRef({
    sequence: 0,
    expertId: '',
    settled: true,
  });
  const acceptedExpertSwitchRef = useRef(null);
  const expertSwitchQueueRef = useRef(Promise.resolve());
  const [expertPickerOpen, setExpertPickerOpen] = useState(false);

  // 读到的模型状态连同它属于哪个会话一起存,切换会话的那一帧才不会显示上一个会话的模型。
  const [loadedModel, setLoadedModel] = useState(null);
  const setModelState = useCallback((state) => setLoadedModel({ sid: sidRef.current, state }), []);
  const prefetchedModel = useMemo(() => sessionModelPrefetch.peek(ref), [sid]);
  const modelState = useMemo(
    () => visibleSessionModelState({ sid, loaded: loadedModel, prefetched: prefetchedModel, ref }),
    [loadedModel, prefetchedModel, ref, sid],
  );
  // 模型池负载快照(每 30s 轮询 /api/model-pool-status)。
  const [poolModels, setPoolModels] = useState([]);
  const [pendingModel, setPendingModel] = useState(null);
  const pendingModelName = pendingModel?.sid === sid ? pendingModel.name : '';
  const [modelSwitching, setModelSwitching] = useState(false);
  const [modelRefreshing, setModelRefreshing] = useState(false);
  // 权限同样按会话存。owner 是发起读取 / 修改时的会话(空 = 首页),晚到的结果不能落到别的会话上。
  const [permissionRead, setPermissionRead] = useState({ sid: null, mode: '', home: '' });
  const permissionRevision = useRef(0);
  const [permissionReload, setPermissionReload] = useState(0);
  const recordPermissionMode = useCallback((owner, mode) => {
    const current = sidRef.current === owner;
    setPermissionRead((previous) => ({
      ...previous,
      ...(current ? { sid: owner, mode } : {}),
      ...(owner ? {} : { home: mode }),
    }));
  }, []);
  // 修改失败:恢复成改之前的记录并重新读。不能拿显示着的值当读到的记下来,它可能只是兜底。
  const restorePermissionMode = (owner, before) => {
    if (sidRef.current === owner) setPermissionRead(before);
    else if (!owner) setPermissionRead((previous) => ({ ...previous, home: before.home }));
    setPermissionReload((value) => value + 1);
  };
  const prefetchedPermission = useMemo(() => sessionHistoryPrefetch.peek(ref)?.permission_mode, [sid]);
  const permissionMode = visiblePermissionMode({ sid, read: permissionRead, prefetched: prefetchedPermission, ref });
  const [permissionSwitching, setPermissionSwitching] = useState(false);
  const [reviewRequest, setReviewRequest] = useWorkbenchState(workbenchOwner, 'reviewRequest', 0);
  const [fileLocateRequest, setFileLocateRequest] = useWorkbenchState(workbenchOwner, 'fileLocate', () => ({ path: '', token: 0 }));
  const [previewTabState, setPreviewTabState] = useWorkbenchState(workbenchOwner, 'previews', () => ({}));
  const getPreviewTabState = useStableCallback(() => sessionWorkbench.get(workbenchOwner, 'previews', () => ({})));
  // 新建任务页开浏览器时预留的会话 id:页面先归属它,发送首条消息时交给 daemon 建会话。
  const [draftBrowserSessionId, setDraftBrowserSessionId] = useWorkbenchState(workbenchOwner, 'draftBrowserSessionId', '');
  const workbenchOwnerRef = useRef(workbenchOwner);
  workbenchOwnerRef.current = workbenchOwner;
  const previewContextRef = useRef(null);
  // 发消息时附带详情面板快照(lib/detailPanelSnapshot.js);取值函数在算出面板是否显示之后挂上。
  // 只给当前视图的会话(或新建页刚建出的会话)带:发往别的会话时,这里的页签不是它的。
  const detailPanelSnapshotRef = useRef(() => null);
  const withDetailPanel = useStableCallback((targetSid, payload) => (
    !sidRef.current || targetSid === sidRef.current
      ? withDetailPanelSnapshot(payload, detailPanelSnapshotRef.current())
      : payload
  ));
  const previewLeaveRequestRef = useRef(() => true);
  const [previewCloseConfirm, setPreviewCloseConfirm] = useState(null);
  const previewFileGuardRef = useRef(null);
  if (!previewFileGuardRef.current) {
    previewFileGuardRef.current = createUnsavedFileGuard(setPreviewCloseConfirm);
  }
  const [previewPanelHidden, setPreviewPanelHidden] = useWorkbenchState(workbenchOwner, 'previewHidden', false);
  const [dismissedDockSignatures, setDismissedDockSignatures] = usePreference(
    CHANGE_DOCK_DISMISSALS_STORAGE_KEY,
    {},
    validateDockDismissals,
  );
  // 本轮结果完成或下一轮提交时整体收起玻璃 dock:变更走 dismissChangeDock(持久化
  // 签名),todo 记会话内存级快照抑制 {sessionKey, signature}。真正的收起
  // 动作经 ref 中转 —— submit 的 useCallback 定义在 changeSignature /
  // todoSignature 之前(TDZ 不能进 deps),渲染期写 ref 是纯缓存,与
  // changeGroupsStableRef 同一模式。
  const [todoDockSuppression, setTodoDockSuppression] = useState(null);
  const dockAutoDismissRef = useRef(() => {});
  const changeDockRef = useRef(null);
  const [changeDockBottomPadding, setChangeDockBottomPadding] = useState(0);
  const [expandedActivityKeys, setExpandedActivityKeys] = useState(() => new Set());
  // 图像行默认展开,所以这里记的是「被用户收起的」行,与上面那个集合语义相反。
  const [collapsedMediaKeys, setCollapsedMediaKeys] = useState(() => new Set());
  const scrollRef = useRef(null);
  const [showScrollToBottom, setShowScrollToBottom] = useState(false);
  const transcriptContentRef = useRef(null);
  const tailFollowStateRef = useRef(CHAT_TAIL_FOLLOW_STATE.FOLLOWING);
  const tailFollowScrollRafRef = useRef({ first: 0, second: 0 });
  const activityExpansionAnchorRef = useRef(null);
  // 区分"用户滚动"与"流式渲染引起的 scrollTop 位移"用的上下文:上一次
  // scroll 事件的指标 + 指针是否按住(拖动滚动条/拖选期间的滚动算用户意图)。
  const scrollActivityRef = useRef({ prev: null, pointerActive: false });
  const lastUserTurnKeyRef = useRef('');
  const previewAutoRefreshRef = useRef({ sid: '', busy: false, completedTurnKey: '' });
  const inputRef = useRef(null);
  const [chatFileDropActive, setChatFileDropActive] = useState(false);
  const handleChatFileDragEnter = useCallback((event) => {
    if (!chatFileDropEventIsInsideScope(event)) return;
    inputRef.current?.handleFileDragEnter?.(event);
  }, []);
  const handleChatFileDragOver = useCallback((event) => {
    if (!chatFileDropEventIsInsideScope(event)) return;
    inputRef.current?.handleFileDragOver?.(event);
  }, []);
  const handleChatFileDragLeave = useCallback((event) => {
    if (!chatFileDropEventIsInsideScope(event)) return;
    inputRef.current?.handleFileDragLeave?.(event);
  }, []);
  const handleChatFileDrop = useCallback((event) => {
    if (!chatFileDropEventIsInsideScope(event)) return;
    inputRef.current?.handleFileDrop?.(event);
  }, []);
  const layoutRef = useRef(null);
  const [layoutWidth, setLayoutWidth] = useState(0);
  const [popupNavigationCollapsed, setPopupNavigationCollapsed] = useState(null);
  const rightPopup = responsiveSidebars?.popup === 'right';
  const rightDocked = !rightPopup && !responsiveSidebars?.rightAutoCollapsed;
  const reportResponsiveContent = responsiveSidebars?.reportContent;
  useEffect(() => { setPopupNavigationCollapsed(null); }, [rightPopup, workbenchOwner]);
  const sidePanelResizeActiveRef = useRef(false);
  const previewPanelResizeActiveRef = useRef(false);
  const renderedPreviewPanelWidthRef = useRef(previewPanelWidth);
  const [composerValue, setComposerText] = useState(
    () => stagedExpertDraft.text,
  );
  const [composerAttachments, setComposerAttachments] = useState([]);
  const [composerContent, setComposerContent] = useState(null);
  const [composerDraftRevision, setComposerDraftRevision] = useState(0);
  const composerContentRef = useRef(null);
  const composerAttachmentsRef = useRef([]);
  const homeDraftWorkspaceHashRef = useRef('');
  // 上箭头翻到旧超长历史时暂存在内存里、尚未上传的粘贴文件块({reserved, localIds}),
  // 只保留一组:开始编辑或发送时上传,翻到别的条目时释放。
  const deferredHistoryPasteRef = useRef(null);
  // 旧草稿 / fork 回填的超长文本折叠成文件块时暂存的块 { localIds }。这些块拿到服务端 id
  // 之前服务端草稿里的旧全文是唯一持久副本,首页与会话草稿保存都要跳过(legacyFoldUploadPending)。
  const legacyFoldGuardRef = useRef(null);
  const handleLargeTextPasteRef = useRef(null);
  const setComposerValue = useCallback((text, content = null) => {
    const normalized = normalizeComposerContent(content);
    composerValueRef.current = String(text || '');
    composerContentRef.current = normalized;
    setComposerText(String(text || ''));
    setComposerContent((previous) => composerContentSignature(previous) === composerContentSignature(normalized) ? previous : normalized);
  }, []);
  const [composerContexts, setComposerContexts] = useState([]);
  // 蜂群模式是会话级状态(add-mesh-swarm-mode):芯片 = 服务端值(transcript 的
  // swarmMode,来自 messages 快照与 session_updated)+ 尚未随消息提交的本地选择。
  const transcriptSwarmMode = normalizeSwarmMode(transcript.swarmMode);
  const [composerSwarmChoice, setComposerSwarmChoice] = useState(null);
  const composerSwarmMode = effectiveSwarmMode(composerSwarmChoice, transcriptSwarmMode);
  const changeComposerSwarmMode = useStableCallback((mode) => {
    setComposerSwarmChoice(reconcileSwarmChoice(normalizeSwarmMode(mode), transcriptSwarmMode));
  });
  // 服务端确认(或别处切到同一模式)后,本地选择清空,重新跟随服务端。
  useEffect(() => {
    setComposerSwarmChoice((choice) => reconcileSwarmChoice(choice, transcriptSwarmMode));
  }, [transcriptSwarmMode]);
  const [selectionAction, setSelectionAction] = useState(null);
  const [composerSubmitting, setComposerSubmitting] = useState(false);
  const retrySubmissionRef = useRef(null);
  useEffect(() => () => { retrySubmissionRef.current = null; }, [sid, api]);
  const [draftReadyKey, setDraftReadyKey] = useState('');
  const [draftLoadFailedKey, setDraftLoadFailedKey] = useState('');
  const [acceptedHomeSubmission, setAcceptedHomeSubmission] = useState(null);
  const draftEditVersionRef = useRef(0);
  const draftSessionKeyRef = useRef('');
  const draftLastSavedRef = useRef({ key: '', text: '' });
  const draftSaveQueueRef = useRef(new Map());
  const composerValueRef = useRef('');
  const composerDirtyRef = useRef(false);
  const preserveComposerExtrasOnSessionChangeRef = useRef(false);
  const preserveComposerInputOnSessionChangeRef = useRef(false);
  const pendingForkComposerRef = useRef(null);
  const attachmentReservationsRef = useRef(null);
  if (!attachmentReservationsRef.current) {
    attachmentReservationsRef.current = createComposerAttachmentReservations();
  }
  const restoreComposerFocusAfterSubmitRef = useRef(false);
  // 排队状态归 store 所有,渲染层只订阅。原来是 useState 镜像 + 一个可变引用
  // 的双写:被动 effect 把旧渲染快照写回引用,这中间提交的排队变更会被吞掉
  // (排队消息丢失或已取消的重新出现)。同 sessionTranscript 的实时状态修复。
  const queueStoreRef = useRef(null);
  if (queueStoreRef.current === null) {
    queueStoreRef.current = createSingleWriterStore(createChatInputQueueState());
  }
  const queueStore = queueStoreRef.current;
  const subscribeQueueStore = useCallback((listener) => queueStore.subscribe(listener), [queueStore]);
  const getQueueSnapshot = useCallback(() => queueStore.getState(), [queueStore]);
  const queueState = useSyncExternalStore(subscribeQueueStore, getQueueSnapshot, getQueueSnapshot);
  const [sideChatAnchor, setSideChatAnchor] = useState(null);
  const sideChatToggleRef = useRef(null);
  const sideChatKey = sideChatSessionKey(ref);
  const sideChat = useMemo(() => sideChatSessions.get(
    sideChatKey,
    (options) => api.streamSideChat(sid, options),
    (message) => api.sendSideChatToMain(sid, message),
    (file) => uploadComposerAttachment(api, sid, file),
  ), [api, sid, sideChatKey]);
  const sideChatState = useSyncExternalStore(
    sideChat.subscribe, sideChat.getSnapshot, sideChat.getSnapshot,
  );
  // 切回会话时在绘制前检查到期。离开会话不停止侧边回答:控制器在页面级
  // store 里,请求走它自己的连接,在后台继续生成,排队的追问也照常发出。
  // 保留时间只在切回时读取:停留在会话里改设置不清空眼前的侧聊。
  const sideChatRetentionRef = useRef(sideChatRetention);
  sideChatRetentionRef.current = sideChatRetention;
  useLayoutEffect(() => {
    sideChat.resume(sideChatRetentionRef.current);
  }, [sideChat]);
  const turnInterruptInFlightRef = useRef(new Set());
  // GitSessionPill 的待生效意图(worktree 勾选 + 基线分支)。ref 不入 dep:
  // 只在发送首条消息那一刻读取,不驱动渲染。
  const gitPillIntentRef = useRef({ worktreeChecked: false, selectedBase: '' });
  const handleGitPillIntentChange = useCallback((intent) => {
    gitPillIntentRef.current = intent || { worktreeChecked: false, selectedBase: '' };
  }, []);
  // 本会话经首条消息创建的 worktree。响应直接带 path,侧栏刷新后再与
  // ref.worktree 合并,避免消息已进入 worktree 但文件面板仍停在主工作区。
  const [localWorktree, setLocalWorktree] = useState(null); // {sid, name, branch, path}
  const sessionWorktree = localWorktree && localWorktree.sid === sid
    ? {
        ...(ref?.worktree || {}),
        ...localWorktree,
        branch: localWorktree.branch || ref?.worktree?.branch || '',
        path: localWorktree.path || ref?.worktree?.path || '',
      }
    : (ref?.worktree || null);
  // 文件预览的根目录只取决于「这个会话在哪个目录里干活」,与它属不属于某个
  // workspace 无关。ref.cwd 对 no-workspace 会话恒为空(后端刻意清掉,那是
  // workspace 归属字段),真实目录走 workingCwd —— 没有它的时候整条预览链路
  // 从头就是死的:cwd 为空 → openFilePreview 直接 return,用户点自己刚生成的
  // 文件毫无反应。no-workspace 会话的文件同样在磁盘上,同样应该能预览。
  const homePanelWorkspace = !sid && !children
    ? homeWorkspaceOptionForHash(homeWorkspaces, homeWorkspaceHash,
      ref?.homeWorkspaceExplicit ? fallbackWorkspaceOption(ref, health) : null)
    : null;
  const sessionIsNoWorkspace = homePanelWorkspace
    ? !!homePanelWorkspace.noWorkspace
    : !!(ref?.noWorkspace || ref?.no_workspace);
  const sidePanelCwd = sessionWorkingCwd({
    worktree: sessionWorktree,
    cwd: homePanelWorkspace
      ? homePanelWorkspace.cwd || ''
      : ref?.workingCwd || ref?.working_cwd || ref?.cwd || '',
    // health.cwd 是 daemon 进程自己的工作目录,只有当会话确实属于这个 daemon 服务的
    // workspace 时才是合理兜底。no-workspace 会话与它毫无关系,回退过去会让预览跑到一个
    // 无关目录里找文件并报「文件不存在」—— 一个看起来煞有介事的错误路径,比干脆打不开
    // 更难排查(实测把 cache/no-workspace/<id>/a.xlsx 找成了 N:/Users/shao/se/a.xlsx)。
    fallbackCwd: sessionIsNoWorkspace ? '' : (health?.cwd || ''),
  });
  const sidePanelFilesEnabled = !!sidePanelCwd;
  // 摘要面板只跟会话页走:开关在顶栏按钮组(轨迹按钮左边),首页、循环任务和
  // 专家组件页(children)没有会话摘要,开关在那些页面禁用。
  const summaryAvailable = !children && !!sid && panelWindowRole !== 'panel';
  const summaryPopup = summaryAvailable && responsiveSidebars?.popup === 'summary';
  const drainRef = useRef(false);
  // 排队消息从 transcript 中分离出来,只喂给 InputBar 上方的 QueueCardList。
  // transcript 只渲染后端真实落库的消息,避免把"草稿/未发送"和"已发送"混在一起。
  const visibleQueuedItems = useMemo(() => buildQueuedMessageItems(queueState, sid), [queueState, sid]);
  // 回复中按 Enter 插进当前回合、模型还没读到的消息,画在对话末尾。
  const steeredItems = useMemo(() => steeredMessageItems(queueState, sid), [queueState, sid]);
  // 当前会话的队列暂停态(用户中断回合后置位):卡片栈横幅与输入栏「继续」按钮共用。
  const queuePause = useMemo(() => queuedInputPause(queueState, sid), [queueState, sid]);
  const draftWorkspaceHash = isRealWorkspaceHash(ref?.workspaceHash) ? ref.workspaceHash : '';
  const draftSessionKey = sid ? `${draftWorkspaceHash}:${sid}` : '';
  const followUpPrompt = useFollowUpPrompt({
    sessionRef: ref, transcript, api,
    enabled: followUpPrompts && !readOnlyExternalSession && !sessionRuntimeUnavailable && nativeSurfacesVisible,
    draftReady: !!sid && draftReadyKey === draftSessionKey && draftLoadFailedKey !== draftSessionKey,
    draft: { text: composerValue, content: composerContent, attachments: composerAttachments, contexts: composerContexts },
  });
  const explicitHomeDraftWorkspaceHash = !sid && ref?.homeWorkspaceExplicit
    ? (isRealWorkspaceHash(ref?.workspaceHash) ? ref.workspaceHash : '')
    : null;
  const homeDraftWorkspaceHash = homeComposerScopedWorkspace(sid
    ? ''
    : (explicitHomeDraftWorkspaceHash ?? (
        isRealWorkspaceHash(homeWorkspaceHash) ? homeWorkspaceHash : ''
      )), sid ? '' : ref?.composerDraftScope);
  composerValueRef.current = composerValue;
  composerContentRef.current = composerContent;
  composerAttachmentsRef.current = composerAttachments;
  homeDraftWorkspaceHashRef.current = homeDraftWorkspaceHash;
  const rawItems = useMemo(
    () => withPendingNewSessionFirstUserMessage(
      items,
      pendingNewSessionFirstUserMessage,
      sid,
    ),
    [items, pendingNewSessionFirstUserMessage, sid],
  );
  // GitSessionPill 的 sessionStarted 判定在 submit 回调里读(ref 免 dep churn)。
  const sessionStarted = sessionStartedForWorktree(rawItems);
  const sessionStartedRef = useRef(sessionStarted);
  sessionStartedRef.current = sessionStarted;
  // 上下键翻的历史:per-cwd 输入历史 + 当前 transcript 会话中用户发过的消息
  const composerHistoryEntries = useMemo(
    () => buildComposerHistoryEntries({ cwdHistory: history, transcriptItems: rawItems }),
    [history, rawItems],
  );
  const composerHistory = useMemo(() => composerHistoryEntries.map((entry) => entry.text), [composerHistoryEntries]);
  // 关掉「展示思考过程」时恒为空串,思考片段不会让对话投影跟着重算。
  const livePendingReasoning = showThinking && busy ? String(pendingReasoning || '') : '';
  const renderedItems = useMemo(
    () => projectCollapsedTranscriptItems(rawItems, {
      messageAutoCollapse,
      deferTrailingToolSummary: busy,
      ensureLiveActivity: busy,
      liveTurnId: currentTurnActivityId(rawItems, activeTurnId, sid),
      // 设置 > 常规 > 对话「展示思考过程」:每个回合的思考汇成一个区域;只是显示,不影响请求。
      showThinking,
      pendingReasoning: livePendingReasoning,
    }),
    [rawItems, busy, activeTurnId, sid, messageAutoCollapse, showThinking, livePendingReasoning],
  );
  // 尾部窗口(渐进虚拟化,见 lib/transcriptWindow.js):大会话初始只渲染
  // 最近的一段投影行,DOM 行数从数百降到 ≤ INITIAL_TAIL_ITEMS。窗口状态
  // 用「首个可见行的稳定 key」锚定;anchorKey === undefined 表示该会话
  // 还没初始化,anchorKey === null 表示全量视图。render-phase 协调
  // 必须在当前投影切片前完成;useEffect 会先全量渲染一遍,虚拟化就白做了。
  // 停在底部跟随时窗口封顶(新会话也一样),pinned = 用户主动展开过,
  // 回到底部或新回合开始时由 setTailFollowFromAction 解除。
  const [transcriptWindow, setTranscriptWindow] = useState({ sid: '', anchorKey: undefined, pinned: false });
  const storedWindow = transcriptWindow.sid === sid ? transcriptWindow : null;
  const windowPinned = storedWindow?.pinned === true;
  const windowAnchorKey = reconcileTranscriptWindowAnchorKey(
    renderedItems,
    storedWindow ? storedWindow.anchorKey : undefined,
    INITIAL_TAIL_ITEMS,
    { capTail: !!storedWindow && !windowPinned && shouldAutoFollowChatTail(tailFollowStateRef.current) },
  );
  if (transcriptWindow.sid !== sid || transcriptWindow.anchorKey !== windowAnchorKey) {
    setTranscriptWindow({ sid, anchorKey: windowAnchorKey, pinned: windowPinned });
  }
  const { visible: windowedItems, hiddenCount: windowHiddenCount } = useMemo(
    () => windowTranscriptItems(renderedItems, windowAnchorKey),
    [renderedItems, windowAnchorKey],
  );
  const windowHiddenCountRef = useRef(0);
  windowHiddenCountRef.current = windowHiddenCount;
  const historyPaging = useTranscriptHistory({
    sid, loadEarlier, getState: transcript.getState, scrollRef,
    hiddenCount: windowHiddenCount, anchorKey: windowAnchorKey,
    items: renderedItems, setWindow: setTranscriptWindow,
    onReview: () => {
      cancelActivityExpansionAnchor();
      cancelTailFollowScroll();
      setTailFollowFromAction({ type: 'review_pause' });
    },
  });
  const historyController = historyPaging.controller;
  const revealEarlierTranscript = historyController.reveal;
  // 图片大图层翻到已加载的第一张还要往前:取一页更早的记录,对话停在原处。
  const loadEarlierForImages = useStableCallback(() => historyController.loadPage({
    keepPosition: !shouldAutoFollowChatTail(tailFollowStateRef.current),
  }));
  const expandTranscriptWindow = historyController.expand;
  // 会话内查找(Ctrl+F)在 DOM 文本上搜索,窗口外的行搜不到 —— find 打开
  // 时直接全量展开(GlobalFindOverlay 广播的事件)。长会话要逐页拉历史,
  // 拉到 FIND_HISTORY_ITEM_LIMIT 条就停;把这个任务交回浮层,它等加载完再
  // 收集匹配,并按兑现的搜索范围提示「只搜索了最近 N 条消息」。
  const getTranscriptState = transcript.getState;
  useEffect(() => {
    const handler = (event) => {
      event?.detail?.waitUntil?.(
        expandTranscriptWindow({ loadAll: true, maxItems: FIND_HISTORY_ITEM_LIMIT })
          .then(() => conversationFindScope(getTranscriptState())),
      );
    };
    window.addEventListener(CONVERSATION_FIND_OPEN_EVENT, handler);
    return () => window.removeEventListener(CONVERSATION_FIND_OPEN_EVENT, handler);
  }, [expandTranscriptWindow, getTranscriptState]);
  const lastUserTurnKey = useMemo(() => {
    for (let index = rawItems.length - 1; index >= 0; index -= 1) {
      const item = rawItems[index];
      if (item?.kind === 'msg' && item.role === 'user') {
        return String(item.messageId || item.id || index);
      }
    }
    return '';
  }, [rawItems]);
  // 决定每条 assistant 消息的 run 边界;ACECode 头像永久隐藏,空内容(且非
  // streaming)直接隐藏整行。详见 lib/assistantRunDirectives.js。
  const assistantRunDirectives = useMemo(
    () => buildAssistantRunDirectives(renderedItems, { deferLastFooter: busy }),
    [renderedItems, busy],
  );
  // 每轮回复末尾栏里的用量与模型(lib/turnUsage.js)。
  const turnUsageRounds = useMemo(() => sumTurnUsages(transcript.turnUsages), [transcript.turnUsages]);
  const turnUsages = useMemo(
    () => turnUsageByItemId(renderedItems, assistantRunDirectives, turnUsageRounds),
    [renderedItems, assistantRunDirectives, turnUsageRounds],
  );
  const itemsRef = useRef(renderedItems);
  const stickyRafRef = useRef(0);
  const conversationTurnRafRef = useRef(0);
  const conversationTurnsRef = useRef([]);
  const conversationTurnActivationRef = useRef(null);
  const searchJumpRetryRef = useRef({ frame: 0, timer: 0 });
  const [stickyUserContext, setStickyUserContext] = useState(null);
  const [activeConversationTurn, setActiveConversationTurn] = useState(-1);
  const {
    turns: preparedConversationTurns,
    loadTurn: loadConversationTurn,
    cancelTurnLoad: cancelConversationTurnLoad,
  } = useConversationTurns({
    sid, api, items: rawItems, itemsRef, busy, loadEarlier,
    loaded: transcriptLoadState === 'loaded',
    historyHasMore: transcript.historyHasMore === true,
  });
  const showConversationTurnScrubber = shouldShowConversationTurnScrubber(
    preparedConversationTurns,
  );
  const searchJumpOrdinal = useMemo(() => searchJumpOrdinalFromRef(ref), [ref]);
  const requestedSearchPosition = sessionJumpMessagePosition(ref);
  const searchTargetKey = `${sid}:${requestedSearchPosition ?? ''}:${searchJumpOrdinal ?? ''}`;
  const [resolvedSearchTarget, setResolvedSearchTarget] = useState(null);
  const searchJumpPosition = resolvedSearchTarget?.key === searchTargetKey
    ? resolvedSearchTarget.position : requestedSearchPosition;
  useEffect(() => {
    if (transcriptLoadState !== 'loaded' || (requestedSearchPosition === null && searchJumpOrdinal === null)) return undefined;
    let cancelled = false;
    loadEarlier(requestedSearchPosition !== null
      ? { messagePosition: requestedSearchPosition }
      : { messageOrdinal: searchJumpOrdinal }).then((position) => {
        if (!cancelled && position != null) setResolvedSearchTarget({ key: searchTargetKey, position: String(position) });
      });
    return () => { cancelled = true; };
  }, [transcriptLoadState, searchTargetKey, requestedSearchPosition, searchJumpOrdinal, loadEarlier]);

  const homeWorkspacePreferenceHash = homeWorkspaceSelection?.workspaceHash || '';
  const persistHomeWorkspaceHash = useCallback((hash = '') => {
    const workspaceHash = String(hash || '');
    setHomeWorkspaceSelection({ workspaceHash });
    writeDesktopHomeWorkspaceHash(workspaceHash).catch(() => {});
  }, [setHomeWorkspaceSelection]);

  const selectHomeWorkspace = useStableCallback((workspace) => {
    const selected = workspace?.noWorkspace ? noHomeWorkspaceOption() : workspace;
    setProjectDropdownOpen(false);
    // Navigation owns the workspace and its draft. In particular, a pending
    // file-leave guard must not change the dropdown ahead of the active ref.
    if (onHomeWorkspaceChange) return onHomeWorkspaceChange(selected);
    const workspaceHash = String(selected?.hash || '');
    setHomeWorkspaceHash(workspaceHash);
    persistHomeWorkspaceHash(workspaceHash);
  });

  const handleProjectCreated = useStableCallback(async (workspace) => {
    const option = normalizeWorkspaceOption(workspace, homeWorkspaces.length);
    if (!option?.hash || !option?.cwd) {
      throw new Error('项目已创建，但返回的工作区信息不完整');
    }
    setHomeWorkspaces((previous) => [
      option,
      ...previous.filter((item) => item.hash !== option.hash),
    ]);
    selectHomeWorkspace(option);
    notifySessionListChanged({
      reason: 'project-created',
      workspaceHash: option.hash,
    });
    const directoryName = workspace?.directory_name || option.name;
    toast({
      kind: 'ok',
      text: workspace?.sanitized
        ? `已创建项目：${directoryName}（目录名已自动转换）`
        : `已创建项目：${directoryName}`,
    });
  });

  const handleOpenExistingDirectory = useStableCallback(async () => {
    setProjectDropdownOpen(false);
    try {
      const workspace = await pickExistingWorkspace({ api });
      if (workspace == null) return;
      const option = normalizeWorkspaceOption(workspace, homeWorkspaces.length);
      if (!option?.hash || !option?.cwd) {
        throw new Error('打开的目录缺少工作区信息');
      }
      setHomeWorkspaces((previous) => [
        option,
        ...previous.filter((item) => item.hash !== option.hash),
      ]);
      selectHomeWorkspace(option);
      notifySessionListChanged({
        reason: 'workspace-opened',
        workspaceHash: option.hash,
      });
    } catch (error) {
      toast({ kind: 'err', text: `打开现有目录失败：${error?.message || ''}` });
    }
  });

  const selectedHomeWorkspace = useMemo(() => {
    return homeWorkspaceOptionForHash(homeWorkspaces, homeWorkspaceHash,
      ref?.homeWorkspaceExplicit ? fallbackWorkspaceOption(ref, health) : null);
  }, [homeWorkspaceHash, homeWorkspaces, ref, health]);

  const commandWorkspaceHash = useMemo(() => commandWorkspaceHashForInput({
    activeRef: ref,
    selectedHomeWorkspace,
    hasSession: !!sid,
  }), [ref, selectedHomeWorkspace, sid]);

  useEffect(() => {
    const expertId = String(ref?.expertId || ref?.expert_id || ref?.expert?.id || '');
    if (sid) {
      setSessionExpertId(expertId);
      setSessionExpertSnapshot(
        ref?.expert && typeof ref.expert === 'object' ? ref.expert : null,
      );
      if (pendingExpertRef.current?.expert?.id === expertId) {
        pendingExpertRef.current = null;
        setPendingExpert(null);
      }
      if (!pendingExpertRef.current
          && acceptedExpertSwitchRef.current?.expert?.id !== expertId) {
        acceptedExpertSwitchRef.current = null;
      }
      return;
    }
    setHomeExpertId(expertId);
  }, [ref?.expert, ref?.expert?.id, ref?.expertId, ref?.expert_id, sid]);

  useEffect(() => {
    setExpertPickerOpen(false);
    pendingExpertRef.current = null;
    setPendingExpert(null);
    latestExpertSwitchRequestRef.current = {
      sequence: latestExpertSwitchRequestRef.current.sequence + 1,
      expertId: '',
      settled: true,
    };
    acceptedExpertSwitchRef.current = null;
    expertSwitchQueueRef.current = Promise.resolve();
    setExpertSwitching(false);
    setExpertDetaching(false);
  }, [sid]);

  useEffect(() => {
    let alive = true;
    api.listExperts(commandWorkspaceHash || '__local__')
      .then((result) => { if (alive) setExperts(normalizeExperts(result)); })
      .catch(() => { if (alive) setExperts([]); });
    return () => { alive = false; };
  }, [api, commandWorkspaceHash]);
  const consoleCwd = useMemo(() => consoleCwdForContext({
    activeRef: ref,
    selectedHomeWorkspace,
    health,
  }), [health?.cwd, ref, selectedHomeWorkspace]);

  useEffect(() => {
    onCommandWorkspaceChange?.(commandWorkspaceHash);
  }, [commandWorkspaceHash, onCommandWorkspaceChange]);
  useEffect(() => {
    onConsoleCwdChange?.(consoleCwd);
  }, [consoleCwd, onConsoleCwdChange]);

  useEffect(() => { sidRef.current = sid; }, [sid]);
  useEffect(() => { draftSessionKeyRef.current = draftSessionKey; }, [draftSessionKey]);
  useEffect(() => {
    previewFileGuardRef.current.cancelPending();
  }, [workbenchOwner]);
  useEffect(() => () => previewFileGuardRef.current.cancelPending(), []);

  const releaseDeferredPastes = useCallback(() => {
    const group = deferredHistoryPasteRef.current;
    deferredHistoryPasteRef.current = null;
    if (!group) return;
    const ids = new Set(group.localIds);
    for (const id of ids) releaseComposerAttachmentFile(attachmentReservationsRef.current, id);
    composerAttachmentsRef.current = composerAttachmentsRef.current.filter((item) => !ids.has(item?.local_id));
    setComposerAttachments((items) => items.filter((item) => !ids.has(item?.local_id)));
  }, []);

  const handleComposerChange = useCallback((next, content = null) => {
    const normalized = normalizeComposerContent(content);
    if (composerDraftFingerprint(next, normalized) === composerDraftFingerprint(composerValueRef.current, composerContentRef.current)) return;
    const deferred = deferredHistoryPasteRef.current;
    if (deferred && !(normalized?.parts || []).some((part) => (
      part.type === 'attachment' && deferred.localIds.includes(part.key)
    ))) {
      // 翻到了别的历史条目(或块被删掉):释放暂存的 File,不再上传。
      releaseDeferredPastes();
    }
    const userEdit = composerDraftEditFingerprint(next, normalized)
      !== composerDraftEditFingerprint(composerValueRef.current, composerContentRef.current);
    if (userEdit) {
      draftEditVersionRef.current += 1;
      composerDirtyRef.current = true;
    }
    setComposerValue(next, normalized);
    const restored = composerContentAttachments(normalized, composerAttachmentsRef.current, { sessionId: sid });
    setComposerAttachments((current) => mergeComposerAttachmentResources(current, restored));
    if (!sid) {
      const snapshot = composerDraftSnapshot(next, normalized, composerAttachmentsRef.current);
      // 旧长文本折叠的文件块还没上传完:不写首页草稿,保留旧全文(上传完成的回填会再走这里)。
      if (!legacyFoldUploadPending(legacyFoldGuardRef.current, snapshot.composer_content)) {
        onHomeComposerDraftChange?.(homeDraftWorkspaceHash, snapshot, api);
      }
    }
  }, [api, homeDraftWorkspaceHash, onHomeComposerDraftChange, releaseDeferredPastes, setComposerValue, sid]);

  const restoreComposerDraft = useCallback((draft, targetSid = '') => {
    const storedContent = normalizeComposerContent(draft?.composer_content);
    const storedText = String(draft?.text || '');
    // 本版之前的旧草稿(没有 composer_content)与从旧消息 fork 回填的超长文本:以空
    // 编辑器恢复,正文整段走粘贴块分类(文件块立即上传)。否则几 MB 文本直接进 Slate 卡死。
    const foldLegacy = typeof handleLargeTextPasteRef.current === 'function'
      && legacyTextNeedsFold(storedText, storedContent);
    const content = foldLegacy ? null : storedContent;
    deferredHistoryPasteRef.current = null;
    legacyFoldGuardRef.current = null;
    const resources = composerContentAttachments(content, draft?.attachments || [], { sessionId: targetSid });
    for (const resource of composerAttachmentsRef.current) {
      if (resource?.preview_url?.startsWith('blob:')) URL.revokeObjectURL(resource.preview_url);
    }
    clearComposerAttachmentReservations(attachmentReservationsRef.current);
    for (const resource of resources) {
      if (resource.file) {
        reserveComposerAttachmentFiles(attachmentReservationsRef.current, [resource.file], () => resource.local_id);
        if (resource.kind === 'image' && typeof URL.createObjectURL === 'function') resource.preview_url = URL.createObjectURL(resource.file);
      }
    }
    setComposerAttachments(resources);
    composerAttachmentsRef.current = resources;
    setComposerValue(foldLegacy ? '' : storedText, content);
    // Commit the restoration identity with its value. A draft may match an
    // earlier local echo (including the empty draft) and still must replace it.
    setComposerDraftRevision((revision) => revision + 1);
    if (foldLegacy) handleLargeTextPasteRef.current(storedText, { legacyDraft: true });
  }, [setComposerValue]);

  const clearAttachmentReservations = useCallback(() => {
    clearComposerAttachmentReservations(attachmentReservationsRef.current);
  }, []);

  const reserveUniqueComposerFiles = useCallback((files) => {
    return reserveComposerAttachmentFiles(attachmentReservationsRef.current, files);
  }, []);

  const clearComposerExtras = useCallback(() => {
    clearAttachmentReservations();
    setComposerAttachments((items) => {
      for (const item of items) {
        if (item?.preview_url && item.preview_url.startsWith('blob:')) {
          URL.revokeObjectURL(item.preview_url);
        }
      }
      return [];
    });
    setComposerContexts([]);
    setSelectionAction(null);
    clearPreviewSelection();
  }, [clearAttachmentReservations]);

  const resetComposerContextSelections = useCallback(() => {
    clearComposerExtras();
    setComposerSwarmChoice(null);
  }, [clearComposerExtras]);

  // 首页建会话、分叉:新会话的模型和权限就是这边选定的(分叉由后台照抄原会话),切换的同一拍记到
  // 它名下,不然按钮要空一下等它自己的读回来。不知道的(空)就等读回来,不猜。
  const promoteWithComposerState = (next, model, permission) => {
    if (onSessionPromoted?.(next) !== true) return;
    if (model) setLoadedModel({ sid: next.sessionId, state: model });
    if (permission) setPermissionRead((previous) => ({ ...previous, sid: next.sessionId, mode: permission }));
  };

  const createHomeComposerSession = useStableCallback(async (text, {
    createOptions = null,
    firstUserMessageText = '',
    firstUserMessageContent = null,
    firstUserMessageAttachments = [],
    preserveExtras = false,
    title = '',
    // { token, worktree }:调用方持有 token,在首条消息发出后收尾。
    sessionStart = null,
  } = {}) => {
    if (homeSubmitting || reasoningSwitching) return null;
    const sourcePreviewContext = previewContextRef.current;
    if (!await previewLeaveRequestRef.current()) return null;
    const target = selectedHomeWorkspace || fallbackWorkspaceOption(ref, health);
    const targetHash = target?.hash || '';
    const targetNoWorkspace = !!target?.noWorkspace;
    void refreshWorkspaceGitInfo(api, target).catch(() => {});
    // 只带这次在首页读到或选定的权限;还没读到就不带,由后台用配置里的默认权限。拿显示着的值充数
    // 的话,刚从完全访问权限的会话回来就发送,新会话也会是完全访问权限。
    const homePermission = permissionRead.sid === '' ? permissionRead.mode : '';
    const baseOptions = withCreateSessionPreferences(
      createOptions || sessionCreateOptionsForText(text),
      { modelName: homeModelName, permissionMode: homePermission, reasoningEffort: homeReasoningEffort },
    );
    const expertOptions = homeExpertId ? { expert_id: homeExpertId, expertId: homeExpertId } : {};
    const options = targetNoWorkspace
      ? { ...baseOptions, ...expertOptions, no_workspace: true, noWorkspace: true }
      : { ...baseOptions, ...expertOptions };
    const createIn = (createOpts) => (isRealWorkspaceHash(targetHash)
      ? api.createWorkspaceSession(targetHash, createOpts)
      : api.createSession(createOpts));
    // 新建页已开过浏览器:用预留的 id 建会话,页面就直接归属新会话。id 已被占用
    // (极少见,比如上次建会话成功但响应丢了)时改由 daemon 生成,浏览器页面不跟过去。
    const draftBrowserOwner = !sid && !children ? draftBrowserSessionId : '';
    const create = draftBrowserOwner
      ? createIn({ ...options, session_id: draftBrowserOwner }).catch((error) => {
        if (error?.code !== 'SESSION_ID_EXISTS') throw error;
        return createIn(options);
      })
      : createIn(options);
    setHomeSubmitting(true);
    // 放在离开确认之后:确认弹窗开着的时候不计时,遮罩也不会去抢弹窗的焦点。
    if (sessionStart) {
      sessionStartMask.begin({ token: sessionStart.token, home: true, worktree: !!sessionStart.worktree });
    }
    try {
      const r = await create;
      const id = r && (r.session_id || r.id);
      if (!id) throw new Error('missing session id');
      const next = newSessionRefFrom(ref, id);
      if (targetNoWorkspace) {
        next.noWorkspace = true;
        next.workspaceHash = '';
        next.workspaceName = '';
        next.cwd = '';
      } else if (r.workspace_hash || isRealWorkspaceHash(targetHash)) {
        next.workspaceHash = r.workspace_hash || targetHash;
        next.workspaceName = target?.name || ref?.workspaceName;
        next.cwd = r.cwd || target?.cwd || ref?.cwd;
      }
      // workingCwd 与 workspace 归属无关,两个分支都要带上:no-workspace 会话
      // 首轮生成的文件就靠它才能预览。
      const nextWorkingCwd = r.working_cwd || r.cwd || target?.cwd || '';
      if (nextWorkingCwd) next.workingCwd = nextWorkingCwd;
      next.title = title || sessionTitleSeedForPayload({ text });
      if (homeExpertId) {
        const selectedExpert = experts.find((expert) => expert.id === homeExpertId) || ref?.expert || null;
        next.expertId = homeExpertId;
        next.expert_id = homeExpertId;
        if (selectedExpert) next.expert = selectedExpert;
      }
      if (preserveExtras) {
        preserveComposerExtrasOnSessionChangeRef.current = true;
        preserveComposerInputOnSessionChangeRef.current = true;
      }
      const pendingFirstUserMessage = createPendingNewSessionFirstUserMessage({
        sessionId: id,
        text: firstUserMessageText,
        composerContent: firstUserMessageContent,
        attachments: firstUserMessageAttachments,
      });
      if (pendingFirstUserMessage) {
        setPendingNewSessionFirstUserMessage(pendingFirstUserMessage);
      }
      const nextOwner = sessionWorkbench.ownerFor(next);
      if (health?.console?.available) await api.transferPtyOwner(workbenchOwner, nextOwner);
      const browserPagesFollow = !!draftBrowserOwner && id === draftBrowserOwner;
      sessionWorkbench.transfer(workbenchOwner, nextOwner, ({ draftBrowserSessionId: _draftBrowser, ...record }) => ({
        ...record,
        previews: sourcePreviewContext ? transferPreviewTabs(record.previews || {}, sourcePreviewContext, {
          ...sourcePreviewContext, sessionId: id,
        }, { browserPages: browserPagesFollow }) : {},
      }));
      if (draftBrowserOwner && !browserPagesFollow) {
        for (const page of agentBrowserPagesForSession(agentBrowserPageStoreSnapshot(), draftBrowserOwner)) {
          void closeAgentBrowserPage(page.pageId);
        }
      }
      // 与切到新会话同一拍记下归属,遮罩跟着进新会话,不重新计时。
      if (sessionStart) sessionStartMask.attachSession(sessionStart.token, id);
      promoteWithComposerState(next, homeExpertId ? null : selectedHomeModel
        && normalizeModelState({ ...selectedHomeModel, reasoning_effort: homeReasoningEffort }), homePermission);
      notifySessionListChanged({
        reason: 'session-created',
        sessionId: id,
        workspaceHash: targetNoWorkspace ? '' : (next.workspaceHash || ''),
        noWorkspace: targetNoWorkspace,
        session: {
          ...next,
          id,
          workspace_hash: targetNoWorkspace ? '' : (next.workspaceHash || ''),
          no_workspace: targetNoWorkspace,
        },
      });
      return { id, response: r, target };
    } finally {
      setHomeSubmitting(false);
    }
  });

  const stageMediaFiles = useStableCallback((reservedFiles) => {
    const stagedItems = [];
    for (const reserved of Array.from(reservedFiles || [])) {
      const { file, identity, localId } = reserved;
      if (!file || !identity || !localId) continue;
      const sourceReference = fileSourceReference(file);
      const kind = sourceReference
        ? 'file'
        : (String(file.type || '').startsWith('image/') ? 'image' : 'file');
      const previewUrl = kind === 'image' ? URL.createObjectURL(file) : '';
      const sourcePath = sourceReference?.sourcePath || fileSourcePath(file);
      const localItem = {
        file,
        local_id: localId,
        name: file.name || 'attachment',
        kind,
        mime_type: file.type || '',
        size_bytes: sourceReference?.sizeBytes ?? file.size ?? 0,
        preview_url: previewUrl,
        source_path: sourcePath,
        attachment_identity: identity,
        pending_upload: true,
        uploading: false,
      };
      stagedItems.push(localItem);
    }
    if (stagedItems.length > 0) {
      setComposerAttachments((items) => [...items, ...stagedItems]);
      composerAttachmentsRef.current = [...composerAttachmentsRef.current, ...stagedItems];
      const current = composerContentRef.current || composerContentFromText(composerValueRef.current);
      const next = appendComposerImageAttachments(current, stagedItems);
      if (composerContentSignature(next) !== composerContentSignature(current)) {
        handleComposerChange(composerValueRef.current, next);
      }
    }
    return stagedItems;
  });

  const persistMediaFilesToSession = useCallback(async (targetSid, reservedFiles) => {
    const persistOne = async (reserved) => {
      const { file, identity, localId } = reserved || {};
      if (!file || !identity || !localId) return null;
      // 粘贴的文本块:描述挂在 File 上(上传回填会整体替换资源,资源上的标记靠不住)。
      const paste = pastedTextFileMeta(file);
      const sourceReference = fileSourceReference(file);
      const sourcePath = sourceReference?.sourcePath || fileSourcePath(file);
      setComposerAttachments((items) => items.map((item) => (
        item.local_id === localId
          ? { ...item, pending_upload: false, uploading: true, upload_error: '', upload_deferred: false }
          : item
      )));
      try {
        const result = await uploadComposerAttachment(api, targetSid, file);
        const attachment = result?.attachment || {};
        if (!attachment.id) {
          throw new Error(tr('composerAttachment.missingId'));
        }
        const uploadedItem = {
          ...attachment,
          local_id: localId,
          source_path: attachment?.metadata?.source_path || sourcePath,
          attachment_identity: identity,
          pending_upload: false,
          uploading: false,
          upload_error: '',
        };
        setComposerAttachments((items) => items.map((item) => (
          item.local_id === localId
            ? { ...uploadedItem, preview_url: item.preview_url || '', ...(paste ? { paste } : {}) }
            : item
        )));
        if (sidRef.current === targetSid) {
          // Persist the completed identity even when navigation beats the debounce.
          const content = reconcileComposerContentAttachments(composerContentRef.current, [uploadedItem]);
          if (composerContentSignature(content) !== composerContentSignature(composerContentRef.current)) {
            composerDirtyRef.current = true;
            setComposerValue(composerValueRef.current, content);
          }
        } else {
          const targetKey = [...draftSaveQueueRef.current.keys()].find((key) => key.endsWith(`:${targetSid}`))
            || `session:${targetSid}`;
          const previous = draftSaveQueueRef.current.get(targetKey) || Promise.resolve();
          const save = previous.catch(() => null)
            .then(() => completeDetachedComposerUpload(api, targetSid, uploadedItem));
          draftSaveQueueRef.current.set(targetKey, save);
          try {
            await save;
          } finally {
            if (draftSaveQueueRef.current.get(targetKey) === save) draftSaveQueueRef.current.delete(targetKey);
          }
        }
        return uploadedItem;
      } catch (error) {
        setComposerAttachments((items) => items.map((item) => (
          item.local_id === localId
            ? {
                ...item,
                pending_upload: true,
                uploading: false,
                upload_error: error?.message || tr('composerAttachment.uploadFailed'),
              }
            : item
        )));
        throw error;
      }
    };

    // 粘贴的文本分段顺序上传,其它附件照旧并行:服务端单个上传请求的峰值内存约为
    // 正文的 4~5 倍(请求体、解析后的 JSON、解码字节、落盘拷贝),9 段 24 MiB 并发就是
    // 1 GB 级别。一段失败不影响后面的段,全部跑完再抛出第一个错误。结果保持原顺序。
    const list = Array.from(reservedFiles || []);
    const results = new Array(list.length).fill(null);
    const pasteIndexes = [];
    const otherIndexes = [];
    list.forEach((reserved, index) => (
      pastedTextFileMeta(reserved?.file) ? pasteIndexes : otherIndexes
    ).push(index));
    let pasteError = null;
    await Promise.all([
      Promise.all(otherIndexes.map(async (index) => { results[index] = await persistOne(list[index]); })),
      (async () => {
        for (const index of pasteIndexes) {
          try {
            results[index] = await persistOne(list[index]);
          } catch (error) {
            pasteError ||= error;
          }
        }
      })(),
    ]);
    if (pasteError) throw pasteError;
    return results.filter(Boolean);
  }, [api, setComposerValue]);

  const handleMediaFiles = useStableCallback((files) => {
    const reservedFiles = reserveUniqueComposerFiles(files);
    if (reservedFiles.length === 0) return;
    stageMediaFiles(reservedFiles);
    if (!sid) return;
    persistMediaFilesToSession(sid, reservedFiles)
      .catch((e) => {
        toast({ kind: 'err', text: '附件上传失败:' + (e?.message || '') });
      });
  });

  // ---- 粘贴的文本块(第 2 条反馈 f300) ----------------------------------------
  // 达到折叠阈值的粘贴不进 Slate:小的成为内联块({type:'pasted_text'}),大的
  // (UTF-8 >= 128 KiB,或内联合计 > 256 KiB)落成 text/plain 附件,composer 里是带
  // paste 描述的 attachment 部件。会话内上传为会话附件;首页(还没有会话)上传到
  // 工作区草稿附件区,刷新不丢,发送前经 materializeWorkspaceDraftPastes 复制成会话附件。

  // 文件块的暂存资源:与 stageMediaFiles 同形,另带 paste 描述(与 File 上登记的一致)。
  // replaceId 非空时替换该块(编辑 / 用剪贴板替换),否则追加在末尾。
  const stagePastedTextFiles = useStableCallback((reservedFiles, { deferUpload = false, replaceId = '' } = {}) => {
    const stagedItems = [];
    for (const reserved of Array.from(reservedFiles || [])) {
      const { file, identity, localId } = reserved || {};
      if (!file || !identity || !localId) continue;
      const paste = pastedTextFileMeta(file);
      stagedItems.push({
        file,
        local_id: localId,
        name: file.name || 'pasted-text.txt',
        kind: 'file',
        mime_type: 'text/plain',
        size_bytes: file.size ?? 0,
        preview_url: '',
        source_path: '',
        attachment_identity: identity,
        pending_upload: true,
        uploading: false,
        ...(paste ? { paste } : {}),
        ...(deferUpload ? { upload_deferred: true } : {}),
      });
    }
    if (stagedItems.length === 0) return stagedItems;
    setComposerAttachments((items) => [...items, ...stagedItems]);
    composerAttachmentsRef.current = [...composerAttachmentsRef.current, ...stagedItems];
    const current = composerContentRef.current || composerContentFromText(composerValueRef.current);
    const next = replaceId
      ? replacePasteBlock(current, replaceId, appendPasteFileAttachments(composerContentFromText(''), stagedItems).parts)
      : appendPasteFileAttachments(current, stagedItems);
    handleComposerChange(composerValueRef.current, next);
    return stagedItems;
  });

  // 首页粘贴的文件块上传到工作区草稿附件区(各段顺序上传)。完成时仍在同一个首页
  // scope 就直接回填 id + store;已经离开首页则经 App 的草稿 store 回填最新草稿
  // (reconcileHomeDraftUpload:块已删除 / 已发送时不写,不会复活)。
  const persistPastedTextToWorkspaceDraft = useStableCallback(async (hash, scope, reservedFiles) => {
    const uploaded = [];
    let firstError = null;
    for (const reserved of Array.from(reservedFiles || [])) {
      const { file, identity, localId } = reserved || {};
      if (!file || !localId) continue;
      const paste = pastedTextFileMeta(file);
      setComposerAttachments((items) => items.map((item) => (
        item.local_id === localId
          ? { ...item, pending_upload: false, uploading: true, upload_error: '', upload_deferred: false }
          : item
      )));
      try {
        const dataBase64 = await fileToBase64(file);
        const result = await api.uploadWorkspaceDraftAttachment(scope, {
          name: file.name || 'pasted-text.txt',
          mime_type: 'text/plain',
          data_base64: dataBase64,
          ...pastedTextUploadBody(paste),
        }, { timeoutMs: PASTED_TEXT_UPLOAD_TIMEOUT_MS });
        const attachment = result?.attachment || {};
        if (!attachment.id) throw new Error(tr('composerAttachment.missingId'));
        const uploadedItem = {
          ...attachment,
          local_id: localId,
          attachment_identity: identity,
          store: WORKSPACE_DRAFT_STORE,
          store_scope: scope,
          pending_upload: false,
          uploading: false,
          upload_error: '',
          ...(paste ? { paste } : {}),
        };
        uploaded.push(uploadedItem);
        if (!sidRef.current && homeDraftWorkspaceHashRef.current === hash) {
          composerAttachmentsRef.current = composerAttachmentsRef.current.map((item) => (
            item.local_id === localId ? uploadedItem : item
          ));
          setComposerAttachments((items) => items.map((item) => (item.local_id === localId ? uploadedItem : item)));
          const content = reconcileComposerContentAttachments(composerContentRef.current, [uploadedItem]);
          if (composerContentSignature(content) !== composerContentSignature(composerContentRef.current)) {
            handleComposerChange(composerValueRef.current, content);
          }
        } else {
          onHomeComposerDraftPatch?.(hash, (draft) => reconcileHomeDraftUpload(draft, uploadedItem, scope), api);
        }
      } catch (error) {
        firstError ||= error;
        setComposerAttachments((items) => items.map((item) => (
          item.local_id === localId
            ? {
                ...item,
                pending_upload: true,
                uploading: false,
                upload_error: error?.message || tr('composerAttachment.uploadFailed'),
              }
            : item
        )));
      }
    }
    if (firstError) throw firstError;
    return uploaded;
  });

  // 按当前目标上传粘贴的文件块:会话内 → 会话附件;首页 → 工作区草稿附件区;
  // AI 主题等临时首页(本来就不落盘)不上传,留给发送时的现有流程。
  const uploadPasteReservations = useStableCallback((reservedFiles) => {
    const targetSid = sidRef.current;
    let upload;
    if (targetSid) {
      upload = persistMediaFilesToSession(targetSid, reservedFiles);
    } else {
      const hash = homeDraftWorkspaceHashRef.current;
      const scope = homeDraftAttachmentScope(hash);
      if (!scope) return;
      upload = persistPastedTextToWorkspaceDraft(hash, scope, reservedFiles);
    }
    upload.catch((error) => {
      toast({ kind: 'err', text: '粘贴的文本上传失败:' + (error?.message || '') });
    });
  });

  // RichComposer 的 onLargeTextPaste:达到折叠阈值的文本到这里分类。返回 false 表示
  // 不折叠(照常进编辑器)。deferUpload:来自上箭头翻到的旧历史,文件块只在内存暂存、
  // 显示「待上传」,开始编辑或发送时才上传(commitDeferredPastes)。
  // legacyDraft:来自 restoreComposerDraft 的旧长文本折叠,落文件时登记 legacyFoldGuardRef,
  // 在块拿到 id 之前不覆盖服务端草稿里的旧全文。
  const handleLargeTextPaste = useStableCallback((text, { deferUpload = false, legacyDraft = false } = {}) => {
    const normalized = normalizePastedText(text);
    const current = composerContentRef.current || composerContentFromText(composerValueRef.current);
    const plan = planPastedTextInsertion(current, normalized);
    if (plan.kind === 'plain') return false;
    if (plan.kind === 'inline') {
      handleComposerChange(composerValueRef.current, appendPastedTextPart(current, plan.text));
      return true;
    }
    if (plan.notice) toast({ kind: 'info', text: largePasteNotice(plan) });
    const reservedFiles = reserveUniqueComposerFiles(pastedTextFilesForPlan(plan));
    if (reservedFiles.length === 0) return true;
    if (deferUpload) releaseDeferredPastes();
    // 必须在 stagePastedTextFiles 之前登记:暂存会同步触发 handleComposerChange(首页草稿写入)。
    if (legacyDraft) legacyFoldGuardRef.current = { localIds: reservedFiles.map((reserved) => reserved.localId) };
    stagePastedTextFiles(reservedFiles, { deferUpload });
    if (deferUpload) {
      deferredHistoryPasteRef.current = {
        reserved: reservedFiles,
        localIds: reservedFiles.map((reserved) => reserved.localId),
      };
      return true;
    }
    uploadPasteReservations(reservedFiles);
    return true;
  });
  handleLargeTextPasteRef.current = handleLargeTextPaste;

  // 用户在翻出来的旧历史条目上开始编辑(或直接发送):上传仍在输入框里的暂存块。
  const commitDeferredPastes = useStableCallback(() => {
    const group = deferredHistoryPasteRef.current;
    if (!group) return false;
    deferredHistoryPasteRef.current = null;
    const keys = new Set((normalizeComposerContent(composerContentRef.current)?.parts || [])
      .filter((part) => part.type === 'attachment').map((part) => part.key));
    const live = group.reserved.filter((reserved) => keys.has(reserved.localId));
    for (const reserved of group.reserved) {
      if (!keys.has(reserved.localId)) releaseComposerAttachmentFile(attachmentReservationsRef.current, reserved.localId);
    }
    if (live.length === 0) return false;
    const liveIds = new Set(live.map((reserved) => reserved.localId));
    setComposerAttachments((items) => items.map((item) => (
      liveIds.has(item?.local_id) ? { ...item, upload_deferred: false } : item
    )));
    uploadPasteReservations(live);
    return true;
  });

  // 对话框保存 / 用剪贴板替换:删掉原块后按同一套分类在原位置放入新内容(换 key;
  // 落文件则上传新附件、替换引用)。编辑后变短也保持为块 —— 用户是在编辑这个块。
  const replacePasteBlockText = useStableCallback((id, text) => {
    const current = composerContentRef.current;
    if (!current) return;
    const normalized = normalizePastedText(text);
    if (!normalized) {
      handleComposerChange(composerValueRef.current, removePastedTextPart(current, id));
      return;
    }
    const plan = planPastedTextInsertion(removePastedTextPart(current, id), normalized);
    if (plan.kind !== 'file') {
      handleComposerChange(composerValueRef.current, replacePastedTextPart(current, id, normalized));
      return;
    }
    if (plan.notice) toast({ kind: 'info', text: largePasteNotice(plan) });
    const reservedFiles = reserveUniqueComposerFiles(pastedTextFilesForPlan(plan));
    if (reservedFiles.length === 0) return;
    stagePastedTextFiles(reservedFiles, { replaceId: id });
    uploadPasteReservations(reservedFiles);
  });

  // 卡片「上传失败，点击重试」:取回保留的 File,按当前目标重新上传。
  const retryPasteUpload = useStableCallback((key) => {
    const reservedFiles = composerAttachmentFilesForLocalIds(attachmentReservationsRef.current, [key]);
    if (reservedFiles.length === 0) {
      toast({ kind: 'err', text: '粘贴的文本已失效，请删除后重新粘贴' });
      return;
    }
    uploadPasteReservations(reservedFiles);
  });

  // 排队消息编辑框里粘贴的大段文本:落文件时上传到当前会话,返回带 id 的附件部件。
  const uploadPastedTextForQueue = useStableCallback(async (plan) => {
    const targetSid = sidRef.current;
    if (!targetSid) throw new Error(tr('composerAttachment.uploadFailed'));
    const parts = [];
    // 顺序上传,理由同 persistMediaFilesToSession。
    for (const file of pastedTextFilesForPlan(plan)) {
      const paste = pastedTextFileMeta(file);
      const dataBase64 = await fileToBase64(file);
      const result = await api.uploadSessionAttachment(targetSid, {
        name: file.name,
        mime_type: 'text/plain',
        data_base64: dataBase64,
        ...pastedTextUploadBody(paste),
      }, { timeoutMs: PASTED_TEXT_UPLOAD_TIMEOUT_MS });
      const attachment = result?.attachment || {};
      if (!attachment.id) throw new Error(tr('composerAttachment.missingId'));
      parts.push({
        type: 'attachment',
        key: String(attachment.id),
        id: String(attachment.id),
        name: String(attachment.name || file.name),
        kind: 'file',
        mime_type: 'text/plain',
        ...(paste ? { paste } : {}),
      });
    }
    return parts;
  });

  // 首页草稿附件 → 会话附件的唯一导入点(sendInputOrBuiltin 开头与 /turn 的
  // interruptTurn 之前)。导入用部件上记下的 store_scope,不能靠发送那一刻的首页
  // workspace 推断(两者可以不同)。仍停在目标会话时把新 id 回填进输入框,发送失败
  // 后重试不再重复导入。
  const materializeWorkspaceDraftPastes = useCallback(async (targetSid, payload) => {
    const refs = workspaceDraftPasteRefs(payload);
    if (refs.length === 0) return payload;
    const parts = normalizeComposerContent(payload?.composer_content)?.parts || [];
    const imported = [];
    for (const ref of refs) {
      let result;
      try {
        result = await api.importWorkspaceDraftAttachment(targetSid, { workspace: ref.workspace, id: ref.id });
      } catch (error) {
        if (error?.status === 404) throw new Error('粘贴的文本已失效，请删除后重新粘贴');
        throw error;
      }
      const attachment = result?.attachment;
      if (!attachment?.id) throw new Error(tr('composerAttachment.missingId'));
      const key = parts.find((part) => part.type === 'attachment' && part.id === ref.id)?.key || '';
      imported.push({ id: ref.id, key, attachment });
    }
    if (sidRef.current === targetSid) {
      const uploadedItems = imported.map(({ key, attachment }) => ({
        ...attachment,
        local_id: key || attachment.id,
        pending_upload: false,
        uploading: false,
        upload_error: '',
      }));
      const byKey = new Map(uploadedItems.map((item) => [item.local_id, item]));
      const replaceResource = (item) => {
        const next = byKey.get(item?.local_id);
        return next ? { ...next, ...(item.paste ? { paste: item.paste } : {}) } : item;
      };
      composerAttachmentsRef.current = composerAttachmentsRef.current.map(replaceResource);
      setComposerAttachments((items) => items.map(replaceResource));
      const content = reconcileComposerContentAttachments(composerContentRef.current, uploadedItems);
      if (composerContentSignature(content) !== composerContentSignature(composerContentRef.current)) {
        composerDirtyRef.current = true;
        setComposerValue(composerValueRef.current, content);
      }
    }
    return payloadWithImportedPastes(payload, imported);
  }, [api, setComposerValue]);

  const removeComposerAttachment = useStableCallback((key) => {
    const next = removeComposerAttachmentReference(composerContentRef.current, key);
    handleComposerChange(composerValueRef.current, next);
  });

  const removeComposerContext = useCallback((key) => {
    setComposerContexts((items) => items.filter((item) => (item.local_id || item.id || item.type) !== key));
  }, []);

  const addBrowserContext = useCallback((context) => {
    // 面板窗口里没有输入框:加到主窗口的输入框上。
    if (panelWindowRoleRef.current === 'panel') return panelWindowRef.current.sendIntent('addBrowserContext', [context]);
    const localId = context?.local_id || context?.id || `browser-${Date.now()}`;
    const normalized = normalizeComposerContext({
      ...context,
      type: 'browser',
      id: context?.id || localId,
    });
    if (!normalized?.content) return false;
    const nextContext = {
      ...normalized,
      local_id: localId,
      id: normalized.id || localId,
    };
    setComposerContexts((items) => [
      ...items.filter((item) => (item.local_id || item.id) !== localId),
      nextContext,
    ]);
    requestAnimationFrame(() => inputRef.current?.focus());
    return true;
  }, []);

  const pinSelectionContext = useCallback((context) => {
    if (context?.type !== 'selection') return false;
    if (panelWindowRoleRef.current === 'panel') {
      if (!panelWindowRef.current.sendIntent('pinSelectionContext', [context])) return false;
      setSelectionAction(null);
      clearPreviewSelection();
      return true;
    }
    const localId = context?.local_id || context?.id || nextSelectionContextId();
    const normalized = normalizeComposerContext({
      ...context,
      local_id: localId,
      id: context?.id || localId,
    });
    if (!normalized) return false;
    const pinned = {
      ...normalized,
      local_id: localId,
      id: normalized.id || localId,
    };
    setComposerContexts((items) => upsertSelectionContext(items, pinned));
    setSelectionAction(null);
    clearPreviewSelection();
    requestAnimationFrame(() => inputRef.current?.focus());
    return true;
  }, []);

  const pinSelectionAnnotation = useCallback((context, text) => {
    const annotation = createSelectionAnnotation({ text }); // 没写文字就是单纯引用
    return pinSelectionContext(annotation
      ? { ...context, annotations: mergeSelectionAnnotations(context?.annotations, annotation) } : context);
  }, [pinSelectionContext]);

  const dismissSelectionAction = useCallback(({ preserveSelection = false } = {}) => {
    setSelectionAction(null);
    if (!preserveSelection) clearPreviewSelection();
  }, []);

  const selectionActionsOpen = selectionAction?.mode === 'actions';
  useEffect(() => {
    let raf = 0;
    let pendingActionTrigger = null;
    let pendingSelectionTarget = null;
    const updateSelectionAction = () => {
      raf = 0;
      const actionTrigger = pendingActionTrigger;
      const selectionTarget = pendingSelectionTarget || document.activeElement;
      pendingActionTrigger = null;
      pendingSelectionTarget = null;
      const next = selectionContextFromWindowSelection({ target: selectionTarget });
      const isEditablePreviewText = selectionTarget?.matches?.(
        '[data-ace-editable-preview-text="true"]',
      );
      const rangeRect = next
        ? (isEditablePreviewText
            ? selectionTargetViewportRect(selectionTarget)
            : selectionRangeViewportRect() || selectionTargetViewportRect(selectionTarget))
        : null;
      const actionRect = actionTrigger?.rect || rangeRect;
      if (!next || !rangeRect) {
        // 表格里选的是单元格,浏览器自己没有选区。
        setSelectionAction((prev) => (prev?.mode === 'annotation' || prev?.cells ? prev : null));
        return;
      }
      const fingerprint = selectionContextFingerprint(next);
      setSelectionAction((prev) => {
        if (actionTrigger && actionRect) {
          return {
            key: fingerprint,
            context: next,
            rect: actionRect,
            anchor: actionTrigger.anchor || 'selection',
            mode: 'actions',
          };
        }
        if (prev?.key === fingerprint) return prev;
        return prev?.mode === 'annotation' ? prev : null;
      });
    };
    const scheduleActionUpdate = (actionTrigger, selectionTarget) => {
      if (pendingActionTrigger && !actionTrigger) return;
      pendingActionTrigger = actionTrigger;
      pendingSelectionTarget = selectionTarget;
      if (raf) cancelAnimationFrame(raf);
      raf = requestAnimationFrame(updateSelectionAction);
    };
    const handleSelectionChange = () => scheduleActionUpdate(null, document.activeElement);
    const handleMouseUp = (event) => {
      if (event.button !== 0) return;
      const target = event.target?.nodeType === Node.ELEMENT_NODE
        ? event.target
        : event.target?.parentElement;
      if (!target?.closest?.(SELECTION_PREVIEW_SELECTOR) || target.closest('[data-ace-own-selection]')) return;
      scheduleActionUpdate({
        anchor: 'pointer',
        rect: selectionPointerViewportRect(event),
      }, target);
    };
    const handleKeyUp = (event) => {
      const target = event.target?.nodeType === Node.ELEMENT_NODE
        ? event.target
        : event.target?.parentElement;
      if (!event.shiftKey || !target?.closest?.(SELECTION_PREVIEW_SELECTOR) || target.closest('[data-ace-own-selection]')) return;
      scheduleActionUpdate({
        anchor: 'selection',
        rect: null,
      }, target);
    };
    const handleSelect = (event) => scheduleActionUpdate(null, event.target);

    if (selectionActionsOpen) {
      document.addEventListener('selectionchange', handleSelectionChange);
      document.addEventListener('select', handleSelect, true);
    }
    document.addEventListener('mouseup', handleMouseUp, true);
    document.addEventListener('keyup', handleKeyUp, true);
    return () => {
      if (raf) cancelAnimationFrame(raf);
      document.removeEventListener('selectionchange', handleSelectionChange);
      document.removeEventListener('select', handleSelect, true);
      document.removeEventListener('mouseup', handleMouseUp, true);
      document.removeEventListener('keyup', handleKeyUp, true);
    };
  }, [selectionActionsOpen]);

  const sentSelectionContexts = useMemo(
    () => selectionContextsFromTranscriptItems(rawItems),
    [rawItems],
  );

  // 输入框在主窗口里。面板拉出去后,由主窗口把还没发出的引用交给面板窗口画编号,原文只用来归组,不带整段引用。
  const [pinnedSelections, setPinnedSelections] = useWorkbenchState(workbenchOwner, 'pinnedSelections', NO_PINNED_SELECTIONS);
  useEffect(() => {
    if (panelWindowRole === 'panel') return;
    const pinned = panelWindowRole === 'host' ? composerContexts.filter((context) => context.type === 'selection') : [];
    setPinnedSelections((current) => (pinned.length || current.length
      ? pinned.map(({ type, id, selected_text: text, source, annotations }) => ({ type, id, selected_text: text, source, annotations })) : current));
  }, [composerContexts, panelWindowRole, setPinnedSelections]);

  const previewSelectionContexts = useMemo(
    () => [...sentSelectionContexts, ...(panelWindowRole === 'panel' ? pinnedSelections : composerContexts)],
    [composerContexts, panelWindowRole, pinnedSelections, sentSelectionContexts],
  );

  const selectionAnnotationPresentations = useMemo(
    () => selectionAnnotationPresentationMap(previewSelectionContexts),
    [previewSelectionContexts],
  );

  const composerInputProps = useMemo(() => ({
    attachments: composerAttachments,
    composerContent,
    contexts: composerContexts,
    annotationPresentations: selectionAnnotationPresentations,
    onMediaFiles: handleMediaFiles,
    onRemoveAttachment: removeComposerAttachment,
    onRemoveContext: removeComposerContext,
    onLargeTextPaste: handleLargeTextPaste,
    onReplacePasteBlock: replacePasteBlockText,
    onRetryPasteUpload: retryPasteUpload,
    onCommitDeferredPastes: commitDeferredPastes,
    attachmentTextLoader: api.readAttachmentText,
    swarmMode: composerSwarmMode,
    onSwarmModeChange: changeComposerSwarmMode,
  }), [
    api,
    commitDeferredPastes,
    composerAttachments,
    composerContent,
    composerContexts,
    composerSwarmMode,
    changeComposerSwarmMode,
    handleLargeTextPaste,
    handleMediaFiles,
    removeComposerAttachment,
    removeComposerContext,
    replacePasteBlockText,
    retryPasteUpload,
    selectionAnnotationPresentations,
  ]);

  useEffect(() => {
    if (preserveComposerExtrasOnSessionChangeRef.current) {
      preserveComposerExtrasOnSessionChangeRef.current = false;
      return;
    }
    resetComposerContextSelections();
  }, [draftSessionKey, resetComposerContextSelections]);

  const persistDraftValue = useCallback((targetSid, targetWorkspaceHash, targetKey, text, content = null) => {
    if (!targetSid || !targetKey) return Promise.resolve(null);
    const normalized = normalizeComposerContent(content);
    const fingerprint = composerDraftFingerprint(text, normalized);
    const previous = Promise.all([...draftSaveQueueRef.current.entries()]
      .filter(([key]) => key === targetKey || key.endsWith(`:${targetSid}`))
      .map(([, save]) => save.catch(() => null)));
    const save = previous.catch(() => null)
      .then(() => api.setSessionDraft(targetSid, text, targetWorkspaceHash, normalized))
      .then((result) => {
        if (draftSessionKeyRef.current === targetKey) {
          draftLastSavedRef.current = { key: targetKey, text, fingerprint };
          if (composerDraftFingerprint(composerValueRef.current, composerContentRef.current) === fingerprint) {
            composerDirtyRef.current = false;
          }
        }
        return result;
      })
      .catch(() => null);
    draftSaveQueueRef.current.set(targetKey, save);
    void save.finally(() => {
      if (draftSaveQueueRef.current.get(targetKey) === save) draftSaveQueueRef.current.delete(targetKey);
    });
    return save;
  }, [api]);

  const clearCurrentSessionDraft = useCallback(({ expectedText = null, expectedContent = undefined } = {}) => {
    const targetSid = sid;
    const targetWorkspaceHash = draftWorkspaceHash;
    const targetKey = draftSessionKey;
    if (!targetSid || !targetKey) return false;
    if (draftSessionKeyRef.current !== targetKey) return false;
    // 提交期间编辑区不再只读,所以一次发送的回执可能晚于用户写下的下一条。
    // expectedText 对不上就整条放弃清理,让草稿保存 effect 接着管新内容。
    if (expectedText !== null && composerValueRef.current !== expectedText) return false;
    if (expectedContent !== undefined && composerDraftEditFingerprint('', composerContentRef.current) !== composerDraftEditFingerprint('', expectedContent)) return false;
    if (draftSessionKeyRef.current === targetKey) {
      draftEditVersionRef.current += 1;
      setComposerValue('');
    }
    void persistDraftValue(targetSid, targetWorkspaceHash, targetKey, '');
    return true;
  }, [draftSessionKey, draftWorkspaceHash, persistDraftValue, setComposerValue, sid]);

  useEffect(() => {
    let cancelled = false;
    const targetSid = sid;
    const targetWorkspaceHash = draftWorkspaceHash;
    const targetKey = draftSessionKey;
    const editVersionAtLoad = draftEditVersionRef.current;
    const preserveComposerInput = preserveComposerInputOnSessionChangeRef.current;
    preserveComposerInputOnSessionChangeRef.current = false;
    const forkDraft = pendingForkComposerRef.current;
    pendingForkComposerRef.current = null;
    setDraftReadyKey('');
    setDraftLoadFailedKey('');
    if (!preserveComposerInput) setComposerSubmitting(false);

    if (!targetSid || !targetKey) {
      const loading = onHomeComposerDraftLoad?.(homeDraftWorkspaceHash, api);
      const initial = loading?.draft ?? homeComposerDraft(homeComposerDrafts, homeDraftWorkspaceHash);
      composerDirtyRef.current = !!initial.text;
      restoreComposerDraft(initial);
      if (loading) {
        void loading.ready.then((draft) => {
          if (cancelled || draftEditVersionRef.current !== editVersionAtLoad) return;
          composerDirtyRef.current = !!draft.text;
          restoreComposerDraft(draft);
        });
      }
      draftLastSavedRef.current = { key: '', text: '' };
      return () => { cancelled = true; };
    }

    if (forkDraft?.key === targetKey) {
      composerDirtyRef.current = true;
      draftEditVersionRef.current += 1;
      restoreComposerDraft(forkDraft, targetSid);
      draftLastSavedRef.current = { key: targetKey, text: '' };
      setDraftReadyKey(targetKey);
      return () => { cancelled = true; };
    }

    if (preserveComposerInput) {
      composerDirtyRef.current = !!composerValueRef.current;
      draftLastSavedRef.current = { key: targetKey, text: '' };
      setDraftReadyKey(targetKey);
      return () => { cancelled = true; };
    }

    composerDirtyRef.current = false;
    restoreComposerDraft({ text: '' }, targetSid);
    Promise.all([...draftSaveQueueRef.current.entries()]
      .filter(([key]) => key.endsWith(`:${targetSid}`)).map(([, save]) => save.catch(() => null)))
      .then(() => api.getSessionDraft(targetSid, targetWorkspaceHash))
      .then((result) => {
        if (cancelled || draftSessionKeyRef.current !== targetKey) return;
        const text = typeof result?.text === 'string' ? result.text : '';
        draftLastSavedRef.current = { key: targetKey, text, fingerprint: composerDraftFingerprint(text, result?.composer_content) };
        if (draftEditVersionRef.current === editVersionAtLoad) {
          restoreComposerDraft({ ...result, text }, targetSid);
        }
        setDraftReadyKey(targetKey);
      })
      .catch(() => {
        if (cancelled || draftSessionKeyRef.current !== targetKey) return;
        setDraftLoadFailedKey(targetKey);
        draftLastSavedRef.current = { key: targetKey, text: '' };
        setDraftReadyKey(targetKey);
      });

    return () => { cancelled = true; };
  // Home edits update App's draft store without triggering restoration again.
  // Only session/workspace changes should reset or load the scoped draft.
  }, [api, draftSessionKey, draftWorkspaceHash, homeDraftWorkspaceHash, onHomeComposerDraftLoad, restoreComposerDraft, sid]);

  useEffect(() => {
    if (!acceptedHomeSubmission || acceptedHomeSubmission.sessionId !== sid
      || draftReadyKey !== draftSessionKey) return;
    // A fast first-send receipt can precede React's session promotion. Wait for
    // the destination draft, then clear only the text/references we submitted.
    const cleared = clearCurrentSessionDraft({
      expectedText: acceptedHomeSubmission.text,
      expectedContent: acceptedHomeSubmission.content,
    });
    if (cleared && acceptedHomeSubmission.clearExtras) clearComposerExtras();
    setAcceptedHomeSubmission((current) => current === acceptedHomeSubmission ? null : current);
  }, [acceptedHomeSubmission, clearComposerExtras, clearCurrentSessionDraft, draftReadyKey, draftSessionKey, sid]);

  useEffect(() => {
    const targetSid = sid;
    const targetWorkspaceHash = draftWorkspaceHash;
    const targetKey = draftSessionKey;
    return () => {
      if (!targetSid || !targetKey || !composerDirtyRef.current) return;
      const content = reconcileComposerContentAttachments(composerContentRef.current, composerAttachmentsRef.current);
      // 旧长文本折叠的文件块还没上传完就离开:保留服务端草稿里的旧全文,下次打开重新折叠。
      if (legacyFoldUploadPending(legacyFoldGuardRef.current, content)) return;
      void persistDraftValue(targetSid, targetWorkspaceHash, targetKey, composerValueRef.current, content);
    };
  }, [draftSessionKey, draftWorkspaceHash, persistDraftValue, sid]);

  useEffect(() => {
    if (!sid || !draftSessionKey || draftReadyKey !== draftSessionKey) return undefined;
    const content = reconcileComposerContentAttachments(composerContent, composerAttachments);
    // 旧长文本折叠的文件块还没拿到 id:不保存,服务端草稿里的旧全文是唯一持久副本。上传
    // 完成回填资源后 composerAttachments 变化,本 effect 重跑再保存。
    if (legacyFoldUploadPending(legacyFoldGuardRef.current, content)) return undefined;
    if (draftLastSavedRef.current.key === draftSessionKey &&
        draftLastSavedRef.current.fingerprint === composerDraftFingerprint(composerValue, content)) {
      return undefined;
    }

    const targetSid = sid;
    const targetWorkspaceHash = draftWorkspaceHash;
    const targetKey = draftSessionKey;
    const text = composerValue;
    const timer = setTimeout(() => {
      void persistDraftValue(targetSid, targetWorkspaceHash, targetKey, text, content);
    }, 350);
    return () => clearTimeout(timer);
  }, [composerValue, composerContent, composerAttachments, draftReadyKey, draftSessionKey, draftWorkspaceHash, persistDraftValue, sid]);

  useEffect(() => {
    if (sid) return;
    // Retry discovery on home entry even if startup discovery failed. Profile
    // update notifications only reload local state and must not retrigger this.
    void requestSavedModelReasoningSync(api);
  }, [api, sid]);

  useEffect(() => {
    let cancelled = false;
    modelReadRevision.current += 1;
    setPendingModel(null);
    setModelSwitching(false);
    setReasoningSwitching(false);
    reasoningRequestRef.current += 1;
    setModelRefreshing(false);
    setModelListLoaded(false);

    // Account changes advance modelProfileRevision. Capture that login's
    // completion callback, without re-fetching on every status/balance poll.
    const modelsLoaded = desktopAccount?.modelsLoaded;
    const list = api.listModels(true)
      .then(raw => Array.isArray(raw) ? normalizeModelOptions(raw) : null)
      .catch(() => null);
    const fallback = sid ? sessionRefModelState(ref) : null;
    // A read-only or removed session may only have its saved model metadata.
    // Its 404 must not lock the whole desktop out of a valid account.
    const selection = (sid
      ? sessionModelPrefetch.take(ref) || api.getSessionModel(sid, ref?.workspaceHash || '')
      : api.getDefaultModel())
      .catch(error => error?.status === 404 ? fallback : null);
    const accountId = desktopAccount?.account?.id ?? null;
    const availableOptions = options => options || retainedModelOptions(modelOptionsRef.current, accountId);
    const applyOptions = options => {
      if (cancelled) return;
      setModelOptions(availableOptions(options));
      setModelListLoaded(true);
    };
    if (sid) {
      // An existing conversation can display its model independently of the list.
      list.then(applyOptions);
      selection.then(selected => {
        if (cancelled) return;
        setModelState(normalizeModelState(selected || fallback));
      });
    }

    Promise.all([list, selection]).then(([options, selected]) => {
      if (cancelled) return;
      if (!sid) {
        applyOptions(options);
        const defaultName = selected?.name || selected?.default_model_name || '';
        const rememberedName = selected?.last_selected_model || '';
        const available = availableOptions(options);
        setHomeModelName(previous => resolveHomeModelName(available, defaultName, previous, rememberedName));
      }
      modelsLoaded?.(selected && typeof selected === 'object' && !Array.isArray(selected) ? options : null);
    });

    return () => { cancelled = true; };
  }, [api, modelProfileRevision, ref?.context_window, ref?.deleted, ref?.model, ref?.modelDeleted, ref?.model_deleted, ref?.model_name, ref?.model_preset, ref?.provider, ref?.workspaceHash, sid]);

  const refreshSessionModels = useStableCallback(async () => {
    if (modelRefreshing || reasoningSwitching) return;
    const targetSid = sid;
    const revision = modelReadRevision.current;
    setModelRefreshing(true);
    void requestSavedModelReasoningSync(api);
    try {
      const requests = targetSid
        ? [api.listModels(true), api.reloadSessionModel(targetSid)]
        : [api.listModels(true), api.getDefaultModel(), api.getDefaultPermissionMode()];
      const [modelsResult, stateResult, permissionResult] = await Promise.allSettled(requests);
      if (revision !== modelReadRevision.current) return;
      if (targetSid && sidRef.current !== targetSid) return;
      const nextOptions = modelsResult.status === 'fulfilled'
        ? normalizeModelOptions(modelsResult.value)
        : modelOptions;
      if (modelsResult.status === 'fulfilled') {
        setModelOptions(nextOptions);
        setModelListLoaded(true);
      }
      if (targetSid && stateResult.status === 'fulfilled') {
        setModelState(normalizeModelState(stateResult.value?.model_state));
      } else if (!targetSid) {
        const defaultName = stateResult.status === 'fulfilled'
          ? (stateResult.value?.name || stateResult.value?.default_model_name || '')
          : '';
        const rememberedName = stateResult.status === 'fulfilled'
          ? (stateResult.value?.last_selected_model || '')
          : '';
        setHomeModelName(previous => resolveHomeModelName(nextOptions, defaultName, previous, rememberedName));
        if (permissionResult?.status === 'fulfilled') {
          recordPermissionMode('', normalizePermissionMode(permissionResult.value?.mode));
        }
      }
      if (targetSid && stateResult.status === 'fulfilled') {
        toast(sessionModelReloadFeedback(
          stateResult.value?.outcome,
          stateResult.value?.warning,
        ));
      } else if (targetSid) {
        toast({ kind: 'err', text: '模型配置刷新失败:' + (stateResult.reason?.message || '') });
      } else if (modelsResult.status === 'fulfilled') {
        toast({ kind: 'ok', text: '模型列表已刷新' });
      } else {
        toast({ kind: 'err', text: '模型列表刷新失败:' + (modelsResult.reason?.message || '') });
      }
    } finally {
      if (revision === modelReadRevision.current) setModelRefreshing(false);
    }
  });

  useEffect(() => {
    let cancelled = false;
    setPermissionSwitching(false);
    // 读取期间用户自己改过权限的,以改的为准。
    const revision = permissionRevision.current;
    const record = (state) => {
      if (!cancelled && revision === permissionRevision.current) {
        recordPermissionMode(sid, normalizePermissionMode(state?.mode));
      }
    };
    if (!sid) {
      // 重新读回来之前,之前在首页读到的不再作数(建会话不带它),只当作上次的值显示。
      setPermissionRead((previous) => (previous.sid === '' ? { ...previous, sid: null } : previous));
      api.getDefaultPermissionMode().then(record).catch(() => {});
      return () => { cancelled = true; };
    }
    // 恢复完成(sessionRuntimeUnavailable 翻回 false)后再读一次:此时以运行时
    // 内存里的权限为准。只在选中时读一次,恢复前的磁盘读失败就会一直显示默认权限。
    const permissionWorkspaceHash = isRealWorkspaceHash(ref?.workspaceHash)
      && !(ref?.noWorkspace || ref?.no_workspace)
      ? ref.workspaceHash
      : '';
    // 读失败时不下结论,继续显示记录或导航目标里带的。
    api.getSessionPermissionMode(sid, permissionWorkspaceHash).then(record).catch(() => {});
    return () => { cancelled = true; };
    // settingsOpen:设置页里能改默认权限和当前会话的权限,关掉设置后要重新读。
  }, [api, recordPermissionMode, ref?.noWorkspace, ref?.no_workspace, ref?.workspaceHash, permissionReload, sessionRuntimeUnavailable, settingsOpen, sid]);

  // 只接受 producer:值形式允许调用方传入一份过期快照,正是这里要根除的写法。
  const updateQueueState = useCallback((producer) => queueStore.commit(producer), [queueStore]);

  const measureStickyContext = useCallback((rowMetrics = null) => {
    const el = scrollRef.current;
    if (!el) {
      setStickyUserContext(null);
      return;
    }
    const nextContext = findStickyUserContext({
      items: itemsRef.current,
      rowMetrics: Array.isArray(rowMetrics) ? rowMetrics : collectRowMetrics(el),
      scrollTop: el.scrollTop,
      clientHeight: el.clientHeight,
      scrollHeight: el.scrollHeight,
    });
    setStickyUserContext((prev) => (
      sameStickyUserContext(prev, nextContext) ? prev : nextContext
    ));
  }, []);

  const scheduleStickyMeasure = useCallback(() => {
    if (stickyRafRef.current) cancelAnimationFrame(stickyRafRef.current);
    stickyRafRef.current = requestAnimationFrame(() => {
      stickyRafRef.current = 0;
      measureStickyContext();
    });
  }, [measureStickyContext]);

  const measureConversationTurn = useStableCallback((rowMetrics = null) => {
    const el = scrollRef.current;
    const turnsForRail = conversationTurnsRef.current;
    if (!el || turnsForRail.length === 0) {
      conversationTurnActivationRef.current = null;
      setActiveConversationTurn(-1);
      return;
    }
    const activation = conversationTurnActivationRef.current;
    const activatedIndex = activation?.sid === sid
      ? resolveActivatedConversationTurnIndex(
        turnsForRail,
        activation,
        el.scrollTop,
      )
      : -1;
    if (activatedIndex >= 0) {
      setActiveConversationTurn((previous) => (
        previous === activatedIndex ? previous : activatedIndex
      ));
      return;
    }
    conversationTurnActivationRef.current = null;
    const nextIndex = resolveActiveConversationTurnIndex(
      turnsForRail,
      Array.isArray(rowMetrics) ? rowMetrics : collectRowMetrics(el),
      el.scrollTop,
    );
    setActiveConversationTurn((previous) => (
      previous === nextIndex ? previous : nextIndex
    ));
  });

  const scheduleTranscriptMeasures = useStableCallback(() => {
    if (stickyRafRef.current) {
      cancelAnimationFrame(stickyRafRef.current);
      stickyRafRef.current = 0;
    }
    if (conversationTurnRafRef.current) {
      cancelAnimationFrame(conversationTurnRafRef.current);
    }
    conversationTurnRafRef.current = requestAnimationFrame(() => {
      conversationTurnRafRef.current = 0;
      const el = scrollRef.current;
      const rowMetrics = collectRowMetrics(el);
      setShowScrollToBottom(shouldShowChatScrollToBottom(el));
      measureStickyContext(rowMetrics);
      measureConversationTurn(rowMetrics);
    });
  });

  const setTailFollowFromAction = useCallback((action) => {
    const previous = tailFollowStateRef.current;
    const next = nextChatTailFollowState(previous, action);
    tailFollowStateRef.current = next;
    // 用户回到底部(滚回尾部 / 跳到底部 / 新回合)后,之前主动展开的窗口
    // 不再保留,跟随时恢复封顶。
    if (next === CHAT_TAIL_FOLLOW_STATE.FOLLOWING
      && (previous !== next || action?.type === 'jump_to_tail' || action?.type === 'new_turn')) {
      setTranscriptWindow((current) => (current.pinned ? { ...current, pinned: false } : current));
    }
  }, []);

  const cancelTailFollowScroll = useCallback(() => {
    const pending = tailFollowScrollRafRef.current || {};
    if (pending.first) cancelAnimationFrame(pending.first);
    if (pending.second) cancelAnimationFrame(pending.second);
    tailFollowScrollRafRef.current = { first: 0, second: 0 };
  }, []);

  const cancelActivityExpansionAnchor = useCallback(() => {
    const anchor = activityExpansionAnchorRef.current;
    if (!anchor) return;
    if (anchor.firstFrame) cancelAnimationFrame(anchor.firstFrame);
    if (anchor.secondFrame) cancelAnimationFrame(anchor.secondFrame);
    activityExpansionAnchorRef.current = null;
  }, []);

  const preserveActivityExpansionAnchor = useCallback(() => {
    const anchor = activityExpansionAnchorRef.current;
    const container = scrollRef.current;
    const titleElement = anchor?.element;
    if (
      !anchor
      || !container
      || !titleElement
      || titleElement.isConnected === false
      || !container.contains(titleElement)
    ) {
      if (anchor) cancelActivityExpansionAnchor();
      return false;
    }

    const containerRect = container.getBoundingClientRect();
    const titleRect = titleElement.getBoundingClientRect();
    const nextScrollTop = scrollTopForPreservedActivityAnchor({
      scrollTop: container.scrollTop,
      anchorViewportTop: anchor.viewportTop,
      currentAnchorViewportTop: activityAnchorViewportTop({
        containerTop: containerRect.top,
        anchorTop: titleRect.top,
      }),
      clientHeight: container.clientHeight,
      scrollHeight: container.scrollHeight,
    });

    if (Math.abs(nextScrollTop - container.scrollTop) > 0.25) {
      container.scrollTop = nextScrollTop;
      anchor.programmaticScrollTop = container.scrollTop;
    }
    return true;
  }, [cancelActivityExpansionAnchor]);

  const scheduleActivityExpansionAnchorMeasure = useCallback(() => {
    const anchor = activityExpansionAnchorRef.current;
    if (!anchor) return;
    if (anchor.firstFrame) cancelAnimationFrame(anchor.firstFrame);
    if (anchor.secondFrame) cancelAnimationFrame(anchor.secondFrame);
    anchor.firstFrame = requestAnimationFrame(() => {
      if (activityExpansionAnchorRef.current !== anchor) return;
      anchor.firstFrame = 0;
      if (!preserveActivityExpansionAnchor()) return;
      anchor.secondFrame = requestAnimationFrame(() => {
        if (activityExpansionAnchorRef.current !== anchor) return;
        anchor.secondFrame = 0;
        preserveActivityExpansionAnchor();
      });
    });
  }, [preserveActivityExpansionAnchor]);

  const beginActivityExpansionAnchor = useStableCallback((titleElement) => {
    historyController.cancelAnchor();
    const container = scrollRef.current;
    cancelActivityExpansionAnchor();
    if (
      !container
      || !titleElement
      || typeof titleElement.getBoundingClientRect !== 'function'
      || !container.contains(titleElement)
    ) {
      return false;
    }

    const containerRect = container.getBoundingClientRect();
    const titleRect = titleElement.getBoundingClientRect();
    cancelTailFollowScroll();
    setTailFollowFromAction({ type: 'review_pause' });
    activityExpansionAnchorRef.current = {
      element: titleElement,
      viewportTop: activityAnchorViewportTop({
        containerTop: containerRect.top,
        anchorTop: titleRect.top,
      }),
      programmaticScrollTop: null,
      firstFrame: 0,
      secondFrame: 0,
    };
    return true;
  });

  const scheduleTailFollowScroll = useStableCallback(() => {
    const scrollToBottom = () => {
      if (historyController.hasAnchor()) return false;
      if (activityExpansionAnchorRef.current) return false;
      if (!shouldAutoFollowChatTail(tailFollowStateRef.current)) return false;
      const el = scrollRef.current;
      if (!el) return false;
      el.scrollTop = el.scrollHeight;
      // At the clamped maximum another scroll event is not guaranteed.
      setShowScrollToBottom(shouldShowChatScrollToBottom(el));
      return true;
    };

    cancelTailFollowScroll();
    if (!scrollToBottom()) return;

    tailFollowScrollRafRef.current.first = requestAnimationFrame(() => {
      tailFollowScrollRafRef.current.first = 0;
      if (!scrollToBottom()) return;
      tailFollowScrollRafRef.current.second = requestAnimationFrame(() => {
        tailFollowScrollRafRef.current.second = 0;
        scrollToBottom();
      });
    });
  });

  const jumpToChatTail = useStableCallback(() => {
    historyController.cancelAnchor();
    cancelActivityExpansionAnchor();
    setTailFollowFromAction({ type: 'jump_to_tail' });
    scheduleTailFollowScroll();
    scheduleTranscriptMeasures();
  });

  const pauseTailFollowForReview = useStableCallback(() => {
    cancelTailFollowScroll();
    if (!busy && transcriptStatus !== 'running') return;
    setTailFollowFromAction({ type: 'review_pause' });
  });

  const handleMessagesScroll = useStableCallback(() => {
    historyController.onScroll({ pointerActive: scrollActivityRef.current.pointerActive });
    const el = scrollRef.current;
    if (el) {
      const metrics = chatScrollMetrics(el);
      const prevMetrics = scrollActivityRef.current.prev;
      const anchor = activityExpansionAnchorRef.current;
      let anchorOwnsScroll = false;
      if (anchor) {
        const topChanged = !!prevMetrics
          && Math.abs(metrics.scrollTop - prevMetrics.scrollTop) > 0.25;
        const contentHeightChanged = !!prevMetrics
          && metrics.scrollHeight !== prevMetrics.scrollHeight;
        if (matchesProgrammaticActivityScroll(metrics.scrollTop, anchor.programmaticScrollTop)) {
          anchor.programmaticScrollTop = null;
          anchorOwnsScroll = true;
        } else if (!prevMetrics || contentHeightChanged || !topChanged) {
          anchorOwnsScroll = true;
        } else {
          cancelActivityExpansionAnchor();
        }
      }
      if (!anchorOwnsScroll) {
        setTailFollowFromAction({
          type: 'scroll',
          metrics,
          prevMetrics,
          userGesture: scrollActivityRef.current.pointerActive,
        });
      }
      scrollActivityRef.current.prev = metrics;
    }
    scheduleTranscriptMeasures();
  });

  // 滚轮上滚是最明确的"用户想往回看"信号,不等 scroll 事件的启发式判定,
  // 直接暂停跟随(仅回合进行中生效,见 pauseTailFollowForReview 内的门)。
  const handleMessagesWheel = useStableCallback((event) => {
    historyController.onWheel(event);
    cancelActivityExpansionAnchor();
    if (event.deltaY < 0) pauseTailFollowForReview();
  });

  const handleMessagesPointerDown = useStableCallback(() => {
    historyController.onPointerDown();
    cancelActivityExpansionAnchor();
    scrollActivityRef.current.pointerActive = true;
  });

  const handleMessagesKeyDownCapture = useStableCallback((event) => {
    historyController.onKeyDown(event);
    if (!['ArrowUp', 'ArrowDown', 'PageUp', 'PageDown', 'Home', 'End', ' '].includes(event.key)) {
      return;
    }
    cancelActivityExpansionAnchor();
  });

  useEffect(() => {
    const clearPointerActive = () => {
      scrollActivityRef.current.pointerActive = false;
    };
    window.addEventListener('pointerup', clearPointerActive);
    window.addEventListener('pointercancel', clearPointerActive);
    return () => {
      window.removeEventListener('pointerup', clearPointerActive);
      window.removeEventListener('pointercancel', clearPointerActive);
    };
  }, []);

  const jumpToStickyUserSource = useStableCallback((context) => {
    const el = scrollRef.current;
    const targetId = String(context?.itemId || '');
    if (!el || !targetId) return;

    const targetRow = Array.from(el.querySelectorAll('[data-chat-row="true"]'))
      .find((row) => row.getAttribute('data-chat-item-id') === targetId);
    if (!targetRow) return;

    const containerRect = el.getBoundingClientRect();
    const rowRect = targetRow.getBoundingClientRect();
    historyController.cancelAnchor();
    el.scrollTo({
      top: scrollTopForStickySourceRow({
        scrollTop: el.scrollTop,
        containerTop: containerRect.top,
        rowTop: rowRect.top,
      }),
      behavior: 'smooth',
    });
    requestAnimationFrame(scheduleStickyMeasure);
    window.setTimeout(scheduleStickyMeasure, 220);
  });

  // 圆点指向还没加载的轮次:取回那一段记录并展开,行画出来之后再跳。
  const loadAndJumpToConversationTurn = useStableCallback(async (turn, index) => {
    const el = scrollRef.current;
    if (!el) return;
    // 点中的圆点当场放大,不等记录取回来;补记录时滚动位置会动,跳过去之前一直亮着。
    const activation = {
      sid, itemId: String(turn.itemId), position: turn.position, scrollTop: el.scrollTop, pending: true,
    };
    conversationTurnActivationRef.current = activation;
    setActiveConversationTurn(index);
    const load = await loadConversationTurn(turn);
    if (load) await expandTranscriptWindow();
    for (let attempt = 0; load?.current() && attempt < 30; attempt += 1) {
      await new Promise((resolve) => { window.requestAnimationFrame(resolve); });
      if (load.current() && conversationTurnRow(scrollRef.current?.querySelectorAll('[data-chat-row="true"]'), turn)) {
        jumpToConversationTurn(turn, index);
        return;
      }
    }
    // 没跳成(没取到,或又点了别的圆点):这个圆点还亮着的话,交还给滚动位置判断。
    if (conversationTurnActivationRef.current === activation) {
      conversationTurnActivationRef.current = null;
      scheduleTranscriptMeasures();
    }
  });

  const jumpToConversationTurn = useStableCallback((turn, index, retried = false) => {
    cancelConversationTurnLoad();
    historyController.cancelAnchor();
    const el = scrollRef.current;
    const targetId = String(turn?.itemId || '');
    if (!el || !targetId) return;

    const targetRow = conversationTurnRow(el.querySelectorAll('[data-chat-row="true"]'), turn);
    if (!targetRow && turn.unloaded) {
      void loadAndJumpToConversationTurn(turn, index);
      return;
    }
    if (!targetRow) {
      // scrubber 的回合列表来自全量 itemsRef,目标可能在尾部窗口之外:
      // 全量展开后下一帧重试一次(只重试一次,防坏 id 死循环)。
      if (!retried && windowHiddenCountRef.current > 0) {
        expandTranscriptWindow();
        window.requestAnimationFrame(() => jumpToConversationTurn(turn, index, true));
      }
      return;
    }

    const containerRect = el.getBoundingClientRect();
    const rowRect = targetRow.getBoundingClientRect();
    const targetScrollTop = scrollTopForStickySourceRow({
      scrollTop: el.scrollTop,
      containerTop: containerRect.top,
      rowTop: rowRect.top,
      topInset: 20,
    });

    // 会话空闲时也要停止跟随:刚补进来的记录还在撑高内容,否则下一帧又被拉回末尾。
    cancelTailFollowScroll();
    setTailFollowFromAction({ type: 'review_pause' });
    conversationTurnActivationRef.current = {
      sid,
      itemId: targetId,
      position: turn.position,
      scrollTop: el.scrollTop,
    };
    flushSync(() => {
      setActiveConversationTurn(index);
    });
    el.scrollTop = targetScrollTop;
    conversationTurnActivationRef.current = {
      sid,
      itemId: targetId,
      position: turn.position,
      scrollTop: el.scrollTop,
    };
    window.requestAnimationFrame(scheduleTranscriptMeasures);
  });

  const focusChatInput = useStableCallback((force = false) => {
    if (questionRequest) return;
    if (!force && isEditableElement(document.activeElement)) return;
    inputRef.current?.focus();
  });

  const restoreChatInputFocusSoon = useStableCallback((force = false) => {
    requestAnimationFrame(() => {
      focusChatInput(force);
      requestAnimationFrame(() => focusChatInput(force));
      window.setTimeout(() => focusChatInput(force), 80);
    });
  });

  // 等待遮罩出现时会把焦点拿走;它散掉后还给输入框,可以直接接着打字。
  const sessionStartMaskShown = !!sessionStartMask.kind;
  const sessionStartMaskShownRef = useRef(false);
  useEffect(() => {
    const wasShown = sessionStartMaskShownRef.current;
    sessionStartMaskShownRef.current = sessionStartMaskShown;
    if (wasShown && !sessionStartMaskShown) restoreChatInputFocusSoon(false);
  }, [sessionStartMaskShown, restoreChatInputFocusSoon]);

  useEffect(() => {
    if (sid || !stagedExpertDraft.present) return;
    // The expert page shares this mounted ChatView. A new prompt can arrive
    // without a scope change; apply it after normal draft restoration.
    draftEditVersionRef.current += 1;
    composerDirtyRef.current = !!stagedExpertDraft.text;
    setComposerValue(stagedExpertDraft.text);
    onHomeComposerDraftChange?.(homeDraftWorkspaceHash, stagedExpertDraft.text, api);
    onInitialDraftConsumed?.();
    restoreChatInputFocusSoon(true);
  }, [
    api,
    sid,
    stagedExpertDraft.present,
    stagedExpertDraft.text,
    homeDraftWorkspaceHash,
    onHomeComposerDraftChange,
    onInitialDraftConsumed,
    restoreChatInputFocusSoon,
  ]);

  useEffect(() => {
    if (sid || !ref?.initialHomePrompt) return undefined;
    let cancelled = false;
    const loading = onHomeComposerDraftLoad?.(homeDraftWorkspaceHash, api);
    void Promise.resolve(loading?.ready ?? homeComposerDraft(homeComposerDrafts, homeDraftWorkspaceHash)).then((draft) => {
      if (cancelled) return;
      // The draft store returns its latest revision. Replace through Slate so
      // Ctrl+Z restores the previous text/references as one editor operation.
      if (!inputRef.current?.replacePrompt(ref.initialHomePrompt, draft)) return;
      draftEditVersionRef.current += 1;
      composerDirtyRef.current = true;
      onInitialDraftConsumed?.();
      restoreChatInputFocusSoon(true);
    });
    return () => { cancelled = true; };
  }, [sid, ref?.initialHomePrompt, homeDraftWorkspaceHash, api, onHomeComposerDraftLoad,
    onInitialDraftConsumed, restoreChatInputFocusSoon]);

  useEffect(() => {
    if (composerSubmitting || !restoreComposerFocusAfterSubmitRef.current) return;
    restoreComposerFocusAfterSubmitRef.current = false;
    restoreChatInputFocusSoon(false);
  }, [composerSubmitting, restoreChatInputFocusSoon]);

  useLayoutEffect(() => {
    cancelActivityExpansionAnchor();
    setTailFollowFromAction({ type: 'session_reset' });
    setShowScrollToBottom(false);
    lastUserTurnKeyRef.current = '';
    scrollActivityRef.current = { prev: null, pointerActive: false };
    return cancelActivityExpansionAnchor;
  }, [cancelActivityExpansionAnchor, sid, setTailFollowFromAction]);

  useEffect(() => {
    if (!sid || !lastUserTurnKey) return;
    const prev = lastUserTurnKeyRef.current;
    if (!prev || prev !== lastUserTurnKey) {
      historyController.cancelAnchor();
      cancelActivityExpansionAnchor();
      setTailFollowFromAction({ type: 'new_turn' });
    }
    lastUserTurnKeyRef.current = lastUserTurnKey;
  }, [cancelActivityExpansionAnchor, historyController, lastUserTurnKey, setTailFollowFromAction, sid]);

  // 只在用户仍跟随底部时自动滚到底。审查栏会异步测量高度并给消息区补
  // bottom padding,因此跟随模式下仍需在 padding 生效后补几帧滚动。
  useLayoutEffect(() => {
    scheduleTailFollowScroll();
    return cancelTailFollowScroll;
  }, [
    activity?.detail,
    activity?.label,
    activity?.phase,
    activity?.toolCallId,
    activity?.toolIndex,
    busy,
    cancelTailFollowScroll,
    changeDockBottomPadding,
    historyController,
    permissionRequests,
    renderedItems,
    scheduleTailFollowScroll,
    sid,
  ]);

  const handleTranscriptContentResize = useStableCallback(() => {
    scheduleTranscriptMeasures();
    if (historyController.preserveAnchor()) return;
    if (preserveActivityExpansionAnchor()) return;
    scheduleTailFollowScroll();
  });

  useEffect(() => observeChatTailContent(
    transcriptContentRef.current,
    handleTranscriptContentResize,
  ), [handleTranscriptContentResize, sid]);

  useLayoutEffect(() => {
    const previous = searchJumpRetryRef.current || {};
    if (previous.frame) cancelAnimationFrame(previous.frame);
    if (previous.timer) window.clearTimeout(previous.timer);
    searchJumpRetryRef.current = { frame: 0, timer: 0 };

    if (!sid || (searchJumpOrdinal === null && searchJumpPosition === null)) return undefined;

    historyController.cancelAnchor();

    let cancelled = false;
    const task = { frame: 0, timer: 0, attempts: 0, settled: 0 };
    searchJumpRetryRef.current = task;

    const scheduleRetry = (delay) => {
      task.timer = window.setTimeout(() => {
        task.timer = 0;
        task.frame = requestAnimationFrame(run);
      }, delay);
    };

    const run = () => {
      task.frame = 0;
      if (cancelled || searchJumpRetryRef.current !== task) return;
      task.attempts += 1;

      const el = scrollRef.current;
      const targetRow = searchJumpTargetRow(el, searchJumpOrdinal, searchJumpPosition);
      if (el && targetRow) {
        cancelTailFollowScroll();
        setTailFollowFromAction({ type: 'review_pause' });
        el.scrollTop = scrollTopForCenteredRow(el, targetRow);
        scheduleStickyMeasure();
        task.settled += 1;
      } else if (el && windowHiddenCountRef.current > 0) {
        // 目标行可能在尾部窗口之外(深链指向老消息)—— 全量展开后让既有
        // 重试循环在下一帧找到它。
        expandTranscriptWindow();
      }

      if (task.settled >= 3 || task.attempts >= 12) {
        if (searchJumpRetryRef.current === task) {
          searchJumpRetryRef.current = { frame: 0, timer: 0 };
        }
        return;
      }
      scheduleRetry(targetRow ? 70 : 90);
    };

    run();
    return () => {
      cancelled = true;
      if (task.frame) cancelAnimationFrame(task.frame);
      if (task.timer) window.clearTimeout(task.timer);
      if (searchJumpRetryRef.current === task) {
        searchJumpRetryRef.current = { frame: 0, timer: 0 };
      }
    };
  }, [
    cancelTailFollowScroll,
    changeDockBottomPadding,
    expandTranscriptWindow,
    historyController,
    ref,
    renderedItems,
    scheduleStickyMeasure,
    searchJumpOrdinal,
    searchJumpPosition,
    setTailFollowFromAction,
    sid,
  ]);

  useEffect(() => {
    let timer = 0;
    const id = requestAnimationFrame(() => {
      focusChatInput(true);
      timer = window.setTimeout(() => focusChatInput(true), 80);
    });
    return () => {
      cancelAnimationFrame(id);
      if (timer) window.clearTimeout(timer);
    };
    // focusChatInput 身份稳定;列出 questionRequest 让回答完问题后照旧把焦点还给输入框。
  }, [sid, focusChatInput, questionRequest]);

  useEffect(() => {
    return bindDesktopComposerAutoFocus({
      enabled: autoFocusOnDesktopWindowFocus,
      onFocus: (canFocus) => inputRef.current?.focus({ canFocus }),
    });
  }, [autoFocusOnDesktopWindowFocus]);

  useLayoutEffect(() => {
    itemsRef.current = renderedItems;
    scheduleTranscriptMeasures();
  }, [renderedItems, scheduleTranscriptMeasures]);

  useLayoutEffect(() => {
    scheduleTranscriptMeasures();
  }, [permissionRequests, scheduleTranscriptMeasures]);

  useLayoutEffect(() => {
    conversationTurnsRef.current = preparedConversationTurns;
    scheduleTranscriptMeasures();
  }, [preparedConversationTurns, scheduleTranscriptMeasures]);

  useEffect(() => {
    conversationTurnActivationRef.current = null;
    setStickyUserContext(null);
    setActiveConversationTurn(-1);
    scheduleTranscriptMeasures();
  }, [sid, scheduleTranscriptMeasures]);

  useEffect(() => () => {
    if (stickyRafRef.current) {
      cancelAnimationFrame(stickyRafRef.current);
      stickyRafRef.current = 0;
    }
    if (conversationTurnRafRef.current) {
      cancelAnimationFrame(conversationTurnRafRef.current);
      conversationTurnRafRef.current = 0;
    }
  }, []);

  useEffect(() => {
    const el = scrollRef.current;
    if (!el) return undefined;

    const onResize = () => scheduleTranscriptMeasures();
    window.addEventListener('resize', onResize);

    let mutationObserver = null;
    if (typeof MutationObserver !== 'undefined') {
      mutationObserver = new MutationObserver(scheduleTranscriptMeasures);
      mutationObserver.observe(el, { childList: true, subtree: true, characterData: true });
    }

    let resizeObserver = null;
    if (typeof ResizeObserver !== 'undefined') {
      resizeObserver = new ResizeObserver(scheduleTranscriptMeasures);
      resizeObserver.observe(el);
    }

    scheduleTranscriptMeasures();
    return () => {
      window.removeEventListener('resize', onResize);
      mutationObserver?.disconnect();
      resizeObserver?.disconnect();
    };
  }, [sid, scheduleTranscriptMeasures]);

  useEffect(() => {
    if (sid || !ref?.homeWorkspaceExplicit) return;
    persistHomeWorkspaceHash(ref?.workspaceHash || '');
  }, [persistHomeWorkspaceHash, ref?.homeWorkspaceExplicit, ref?.workspaceHash, sid]);

  useEffect(() => {
    if (sid) setCreateProjectOpen(false);
  }, [sid]);

  // ref 携带 homeWorkspaceExplicit 时,工作区归属是导航意图的一部分:
  // 同步落到 homeWorkspaceHash,不等 /api/workspaces 返回。否则点击
  // 「新建任务」后,聊天区的工作区显示、提交目标、命令工作区、输入历史
  // 都要等整个列表请求回来才切到无工作区(实测 3-4 秒)。
  useEffect(() => {
    if (sid || !ref?.homeWorkspaceExplicit) return;
    setHomeWorkspaceHash(ref?.workspaceHash || '');
  }, [ref?.homeWorkspaceExplicit, ref?.workspaceHash, sid]);

  useEffect(() => {
    if (sid) return undefined;
    let cancelled = false;

    const load = async () => {
      const explicitHomeWorkspace = !!ref?.homeWorkspaceExplicit;
      let preferredHash = explicitHomeWorkspace ? '' : homeWorkspacePreferenceHash;
      if (!explicitHomeWorkspace) {
        const desktopHash = await readDesktopHomeWorkspaceHash();
        if (desktopHash !== null) {
          preferredHash = desktopHash;
          if (desktopHash !== homeWorkspacePreferenceHash) {
            setHomeWorkspaceSelection({ workspaceHash: desktopHash });
          }
        }
      }

      let options = [];
      try {
        const list = await api.listWorkspaces();
        options = Array.isArray(list)
          ? list.map((w, i) => normalizeWorkspaceOption(w, i)).filter(Boolean)
          : [];
      } catch {
        options = [];
      }

      if (options.length === 0 && hasDesktopBridge()) {
        try {
          const list = parseDesktopResult(await window.aceDesktop_listWorkspaces());
          options = Array.isArray(list)
            ? list.map((w, i) => normalizeWorkspaceOption(w, i)).filter(Boolean)
            : [];
        } catch {
          options = [];
        }
      }

      const fallback = fallbackWorkspaceOption(ref, health);
      if (options.length === 0 || (isRealWorkspaceHash(fallback.hash) && !options.some((w) => w.hash === fallback.hash))) {
        options = [fallback, ...options];
      }
      if (options.length === 0) options = [fallback];

      if (cancelled) return;
      setHomeWorkspaces(options);
      setHomeWorkspaceHash((prev) => {
        const explicitHash = ref?.homeWorkspaceExplicit ? (ref?.workspaceHash || '') : '';
        return resolveHomeWorkspaceHash({
          preferredHash,
          explicitHash,
          explicitHashSet: explicitHomeWorkspace,
          previousHash: prev,
          options,
        });
      });
    };

    load();
    return () => { cancelled = true; };
  }, [api, health, homeWorkspacePreferenceHash, ref, setHomeWorkspaceSelection, sid]);

  // 拉 history(per-cwd)
  useEffect(() => {
    const cwd = sid
      ? (ref?.cwd || health?.cwd || '')
      : (selectedHomeWorkspace?.cwd || ref?.cwd || '');
    if (!cwd) {
      // 无工作空间的新任务没有 per-cwd 历史;显式清掉上一次工作区残留,
      // 避免上下键翻出上一个项目的输入历史。
      setHistory([]);
      return;
    }
    api.getHistory(cwd, 200)
      .then((r) => setHistory(Array.isArray(r) ? r : []))
      .catch(() => {});
  }, [api, health?.cwd, ref?.cwd, selectedHomeWorkspace?.cwd, sid]);

  const recordInputHistory = useCallback((text) => {
    api.appendHistory(text).catch(() => {});
    setHistory((h) => [...h, text]);
  }, [api]);

  const enqueueInput = useStableCallback((payload) => {
    if (!sid) return '';
    // cwd 输入历史只记编辑器文本:内联粘贴块的正文不进历史。
    const text = typeof payload === 'string' ? payload : inputHistoryTextForPayload(payload);
    let queuedId = '';
    updateQueueState((prev) => {
      const next = enqueueQueuedInput(prev, { sessionId: sid, payload });
      if (next !== prev) queuedId = next.items[next.items.length - 1]?.queued?.id || '';
      return next;
    });
    if (text.trim()) recordInputHistory(text);
    // 标题不在本地用消息全文改写:服务端落盘后经 session_updated{summary} 下发
    // 截断后的摘要,顶部与侧栏同源。
    return queuedId;
  });

  // 回合结束时还没被模型读到的插话(服务端在中断 / 出错收尾时丢弃它们)转回排队卡片。
  // 对话里已经出现的(按 client_message_id)直接算完成,不会再发一次。
  // 只认加载完成的记录:切会话时记录先被清空(busy 落回 false、消息为空),那一帧既不是
  // 回合结束,也看不到已经送达的消息。unconfirmed = 刚切回来、没亲眼看到回合结束。
  const releaseSteersAfterTurn = useStableCallback(({ unconfirmed = false } = {}) => {
    const targetSid = sidRef.current;
    if (!targetSid) return;
    const current = transcript.getState();
    if (current.loadState !== 'loaded') return;
    const delivered = new Set();
    for (const item of current.items || []) {
      const clientMessageId = item?.metadata?.client_message_id;
      if (clientMessageId) delivered.add(clientMessageId);
    }
    updateQueueState((prev) => releaseUndeliveredSteers(prev, targetSid, delivered, {
      busy: !!current.busy,
      activeTurnId: current.activeTurnId,
      unconfirmed,
    }));
  });

  // 回复中按 Enter:把刚入队的消息作为软插话插进当前回合(/turn/steer),模型下一步读到;
  // 读到之前画在对话末尾。被拒(回合不接受插话、刚好结束、turn 已换)就留在排队卡片里。
  const steerQueuedInput = useStableCallback((queuedId, expectedTurnId) => {
    const targetSid = sidRef.current;
    const queuedItem = queueStore.getState().items.find((item) => item?.queued?.id === queuedId);
    const requestPayload = queuedInputRequestPayload(queuedItem);
    if (!targetSid || !expectedTurnId || !requestPayload) return;
    updateQueueState((prev) => beginQueuedGuidance(prev, queuedId, { turnId: expectedTurnId, lane: STEER_LANE }));
    api.steerTurn(targetSid, withDetailPanel(targetSid, { ...requestPayload, expected_turn_id: expectedTurnId }))
      .then((result) => {
        updateQueueState((prev) => markQueuedGuidanceAccepted(prev, queuedId, {
          turnId: result?.turn_id || expectedTurnId,
        }));
        // 回执晚于回合结束(插话可能随中断被丢弃):补一次回退。
        if (sidRef.current === targetSid && !transcript.getState().busy) releaseSteersAfterTurn();
      })
      .catch(() => {
        updateQueueState((prev) => finishQueuedGuidance(prev, queuedId, { succeeded: false }));
      });
  });

  // 插话气泡上的「立即发送」:服务端把这条还没读到的插话提成优先回合并打断当前回合。
  // 先标记再发请求:打断让回合马上结束,不能让回合结束的回退把它当成没送达再发一次。
  const sendSteeredNow = useStableCallback((queuedId) => {
    const targetSid = sidRef.current;
    const queuedItem = queueStore.getState().items.find((item) => item?.queued?.id === queuedId);
    const turnId = String(queuedItem?.queued?.steerTurnId || activeTurnId || '');
    if (!targetSid || !turnId || queuedItem?.queued?.steerMode !== 'next') return;
    updateQueueState((prev) => markQueuedSteerSendingNow(prev, queuedId));
    playThemeSound('send');
    api.sendSteerNow(targetSid, queuedId, turnId)
      .catch((e) => {
        updateQueueState((prev) => cancelQueuedSteerSendNow(prev, queuedId));
        if (sidRef.current === targetSid && !transcript.getState().busy) releaseSteersAfterTurn();
        // 模型已经读到(正式消息随后出现)或已随回合结束:不打扰。
        if (e?.code !== 'STEER_NOT_PENDING') {
          toast({ kind: 'err', text: '立即发送失败:' + (e?.message || '未知错误') });
        }
      });
  });

  // 撤回成功的插话退回输入框(照 Claude 桌面版:没发出去的话不丢)。输入框已有内容时
  // 退回的放前面、换行接原内容;附件块与上下文芯片一起回来。
  const returnWithdrawnSteerToComposer = useStableCallback((queuedItem, targetSid) => {
    const restored = withdrawnSteerComposerState(queuedItem, {
      currentContent: composerContentRef.current,
      currentText: composerValueRef.current,
      sessionId: targetSid,
    });
    if (!restored) return;
    if (restored.resources.length > 0) {
      // 先登记附件资源:输入框回调里按资源认附件块,认不到会标成「上传不可用」。
      composerAttachmentsRef.current = mergeComposerAttachmentResources(composerAttachmentsRef.current, restored.resources);
      setComposerAttachments((current) => mergeComposerAttachmentResources(current, restored.resources));
    }
    if (restored.contexts.length > 0) {
      setComposerContexts((current) => mergeWithdrawnContexts(restored.contexts, current));
    }
    if (inputRef.current?.setComposerContent) inputRef.current.setComposerContent(restored.content);
    else handleComposerChange(composerContentText(restored.content), restored.content);
    requestAnimationFrame(() => inputRef.current?.focus?.());
  });

  // 插话气泡上的撤回:模型还没读到时从当前回合拿掉,不影响回合;这条消息退回输入框。
  const withdrawSteered = useStableCallback((queuedId) => {
    const targetSid = sidRef.current;
    if (!targetSid) return;
    const queuedItem = queueStore.getState().items.find((item) => item?.queued?.id === queuedId);
    api.withdrawSteer(targetSid, queuedId)
      .then(() => {
        updateQueueState((prev) => cancelQueuedInput(prev, queuedId));
        if (sidRef.current === targetSid) returnWithdrawnSteerToComposer(queuedItem, targetSid);
      })
      .catch((e) => {
        if (e?.code !== 'STEER_NOT_PENDING') {
          toast({ kind: 'err', text: '撤回失败:' + (e?.message || '未知错误') });
        }
      });
  });

  const cancelQueued = useCallback((queuedId) => {
    updateQueueState((prev) => cancelQueuedInput(prev, queuedId));
  }, [updateQueueState]);

  // 解除「用户中断回合」带来的队列暂停。实际出队仍由下面的 drain effect 在
  // queueState 变化后接管(busy=false 且不再 paused 才会发),这里只改标记。
  const resumeQueue = useStableCallback(() => {
    const targetSid = sidRef.current;
    if (!targetSid) return;
    const current = transcript.getState();
    updateQueueState((prev) => resumeQueuedInput(prev, targetSid, {
      afterAbortTurnId: current.abortPending ? (current.abortTurnId || 'pending-stop') : '',
    }));
  });

  const retryQueued = useStableCallback((queuedId) => {
    // 点「重试」是用户明确要发这条消息,暂停态一并解除,否则按钮按了没反应。
    updateQueueState((prev) => {
      const next = retryQueuedInput(prev, queuedId);
      const sessionId = next.items.find((item) => item?.queued?.id === queuedId)?.queued?.sessionId;
      const current = transcript.getState();
      return sessionId ? resumeQueuedInput(next, sessionId, {
        afterAbortTurnId: sessionId === sidRef.current && current.abortPending
          ? (current.abortTurnId || 'pending-stop') : '',
      }) : next;
    });
  });

  const saveQueuedEdit = useCallback((queuedId, text, composerContent) => {
    const queuedItem = queueStore.getState().items.find(
      (item) => item?.queued?.id === queuedId,
    );
    if (queuedItem?.queued?.state !== QUEUED_INPUT_STATE.QUEUED &&
        queuedItem?.queued?.state !== QUEUED_INPUT_STATE.FAILED) {
      return;
    }
    // 编辑框给的是编辑器文本;消息正文还要拼上内联粘贴块(与 normalizeComposerPayload 一致)。
    const nextText = appendPastedTextToSubmission(String(text ?? ''), composerContent);
    const payload = queuedItem.queued.payload || {};
    const hasExtras = (Array.isArray(payload.attachments) && payload.attachments.length > 0)
      || (Array.isArray(payload.contexts) && payload.contexts.length > 0)
      || normalizeComposerContent(composerContent)?.parts.some((part) => part.type === 'attachment');
    if (!nextText.trim() && !hasExtras) {
      toast({ kind: 'err', text: '消息不能为空' });
      return;
    }
    updateQueueState((prev) => updateQueuedInputContent(prev, queuedId, nextText, { composerContent }));
  }, [queueStore, updateQueueState]);

  const runSideQuestion = useStableCallback((
    rawQuestion,
    { command = 'btw', recordHistory = false, historyText = null } = {},
  ) => {
    const question = String(rawQuestion || '').trim();
    const targetSid = sidRef.current;
    if (!targetSid) {
      toast({ kind: 'err', text: '请先在已有会话中使用 /btw 或 /side' });
      return null;
    }
    showSideChat();
    if (!question) return true;
    if (sideChat.getSnapshot().busy) {
      toast({ kind: 'err', text: '已有旁路提问正在回答，请稍候' });
      return false;
    }
    const started = sideChat.submit(question);
    // historyText:输入框提交时的编辑器文本(不含内联粘贴块正文,见 inputHistoryTextForPayload)。
    // question 里已经拼上了内联块正文,不能直接进 cwd 历史。
    if (started && recordHistory) {
      const entry = typeof historyText === 'string' ? historyText : `/${command} ${question}`;
      if (entry.trim()) recordInputHistory(entry);
    }
    return started;
  });

  // 把侧边聊天显示出来。它有两种互斥的展示:顶栏按钮下的悬浮窗口,和详情面板里的
  // 页签(页签存在即停靠)。停靠着就激活那个页签,不再另开窗口。
  const showSideChat = useStableCallback(() => {
    const docked = sideChatPreviewTab(getPreviewTabState(), previewContext);
    setSideChatAnchor(null);
    if (docked) {
      selectPreview(
        (prev) => activatePreviewTab(prev, { ...previewContext, tabKey: docked.key }),
        revealPreviewPanel,
      );
    }
    sideChat.open();
  });

  const openSideQuestionComposer = useStableCallback(() => {
    if (!sidRef.current) {
      toast({ kind: 'err', text: '请先在已有会话中使用 /btw 或 /side' });
      return;
    }
    showSideChat();
  });

  // 顶栏按钮只管悬浮窗口。停靠在页签里时点它 = 弹出成窗口(页签关掉);弹出只换展示,
  // 不经过 sideChat.close()(那会停掉正在生成的回答)。
  const toggleSideChatWindow = useStableCallback((event) => {
    const rect = event.currentTarget.getBoundingClientRect();
    const anchor = { left: rect.left, top: rect.bottom + 8 };
    const docked = sideChatPreviewTab(getPreviewTabState(), previewContext);
    if (docked) {
      setPreviewTabState((prev) => closePreviewTab(prev, { ...previewContext, tabKey: docked.key }));
      if (previewTabs.length <= 1 && sidePanelMaximized) onToggleSidePanelMaximized?.();
      sideChat.open();
      setSideChatAnchor(anchor);
      return;
    }
    if (sideChat.getSnapshot().open) {
      sideChat.close();
      return;
    }
    openSideQuestionComposer();
    setSideChatAnchor(anchor);
  });

  // Word / Excel 预览里选中内容后的操作(lib/documents/documentContext.js)。
  const handleDocumentSelection = useStableCallback(({ action, context, rect }) => {
    setSelectionAction({
      key: selectionContextFingerprint(context),
      context,
      rect,
      anchor: action === 'actions' ? 'pointer' : 'selection',
      mode: action,
      cells: context.source.kind === 'spreadsheet',
    });
  });
  useEffect(() => {
    const handler = (event) => handleDocumentSelection(event.detail);
    window.addEventListener(DOCUMENT_SELECTION_EVENT, handler);
    return () => window.removeEventListener(DOCUMENT_SELECTION_EVENT, handler);
  }, [handleDocumentSelection]);
  // 面板窗口里做的、要落到主窗口输入框上的动作。
  // 浏览器页签在面板窗口里时,批注的上报与发送也从那边过来(待发卡片和发送都在主窗口)。
  const handlePanelWindowIntent = useStableCallback((name, args = []) => {
    if (name === 'pinSelectionContext') pinSelectionContext(args[0]);
    else if (name === 'addBrowserContext') addBrowserContext(args[0]);
    else if (name === 'annotationObserve' && typeof args[0] === 'string') annotationOutboxFor(args[0], api)?.observe(args[1] || {});
    else if (name === 'submitAnnotations' && typeof args[0] === 'string') return requestAnnotationSubmit(args[0]);
    else if (name === 'editAnnotation') return editAnnotationHere(args[0]);
    return undefined;
  });
  const setPanelWindowIntentHandler = panelWindow?.setIntentHandler;
  useEffect(() => (
    showSidePanel ? setPanelWindowIntentHandler?.(handlePanelWindowIntent) : undefined
  ), [handlePanelWindowIntent, setPanelWindowIntentHandler, showSidePanel]);

  const guideQueued = useStableCallback((queuedId) => {
    const targetSid = sidRef.current;
    const expectedTurnId = String(activeTurnId || '');
    if (!targetSid || !busy || !expectedTurnId) {
      toast({ kind: 'err', text: '当前没有可插话的运行中回合' });
      return null;
    }
    const queuedItem = queueStore.getState().items.find(
      (item) => item?.queued?.id === queuedId,
    );
    if (queuedItem?.queued?.state !== QUEUED_INPUT_STATE.QUEUED &&
        queuedItem?.queued?.state !== QUEUED_INPUT_STATE.FAILED) {
      return null;
    }
    const requestPayload = queuedInputRequestPayload(queuedItem);
    if (!requestPayload) {
      toast({ kind: 'err', text: '找不到这条排队消息' });
      return null;
    }

    updateQueueState((prev) => beginQueuedGuidance(
      prev,
      queuedId,
      { turnId: expectedTurnId },
    ));
    // AskUserQuestion 挂起时,排队卡片的「插话」同样走提问插话而不是打断:问题
    // 以「用户改为直接输入」收掉,消息紧跟工具结果进入同一回合,不 abort。
    // 问题已在别处结束(NO_PENDING_QUESTION)再退回立即打断。
    const pendingQuestion = questionForView?.request_id
      ? { sid: questionForView.session_id || targetSid, requestId: questionForView.request_id }
      : null;
    // 打断被接受时,这个回合里还没读到的插话气泡会一并提成后续回合:先标记,
    // 回合结束的回退才不会把它们转回排队。
    const interruptNow = () => {
      updateQueueState((prev) => markSessionSteersPromoted(prev, targetSid, {
        turnId: expectedTurnId, by: queuedId,
      }));
      return api.interruptTurn(targetSid, withDetailPanel(targetSid, {
        ...requestPayload,
        expected_turn_id: expectedTurnId,
      }));
    };
    const submitGuidance = pendingQuestion
      ? api.interjectQuestion(pendingQuestion.sid, withDetailPanel(pendingQuestion.sid, {
          ...requestPayload,
          request_id: pendingQuestion.requestId,
        })).catch((e) => {
          if (e?.code !== 'NO_PENDING_QUESTION') throw e;
          onQuestionResolve?.();
          return interruptNow();
        })
      : interruptNow();
    return submitGuidance
      .then((result) => {
        updateQueueState((prev) => markQueuedGuidanceAccepted(
          prev,
          queuedId,
          { turnId: result?.turn_id || expectedTurnId },
        ));
        return true;
      })
      .catch((e) => {
        updateQueueState((prev) => finishQueuedGuidance(
          cancelSteersPromotedBy(prev, queuedId),
          queuedId,
          { succeeded: false },
        ));
        if (sidRef.current === targetSid && !transcript.getState().busy) releaseSteersAfterTurn();
        toast({ kind: 'err', text: '插话提交失败:' + (e?.message || '未知错误') });
        return false;
      });
  });

  const executeBuiltinCommand = useCallback((targetSid, command) => (
    api.executeCommand(targetSid, command)
  ), [api]);

  const retryUserMessageId = trailingUserMessageRetryId({
    sessionId: sid, items, loadState: transcriptLoadState, busy,
    status: transcriptStatus, streamingId, abortPending,
    disabled: readOnlyExternalSession || sessionRuntimeUnavailable,
  });

  // 编辑最后一条用户消息并重发(lib/messageEdit.js)。编辑框在消息气泡里,确认框在最外层。
  const messageEdit = useMessageEdit({
    api,
    sessionId: sid,
    getState: transcript.getState,
    items,
    loadState: transcriptLoadState,
    busy,
    status: transcriptStatus,
    streamingId,
    abortPending,
    disabled: readOnlyExternalSession || sessionRuntimeUnavailable,
    confirm: confirmMessageEdit,
    onConfirmChange: onConfirmMessageEditChange,
    decoratePayload: withDetailPanel,
    onSent: (payload) => {
      const text = inputHistoryTextForPayload(payload);
      if (text.trim()) recordInputHistory(text);
      setTailFollowFromAction({ type: 'new_turn' });
      dockAutoDismissRef.current();
      playThemeSound('send');
      restoreChatInputFocusSoon(false);
    },
    onClosed: () => restoreChatInputFocusSoon(true),
  });

  // 首页发送、会话内发送、排队出队三条路径都经过这里。
  const sendInputOrBuiltin = useCallback(async (targetSid, payload) => {
    const requestPayload = typeof payload === 'string' ? { text: payload } : payload;
    const hasExtras = payloadHasExtras(requestPayload);
    const route = inputRouteForPayload(requestPayload);
    if (!hasExtras && route.kind === 'builtin') {
      // /goal 等命令不经过消息接口，必须先应用随输入提交的蜂群选择。
      // /swarm 同步写入会话模式；失败时不启动后续命令，输入保留供重试。
      // 显式 /swarm 的参数优先于输入框中的待提交选择。
      if (typeof requestPayload.swarm_mode === 'string' && route.command.command !== 'swarm') {
        await executeBuiltinCommand(targetSid, {
          command: 'swarm',
          args: requestPayload.swarm_mode,
          display_text: `/swarm ${requestPayload.swarm_mode}`,
        });
      }
      if (route.command.command === 'advisor' && !route.command.args) {
        setAdvisorSid(targetSid);
        return;
      }
      return executeBuiltinCommand(targetSid, route.command);
    }
    const materialized = await materializeWorkspaceDraftPastes(targetSid, payload);
    return api.sendInput(targetSid, withDetailPanel(targetSid, materialized));
  }, [api, executeBuiltinCommand, materializeWorkspaceDraftPastes]);

  // sendMode:'send'(Enter / 发送按钮)、'queue'(Ctrl+Enter,回复中排到回合结束)、
  // 'fork'(Ctrl+Alt+Enter,在分叉出的新会话里发送)。
  const submit = useStableCallback((text, { sendMode = 'send',
    extraAttachments = null, extraContexts = null, annotationSettle = null,
    clientMessageId = null, submittedDraft = null,
  } = {}) => {
    let annotationStatus = '';
    const settleAnnotations = (status) => {
      if (annotationStatus || !annotationSettle) return;
      annotationStatus = status;
      annotationSettle(status);
    };
    const fail = (error = '发送失败') => {
      settleAnnotations('failed');
      return { ok: false, error };
    };
    if (desktopAccount?.phase) return fail();
    if (sessionRuntimeUnavailable) return fail();
    // 这个会话还在创建 / 建 worktree:遮罩出现之前也不接受第二次发送。
    if (sessionStartMask.isBlocking()) return fail();
    const submittedContent = reconcileComposerContentAttachments(composerContentRef.current, composerAttachments);
    const activeAttachments = [
      ...(submittedContent
        ? composerContentAttachments(submittedContent, composerAttachments, { sessionId: sid })
        : composerAttachments),
      ...(Array.isArray(extraAttachments) ? extraAttachments : []),
    ];
    if (activeAttachments.some((item) => item.error || (!item.id && !item.pending_upload && !item.uploading))) {
      const message = tr('composerAttachment.stagedUnavailable');
      toast({ kind: 'err', text: message });
      return fail(message);
    }
    if (activeAttachments.some((item) => item.uploading)) {
      toast({ kind: 'err', text: '附件仍在上传，请稍后发送' });
      return fail('附件仍在上传，请稍后发送');
    }
    const pendingAttachmentLocalIds = activeAttachments
      .filter((item) => item?.pending_upload && item?.local_id)
      .map((item) => item.local_id);
    const pendingAttachmentFiles = composerAttachmentFilesForLocalIds(
      attachmentReservationsRef.current,
      pendingAttachmentLocalIds,
    );
    const hasPendingAttachments = pendingAttachmentLocalIds.length > 0;
    if (pendingAttachmentFiles.length !== pendingAttachmentLocalIds.length) {
      const message = tr('composerAttachment.stagedUnavailable');
      toast({ kind: 'err', text: message });
      return fail(message);
    }
    if (sid && hasPendingAttachments) {
      const pendingItems = activeAttachments.filter((item) => item?.pending_upload && item?.local_id);
      if (pendingItems.every((item) => item.upload_deferred)) {
        // 翻到旧历史、还没上传的粘贴块:现在开始上传,完成后由用户再发送一次。
        // 暂存组已不在(例如从首页草稿带过来)时按保留的 File 直接上传。
        if (!commitDeferredPastes()) uploadPasteReservations(pendingAttachmentFiles);
        toast({ kind: 'info', text: '粘贴的文本正在上传，完成后请再发送' });
        return fail('粘贴的文本正在上传，完成后请再发送');
      }
      toast({ kind: 'err', text: tr('composerAttachment.uploadRequired') });
      return fail(tr('composerAttachment.uploadRequired'));
    }
    const payload = normalizeComposerPayload(
      text,
      activeAttachments,
      [...composerContexts, ...(Array.isArray(extraContexts) ? extraContexts : [])],
      swarmModeForSubmission(composerSwarmChoice, transcriptSwarmMode),
      // 批注正文已经由 prepareAnnotationSubmission 合并进 text。旧的空
      // composer_content 会让服务端用空编辑器正文覆盖它，导致 400。
      annotationSettle ? null : submittedContent,
    );
    // 提交那一刻输入框里的原文。发送回执回来时拿它比对,用户在等待窗口里
    // 写下的下一条就不会被这次发送的清理吞掉。
    // 带批注的发送在调用这里之前先上传了截图,原文以组装前的快照为准。
    const submittedComposerText = submittedDraft ? submittedDraft.text : composerValueRef.current;
    const submittedComposerContent = submittedDraft ? submittedDraft.content : composerContentRef.current;
    const hasExtras = payloadHasExtras(payload) || hasPendingAttachments;
    const hasSwarmMode = typeof payload.swarm_mode === 'string';
    if (!payload.text.trim() && !hasExtras) {
      if (!retryUserMessageId || composerSubmitting || retrySubmissionRef.current) return fail();
      const latest = transcript.getState();
      const latestRetryId = trailingUserMessageRetryId({
        ...latest, sessionId: sid, loadState: transcriptLoadState,
        disabled: readOnlyExternalSession || sessionRuntimeUnavailable,
      });
      if (latestRetryId !== retryUserMessageId) return fail();
      const request = { sessionId: sid };
      retrySubmissionRef.current = request;
      setComposerSubmitting(true);
      setTailFollowFromAction({ type: 'new_turn' });
      dockAutoDismissRef.current();
      api.retryLastUserMessage(sid, latestRetryId)
        .catch((error) => {
          if (retrySubmissionRef.current !== request || sidRef.current !== request.sessionId) return;
          toast({ kind: 'err', text: '发送失败:' + (error.message || '') });
        })
        .finally(() => {
          if (retrySubmissionRef.current !== request || sidRef.current !== request.sessionId) return;
          retrySubmissionRef.current = null;
          setComposerSubmitting(false);
          restoreChatInputFocusSoon(false);
        });
      return { ok: false, error: '发送失败' };
    }
    const route = inputRouteForPayload(payload);
    if (route.kind === 'paste_too_long') {
      // /goal、/btw 带文件块或合并后超过服务端上限:明确提示并保留输入框,不偷偷改发
      // 成一条字面的「/goal …」普通消息。
      toast({
        kind: 'err',
        text: `粘贴的文本太长，超出 /${route.command} 的上限（${route.limitBytes} 字节）。去掉命令可作为普通消息发送，或缩短内容`,
      });
      return fail();
    }
    const historyText = inputHistoryTextForPayload(payload);
    if (sendMode === 'fork' && route.kind === 'message') {
      if (annotationSettle) return fail();
      sendInForkedSession({ payload, historyText, submittedComposerText, submittedComposerContent });
      return { ok: true };
    }
    if (annotationSettle && route.kind !== 'message') {
      return fail();
    }
    if (route.kind === 'desktop_feedback') {
      if (!sid) {
        toast({ kind: 'err', text: tr('feedbackCommand.requiresSession') });
        return;
      }
      if (hasExtras) {
        toast({ kind: 'err', text: tr('feedbackCommand.textOnly') });
        return;
      }
      if (composerSubmitting) return;

      const noWorkspace = !!(ref?.noWorkspace || ref?.no_workspace);
      const requestPayload = buildCurrentSessionDesktopFeedbackPayload({
        feedbackText: route.feedbackText,
        sessionId: sid,
        workspaceHash:
          ref?.workspaceHash || ref?.workspace_hash || draftWorkspaceHash,
        noWorkspace,
      });
      if (!requestPayload) {
        toast({ kind: 'err', text: tr('feedbackCommand.unknownSession') });
        return;
      }

      setComposerSubmitting(true);
      api.submitDesktopFeedback(requestPayload)
        .then((result) => {
          // cwd 历史只记编辑器文本(route.display_text 拼上了内联粘贴块正文)。
          if (historyText.trim()) recordInputHistory(historyText);
          clearCurrentSessionDraft();
          const packageName = String(result?.package_filename || '').trim();
          toast({
            kind: 'ok',
            text: packageName
              ? tr('feedbackCommand.uploadedWithPackage', { packageName })
              : tr('feedbackCommand.uploaded'),
          });
        })
        .catch((e) => {
          toast({
            kind: 'err',
            text: tr('feedbackCommand.uploadFailed', {
              error: e?.message || tr('common.unknown'),
            }),
          });
        })
        .finally(() => {
          setComposerSubmitting(false);
          restoreChatInputFocusSoon(false);
        });
      return;
    }
    if (route.kind === 'side_question') {
      if (hasExtras) {
        toast({ kind: 'err', text: `/${route.command} 暂不支持附件或上下文，请仅提交文字问题` });
        return;
      }
      const started = runSideQuestion(route.question, {
        command: route.command,
        recordHistory: true,
        historyText,
      });
      if (started) {
        clearCurrentSessionDraft();
        clearComposerExtras();
      }
      return;
    }
    if (route.kind === 'turn_steer') {
      if (!sid) {
        toast({ kind: 'err', text: '请先在运行中的会话里使用 /turn' });
        return;
      }
      if (!busy || !activeTurnId) {
        toast({ kind: 'err', text: '当前没有可插话的运行中回合' });
        return;
      }
      if (!route.guidance && !hasExtras) {
        toast({ kind: 'err', text: '用法：/turn <插话内容>' });
        return;
      }
      if (composerSubmitting) return;

      const targetSid = sid;
      const expectedTurnId = activeTurnId;
      const interruptRequestKey = `${targetSid}\u0000${expectedTurnId}`;
      if (turnInterruptInFlightRef.current.has(interruptRequestKey)) return;
      const steerPayload = {
        ...payload,
        text: route.guidance,
        ...(payload.composer_content ? { composer_content: composerContentForGuidance(payload.composer_content) } : {}),
        expected_turn_id: expectedTurnId,
        client_message_id:
          `turn-${targetSid}-${Date.now()}-${Math.random().toString(36).slice(2, 8)}`,
      };
      turnInterruptInFlightRef.current.add(interruptRequestKey);
      setComposerSubmitting(true);
      const promotedBy = steerPayload.client_message_id;
      // 首页草稿里的粘贴文件块先导入成会话附件(唯一导入点),再提交插话。
      materializeWorkspaceDraftPastes(targetSid, steerPayload)
        // eslint-disable-next-line no-shadow -- 导入后的请求体就是要提交的插话
        .then((steerPayload) => {
          // 打断被接受时,这个回合里还没读到的插话气泡会一并提成后续回合:先标记,
          // 回合结束的回退才不会把它们转回排队。
          updateQueueState((prev) => markSessionSteersPromoted(prev, targetSid, {
            turnId: expectedTurnId, by: promotedBy,
          }));
          return api.interruptTurn(targetSid, withDetailPanel(targetSid, steerPayload))
            .then(() => {
              // cwd 历史只记编辑器文本(带 /turn 前缀),不含内联粘贴块正文 —— 否则翻回
              // 这条历史时整段(含 /turn)被折叠成粘贴块,发出去就不再是插话。
              if (historyText.trim()) recordInputHistory(historyText);
              if (clearCurrentSessionDraft({ expectedText: submittedComposerText, expectedContent: submittedComposerContent })) clearComposerExtras();
              toast({ kind: 'ok', text: '插话已提交，正在打断当前回合' });
            });
        })
        .catch((e) => {
          updateQueueState((prev) => cancelSteersPromotedBy(prev, promotedBy));
          if (sidRef.current === targetSid && !transcript.getState().busy) releaseSteersAfterTurn();
          toast({ kind: 'err', text: '插话提交失败:' + (e?.message || '未知错误') });
        })
        .finally(() => {
          turnInterruptInFlightRef.current.delete(interruptRequestKey);
          setComposerSubmitting(false);
          restoreChatInputFocusSoon(false);
        });
      return;
    }
    const isBuiltin = !hasExtras && route.kind === 'builtin';
    if (!isBuiltin || hasExtras) {
      setTailFollowFromAction({ type: 'new_turn' });
      // 新一轮对话开始:上一轮的玻璃 dock(变更汇总 + todo 环)自动收起,
      // 本轮产生新变更 / todo 更新后按签名机制重现。
      dockAutoDismissRef.current();
    }
    // 提问挂起期间没有插话入口:composer dock 被提问框整体替换(方案 A),
    // 输入框不渲染,submit 只可能来自「没有待答问题」的那一帧渲染。这里不做
    // 提问插话分支,避免在不可达路径上保留第二套提问收尾逻辑。
    if (!sid) {
      // 自动新建会话。普通消息由 daemon auto_start 接管;builtin 先创建
      // 空会话,再走专门 command endpoint。
      const trimmed = String(payload.text || '').trim();
      if ((!trimmed && !hasExtras) || homeSubmitting || composerSubmitting) return;
      const submittedHomeDraftWorkspaceHash = homeDraftWorkspaceHash;
      const submittedHomeDraftText = homeComposerDraft(homeComposerDrafts, homeDraftWorkspaceHash);
      // GitSessionPill 的 worktree 意图:命中时改走 auto_start:false +
      // 首条消息携带 worktree 字段(daemon 在入队前创建并切 cwd)。
      // builtin(/init 等)不带 worktree —— 意图只作用于普通消息。
      const worktreeIntent = !isBuiltin
        ? buildWorktreeIntent({ ...gitPillIntentRef.current, sessionStarted: false })
        : null;
      const explicitHomeSend = !isBuiltin && (hasExtras || hasSwarmMode || !!worktreeIntent || !!payload.composer_content);
      const createOptions = explicitHomeSend
        ? { auto_start: false }
        : sessionCreateOptionsForText(payload.text);
      let sessionCreated = false;
      let createdSessionId = '';
      const sessionStartToken = {};
      setComposerSubmitting(true);
      createHomeComposerSession(payload.text, {
        sessionStart: { token: sessionStartToken, worktree: !!worktreeIntent },
        createOptions,
        firstUserMessageText: !isBuiltin ? payload.text : '',
        firstUserMessageContent: !isBuiltin ? payload.composer_content : null,
        firstUserMessageAttachments: !isBuiltin ? activeAttachments : [],
        preserveExtras: hasExtras || hasSwarmMode || !!payload.composer_content,
        // 标题种子只用编辑器文本(截 200 字符),没有就用第一个粘贴块的标题:payload.text
        // 里拼着内联块的正文,不能拿来当标题。
        title: sessionTitleSeedForPayload(payload) || (hasPendingAttachments
          ? (activeAttachments[0]?.name || '附件消息')
          : ''),
      })
        .then(async (created) => {
          const id = created?.id;
          if (!id) return;
          sessionCreated = true;
          createdSessionId = id;
          const materializedAttachments = pendingAttachmentFiles.length > 0
            ? await persistMediaFilesToSession(id, pendingAttachmentFiles)
            : [];
          const materializedPayload = payloadWithAttachmentIds(payload, materializedAttachments);
          if (!isBuiltin && materializedPayload.composer_content) {
            setPendingNewSessionFirstUserMessage((pending) => pending?.sessionId === id
              ? createPendingNewSessionFirstUserMessage({
                  sessionId: id,
                  text: materializedPayload.text,
                  composerContent: materializedPayload.composer_content,
                  attachments: materializedAttachments,
                  timestampMs: pending.item.ts,
                })
              : pending);
          }
          if (isBuiltin) {
            // 会话已经建好;命令自己可能跑很久(有各自的进度反馈),不归这层遮罩管。
            sessionStartMask.end(sessionStartToken);
            await sendInputOrBuiltin(id, materializedPayload);
          } else if (explicitHomeSend) {
            applyEvent({ type: 'busy_changed', payload: { busy: true } }, { emitEffects: false });
            const sendPayload = worktreeIntent
              ? { ...materializedPayload, worktree: worktreeIntent }
              : materializedPayload;
            const queued = await sendInputOrBuiltin(id, sendPayload);
            if (worktreeIntent) {
              setLocalWorktree({
                sid: id,
                name: queued?.worktree?.name || `ses-${id}`,
                branch: queued?.worktree?.branch || '',
                path: queued?.worktree?.path || '',
              });
              const noWorkspace = !!created?.target?.noWorkspace;
              notifySessionListChanged({
                reason: 'worktree-created',
                sessionId: id,
                workspaceHash: noWorkspace
                  ? ''
                  : (created?.response?.workspace_hash || created?.target?.hash || ''),
                noWorkspace,
              });
            }
          }
          if (historyText.trim()) recordInputHistory(historyText);
          if (isBuiltin || explicitHomeSend) {
            setAcceptedHomeSubmission({
              sessionId: id,
              text: submittedComposerText,
              content: submittedComposerContent,
              clearExtras: hasExtras || hasSwarmMode,
            });
          }
          onHomeComposerDraftAccepted?.(
            submittedHomeDraftWorkspaceHash,
            submittedHomeDraftText,
            api,
          );
        })
        .catch((e) => {
          if (explicitHomeSend && createdSessionId) {
            setPendingNewSessionFirstUserMessage((pending) => (
              pending?.sessionId === createdSessionId ? null : pending
            ));
          }
          if (explicitHomeSend) {
            applyEvent({ type: 'busy_changed', payload: { busy: false } }, { emitEffects: false });
          }
          toast({
            kind: 'err',
            text: (sessionCreated ? '发送失败:' : '新建会话失败:') + (e.message || ''),
          });
        })
        .finally(() => {
          sessionStartMask.end(sessionStartToken);
          setComposerSubmitting(false);
          restoreChatInputFocusSoon(false);
        });
      return;
    }
    if (composerSubmitting) return fail();
    // 用户再次主动发送 / 排队 = 解除「中断回合」带来的队列暂停:这条新消息先走,
    // 排队里的旧消息在它之后照常出队(与卡片栈上的「继续」同义)。
    const liveTranscript = transcript.getState();
    updateQueueState((prev) => resumeQueuedInput(prev, sid, {
      afterAbortTurnId: liveTranscript.abortPending
        ? (liveTranscript.abortTurnId || 'pending-stop') : '',
    }));
    if ((liveTranscript.busy || liveTranscript.abortPending) && !isBuiltin) {
      // 回复中:Enter / 发送按钮 = 插话(插进当前回合,模型下一步读到,先画在对话末尾);
      // Ctrl+Enter = 排到回合结束。设置里「后续消息处理方式」选排队时两者对调(busySendAction)。
      // 正在停止时只能排队。
      const queuedId = enqueueInput(payload);
      if (!queuedId) return fail();
      const steerTurnId = String(liveTranscript.activeTurnId || activeTurnId || '');
      const steer = busySendAction(sendMode, busySendMode) === 'steer';
      if (queuedId && steer && liveTranscript.busy && !liveTranscript.abortPending && steerTurnId) {
        setTailFollowFromAction({ type: 'new_turn' });
        steerQueuedInput(queuedId, steerTurnId);
      }
      clearCurrentSessionDraft();
      clearComposerExtras();
      restoreChatInputFocusSoon(false);
      settleAnnotations('sent');
      return { ok: true, status: 'queued' };
    }
    const targetSid = sid;
    restoreComposerFocusAfterSubmitRef.current = true;
    setComposerSubmitting(true);
    if (!isBuiltin) {
      applyEvent({ type: 'busy_changed', payload: { busy: true } }, { emitEffects: false });
    }
    // 空会话的首条消息:GitSessionPill 勾了 worktree 时随消息带创建意图。
    const sessionWorktreeIntent = !isBuiltin
      ? buildWorktreeIntent({
          ...gitPillIntentRef.current,
          sessionStarted: sessionStartedRef.current,
        })
      : null;
    const sessionSendPayload = sessionWorktreeIntent
      ? { ...payload, worktree: sessionWorktreeIntent }
      : { ...payload };
    if (!isBuiltin) {
      // 批注发送复用组装阶段定下的 id，超时自查和重试都认它。
      sessionSendPayload.client_message_id = clientMessageId ||
        `input-${targetSid}-${globalThis.crypto?.randomUUID?.() || `${Date.now()}-${Math.random().toString(36).slice(2)}`}`;
    }
    // 空会话的首条消息要先建 worktree:同样可能等很久。
    const sessionStartToken = sessionWorktreeIntent
      ? sessionStartMask.begin({ worktree: true, sessionId: targetSid })
      : null;
    const delivery = annotationSettle
      ? annotationSendOutcome({
          api,
          sessionId: targetSid,
          clientMessageId: sessionSendPayload.client_message_id,
          send: sendInputOrBuiltin(targetSid, sessionSendPayload),
        })
      : sendInputOrBuiltin(targetSid, sessionSendPayload).then((value) => ({ status: 'accepted', value }));
    return delivery
      .then((outcome) => {
        if (outcome.status === 'lost') {
          // 自查没查到：批注退回待发，提示可重试；这条消息本身也不当已接受。
          settleAnnotations('failed');
          toast({ kind: 'err', text: '发送未确认，批注已退回待发，可重试' });
          if (sidRef.current === targetSid) {
            applyEvent({ type: 'busy_changed', payload: { busy: false } }, { emitEffects: false });
          }
          return { ok: false, status: 'lost', error: '发送未确认，批注已退回待发，可重试' };
        }
        if (outcome.status === 'unknown') {
          // 自查本身失败：不回滚，交给用户决定重试还是撤销。
          toast({ kind: 'info', text: '没有收到发送确认，消息可能仍在发送中' });
          settleAnnotations('unknown');
          return { ok: false, status: 'unknown', error: '没有收到发送确认，消息可能仍在发送中' };
        }
        settleAnnotations('sent');
        const queued = outcome.value;
        if (!isBuiltin && sidRef.current === targetSid) {
          applyEvent(acceptedUserInputEvent(sessionSendPayload), { emitEffects: false });
        }
        if (sessionWorktreeIntent) {
          setLocalWorktree({
            sid: targetSid,
            name: queued?.worktree?.name || `ses-${targetSid}`,
            branch: queued?.worktree?.branch || '',
            path: queued?.worktree?.path || '',
          });
          const noWorkspace = !!(ref?.noWorkspace || ref?.no_workspace);
          notifySessionListChanged({
            reason: 'worktree-created',
            sessionId: targetSid,
            workspaceHash: noWorkspace
              ? ''
              : (ref?.workspaceHash || ref?.workspace_hash || ''),
            noWorkspace,
          });
        }
        if (historyText.trim()) recordInputHistory(historyText);
        if (sidRef.current === targetSid && clearCurrentSessionDraft({ expectedText: submittedComposerText, expectedContent: submittedComposerContent })) clearComposerExtras();
        return { ok: true, status: outcome.status, value: outcome.value };
      })
      .catch((e) => {
        settleAnnotations('failed');
        toast({ kind: 'err', text: '发送失败:' + (e.message || '') });
        if (sidRef.current === targetSid) {
          applyEvent({ type: 'busy_changed', payload: { busy: false } }, { emitEffects: false });
        }
        return { ok: false, error: '发送失败:' + (e.message || '') };
      })
      .finally(() => {
        if (sessionStartToken) sessionStartMask.end(sessionStartToken);
        setComposerSubmitting(false);
      });
  });

  // 批注容器：会话级待发集合。页签那边只上报快照，这里只读。
  const annotationBox = useMemo(() => annotationOutboxFor(sid, api), [sid, api]);
  const annotationState = useAnnotationOutbox(annotationBox);

  // 唯一的发送组装点（Q35）：输入框正文 + 会话内全部待发批注，发成一条消息。
  // 输入框发送按钮、页内工具栏、浮窗 Ctrl+Enter 三条路径最后都落到这里。
  const annotationRetryRef = useRef(null);
  // 上传整屏图和等发送回执都要时间。这期间三个入口再触发一次,会把同一批
  // 批注再组装、再入队一遍(回复中尤其明显:两次都走插话)。
  const annotationSubmitInFlightRef = useRef(false);
  const submitWithAnnotations = useStableCallback(async (text, { sendMode = 'send' } = {}) => {
    const targetSid = sidRef.current;
    const value = typeof text === 'string' ? text : composerValueRef.current;
    const records = annotationBox?.pendingRecords() || [];
    if (!records.length) {
      return (await submit(value, { sendMode })) || { ok: false, error: '发送失败' };
    }
    if (!targetSid) return { ok: false, error: '请先打开一个对话再发送批注' };
    const submissionText = composerContentSubmissionText(composerContentRef.current) || value;
    // 内置命令（/compact、/model、/btw 等）和分叉发送带不了批注。这类输入照常
    // 执行，批注留在待发列表；否则会先上传整屏图、再报「批注未发出」，命令
    // 本身也没执行，用户得先把批注发掉或删光才能用命令。
    const annotationRoute = inputRouteForPayload({
      text: submissionText, composer_content: composerContentRef.current,
    });
    if (sendMode === 'fork' || annotationRoute.kind !== 'message') {
      return (await submit(value, { sendMode })) || { ok: false, error: '发送失败' };
    }
    if (annotationSubmitInFlightRef.current) return { ok: false, error: '批注正在发送' };
    annotationSubmitInFlightRef.current = true;
    try {
      // 组装前输入框里的原文。上传期间用户接着打的字不属于这次发送,
      // 发送成功后的清理拿这份快照比对,不会把新打的字一起清掉。
      const submittedDraft = { text: composerValueRef.current, content: composerContentRef.current };
      let prepared;
      try {
        prepared = await prepareAnnotationSubmission({
          sessionId: targetSid,
          text: submissionText,
          records,
          outbox: annotationBox,
          api,
          retry: annotationRetryRef.current,
        });
      } catch (error) {
        const message = localizedAnnotationSendError(error?.message || error);
        toast({ kind: 'err', text: message });
        return { ok: false, error: message };
      }
      annotationRetryRef.current = { cacheKey: prepared.cacheKey, prepared };
      // 上传期间切到了别的会话:submit 发往当前会话,不能把这批批注带过去。
      if (sidRef.current !== targetSid) {
        return { ok: false, error: '批注未发出，仍在待发列表里，可重试' };
      }
      let result;
      try {
        result = await submit(prepared.text, {
          sendMode,
          extraAttachments: prepared.shotAttachments,
          extraContexts: prepared.contexts,
          clientMessageId: prepared.clientMessageId,
          submittedDraft,
          annotationSettle: (status) => {
            if (status === 'sent') {
              // 撤销窗口里那条已删的记录不在这次发送里,原生存储那份要照常
              // 删掉,否则下次打开页面它会回到待发列表。撤销入口同时收起。
              commitPendingAnnotationRemoval();
              setAnnotationUndoEpoch((epoch) => epoch + 1);
              annotationRetryRef.current = null;
              prepared.settle(true);
            }
            else if (status === 'failed') {
              toast({ kind: 'err', text: '批注未发出，仍在待发列表里，可重试' });
            }
          },
        });
      } catch (error) {
        const message = localizedAnnotationSendError(error?.message || error);
        toast({ kind: 'err', text: message });
        return { ok: false, error: message };
      }
      if (result?.ok === false) return result;
      if (result?.ok !== true) return { ok: false, error: '发送失败' };
      annotationRetryRef.current = null;
      return { ok: true, annotations: records.length };
    } finally {
      annotationSubmitInFlightRef.current = false;
    }
  });

  // 面板窗口没有输入框:页内工具栏的「发送」交给主窗口那一处 submitWithAnnotations。
  const submitAnnotationsInHost = useStableCallback(() => (
    panelWindowRef.current?.requestIntent?.('submitAnnotations', [sidRef.current])
      ?? { ok: false, error: '没有连上主窗口' }
  ));
  useEffect(() => {
    if (!sid) return undefined;
    return registerAnnotationSubmitter(sid, panelWindowRole === 'panel' ? submitAnnotationsInHost : submitWithAnnotations);
  }, [panelWindowRole, sid, submitAnnotationsInHost, submitWithAnnotations]);
  useEffect(() => {
    if (panelWindowRole !== 'panel') return undefined;
    return setAnnotationObserveRelay((sessionId, report) => {
      panelWindowRef.current?.sendIntent?.('annotationObserve', [sessionId, report]);
    });
  }, [panelWindowRole]);

  const annotationGroups = useMemo(() => {
    const groups = new Map();
    for (const page of annotationState.pages) {
      if (!page.count) continue;
      groups.set(page.id, { ...page, records: [] });
    }
    for (const record of annotationState.records) {
      groups.get(record.pageId)?.records.push(record);
    }
    return [...groups.values()];
  }, [annotationState]);

  // 删除待发批注：本地立即摘掉，原生存储的删除延后到撤销窗口结束，
  // 否则撤销后下一次快照会把记录抹掉。撤销槽只有最近一条：窗口在下一次
  // 删除、发送成功、卸载或到时（ANNOTATION_UNDO_WINDOW_MS）时结束。
  const pendingAnnotationRemovalRef = useRef(null);
  const annotationRemovalTimerRef = useRef(null);
  // 发送成功会提前结束撤销窗口，待发卡片据此收起「撤销」。
  const [annotationUndoEpoch, setAnnotationUndoEpoch] = useState(0);
  const commitPendingAnnotationRemoval = useStableCallback(() => {
    if (annotationRemovalTimerRef.current) clearTimeout(annotationRemovalTimerRef.current);
    annotationRemovalTimerRef.current = null;
    const pending = pendingAnnotationRemovalRef.current;
    pendingAnnotationRemovalRef.current = null;
    if (!pending?.pageId || !pending.id) return;
    void runPageAnnotationCommand(pending.pageId, {
      action: 'remove', document_id: '', record_ids: [pending.id],
    }).catch(() => {});
  });
  useEffect(() => () => commitPendingAnnotationRemoval(), [commitPendingAnnotationRemoval]);

  const [editingAnnotation, setEditingAnnotation] = useState(null);
  // 切到批注所在的页签、进入批注模式重新选中。浏览器页签在面板窗口里时由那边做。
  const editAnnotationHere = useStableCallback(async (record) => {
    if (!record || typeof record !== 'object') return { ok: false, error: '无法回到该页面' };
    if (panelWindowRole === 'panel') focusPanelWindow(window);
    return requestAnnotationEdit(record.pageId, record, {
      url: record.pageUrl,
      pages: sessionBrowserPages,
      tabs: previewTabs,
      activate: (pageId) => showBrowserPage(pageId),
    });
  });
  const editAnnotationRecord = useStableCallback(async (record) => {
    const result = panelWindowRole === 'host' && panelWindowBrowser
      ? await panelWindow.requestIntent('editAnnotation', [record])
      : await editAnnotationHere(record);
    if (result?.ok !== false) return;
    if (result.reason === 'missing_page'
        || result.error === 'Annotation target is invalid'
        || result.error === 'Unknown annotation'
        || result.error === 'Annotation page is unavailable') {
      // 页签还开着但目标已没了：退化成只改文字（与页面已关闭同一形态）。
      setEditingAnnotation(result.reason === 'missing_page' || result.error === 'Annotation page is unavailable'
        ? { ...record, state: 'orphan' }
        : record);
      return;
    }
    toast({ kind: 'err', text: result.error || '无法回到该页面' });
  });

  const deleteAnnotationRecord = useStableCallback((record) => {
    if (!record?.id) return;
    const removed = annotationBox?.remove(record.id);
    if (!removed) return;
    // 上一条的撤销窗口到此结束，不管这一条在不在活页签上。
    commitPendingAnnotationRemoval();
    const page = annotationState.pages.find((item) => item.id === record.pageId);
    // 已关闭页签的记录只在本地这份清单里，没有原生存储可删。
    if (page?.closed || !record.pageId) return;
    pendingAnnotationRemovalRef.current = { pageId: record.pageId, id: record.id };
    // 比卡片上「撤销」消失的时刻稍晚一点提交，避免卡在同一毫秒的撤销落空。
    annotationRemovalTimerRef.current = setTimeout(
      commitPendingAnnotationRemoval, ANNOTATION_UNDO_WINDOW_MS + 500);
  });

  const restoreAnnotationRecord = useStableCallback((record) => {
    if (!record?.id) return;
    if (pendingAnnotationRemovalRef.current?.id === record.id) {
      if (annotationRemovalTimerRef.current) clearTimeout(annotationRemovalTimerRef.current);
      annotationRemovalTimerRef.current = null;
      pendingAnnotationRemovalRef.current = null;
    }
    annotationBox?.restore(record);
  });

  const drainQueuedInput = useStableCallback(() => {
    const targetSid = sidRef.current;
    if (!targetSid || busy || drainRef.current || sessionRuntimeUnavailable) return;
    const current = transcript.getState();
    if (current.busy || current.abortPending || current.loadState !== 'loaded') return;
    // 取出待发送项与标记 sending 在同一次提交内完成,避免这中间的取消/编辑被
    // 一份过期快照覆盖。drainRef 仍在提交之前置位,保持原来的重入保护顺序。
    drainRef.current = true;
    let queuedItem = null;
    queueStore.commit((prev) => {
      // 先和对话对一遍:已经在对话里的消息(按 client_message_id)不能再发一次。下面那个
      // 按 items 完成排队项的 effect 排在出队之后,同一帧里它还没来得及写完成标记。
      const settled = completeQueuedInputsForTranscript(prev, targetSid, current.items);
      queuedItem = nextQueuedInput(settled, targetSid);
      return queuedItem ? markQueuedInputSending(settled, queuedItem.queued.id) : settled;
    });
    if (!queuedItem) {
      drainRef.current = false;
      return;
    }
    setTailFollowFromAction({ type: 'new_turn' });
    const queuedPayload = queuedItem.queued?.payload || queuedItem.content;
    const queuedIsBuiltin = !payloadHasExtras(queuedPayload) &&
      inputRouteForPayload(typeof queuedPayload === 'string' ? { text: queuedPayload } : queuedPayload).kind === 'builtin';
    const sendPayload = queuedIsBuiltin
      ? queuedPayload
      : (queuedInputRequestPayload(queuedItem) || queuedPayload);
    if (!queuedIsBuiltin) {
      applyEvent({ type: 'busy_changed', payload: { busy: true } }, { emitEffects: false });
    }
    sendInputOrBuiltin(targetSid, sendPayload)
      .then(() => {
        if (!queuedIsBuiltin && sidRef.current === targetSid) {
          const acceptedEvent = acceptedQueuedInputEvent(queuedItem);
          if (acceptedEvent) applyEvent(acceptedEvent, { emitEffects: false });
        }
        updateQueueState((prev) => markQueuedInputCompleted(prev, queuedItem.queued.id));
      })
      .catch((e) => {
        const message = e?.message || '发送失败';
        if (!queuedIsBuiltin && sidRef.current === targetSid) {
          applyEvent({ type: 'busy_changed', payload: { busy: false } }, { emitEffects: false });
        }
        updateQueueState((prev) => markQueuedInputFailed(prev, queuedItem.queued.id, message));
        toast({ kind: 'err', text: '排队发送失败:' + message });
      })
      .finally(() => {
        drainRef.current = false;
      });
  });

  const prevBusyRef = useRef(busy);
  // 已经按加载完成的记录对过插话的会话;切走时清空,切回来加载完成后再对一次。
  const steerSettledSessionRef = useRef('');
  useEffect(() => {
    const wasBusy = prevBusyRef.current;
    prevBusyRef.current = busy;
    // 读 store 而不是这一帧的渲染值:切会话后的第一帧,渲染拿到的还是上一个会话的状态。
    const loadedSid = sid && transcript.getState().loadState === 'loaded' ? sid : '';
    const justLoaded = !!loadedSid && steerSettledSessionRef.current !== loadedSid;
    steerSettledSessionRef.current = loadedSid;
    // 回合刚结束:没被模型读到的插话先转回排队,下面的暂停 / 出队判断把它们算进去。
    if (wasBusy && !busy) releaseSteersAfterTurn();
    // 刚切回这个会话:离开期间插话所属的回合可能已经结束。已经在对话里的算完成;
    // 回合不在了又找不到消息的转回排队并暂停,不自动重发。
    if (justLoaded) releaseSteersAfterTurn({ unconfirmed: true });
    // 切会话瞬间 transcript 会 reset 成 busy=false + loadState=loading。
    // 在 loaded 之前禁止 drain,否则排队卡片会在还在运行的会话上被误发并消失。
    if (!shouldDrainQueuedInput({
      sessionId: sid,
      busy,
      loadState: transcriptLoadState,
      // 读最新的队列状态:上面的对账可能刚把队列暂停,这一帧的渲染值还没跟上。
      paused: isQueuedInputPaused(queueStore.getState(), sid),
    })) {
      return;
    }
    // 回合是被中断收尾的:排队消息不能替用户「继续」,转入暂停等用户明确操作。
    // 本端点停止已在 abort() 里先行暂停;这里兜住 TUI / 其它客户端 / IM 通道
    // 发起的中断 —— 它们只以 outcome=aborted 的 busy_changed / done 到达。
    if (wasBusy && shouldPauseQueuedInputAfterAbort({
      state: queueStore.getState(),
      sessionId: sid,
      lastTurnOutcome,
      turnId: lastTerminalTurnId,
    })) {
      updateQueueState((prev) => pauseQueuedInput(prev, sid));
      return;
    }
    if (wasBusy || !hasSendingQueuedInput(queueState, sid)) {
      drainQueuedInput();
    }
    // drainQueuedInput 身份稳定;它读到的这些值仍要列出,保持原来「会话恢复可用等变化时
    // 再试一次出队」的时机(原先靠回调身份变化触发)。
    // abortPending:停止确认到达后要再试一次。以前每次对话更新都会换一份队列状态、顺带
    // 重跑这里;现在队列没变化就不换,这个时机要自己列出来。
  }, [abortPending, applyEvent, busy, drainQueuedInput, lastTurnOutcome, lastTerminalTurnId, queueState, queueStore,
    sessionRuntimeUnavailable, sid, transcript.getState, transcriptLoadState, updateQueueState]);

  useEffect(() => {
    if (!sid || items.length === 0) return;
    // 整轮遍历与写回必须在同一次提交内:拆成"先读引用、后写回"时,这中间新入队
    // 的消息会被这份过期快照覆盖掉。producer 返回同一对象时 store 自动跳过。
    updateQueueState((prev) => completeQueuedInputsForTranscript(prev, sid, items));
  }, [items, sid, updateQueueState]);

  const abort = useStableCallback(() => {
    if (!sid) return;
    const current = transcript.getState();
    if (!current.busy || current.abortPending) return;
    if (!connection.sendAbort(sid)) {
      toast({ kind: 'err', text: '停止请求发送失败，连接恢复后请重试' });
      return;
    }
    playThemeSound('stop');
    // 请求成功发出后保持 busy，等待服务端确认，期间新输入仍进入可见队列。
    updateQueueState((prev) => pauseQueuedInput(prev, sid));
    applyEvent({
      type: 'turn_abort_requested',
      payload: { turn_id: current.activeTurnId },
      timestamp_ms: Date.now(),
    }, { emitEffects: false });
  });

  const stopCurrentWork = useStableCallback(() => {
    if (!sid || !busy) return;
    // 首条消息还没被接受(busy 只是界面先行置位):此时没有回合可停。
    if (sessionStartMask.isBlocking()) return;
    abort();
  });

  useEffect(() => {
    const onDisconnect = () => {
      if (!transcript.getState().abortPending) return;
      applyEvent({ type: 'turn_abort_failed' }, { emitEffects: false });
      toast({ kind: 'err', text: '连接已断开，停止状态尚未确认' });
    };
    connection.addEventListener('disconnect', onDisconnect);
    return () => connection.removeEventListener('disconnect', onDisconnect);
  }, [applyEvent, transcript.getState]);

  const runGoalCommand = useStableCallback(async (action, objective = '') => {
    if (!sid) throw new Error('当前会话不可用');
    const commandLabels = {
      edit: '编辑目标',
      pause: '暂停目标',
      resume: '恢复目标',
      clear: '清除目标',
    };
    const label = commandLabels[action];
    if (!label) throw new Error('不支持的目标操作');
    const args = action === 'edit' ? `edit ${objective}` : action;
    try {
      return await executeBuiltinCommand(sid, {
        name: 'goal',
        args,
        display_text: `/goal ${args}`,
      });
    } catch (error) {
      toast({ kind: 'err', text: `${label}失败：${error?.message || '未知错误'}` });
      throw error;
    }
  });

  const editGoal = useStableCallback(
    (objective) => runGoalCommand('edit', objective),
  );
  const changeGoalStatus = useStableCallback(
    (action) => runGoalCommand(action),
  );
  const clearGoal = useStableCallback(
    () => runGoalCommand('clear'),
  );

  const selectHomeModel = useStableCallback(async (name) => {
    const nextName = String(name || '');
    const previousName = String(homeModelName || '');
    if (!nextName || nextName === previousName || modelRefreshing || modelSwitching || reasoningSwitching) return;
    setHomeModelName(nextName);
    // Managed profiles exist only for this account. New session creation already
    // sends the selected name. Keep the user's persisted local default intact;
    // only remember the choice for「新会话沿用上次选择的模型」(fails quietly).
    if (modelOptions.some(option => option.managed && option.name === nextName)) {
      void api.rememberSelectedModel?.(nextName)?.catch?.(() => {});
      return;
    }
    setModelSwitching(true);
    try {
      const state = await api.setDefaultModel(nextName);
      const confirmedName = String(state?.default_model_name || state?.name || nextName);
      setHomeModelName(confirmedName || nextName);
      toast({ kind: 'ok', text: '默认模型已设为 ' + (confirmedName || nextName) });
    } catch (e) {
      setHomeModelName(previousName);
      toast({ kind: 'err', text: '默认模型设置失败:' + (e?.message || '') });
    } finally {
      setModelSwitching(false);
    }
  });

  const switchSessionModel = useStableCallback(async (name) => {
    const nextName = String(name || '');
    const currentName = selectedModelName(modelState);
    if (!sid || !nextName || nextName === currentName || modelSwitching || reasoningSwitching) return;
    const targetSid = sid;
    setPendingModel({ sid: targetSid, name: nextName });
    setModelSwitching(true);
    try {
      const nextState = normalizeModelState(await api.switchModel(targetSid, nextName));
      // 等待期间可能已经切到别的会话:结果只属于 targetSid。
      if (sidRef.current === targetSid) setModelState(nextState);
      toast({ kind: 'ok', text: '已切换到 ' + modelDisplayLabel(nextState, nextName) });
    } catch (e) {
      toast({ kind: 'err', text: '模型切换失败:' + (e?.message || '') });
    } finally {
      if (sidRef.current === targetSid) {
        setPendingModel(null);
        setModelSwitching(false);
      }
    }
  });

  const changeComposerModel = useStableCallback((name) => {
    if (sid) void switchSessionModel(name);
    else void selectHomeModel(name);
  });

  useEffect(() => {
    setHomeReasoningEffort(null);
  }, [homeModelName, sid]);

  useEffect(() => {
    const selected = modelOptions.find((option) => option.name === homeModelName);
    setHomeReasoningEffort((current) => composerReasoningOptions(selected, current)?.selectedEffort ?? null);
  }, [homeModelName, modelOptions]);

  const changeComposerReasoning = useStableCallback(async (effort) => {
    if (homeSubmitting || composerSubmitting || reasoningSwitching || modelSwitching || modelRefreshing) return;
    const selected = sid ? modelState : modelOptions.find((option) => option.name === homeModelName);
    const choices = composerReasoningOptions(selected, sid ? undefined : homeReasoningEffort);
    if (!choices || !choices.items.some((item) => item.effort === effort)) return;
    if (!sid) {
      setHomeReasoningEffort(effort);
      return;
    }
    const targetSid = sid;
    const request = ++reasoningRequestRef.current;
    setReasoningSwitching(true);
    try {
      const state = await api.setSessionReasoning(targetSid, effort);
      if (sidRef.current === targetSid && reasoningRequestRef.current === request) {
        setModelState(normalizeModelState(state));
      }
    } catch (error) {
      if (sidRef.current === targetSid && reasoningRequestRef.current === request) {
        toast({ kind: 'err', text: '思考深度设置失败：' + (error?.message || '') });
      }
    } finally {
      if (sidRef.current === targetSid && reasoningRequestRef.current === request) setReasoningSwitching(false);
    }
  });

  const reasoningShortcutPending = useRef(false);
  const shortcutComposerVisible = () => !!inputRef.current?.getElement()?.getClientRects().length
    && !questionForView && permissionRequests.length === 0;
  const stepReasoning = (direction) => {
    if (!shortcutComposerVisible()) return false;
    if (reasoningShortcutPending.current) return;
    const model = sid ? modelState : modelOptions.find((option) => option.name === homeModelName);
    const effort = nextReasoningEffort(model, direction, sid ? undefined : homeReasoningEffort);
    if (!effort) return;
    reasoningShortcutPending.current = true;
    void changeComposerReasoning(effort).finally(() => { reasoningShortcutPending.current = false; });
  };
  useAppShortcuts({
    focusInput: () => { if (!shortcutComposerVisible()) return false; inputRef.current.focus(); },
    stop: () => {
      if (!shortcutComposerVisible() || !busy || abortPending) return false;
      stopCurrentWork();
    },
    reasoningUp: () => stepReasoning(1),
    reasoningDown: () => stepReasoning(-1),
  });

  const switchHomeDefaultPermissionMode = useStableCallback(async (mode) => {
    const nextMode = normalizePermissionMode(mode);
    if (nextMode === permissionMode || permissionSwitching) return;
    const before = permissionRead;
    permissionRevision.current += 1;
    recordPermissionMode('', nextMode);
    setPermissionSwitching(true);
    try {
      const state = await api.setDefaultPermissionMode(nextMode);
      const confirmedMode = normalizePermissionMode(state?.mode || nextMode);
      recordPermissionMode('', confirmedMode);
      toast({ kind: 'ok', text: '默认权限模式已设为 ' + permissionModeOption(confirmedMode).label });
    } catch (e) {
      restorePermissionMode('', before);
      toast({ kind: 'err', text: '默认权限模式设置失败:' + (e?.message || '') });
    } finally {
      if (!sidRef.current) setPermissionSwitching(false);
    }
  });

  const switchPermissionMode = useStableCallback(async (mode) => {
    const nextMode = normalizePermissionMode(mode);
    if (!sid || nextMode === permissionMode || permissionSwitching) return;
    const targetSid = sid;
    const before = permissionRead;
    permissionRevision.current += 1;
    recordPermissionMode(targetSid, nextMode);
    setPermissionSwitching(true);
    try {
      const state = await api.setSessionPermissionMode(targetSid, nextMode);
      const confirmedMode = normalizePermissionMode(state?.mode || nextMode);
      recordPermissionMode(targetSid, confirmedMode);
      onPermissionModeChanged?.({ sessionId: targetSid, mode: confirmedMode });
      toast({ kind: 'ok', text: '权限模式已切换为 ' + permissionModeOption(confirmedMode).label });
    } catch (e) {
      restorePermissionMode(targetSid, before);
      toast({ kind: 'err', text: '权限模式切换失败:' + (e?.message || '') });
    } finally {
      if (sidRef.current === targetSid) setPermissionSwitching(false);
    }
  });

  const changeComposerPermissionMode = useStableCallback((mode) => {
    if (sid) void switchPermissionMode(mode);
    else void switchHomeDefaultPermissionMode(mode);
  });

  useLayoutEffect(() => {
    const element = layoutRef.current;
    if (!element) return undefined;
    const measure = () => {
      setLayoutWidth(Math.ceil(element.getBoundingClientRect().width || 0));
    };
    measure();
    if (typeof ResizeObserver === 'undefined') return undefined;
    const observer = new ResizeObserver(measure);
    observer.observe(element);
    return () => observer.disconnect();
  }, [sid]);

  const startSidePanelResize = useStableCallback((event) => {
    if (!showSidePanel || !onSidePanelResize) return;
    if (event.button != null && event.button !== 0) return;
    if (sidePanelResizeActiveRef.current) return;
    sidePanelResizeActiveRef.current = true;
    event.preventDefault();
    const contentWidth = layoutRef.current?.getBoundingClientRect().width || 0;
    const startX = event.clientX;
    const startWidth = sidePanelWidth;
    document.body.classList.add('ace-resizing');
    if (event.pointerId != null) event.currentTarget.setPointerCapture?.(event.pointerId);

    const onMove = (moveEvent) => {
      onSidePanelResize(startWidth + startX - moveEvent.clientX, contentWidth);
    };
    const onStop = () => {
      sidePanelResizeActiveRef.current = false;
      document.body.classList.remove('ace-resizing');
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onStop);
      window.removeEventListener('pointercancel', onStop);
      window.removeEventListener('mousemove', onMove);
      window.removeEventListener('mouseup', onStop);
    };

    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onStop, { once: true });
    window.addEventListener('pointercancel', onStop, { once: true });
    window.addEventListener('mousemove', onMove);
    window.addEventListener('mouseup', onStop, { once: true });
  });

  const onSidePanelHandleKeyDown = useStableCallback((event) => {
    if (!onSidePanelResize) return;
    const step = event.shiftKey ? 32 : 12;
    if (event.key === 'ArrowLeft' || event.key === 'ArrowRight') {
      event.preventDefault();
      const delta = event.key === 'ArrowLeft' ? step : -step;
      const contentWidth = layoutRef.current?.getBoundingClientRect().width || 0;
      onSidePanelResize(sidePanelWidth + delta, contentWidth);
    }
  });

  const startPreviewPanelResize = useStableCallback((event) => {
    if (!onPreviewPanelResize) return;
    if (event.button != null && event.button !== 0) return;
    if (previewPanelResizeActiveRef.current) return;
    previewPanelResizeActiveRef.current = true;
    event.preventDefault();
    const contentWidth = layoutRef.current?.getBoundingClientRect().width || 0;
    const startX = event.clientX;
    const startWidth = renderedPreviewPanelWidthRef.current;
    document.body.classList.add('ace-resizing');
    if (event.pointerId != null) event.currentTarget.setPointerCapture?.(event.pointerId);

    const onMove = (moveEvent) => {
      onPreviewPanelResize(startWidth + startX - moveEvent.clientX, contentWidth);
    };
    const onStop = () => {
      previewPanelResizeActiveRef.current = false;
      document.body.classList.remove('ace-resizing');
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onStop);
      window.removeEventListener('pointercancel', onStop);
      window.removeEventListener('mousemove', onMove);
      window.removeEventListener('mouseup', onStop);
    };

    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onStop, { once: true });
    window.addEventListener('pointercancel', onStop, { once: true });
    window.addEventListener('mousemove', onMove);
    window.addEventListener('mouseup', onStop, { once: true });
  });

  const onPreviewPanelHandleKeyDown = useStableCallback((event) => {
    if (!onPreviewPanelResize) return;
    const step = event.shiftKey ? 32 : 12;
    if (event.key === 'ArrowLeft' || event.key === 'ArrowRight') {
      event.preventDefault();
      const delta = event.key === 'ArrowLeft' ? step : -step;
      const contentWidth = layoutRef.current?.getBoundingClientRect().width || 0;
      onPreviewPanelResize(renderedPreviewPanelWidthRef.current + delta, contentWidth);
    }
  });

  // fork: 调后端 POST /api/sessions/:id/fork,成功后切到新 session(同 ref)。
  // 失败弹 toast 不打断当前 session。新 session 不会自动启 turn,
  // 用户在新 session 自己输入消息才开始。
  // 切到刚分叉出的会话(同 ref)并通知侧栏刷新。beforePromote 在切换前拿到新会话的
  // 工作区 hash,给回填输入框之类的事用。
  const promoteForkedSession = useStableCallback((r, beforePromote) => {
    const noWorkspace = !!(ref?.noWorkspace || r?.no_workspace || r?.noWorkspace);
    const workspaceHash = noWorkspace ? '' : (r.workspace_hash || ref?.workspaceHash || '');
    const cwd = noWorkspace ? '' : (r.cwd || ref?.cwd || '');
    const workingCwd = r.working_cwd || r.cwd || ref?.workingCwd || ref?.cwd || '';
    const now = new Date().toISOString();
    const forkedSession = {
      ...r,
      id: r.session_id,
      active: true,
      status: 'idle',
      attention_state: 'read',
      read_state: 'read',
      no_workspace: noWorkspace,
      noWorkspace,
      workspace_hash: workspaceHash,
      cwd,
      working_cwd: workingCwd,
      title: r.title,
      created_at: r.created_at || now,
      updated_at: r.updated_at || now,
    };
    beforePromote?.({ workspaceHash });
    promoteWithComposerState({
      ...newSessionRefFrom(ref, r.session_id),
      title: r.title,
      workspaceHash,
      cwd,
      workingCwd,
      noWorkspace,
    }, modelState, permissionMode);
    notifySessionListChanged({
      reason: 'fork',
      sessionId: r.session_id,
      workspaceHash,
      noWorkspace,
      session: forkedSession,
    });
  });

  // itemId 是被点的那一行(原始条目 id):messageId 会重复,后端要靠它前后的提问定位。
  const forkAndSwitch = useStableCallback(async (messageId, itemId) => {
    const sourceMessageId = messageId == null ? '' : String(messageId);
    const sourceItemId = String(itemId || sourceMessageId);
    if (!sid || !sourceMessageId) return;
    if (!forkActionGuardRef.current.acquire(FORK_ACTION_KEY)) return;
    setForkingItemId(sourceItemId);
    try {
      const position = forkMessagePosition(rawItems, itemId, sourceMessageId);
      const r = await api.forkSession(sid, sourceMessageId, '', position);
      if (!r || !r.session_id) {
        toast({ kind: 'err', text: '分叉失败:无 session_id' });
        return;
      }
      // 分叉点命中 user 提示词时,后端已把该提示词从历史中剔除并返回原文。
      // 这里回填输入框待用户修改后重发,不自动发送。
      // 先保留源会话输入,让旧会话 cleanup 保存自己的草稿;目标会话加载时再回填。
      const restoredPrompt = forkRestoredPrompt(r);
      const restoredContent = normalizeComposerContent(r.restored_composer_content);
      promoteForkedSession(r, ({ workspaceHash }) => {
        if (!restoredPrompt && !restoredContent) return;
        pendingForkComposerRef.current = {
          key: `${workspaceHash}:${r.session_id}`,
          text: restoredPrompt,
          composer_content: restoredContent,
          attachments: Array.isArray(r.restored_attachments) ? r.restored_attachments : [],
        };
      });
      toast({
        kind: 'ok',
        text: restoredPrompt
          ? '已创建分支会话'
          : '已分叉到 ' + (r.title || r.session_id),
      });
    } catch (e) {
      toast({ kind: 'err', text: '分叉失败:' + (e?.message || '') });
    } finally {
      forkActionGuardRef.current.release(FORK_ACTION_KEY);
      setForkingItemId((current) => (current === sourceItemId ? '' : current));
    }
  });

  // Ctrl+Alt+Enter:复制整个会话(回合进行中也可以,还没结果的工具调用不带过去),
  // 在分叉出的新会话里发送这条消息并切过去;原会话不受影响、继续跑。
  // 附件属于原会话,暂不随分叉发送。
  const sendInForkedSession = useStableCallback(async ({
    payload, historyText, submittedComposerText, submittedComposerContent,
  }) => {
    const sourceSid = sidRef.current;
    if (!sourceSid || readOnlyExternalSession) return;
    if (Array.isArray(payload.attachments) && payload.attachments.length > 0) {
      toast({ kind: 'err', text: '在分叉会话中发送暂不支持附件' });
      return;
    }
    if (!forkActionGuardRef.current.acquire(FORK_ACTION_KEY)) return;
    setComposerSubmitting(true);
    try {
      const r = await api.forkWholeSession(sourceSid);
      if (!r || !r.session_id) throw new Error('missing session_id');
      await sendInputOrBuiltin(r.session_id, payload);
      if (historyText.trim()) recordInputHistory(historyText);
      if (sidRef.current === sourceSid && clearCurrentSessionDraft({
        expectedText: submittedComposerText, expectedContent: submittedComposerContent,
      })) clearComposerExtras();
      playThemeSound('send');
      promoteForkedSession(r);
    } catch (e) {
      toast({ kind: 'err', text: '分叉发送失败:' + (e?.message || '') });
    } finally {
      forkActionGuardRef.current.release(FORK_ACTION_KEY);
      setComposerSubmitting(false);
    }
  });

  useEffect(() => {
    const handler = (event) => {
      const detail = event.detail || {};
      const { action, target } = detail;
      if (action !== DESKTOP_CONTEXT_ACTIONS.FORK_MESSAGE) return;
      if (target?.type !== 'message' || !target.messageId) return;
      detail.handled = true;
      forkAndSwitch(target.messageId, target.itemId);
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, [forkAndSwitch]);

  useEffect(() => {
    const handler = (event) => {
      const detail = event.detail || {};
      const { action, target } = detail;
      if (action !== DESKTOP_CONTEXT_ACTIONS.ADD_SELECTION_CONTEXT && action !== DESKTOP_CONTEXT_ACTIONS.ANNOTATE_SELECTION) return;
      const context = detail.selectionContext
        || selectionContextFromWindowSelection({
          target,
          selectedText: detail.selectedText || '',
        });
      detail.handled = true;
      if (action === DESKTOP_CONTEXT_ACTIONS.ANNOTATE_SELECTION && context) {
        const rect = detail.rect || selectionRangeViewportRect() || selectionTargetViewportRect(document.activeElement);
        setSelectionAction({ key: selectionContextFingerprint(context) || context.id, context, rect, anchor: detail.anchor || 'pointer', mode: 'annotation' });
        return;
      }
      if (!pinSelectionContext(context)) {
        toast({ kind: 'err', text: '没有可引用的选中文本' });
        return;
      }
      toast({ kind: 'ok', text: '已引用' });
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, [pinSelectionContext]);

  useEffect(() => {
    const handler = (event) => {
      const detail = event.detail || {};
      const { action, target } = detail;
      if (action !== DESKTOP_CONTEXT_ACTIONS.ADD_FILE_CONTEXT) return;
      detail.handled = true;
      const filePath = normalizeReferencePath(
        target?.relativePath || target?.absolutePath || '',
      );
      if (!filePath) {
        toast({ kind: 'err', text: '无法获取文件路径' });
        return;
      }
      const insertion = inputRef.current?.insertPathReference?.(filePath, {
        directory: false,
      });
      if (!insertion) {
        toast({ kind: 'err', text: '输入框当前不可用' });
        return;
      }
      toast({ kind: 'ok', text: '已引用' });
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, []);

  useEffect(() => {
    const handler = (event) => {
      const detail = event.detail || {};
      const { action, target } = detail;
      if (action !== DESKTOP_CONTEXT_ACTIONS.ADD_DIRECTORY_CONTEXT) return;
      detail.handled = true;
      const referencePath = normalizeReferencePath(
        target?.relativePath || target?.absolutePath || '',
      );
      if (target?.kind !== 'directory' || !referencePath) {
        toast({ kind: 'err', text: '无法获取文件夹路径' });
        return;
      }
      const insertion = inputRef.current?.insertPathReference?.(referencePath, {
        directory: true,
      });
      if (!insertion) {
        toast({ kind: 'err', text: '输入框当前不可用' });
        return;
      }
      toast({ kind: 'ok', text: '已引用' });
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, []);

  const status = useMemo(() => {
    if (!sid) return null;
    return busy || transcriptStatus === 'running' ? 'running' : 'idle';
  }, [sid, busy, transcriptStatus]);
  const sessionWorkspaceHash = ref?.workspaceHash || ref?.workspace_hash || '';
  // 会话头部原本显示「运行中 / 空闲」,但运行状态在输入区与侧栏都已有更明确的
  // 呈现,这个胸章改为标出会话归属的工作区。ChatView 只在首页视图拉 workspace
  // 列表(/api/workspaces 要扫上万个目录,不能每次切会话都打),所以这里按
  // ref → 已加载列表 → 会话 cwd 目录名 的顺序退让;WorkspaceRegistry 默认名就是
  // cwd 的目录名,因此没改过名的工作区第三级兜底与侧栏显示一致。
  const workspaceLabel = useMemo(() => {
    if (ref?.noWorkspace || ref?.no_workspace) return '';
    const fromRef = String(ref?.workspaceName || ref?.workspace_name || '').trim();
    if (fromRef) return fromRef;
    if (isRealWorkspaceHash(sessionWorkspaceHash)) {
      const hit = homeWorkspaces.find((w) => w.hash === sessionWorkspaceHash);
      const name = String(hit?.name || '').trim();
      if (name) return name;
    }
    return pathBaseName(ref?.cwd || health?.cwd || '') || '当前项目';
  }, [health?.cwd, homeWorkspaces, ref?.cwd, ref?.noWorkspace, ref?.no_workspace, ref?.workspaceName, ref?.workspace_name, sessionWorkspaceHash]);
  useEffect(() => () => closeDesktopContextMenu(), [sid]);
  const sessionPath = ref?.sessionPath || ref?.session_path || '';
  const sessionPinned = !!(ref?.pinned || ref?.isPinned || ref?.is_pinned);
  // 顶栏就地重命名:从会话头部菜单(「会话菜单」按钮左键 / 顶栏任意处右键)进入时,
  // 输入框出现在顶部标题位置,而不是跳去侧栏那一行里编辑。
  const [headerRenaming, setHeaderRenaming] = useState(false);
  useEffect(() => { setHeaderRenaming(false); }, [sid]);
  const sessionTitleLabelRef = useRef(null);
  const sessionMenuButtonRef = useRef(null);
  const startHeaderRename = useStableCallback(() => {
    if (!sid || readOnlyExternalSession) return;
    setHeaderRenaming(true);
  });
  const cancelHeaderRename = useCallback(() => setHeaderRenaming(false), []);
  const commitHeaderRename = useStableCallback(async (draft) => {
    setHeaderRenaming(false);
    const targetSid = sid;
    const next = resolveSessionTitleRename(draft, title);
    if (!targetSid || !next.changed) return;
    try {
      const updated = await api.setSessionTitle(targetSid, next.title, sessionTitleRenameWorkspaceHash({
        workspaceHash: sessionWorkspaceHash,
        noWorkspace: !!(ref?.noWorkspace || ref?.no_workspace),
      }));
      const nextTitle = updated?.title ?? next.title;
      // daemon 也会经 session_updated 推送新标题(侧栏据此同步);这里先本地合并,
      // 顶栏不必等 WS 往返才变。
      if (sidRef.current === targetSid) {
        applyEvent({
          type: 'session_updated',
          payload: {
            session_id: targetSid,
            title: nextTitle,
            title_source: updated?.title_source ?? (nextTitle ? 'user' : ''),
          },
        }, { emitEffects: false });
      }
      toast({ kind: 'ok', text: next.title ? '已重命名' : '已清除标题' });
    } catch (e) {
      toast({ kind: 'err', text: '重命名失败:' + (e?.message || '') });
    }
  });

  // 「会话菜单」按钮左键、按钮右键、顶栏其它位置右键共用这一份菜单。
  const openSessionMenu = useStableCallback(({ x, y, placement }) => {
    if (!sid || typeof window === 'undefined') return;
    const button = sessionMenuButtonRef.current;
    const target = readOnlyExternalSession ? button : sidebarSessionContextTarget(sid, sessionWorkspaceHash, button);
    openDesktopContextMenu({
      target,
      trigger: button,
      x,
      y,
      placement,
      leadingItems: [
        ...(onFindInConversation ? [{
          id: 'find_conversation', label: '查找', icon: 'search', group: 'session-view',
          onSelect: onFindInConversation,
        }] : []),
        // 后台任务面板始终可打开(没有任务时显示空列表),运行中的任务在摘要面板里也能看到。
        {
          id: 'background_tasks', label: '后台任务', icon: 'embedding', group: 'session-view',
          onSelect: () => openBackgroundTasksPreview(),
        },
      ],
      includeContextActions: !readOnlyExternalSession,
      actionOverrides: readOnlyExternalSession ? null : {
        [DESKTOP_CONTEXT_ACTIONS.RENAME_SESSION]: startHeaderRename,
      },
    });
  });
  const openSessionContextMenu = useStableCallback((event) => {
    event.preventDefault();
    event.stopPropagation();
    const rect = event.currentTarget.getBoundingClientRect();
    openSessionMenu({ x: rect.right, y: rect.bottom + 4, anchorRect: rect });
  });
  useEffect(() => {
    if (!sid) return undefined;
    const handler = (event) => {
      const detail = event.detail || {};
      if (detail.handled || detail.name !== SESSION_HEADER_CONTEXT_MENU_DELEGATE) return;
      // 同一时刻可能有多个 ChatView(网格视图),只认领标题渲染在这块头部里的那个。
      const label = sessionTitleLabelRef.current;
      if (!label || !detail.element?.contains?.(label)) return;
      detail.handled = true;
      const button = sessionMenuButtonRef.current;
      openSessionMenu({
        x: detail.x,
        y: detail.y,
        placement: 'pointer',
        anchorRect: button?.getBoundingClientRect?.() || { left: detail.x, top: detail.y },
      });
    };
    window.addEventListener(CONTEXT_MENU_DELEGATE_EVENT, handler);
    return () => window.removeEventListener(CONTEXT_MENU_DELEGATE_EVENT, handler);
  }, [openSessionMenu, sid]);

  const modelListEmptyLoaded = !desktopAccount?.phase && modelListLoaded && modelOptions.length === 0;
  const noModelLabel = '未配置模型';
  const currentModelFallback = isEmptyModelState(modelState)
    ? noModelLabel
    : (ref?.model_name || ref?.model_preset || ref?.model || (modelListEmptyLoaded ? noModelLabel : '加载中'));
  const currentModelLabel = modelDisplayLabel(modelState, currentModelFallback);
  const currentModelName = modelSelectValue(modelState, pendingModelName);
  useEffect(() => {
    if (sideChatState.open && !sideChatState.modelName && currentModelName) {
      sideChat.setModel(currentModelName, modelState?.reasoning_effort ?? null);
    }
  }, [sideChat, sideChatState.open, sideChatState.modelName, currentModelName, modelState?.reasoning_effort]);
  const homeModelFallback = !homeModelName && modelListEmptyLoaded ? noModelLabel : (homeModelName || '加载中');
  const selectedHomeModel = modelOptions.find((option) => option.name === homeModelName);
  const homeModelLabel = modelDisplayLabel(
    selectedHomeModel || (homeModelName ? { name: homeModelName } : null),
    homeModelFallback,
  );
  const boundExpertId = sid
    ? sessionExpertId
    : String(ref?.expertId || ref?.expert_id || ref?.expert?.id || '');
  const boundExpertSnapshot = sid ? sessionExpertSnapshot : ref?.expert;
  const displayedExperts = useMemo(() => {
    if (!boundExpertId || experts.some((expert) => expert.id === boundExpertId)) return experts;
    if (boundExpertSnapshot && typeof boundExpertSnapshot === 'object') {
      return normalizeExperts([boundExpertSnapshot, ...experts]);
    }
    return [{
      id: boundExpertId,
      display_name: boundExpertSnapshot?.missing ? `${boundExpertId}（已缺失）` : boundExpertId,
      type: 'agent',
      source: 'global',
      managed_global: false,
      quick_prompts: [],
    }, ...experts];
  }, [boundExpertId, boundExpertSnapshot, experts]);
  const recentExperts = useMemo(
    () => resolveRecentExperts(experts, recentExpertIds),
    [experts, recentExpertIds],
  );
  const composerExpertId = sid ? boundExpertId : homeExpertId;
  const composerExpert = displayedExperts.find((expert) => expert.id === composerExpertId)
    || null;
  const selectComposerExpert = useStableCallback(async (expert, options = {}) => {
    const expertId = String(expert?.id || '');
    if (!expertId) return false;
    const hasDraftText = Object.prototype.hasOwnProperty.call(options, 'draftText');
    const requestedDraftText = hasDraftText ? String(options.draftText ?? '') : '';
    if (!sid) {
      onRememberExpert?.(expert);
      setHomeExpertId(expertId);
      onSessionExpertChanged?.('', expert);
      if (hasDraftText) {
        draftEditVersionRef.current += 1;
        composerDirtyRef.current = true;
        setComposerValue(requestedDraftText);
        restoreChatInputFocusSoon(true);
      }
      return true;
    }

    const latestRequest = latestExpertSwitchRequestRef.current;
    if (!shouldRequestExpertSwitch({
      expertId,
      currentExpertId: sessionExpertId,
      pendingExpertId: pendingExpertRef.current?.expert?.id || '',
      requestInFlight: latestRequest.settled === false,
      hasDraftText,
    })) {
      onRememberExpert?.(expert);
      return true;
    }

    const targetSessionId = sid;
    const requestSequence = latestRequest.sequence + 1;
    const previousId = sessionExpertId;
    const previousSnapshot = sessionExpertSnapshot;
    const previousPending = pendingExpertRef.current;
    const requested = {
      expert,
      confirmed: false,
      previousId,
      previousSnapshot,
      requestSequence,
    };
    latestExpertSwitchRequestRef.current = {
      sequence: requestSequence,
      expertId,
      settled: false,
    };
    pendingExpertRef.current = requested;
    setPendingExpert(requested);
    setExpertSwitching(true);

    const requestOptions = hasDraftText ? { draftText: requestedDraftText } : {};
    const responsePromise = expertSwitchQueueRef.current
      .catch(() => undefined)
      .then(() => api.setSessionExpert(targetSessionId, expertId, requestOptions));
    expertSwitchQueueRef.current = responsePromise.then(() => undefined, () => undefined);

    try {
      const result = await responsePromise;
      const confirmedExpert = normalizeExperts([result?.expert || result])[0] || expert;
      const receipt = normalizeExpertSwitchReceipt(result, expertId);
      const accepted = {
        expert: confirmedExpert,
        confirmed: true,
        previousId,
        previousSnapshot,
        requestSequence,
        receipt,
        effectiveBoundary: receipt.effectiveBoundary,
      };
      acceptedExpertSwitchRef.current = accepted;
      if (!shouldApplyExpertSwitchResponse(
        requestSequence,
        latestExpertSwitchRequestRef.current.sequence,
      ) || sidRef.current !== targetSessionId) {
        return true;
      }

      onRememberExpert?.(confirmedExpert);
      if (receipt.applied) {
        setSessionExpertId(confirmedExpert.id);
        setSessionExpertSnapshot(confirmedExpert);
        pendingExpertRef.current = null;
        setPendingExpert(null);
        onSessionExpertChanged?.(sid, confirmedExpert);
      } else {
        pendingExpertRef.current = accepted;
        setPendingExpert(accepted);
      }

      if (hasDraftText) {
        const confirmedDraft = Object.prototype.hasOwnProperty.call(result || {}, 'draft_text')
          ? String(result.draft_text ?? '')
          : requestedDraftText;
        draftEditVersionRef.current += 1;
        composerDirtyRef.current = true;
        draftLastSavedRef.current = {
          key: draftSessionKeyRef.current,
          text: confirmedDraft,
        };
        setComposerValue(confirmedDraft);
        restoreChatInputFocusSoon(true);
      }
      return true;
    } catch (error) {
      if (shouldApplyExpertSwitchResponse(
        requestSequence,
        latestExpertSwitchRequestRef.current.sequence,
      ) && sidRef.current === targetSessionId) {
        const acceptedFallback = acceptedExpertSwitchRef.current;
        if (acceptedFallback && acceptedFallback.requestSequence < requestSequence) {
          const restoredFallback = {
            ...acceptedFallback,
            requestSequence,
          };
          acceptedExpertSwitchRef.current = restoredFallback;
          latestExpertSwitchRequestRef.current = {
            ...latestExpertSwitchRequestRef.current,
            expertId: restoredFallback.expert.id,
          };
          if (restoredFallback.receipt?.applied) {
            setSessionExpertId(restoredFallback.expert.id);
            setSessionExpertSnapshot(restoredFallback.expert);
            pendingExpertRef.current = null;
            setPendingExpert(null);
            onSessionExpertChanged?.(targetSessionId, restoredFallback.expert);
          } else {
            pendingExpertRef.current = restoredFallback;
            setPendingExpert(restoredFallback);
          }
        } else {
          setSessionExpertId(previousId);
          setSessionExpertSnapshot(previousSnapshot);
          pendingExpertRef.current = previousPending;
          setPendingExpert(previousPending);
        }
        toast({ kind: 'err', text: `切换专家失败：${error?.message || ''}` });
      }
      return false;
    } finally {
      if (shouldApplyExpertSwitchResponse(
        requestSequence,
        latestExpertSwitchRequestRef.current.sequence,
      ) && sidRef.current === targetSessionId) {
        latestExpertSwitchRequestRef.current = {
          ...latestExpertSwitchRequestRef.current,
          settled: true,
        };
        setExpertSwitching(false);
      }
    }
  });

  const detachComposerExpert = useStableCallback(async () => {
    if (expertDetaching) return false;
    const hasBoundExpert = sid ? !!sessionExpertId : !!homeExpertId;
    if (!hasBoundExpert && !pendingExpertRef.current) return true;

    const nextSequence = latestExpertSwitchRequestRef.current.sequence + 1;
    latestExpertSwitchRequestRef.current = {
      sequence: nextSequence,
      expertId: '',
      settled: true,
    };
    pendingExpertRef.current = null;
    acceptedExpertSwitchRef.current = null;
    setPendingExpert(null);
    setExpertSwitching(false);

    if (!sid) {
      setHomeExpertId('');
      onSessionExpertChanged?.('', null);
      return true;
    }

    const targetSessionId = sid;
    setExpertDetaching(true);
    const detachPromise = expertSwitchQueueRef.current
      .catch(() => undefined)
      .then(() => api.clearSessionExpert(targetSessionId));
    expertSwitchQueueRef.current = detachPromise.then(() => undefined, () => undefined);
    try {
      await detachPromise;
      if (sidRef.current !== targetSessionId) return true;
      setSessionExpertId('');
      setSessionExpertSnapshot(null);
      onSessionExpertChanged?.(targetSessionId, null);
      return true;
    } catch (error) {
      if (sidRef.current === targetSessionId) {
        toast({ kind: 'err', text: `解除专家失败：${error?.message || ''}` });
      }
      return false;
    } finally {
      if (sidRef.current === targetSessionId) setExpertDetaching(false);
    }
  });

  useEffect(() => {
    if (busy || expertSwitching || !pendingExpert?.confirmed || !sid) return undefined;
    const targetSessionId = sid;
    const targetExpert = pendingExpert.expert;
    const targetExpertId = String(targetExpert?.id || '');
    const requestSequence = Number(pendingExpert.requestSequence || 0);
    if (!targetExpertId || requestSequence <= 0) return undefined;

    let cancelled = false;
    let retryTimer = 0;
    let attempt = 0;
    let lastLoadError = null;
    const isCurrentRequest = () => {
      const latest = latestExpertSwitchRequestRef.current;
      const currentPending = pendingExpertRef.current;
      return !cancelled
        && sidRef.current === targetSessionId
        && shouldApplyExpertSwitchResponse(requestSequence, latest.sequence)
        && String(latest.expertId || '') === targetExpertId
        && Number(currentPending?.requestSequence || 0) === requestSequence
        && String(currentPending?.expert?.id || '') === targetExpertId;
    };
    const clearConfirmedPending = () => {
      if (!isCurrentRequest()) return false;
      pendingExpertRef.current = null;
      acceptedExpertSwitchRef.current = null;
      setPendingExpert(null);
      return true;
    };
    const canonicalExpertSnapshot = (session, canonicalExpertId, fallback = null) => {
      const fromSession = session?.expert && typeof session.expert === 'object'
        ? normalizeExperts([session.expert])[0]
        : null;
      if (fromSession?.id === canonicalExpertId) return fromSession;
      const fromCatalog = experts.find((item) => item.id === canonicalExpertId);
      if (fromCatalog) return fromCatalog;
      if (fallback?.id === canonicalExpertId) return fallback;
      if (!canonicalExpertId) return null;
      return {
        id: canonicalExpertId,
        display_name: canonicalExpertId,
        type: 'agent',
        source: 'global',
        managed_global: false,
        quick_prompts: [],
      };
    };
    const scheduleRetry = (poll) => {
      retryTimer = window.setTimeout(
        poll,
        EXPERT_SWITCH_CANONICAL_POLL_INTERVAL_MS,
      );
    };
    const pollCanonicalSession = async () => {
      if (!isCurrentRequest()) return;
      attempt += 1;
      let sessions = [];
      let loadError = null;
      try {
        sessions = isRealWorkspaceHash(sessionWorkspaceHash)
          ? await api.listWorkspaceSessions(sessionWorkspaceHash)
          : await api.listSessions();
      } catch (error) {
        loadError = error;
        lastLoadError = error;
      }
      if (!isCurrentRequest()) return;

      const latest = latestExpertSwitchRequestRef.current;
      const resolution = resolveCanonicalExpertSwitchPoll({
        sessions,
        sessionId: targetSessionId,
        targetExpertId,
        requestSequence,
        latestRequestSequence: latest.sequence,
        latestTargetExpertId: latest.expertId,
        attempt,
        maxAttempts: EXPERT_SWITCH_CANONICAL_POLL_ATTEMPTS,
        loadError,
      });
      if (resolution.status === 'stale') return;
      if (resolution.status === 'retry') {
        scheduleRetry(pollCanonicalSession);
        return;
      }
      if (resolution.status === 'matched') {
        const confirmedExpert = canonicalExpertSnapshot(
          resolution.session,
          targetExpertId,
          targetExpert,
        );
        if (!clearConfirmedPending()) return;
        setSessionExpertId(targetExpertId);
        setSessionExpertSnapshot(confirmedExpert);
        onSessionExpertChanged?.(targetSessionId, confirmedExpert);
        return;
      }
      if (!clearConfirmedPending()) return;

      if (resolution.status === 'mismatch') {
        const canonicalExpert = canonicalExpertSnapshot(
          resolution.session,
          resolution.canonicalExpertId,
        );
        setSessionExpertId(resolution.canonicalExpertId);
        setSessionExpertSnapshot(canonicalExpert);
        onSessionExpertChanged?.(targetSessionId, canonicalExpert);
        toast({
          kind: 'err',
          text: `专家切换结果与当前会话不一致，已同步为 ${canonicalExpert?.display_name || '未派遣专家'}`,
        });
        return;
      }
      if (resolution.status === 'missing') {
        toast({ kind: 'err', text: '无法确认专家切换：当前对话已不存在或不可见' });
        return;
      }
      toast({
        kind: 'err',
        text: `确认专家切换状态失败：${lastLoadError?.message || '无法读取当前对话'}`,
      });
    };

    pollCanonicalSession();
    return () => {
      cancelled = true;
      if (retryTimer) window.clearTimeout(retryTimer);
    };
  }, [
    api,
    busy,
    expertSwitching,
    experts,
    onSessionExpertChanged,
    pendingExpert,
    sessionWorkspaceHash,
    sid,
  ]);

  const selectExpertOpeningPrompt = useStableCallback(async (expert, prompt) => {
    return selectComposerExpert(expert, { draftText: String(prompt || '') });
  });
  const currentContextWindow = Number(modelState?.contextWindow || ref?.context_window || ref?.contextWindow || 0) || 0;
  const tokenBudget = useMemo(() => normalizeTokenBudget({
    usage: tokenUsage,
    contextWindow: currentContextWindow,
  }), [currentContextWindow, tokenUsage]);
  const homeContextWindow = Number(selectedHomeModel?.contextWindow || 0) || 0;
  const homeTokenBudget = useMemo(() => normalizeTokenBudget({
    usage: null,
    contextWindow: homeContextWindow,
  }), [homeContextWindow]);
  const displayedModelOptions = useMemo(() =>
    sessionPickerOptions(modelOptions, modelState), [modelOptions, modelState]);
  // 当前/首屏模型的池负载(按 model id 精确匹配 modelPoolName;未命中 → null)。
  const sideChatModel = displayedModelOptions.find((model) => model.name === sideChatState.modelName) || modelState;

  const currentModelLoad = useMemo(
    () => pickModelLoad(poolModels, modelState?.model),
    [poolModels, modelState],
  );
  const homeModelLoad = useMemo(() => {
    const opt = modelOptions.find((option) => option.name === homeModelName);
    return pickModelLoad(poolModels, opt?.model);
  }, [poolModels, modelOptions, homeModelName]);

  // 三处 diff UI 共用同一份数据源:把 items 里 tool 项的 hunks 抽成消息格式。
  // 必须放在 early return 之前,否则空态/有 session 之间 hooks 数量不一致 → React #310。
  const changeMessages = useMemo(() => collectHunkMessagesFromItems(items), [items]);
  const latestSuccessfulChangedFiles = useMemo(
    () => latestTurnSuccessfulChangedFiles(items),
    [items],
  );
  const agentBrowserActivity = useMemo(
    () => agentBrowserActivityFromItems(items),
    [items],
  );
  // 浏览器页签从 App 级页面归属登记表派生(lib/agentBrowserPages.js),而不是从
  // 当前 transcript 的实时工具活动推断:后者只在「正在看这个会话 + 工具正在执行」
  // 的瞬间成立,用户切走会话时页面就成了孤儿(会话 20260915-120207-bdf9)。
  const agentBrowserRegistry = useSyncExternalStore(
    agentBrowserPageStoreSubscribe,
    agentBrowserPageStoreSnapshot,
    agentBrowserPageStoreSnapshot,
  );
  // 浏览器页面的 owner:会话页就是会话 id;新建任务页是预留 id(还没开过浏览器时为空)。
  // 定时任务页 / 专家组件页(children)不开浏览器。
  const homeBrowserAvailable = !sid && !children;
  const browserSessionId = sid || (homeBrowserAvailable ? draftBrowserSessionId : '');
  const sessionBrowserPages = useMemo(
    () => agentBrowserPagesForSession(agentBrowserRegistry, browserSessionId),
    [agentBrowserRegistry, browserSessionId],
  );
  const sessionBrowserTargetPageId = useMemo(
    () => agentBrowserSessionTargetPageId(agentBrowserRegistry, sid),
    [agentBrowserRegistry, sid],
  );
  // 彩虹边框只给 Agent 正在操作的那一页:显式 page_id 优先,否则取本会话的
  // Agent 默认目标页;没有浏览器工具在跑时为空。
  const agentBrowserActivePageId = agentBrowserActivity.active
    ? (agentBrowserActivity.pageId || sessionBrowserTargetPageId)
    : '';
  // 每轮「本轮改动文件」列表:collectTurnChangeSetsFromItems 按 user 消息切
  // 回合聚合变更;列表渲染在回合末尾 = 下一个 user 行之前,最后一轮挂在
  // transcript 末尾(tail)。锚定基于 renderedItems(折叠投影后的视图)里的
  // user 行 —— user 行不参与活动折叠,id 与 rawItems 一致;万一锚找不到
  // (极端投影差异)兜底进 tail,列表不丢。
  const turnChangeSets = useMemo(() => collectTurnChangeSetsFromItems(items), [items]);
  // 回合末尾的文件卡片(本轮交付的 Office / PDF,lib/turnOutputCards.js)与变更列表
  // 用同一套锚点:每组排在该轮的变更列表前面;画成卡片的文件不再列进变更列表。
  const turnOutputCardSets = useMemo(
    () => collectTurnOutputCards(items, { cwd: sidePanelCwd, skipOpenTurn: busy }),
    [busy, items, sidePanelCwd],
  );
  const turnFileListPlacement = useMemo(() => {
    const before = new Map();
    const tail = [];
    if (!turnChangeSets.length && !turnOutputCardSets.length) return { before, tail };
    const userIds = [];
    const userIndexById = new Map();
    for (const it of renderedItems) {
      if (it?.kind === 'msg' && it.role === 'user') {
        userIndexById.set(it.id, userIds.length);
        userIds.push(it.id);
      }
    }
    const turnSets = [];
    const changeByUser = new Map();
    for (const set of turnChangeSets) {
      const entry = { userItemId: set.userItemId, userMessageId: set.userMessageId, changes: set, outputs: null };
      changeByUser.set(set.userItemId || '', entry);
      turnSets.push(entry);
    }
    for (const set of turnOutputCardSets) {
      const existing = changeByUser.get(set.userItemId || '');
      if (existing) {
        existing.outputs = set;
        existing.changes = changesWithoutOutputCards(existing.changes, set, sidePanelCwd);
      } else {
        turnSets.push({ userItemId: set.userItemId, userMessageId: set.userMessageId, changes: null, outputs: set });
      }
    }
    for (const set of turnSets) {
      let nextUserId;
      if (set.userItemId) {
        const anchorIndex = userIndexById.get(set.userItemId);
        if (anchorIndex === undefined) {
          tail.push(set);
          continue;
        }
        nextUserId = userIds[anchorIndex + 1];
      } else {
        // orphan 变更集(回合头 user 消息缺失,如截断的 resume)排在首个 user 行之前
        nextUserId = userIds[0];
      }
      if (!nextUserId) {
        tail.push(set);
        continue;
      }
      const list = before.get(nextUserId) || [];
      list.push(set);
      before.set(nextUserId, list);
    }
    return { before, tail };
  }, [renderedItems, sidePanelCwd, turnChangeSets, turnOutputCardSets]);
  // 回合末尾的「下一步」框(task_complete 的问题与回复按钮):最后一项是带问题的
  // 完成总结、回合已结束、会话可发消息时才可操作。
  const [dismissedNextSteps, setDismissedNextSteps] = useState(readDismissedNextSteps);
  const [nextStepSendingKey, setNextStepSendingKey] = useState('');
  const nextStep = useMemo(() => activeNextStep(renderedItems, {
    enabled: nextStepBox,
    busy,
    interactive: !!sid && !readOnlyExternalSession && !sessionRuntimeUnavailable,
    dismissed: dismissedNextSteps,
  }), [busy, dismissedNextSteps, nextStepBox, readOnlyExternalSession, renderedItems, sessionRuntimeUnavailable, sid]);
  const dismissNextStep = useStableCallback((key) => {
    setDismissedNextSteps((prev) => {
      const next = withDismissedNextStep(prev, key);
      writeDismissedNextSteps(next);
      return next;
    });
  });
  // 点按钮 = 把按钮文字作为用户回复发出,不动输入框里的草稿与附件。
  const replyToNextStep = useStableCallback((key, label) => {
    const targetSid = sidRef.current;
    const text = String(label || '').trim();
    if (!targetSid || !text || nextStepSendingKey || composerSubmitting) return;
    const payload = {
      text,
      client_message_id: `input-${targetSid}-${globalThis.crypto?.randomUUID?.() || `${Date.now()}-${Math.random().toString(36).slice(2)}`}`,
    };
    setNextStepSendingKey(key);
    setTailFollowFromAction({ type: 'new_turn' });
    dockAutoDismissRef.current();
    applyEvent({ type: 'busy_changed', payload: { busy: true } }, { emitEffects: false });
    api.sendInput(targetSid, withDetailPanel(targetSid, payload))
      .then(() => {
        if (sidRef.current === targetSid) applyEvent(acceptedUserInputEvent(payload), { emitEffects: false });
      })
      .catch((e) => {
        toast({ kind: 'err', text: '发送失败:' + (e?.message || '') });
        if (sidRef.current === targetSid) {
          applyEvent({ type: 'busy_changed', payload: { busy: false } }, { emitEffects: false });
        }
      })
      .finally(() => setNextStepSendingKey(''));
  });
  // 对话内可视化(```visual)里用户亲手点了追问(InlineVisualBlock 已校验来源、用户激活与限频):
  // 空闲时与「下一步」框按钮同一路径直接发出;回合进行中只追加进输入框,不打断当前回合。
  const sendFromInlineVisual = useStableCallback((value) => {
    const text = inlineVisualSendText(value);
    if (!text || !sidRef.current) return;
    if (busy || composerSubmitting || nextStepSendingKey) {
      const current = composerContentRef.current || composerContentFromText(composerValueRef.current);
      const next = appendComposerText(current, text);
      handleComposerChange(composerContentText(next), next);
      requestAnimationFrame(() => inputRef.current?.focus?.());
      return;
    }
    replyToNextStep('inline-visual', text);
  });
  const inlineVisualBridge = useMemo(
    () => ({ send: sendFromInlineVisual, openLink: openExternalUrl }),
    [sendFromInlineVisual],
  );
  const rawChangeGroups = useMemo(() => aggregateHunksFromMessages(changeMessages), [changeMessages]);
  const changeSignature = useMemo(() => changeGroupsSignature(rawChangeGroups), [rawChangeGroups]);
  // 引用稳定化:流式期间每个 WS 帧 items 都换新引用,rawChangeGroups 即使内容
  // 没变也是新数组,会让 DiffPreview 等下游 memo 每帧失效、整棵重建 diff DOM,
  // 用户在变更视图里的滚动位置因此丢失(fix-preview-scroll-during-stream)。
  // 签名一致时复用旧数组引用;ref 在渲染期写入是纯缓存,并发渲染丢弃也无害
  // (签名相同意味着内容相同,最多多算一次)。
  const changeGroupsStableRef = useRef(null);
  changeGroupsStableRef.current = stableBySignature(
    changeGroupsStableRef.current,
    { signature: changeSignature, value: rawChangeGroups },
  );
  const changeGroups = changeGroupsStableRef.current.value;
  const changeSummary = useMemo(() => summarizeChangeGroups(changeGroups), [changeGroups]);
  // changeMessages 同理:groups 由 messages 确定性推导,签名相同即内容相同,
  // 复用同一签名让 SidePanel 的 fallback 聚合 memo 在流式期间不再每帧失效。
  const changeMessagesStableRef = useRef(null);
  changeMessagesStableRef.current = stableBySignature(
    changeMessagesStableRef.current,
    { signature: changeSignature, value: changeMessages },
  );
  const stableChangeMessages = changeMessagesStableRef.current.value;
  // Agent Browser 新标签页的「最近」:本会话改过的文件。同样按签名稳定引用,
  // 流式期间不让预览面板每帧重建。
  const rawBrowserRecentFiles = useMemo(() => collectAgentBrowserRecentFiles(items), [items]);
  const browserRecentFilesStableRef = useRef(null);
  browserRecentFilesStableRef.current = stableBySignature(
    browserRecentFilesStableRef.current,
    { signature: recentFilesSignature(rawBrowserRecentFiles), value: rawBrowserRecentFiles },
  );
  const browserRecentFiles = browserRecentFilesStableRef.current.value;
  const changeDockDismissalKey = useMemo(
    () => dockDismissalKey(ref, sid),
    [ref?.workspaceHash, sid],
  );
  const dismissedDockSignature = useMemo(
    () => dismissedDockSignatureFor(dismissedDockSignatures, changeDockDismissalKey),
    [changeDockDismissalKey, dismissedDockSignatures],
  );
  const [createdDecks, setCreatedDecks] = useState(0); // 从卡片新建过几份 PPT,文件树要跟着刷新
  const fileTreeRefreshKey = useMemo(() => `${fileTreeRefreshKeyFromItems(items)}#${createdDecks}`, [createdDecks, items]);
  // todo 环的下一轮自动收起:提交时记录的快照签名仍与当前一致 → 抑制;
  // agent 更新 todo(签名变化)或切换会话后自动解除。
  const todoSignature = useMemo(() => todoDockSignature(todos, todoSummary), [todos, todoSummary]);
  const todosSuppressed = isTodoDockSuppressed(todoDockSuppression, sid, todoSignature);
  const dockTodos = todosSuppressed ? [] : todos;
  const dockTodoSummary = todosSuppressed ? null : todoSummary;
  const hasVisibleTodos = Array.isArray(dockTodos) && dockTodos.length > 0;
  const showChangeDetails = changeSummary.hasChanges
    && !!changeSignature
    && dismissedDockSignature !== changeSignature;
  const completedTurnResultVisible = useMemo(
    () => hasCompletedTurnResult(renderedItems, assistantRunDirectives, { busy }),
    [renderedItems, assistantRunDirectives, busy],
  );
  const showChangeDock = !completedTurnResultVisible && (showChangeDetails || hasVisibleTodos);

  useLayoutEffect(() => {
    if (!showChangeDock) {
      setChangeDockBottomPadding(0);
      return undefined;
    }

    const measure = () => {
      const height = changeDockRef.current?.getBoundingClientRect().height || 0;
      setChangeDockBottomPadding(height ? Math.ceil(height) + 3 : 0);
    };

    measure();
    const element = changeDockRef.current;
    if (!element || typeof ResizeObserver === 'undefined') return undefined;
    const observer = new ResizeObserver(measure);
    observer.observe(element);
    return () => observer.disconnect();
  }, [
    showChangeDock,
    showChangeDetails,
    hasVisibleTodos,
    changeSummary.fileCount,
    changeSummary.totalAdditions,
    changeSummary.totalDeletions,
  ]);

  useEffect(() => {
    setExpandedActivityKeys(new Set());
    setCollapsedMediaKeys(new Set());
  }, [sid]);

  const toggleActivitySummary = useStableCallback((key, titleElement) => {
    const anchored = beginActivityExpansionAnchor(titleElement);
    if (!anchored) pauseTailFollowForReview();
    flushSync(() => {
      setExpandedActivityKeys((prev) => {
        const next = new Set(prev);
        if (next.has(key)) next.delete(key);
        else next.add(key);
        return next;
      });
    });
    preserveActivityExpansionAnchor();
    scheduleActivityExpansionAnchorMeasure();
  });

  const toggleMediaGroup = useStableCallback((key, titleElement) => {
    const anchored = beginActivityExpansionAnchor(titleElement);
    if (!anchored) pauseTailFollowForReview();
    flushSync(() => {
      setCollapsedMediaKeys((prev) => {
        const next = new Set(prev);
        if (next.has(key)) next.delete(key);
        else next.add(key);
        return next;
      });
    });
    preserveActivityExpansionAnchor();
    scheduleActivityExpansionAnchorMeasure();
  });

  // 面板在别的窗口里时列表也在那边:主窗口这边不动自己的折叠偏好,请求(定位文件、打开
  // 变更列表)随状态同步过去,由面板窗口展开它自己的列表。
  const revealListPanel = useStableCallback(() => {
    if (panelWindowRole !== 'host') onRevealSidePanelList?.();
  });
  const seenListRequestRef = useRef(null);
  useEffect(() => {
    const signature = `${workbenchOwner}:${reviewRequest}:${fileLocateRequest?.token || 0}`;
    const previous = seenListRequestRef.current;
    seenListRequestRef.current = signature;
    if (panelWindowRole !== 'panel' || previous === null || previous === signature) return;
    // 换了会话带来的变化不算请求。
    if (!previous.startsWith(`${workbenchOwner}:`)) return;
    onRevealSidePanelList?.();
  }, [fileLocateRequest?.token, onRevealSidePanelList, panelWindowRole, reviewRequest, workbenchOwner]);

  // 把当前页签的列表露出来(定位文件、打开变更列表):展开右侧面板和列表。
  const revealPreviewList = useStableCallback(() => {
    if (panelWindowRoleRef.current === 'host') return;
    revealListPanel();
    setPopupNavigationCollapsed(false);
    setPreviewPanelHidden(false);
  });

  // 变更列表在「变更」页签里:把页签开出来(Git 仓库是 Git 变更,否则是本会话的变更),列表展开。
  const openReviewPanel = useStableCallback(() => {
    if (!showSidePanel || !sid) return;
    setReviewRequest((n) => n + 1);
    void Promise.resolve(openNewTabChanges('')).then((opened) => {
      if (opened) revealPreviewList();
    });
  });

  // 摘要面板的入口:悬浮态先收起自己,再打开目标(右侧「变更」页 / 详情栏「后台任务」页签)。
  const closeSummaryPopup = () => {
    if (responsiveSidebars?.popup === 'summary') responsiveSidebars.closePopup();
  };
  const openSummaryChanges = useStableCallback(() => {
    if (!showSidePanel) return;
    closeSummaryPopup();
    setReviewRequest((n) => n + 1);
    void Promise.resolve(openNewTabChanges('')).then((opened) => {
      if (opened) revealPreviewList();
    });
  });
  const openSummaryTask = useStableCallback((taskId) => {
    closeSummaryPopup();
    openBackgroundTasksPreview(taskId);
  });
  const openSummaryFinishedTasks = useStableCallback(() => {
    closeSummaryPopup();
    openBackgroundTasksPreview('');
  });
  // 「转到后台」:正在跑的前台命令 / 子代理等待交给后台,完成时会通知模型。
  const moveRunningWorkToBackground = useStableCallback(() => {
    if (!sid) return;
    backgroundTasks.moveToBackground();
  });
  const stopSummaryTask = useStableCallback((taskId) => {
    const task = backgroundTaskList.find((item) => item.id === taskId);
    if (isCommandTask(task)) {
      backgroundTasks.stop(taskId);
      return;
    }
    if (subagentTasks.abortTask(taskId) === false) {
      toast({ kind: 'err', text: '停止请求发送失败，连接恢复后请重试' });
    }
  });
  const editSummaryWorkspace = useStableCallback((hash) => {
    closeSummaryPopup();
    onEditWorkspace?.(hash);
  });

  // 文件树在「文件」页签里:先把页签开出来(里面开着的文件不动),再在树上定位。
  const showFilesTab = useStableCallback((locatePath) => {
    if (!previewScope || !sidePanelFilesEnabled) return false;
    return selectPreview(
      (prev) => openFilesTab(prev, { ...previewContext, cwd: sidePanelCwd, locatePath }),
      revealPreviewList,
    );
  });

  const locateInFileTree = useStableCallback((path) => {
    if (!showSidePanel || !path) return;
    void Promise.resolve(showFilesTab(path)).then((shown) => {
      if (!shown) return;
      setFileLocateRequest((prev) => ({ path, includeSelf: true, token: (prev.token || 0) + 1 }));
    });
  });

  const locatePreviewFile = useStableCallback(({ cwd, path }) => {
    if (!showSidePanel || sessionIsNoWorkspace) return;
    const plan = previewFileLocatePlan({ workspaceCwd: sidePanelCwd, cwd, path });
    if (!plan) return;
    void Promise.resolve(showFilesTab(plan.selectedPath)).then((shown) => {
      if (!shown) return;
      setFileLocateRequest((prev) => ({
        path: plan.selectedPath, includeSelf: false, emphasize: true,
        token: (prev.token || 0) + 1,
      }));
    });
  });

  const dismissChangeDock = useStableCallback(() => {
    if (!changeDockDismissalKey || !changeSignature) return;
    setDismissedDockSignatures((prev) => dismissChangeDockSignature(
      prev,
      changeDockDismissalKey,
      changeSignature,
    ));
  });

  // 渲染期刷新 ref(纯缓存):submit 提交新一轮对话时经此收起整个 dock。
  dockAutoDismissRef.current = () => {
    dismissChangeDock();
    if (sid) setTodoDockSuppression({ sessionKey: sid, signature: todoSignature });
  };

  // 完成结果出现的同次渲染已隐藏整个 dock;再保存当前签名,避免下一轮
  // 重新显示旧进度。完成后迟到的 diff / todo 快照也更新抑制签名。
  useEffect(() => {
    if (!completedTurnResultVisible) return;
    dismissChangeDock();
    if (sid) setTodoDockSuppression({ sessionKey: sid, signature: todoSignature });
  }, [changeDockDismissalKey, changeSignature, completedTurnResultVisible, dismissChangeDock, sid, todoSignature]);

  const conversationActivity = useMemo(() => selectConversationActivity({
    foregroundBusy: busy,
    foregroundStopping: abortPending,
    foregroundActivity: activity,
    permissionRequests,
    questionRequest: questionForView,
    subagentTasks: backgroundTaskList,
  }), [
    activity,
    busy,
    abortPending,
    permissionRequests,
    questionForView,
    backgroundTaskList,
  ]);

  const resolveQuestion = useStableCallback(() => {
    onQuestionResolve?.();
    requestAnimationFrame(() => inputRef.current?.focus());
  });


  const sidePanelMounted = showSidePanel;
  const previewScope = useMemo(
    () => {
      if (!sidePanelFilesEnabled) return sid || '';
      return previewScopeKey({
        cwd: sidePanelCwd,
        workspaceHash: ref?.workspaceHash || '',
        worktreePath: sessionWorktree?.path || '',
      });
    },
    [ref?.workspaceHash, sessionWorktree?.path, sid, sidePanelCwd, sidePanelFilesEnabled],
  );
  const previewContext = useMemo(
    () => previewTabContext({ scopeKey: previewScope, sessionId: sid || workbenchOwner }),
    [previewScope, sid, workbenchOwner],
  );
  previewContextRef.current = previewContext;
  const allPreviewTabs = useMemo(
    () => visiblePreviewTabs(previewTabState, previewContext),
    [previewContext, previewTabState],
  );
  // 面板拉出后两个窗口各显示一部分页签(模拟器、侧边聊天留在主窗口;浏览器看 panelWindowBrowser)。
  const previewTabs = useMemo(
    () => panelWindowTabs(allPreviewTabs, panelWindowRole, { browser: panelWindowBrowser }),
    [allPreviewTabs, panelWindowBrowser, panelWindowRole],
  );
  const sharedActivePreview = useMemo(
    () => activePreviewTab(previewTabState, previewContext),
    [previewContext, previewTabState],
  );
  // 「当前页签」两个窗口共用一个记录;它指向另一个窗口的页签时,本窗口停在自己上次那个上。
  const lastOwnActivePreviewKeyRef = useRef('');
  const activePreview = useMemo(
    () => (panelWindowRole
      ? panelWindowActiveTab(previewTabs, sharedActivePreview, lastOwnActivePreviewKeyRef.current)
      : sharedActivePreview),
    [panelWindowRole, previewTabs, sharedActivePreview],
  );
  if (activePreview?.key) lastOwnActivePreviewKeyRef.current = activePreview.key;
  // 侧边聊天页签存在 = 停靠在详情面板里,此时不显示悬浮窗口。
  const sideChatDocked = previewTabs.some((tab) => tab.type === PREVIEW_TAB_TYPES.SIDE_CHAT);
  const requestPreviewApproval = useStableCallback((getTabs, kind = 'switch') => (
    previewFileGuardRef.current.request({
      kind,
      getTabs,
      discard: (tabs) => {
        setPreviewTabState((state) => tabs.reduce((next, tab) => discardFileTabDraft(next, {
          ...previewContext, tabKey: tab.key,
        }), state));
      },
      save: async (tabs) => {
        const updateDraft = (tab, patch) => setPreviewTabState((state) => updateFileTabDraft(state, {
          ...previewContext, tabKey: tab.key, patch,
        }));
        const result = await saveEditableFileDraftBatch(api, {
          tabs,
          fallbackCwd: sidePanelCwd,
          onSaving: (tab) => updateDraft(tab, { saving: true, error: '' }),
          onSaved: (tab, saved) => updateDraft(tab, saved.patch),
        });
        if (!result.ok) {
          const message = editableFileError(result.error, '保存失败');
          updateDraft(result.tab, {
            saving: false,
            externalChanged: editableFileConflict(result.error),
            error: message,
          });
          throw new Error(`${result.tab.title || result.tab.path}：${message}`);
        }
      },
    })
  ));
  const requestPreviewLeave = useStableCallback(() => requestPreviewApproval(
    () => visiblePreviewTabs(getPreviewTabState(), previewContext),
  ));
  previewLeaveRequestRef.current = requestPreviewLeave;
  useLayoutEffect(() => onRegisterPreviewLeaveGuard?.(requestPreviewLeave), [
    onRegisterPreviewLeaveGuard, requestPreviewLeave,
  ]);
  const requestActiveFileLeave = useStableCallback(() => {
    const key = activePreviewTab(getPreviewTabState(), previewContext)?.key;
    return requestPreviewApproval(() => visiblePreviewTabs(getPreviewTabState(), previewContext)
      .filter((tab) => tab.key === key));
  });
  const transcriptFileRequestRef = useRef(null);
  const cancelTranscriptFileRequest = useStableCallback(() => {
    transcriptFileRequestRef.current?.abort();
    transcriptFileRequestRef.current = null;
  });
  useLayoutEffect(() => cancelTranscriptFileRequest, [api, previewContext, sidePanelCwd, cancelTranscriptFileRequest]);

  const selectPreview = useStableCallback((producer, afterSelect) => {
    cancelTranscriptFileRequest();
    if (previewFileGuardRef.current.isPending()) return false;
    const state = getPreviewTabState();
    // 页签之间切换保留草稿。在同一位置换文件会移除旧键,需要先确认旧草稿。
    const kept = new Set(visiblePreviewTabs(producer(state), previewContext).map((tab) => tab.key));
    const leaving = new Set(visiblePreviewTabs(state, previewContext)
      .filter((tab) => !kept.has(tab.key)).map((tab) => tab.key));
    const approval = leaving.size === 0 ? true : requestPreviewApproval(
      () => visiblePreviewTabs(getPreviewTabState(), previewContext).filter((tab) => leaving.has(tab.key)),
    );
    return runAfterFileApproval(approval, () => {
      // 等待确认时另一窗口可能已切换文件。不要把许可用到另一个页签上。
      if (approval !== true && activePreviewTab(getPreviewTabState(), previewContext)?.key
          !== activePreviewTab(state, previewContext)?.key) return false;
      setPreviewTabState(producer);
      afterSelect?.();
      return true;
    });
  });
  const previewTabsOpen = previewTabs.length > 0;
  // 总开关必须连最大化详情一起隐藏;恢复时仍保留最大化偏好与原页签。
  // 面板窗口里面板就是整个窗口:不受折叠 / 隐藏偏好影响,并且一直占满。
  const panelWindowOnly = panelWindowRole === 'panel';
  const previewPanelShown = previewTabsOpen && !sidePanelCollapsed && !previewPanelHidden;
  // 面板拉出成独立窗口时输入框仍在主窗口:快照取两边共用的页签状态(全部页签 + 共用的当前
  // 页签),不是按窗口过滤后的 previewTabs / activePreview。
  detailPanelSnapshotRef.current = () => {
    const state = getPreviewTabState();
    const context = previewContextRef.current || previewContext;
    return detailPanelSnapshot({
      tabs: visiblePreviewTabs(state, context),
      activeKey: activePreviewTab(state, context)?.key || '',
      panelShown: sidePanelMounted && previewPanelShown,
      panelWindowRole,
      panelWindowBrowser,
      browserPages: sessionBrowserPages,
    });
  };
  const previewPanelVisible = panelWindowOnly ? previewTabsOpen : previewPanelShown;
  const previewPanelMaximized = (sidePanelMaximized || panelWindowOnly) && previewPanelVisible && rightDocked;
  // 详情最大化时对话区整个让给详情,停靠的摘要面板一起让出。
  const summaryDockedVisible = summaryAvailable && !summaryPopup
    && !!responsiveSidebars?.summaryDocked && !previewPanelMaximized;
  const summaryStoredWidth = normalizeSummaryPanelWidth(summaryPanelWidth);
  const summaryDockedWidth = summaryDockedVisible && layoutWidth > 0 ? summaryStoredWidth : 0;
  const rightPopupRange = popupWidthRange(layoutWidth, previewPanelVisible ? MIN_PREVIEW_PANEL_WIDTH : MIN_SIDE_PANEL_WIDTH);
  const rightPopupWidth = clampPopupWidth(rightPanelPopupWidth
    ?? ((previewPanelVisible ? previewPanelWidth : 0) + (!sidePanelListCollapsed ? sidePanelWidth : 0)), rightPopupRange);
  const popupNavigationWidth = previewPanelVisible ? Math.min(sidePanelWidth, rightPopupWidth) : rightPopupWidth;
  const compactRightPopup = rightPopup && previewPanelVisible
    && rightPopupWidth < MIN_PREVIEW_PANEL_WIDTH + sidePanelWidth;
  // 列表在页签里面(文件页签的文件树、变更页签的变更列表),没有独立的列表栏。
  // 「收起」是用户的偏好;弹出层太窄时默认先收着,在弹出层里的开合只管这一次。
  const sidePanelNavigationCollapsed = rightPopup
    ? (popupNavigationCollapsed ?? (compactRightPopup || sidePanelListCollapsed))
    : sidePanelListCollapsed;
  const toggleVisibleSidePanelList = useStableCallback(() => {
    if (rightPopup) setPopupNavigationCollapsed(!sidePanelNavigationCollapsed);
    else onToggleSidePanelList?.();
  });
  // 开着的页签里有带列表的(文件 / 变更页签)才给列表那一栏留宽度:只有终端、新标签页这类
  // 页签时面板不白占一栏;有了之后按偏好留位,不随当前页签变,切页签时对话区不抖。
  const previewListReserved = previewTabs.some((tab) => {
    const mode = previewTabListMode(tab);
    return mode === 'changes' || (mode === 'files' && sidePanelFilesEnabled);
  });
  const listColumnHidden = sidePanelNavigationCollapsed || !previewListReserved;
  const previewListMode = previewTabListMode(activePreview);
  const previewListAvailable = previewPanelVisible
    && (previewListMode === 'changes' || (previewListMode === 'files' && sidePanelFilesEnabled));
  // 「文件」页签还没选文件时页签里只有文件树:一直显示,不受收起偏好影响。
  const previewListForced = previewListAvailable
    && activePreview?.type === PREVIEW_TAB_TYPES.FILE && !activePreview.path;
  const previewListVisible = previewListAvailable && (previewListForced || !sidePanelNavigationCollapsed);
  const sessionChangeList = useMemo(() => (
    activePreview?.type === PREVIEW_TAB_TYPES.SESSION_CHANGES
      ? resolveSessionChangesTabContent(activePreview, { changeGroups, changeSummary, turnChangeSets })
      : null
  ), [activePreview, changeGroups, changeSummary, turnChangeSets]);
  // 没有页签就没有东西可显示:弹出层跟着收掉。
  useLayoutEffect(() => {
    if (rightPopup && !previewPanelVisible) responsiveSidebars.closePopup();
  }, [rightPopup, previewPanelVisible, responsiveSidebars?.closePopup]);
  useLayoutEffect(() => {
    reportResponsiveContent?.({
      previewAvailable: previewTabsOpen && !previewPanelHidden,
      listAvailable: previewListReserved,
      summaryAvailable,
    });
  }, [reportResponsiveContent, previewTabsOpen, previewPanelHidden, previewListReserved, summaryAvailable]);
  const previewCloseConfirmMessage = previewCloseConfirm
    ? `${previewCloseConfirm.dirtyCount} 个文件有未保存的修改。是否保存后继续？`
    : '';
  const selectedChangeFile = activePreview?.type === PREVIEW_TAB_TYPES.SESSION_CHANGES
    ? activePreview.expandedFile || ''
    : '';
  const selectedChangeFileRevision = activePreview?.type === PREVIEW_TAB_TYPES.SESSION_CHANGES
    ? activePreview.expandedFileRevision || 0
    : 0;
  const selectedGitChangeFile = activePreview?.type === PREVIEW_TAB_TYPES.GIT_CHANGES
    ? activePreview.expandedFile || ''
    : '';
  const contentLayout = useMemo(() => solveSingleContentLayout({
    contentWidth: Math.max(0, layoutWidth - summaryDockedWidth),
    sidePanelWidth,
    previewPanelWidth,
    // 列表占的宽度算在详情面板里(见 previewListReserved)。
    sidePanelVisible: sidePanelMounted && rightDocked && previewPanelVisible,
    sidePanelCollapsed: listColumnHidden,
    previewPanelVisible: previewPanelVisible && rightDocked,
    previewPanelMaximized,
    previewPanelAutoFit,
    minimumChatWidth: responsiveSidebars?.minimumChatWidth,
  }), [
    layoutWidth,
    summaryDockedWidth,
    previewPanelAutoFit,
    previewPanelMaximized,
    previewPanelVisible,
    previewPanelWidth,
    listColumnHidden,
    sidePanelMounted,
    sidePanelWidth,
    rightDocked,
    responsiveSidebars?.minimumChatWidth,
  ]);
  const effectiveChatWidth = layoutWidth > 0 ? contentLayout.chatWidth : 0;
  const effectivePreviewPanelWidth = layoutWidth > 0 ? contentLayout.previewPanelWidth : previewPanelWidth;
  const effectiveSidePanelWidth = layoutWidth > 0 ? contentLayout.sidePanelWidth : sidePanelWidth;
  // 停靠时拖宽不能把对话区压到保底宽度以下;悬浮时浮在对话区上,给对话区留出点击关闭的边。
  const summaryDockedRange = {
    min: MIN_SUMMARY_PANEL_WIDTH,
    max: Math.max(MIN_SUMMARY_PANEL_WIDTH, Math.min(MAX_SUMMARY_PANEL_WIDTH,
      summaryDockedWidth + effectiveChatWidth - (responsiveSidebars?.minimumChatWidth || MIN_CHAT_WIDTH))),
  };
  const summaryPopupRange = popupWidthRange(effectiveChatWidth, MIN_SUMMARY_PANEL_WIDTH);
  const summaryPopupWidth = clampPopupWidth(summaryStoredWidth, summaryPopupRange);
  renderedPreviewPanelWidthRef.current = effectivePreviewPanelWidth;

  useEffect(() => {
    if (!sid) return;
    setPreviewTabState((prev) => updateSessionChangesTab(prev, {
      sessionId: sid,
      fileCount: changeSummary.fileCount,
    }));
  }, [changeSummary.fileCount, sid]);

  useEffect(() => {
    onPreviewPanelVisibleChange?.(previewPanelVisible);
  }, [onPreviewPanelVisibleChange, previewPanelVisible]);
  useEffect(() => {
    onPreviewListReservedChange?.(previewListReserved);
  }, [onPreviewListReservedChange, previewListReserved]);

  // line 由聊天正文的文件链接(foo.cpp:42)带入,预览打开后滚动到该行并高亮;
  // 文件树等其它入口不带 line,走原「只打开」语义。
  const openFilePreview = useCallback((path, line = null) => {
    const location = previewFileLocation({ cwd: sidePanelCwd, path });
    if (!previewScope || !location.cwd || !location.path) return;
    // 侧栏折叠时开预览 tab 也不会显示(previewPanelVisible 依赖非折叠),先展开。
    return selectPreview((prev) => openFileTab(prev, {
      ...previewContext,
      cwd: location.cwd,
      path: location.path,
      line,
    }), () => {
      // 面板在别的窗口里:页签出现在那边,主窗口这边不用展开。
      if (panelWindowRoleRef.current === 'host') return;
      if (!responsiveSidebars?.requestRightPopup(true) && sidePanelCollapsed) onToggleSidePanel?.();
      setPopupNavigationCollapsed(null);
      setPreviewPanelHidden(false);
    });
  }, [previewContext, previewScope, selectPreview, sidePanelCwd, sidePanelCollapsed, onToggleSidePanel, responsiveSidebars?.requestRightPopup]);

  // 只在对话点击时分流，文件树和显式的预览动作仍直接走 openFilePreview。
  const openTranscriptFile = useStableCallback((path, line = null) => {
    cancelTranscriptFileRequest();
    const controller = new AbortController();
    transcriptFileRequestRef.current = controller;
    return navigateTranscriptFile({
      api, cwd: sidePanelCwd, path, line, tabs: allPreviewTabs, signal: controller.signal,
      openPreview: openFilePreview, reveal: target => openTargetInExplorer(target, api),
    });
  });

  // 变更行 / 文件行的右键动作:预览文件、在文件树中定位。文件树自己处理过的(行上的预览、
  // 刷新)不重复处理。
  useEffect(() => {
    if (!showSidePanel) return undefined;
    const handler = (event) => {
      const detail = event.detail || {};
      if (detail.handled) return;
      const effect = sidePanelContextActionEffect({
        action: detail.action,
        target: detail.target,
        filesEnabled: sidePanelFilesEnabled,
        cwd: sidePanelCwd,
      });
      if (!effect) return;
      if (effect.type === SIDE_PANEL_CONTEXT_EFFECTS.OPEN_FILE_PREVIEW) {
        detail.handled = true;
        void openFilePreview(effect.normalizedFilePath);
      } else if (effect.type === SIDE_PANEL_CONTEXT_EFFECTS.LOCATE_IN_FILE_TREE) {
        detail.handled = true;
        locateInFileTree(effect.normalizedFilePath);
      }
    };
    window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
    return () => window.removeEventListener(DESKTOP_CONTEXT_ACTION_EVENT, handler);
  }, [locateInFileTree, openFilePreview, showSidePanel, sidePanelCwd, sidePanelFilesEnabled]);

  // 回合末尾的两行:本轮交付的文件卡片,再是「已修改 N 个文件」。
  const renderTurnEndRows = (set) => (
    <Fragment key={`turn-end-${set.userItemId || 'head'}`}>
      {set.outputs && (
        <div
          className="ace-chat-row flex flex-col ace-chat-row-assistant-gutter"
          data-chat-row="true"
          data-chat-kind="turn_outputs"
        >
          <TurnOutputCards files={set.outputs.files} onOpenFile={openTranscriptFile} />
        </div>
      )}
      {set.changes && (
        <div
          className="ace-chat-row flex flex-col ace-chat-row-assistant-gutter"
          data-chat-row="true"
          data-chat-kind="turn_files"
        >
          <TurnFileList
            groups={set.changes.groups}
            summary={set.changes.summary}
            cwd={sidePanelCwd}
            turnUserMessageId={set.userMessageId}
            onOpenChanges={openSessionChangePreview}
            onOpenFile={openTranscriptFile}
          />
        </div>
      )}
    </Fragment>
  );

  // transcript 里本地文件链接的兜底入口。assistant 气泡在 Message.jsx 里自带
  // 拦截,但同一片区域还有别的 markdown 渲染位置没有各自的拦截器
  // (ToolBlock 的 task_complete 完成总结、会话摘要),那里的文件链接以前点了
  // 没有任何反应。链接本身已经没有 href(markdown.js 里删掉了),不会跳走,
  // 这里只负责把它们接回与气泡相同的文件/目录动作。
  const handleTranscriptFileLink = useStableCallback((event) => {
    if (event.type === 'keydown' && event.key !== 'Enter' && event.key !== ' ') return;
    const anchor = event.target?.closest?.('a[data-file-path]');
    if (!anchor) return;
    const path = anchor.getAttribute('data-file-path') || '';
    if (!path) return;
    event.preventDefault();
    const kind = anchor.getAttribute('data-file-kind') || 'file';
    const lineAttr = anchor.getAttribute('data-file-line');
    if (kind === 'directory') locateInFileTree(path);
    else openTranscriptFile(path, lineAttr ? Number(lineAttr) : null);
  });

  // 加号右边箭头菜单里的「打开外部文件」:调出文件选择器(工作区以外的文件也能开),选中的文件在
  // 「文件」页签里打开。有专用原生文件选择器(Desktop 壳)走原生,否则走 web 路径选择器
  // (add-web-path-picker)。
  const openPreviewFilePicker = useStableCallback(async () => {
    if (!sidePanelCwd) return;
    try {
      const picked = await pickPreviewFile(sidePanelCwd, { api });
      if (picked.cancelled || !picked.path) return;
      await openFilePreview(picked.path);
    } catch (error) {
      toast({ kind: 'err', text: error?.message || '选择器不可用' });
    }
  });

  // 「＋ → 文件」在新标签页的位置增加一个待选文件页,保留其余文件页。
  const openNewTabFiles = useStableCallback((tabKey) => {
    if (!previewScope || !sidePanelFilesEnabled) return false;
    return selectPreview((prev) => {
      const opened = openFilesTab(prev, { ...previewContext, cwd: sidePanelCwd });
      return replacePreviewTab(opened, {
        ...previewContext,
        fromKey: tabKey,
        toKey: activePreviewTab(opened, previewContext)?.key,
      });
    });
  });

  // 「幻灯片」卡片:在工作目录里新建一份空白 PPT,「文件」页签打开它并接替空白页签。
  const openNewTabSlides = useStableCallback(async (tabKey, theme = 'plain') => {
    const viewOwner = workbenchOwner;
    const cwd = sidePanelCwd;
    if (!previewScope || !cwd) return false;
    let created;
    try {
      created = await api.newSlides(cwd, '演示文稿', theme);
    } catch (error) {
      toast({ kind: 'err', text: error?.status === 404 ? '当前后台版本不支持新建 PPT，请重启 ACECode' : '新建 PPT 失败' });
      return false;
    }
    setCreatedDecks((count) => count + 1);
    if (workbenchOwnerRef.current !== viewOwner) return false;
    return selectPreview((prev) => {
      const opened = openFileTab(prev, { ...previewContext, cwd, path: created.path, newTab: true });
      return replacePreviewTab(opened, {
        ...previewContext,
        fromKey: tabKey,
        toKey: activePreviewTab(opened, previewContext)?.key,
      });
    });
  });

  const revealPreviewPanel = useStableCallback(() => {
    if (!responsiveSidebars?.requestRightPopup(true) && sidePanelCollapsed) onToggleSidePanel?.();
    setPopupNavigationCollapsed(null);
    setPreviewPanelHidden(false);
  });

  // 详情面板的加号:每点一次开一个空白页签,由页签里的卡片选要打开什么。
  const openNewPreviewTab = useStableCallback(() => (
    selectPreview((prev) => openNewTab(prev, previewContext))
  ));

  // 顶栏的右侧面板按钮(和快捷键)把收着的面板打开时先问这里,返回 true 表示已经接手:
  // - 当前视图一个页签都没有:开一个空白页签,只露出详情(列表不带出来);
  // - 有页签:只展开,列表保持收起前的样子。列表收着时详情必须露出来(被「隐藏详情面板」
  //   收掉的也恢复),否则按钮点了什么都不出现。
  // 触屏窄窗口里右侧是弹出层,有页签时列表怎么摆是另一套规则,返回 false 由 App 照旧开合。
  // 页签数在调用时现取,不用渲染时的快照。
  const openRightPanelFromChrome = useStableCallback(({ popup = false } = {}) => {
    const context = previewContextRef.current;
    const state = getPreviewTabState();
    // 面板在别的窗口里、主窗口这边没有留下的页签:把那个窗口提到前面。
    if (panelWindowRole === 'host'
        && panelWindowTabs(visiblePreviewTabs(state, context), 'host', { browser: panelWindowBrowser }).length === 0) {
      panelWindow.focus();
      return true;
    }
    if (openNewTabWhenEmpty(state, context) !== state) {
      setPreviewTabState((prev) => openNewTabWhenEmpty(prev, context));
      onRevealPreviewPanel?.();
      setPopupNavigationCollapsed(null);
      setPreviewPanelHidden(false);
      return true;
    }
    // 被「隐藏详情面板」收掉的详情先恢复:右侧只有详情这一块,不恢复的话展开(或弹出层打开)后
    // 没有东西可显示。弹出层本身由 App 开合。
    setPreviewPanelHidden(false);
    if (popup || !onExpandRightPanel) return false;
    onExpandRightPanel();
    return true;
  });
  // 宫格视图里的 ChatView 没有右侧面板,不登记。
  useLayoutEffect(() => (
    showSidePanel ? onRegisterRightPanelOpener?.(openRightPanelFromChrome) : undefined
  ), [onRegisterRightPanelOpener, openRightPanelFromChrome, showSidePanel]);

  // 「终端」卡片:在这个页签里开一个终端。shellId 为空用默认终端;从下拉里选了类型
  // 就用它,并记为默认(与底部控制台加号旁的下拉相同)。终端与底部控制台共用归属,
  // 新建会话时随现有的归属移交一起走。
  const openNewTabTerminal = useStableCallback(async (tabKey, shellId = '') => {
    const viewOwner = workbenchOwner;
    let info;
    try {
      info = await api.createPty(ptyCreateOptions({ shellId, cwd: sidePanelCwd || consoleCwd, owner: viewOwner }));
    } catch (error) {
      if (error?.body?.needs_path || error?.body?.shell === 'git-bash') return { needsPath: true };
      toast({ kind: 'err', text: error?.message || '启动终端失败' });
      return { ok: false };
    }
    // 等的时候视图换了(切会话)或页签切不过去:刚建的终端收掉,不留在后台。
    const shown = workbenchOwnerRef.current === viewOwner && await selectPreview((prev) => replacePreviewTab(
      openTerminalTab(prev, { ...previewContext, ptyId: info.id, title: info.title, shellId }),
      { ...previewContext, fromKey: tabKey, toKey: previewTerminalTabKey(info.id) },
    ));
    if (!shown) {
      api.deletePty(info.id).catch(() => {});
      return { ok: false };
    }
    if (shellId) {
      api.setConsoleShellConfig({ default_shell: shellId })
        .then(() => window.dispatchEvent(new Event('ace-console-config-changed')))
        .catch(() => { /* 默认持久化失败不致命:本次仍以该终端打开 */ });
    }
    return { ok: true };
  });

  const updateTerminalPreviewTab = useStableCallback((ptyId, patch) => {
    setPreviewTabState((prev) => updateTerminalTab(prev, { ...previewContext, ptyId, ...patch }));
  });

  // 「侧边聊天」卡片:把侧边聊天停靠进这个页签。顶栏下开着的悬浮窗口随之收起,
  // 对话与正在生成的回答原样保留(同一个控制器,只换展示)。
  const openNewTabSideChat = useStableCallback((tabKey) => {
    if (!sidRef.current) {
      toast({ kind: 'err', text: '请先在已有会话中使用 /btw 或 /side' });
      return false;
    }
    setSideChatAnchor(null);
    sideChat.open();
    return selectPreview((prev) => replacePreviewTab(
      openSideChatTab(prev, previewContext),
      { ...previewContext, fromKey: tabKey, toKey: previewSideChatTabKey(previewContext.sessionId) },
    ));
  });

  // 「变更」卡片:Git 仓库开 Git 变更页签(比较基线与右侧「变更」页一致:那里选过
  // 就用选过的,否则取默认基线);不是仓库时开本会话的变更页签。
  const openNewTabChanges = useStableCallback(async (tabKey) => {
    const viewOwner = workbenchOwner;
    const cwd = sidePanelCwd;
    let gitInfo = null;
    if (cwd) {
      try { gitInfo = await gitInfoCache.get(api, cwd, viewOwner); } catch { gitInfo = null; }
    }
    if (workbenchOwnerRef.current !== viewOwner) return false;
    const replaceWithActive = (opened) => replacePreviewTab(opened, {
      ...previewContext,
      fromKey: tabKey,
      toKey: activePreviewTab(opened, previewContext)?.key,
    });
    if (gitInfo?.is_repo) {
      const base = sessionWorkbench.get(viewOwner, `gitBase:${cwd}`, buildBaseCandidates(gitInfo).initial);
      return selectPreview((prev) => replaceWithActive(openGitChangesTab(prev, { ...previewContext, cwd, base })));
    }
    if (!sid) {
      toast({ kind: 'info', text: '当前目录不是 Git 仓库' });
      return false;
    }
    return selectPreview((prev) => replaceWithActive(openSessionChangesTab(prev, {
      scopeKey: previewScope,
      sessionId: sid,
      fileCount: changeSummary.fileCount,
    })));
  });

  // 浏览器页签挂在预览视图的会话键上:会话页是会话 id,新建任务页是草稿身份;
  // 页面本身的 owner 另见 browserSessionId。
  const browserTabSessionId = previewContext.sessionId;
  const showBrowserPage = useCallback((pageId, title, favicon) => {
    if (!browserTabSessionId || !pageId) return;
    return selectPreview((prev) => openBrowserTab(prev, {
      scopeKey: previewScope,
      sessionId: browserTabSessionId,
      pageId,
      title,
      favicon,
    }), () => {
      // 浏览器页签在面板窗口里:页签在那边被选中,主窗口这边不用展开。
      if (!(panelWindowRoleRef.current === 'host' && panelWindowRef.current?.browser === true)) {
        onRevealPreviewPanel?.();
        setPreviewPanelHidden(false);
      }
      void selectAgentBrowserPage(pageId);
    });
  }, [browserTabSessionId, onRevealPreviewPanel, previewScope, selectPreview]);

  const browserOpenPendingRef = useRef(false);
  // options.replaceKey:从空白页签的「浏览器」卡片进来时是那个页签的 key,浏览器页签接替它的位置。
  // 返回值:开成了是页面 id;没开(另一个页面正在开、用户在未保存确认里取消、视图换了)是 false;
  // 出错(已提示)是 null。重新打开关闭的浏览器页签时按它决定记录留不留。
  const openBrowserPreview = useStableCallback(async (url = '', options = null) => {
    if (!(sid || homeBrowserAvailable) || !hasNativeAgentBrowser()) return null;
    if (browserOpenPendingRef.current) return false;
    const replaceKey = typeof options?.replaceKey === 'string' ? options.replaceKey : '';
    // 视图换了(切会话、新建页已发出首条消息)就不再往原视图开页。
    const viewOwner = workbenchOwner;
    const isCurrentView = () => workbenchOwnerRef.current === viewOwner;
    let ownerSessionId = sid;
    if (!ownerSessionId) {
      ownerSessionId = draftBrowserSessionId || reserveDraftBrowserSessionId();
      if (ownerSessionId !== draftBrowserSessionId) setDraftBrowserSessionId(ownerSessionId);
    }
    browserOpenPendingRef.current = true;
    let pageId = null;
    try {
      if (previewFileGuardRef.current.isPending() || !isCurrentView()) return false;
      const created = await createAgentBrowserPage(agentBrowserOwnerForSession({
        sessionId: ownerSessionId,
        workspaceHash: ref?.workspaceHash || '',
      }));
      if (created?.ok === false || !created?.page_id) {
        throw new Error(created?.error || '浏览器操作失败');
      }
      if (!isCurrentView()) {
        await closeAgentBrowserPage(created.page_id);
        return false;
      }
      const shown = await showBrowserPage(
        created.page_id,
        created.title || defaultBrowserTabTitle(),
        created.favicon,
      );
      if (!shown) {
        await closeAgentBrowserPage(created.page_id);
        return false;
      }
      pageId = created.page_id;
      if (replaceKey) {
        setPreviewTabState((prev) => replacePreviewTab(prev, {
          ...previewContext,
          fromKey: replaceKey,
          toKey: previewBrowserTabKey(created.page_id),
        }));
      }
      if (typeof url === 'string' && url) {
        const ready = await waitForAgentBrowserPageReady(created.page_id, {
          isCurrent: isCurrentView,
        });
        if (ready.cancelled) {
          await closeAgentBrowserPage(created.page_id);
          return false;
        }
        if (ready.ok === false) throw new Error(ready.error || '浏览器操作失败');
        const navigated = await runAgentBrowserBridgeAction('aceDesktop_agentBrowserNavigate', {
          page_id: created.page_id, url,
        });
        if (navigated?.ok === false) throw new Error(navigated.error || '浏览器操作失败');
      }
      return pageId;
    } catch (error) {
      toast({ kind: 'err', text: error?.message || '浏览器操作失败' });
      // 页面已经开出来、只是导航失败:页签在,仍算开成了。
      return pageId;
    } finally {
      browserOpenPendingRef.current = false;
    }
  });

  const openNewTabBrowser = useStableCallback((tabKey) => openBrowserPreview('', { replaceKey: tabKey }));

  // 切会话时向 Desktop 对账一次 native 页面池;事件流已经在 App 级持续镜像。
  useEffect(() => {
    if (!browserSessionId || !hasNativeAgentBrowser()) return;
    void reconcileAgentBrowserPageStore(browserSessionId);
  }, [browserSessionId]);

  // 浏览器 / 模拟器页签记录只由主窗口按原生页面列表补齐和收掉,面板窗口不对账、不自动开
  // (浏览器页签跟去面板窗口时也一样,主窗口写的记录会同步过去)。
  const hostOwnsNativeTabs = panelWindowRole === 'panel';

  // 旧版 Desktop 的状态事件不带 owner:退回按「当前会话有正在执行的浏览器工具」
  // 认领,只影响本地登记表镜像,native 已归属的页面不会被抢走。
  useEffect(() => {
    if (!sid || !agentBrowserActivity.active) return undefined;
    const onLegacyBrowserState = (event) => {
      const detail = event?.detail;
      const pageId = String(detail?.page_id || '');
      if (!pageId || detail?.owner || detail?.closed || !detail?.active) return;
      agentBrowserPageStore().commit((state) => (
        claimUnownedAgentBrowserPage(state, pageId, sid, ref?.workspaceHash || '')
      ));
    };
    window.addEventListener(AGENT_BROWSER_STATE_EVENT, onLegacyBrowserState);
    return () => window.removeEventListener(AGENT_BROWSER_STATE_EVENT, onLegacyBrowserState);
  }, [agentBrowserActivity.active, ref?.workspaceHash, sid]);

  // 登记表 → 页签:补缺、去已关闭、同步标题与图标。本 ChatView 首次见到的页面
  // 自动打开并激活(包括用户切走期间 Agent 开的页,切回来时页签就在);再次切回
  // 同一会话不重复抢焦点。
  const revealedBrowserPagesRef = useRef(new Map());
  useEffect(() => {
    if (!browserSessionId || !browserTabSessionId || hostOwnsNativeTabs) return;
    const restoredPages = visiblePreviewTabs(getPreviewTabState(), previewContext)
      .filter((tab) => tab.type === PREVIEW_TAB_TYPES.BROWSER).map((tab) => tab.pageId);
    setPreviewTabState((prev) => syncBrowserTabsForSession(prev, {
      scopeKey: previewScope,
      sessionId: browserTabSessionId,
      pages: sessionBrowserPages,
    }));
    let revealed = revealedBrowserPagesRef.current.get(browserTabSessionId);
    if (!revealed) {
      revealed = new Set(restoredPages);
      revealedBrowserPagesRef.current.set(browserTabSessionId, revealed);
    }
    for (const page of sessionBrowserPages) {
      if (revealed.has(page.pageId)) continue;
      revealed.add(page.pageId);
      showBrowserPage(page.pageId, page.title, page.favicon);
    }
    for (const pageId of Array.from(revealed)) {
      if (!sessionBrowserPages.some((page) => page.pageId === pageId)) {
        revealed.delete(pageId);
      }
    }
  }, [browserSessionId, browserTabSessionId, getPreviewTabState, hostOwnsNativeTabs, previewContext, previewScope, sessionBrowserPages, showBrowserPage, workbenchOwner]);

  // Agent 切换默认目标页(browser_open / 显式选页)且有浏览器工具正在执行时,把
  // 那一页的页签激活到前台;目标不属于本会话(显式操作别的会话的页)则不动。
  const agentBrowserTargetRef = useRef('');
  useEffect(() => {
    const scoped = agentBrowserActivePageId ? `${sid}:${agentBrowserActivePageId}` : '';
    if (!scoped) {
      agentBrowserTargetRef.current = '';
      return;
    }
    if (agentBrowserTargetRef.current === scoped) return;
    agentBrowserTargetRef.current = scoped;
    if (hostOwnsNativeTabs) return;
    if (!sessionBrowserPages.some((page) => page.pageId === agentBrowserActivePageId)) return;
    showBrowserPage(agentBrowserActivePageId);
  }, [agentBrowserActivePageId, hostOwnsNativeTabs, sessionBrowserPages, showBrowserPage, sid]);

  // iOS 模拟器页签。聚焦打开走 selectPreview,不抢焦点的补开
  // 不切换当前页签,直接写状态。
  const showSimulatorTab = useStableCallback((udid = '', title = '', { focus = true } = {}) => {
    if (!sid) return false;
    const options = { scopeKey: previewScope, sessionId: sid, udid, title, focus };
    if (!focus) {
      setPreviewTabState((prev) => openSimulatorTab(prev, options));
      return true;
    }
    return selectPreview((prev) => openSimulatorTab(prev, options), () => {
      onRevealPreviewPanel?.();
      setPreviewPanelHidden(false);
    });
  });

  // 手动入口:已有模拟器页签就聚焦最近一个;否则打开选择页,由面板按「会话已绑定的
  // 设备 → 唯一已启动的设备 → 用户选择」确定设备。
  const openIosSimulatorPreview = useStableCallback(() => {
    const existing = simulatorTabsForSession(getPreviewTabState(), sid);
    const target = existing[existing.length - 1];
    return showSimulatorTab(target?.udid || '', target?.title || '');
  });

  const retargetSimulatorPreview = useStableCallback((tabKey, udid, title) => {
    if (!sid || !udid) return;
    setPreviewTabState((prev) => retargetSimulatorTab(prev, {
      scopeKey: previewScope, sessionId: sid, tabKey, udid, title,
    }));
  });

  // transcript 里的 ios_simulator 工具结果驱动页签,与上面 Agent 浏览器「每会话已揭示
  // 集合」同一思路:每个会话首次加载完历史时只记下最近一条结果、不动页签(打开旧会话
  // 不会弹出模拟器);之后最近一条结果变了 —— 本视图在线期间新到的结果,或切走期间
  // 新增、切回时随历史载入的结果 —— 才执行:attach 打开并聚焦,其它带 udid 的动作在
  // 未打开时补开(不抢焦点),detach 关闭。key 是 tool_call_id,重载会话不会变。
  const latestSimulatorEvent = useMemo(() => latestIosSimulatorEvent(items), [items]);
  const handledSimulatorEventsRef = useRef(new Map());
  useEffect(() => {
    if (!sid || transcriptLoadState !== 'loaded') return;
    const key = latestSimulatorEvent?.key || '';
    const handled = handledSimulatorEventsRef.current;
    if (!handled.has(sid)) {
      handled.set(sid, key);
      return;
    }
    if (handled.get(sid) === key) return;
    handled.set(sid, key);
    if (hostOwnsNativeTabs) return;
    const openUdids = simulatorTabsForSession(getPreviewTabState(), sid).map((tab) => tab.udid);
    const action = iosSimulatorTabAction(latestSimulatorEvent, { openUdids });
    if (action.type === 'open') {
      showSimulatorTab(action.udid, action.title, { focus: action.focus });
    } else if (action.type === 'close') {
      setPreviewTabState((prev) => closeSimulatorTab(prev, {
        scopeKey: previewScope, sessionId: sid, udid: action.udid,
      }));
    }
  }, [getPreviewTabState, hostOwnsNativeTabs, latestSimulatorEvent, previewScope, setPreviewTabState, showSimulatorTab, sid, transcriptLoadState]);

  const openSessionChangePreview = useStableCallback((filePath, turnUserMessageId = '') => {
    if (!sid || !filePath) return;
    const turnChangeSet = turnUserMessageId
      ? turnChangeSets.find((set) => set.userMessageId === turnUserMessageId)
      : null;
    return selectPreview((prev) => openSessionChangesTab(prev, {
      scopeKey: previewScope,
      sessionId: sid,
      expandedFile: filePath,
      fileCount: turnUserMessageId
        ? (turnChangeSet?.summary?.fileCount || 0)
        : changeSummary.fileCount,
      turnUserMessageId,
    }), () => {
      if (panelWindowRoleRef.current === 'host') return;
      if (!responsiveSidebars?.requestRightPopup(true) && sidePanelCollapsed) onToggleSidePanel?.();
      setPopupNavigationCollapsed(null);
      setPreviewPanelHidden(false);
    });
  });

  // 变更列表里点文件:页签按回合打开时,仍在那一回合的范围里定位。
  const openListSessionChange = useStableCallback((filePath) => (
    openSessionChangePreview(filePath, sessionChangeList?.turnUserMessageId || '')
  ));

  // 后台任务页签(详情栏里每个会话一个)。taskId:字符串 = 定位到该任务(空串 = 任务列表);
  // 不传 = 保留页签里正在看的任务(三点菜单入口)。
  const openBackgroundTasksPreview = useStableCallback((taskId) => {
    if (!sid) return false;
    return selectPreview((prev) => openBackgroundTasksTab(prev, {
      scopeKey: previewScope,
      sessionId: sid,
      taskId: typeof taskId === 'string' ? taskId : undefined,
    }), () => {
      if (panelWindowRoleRef.current === 'host') return;
      if (!responsiveSidebars?.requestRightPopup(true) && sidePanelCollapsed) onToggleSidePanel?.();
      setPopupNavigationCollapsed(null);
      setPreviewPanelHidden(false);
    });
  });
  const selectBackgroundTask = useStableCallback((taskId) => {
    if (!sid) return;
    setPreviewTabState((prev) => updateBackgroundTasksTab(prev, { sessionId: sid, taskId }));
  });
  const abortSubagentTask = useStableCallback((task) => {
    if (subagentTasks.abortTask(task.id) === false) {
      toast({ kind: 'err', text: '停止请求发送失败，连接恢复后请重试' });
    }
  });
  const backgroundTasksContent = sid && activePreview?.type === PREVIEW_TAB_TYPES.BACKGROUND_TASKS ? (
    <BackgroundTasksView
      tasks={backgroundTaskList}
      taskId={activePreview.taskId || ''}
      onSelectTask={selectBackgroundTask}
      workspaceHash={subagentWorkspaceHash}
      onAbort={abortSubagentTask}
      onStopCommand={backgroundTasks.stop}
      readCommandOutput={backgroundTasks.readOutput}
      messageAutoCollapse={messageAutoCollapse}
    />
  ) : null;

  // git 变更点击文件 → 在中间详情栏开/聚焦「变更」页签(复刻会话级变更旧行为)。
  // gitBase 只有从 SidePanel 导航列表点击时才带;详情栏内点文件不带,由
  // openGitChangesTab 保留页签原 base。
  const openGitChangePreview = useStableCallback((filePath, gitBase, gitFileCount) => {
    if (!previewContext.sessionId || !filePath) return;
    return selectPreview((prev) => openGitChangesTab(prev, {
      ...previewContext,
      cwd: sidePanelCwd,
      base: gitBase,
      expandedFile: filePath,
      fileCount: gitFileCount,
    }), () => {
      if (panelWindowRoleRef.current === 'host') return;
      if (!responsiveSidebars?.requestRightPopup(true) && sidePanelCollapsed) onToggleSidePanel?.();
      setPopupNavigationCollapsed(null);
      setPreviewPanelHidden(false);
    });
  });

  // SidePanel 切基线时,若「变更」页签已打开则同步其 base(详情栏跟着换比较对象)。
  const updateGitChangeBase = useStableCallback((gitBase) => {
    if (!previewContext.sessionId) return;
    setPreviewTabState((prev) => updateGitChangesTab(prev, { ...previewContext, base: gitBase || '' }));
  });

  const activatePreview = useStableCallback((tabKey) => {
    const tab = previewTabs.find((candidate) => candidate.key === tabKey);
    return selectPreview((prev) => activatePreviewTab(prev, {
      ...previewContext,
      tabKey,
    }), () => {
      if (tab?.type === PREVIEW_TAB_TYPES.BROWSER && tab.pageId) {
        void selectAgentBrowserPage(tab.pageId);
      }
    });
  });

  const refreshPreview = useStableCallback((tabKey) => {
    setPreviewTabState((prev) => refreshPreviewTab(prev, {
      ...previewContext,
      tabKey,
    }));
  });

  const updateFilePreviewDraft = useStableCallback((tabKey, patch) => {
    setPreviewTabState((prev) => updateFileTabDraft(prev, {
      ...previewContext,
      tabKey,
      patch,
    }));
  });

  useEffect(() => {
    const transition = nextAutoPreviewRefresh(previewAutoRefreshRef.current, {
      sid,
      busy,
      turnKey: lastUserTurnKey,
      activeTab: activePreview,
      changedPaths: latestSuccessfulChangedFiles,
    });
    previewAutoRefreshRef.current = transition.state;
    if (transition.tabKey) refreshPreview(transition.tabKey);
  }, [activePreview, busy, lastUserTurnKey, latestSuccessfulChangedFiles, previewContext, refreshPreview, sid]);

  const previewTabsForCloseAction = useStableCallback((kind, tabKey = '') => {
    if (kind === 'all') return previewTabs;
    const index = previewTabs.findIndex((tab) => tab.key === tabKey);
    if (index < 0) return [];
    if (kind === 'one') return [previewTabs[index]];
    if (kind === 'others') return previewTabs.filter((tab) => tab.key !== tabKey);
    if (kind === 'right') return previewTabs.slice(index + 1);
    return [];
  });

  const performPreviewClose = useStableCallback((kind, tabKey = '') => {
    const affected = previewTabsForCloseAction(kind, tabKey);
    if (affected.length === 0) return;
    // 浏览器页的网址只在页面登记表里,页面关掉后就查不到了:先取下来,记进「最近关闭」用。
    const pages = agentBrowserPageStoreSnapshot()?.pages || {};
    const browserUrls = new Map(affected
      .filter((tab) => tab.type === PREVIEW_TAB_TYPES.BROWSER && tab.pageId)
      .map((tab) => [tab.pageId, pages[tab.pageId]?.url || '']));
    affected.forEach((tab) => {
      if (tab.type === PREVIEW_TAB_TYPES.BROWSER && tab.pageId) {
        void closeAgentBrowserPage(tab.pageId);
      } else if (tab.type === PREVIEW_TAB_TYPES.TERMINAL && tab.ptyId) {
        // 关终端页签 = 结束这个终端(与底部控制台关 tab 相同)。
        disposePreviewTerminal(tab.ptyId);
        api.deletePty(tab.ptyId).catch(() => {});
      }
    });
    setPreviewTabState((prev) => {
      const options = { ...previewContext, tabKey };
      let closed;
      // 面板拉出后本窗口只管自己显示的那部分页签:逐个关,不碰另一个窗口里的。
      if (panelWindowRole && kind !== 'one') {
        closed = affected.reduce((next, tab) => closePreviewTab(next, { ...previewContext, tabKey: tab.key }), prev);
      } else if (kind === 'one') closed = closePreviewTab(prev, options);
      else if (kind === 'others') closed = closeOtherPreviewTabs(prev, options);
      else if (kind === 'right') closed = closePreviewTabsToRight(prev, options);
      else closed = closeVisiblePreviewTabs(prev, options);
      // 用户自己关掉的页签记进「最近关闭」,Ctrl+Shift+T 逐个重新打开(lib/closedPreviewTabs.js)。
      return rememberClosedPreviewTabs(closed, {
        ...previewContext,
        before: prev,
        tabKeys: affected.map((tab) => tab.key),
        browserUrl: (pageId) => browserUrls.get(pageId) || '',
      });
    });
    trimClosedPreviewHistory();
    // 关掉侧边聊天页签等同把悬浮窗口最小化:结束正在生成的回答。停靠 / 弹出不走这里。
    if (affected.some((tab) => tab.type === PREVIEW_TAB_TYPES.SIDE_CHAT)) sideChat.close();
    if (affected.length >= previewTabs.length && sidePanelMaximized) {
      onToggleSidePanelMaximized?.();
    }
  });

  const requestPreviewClose = useStableCallback((kind, tabKey = '') => {
    const affected = previewTabsForCloseAction(kind, tabKey);
    if (affected.length === 0) return;
    const keys = new Set(affected.map((tab) => tab.key));
    return runAfterFileApproval(requestPreviewApproval(
      () => visiblePreviewTabs(getPreviewTabState(), previewContext)
        .filter((tab) => keys.has(tab.key)),
      'close',
    ), () => performPreviewClose(kind, tabKey));
  });

  const closePreview = useStableCallback((tabKey) => {
    requestPreviewClose('one', tabKey);
  });

  // 重新打开一条「最近关闭」的记录。返回 'opened'(开成了)、'cancelled'(用户在未保存确认里
  // 取消,或这个窗口开不了:记录留着)、'failed'(开不成:已提示,记录丢掉)。
  // replaceKey:从新标签页「最近关闭」里点的,恢复出来的页签接替那个空白页签;否则放回原位。
  const restoreClosedPreview = useStableCallback(async (record, replaceKey = '') => {
    const context = previewContext;
    const viewOwner = workbenchOwner;
    const unavailable = () => {
      toast({ kind: 'err', text: `无法重新打开「${closedPreviewTabLabel(record)}」` });
      return 'failed';
    };
    const place = (state, key) => {
      if (!key) return state;
      return replaceKey
        ? replacePreviewTab(state, { ...context, fromKey: replaceKey, toKey: key })
        : placePreviewTabAt(state, context, key, record.index);
    };
    const reveal = () => {
      // 面板在别的窗口里:页签出现在那边,主窗口这边不用展开。
      if (panelWindowRoleRef.current !== 'host') revealPreviewPanel();
    };
    // 同步打开的页签在同一次状态更新里放回原位。
    const openWith = async (producer, after) => {
      const opened = await selectPreview((prev) => {
        const next = producer(prev);
        return place(next, activePreviewTab(next, context)?.key);
      }, () => {
        reveal();
        after?.();
      });
      return opened ? 'opened' : 'cancelled';
    };
    switch (record.type) {
      case PREVIEW_TAB_TYPES.FILE:
        if (!previewScope) return unavailable();
        return openWith((prev) => (record.path
          ? openFileTab(prev, { ...context, cwd: record.cwd, path: record.path, line: record.line || null, newTab: true })
          : openFilesTab(prev, { ...context, cwd: record.cwd })));
      case PREVIEW_TAB_TYPES.SESSION_CHANGES:
        if (!sid) return unavailable();
        return openWith((prev) => openSessionChangesTab(prev, {
          scopeKey: previewScope,
          sessionId: sid,
          expandedFile: record.expandedFile,
          fileCount: record.fileCount,
          turnUserMessageId: record.turnUserMessageId,
        }));
      case PREVIEW_TAB_TYPES.GIT_CHANGES:
        if (!context.sessionId) return unavailable();
        return openWith((prev) => openGitChangesTab(prev, {
          ...context,
          cwd: record.cwd || sidePanelCwd,
          base: record.base,
          expandedFile: record.expandedFile,
          fileCount: record.fileCount,
        }));
      case PREVIEW_TAB_TYPES.BACKGROUND_TASKS: {
        // 后台任务页签只有 openBackgroundTasksPreview 一个打开入口(subagentPanelSplitArchitecture.test.js)。
        if (!sid) return unavailable();
        if (!await openBackgroundTasksPreview(record.taskId)) return 'cancelled';
        setPreviewTabState((prev) => place(prev, activePreviewTab(prev, context)?.key));
        return 'opened';
      }
      case PREVIEW_TAB_TYPES.SIMULATOR:
      case PREVIEW_TAB_TYPES.SIDE_CHAT:
        // 模拟器和侧边聊天页签只留在主窗口(lib/panelWindow.js),在面板窗口里不开,记录留给主窗口。
        if (panelWindowOnly) {
          toast({ kind: 'info', text: `「${closedPreviewTabLabel(record)}」要在主窗口里重新打开` });
          return 'cancelled';
        }
        if (!sid) return unavailable();
        if (record.type === PREVIEW_TAB_TYPES.SIMULATOR) {
          return openWith((prev) => openSimulatorTab(prev, {
            scopeKey: previewScope, sessionId: sid, udid: record.udid, title: record.title,
          }));
        }
        if (!titleActionStates.sideChat.enabled) return unavailable();
        // 侧边聊天的对话还在页面内存里:停靠回页签,对话原样回来。
        return openWith((prev) => openSideChatTab(prev, context), () => {
          setSideChatAnchor(null);
          sideChat.open();
        });
      case PREVIEW_TAB_TYPES.TERMINAL: {
        // 关页签时终端已经结束:重新打开是在同一个位置开一个同类型的新终端。
        if (!health?.console?.available) return unavailable();
        let info;
        try {
          info = await api.createPty(ptyCreateOptions({
            shellId: record.shellId, cwd: sidePanelCwd || consoleCwd, owner: viewOwner,
          }));
        } catch (error) {
          toast({ kind: 'err', text: error?.message || '启动终端失败' });
          return 'failed';
        }
        if (workbenchOwnerRef.current !== viewOwner) {
          api.deletePty(info.id).catch(() => {});
          return 'cancelled';
        }
        const result = await openWith((prev) => openTerminalTab(prev, {
          ...context, ptyId: info.id, title: info.title, shellId: record.shellId,
        }));
        if (result !== 'opened') api.deletePty(info.id).catch(() => {});
        return result;
      }
      case PREVIEW_TAB_TYPES.BROWSER: {
        if (!((sid || homeBrowserAvailable) && hasNativeAgentBrowser())) return unavailable();
        const pageId = await openBrowserPreview(record.url, replaceKey ? { replaceKey } : null);
        if (pageId === false) return 'cancelled';
        if (!pageId) return 'failed';
        if (!replaceKey) {
          setPreviewTabState((prev) => placePreviewTabAt(prev, context, previewBrowserTabKey(pageId), record.index));
        }
        return 'opened';
      }
      default:
        return 'failed';
    }
  });

  // Ctrl+Shift+T、页签右键「重新打开关闭的标签页」、新标签页「最近关闭」。id 为空从最近关的开始;
  // 对应页签已经开着的记录直接丢掉、接着看下一条,保证按一次总有一个页签回来。
  const reopenClosedPendingRef = useRef(false);
  const reopenClosedPreview = useStableCallback(async (id = '', { replaceKey = '' } = {}) => {
    if (reopenClosedPendingRef.current) return false;
    reopenClosedPendingRef.current = true;
    const context = previewContext;
    const viewOwner = workbenchOwner;
    const forget = (recordId) => {
      if (workbenchOwnerRef.current !== viewOwner) return;
      setPreviewTabState((prev) => forgetClosedPreviewTab(prev, context, recordId));
    };
    try {
      for (;;) {
        const records = closedPreviewTabs(getPreviewTabState(), context);
        const record = id ? records.find((item) => item.id === id) : records[records.length - 1];
        if (!record) return false;
        if (closedPreviewTabIsOpen(getPreviewTabState(), context, record)) {
          forget(record.id);
          if (id) return false;
          continue;
        }
        const result = await restoreClosedPreview(record, replaceKey);
        if (result === 'cancelled') return false;
        forget(record.id);
        return result === 'opened';
      }
    } finally {
      reopenClosedPendingRef.current = false;
    }
  });
  useAppShortcuts({
    reopenPreviewTab: () => {
      if (!showSidePanel || closedPreviewTabs(getPreviewTabState(), previewContext).length === 0) return false;
      void reopenClosedPreview();
    },
  });
  // 新标签页和页签右键菜单用:当前视图里还能重新打开的记录(已经开着的不算),最近关的在前。
  // 只在列表真的变了时换新数组:它在详情面板 renderedBody 的依赖里,终端 / 浏览器标题这类与它
  // 无关的页签状态写入不该让当前页签的内容整块重渲染。
  const reopenableRecords = closedPreviewTabs(previewTabState, previewContext)
    .filter((record) => !closedPreviewTabIsOpen(previewTabState, previewContext, record));
  const reopenableKey = reopenableRecords.map((record) => record.id).join('\n');
  // eslint-disable-next-line react-hooks/exhaustive-deps
  const reopenablePreviews = useMemo(() => reopenableRecords.slice().reverse(), [reopenableKey]);

  // 面板窗口里一个页签都没有时补一个空白页签:窗口里总有东西可点,不会只剩一片空白。
  // 等会话载入完再补(工作目录定下来之前算不出当前视图的页签)。
  useEffect(() => {
    if (!panelWindowOnly || previewTabs.length > 0 || !previewScope || transcriptLoadState !== 'loaded') return;
    setPreviewTabState((prev) => (
      panelWindowTabs(visiblePreviewTabs(prev, previewContext), 'panel', { browser: panelWindowBrowser }).length > 0
        ? prev
        : openNewTab(prev, previewContext)
    ));
  }, [panelWindowBrowser, panelWindowOnly, previewContext, previewScope, previewTabs.length, setPreviewTabState, transcriptLoadState]);

  // 面板被拉出去时,终端页签跟着去了那个窗口,由那边重新连接。本窗口留着的终端实例要断开
  // (同一个终端两处各连一次会互相抢窗口尺寸);只断连接,不结束终端。
  useEffect(() => {
    if (panelWindowRole !== 'host') return;
    for (const tab of allPreviewTabs) {
      if (tab.type === PREVIEW_TAB_TYPES.TERMINAL && tab.ptyId) disposePreviewTerminal(tab.ptyId);
    }
  }, [allPreviewTabs, panelWindowRole]);

  const panelWindowAvailable = !!panelWindow?.available && !!sid && !panelWindowRole;
  // position:新窗口左上角的屏幕坐标(把页签拖到窗口外松手时给),点按钮时不给。
  const openPanelWindowAt = useStableCallback((position = null) => {
    if (panelWindow?.open?.(position) === false) toast({ kind: 'err', text: '面板窗口没有打开' });
  });
  const popOutPanelWindow = useStableCallback(() => openPanelWindowAt());
  // 页签拖到窗口外松手 = 点「在新窗口中打开」:整个面板拉出去,窗口摆在松手的地方。
  const dragPreviewTabOutOfWindow = useStableCallback((_tabKey, position) => openPanelWindowAt(position));
  const dockPanelWindow = useStableCallback(() => panelWindow?.dock?.());
  // 页签栏操作区第一个按钮:没拉出时是「拉出」,拉出后(两个窗口里)都是「放回主窗口」。
  const panelWindowAction = useMemo(() => {
    if (panelWindowRole) return { kind: 'dock', onClick: dockPanelWindow };
    return panelWindowAvailable ? { kind: 'popOut', onClick: popOutPanelWindow } : null;
  }, [dockPanelWindow, panelWindowAvailable, panelWindowRole, popOutPanelWindow]);

  // 新标签页「最近」里点文件:用文件预览替换这个空白浏览器页签(Codex 同款),
  // 文件页签打开成功后才关掉浏览器页,不会留下空白页。
  const replaceBrowserTabWithFile = useStableCallback(async (tabKey, path) => {
    const opened = await openFilePreview(path);
    if (opened && tabKey) closePreview(tabKey);
  });

  const closeAllPreviews = useStableCallback(() => {
    requestPreviewClose('all');
  });

  const closeOtherPreviews = useStableCallback((tabKey) => {
    requestPreviewClose('others', tabKey);
  });

  const closePreviewsToRight = useStableCallback((tabKey) => {
    requestPreviewClose('right', tabKey);
  });

  const hidePreviewPanel = useStableCallback(() => {
    return runAfterFileApproval(requestActiveFileLeave(), () => setPreviewPanelHidden(true));
  });

  const reorderPreview = useStableCallback((sourceKey, targetKey, placement) => {
    setPreviewTabState((prev) => reorderPreviewTab(prev, {
      ...previewContext,
      sourceKey,
      targetKey,
      placement,
    }));
  });

  // Home and auxiliary pages share the same workspace navigation and previews.
  let homeContent = null;
  if (!sid && !children) {
    const homeProjectName = selectedHomeWorkspace?.name || '当前项目';
    // 设置 > 外观 > 首页「标题」填了就用用户的原文(不翻译),没填用内置文案。
    const homeProjectTitle = customHomeTitle({
      noWorkspace: !!selectedHomeWorkspace?.noWorkspace,
      workspaceName: homeProjectName,
      noWorkspaceTitle: homeTitleNoWorkspace,
      workspaceTitle: homeTitleWorkspace,
    }) ?? (selectedHomeWorkspace?.noWorkspace
      ? '我们该做什么？'
      : `我们该在 ${homeProjectName} 中做什么？`);
    const homeProjectLabel = homeWorkspaces.find(w => w.hash === homeWorkspaceHash)?.name
      || selectedHomeWorkspace?.name
      || '当前项目';
    homeContent = (
      <div
        className="ace-home-drop-scope ace-chat-file-drop-scope flex-1 min-h-0 min-w-0 flex flex-col bg-surface"
        data-chat-file-drop-scope="true"
        data-session-content-loading-anchor="true"
        data-file-drop-active={chatFileDropActive ? 'true' : undefined}
        onDragEnter={handleChatFileDragEnter}
        onDragOver={handleChatFileDragOver}
        onDragLeave={handleChatFileDragLeave}
        onDrop={handleChatFileDrop}
      >
        <div className="ace-home-panel ace-scrollbar flex-1">
          <div className="ace-home-content">
            {/* 设置 > 外观 > 首页「图标」:无 = 不画;自定义 = 用户的图;否则是主题的动态 Logo。
                元旦主题里 Logo 让位给动画拼出的 2027,和标题连成一句。 */}
            {!homeIconHidden && homeIconUrl && <CustomHomeIcon url={homeIconUrl} size={homeIconSize} shape={homeIconShape} />}
            {homeScene ? <HomeSceneYear /> : !homeIconHidden && !homeIconUrl && <InteractiveHomeLogo enabled={homeLogoEffectEnabled} />}
            <h1 className="ace-home-title">{homeProjectTitle}</h1>
            <div data-tour-target="home-composer" className="ace-home-composer">
              {questionForView ? (
                <QuestionPicker
                  request={questionForView}
                  onResolve={resolveQuestion}
                  originLabel={questionOriginLabel}
                />
              ) : (
                <InputBar
                  showSessionTime={showSessionTime}
                  ref={inputRef}
                  mainComposer
                  variant="hero"
                  attentionRequest={homeComposerAttentionRequest}
                  pathReferenceApi={api}
                  currentSessionId=""
                  draftRevision={composerDraftRevision}
                  cwd={selectedHomeWorkspace?.cwd || ''}
                  expertOptions={recentExperts}
                  selectedExpertId={composerExpertId}
                  selectedExpertName={composerExpert?.display_name || ''}
                  selectedExpertType={composerExpert?.type || 'agent'}
                  expertRemoving={expertDetaching}
                  onSelectExpert={selectComposerExpert}
                  onRemoveExpert={detachComposerExpert}
                  onOpenExpertComponents={() => setExpertPickerOpen(true)}
                  history={composerHistory}
                  historyEntries={composerHistoryEntries}
                  value={composerValue}
                  onChange={handleComposerChange}
                  onSubmit={submit}
                  submitting={homeSubmitting || reasoningSwitching}
                  placeholder="向 ACECode 描述任务，或输入 / 命令..."
                  {...composerInputProps}
                  fileDropManagedExternally
                  onFileDragActiveChange={setChatFileDropActive}
                  sessionControls={{
                    model: homeModelLabel,
                    modelOptions,
                    selectedModelName: homeModelName,
                    modelLoad: homeModelLoad,
                    modelSwitching: modelSwitching || reasoningSwitching,
                    modelRefreshing,
                    reasoningOptions: composerReasoningOptions(selectedHomeModel, homeReasoningEffort),
                    reasoningDisabled: homeSubmitting || composerSubmitting || reasoningSwitching || modelSwitching || modelRefreshing,
                    onReasoningChange: changeComposerReasoning,
                    onModelChange: changeComposerModel,
                    onRefreshModels: refreshSessionModels,
                    onOpenModelSettings,
                    tokenBudget: homeTokenBudget,
                    permissionMode,
                    showPermission: !!permissionMode,
                    permissionSwitching,
                    onPermissionModeChange: changeComposerPermissionMode,
                  }}
                />
              )}
            </div>
            <div className="flex items-center gap-2 mr-auto ml-0">
            <div className="relative">
              <button
                ref={projectAnchorRef}
                data-tour-target="home-workspace"
                type="button"
                aria-expanded={projectDropdownOpen}
                className="ace-home-project-row group"
                onClick={() => setProjectDropdownOpen(!projectDropdownOpen)}
                title={selectedHomeWorkspace?.cwd || homeProjectName}
              >
                <VsIcon name="folder" size={15} />
                <span className="text-fg-mute">项目</span>
                <span className="ace-home-project-select truncate">
                  {homeProjectLabel}
                </span>
                <VsIcon name="expandDown" size={14} className="opacity-50 group-hover:opacity-100 transition-opacity -ml-[2px]" />
                {homeSubmitting && <span className="ace-spinner w-3 h-3 ml-1" />}
              </button>

              {projectDropdownOpen && (
                  <AnchoredMenu
                    anchorRef={projectAnchorRef}
                    onClose={() => setProjectDropdownOpen(false)}
                    width={280}
                    maxHeightRatio={0.4}
                    className="ace-home-project-menu bg-surface border border-border ace-shadow rounded-xl z-50 py-1.5"
                  >
                    <div className="px-3 pb-1 mb-1 text-[11px] font-semibold text-fg-mute border-b border-border/50 uppercase tracking-wider">
                      工作区
                    </div>
                    <button
                      type="button"
                      className="group w-full h-8 px-3 text-left text-[13px] flex items-center gap-2 text-fg hover:bg-surface-hi transition-colors"
                      onClick={() => {
                        setProjectDropdownOpen(false);
                        setCreateProjectOpen(true);
                      }}
                    >
                      <VsIcon name="newSession" size={15} className="text-fg-mute group-hover:text-fg shrink-0" />
                      <span className="truncate">新建项目</span>
                    </button>
                    <button
                      type="button"
                      className="group w-full h-8 px-3 text-left text-[13px] flex items-center gap-2 text-fg hover:bg-surface-hi transition-colors"
                      onClick={handleOpenExistingDirectory}
                    >
                      <VsIcon name="folderOpen" size={15} className="text-fg-mute group-hover:text-fg shrink-0" />
                      <span className="truncate">打开现有目录</span>
                    </button>
                    <div className="my-1 border-t border-border/50" aria-hidden="true" />
                    {homeWorkspaces.map((w) => (
                      <button
                        key={w.hash || w.cwd || w.name}
                        type="button"
                        className={clsx(
                          "w-full text-left px-3 py-1.5 text-[13px] flex flex-col gap-[2px] transition-colors",
                          w.hash === homeWorkspaceHash ? "bg-accent/10 text-accent font-medium" : "text-fg hover:bg-surface-hi"
                        )}
                        onClick={() => selectHomeWorkspace(w)}
                      >
                        <div className="truncate leading-tight">{w.name}</div>
                        <div className={clsx("text-[10.5px] truncate leading-tight", w.hash === homeWorkspaceHash ? "text-accent/60" : "text-fg-mute/70")} title={w.cwd}>
                          {w.cwd.replace(/\\/g, '/')}
                        </div>
                      </button>
                    ))}
                    <div className="my-1 border-t border-border/50" aria-hidden="true" />
                    <button
                      type="button"
                      className={clsx(
                        "w-full text-left px-3 py-2 text-[13px] transition-colors",
                        !homeWorkspaceHash ? "bg-accent/10 text-accent font-medium" : "text-fg hover:bg-surface-hi"
                      )}
                      onClick={() => selectHomeWorkspace(noHomeWorkspaceOption())}
                    >
                      <div className="truncate leading-tight">{noHomeWorkspaceOption().name}</div>
                    </button>
                  </AnchoredMenu>
              )}
            </div>
            <GitSessionPill
              key={workbenchOwner}
              owner={workbenchOwner}
              api={api}
              cwd={selectedHomeWorkspace?.cwd || ''}
              variant="hero"
              busy={homeSubmitting}
              onIntentChange={handleGitPillIntentChange}
            />
            </div>
            <HomeIntentPromptCards suggestions={homeIntentSuggestions} disabled={homeSubmitting}
              onSelect={(item) => onHomeIntentPrompt?.(item, selectedHomeWorkspace)} />
          </div>
          {homeCorner}
        </div>

        {createProjectOpen && (
          <CreateProjectModal
            api={api}
            onClose={() => setCreateProjectOpen(false)}
            onCreated={handleProjectCreated}
          />
        )}
        <ChatFileDropOverlay active={chatFileDropActive} />
      </div>
    );
  }

  const chatColumnStyle = previewPanelMaximized
    ? undefined
    : (layoutWidth > 0
      ? {
          flex: `0 0 ${Math.max(0, effectiveChatWidth)}px`,
          width: Math.max(0, effectiveChatWidth),
          minWidth: Math.min(MIN_CHAT_WIDTH, Math.max(0, effectiveChatWidth)),
        }
      : { minWidth: MIN_CHAT_WIDTH });
  const previewShellStyle = previewPanelMaximized
    ? {
        flex: '1 1 auto',
        width: 'auto',
      }
    : {
        width: rightPopup ? rightPopupWidth
          : Math.max(0, effectivePreviewPanelWidth
            + (listColumnHidden ? 0 : effectiveSidePanelWidth)),
      };
  const previewListWidth = rightPopup ? popupNavigationWidth
    : Math.max(0, layoutWidth > 0 && !previewPanelMaximized && !listColumnHidden
      ? effectiveSidePanelWidth : sidePanelWidth);

  // 侧边聊天的对话部分:悬浮窗口与详情面板页签共用同一份(同一个控制器)。
  const sideChatViewProps = {
    turns: sideChatState.turns,
    draft: sideChatState.draft,
    busy: sideChatState.busy,
    stopping: sideChatState.stopping,
    queued: sideChatState.queued,
    queuePaused: sideChatState.queuePaused,
    onDraftChange: sideChat.setDraft,
    onSubmit: sideChat.submitDraft,
    onStop: sideChat.stop,
    onCancelQueued: sideChat.cancelQueued,
    onResumeQueue: sideChat.resumeQueue,
    composerProps: {
      pathReferenceApi: api,
      cwd: sidePanelCwd,
      currentSessionId: sid,
      composerContent: sideChatState.composerContent,
      attachments: sideChatState.attachments,
      history: sideChatState.inputHistory.map((entry) => entry.text),
      historyEntries: sideChatState.inputHistory,
      onMediaFiles: sideChat.addFiles,
      onRemoveAttachment: sideChat.removeAttachment,
      onLargeTextPaste: (text) => sideChat.paste(text),
      onReplacePasteBlock: (id, text) => sideChat.paste(text, id),
      onRetryPasteUpload: sideChat.retryUpload,
      onRetryAttachment: sideChat.retryUpload,
      attachmentTextLoader: api.readAttachmentText,
      submitting: composerContentAttachments(sideChatState.composerContent, sideChatState.attachments)
        .some((item) => item.uploading || item.upload_error || !item.id),
      sessionControls: {
        showPermission: false,
        model: sideChatState.modelName || currentModelLabel,
        modelOptions: displayedModelOptions,
        selectedModelName: sideChatState.modelName || currentModelName,
        modelRefreshing,
        onRefreshModels: refreshSessionModels,
        onOpenModelSettings: onOpenModelSettings ? () => {
          // 悬浮窗口会挡住设置页,先收起;停靠在页签里不挡,留着。
          if (!sideChatDocked) sideChat.close();
          onOpenModelSettings();
        } : undefined,
        onModelChange: (name) => sideChat.setModel(name),
        reasoningOptions: composerReasoningOptions(sideChatModel, sideChatState.reasoningEffort),
        onReasoningChange: (effort) => sideChat.setModel(sideChatState.modelName || currentModelName, effort),
      },
    },
    onClear: sideChat.clear,
    onFileLink: handleTranscriptFileLink,
    fileLinkCwd: sidePanelCwd,
    mainBusy: busy,
    onSendEdit: sideChat.editSend,
    onSendConfirm: sideChat.confirmSend,
    onSendCancel: sideChat.cancelSend,
    onStartSend: sideChat.startSendToMain,
  };
  // 面板窗口自己画标题条时(没有系统标题栏),页签栏兼作标题条;「放回主窗口」由窗口外壳画。
  const panelWindowChrome = panelWindowRole === 'panel' ? (panelWindow?.chrome || null) : null;
  // 当前页签右侧的列表:文件页签是文件树,变更页签是变更文件列表(PreviewDetailsPanel 摆放)。
  const activeFilePath = activePreview?.type === PREVIEW_TAB_TYPES.FILE
    && activePreview.path && (activePreview.cwd || sidePanelCwd) === sidePanelCwd
    ? activePreview.path : '';
  const previewListPane = sidePanelMounted && previewListAvailable ? (
    <SidePanel
      key={workbenchOwner}
      owner={workbenchOwner}
      sessionRef={ref}
      sessionId={sid}
      cwd={sidePanelCwd}
      mode={previewListMode}
      changesKind={activePreview?.type === PREVIEW_TAB_TYPES.GIT_CHANGES ? 'git' : 'session'}
      messages={stableChangeMessages}
      changeGroups={changeGroups}
      changeSummary={changeSummary}
      listChangeGroups={sessionChangeList?.groups || null}
      listChangeSummary={sessionChangeList?.summary || null}
      fileRefreshKey={fileTreeRefreshKey}
      fileLocateRequest={fileLocateRequest}
      filesEnabled={sidePanelFilesEnabled}
      collapsed={!previewListVisible}
      busy={busy}
      activeFilePath={activeFilePath}
      onOpenFilePreview={openFilePreview}
      onOpenSessionChangePreview={openListSessionChange}
      onOpenGitChangePreview={openGitChangePreview}
      onGitBaseChange={updateGitChangeBase}
      selectedChangeFile={selectedChangeFile}
      selectedChangeFileRevision={selectedChangeFileRevision}
      selectedGitChangeFile={selectedGitChangeFile}
    />
  ) : null;

  // 侧边聊天页签的内容(只在该页签激活时渲染,PreviewDetailsPanel 原样放进页签内容区)。
  const sideChatContent = activePreview?.type === PREVIEW_TAB_TYPES.SIDE_CHAT
    ? <SideChatPanel {...sideChatViewProps} />
    : null;

  // 顶栏右侧按钮组在每个页面都是同一份:新建任务首页、定时任务页、专家组件页也渲染它,
  // 只是没有会话可作用时按钮禁用、不显示标题。
  const titleActionStates = sessionTitleActionStates({
    sessionId: sid,
    auxiliaryPage: !!children,
    auxiliaryTitle: auxiliaryTitle?.title || '',
    readOnly: readOnlyExternalSession,
    starting: sessionStartMaskShown,
    summaryToggle: !!onToggleSummaryPanel,
    agentBrowser: hasNativeAgentBrowser(),
    iosSimulator: iosSimulatorHostLikelySupported(),
  });
  const sessionTitleBar = (
    <SessionTitleBar titleTarget={titleTarget} actionsTarget={actionsTarget}
      title={title} workspaceLabel={workspaceLabel}
      sessionRef={ref} titleReady={transcriptLoadState === 'loaded'}
      // 共享会话页:顶栏显示对方会话的标题,原本放工作区名的位置放分享者。
      auxiliaryTitle={titleActionStates.session ? null : auxiliaryTitle}
      showLabel={titleActionStates.title}
      labelRef={sessionTitleLabelRef}
      renaming={headerRenaming && !!sid && !readOnlyExternalSession}
      onRenameCommit={commitHeaderRename}
      onRenameCancel={cancelHeaderRename}>
      <SessionTitleActions
        states={titleActionStates}
        onShareSession={() => openSessionSharing({ sessionId: sid, title, api })}
        summaryPanelOpen={summaryPanelOpen}
        onToggleSummaryPanel={onToggleSummaryPanel}
        trajectoryOpen={trajectoryOpen}
        onToggleTrajectory={() => setTrajectoryOpen((open) => !open)}
        lspIndicator={(
          <LspIndicator
            api={api}
            cwd={sidePanelCwd}
            refreshKey={`${turns}:${busy ? 1 : 0}`}
          />
        )}
        sideChatOpen={sideChatState.open && !sideChatDocked}
        sideChatButtonRef={sideChatToggleRef}
        onToggleSideChat={toggleSideChatWindow}
        onOpenBrowser={openBrowserPreview}
        onOpenIosSimulator={openIosSimulatorPreview}
        sessionMenuButtonRef={sessionMenuButtonRef}
        sessionMenuAttributes={{
          'data-desktop-session-id': readOnlyExternalSession ? undefined : sid || undefined,
          'data-desktop-session-workspace': sessionWorkspaceHash || undefined,
          'data-desktop-session-workspace-path': (sessionIsNoWorkspace ? sidePanelCwd : ref?.cwd) || undefined,
          'data-desktop-session-no-workspace': sessionIsNoWorkspace ? 'true' : undefined,
          'data-desktop-session-path': sessionPath || undefined,
          'data-desktop-session-pinned': sessionPinned ? 'true' : 'false',
          'data-desktop-session-title': title || undefined,
          'data-desktop-session-archive': 'true',
        }}
        onOpenSessionMenu={openSessionContextMenu}
      />
    </SessionTitleBar>
  );

  return (
    <div ref={layoutRef} className="flex-1 flex min-w-0 ace-chat-layout">
      {/* 面板窗口里不挂对话区:它只显示面板;藏起来的对话区量不到尺寸,滚动跟随会空转。 */}
      {panelWindowOnly ? null : children || homeContent ? (
        <div className={clsx('flex-1 flex flex-col min-w-0 min-h-0', previewPanelMaximized && 'hidden')}
          style={chatColumnStyle}>
          {sessionTitleBar}
          {children || homeContent}
        </div>
      ) : (
      <div
        className={clsx(
          'ace-session-panel ace-chat-file-drop-scope flex-1 flex flex-col min-w-0 relative',
          previewPanelMaximized && 'hidden',
        )}
        data-chat-file-drop-scope="true"
        data-session-content-loading-anchor="true"
        data-file-drop-active={chatFileDropActive ? 'true' : undefined}
        onDragEnter={handleChatFileDragEnter}
        onDragOver={handleChatFileDragOver}
        onDragLeave={handleChatFileDragLeave}
        onDrop={handleChatFileDrop}
        style={chatColumnStyle}
      >
      {sid && !readOnlyExternalSession && transcriptLoadState === 'loaded' && (
        <TaskSuggestionCards
          key={`${ref?.workspaceHash || ''}:${sid}`}
          api={api}
          sessionId={sid}
          sourceRef={ref}
          busy={busy}
          onOpenSession={onSessionPromoted}
        />
      )}
      {sessionTitleBar}

      <div
        className={clsx('relative flex-1 min-h-0 flex', trajectoryOpen && 'hidden')}
        aria-hidden={trajectoryOpen ? 'true' : undefined}
      >
        <div className="relative flex-1 min-w-0 h-full pr-1.5">
        <SessionImageGallery
          sessionId={sid}
          items={rawItems}
          hasEarlier={transcript.historyHasMore === true && rawItems.length < FIND_HISTORY_ITEM_LIMIT}
          loadEarlier={loadEarlierForImages}
        >
        <div
          ref={scrollRef}
          data-conversation-find-root="true"
          onScroll={handleMessagesScroll}
          onWheel={handleMessagesWheel}
          onPointerDown={handleMessagesPointerDown}
          onTouchStart={historyController.onTouchStart}
          onTouchMove={historyController.onTouchMove}
          onTouchEnd={historyController.onTouchEnd}
          onTouchCancel={historyController.onTouchEnd}
          onKeyDownCapture={handleMessagesKeyDownCapture}
          onClick={handleTranscriptFileLink}
          onKeyDown={handleTranscriptFileLink}
          data-file-link-root="true"
          data-file-link-cwd={sidePanelCwd}
          data-file-link-attach="true"
          className="ace-chat-transcript-scroll h-full overflow-y-auto pl-[35px] pr-3.5 py-3"
          style={changeDockBottomPadding > 0 ? { paddingBottom: changeDockBottomPadding } : undefined}
        >
          <div ref={transcriptContentRef} className="flex flex-col gap-3">
          <TranscriptHistoryBoundary
            boundaryRef={historyPaging.boundaryRef}
            phase={historyPaging.phase}
            hiddenCount={windowHiddenCount}
            hasMore={transcript.historyHasMore}
            onEarlier={revealEarlierTranscript}
            onAll={() => expandTranscriptWindow({ compensateScroll: true, loadAll: true })}
          />
          <AttachmentTextLoaderContext.Provider value={api.readAttachmentText}>
          <SkillCatalogContext.Provider value={loadSkillCatalog}>
          <InlineVisualBridgeContext.Provider value={inlineVisualBridge}>
          <MessageEditContext.Provider value={messageEdit.context}>
          <TranscriptItems
            items={windowedItems}
            messageAutoCollapse={messageAutoCollapse}
            assistantRunDirectives={assistantRunDirectives}
            turnUsages={turnUsages}
            expandedActivityKeys={expandedActivityKeys}
            collapsedMediaKeys={collapsedMediaKeys}
            onToggleActivity={toggleActivitySummary}
            onToggleMedia={toggleMediaGroup}
            conversationActivity={conversationActivity}
            onMoveToBackground={moveRunningWorkToBackground}
            subagentTasksById={subagentTasksById}
            backgroundTaskIndex={backgroundTaskIndex}
            onOpenSubagent={openBackgroundTasksPreview}
            sessionRunning={status === 'running'}
            onReviewToggle={pauseTailFollowForReview}
            onFork={forkAndSwitch}
            forkingItemId={forkingItemId}
            onOpenFilePreview={openTranscriptFile}
            onLocateInFileTree={locateInFileTree}
            showAceCodeAvatar={showAceCodeAvatar}
            annotationPresentations={selectionAnnotationPresentations}
            activeNextStepItemId={nextStep?.itemId || ''}
            renderBeforeItem={(it) => (
              (turnFileListPlacement.before.get(it.id) || []).map(renderTurnEndRows)
            )}
          />
          </MessageEditContext.Provider>
          </InlineVisualBridgeContext.Provider>
          </SkillCatalogContext.Provider>
          </AttachmentTextLoaderContext.Provider>
          {/* tail = 当前最后一轮的文件列表。回合进行中(busy)不渲染 ——
              流式期间变更集随 tool_end 实时增长,列表会先于/夹着正文出现,
              观感突兀;等整轮吐完(busy 结束)再一次性显示在正文之后。
              历史回合(before 锚定)不受影响。 */}
          {!busy && turnFileListPlacement.tail.map(renderTurnEndRows)}
          {!busy && nextStep && (
            <div
              key={`next-step-${nextStep.key}`}
              className="ace-chat-row flex flex-col ace-chat-row-assistant-gutter"
              data-chat-row="true"
              data-chat-kind="next_step"
            >
              <NextStepCard
                step={nextStep}
                sending={nextStepSendingKey === nextStep.key}
                onReply={(label) => replyToNextStep(nextStep.key, label)}
                onDismiss={() => dismissNextStep(nextStep.key)}
              />
            </div>
          )}
          {permissionRequests.map((request) => (
            <div
              key={`permission-${request.request_id}`}
              className="ace-chat-row flex flex-col ace-chat-row-assistant-gutter"
              data-chat-row="true"
              data-chat-item-id={`permission-${request.request_id}`}
              data-chat-kind="permission"
            >
              <PermissionCard
                request={request}
                originLabel={request.origin_label || ''}
                onDecision={onPermissionDecision}
              />
            </div>
          ))}
          <SteeredMessages items={steeredItems} onSendNow={sendSteeredNow} onWithdraw={withdrawSteered} />
          </div>
        </div>
        </SessionImageGallery>
        {showConversationTurnScrubber && (
          <ConversationTurnScrubberBoundary key={sid}>
            <Suspense fallback={null}>
              <LazyConversationTurnScrubber
                turns={preparedConversationTurns}
                activeIndex={activeConversationTurn}
                onJump={jumpToConversationTurn}
              />
            </Suspense>
          </ConversationTurnScrubberBoundary>
        )}
        {sid && showScrollToBottom && (
          <button
            type="button"
            onClick={jumpToChatTail}
            className="ace-chat-tail-button absolute left-1/2 -translate-x-1/2 z-20 flex h-9 w-9 items-center justify-center rounded-full border border-border bg-surface text-fg ace-shadow-lg hover:bg-surface-hi focus-visible:outline focus-visible:outline-2 focus-visible:outline-offset-2 focus-visible:outline-accent"
            style={{ bottom: Math.max(12, changeDockBottomPadding + 12) }}
            title={status === 'running' ? '运行中' : '滚动到底部'}
            aria-label="滚动到底部"
          >
            {status === 'running' ? (
              <>
                <span className="ace-chat-tail-progress" aria-hidden="true">
                  <span />
                  <span />
                  <span />
                </span>
                <VsIcon name="ArrowDown" size={18} className="ace-chat-tail-hover-arrow" />
              </>
            ) : <VsIcon name="ArrowDown" size={18} />}
          </button>
        )}
        <StickyUserContext context={stickyUserContext} onJumpToSource={jumpToStickyUserSource} />
        {showChangeDock && (
          <ChangeGlassDock
            dockRef={changeDockRef}
            summary={changeSummary}
            showChanges={showChangeDetails}
            onReview={openReviewPanel}
            onDismiss={dismissChangeDock}
            todos={dockTodos}
            todoSummary={dockTodoSummary}
          />
        )}
        </div>
      </div>

      {trajectoryOpen && (
        <Suspense
          fallback={<div className="flex-1 min-h-0 flex items-center justify-center text-[12px] text-fg-mute">Loading trajectory…</div>}
        >
          <LazyTrajectoryView
            api={api}
            sessionId={sid}
            workspaceHash={sessionWorkspaceHash}
            active={trajectoryOpen}
            busy={busy}
            livePartial={trajectoryPartial}
          />
        </Suspense>
      )}


      <SideChatWindow
        {...sideChatViewProps}
        // 停靠在详情面板页签里时不显示窗口;motionKey 跟着换,停靠 / 弹出不播缩放动画。
        open={sideChatState.open && !sideChatDocked}
        anchor={sideChatAnchor}
        onClose={sideChat.close}
        launcherRef={sideChatToggleRef}
        motionKey={`${sideChatKey}:${sideChatDocked ? 'tab' : 'window'}`}
      />
      <QueueCardList
        items={visibleQueuedItems}
        paused={queuePause}
        onResume={resumeQueue}
        onCancel={cancelQueued}
        onRetry={retryQueued}
        onGuide={guideQueued}
        onSaveEdit={saveQueuedEdit}
        guideDisabled={!busy || !activeTurnId}
        onUploadPastedText={uploadPastedTextForQueue}
        sessionId={sid}
        attachmentTextLoader={api.readAttachmentText}
      />
      {readOnlyExternalSession ? (
        <div
          role="status"
          className="min-h-11 shrink-0 border-t border-border bg-surface px-4 py-2.5 text-[12px] leading-5 text-fg-mute"
        >
          {tr('externalSession.tuiReadOnly')}
        </div>
      ) : (
        <div className="ace-composer-dock" data-question-pending={questionForView ? 'true' : undefined}>
          {questionForView ? (
            <QuestionPicker
              request={questionForView}
              onResolve={resolveQuestion}
              originLabel={questionOriginLabel}
              className="mx-2.5"
            />
          ) : (
            <>
          <PageAnnotationPendingCard
            pages={annotationGroups}
            onDelete={deleteAnnotationRecord}
            onEdit={editAnnotationRecord}
            onRestore={restoreAnnotationRecord}
            undoEpoch={annotationUndoEpoch}
          />
          {editingAnnotation ? (
            <PageAnnotationEditDialog
              record={editingAnnotation}
              onCancel={() => setEditingAnnotation(null)}
              onSave={(record, description) => {
                const saved = annotationBox?.updateDescription(record.id, description) === true;
                if (!saved) toast({ kind: 'err', text: '保存失败' });
                return saved;
              }}
              onDelete={(record) => {
                deleteAnnotationRecord(record);
                setEditingAnnotation(null);
              }}
            />
          ) : null}
          <InputBar
            showSessionTime={showSessionTime}
            ref={inputRef}
            mainComposer
            followUpPrompt={followUpPrompt}
            busySendMode={busySendMode}
            forkSendAvailable={!!sid && !readOnlyExternalSession && transcriptLoadState === 'loaded'}
            pathReferenceApi={api}
            currentSessionId={sid}
            cwd={sidePanelCwd}
            expertOptions={recentExperts}
            selectedExpertId={composerExpertId}
            selectedExpertName={composerExpert?.display_name || ''}
            selectedExpertType={composerExpert?.type || 'agent'}
            pendingExpertName={pendingExpert?.confirmed ? pendingExpert.expert?.display_name : ''}
            pendingExpertType={pendingExpert?.confirmed ? pendingExpert.expert?.type : 'agent'}
            expertRemoving={expertDetaching}
            onSelectExpert={selectComposerExpert}
            onRemoveExpert={detachComposerExpert}
            onOpenExpertComponents={() => setExpertPickerOpen(true)}
            busy={busy}
            stopping={abortPending}
            goal={goal}
            onGoalEdit={editGoal}
            onGoalStatusChange={changeGoalStatus}
            onGoalClear={clearGoal}
            history={composerHistory}
            historyEntries={composerHistoryEntries}
            value={composerValue}
            onChange={handleComposerChange}
            onSubmit={submitWithAnnotations}
            onAbort={stopCurrentWork}
            {...composerInputProps}
            fileDropManagedExternally
            onFileDragActiveChange={setChatFileDropActive}
            submitting={composerSubmitting || reasoningSwitching}
            hasPendingAnnotations={annotationState.pendingCount > 0}
            canRetryLastUserMessage={!!retryUserMessageId}
            queuePaused={!!queuePause}
            onResumeQueue={resumeQueue}
            // 提问期间输入框整体被提问框替换(方案 A):不渲染 composer,
            // 避免出现「直接输入=插话」的入口与反馈卡冲突。
            sessionControls={{
              model: currentModelLabel,
              modelOptions: displayedModelOptions,
              selectedModelName: currentModelName,
              modelLoad: currentModelLoad,
              modelSwitching: modelSwitching || reasoningSwitching,
              modelRefreshing,
              reasoningOptions: composerReasoningOptions(modelState),
              reasoningDisabled: homeSubmitting || composerSubmitting || reasoningSwitching || modelSwitching || modelRefreshing,
              onReasoningChange: changeComposerReasoning,
              onModelChange: changeComposerModel,
              onRefreshModels: refreshSessionModels,
              onOpenModelSettings,
              tokenBudget,
              permissionMode,
              showPermission: !!permissionMode,
              permissionSwitching,
              onPermissionModeChange: changeComposerPermissionMode,
            }}
          />
          <GitSessionPill
            owner={workbenchOwner}
            key={`session-${sid}`}
            api={api}
            cwd={sidePanelCwd}
            variant="bar"
            sessionLoaded={transcriptLoadState === 'loaded'}
            sessionStarted={sessionStarted}
            worktreeSession={sessionWorktree}
            busy={busy}
            onIntentChange={handleGitPillIntentChange}
          />
          </>
          )}
        </div>
      )}
      <SessionContentLoading
        phase={sessionContentLoadingPhase({
          transcriptLoadState,
          resumePending: ref?.resumePending,
          resumeFailed: ref?.resumeFailed,
          readOnly: readOnlyExternalSession,
        })}
      />
      <ChatFileDropOverlay active={chatFileDropActive} />
      </div>
      )}
      {summaryAvailable && (
        <div className="ace-summary-anchor">
          <ResponsiveSidebar side="summary" popup={summaryPopup}
            hidden={!summaryPopup && !summaryDockedVisible}
            dockedResize
            onResize={onSummaryPanelResize}
            resizeRange={summaryPopup ? summaryPopupRange : summaryDockedRange}
            style={{ width: summaryPopup ? summaryPopupWidth : summaryStoredWidth }}>
            <SummaryPanel
              owner={workbenchOwner}
              api={api}
              sessionId={sid || ''}
              cwd={sidePanelCwd}
              workspaceName={homePanelWorkspace
                ? (homePanelWorkspace.name || pathBaseName(homePanelWorkspace.cwd || ''))
                : workspaceLabel}
              workspaceHash={homePanelWorkspace ? (homePanelWorkspace.hash || '') : sessionWorkspaceHash}
              noWorkspace={sessionIsNoWorkspace}
              sessionChangeSummary={sid ? changeSummary : null}
              busy={busy}
              tasks={sid ? backgroundTaskList : []}
              visible={summaryPopup || summaryDockedVisible}
              onClose={onToggleSummaryPanel}
              onEditWorkspace={editSummaryWorkspace}
              onOpenChanges={openSummaryChanges}
              onOpenFile={openFilePreview}
              onOpenTask={openSummaryTask}
              onOpenFinishedTasks={openSummaryFinishedTasks}
              onStopTask={stopSummaryTask}
            />
          </ResponsiveSidebar>
        </div>
      )}
      <ResponsiveSidebar side="right" popup={rightPopup}
        onResize={onRightPanelPopupResize} resizeRange={rightPopupRange}
        hidden={!previewPanelVisible
          || (!!responsiveSidebars?.rightAutoCollapsed && !rightPopup)}
        style={rightPopup ? { width: rightPopupWidth } : (previewPanelMaximized || panelWindowOnly ? { flex: '1 1 auto' } : undefined)}>
      {previewPanelVisible && !previewPanelMaximized && rightDocked && (
        <div
          role="separator"
          aria-label="调整预览面板宽度"
          aria-orientation="vertical"
          tabIndex={0}
          className="ace-resize-handle ace-resize-handle-preview"
          onPointerDown={startPreviewPanelResize}
          onMouseDown={startPreviewPanelResize}
          onKeyDown={onPreviewPanelHandleKeyDown}
          title="拖动调整预览面板宽度"
        />
      )}
      {previewPanelVisible && (
        <div
          className="ace-preview-details-shell"
          data-maximized={previewPanelMaximized ? 'true' : 'false'}
          style={previewShellStyle}
        >
          <PreviewDetailsPanel
            key={workbenchOwner}
            owner={workbenchOwner}
            api={api}
            sessionId={sid}
            cwd={sidePanelCwd}
            workspaceCwd={sessionIsNoWorkspace ? '' : sidePanelCwd}
            tabs={previewTabs}
            activeTab={activePreview}
            changeGroups={changeGroups}
            changeSummary={changeSummary}
            sessionChangesReady={transcriptLoadState === 'loaded'}
            turnChangeSets={turnChangeSets}
            maximized={previewPanelMaximized}
            presenting={previewPresenting}
            onTogglePresentation={onTogglePreviewPresentation}
            busy={busy}
            selectionContexts={previewSelectionContexts}
            listPane={previewListPane}
            listVisible={previewListVisible}
            listCollapsible={previewListAvailable && !previewListForced}
            listWidth={previewListWidth}
            onListResizeStart={startSidePanelResize}
            onListResizeKeyDown={onSidePanelHandleKeyDown}
            panelWindowAction={panelWindowChrome ? null : panelWindowAction}
            windowChrome={panelWindowChrome}
            onActivateTab={activatePreview}
            onCloseTab={closePreview}
            onCloseOthers={closeOtherPreviews}
            onCloseToRight={closePreviewsToRight}
            onCloseAll={closeAllPreviews}
            reopenableTabs={reopenablePreviews}
            onReopenClosedTab={reopenClosedPreview}
            onRefreshTab={refreshPreview}
            onEditFileTab={updateFilePreviewDraft}
            onReorderTab={reorderPreview}
            onDragTabOutOfWindow={panelWindowAvailable ? dragPreviewTabOutOfWindow : null}
            onToggleMaximize={panelWindowOnly ? null : onToggleSidePanelMaximized}
            onToggleSidePanelList={toggleVisibleSidePanelList}
            onOpenBrowser={(sid || homeBrowserAvailable) && hasNativeAgentBrowser() ? openBrowserPreview : null}
            onRetargetSimulatorTab={retargetSimulatorPreview}
            onHide={panelWindowOnly ? null : hidePreviewPanel}
            onOpenNewTab={openNewPreviewTab}
            onOpenExternalFile={sidePanelFilesEnabled ? openPreviewFilePicker : null}
            onNewTabFile={sidePanelFilesEnabled ? openNewTabFiles : null}
            onNewTabSlides={sidePanelFilesEnabled ? openNewTabSlides : null}
            onNewTabTerminal={health?.console?.available ? openNewTabTerminal : null}
            onNewTabSideChat={titleActionStates.sideChat.enabled && !panelWindowOnly ? openNewTabSideChat : null}
            onNewTabChanges={sid || sidePanelCwd ? openNewTabChanges : null}
            onNewTabBrowser={(sid || homeBrowserAvailable) && hasNativeAgentBrowser() ? openNewTabBrowser : null}
            newTabBrowserAvailable={hasNativeAgentBrowser()}
            onTerminalTabChange={updateTerminalPreviewTab}
            sideChatContent={sideChatContent}
            agentBrowserActive={agentBrowserActivePageId}
            nativeSurfacesVisible={nativeSurfacesVisible && (rightDocked || rightPopup)}
            onAddBrowserContext={addBrowserContext}
            onSelectChangeFile={openSessionChangePreview}
            onSelectGitChangeFile={openGitChangePreview}
            onOpenFilePreview={openFilePreview}
            browserRecentFiles={browserRecentFiles}
            onLocateFile={locatePreviewFile}
            onReplaceBrowserTabWithFile={sidePanelCwd ? replaceBrowserTabWithFile : undefined}
            backgroundTasksContent={backgroundTasksContent}
          />
        </div>
      )}
      {previewCloseConfirm && (
        <Modal
          onClose={() => previewFileGuardRef.current.choose('cancel')}
          dismissOnBackdrop={false}
          dismissOnEscape={!previewCloseConfirm.saving}
          labelledBy="unsaved-file-dialog-title"
          width={440}
        >
          {() => (
            <div className="p-4">
              <div id="unsaved-file-dialog-title" className="text-[14px] font-semibold mb-2">有未保存的修改</div>
              <div className="text-[12.5px] text-fg-mute leading-relaxed mb-4">
                {previewCloseConfirmMessage}
              </div>
              {previewCloseConfirm.error && (
                <div className="mb-4 text-[12px] leading-relaxed text-danger" role="alert">
                  {previewCloseConfirm.error}
                </div>
              )}
              <div className="flex justify-end gap-2">
                <button
                  type="button"
                  className="px-3 py-1.5 text-[12.5px] rounded-lg border border-border hover:bg-surface-hi transition-colors disabled:opacity-50"
                  disabled={previewCloseConfirm.saving}
                  onClick={() => previewFileGuardRef.current.choose('cancel')}
                >
                  取消
                </button>
                <button
                  type="button"
                  className="px-3 py-1.5 text-[12.5px] rounded-lg border border-border hover:bg-surface-hi transition-colors disabled:opacity-50"
                  disabled={previewCloseConfirm.saving}
                  onClick={() => previewFileGuardRef.current.choose('discard')}
                >
                  不保存
                </button>
                <button
                  type="button"
                  data-ace-dialog-primary="true"
                  className="px-3 py-1.5 text-[12.5px] rounded-lg bg-accent text-white hover:opacity-90 transition-opacity disabled:opacity-50"
                  disabled={previewCloseConfirm.saving}
                  onClick={() => previewFileGuardRef.current.choose('save')}
                >
                  {previewCloseConfirm.saving ? '保存中...' : '保存'}
                </button>
              </div>
            </div>
          )}
        </Modal>
      )}
      {advisorSid && advisorSid === sid && (
        <AdvisorDialog models={modelOptions} current={transcript.advisorModel}
          fullText={!!transcript.advisorFullText} unsupported={modelState?.provider === 'codex'}
          onClose={() => setAdvisorSid('')}
          onPick={(args) => executeBuiltinCommand(advisorSid, { command: 'advisor', args })} />
      )}
      {messageEdit.dialog ? <MessageEditDialog {...messageEdit.dialog} /> : null}
      <SelectionActionPopover
        snapshot={selectionAction}
        mode={selectionAction?.mode || 'actions'}
        onStartAnnotation={() => {
          setSelectionAction((prev) => (prev ? { ...prev, mode: 'annotation' } : prev));
        }}
        onSubmitAnnotation={(text) => {
          if (!pinSelectionAnnotation(selectionAction?.context, text)) {
            toast({ kind: 'err', text: '没有可批注的选中文本' });
          }
        }}
        onCancel={dismissSelectionAction}
      />
      </ResponsiveSidebar>
      {expertPickerOpen && (
        <ExpertPickerDialog
          workspaceHash={commandWorkspaceHash}
          recentIds={recentExpertIds}
          onClose={() => {
            setExpertPickerOpen(false);
            restoreChatInputFocusSoon(true);
          }}
          onDispatch={selectComposerExpert}
          onOpeningPrompt={selectExpertOpeningPrompt}
        />
      )}
      <SessionStartLoading kind={sessionStartMask.kind} sessionId={sid} />
    </div>
  );
}
