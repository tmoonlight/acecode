import { useDesktopOffice } from './lib/useDesktopOffice.js';
import { SharingHost } from './components/SharingHost.jsx';
import { RemoteSessionView } from './components/RemoteSessionView.jsx';
import { OPEN_SHARED_TASK_EVENT, sharedTaskIdOfRef, sharedTaskRef, sharedTaskTitle, sharedTaskViewKey } from './lib/sharedTasks.js';
import { useAndroidPetActivity, usePhoneApproval } from './lib/androidPhone.js';
// 顶层 App:鉴权 gate(401 → TokenPrompt)+ 主壳。
//
// 视觉对齐设计稿方向 C:顶部 41px TopBar + 270px Sidebar + 主区(单会话/4宫格/9宫格)
// 会话控制内嵌在聊天输入框。所有面板/弹框作为 overlay 渲染在主区之上。

import { Suspense, lazy, useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import { flushSync } from 'react-dom';
import { useTranslation } from 'react-i18next';
import { api, apiConnectionScope, ApiError, createApi } from './lib/api.js';
import { useStableCallback } from './lib/useStableCallback.js';
import { computerUseSettingsStore } from './lib/computerUseSettings.js';
import { observeComputerUsePointerTheme } from './lib/computerUsePointerTheme.js';
import { useTheme } from './theme.jsx';
import { useThemeDownloads } from './lib/useThemeDownloads.js';
import { aiThemeCreationRef, createLiveThemeCreationMonitor } from './lib/aiThemeCreation.js';
import { ThemeDownloadFailureDialog } from './components/ThemeDownloadFailureDialog.jsx';
import { setToken } from './lib/auth.js';
import { connection } from './lib/connection.js';
import { subscribeModelProfileUpdates } from './lib/modelReasoningSync.js';
import {
  installAgentBrowserPageListener,
  reconcileAgentBrowserPageStore,
} from './lib/agentBrowserPages.js';
import { installAgentBrowserVisitRecorder } from './lib/agentBrowserTopSites.js';
import { loadUiLocale } from './lib/uiLocale.js';
import { installNativeFileDropRouter } from './lib/macNativeFileDrag.js';
import {
  createDesktopNotificationMonitor,
  notificationEventKey,
} from './lib/desktopNotificationMonitor.js';
import {
  maybeNotify,
  maybeNotifyChannelRequest,
  buildChannelRequestPayload,
  noteHostWindowFocus,
  isHostWindowFocused,
  notificationBodyFromEvent,
  shouldNotifySessionCompletion,
} from './lib/desktopNotify.js';
import { playThemeSound } from './lib/themeSounds.js';
import { createNewSessionForActiveWorkspace } from './lib/newSession.js';
import { refreshWorkspaceGitInfo } from './lib/gitInfoCache.js';
import {
  goBack,
  goForward,
  navigationHistoryFromHash,
  normalizeHistory,
  pushNavigation,
  sameNavigationRef,
  stripNavigationHistoryHash,
} from './lib/navigationHistory.js';
import {
  addPendingQuestionRequest,
  clearResolvedQuestionRequests,
  closePendingQuestionRequest,
  pendingQuestionSessionIds,
  questionOriginLabel,
  visibleQuestionRequest,
} from './lib/pendingQuestions.js';
import { sessionDisplayTitle } from './lib/sessionTitle.js';
import { notifySessionListChanged } from './lib/sessionListEvents.js';
import { connectChannelBindings } from './lib/channelBindings.js';
import { channelStateBindingSignature } from './lib/channelsSettings.js';
import { beginSessionOpen } from './lib/sessionOpenDiagnostics.js';
import { usePreference, mergeNextValue, readWithFallback } from './lib/usePreference.js';
import { sessionWorkbench } from './lib/sessionWorkbench.js';
import { usePanelWindowHost } from './lib/usePanelWindowHost.js';
import { OPEN_SETTING_EVENT } from './lib/settingsNavigation.js';
import { findSettingsSearchEntry, settingsSearchEntries } from './lib/settingsSearch.js';
import { loadDeveloperModeUnlocked } from './lib/developerMode.js';
import { useWorkbenchState } from './lib/useWorkbenchState.js';
import {
  appearanceBootstrapPreferences,
  createAppearancePersistenceController,
  initialAppearancePreferences,
} from './lib/appearancePreferences.js';
import { toggledCodeTheme } from './lib/codeTheme.js';
import { useCodeThemeToggle } from './lib/useCodeThemeToggle.js';
import {
  DEFAULT_RECENT_EXPERT_IDS,
  RECENT_EXPERTS_STORAGE_KEY,
  recordRecentExpert,
  validateRecentExpertIds,
} from './lib/recentExperts.js';
import {
  DEFAULT_UI_PREFS,
  effectiveFontSize,
  effectiveMessageAutoCollapse,
  effectiveSidebarSessionTime,
  effectiveSidePanelListCollapsed,
  expandRightPanel,
  revealRightPanelDetails,
  rightPanelHidden,
  toggleRightPanel,
  UI_PREFS_STORAGE_KEY,
  validateUiPrefs,
} from './lib/uiPrefs.js';
import { useAppShortcuts } from './lib/useAppShortcuts.js';
import { useEditingHistoryShortcuts } from './lib/useEditingHistoryShortcuts.js';
import { appShortcutContextAllows } from './lib/appShortcuts.js';
import { TopBar } from './components/TopBar.jsx';
import { FeedbackForm } from './components/FeedbackForm.jsx';
import { Sidebar } from './components/Sidebar.jsx';
import { ChatView } from './components/ChatView.jsx';
import { SearchPalette } from './components/SearchPalette.jsx';
import { PathPickerHost } from './components/PathPickerHost.jsx';
import { SessionNavigationMask } from './components/SessionNavigationMask.jsx';
import { SessionContentLoading } from './components/SessionContentLoading.jsx';
import { TokenPrompt } from './components/TokenPrompt.jsx';
import { SettingsPage } from './components/SettingsPage.jsx';
import { WorkspaceCleanupNotice } from './components/WorkspaceCleanupNotice.jsx';
import { DesktopContextMenu } from './components/DesktopContextMenu.jsx';
import { usePreviewPresentation } from './lib/usePreviewPresentation.js';
import { useResponsiveSidebars } from './lib/useResponsiveSidebars.js';
import { clampPopupWidth, popupWidthRange } from './lib/responsiveSidebars.js';
import { ResponsiveSidebar } from './components/ResponsiveSidebar.jsx';
import { Toaster, toast } from './components/Toast.jsx';
import { PluginEffectsLayer } from './components/PluginEffectsLayer.jsx';
import { SlashCommandsProvider } from './components/SlashCommandsContext.jsx';
import { HomeSceneProvider, WeatherPlacementProvider } from './components/ComposerWeatherEffect.jsx';
import { HomeThemeScene } from './components/HomeThemeScene.jsx';
import { SeasonalThemeChoice } from './components/SeasonalThemeChoice.jsx';
import { useSeasonalTheme } from './lib/useSeasonalTheme.js';
import { SubagentAvatarStyleProvider } from './components/GeometricAvatar.jsx';
import { FramelessResizeHandles } from './components/FramelessResizeHandles.jsx';
import { useFramelessWindowState } from './components/WindowControls.jsx';
import { GlobalFindOverlay } from './components/GlobalFindOverlay.jsx';
import { canOpenConversationFind } from './lib/globalFind.js';
// 控制台停靠区带着 xterm,新手引导带着 react-joyride,都只在用户第一次打开时才需要;
// 按需加载,首屏包里不带。两者一旦挂载就保持挂载:控制台关闭后 tab 与 PTY 连接要
// 继续活着,引导结束后 Joyride 自己收掉遮罩。
const ConsoleDock = lazy(() => import('./components/ConsoleDock.jsx')
  .then((module) => ({ default: module.ConsoleDock })));
const DesktopGuidedTour = lazy(() => import('./components/DesktopGuidedTour.jsx')
  .then((module) => ({ default: module.DesktopGuidedTour })));
import { DesktopCloseDialog } from './components/DesktopCloseDialog.jsx';
import { ProxyAuthDialog } from './components/ProxyAuthDialog.jsx';
import { ConfigRecoveryDialog } from './components/ConfigRecoveryDialog.jsx';
import { UpdateDialog } from './components/UpdateDialog.jsx';
import InteractiveHomeLogo from './components/InteractiveHomeLogo.jsx';
import { LoopPage } from './components/LoopPage.jsx';
import { scheduledTaskCreationRef } from './lib/scheduledTaskCreation.js';
import { ExpertComponentsPage } from './components/ExpertComponentsPage.jsx';
import { PluginsPage } from './components/PluginsPage.jsx';
import {
  CONSOLE_DOCK_DEFAULT_HEIGHT,
  clampDockHeight,
  consoleCwdForContext,
} from './lib/consoleDock.js';
import { createHomeComposerDraftStore } from './lib/homeComposerDraftStore.js';
import { nextHomeLogoEffectEnabled } from './lib/homeLogoEffectPolicy.js';
import { useHomeIntentPrompts } from './lib/useHomeIntentPrompts.js';
import { homeIntentPromptRef } from './lib/homeIntentPrompts.js';
import { homeRefFromWorkspace, noHomeWorkspaceOption } from './lib/homeWorkspaceSelection.js';
import {
  DEFAULT_SINGLE_LAYOUT,
  MIN_SIDEBAR_WIDTH,
  normalizeSingleLayoutPreference,
  normalizePreviewPanelWidth,
  normalizeSidePanelWidth,
  normalizeSidebarWidth,
  normalizeSummaryPanelWidth,
  previewPanelWidthIsUserSized,
  validateLayoutWidths,
} from './lib/singleLayout.js';
import { initInactiveSelection } from './lib/inactiveSelection.js';
import { runAfterFileApproval } from './lib/unsavedFileGuard.js';
import { createSessionSwitcher, sessionHistoryKey, sessionHistoryPrefetch, sessionModelPrefetch, waitForSessionHistory } from './lib/sessionSwitch.js';
import { HISTORY_PAGE_SIZE } from './lib/sessionTranscript.js';
import {
  desktopOpenSessionUrl,
  openSessionTargetFromSearch,
  sessionJumpId,
  sessionJumpMessageOrdinal,
  sessionJumpMessagePosition,
  sessionJumpNoWorkspace,
  sessionJumpReadOnly,
  sessionJumpWorkspaceHash,
  sessionJumpWorkspaceVisible,
  sessionRefFromJumpTarget,
  resumeSessionFromTarget,
  stripOpenSessionParams,
} from './lib/sessionJump.js';
import { createLastSessionRecorder, restoreLastSession } from './lib/lastSessionMemory.js';
import { threadSessionTargetFromClickEvent } from './lib/fileLink.js';
import { DesktopAccountContext, useDesktopAccount } from './lib/useDesktopAccount.js';
import { DesktopLoginDialog } from './components/DesktopLoginDialog.jsx';
import { desktopUiMode } from './lib/desktopShellMode.js';
import {
  initialDesktopStartupProgress,
  reportDesktopStartupMilestone,
  subscribeDesktopStartupProgress,
} from './lib/desktopStartupProgress.js';
import { installDesktopExternalLinkRouter } from './lib/externalUrl.js';
import { searchCloseFocusTarget, shouldAutoFocusDesktopComposer } from './lib/composerCaretRestore.js';
import { requestDesktopAppExit, showDesktopAboutDialog } from './lib/desktopAppActions.js';
import {
  normalizeConfigRecoveryNotice,
  recoveryNoticeBlocksStartup,
} from './lib/configRecoveryNotice.js';
import {
  DESKTOP_CLOSE_BEHAVIORS,
  getDesktopCloseBehavior,
  hideDesktopToTray,
  performDesktopCloseChoice,
  setDesktopCloseBehavior,
  subscribeDesktopCloseRequest,
} from './lib/desktopCloseBehavior.js';
import { useAppUpdates } from './lib/useAppUpdates.js';
import { useHomeAppearanceImages } from './lib/useHomeAppearanceImages.js';
import { homeBackgroundCssValue } from './lib/homeAppearance.js';
import {
  desktopUpdateRestartAvailable,
  requestDesktopUpdateRestart,
  updateJobProgress,
  updateJobIsActive,
} from './lib/updateJob.js';
import {
  clearResolvedPermissionRequests,
  closePermissionRequest,
  hasUnresolvedPermission,
  markPermissionSubmitting,
  pendingPermissionSessionIds,
  permissionOriginLabel,
  pushPermissionRequest,
  visiblePermissionRequests,
} from './lib/permissionRequestQueue.js';
import {
  DESKTOP_GUIDED_TOUR_TARGET_MAX_ATTEMPTS,
  DESKTOP_GUIDED_TOUR_TARGET_RETRY_MS,
  desktopGuidedTourHasModel,
  desktopGuidedTourModeEligible,
  desktopGuidedTourTargetProbeAction,
  desktopGuidedTourTargetsReady,
  shouldAutoStartDesktopGuidedTour,
  shouldPrepareDesktopGuidedTour,
} from './lib/desktopGuidedTour.js';

const SINGLE_LAYOUT_STORAGE_KEY = 'acecode.singleLayoutWidths.v1';

// 导航遮罩的最后兜底。要比 api.js 的 DEFAULT_REQUEST_TIMEOUT_MS 长 —— 正常
// 情况下应该是请求先超时、上层收尾;这个计时器只负责接住「上层压根没收尾」
// 的漏网路径,不该抢在请求超时之前触发。
const SESSION_NAVIGATION_MASK_TIMEOUT_MS = 45000;
// 控制台停靠区偏好(add-console-dock):开关 + 高度跨刷新持久化。
const CONSOLE_DOCK_STORAGE_KEY = 'acecode.consoleDock.v1';
const DEFAULT_CONSOLE_DOCK = { open: false, height: CONSOLE_DOCK_DEFAULT_HEIGHT };
function expertManagerCreationDraft() {
  return '/expert-manager 帮我创建一个 XXX 专家，擅长 XXXXX。我的经验是：[请补充你的行业背景、相关经验]。';
}
function validateConsoleDock(value) {
  return !!value && typeof value === 'object'
    && typeof value.open === 'boolean'
    && Number.isFinite(value.height);
}

function parseDesktopBridgeResult(raw) {
  if (!raw) return null;
  if (typeof raw === 'string') return JSON.parse(raw);
  return raw;
}

export function App() {
  useEditingHistoryShortcuts();
  const windowState = useFramelessWindowState();
  const resizeHandles = <FramelessResizeHandles windowState={windowState} />;
  // Static product copy is marked at build time. Subscribing the shell to the
  // i18n instance refreshes mounted descendants immediately, while compiled
  // module-scope metadata resolves translations lazily on the rerender.
  const { t } = useTranslation();
  const {
    theme,
    colorTheme,
    set: setTheme,
    setColorTheme,
    prepareTheme,
    forgetTheme,
    themeMode,
    themeVariant,
    themeEffects,
    themeScene,
    themeSounds,
    themeSoundStyle,
    setThemeVariant,
    setThemeEffects,
    setThemeSounds,
    codeTheme,
    codeThemePreference,
    naturalCodeTheme,
    setCodeTheme,
  } = useTheme();
  const initialAppearance = useMemo(() => initialAppearancePreferences(), []);
  const bootstrapAppearance = useMemo(() => appearanceBootstrapPreferences(), []);
  useEffect(() => installNativeFileDropRouter(), []);

  const [authState, setAuthState] = useState('checking'); // 'checking' | 'ok' | 'need-token'
  // 设置 > 常规 > 输入框「生成首页任务建议」:关掉时不请求、不调模型,首页只显示固定卡片。
  const [homeIntentPrompts, setHomeIntentPrompts] = useState(initialAppearance.homeIntentPrompts);
  // 同组「新会话沿用上次选择的模型」:首页与 Alt+N 用哪个模型由 daemon 按它决定,这里只管设置页开关。
  const [newSessionLastModel, setNewSessionLastModel] = useState(initialAppearance.newSessionLastModel);
  const computerUseScope = apiConnectionScope(api);
  useEffect(() => {
    if (authState !== 'ok') return undefined;
    return observeComputerUsePointerTheme(computerUseSettingsStore(api));
  }, [authState, computerUseScope]);
  const [health,    setHealth]    = useState(null);
  const [desktopStartupProgress, setDesktopStartupProgress] = useState(
    () => initialDesktopStartupProgress(),
  );

  const [activeRef,    setActiveRef]    = useState(null);
  const office = useDesktopOffice(activeRef);
  const workbenchOwner = sessionWorkbench.ownerFor(activeRef);
  const [sessionTitleTarget, setSessionTitleTarget] = useState(null);
  const [sessionActionsTarget, setSessionActionsTarget] = useState(null);
  const [sidebarSessionLoadState, setSidebarSessionLoadState] = useState(null);
  const [sidebarSessionLoadResetSequence, setSidebarSessionLoadResetSequence] = useState(0);
  const [homeLogoEffectEnabled, setHomeLogoEffectEnabled] = useState(true);
  const [homeComposerDrafts, setHomeComposerDrafts] = useState({});
  const [homeDraftStore] = useState(() => createHomeComposerDraftStore({ onChange: setHomeComposerDrafts }));
  const [homeComposerAttentionRequest, setHomeComposerAttentionRequest] = useState(0);
  const [navHistory, setNavHistory] = useState(() => (
    (typeof window !== 'undefined' && navigationHistoryFromHash(window.location.hash))
    || { back: [], forward: [] }
  ));
  const [commandWorkspaceHash, setCommandWorkspaceHash] = useState('');
  const [consoleCwd, setConsoleCwd] = useState('');
  const [showSettings, setShowSettings] = useState(false);
  const [showFeedback, setShowFeedback] = useState(false);
  const [settingsNavKey, setSettingsNavKey] = useState('general');
  const [settingsNavRequest, setSettingsNavRequest] = useState(0);
  // 从全局搜索面板(Ctrl+K)跳进设置时携带的搜索种子:{query, resultId, section, nonce}。
  // 普通打开设置一律清空,否则上一次的搜索会在下次打开时重新出现。
  const [settingsSearchSeed, setSettingsSearchSeed] = useState(null);
  const [desktopCloseDialogOpen, setDesktopCloseDialogOpen] = useState(false);
  const [rememberDesktopCloseChoice, setRememberDesktopCloseChoice] = useState(false);
  const [desktopCloseBusy, setDesktopCloseBusy] = useState(false);
  const [desktopTrayAvailable, setDesktopTrayAvailable] = useState(true);
  const [configRecoveryNotice, setConfigRecoveryNotice] = useState(null);
  const [configRecoveryNoticeChecked, setConfigRecoveryNoticeChecked] = useState(false);
  const [configRecoveryDialogOpen, setConfigRecoveryDialogOpen] = useState(false);
  const [configRecoveryAckBusy, setConfigRecoveryAckBusy] = useState(false);
  const [modelProfileRevision, setModelProfileRevision] = useState(0);
  const [permReqs,     setPermReqs]     = useState([]);
  const [questionReqs, setQuestionReqs] = useState([]);
  // 当前主会话的后台任务(spawn_subagent 子会话)索引,由 ChatView 上报。
  // 用于:1) 子任务的 question_request 在主会话可见;2) 权限/问题卡片的
  // 「来自后台任务」来源标记。
  const [subagentIndex, setSubagentIndex] = useState({ parentId: '', titles: {} });
  // 已经发现过的 child -> parent/title 关系跨会话切换保留,供后台权限请求
  // 在父会话不活跃时仍能把侧边栏提示和 inline 请求路由到父会话。
  const [subagentDirectory, setSubagentDirectory] = useState({ owners: {}, titles: {} });
  const [searchOpen,   setSearchOpen]   = useState(false);
  const [conversationFindRequest, setConversationFindRequest] = useState(0);
  const [workspaceActivationRequest, setWorkspaceActivationRequest] = useState(null);
  // 摘要面板的齿轮 → 让侧栏打开与工作区右键「编辑」同一个编辑框。
  const [workspaceEditRequest, setWorkspaceEditRequest] = useState(null);
  const {
    updateStatus, updateJob, updateStarting, updateStartingRollback, updateChecking, updateDialogOpen,
    updateFailed, setUpdateJob, setUpdateDialogOpen, openUpdateDialog, checkForUpdates, startUpdate,
    startRollback,
  } = useAppUpdates(authState);
  const [updateCancelling, setUpdateCancelling] = useState(false);
  const [updateRestarting, setUpdateRestarting] = useState(false);
  const [singleLayout, setSingleLayout] = usePreference(
    SINGLE_LAYOUT_STORAGE_KEY, DEFAULT_SINGLE_LAYOUT, validateLayoutWidths);
  const previewPanelUserSized = previewPanelWidthIsUserSized(singleLayout);
  const initialUiPrefs = useMemo(() => ({
    ...DEFAULT_UI_PREFS,
    fontSize: initialAppearance.fontSize,
    sidebarSessionTime: initialAppearance.sidebarSessionTime,
    messageAutoCollapse: initialAppearance.messageAutoCollapse,
  }), [initialAppearance]);
  const [globalUiPrefs, setGlobalUiPrefs] = usePreference(
    UI_PREFS_STORAGE_KEY, initialUiPrefs, validateUiPrefs);
  const [panelPrefs, setPanelPrefs] = useWorkbenchState(workbenchOwner, 'panels', () => ({
    sidePanelCollapsed: true, sidePanelListCollapsed: false, sidePanelMaximized: false,
  }));
  const storedUiPrefs = useMemo(() => ({ ...globalUiPrefs, ...panelPrefs }), [globalUiPrefs, panelPrefs]);
  const setStoredUiPrefs = useCallback((updater) => {
    const next = mergeNextValue(storedUiPrefs, updater);
    const panelKeys = ['sidePanelCollapsed', 'sidePanelListCollapsed', 'sidePanelMaximized'];
    setPanelPrefs((previous) => panelKeys.some((key) => previous[key] !== next[key])
      ? Object.fromEntries(panelKeys.map((key) => [key, next[key]])) : previous);
    const changes = Object.fromEntries(Object.entries(next).filter(([key, value]) => (
      !panelKeys.includes(key) && value !== storedUiPrefs[key]
    )));
    if (Object.keys(changes).length) setGlobalUiPrefs(changes);
  }, [storedUiPrefs, setPanelPrefs, setGlobalUiPrefs]);
  const [previewPanelVisible, setPreviewPanelVisible] = useWorkbenchState(workbenchOwner, '$previewVisible', false);
  // 开着的页签里有没有带列表的(文件 / 变更页签);没有时列表那一栏不占宽度。ChatView 上报。
  const [previewListReserved, setPreviewListReserved] = useState(true);
  const { uiPrefs, setUiPrefs, active: previewPresenting, toggle: togglePreviewPresentation } = usePreviewPresentation(
    workbenchOwner, storedUiPrefs, setStoredUiPrefs, previewPanelVisible,
  );
  useLayoutEffect(() => {
    if (bootstrapAppearance) {
      setUiPrefs({ messageAutoCollapse: bootstrapAppearance.messageAutoCollapse });
    }
  }, [bootstrapAppearance, setUiPrefs]);
  const [consoleDock, setConsoleDock] = useWorkbenchState(workbenchOwner, 'consoleDock', () => ({
    ...readWithFallback(CONSOLE_DOCK_STORAGE_KEY, DEFAULT_CONSOLE_DOCK, validateConsoleDock), open: false,
  }));
  // 第一次展开才挂载控制台(连同 xterm 的代码一起按需加载),之后保持挂载,
  // 收起时 tab 与 PTY 连接照旧活着。
  const [consoleDockMounted, setConsoleDockMounted] = useState(false);
  useEffect(() => {
    if (consoleDock.open) setConsoleDockMounted(true);
  }, [consoleDock.open]);
  const [recentExpertIds, setRecentExpertIds] = usePreference(
    RECENT_EXPERTS_STORAGE_KEY,
    DEFAULT_RECENT_EXPERT_IDS,
    validateRecentExpertIds,
  );
  const rememberRecentExpert = useCallback((expertOrId) => {
    const id = typeof expertOrId === 'string' ? expertOrId : expertOrId?.id;
    if (!id) return;
    setRecentExpertIds((current) => recordRecentExpert(current, id));
  }, [setRecentExpertIds]);
  const loadHomeComposerDraft = useStableCallback((workspaceHash, client = api) => ({
    draft: homeDraftStore.read(client, workspaceHash),
    ready: homeDraftStore.load(client, workspaceHash),
  }));
  const updateHomeComposerDraft = useStableCallback((workspaceHash, text, client = api) => {
    homeDraftStore.update(client, workspaceHash, text);
  });
  const acceptHomeComposerDraft = useStableCallback((workspaceHash, submittedText, client = api) => {
    void homeDraftStore.accept(client, workspaceHash, submittedText);
  });
  // 首页粘贴的文件块上传完成时用户已离开首页:在 store 里的最新草稿上回填,
  // 不能用 ChatView 手里的旧快照覆盖期间的编辑。
  const patchHomeComposerDraft = useStableCallback((workspaceHash, updater, client = api) => {
    homeDraftStore.patch(client, workspaceHash, updater);
  });
  useEffect(() => {
    const flush = () => { void homeDraftStore.flush(); };
    const onVisibility = () => { if (document.visibilityState === 'hidden') flush(); };
    window.addEventListener('pagehide', flush);
    window.addEventListener('beforeunload', flush);
    document.addEventListener('visibilitychange', onVisibility);
    return () => {
      window.removeEventListener('pagehide', flush);
      window.removeEventListener('beforeunload', flush);
      document.removeEventListener('visibilitychange', onVisibility);
      flush();
    };
  }, [homeDraftStore]);
  useEffect(() => { void homeDraftStore.flush(); }, [activeRef, homeDraftStore]);
  // grid4/grid9 入口暂时隐藏:主界面固定单会话,避免旧 localStorage 把用户卡在未完善视图。
  const view = 'single';
  const fontSize = effectiveFontSize(uiPrefs);
  const sidebarSessionTime = effectiveSidebarSessionTime(uiPrefs);
  const messageAutoCollapse = effectiveMessageAutoCollapse(uiPrefs);
  // 设置 > 外观 > 子代理头像。只存在 daemon 配置里(桌面版每次启动端口都变,本地存储留不住)。
  const [subagentAvatarStyle, setSubagentAvatarStyle] = useState(initialAppearance.subagentAvatarStyle);
  // 设置 > 外观 > 天气效果的显示位置(home / session / both),同样只存在 daemon 配置里。
  const [weatherPlacement, setWeatherPlacement] = useState(initialAppearance.weatherPlacement);
  // 设置 > 外观 > 首页「标题」两段文字(空串 = 内置文案),同样只存在 daemon 配置里。
  const [homeTitleNoWorkspace, setHomeTitleNoWorkspace] = useState(initialAppearance.homeTitleNoWorkspace);
  const [homeTitleWorkspace, setHomeTitleWorkspace] = useState(initialAppearance.homeTitleWorkspace);
  const [homeIconHidden, setHomeIconHidden] = useState(initialAppearance.homeIconHidden);
  const [homeIconSize, setHomeIconSize] = useState(initialAppearance.homeIconSize);
  const [homeIconShape, setHomeIconShape] = useState(initialAppearance.homeIconShape);
  // 设置 > 常规 > 输入框:显示预测消息、后续消息处理方式。同样只存在 daemon 配置里。
  const [followUpPrompts, setFollowUpPrompts] = useState(initialAppearance.followUpPrompts);
  const [busySendMode, setBusySendMode] = useState(initialAppearance.busySendMode);
  // 同组:编辑消息前确认(确认框里的「不再显示」也写它)。
  const [confirmMessageEdit, setConfirmMessageEdit] = useState(initialAppearance.confirmMessageEdit);
  // 设置 > 常规 > 对话「任务结束时询问下一步」,同样只存在 daemon 配置里。
  const [nextStepBox, setNextStepBox] = useState(initialAppearance.nextStepBox);
  // 同组「展示思考过程」,默认关。
  const [showThinking, setShowThinking] = useState(initialAppearance.showThinking);
  // 设置 > 常规 > 侧边聊天保留时间(30m / 1d / forever),同样只存在 daemon 配置里。
  const [sideChatRetention, setSideChatRetention] = useState(initialAppearance.sideChatRetention);
  // 右侧详情面板拉出成独立窗口(lib/panelWindow.js)。面板窗口的外观跟着这里走。
  const panelWindowAppearance = useMemo(() => ({
    theme: themeMode,
    colorTheme,
    themeVariant,
    themeEffects,
    codeTheme: codeThemePreference,
    fontSize,
    messageAutoCollapse,
    subagentAvatarStyle,
  }), [codeThemePreference, colorTheme, fontSize, messageAutoCollapse, subagentAvatarStyle, themeEffects, themeMode, themeVariant]);
  const panelWindow = usePanelWindowHost({
    activeRef,
    appearance: panelWindowAppearance,
    onOpenFailed: () => toast({ kind: 'err', text: '面板窗口没有打开' }),
  });
  const rightPanelPrefs = uiPrefs;
  const applyAppearance = useCallback((next) => {
    setTheme(next.theme);
    setColorTheme(next.colorTheme);
    setThemeVariant(next.themeVariant);
    setThemeEffects(next.themeEffects);
    setThemeSounds(next.themeSounds);
    setUiPrefs({
      fontSize: next.fontSize,
      sidebarSessionTime: next.sidebarSessionTime,
      messageAutoCollapse: next.messageAutoCollapse,
    });
    setSubagentAvatarStyle(next.subagentAvatarStyle);
    setWeatherPlacement(next.weatherPlacement);
    setHomeTitleNoWorkspace(next.homeTitleNoWorkspace);
    setHomeTitleWorkspace(next.homeTitleWorkspace);
    setHomeIconHidden(next.homeIconHidden);
    setHomeIconSize(next.homeIconSize);
    setHomeIconShape(next.homeIconShape);
    setFollowUpPrompts(next.followUpPrompts);
    setHomeIntentPrompts(next.homeIntentPrompts);
    setNewSessionLastModel(next.newSessionLastModel);
    setBusySendMode(next.busySendMode);
    setConfirmMessageEdit(next.confirmMessageEdit);
    setNextStepBox(next.nextStepBox);
    setShowThinking(next.showThinking);
    setSideChatRetention(next.sideChatRetention);
    setCodeTheme(next.codeTheme);
  }, [setCodeTheme, setColorTheme, setTheme, setThemeEffects, setThemeSounds, setThemeVariant, setUiPrefs]);
  // The persistence controller outlives individual renders. Keep its callback
  // current so a later appearance choice is compared against the latest UI
  // preferences rather than the values from the controller's first render.
  const applyAppearanceRef = useRef(applyAppearance);
  applyAppearanceRef.current = applyAppearance;
  const appearanceControllerRef = useRef(null);
  if (!appearanceControllerRef.current) {
    appearanceControllerRef.current = createAppearancePersistenceController({
      initial: {
        theme: bootstrapAppearance?.theme || themeMode,
        colorTheme,
        fontSize,
        sidebarSessionTime,
        messageAutoCollapse: bootstrapAppearance?.messageAutoCollapse ?? messageAutoCollapse,
        themeVariant: bootstrapAppearance?.themeVariant ?? themeVariant,
        themeEffects: bootstrapAppearance?.themeEffects ?? themeEffects,
        weatherPlacement,
        themeSounds: bootstrapAppearance?.themeSounds ?? themeSounds,
        subagentAvatarStyle,
        followUpPrompts,
        homeIntentPrompts,
        newSessionLastModel,
        busySendMode,
        confirmMessageEdit,
        nextStepBox,
        showThinking,
        sideChatRetention,
        codeTheme: bootstrapAppearance?.codeTheme ?? codeThemePreference,
        homeTitleNoWorkspace,
        homeTitleWorkspace,
        homeIconHidden,
        homeIconSize,
        homeIconShape,
      },
      apply: (next) => applyAppearanceRef.current(next),
      save: (payload) => api.setUiPreferences(payload),
      onError: (error) => {
        toast({
          kind: 'err',
          text: '外观设置保存失败，已恢复上次配置：' + (error?.message || '未知错误'),
        });
      },
    });
  }
  const changeAppearance = useCallback((patch, options) => (
    appearanceControllerRef.current.change(patch, options)
  ), []);
  const appearanceController = useCallback(() => appearanceControllerRef.current, []);
  const {
    active: seasonalThemeChoice, open: openSeasonalTheme, settle: keepSeasonalTheme, restore: restorePreviousTheme,
  } = useSeasonalTheme({
    controller: appearanceController,
    prepare: prepareTheme,
    colorTheme,
  });
  const changeConfirmMessageEdit = useCallback((next) => changeAppearance({ confirmMessageEdit: next }), [changeAppearance]);
  // 代码块 / 文件预览右上角的明暗按钮:全局生效并存进 daemon 外观偏好。
  useCodeThemeToggle(() => changeAppearance({
    codeTheme: toggledCodeTheme({ effective: codeTheme, natural: naturalCodeTheme }),
  }));
  // 设置 > 外观 > 首页的背景 / 图标图片(有图 = 自定义,没有 = 跟随主题)。
  const homeAppearanceImages = useHomeAppearanceImages(authState);
  const homeBackgroundImage = homeBackgroundCssValue(homeAppearanceImages.urls.background);
  const themeDownloads = useThemeDownloads({
    enabled: authState === 'ok' && showSettings,
    prepare: prepareTheme,
    apply: (id, options) => changeAppearance({ colorTheme: id }, options),
    remove: (id) => appearanceControllerRef.current.removeColorTheme(id, () => api.deleteTheme(id)),
    forget: forgetTheme,
  });
  // sidePanelCollapsed 是右侧面板的总开关;listCollapsed 只收起页签里的那一栏列表
  // (文件页签的文件树、变更页签的变更列表)。列表的宽度算在详情面板里。
  const sidePanelCollapsed = uiPrefs.sidePanelCollapsed;
  const sidePanelListCollapsed = effectiveSidePanelListCollapsed(uiPrefs);
  const sidePanelNavigationCollapsed = sidePanelCollapsed || sidePanelListCollapsed
    || !previewPanelVisible || !previewListReserved;
  const sidePanelMaximized = !!uiPrefs.sidePanelMaximized;
  const projectSidebarCollapsed = !!uiPrefs.sidebarCollapsed;
  const showAceCodeAvatar = false;
  const singleShellRef = useRef(null);
  const sidebarResizeActiveRef = useRef(false);
  const activeRefRef = useRef(activeRef);
  const themeCreationMonitor = useMemo(() => createLiveThemeCreationMonitor({
    onStart: () => themeDownloads.controller.beginCreation(),
    onCreated: (created, intent) => { void themeDownloads.controller.created(created, intent); },
  }), [themeDownloads.controller]);
  useLayoutEffect(() => {
    themeCreationMonitor.setSession(activeRef?.sessionId || activeRef?.id || '');
  }, [activeRef?.sessionId, activeRef?.id, themeCreationMonitor]);
  useEffect(() => {
    const message = (event) => themeCreationMonitor.accept(event.detail);
    connection.addEventListener('message', message);
    return () => {
      connection.removeEventListener('message', message);
    };
  }, [themeCreationMonitor]);
  // Agent Browser 页面归属登记表在 App 级镜像 native 状态事件:不管用户正在看
  // 哪个会话,后台会话的 browser_open 都会被记下,切回去时页签就在;挂载时再向
  // Desktop 对账一次,把刷新 / 切工作区之前就存在的页面找回来。
  useEffect(() => {
    const dispose = installAgentBrowserPageListener();
    void reconcileAgentBrowserPageStore();
    return dispose;
  }, []);
  // 新标签页「推荐」的访问记录同样在 App 级上报,不依赖当前会话。
  useEffect(() => installAgentBrowserVisitRecorder(
    (visit) => api.recordAgentBrowserVisit(visit),
  ), []);
  // WS 心跳超时被迫重连时,连接层把现场交给这里报到 daemon 日志([transcript-stall])。
  // 连接层自己不发 HTTP;base 带着连接当前指向的端口与 token。
  useEffect(() => {
    connection.setDiagnosticsReporter((payload, base) => (
      createApi(base?.port ? base : null).reportTranscriptStall(payload)
    ));
    return () => connection.setDiagnosticsReporter(null);
  }, []);
  const healthRef = useRef(health);
  const subagentIndexRef = useRef(subagentIndex);
  const subagentDirectoryRef = useRef(subagentDirectory);
  const notificationContextRef = useRef({
    assistantText: new Map(),
    titles: new Map(),
    workspaces: new Map(),
  });
  const notificationMonitorRef = useRef(null);
  if (!notificationMonitorRef.current) {
    notificationMonitorRef.current = createDesktopNotificationMonitor({
      retainSession: (sessionId) => connection.retainSession(sessionId),
      releaseSession: (sessionId) => connection.releaseSession(sessionId),
    });
  }
  const navHistoryRef = useRef(navHistory);
  const desktopModeRef = useRef(desktopUiMode());
  const desktopAccount = useDesktopAccount(authState === 'ok' && desktopModeRef.current !== 'browser',
    setModelProfileRevision);
  const loginBlocking = !!desktopAccount?.phase;
  // 登录账号时首页建议固定用账号里的 luna,所以等第一次账号同步有了结果再请求。
  const homeIntentState = useHomeIntentPrompts(api, authState === 'ok' && homeIntentPrompts
    && (!desktopAccount || desktopAccount.available !== undefined));
  const startupOpenTargetRef = useRef(
    typeof window === 'undefined' ? null : openSessionTargetFromSearch(window.location.search),
  );
  const startupNavigationStartedRef = useRef(false);
  const lastSessionRestoreTimerRef = useRef(null);
  const lastSessionRecorderRef = useRef(null);
  if (!lastSessionRecorderRef.current) lastSessionRecorderRef.current = createLastSessionRecorder();
  const pendingSessionNavigationIdsRef = useRef(new Set());
  const nextSessionNavigationIdRef = useRef(0);
  const sessionNavigationTimersRef = useRef(new Map());
  const [sessionNavigationPending, setSessionNavigationPending] = useState(
    () => !!startupOpenTargetRef.current && !startupOpenTargetRef.current.restored,
  );
  const [startupNavigationSettled, setStartupNavigationSettled] = useState(
    () => !startupOpenTargetRef.current,
  );
  const restoringLastSession = !startupNavigationSettled && startupOpenTargetRef.current?.restored;
  const cancelLastSessionRestore = useCallback(() => {
    if (lastSessionRestoreTimerRef.current === null) return;
    clearTimeout(lastSessionRestoreTimerRef.current);
    lastSessionRestoreTimerRef.current = null;
    setStartupNavigationSettled(true);
  }, []);
  const [guidedTourState, setGuidedTourState] = useState({
    loaded: false,
    dismissed: true,
    hasModel: true,
  });
  const [guidedTourPreparing, setGuidedTourPreparing] = useState(false);
  const [guidedTourRun, setGuidedTourRun] = useState(false);
  // 新手引导第一次真正开始时才挂载(连同 react-joyride 一起按需加载),之后保持挂载。
  const [guidedTourMounted, setGuidedTourMounted] = useState(false);
  const setSummaryPanelOpen = useCallback((open) => {
    setGlobalUiPrefs({ summaryPanelCollapsed: !open });
  }, [setGlobalUiPrefs]);
  const responsiveSidebars = useResponsiveSidebars({
    shellRef: singleShellRef,
    owner: workbenchOwner,
    enabled: view === 'single' && authState === 'ok' && !guidedTourPreparing && !guidedTourRun,
    widths: singleLayout,
    preferences: uiPrefs,
    setSummaryPanelOpen,
    previewAutoFit: !previewPanelUserSized,
  });
  const [guidedTourForced, setGuidedTourForced] = useState(false);
  const guidedTourAutoAttemptedRef = useRef(false);
  const homeLogoActiveSessionId = sessionJumpId(activeRef || {});
  const guidedTourHasActiveSession = !!(activeRef?.sessionId || activeRef?.id);
  const configRecoveryBlocking = (
    authState === 'ok' && !configRecoveryNoticeChecked
  ) || recoveryNoticeBlocksStartup(configRecoveryNotice, configRecoveryDialogOpen);
  const guidedTourBlocked = showSettings || showFeedback || searchOpen || updateDialogOpen
    || loginBlocking
    || desktopCloseDialogOpen
    || configRecoveryBlocking
    || questionReqs.length > 0;
  useEffect(() => { if (office.error) toast({ kind: 'err', text: office.error }); }, [office.error]);

  useEffect(() => initInactiveSelection(), []);
  useEffect(() => {
    const handleProgress = (snapshot) => {
      setDesktopStartupProgress(snapshot);
    };
    const unsubscribe = subscribeDesktopStartupProgress(handleProgress);
    return unsubscribe;
  }, []);
  useEffect(() => installDesktopExternalLinkRouter({
    onError: (error) => {
      toast({
        kind: 'err',
        text: t('desktop.externalBrowserOpenFailed', {
          error: error || t('common.unknown'),
        }),
      });
    },
  }), [t]);
  useEffect(() => subscribeDesktopCloseRequest(() => {
    setRememberDesktopCloseChoice(false);
    setDesktopCloseBusy(false);
    setDesktopCloseDialogOpen(true);
    getDesktopCloseBehavior().then((state) => {
      setDesktopTrayAvailable(state?.trayAvailable !== false);
    });
  }), []);
  useEffect(() => {
    document.documentElement.setAttribute('data-font-size', fontSize);
  }, [fontSize]);
  useEffect(() => {
    setHomeLogoEffectEnabled((current) => (
      nextHomeLogoEffectEnabled(current, homeLogoActiveSessionId)
    ));
  }, [homeLogoActiveSessionId]);
  useEffect(() => { activeRefRef.current = activeRef; }, [activeRef]);
  // Track host-window attention for suppress_when_focused. WebView2 can
  // briefly report document.hasFocus()=false when native chrome steals focus;
  // window focus/blur keeps a sticky attentive flag as fallback.
  useEffect(() => {
    const onFocus = () => noteHostWindowFocus(true);
    const onBlur = () => noteHostWindowFocus(false);
    noteHostWindowFocus(
      typeof document !== 'undefined'
        && typeof document.hasFocus === 'function'
        && document.hasFocus(),
    );
    window.addEventListener('focus', onFocus);
    window.addEventListener('blur', onBlur);
    return () => {
      window.removeEventListener('focus', onFocus);
      window.removeEventListener('blur', onBlur);
    };
  }, []);
  useEffect(() => {
    const expertId = activeRef?.expertId || activeRef?.expert_id || activeRef?.expert?.id || '';
    if (expertId) rememberRecentExpert(expertId);
  }, [
    activeRef?.expert?.id,
    activeRef?.expertId,
    activeRef?.expert_id,
    rememberRecentExpert,
  ]);
  useEffect(() => { healthRef.current = health; }, [health]);
  useEffect(() => { subagentIndexRef.current = subagentIndex; }, [subagentIndex]);
  useEffect(() => { subagentDirectoryRef.current = subagentDirectory; }, [subagentDirectory]);
  useEffect(() => { navHistoryRef.current = navHistory; }, [navHistory]);

  const resetSidebarSessionLoading = useCallback(() => {
    setSidebarSessionLoadState(null);
    setSidebarSessionLoadResetSequence((sequence) => sequence + 1);
  }, []);

  const previewLeaveGuardRef = useRef(null);
  const registerPreviewLeaveGuard = useCallback((guard) => {
    previewLeaveGuardRef.current = guard;
    return () => {
      if (previewLeaveGuardRef.current === guard) previewLeaveGuardRef.current = null;
    };
  }, []);
  const requestPreviewLeave = useCallback((nextRef) => {
    if (nextRef && sameNavigationRef(activeRefRef.current, nextRef)) return true;
    return previewLeaveGuardRef.current?.() ?? true;
  }, []);

  // 换到别的地方就作废「正要打开的会话」;同一处的资料更新不算。
  const sessionSwitcherRef = useRef(null);
  const commitNavigation = useCallback((next, apply, { flush = false, keepSessionSwitch = flush } = {}) => {
    if (!keepSessionSwitch && !sameNavigationRef(activeRefRef.current, next)) sessionSwitcherRef.current?.cancel();
    activeRefRef.current = next;
    // 正要打开的会话还作数时,侧栏的选择要留着:清掉它,侧栏就不会再送来「已恢复」,
    // 切过去之后会一直停在加载中。
    const switching = sessionSwitcherRef.current?.isPending() === true;
    // 同步提交,浏览器才不会先画出「新标题 + 旧正文」。
    if (flush) flushSync(() => apply(switching));
    else apply(switching);
  }, []);

  const replaceActiveRef = useCallback((nextRefOrUpdater, options = {}) => {
    const current = activeRefRef.current;
    const next = typeof nextRefOrUpdater === 'function'
      ? nextRefOrUpdater(current)
      : nextRefOrUpdater;
    return runAfterFileApproval(requestPreviewLeave(next), () => {
      commitNavigation(next, (switching) => {
        if (!switching) resetSidebarSessionLoading();
        setActiveRef(next);
      }, options);
      return true;
    });
  }, [commitNavigation, requestPreviewLeave, resetSidebarSessionLoading]);

  const navigateToRef = useCallback((nextRefOrUpdater, options = {}) => {
    const current = activeRefRef.current;
    const next = typeof nextRefOrUpdater === 'function'
      ? nextRefOrUpdater(current)
      : nextRefOrUpdater;
    return runAfterFileApproval(requestPreviewLeave(next), () => {
      // 和新目标一起提交。侧栏的预检查还会 await，此时取消会先把空首页写回桌面壳。
      const nextHistory = pushNavigation(navHistoryRef.current, current, next);
      navHistoryRef.current = nextHistory;
      commitNavigation(next, (switching) => {
        cancelLastSessionRestore();
        if (!options.preserveSidebarSessionLoading && !switching) resetSidebarSessionLoading();
        setNavHistory(nextHistory);
        setActiveRef(next);
      }, options);
      return true;
    });
  }, [cancelLastSessionRestore, commitNavigation, requestPreviewLeave, resetSidebarSessionLoading]);

  // 打开已有会话:先取记录,取到再整体切过去(sessionSwitch.js)。
  const prefetchSessionHistory = useCallback((next) => {
    const client = createApi(next);
    const sid = next.sessionId || next.id;
    const history = sessionHistoryPrefetch.start(next, () => client.getMessages(sid, { limit: HISTORY_PAGE_SIZE }));
    void sessionModelPrefetch.start(next, () => client.getSessionModel(sid, next.workspaceHash || ''));
    return history;
  }, []);
  if (sessionSwitcherRef.current === null) {
    sessionSwitcherRef.current = createSessionSwitcher({
      prefetch: prefetchSessionHistory,
      commit: (next, options) => navigateToRef(next, { ...options, flush: true }),
    });
  }
  const openSessionRef = useCallback((next, options) => {
    sessionSwitcherRef.current.open(next, options, activeRefRef.current);
  }, []);
  // 首页建好会话、分叉完成后的切换由页面自己发起,不能把用户刚点开的会话挤掉。
  const promoteSessionRef = useCallback((next) => navigateToRef(next, { keepSessionSwitch: true }), [navigateToRef]);

  // 共享任务(别人分享给我的会话):邀请确认连接成功、侧栏点开、对话框里点开都走这里。
  useEffect(() => {
    const handler = (event) => {
      const next = sharedTaskRef(event.detail?.peer);
      if (next) navigateToRef(next);
    };
    window.addEventListener(OPEN_SHARED_TASK_EVENT, handler);
    return () => window.removeEventListener(OPEN_SHARED_TASK_EVENT, handler);
  }, [navigateToRef]);

  const replaceNavigationState = useCallback((nextRef, nextHistory, options = {}) => {
    return runAfterFileApproval(requestPreviewLeave(nextRef), () => {
      const normalized = normalizeHistory(nextHistory);
      navHistoryRef.current = normalized;
      commitNavigation(nextRef, (switching) => {
        cancelLastSessionRestore();
        if (!switching) resetSidebarSessionLoading();
        setNavHistory(normalized);
        setActiveRef(nextRef);
      }, options);
      return true;
    });
  }, [cancelLastSessionRestore, commitNavigation, requestPreviewLeave, resetSidebarSessionLoading]);

  const finishSessionNavigation = useCallback((navigationId) => {
    const timer = sessionNavigationTimersRef.current.get(navigationId);
    if (timer !== undefined) {
      clearTimeout(timer);
      sessionNavigationTimersRef.current.delete(navigationId);
    }
    pendingSessionNavigationIdsRef.current.delete(navigationId);
    if (pendingSessionNavigationIdsRef.current.size === 0) {
      setSessionNavigationPending(false);
    }
  }, []);

  // SessionNavigationMask 是全屏的、吞掉所有指针与键盘事件的遮罩。它只在
  // finishSessionNavigation 里关闭,所以任何一条不 settle 的 resume 都会
  // 让界面永久点不动(用户只能从托盘杀进程)。api.js 现在给 fetch 加了
  // 超时,这里再兜一层:无论上层因为什么原因没能收尾,遮罩都必须自己散。
  const beginSessionNavigation = useCallback(() => {
    const navigationId = ++nextSessionNavigationIdRef.current;
    pendingSessionNavigationIdsRef.current.add(navigationId);
    setSessionNavigationPending(true);
    const timer = setTimeout(() => {
      if (!pendingSessionNavigationIdsRef.current.has(navigationId)) return;
      toast({ kind: 'err', text: '打开会话超时,请重试' });
      finishSessionNavigation(navigationId);
    }, SESSION_NAVIGATION_MASK_TIMEOUT_MS);
    sessionNavigationTimersRef.current.set(navigationId, timer);
    return navigationId;
  }, [finishSessionNavigation]);

  // 用户主动取消(遮罩上按 Esc):清掉全部在途导航,立刻还回操作权。
  const cancelSessionNavigation = useCallback(() => {
    const pending = Array.from(pendingSessionNavigationIdsRef.current);
    pending.forEach((id) => finishSessionNavigation(id));
  }, [finishSessionNavigation]);

  useEffect(() => {
    const timers = sessionNavigationTimersRef.current;
    return () => {
      timers.forEach((timer) => clearTimeout(timer));
      timers.clear();
    };
  }, []);

  const resumeAndOpenSession = useCallback(async (target, options = {}) => {
    const sessionId = sessionJumpId(target);
    if (!sessionId) return false;
    beginSessionOpen(sessionId);
    if (!await requestPreviewLeave(target)) return false;
    cancelLastSessionRestore();
    resetSidebarSessionLoading();
    const navigationId = beginSessionNavigation();
    const navigationIsPending = () =>
      pendingSessionNavigationIdsRef.current.has(navigationId);
    let handedOffToPageLoad = false;
    try {
      const noWorkspace = sessionJumpNoWorkspace(target);
      const readOnly = sessionJumpReadOnly(target);
      const targetHash = sessionJumpWorkspaceHash(target);
      const shouldResume = !readOnly && (options.forceResume || target?.active !== true);
      const suppliedHistory = options.navigationHistory
        ? normalizeHistory(options.navigationHistory)
        : null;
      const commitRef = suppliedHistory
        ? (nextRef, commitOptions) => replaceNavigationState(nextRef, suppliedHistory, commitOptions)
        : (options.replace ? replaceActiveRef : navigateToRef);
      const resumeWith = (client, workspaceHash) => resumeSessionFromTarget(client, sessionId, {
        noWorkspace, workspaceHash, shouldResume,
      });

      if (!noWorkspace
          && targetHash
          && sessionJumpWorkspaceVisible(target)
          && options.allowDesktopActivate !== false
          && targetHash !== activeRefRef.current?.workspaceHash
          && typeof window !== 'undefined'
          && typeof window.aceDesktop_activateWorkspace === 'function') {
        try {
          const r = parseDesktopBridgeResult(await window.aceDesktop_activateWorkspace(targetHash));
          if (!navigationIsPending()) return false;
          if (r && !r.error && r.port && r.token) {
            let resumed = {};
            try {
              resumed = await resumeWith(createApi({ port: r.port, token: r.token }), targetHash);
            } catch (e) {
              if (navigationIsPending()) {
                toast({ kind: 'err', text: '恢复失败:' + (e.message || '') });
              }
              return false;
            }
            if (!navigationIsPending()) return false;
            const nextRef = sessionRefFromJumpTarget(target, resumed, {
              workspaceHash: targetHash,
            });
            const redirectHistory = suppliedHistory || (
              options.replace
                ? normalizeHistory(navHistoryRef.current)
                : pushNavigation(navHistoryRef.current, activeRefRef.current, nextRef)
            );
            const url = desktopOpenSessionUrl({
              port: r.port,
              token: r.token,
              sessionId,
              workspaceHash: nextRef.workspaceHash,
              noWorkspace: nextRef.noWorkspace,
              readOnly,
              messageOrdinal: sessionJumpMessageOrdinal(target),
              messagePosition: sessionJumpMessagePosition(target),
              navigationHistory: redirectHistory,
              protocol: window.location?.protocol || 'http:',
            });
            if (url) {
              window.location.href = url;
              handedOffToPageLoad = true;
              return true;
            }
            commitRef(nextRef);
            return true;
          }
        } catch {
          if (!navigationIsPending()) return false;
          // Bridge 不可用或返回格式异常时，降级到当前 daemon 的 workspace-scoped resume。
        }
      }

      try {
        const resumed = await resumeWith(api, targetHash);
        if (!navigationIsPending()) return false;
        const nextRef = sessionRefFromJumpTarget(target, resumed, {
          workspaceHash: targetHash,
          noWorkspace,
        });
        if (sessionHistoryKey(nextRef) !== sessionHistoryKey(activeRefRef.current)) {
          await waitForSessionHistory(prefetchSessionHistory(nextRef));
          if (!navigationIsPending()) return false;
        }
        sessionSwitcherRef.current.cancel();
        commitRef(nextRef, { flush: true });
        return true;
      } catch (e) {
        if (navigationIsPending()) {
          toast({ kind: 'err', text: '恢复失败:' + (e.message || '') });
        }
        return false;
      }
    } finally {
      if (!handedOffToPageLoad) finishSessionNavigation(navigationId);
    }
  }, [
    beginSessionNavigation,
    cancelLastSessionRestore,
    finishSessionNavigation,
    navigateToRef,
    prefetchSessionHistory,
    replaceActiveRef,
    replaceNavigationState,
    requestPreviewLeave,
    resetSidebarSessionLoading,
  ]);

  const openHistoryDestination = useCallback((result) => {
    if (!result?.activeRef) return Promise.resolve(false);
    if (!sessionJumpId(result.activeRef)) {
      return Promise.resolve(replaceNavigationState(result.activeRef, result.history));
    }
    return resumeAndOpenSession(result.activeRef, {
      forceResume: true,
      navigationHistory: result.history,
      replace: true,
    });
  }, [replaceNavigationState, resumeAndOpenSession]);

  const goBackActiveRef = useCallback(() => (
    openHistoryDestination(goBack(navHistoryRef.current, activeRefRef.current))
  ), [openHistoryDestination]);

  const goForwardActiveRef = useCallback(() => (
    openHistoryDestination(goForward(navHistoryRef.current, activeRefRef.current))
  ), [openHistoryDestination]);

  const openSettingsSection = useCallback((key = 'general') => {
    setSettingsNavKey(key || 'general');
    setSettingsNavRequest((request) => request + 1);
    setSettingsSearchSeed(null);
    setShowSettings(true);
  }, []);

  // 搜索面板选中一条设置:关面板 → 定位到该设置所在分区 → 让设置窗口以同一个
  // 查询重跑搜索并选中同一条结果(滚动 + 波浪下划线由 SettingsPage 自己完成)。
  const handleSelectSetting = useCallback((result, paletteQuery = '') => {
    if (!result) return;
    setSearchOpen(false);
    setSettingsNavKey(result.section || 'general');
    setSettingsSearchSeed({
      query: String(paletteQuery || result.label || ''),
      resultId: result.id || '',
      section: result.section || '',
      label: result.label || '',
      nonce: Date.now(),
    });
    setShowSettings(true);
  }, []);

  // 设置窗口外的组件请求打开某条设置(如 iOS 模拟器面板的「打开设置」):找得到条目就
  // 走与搜索选中相同的定位路径,否则只切到所在分区。
  useEffect(() => {
    const onOpenSetting = (event) => {
      const { section = '', label = '' } = event?.detail || {};
      const entry = findSettingsSearchEntry(settingsSearchEntries(loadDeveloperModeUnlocked()), { section, label });
      if (entry) handleSelectSetting(entry, entry.label);
      else openSettingsSection(section || 'general');
    };
    window.addEventListener(OPEN_SETTING_EVENT, onOpenSetting);
    return () => window.removeEventListener(OPEN_SETTING_EVENT, onOpenSetting);
  }, [handleSelectSetting, openSettingsSection]);

  useEffect(() => {
    setSingleLayout((prev) => normalizeSingleLayoutPreference(prev));
  }, [setSingleLayout]);

  const probe = useCallback(async () => {
    reportDesktopStartupMilestone('daemon_connecting');
    try {
      const h = await api.health();
      setHealth(h);
      setAuthState('ok');
      reportDesktopStartupMilestone('daemon_connected');
    } catch (e) {
      if (e instanceof ApiError && e.status === 401) {
        reportDesktopStartupMilestone('daemon_connected');
        setAuthState('need-token');
      } else {
        reportDesktopStartupMilestone('daemon_connection_failed');
        toast({ kind: 'err', text: '连接 daemon 失败:' + e.message });
        setAuthState('need-token');
      }
    }
  }, []);

  useEffect(() => { probe(); }, [probe]);

  useEffect(() => {
    if (authState !== 'ok' || desktopModeRef.current !== 'shell') return undefined;
    let firstFrame = 0;
    let secondFrame = 0;
    firstFrame = window.requestAnimationFrame(() => {
      secondFrame = window.requestAnimationFrame(() => {
        reportDesktopStartupMilestone('ui_ready');
      });
    });
    return () => {
      if (firstFrame) window.cancelAnimationFrame(firstFrame);
      if (secondFrame) window.cancelAnimationFrame(secondFrame);
    };
  }, [authState]);

  useEffect(() => {
    if (authState !== 'ok') return;
    void prepareTheme(colorTheme).catch(() => {});
  }, [authState, colorTheme, prepareTheme]);

  useEffect(() => {
    if (authState !== 'ok') return;
    // Desktop has a pre-mount native injection for a flash-free first frame.
    // Browser mode has no such bootstrap, so confirm the daemon preference as
    // soon as authentication succeeds; localStorage is only a paint cache.
    loadUiLocale(api).catch(() => {
      // Older/offline daemons keep the injected or cached locale usable.
    });
    api.getUiPreferences().then((preferences) => {
      appearanceControllerRef.current.restore(preferences);
      // 节日那几天第一次打开时自动换上节日主题,每台电脑只有一次。
      return openSeasonalTheme(preferences);
    }).catch(() => {
      // Older/offline daemons keep the injected or cached appearance usable.
    });
  }, [authState, openSeasonalTheme]);

  useEffect(() => {
    if (authState !== 'ok') {
      setConfigRecoveryNoticeChecked(false);
      return undefined;
    }
    let cancelled = false;
    setConfigRecoveryNoticeChecked(false);
    api.getConfigRecoveryNotice()
      .then((value) => {
        if (cancelled) return;
        const notice = normalizeConfigRecoveryNotice(value);
        if (notice) {
          setConfigRecoveryNotice(notice);
          setConfigRecoveryDialogOpen(true);
        }
        setConfigRecoveryNoticeChecked(true);
      })
      .catch(() => {
        // Notice transport failure must not add a second startup warning.
        // A durable pending notice is retried on the next app entry.
        if (!cancelled) setConfigRecoveryNoticeChecked(true);
      });
    return () => {
      cancelled = true;
    };
  }, [authState]);

  const acknowledgeConfigRecovery = useStableCallback(async () => {
    if (configRecoveryAckBusy) return;
    setConfigRecoveryAckBusy(true);
    try {
      await api.acknowledgeConfigRecoveryNotice();
    } catch {
      // Close this page's already-seen warning without a toast. The durable
      // notice remains pending and will be offered again on the next entry.
    } finally {
      setConfigRecoveryAckBusy(false);
      setConfigRecoveryDialogOpen(false);
      setConfigRecoveryNotice(null);
    }
  });

  useEffect(() => {
    if (authState !== 'ok' || !desktopGuidedTourModeEligible(desktopModeRef.current)) {
      return undefined;
    }
    let cancelled = false;
    Promise.allSettled([api.getDesktopOnboarding(), api.listModels(true)])
      .then(([statusResult, modelsResult]) => {
        if (cancelled || statusResult.status !== 'fulfilled') return;
        setGuidedTourState({
          loaded: true,
          dismissed: !!statusResult.value?.dismissed,
          hasModel: modelsResult.status === 'fulfilled'
            ? desktopGuidedTourHasModel(modelsResult.value)
            : true,
        });
      });
    return () => {
      cancelled = true;
    };
  }, [authState]);

  // 认证通过的首帧先发恢复请求，避免排在侧栏和首页的批量请求后面。
  // 用户改选会同步撤销这次恢复，即使重新选中同一会话也不能用旧响应覆盖。
  useLayoutEffect(() => {
    if (authState !== 'ok' || !restoringLastSession) return undefined;
    const target = startupOpenTargetRef.current;
    const timer = setTimeout(cancelLastSessionRestore, SESSION_NAVIGATION_MASK_TIMEOUT_MS);
    lastSessionRestoreTimerRef.current = timer;
    beginSessionOpen(target.sessionId);
    void restoreLastSession(api, target).then((next) => {
      if (lastSessionRestoreTimerRef.current !== timer) return;
      cancelLastSessionRestore();
      if (next) replaceActiveRef(next);
    });
    return () => {
      clearTimeout(timer);
      lastSessionRestoreTimerRef.current = null;
    };
  }, [authState, restoringLastSession, cancelLastSessionRestore, replaceActiveRef]);

  // 所有启动目标都只消费一次。仅显式跳转使用全屏导航保护。
  useEffect(() => {
    if (typeof window === 'undefined' || authState !== 'ok') return;
    const target = startupOpenTargetRef.current;
    if (!target || startupNavigationStartedRef.current) return;
    startupNavigationStartedRef.current = true;
    const qs = stripOpenSessionParams(window.location.search);
    const hash = stripNavigationHistoryHash(window.location.hash);
    const newUrl = window.location.pathname
      + (qs ? '?' + qs : '')
      + (hash ? '#' + hash : '');
    window.history.replaceState(null, '', newUrl);
    if (target.restored) return;
    resumeAndOpenSession(target, { replace: true, allowDesktopActivate: false })
      .catch(() => {})
      .finally(() => setStartupNavigationSettled(true));
  }, [authState, resumeAndOpenSession]);

  // 桌面版记住当前停留的会话,下次启动直接回到它(lib/lastSessionMemory.js)。
  // 启动跳转落定之前不上报:那时 activeRef 还是空的,会把上次的记录清掉。
  useEffect(() => {
    if (authState !== 'ok' || !startupNavigationSettled || sessionNavigationPending) return;
    lastSessionRecorderRef.current.remember(activeRef);
  }, [authState, startupNavigationSettled, sessionNavigationPending, activeRef]);

  // 桌面壳 native 通知 click_handler 走 webview eval 调这两个 window 全局函数。
  // 同 workspace:focusSessionFromBridge → resume + setActiveRef
  // 跨 workspace:activateAndOpenSession → 激活 workspace 后 resume + 整页 navigate
  useEffect(() => {
    if (typeof window === 'undefined') return;
    window.aceDesktop_focusSessionFromBridge = function focusSessionFromBridge(sessionId, workspaceHash, readOnly = false) {
      if (!sessionId) return;
      const hasWorkspaceArg = workspaceHash !== undefined;
      const targetHash = hasWorkspaceArg ? String(workspaceHash || '') : (activeRefRef.current?.workspaceHash || '');
      resumeAndOpenSession({
        sessionId: String(sessionId),
        workspaceHash: targetHash,
        noWorkspace: hasWorkspaceArg && !targetHash,
        readOnly: readOnly === true,
        externalSurface: readOnly === true ? 'tui' : '',
      }, { allowDesktopActivate: false }).catch(() => {});
    };
    window.aceDesktop_activateAndOpenSession = async (workspaceHash, sessionId, readOnly = false) => {
      if (!sessionId) return;
      const targetHash = String(workspaceHash || '');
      await resumeAndOpenSession({
        sessionId: String(sessionId),
        workspaceHash: targetHash,
        noWorkspace: !targetHash,
        readOnly: readOnly === true,
        externalSurface: readOnly === true ? 'tui' : '',
      });
    };
    return () => {
      try {
        delete window.aceDesktop_focusSessionFromBridge;
        delete window.aceDesktop_activateAndOpenSession;
      } catch {
        // strict mode 下 delete window prop 偶发抛错;static assignment 兜底
        window.aceDesktop_focusSessionFromBridge = undefined;
        window.aceDesktop_activateAndOpenSession = undefined;
      }
    };
  }, [resumeAndOpenSession]);

  useEffect(() => {
    if (authState !== 'ok') return undefined;
    return subscribeModelProfileUpdates(connection, () => {
      setModelProfileRevision((value) => value + 1);
    });
  }, [authState]);

  // 会话右键菜单的「消息通道」与顶栏电脑图标用的通道状态。
  useEffect(() => (authState === 'ok' ? connectChannelBindings(connection, api) : undefined), [authState]);

  // 消息通道(QQ / Telegram):新的配对请求在窗口失焦时弹系统通知,否则页面内提示;
  // 某个平台绑定的会话集合变化时让侧栏立即刷新,电脑图标随之移动。
  useEffect(() => {
    if (authState !== 'ok') return undefined;
    const bindingSignatures = new Map();
    const handler = (event) => {
      const message = event.detail || {};
      if (message.type === 'channels_request') {
        const request = message.payload || {};
        if (!maybeNotifyChannelRequest(request, { cfg: healthRef.current?.notifications })) {
          const payload = buildChannelRequestPayload(request);
          toast({ kind: 'info', text: `${payload.title}:${payload.body}`, duration: 6000 });
        }
        return;
      }
      if (message.type !== 'channels_state') return;
      const signature = channelStateBindingSignature(message.payload);
      if (signature === null) return;
      const platform = message.payload.platform;
      if (bindingSignatures.get(platform) === signature) return;
      bindingSignatures.set(platform, signature);
      notifySessionListChanged({ reason: 'channel-binding-changed', noWorkspace: true });
    };
    connection.addEventListener('message', handler);
    return () => connection.removeEventListener('message', handler);
  }, [authState]);

  // Ctrl+` toggle 控制台(终端聚焦时 xterm 的 customKeyEventHandler 放行该
  // 组合,事件照常冒泡到 window)。后端 console 不可用时快捷键惰化。
  const consoleAvailable = !!health?.console?.available;
  const toggleConsoleDock = useStableCallback(() => {
    if (!consoleAvailable) return;
    setConsoleDock((prev) => ({ ...prev, open: !prev.open }));
  });
  const setConsoleDockHeight = useStableCallback((next) => {
    setConsoleDock((prev) => ({
      ...prev,
      height: clampDockHeight(next, window.innerHeight),
    }));
  });
  const setConsoleDockOpen = useStableCallback((open) => {
    setConsoleDock((prev) => ({ ...prev, open: !!open }));
  });

  const handleSelectSession = useCallback(async (session) => {
    if (!session?.id) return;
    setSearchOpen(false);
    await resumeAndOpenSession(session);
    // 选中的就是当前会话时会话没有换,没有别处把焦点放回输入框;等切换遮罩撤掉再看。
    window.setTimeout(() => {
      if (document.activeElement !== document.body) return;
      searchCloseFocusTarget(null, document)?.focus({ preventScroll: true });
    }, 80);
  }, [resumeAndOpenSession]);

  useEffect(() => {
    if (typeof window === 'undefined') return undefined;
    const onClick = (event) => {
      const target = threadSessionTargetFromClickEvent(event);
      if (!target) return;
      event.preventDefault();
      event.stopPropagation();
      resumeAndOpenSession(target).catch((error) => {
        toast({ kind: 'err', text: '打开会话失败:' + (error?.message || '') });
      });
    };
    window.addEventListener('click', onClick, true);
    return () => window.removeEventListener('click', onClick, true);
  }, [resumeAndOpenSession]);
  const openConversationFind = useCallback(() => {
    setConversationFindRequest((request) => request + 1);
  }, []);
  const handleSelectWorkspace = useCallback((workspace) => {
    const workspaceHash = workspace?.hash || workspace?.workspaceHash || '';
    if (!workspaceHash) return;
    setSearchOpen(false);
    setWorkspaceActivationRequest((previous) => ({
      requestId: (previous?.requestId || 0) + 1,
      workspaceHash,
    }));
  }, []);

  useEffect(() => {
    const monitor = notificationMonitorRef.current;
    const context = notificationContextRef.current;
    // Theme sounds follow live events only: replayed frames (switching into a
    // running session, reconnecting) must not re-announce old prompts.
    const soundedPrompts = new Set();
    const playPromptSound = (msg, payload) => {
      if (msg.replayed === true) return;
      const key = `${msg.type}:${payload.request_id || msg.seq || ''}`;
      if (soundedPrompts.has(key)) return;
      if (soundedPrompts.size > 200) soundedPrompts.clear();
      soundedPrompts.add(key);
      playThemeSound('alert');
    };

    const rememberCurrentTitle = (sessionId) => {
      const current = activeRefRef.current || {};
      const currentId = current.sessionId || current.id || '';
      if (!sessionId || currentId !== sessionId) return;
      const title = sessionDisplayTitle(current);
      if (title) context.titles.set(sessionId, title);
    };

    const rememberSubagentOwner = (sessionId, parentSessionId, title = '') => {
      if (!sessionId || !parentSessionId || sessionId === parentSessionId) return;
      const previous = subagentDirectoryRef.current || { owners: {}, titles: {} };
      if (previous.owners?.[sessionId] === parentSessionId
          && (!title || previous.titles?.[sessionId] === title)) {
        return;
      }
      const next = {
        owners: {
          ...(previous.owners || {}),
          [sessionId]: parentSessionId,
        },
        titles: {
          ...(previous.titles || {}),
          ...(title ? { [sessionId]: title } : {}),
        },
      };
      // Update the ref synchronously so an immediately following permission or
      // question event cannot race React's state commit.
      subagentDirectoryRef.current = next;
      setSubagentDirectory(next);
    };

    const conversationOwnerForSession = (sessionId, eventPayload = {}) => {
      if (!sessionId) return '';
      const explicitParentId = String(eventPayload.parent_session_id || '').trim();
      if (explicitParentId) return explicitParentId;
      const directory = subagentDirectoryRef.current || {};
      if (directory.owners?.[sessionId]) return directory.owners[sessionId];
      const currentIndex = subagentIndexRef.current || {};
      if (currentIndex.parentId && currentIndex.titles?.[sessionId]) {
        return currentIndex.parentId;
      }
      return sessionId;
    };

    const sendDesktopNotification = (type, msg, payload) => {
      const sessionId = payload.session_id || msg.session_id || '';
      if (!sessionId) return;
      const key = notificationEventKey(type, sessionId, msg, payload);
      if (!monitor.markSeen(key)) return;
      if (type === 'completion' && msg.replayed !== true) playThemeSound('complete');
      rememberCurrentTitle(sessionId);
      const workspaceHash = payload.workspace_hash
        || msg.workspace_hash
        || context.workspaces.get(sessionId)
        || '';
      if (workspaceHash) context.workspaces.set(sessionId, workspaceHash);
      const current = activeRefRef.current || {};
      const currentId = current.sessionId || current.id || '';
      const sessionTitle = context.titles.get(sessionId)
        || subagentIndexRef.current?.titles?.[sessionId]
        || (currentId === sessionId ? sessionDisplayTitle(current) : '');
      maybeNotify({
        type,
        sessionId,
        workspaceHash,
        sessionTitle,
        bodyText: notificationBodyFromEvent(type, payload),
        hasFocus: isHostWindowFocused(),
        cfg: healthRef.current?.notifications,
      });
    };

    const finishMonitoredSession = (sessionId, msg, payload) => {
      const outcome = String(payload.outcome || '');
      const assistantText = context.assistantText.get(sessionId) || '';
      const ownerSessionId = conversationOwnerForSession(sessionId, payload);
      const completionNotificationAllowed = shouldNotifySessionCompletion({
        sessionId,
        parentSessionId: payload.parent_session_id || msg.parent_session_id || '',
        ownerSessionId,
      });
      if (completionNotificationAllowed
          && (!outcome || outcome === 'completed')
          && assistantText.trim()) {
        sendDesktopNotification('completion', msg, {
          ...payload,
          session_id: sessionId,
          final_assistant_text: assistantText,
        });
      }
      context.assistantText.delete(sessionId);
      monitor.release(sessionId);
    };

    const handler = (e) => {
      const msg = e.detail || {};
      const payload = { ...(msg.payload || {}) };
      if (msg.session_id && !payload.session_id) payload.session_id = msg.session_id;
      if ((msg.type === 'question_request'
          || msg.type === 'question_closed'
          || msg.type === 'permission_request'
          || msg.type === 'permission_closed')
          && !payload.session_id) {
        const current = activeRefRef.current || {};
        payload.session_id = current.sessionId || current.id || '';
      }
      const sessionId = payload.session_id || msg.session_id || '';
      const parentSessionId = payload.parent_session_id || msg.parent_session_id || '';
      if (sessionId && parentSessionId) {
        rememberSubagentOwner(sessionId, parentSessionId, payload.title || '');
      }
      const workspaceHash = payload.workspace_hash || msg.workspace_hash || '';
      if (sessionId && workspaceHash) {
        context.workspaces.set(sessionId, workspaceHash);
      }
      if (sessionId) rememberCurrentTitle(sessionId);

      if (msg.type === 'session_updated' && sessionId && payload.title) {
        context.titles.set(sessionId, String(payload.title));
      }
      if (msg.type === 'message' && sessionId && payload.role === 'assistant') {
        const text = String(payload.content || '');
        if (text.trim()) context.assistantText.set(sessionId, text);
      }
      if (msg.type === 'message' && sessionId && payload.role === 'error') {
        context.assistantText.delete(sessionId);
      }
      if (msg.type === 'token' && sessionId && payload.text) {
        const previous = context.assistantText.get(sessionId) || '';
        context.assistantText.set(
          sessionId,
          (previous + String(payload.text)).slice(-4096),
        );
      }
      if (msg.type === 'busy_changed' && sessionId) {
        if (payload.busy === true) {
          context.assistantText.delete(sessionId);
          monitor.retain(sessionId);
        } else {
          if (payload.outcome) {
            setPermReqs((prev) => clearResolvedPermissionRequests(prev, sessionId));
            setQuestionReqs((prev) => clearResolvedQuestionRequests(prev, sessionId));
          }
          finishMonitoredSession(sessionId, msg, payload);
        }
      }
      if (msg.type === 'session_status_snapshot') {
        const sessions = Array.isArray(payload.sessions) ? payload.sessions : [];
        for (const status of sessions) {
          const statusSessionId = status?.session_id || '';
          if (!statusSessionId) continue;
          if (status.parent_session_id) {
            rememberSubagentOwner(
              statusSessionId,
              status.parent_session_id,
              status.title || '',
            );
          }
          if (status.workspace_hash) {
            context.workspaces.set(statusSessionId, status.workspace_hash);
          }
          if (status?.busy === true) monitor.retain(statusSessionId);
        }
      }
      if (msg.type === 'session_status' && sessionId) {
        if (payload.busy === true) monitor.retain(sessionId);
      }
      if (msg.type === 'permission_request') {
        playPromptSound(msg, payload);
        if (sessionId) monitor.retain(sessionId);
        const ownerSessionId = conversationOwnerForSession(sessionId, payload);
        setPermReqs((prev) => pushPermissionRequest(prev, payload, {
          ownerSessionId: ownerSessionId !== sessionId ? ownerSessionId : '',
        }));
      }
      if (msg.type === 'permission_closed') {
        const ownerSessionId = conversationOwnerForSession(sessionId, payload);
        setPermReqs((prev) => closePermissionRequest(prev, payload, {
          ownerSessionId: ownerSessionId !== sessionId ? ownerSessionId : '',
        }));
      }
      if (msg.type === 'question_request') {
        playPromptSound(msg, payload);
        if (sessionId) monitor.retain(sessionId);
        const ownerSessionId = conversationOwnerForSession(sessionId, payload);
        setQuestionReqs((prev) => addPendingQuestionRequest(prev, payload, {
          ownerSessionId: ownerSessionId !== sessionId ? ownerSessionId : '',
        }));
      }
      if (msg.type === 'question_closed') {
        const ownerSessionId = conversationOwnerForSession(sessionId, payload);
        setQuestionReqs((prev) => closePendingQuestionRequest(prev, payload, {
          ownerSessionId: ownerSessionId !== sessionId ? ownerSessionId : '',
        }));
      }
      if (msg.type === 'done' && sessionId) {
        setPermReqs((prev) => clearResolvedPermissionRequests(prev, sessionId));
        setQuestionReqs((prev) => clearResolvedQuestionRequests(prev, sessionId));
        finishMonitoredSession(sessionId, msg, payload);
      }
      const permissionTimeoutDiagnostic = msg.type === 'error'
        && payload.reason === 'permission_timeout'
        && !!payload.request_id;
      if (msg.type === 'error' && sessionId && !permissionTimeoutDiagnostic && msg.replayed !== true) {
        playThemeSound('error');
      }
      if ((msg.type === 'error' || msg.type === 'turn_aborted')
          && sessionId
          && !permissionTimeoutDiagnostic) {
        setPermReqs((prev) => clearResolvedPermissionRequests(prev, sessionId));
        setQuestionReqs((prev) => clearResolvedQuestionRequests(prev, sessionId));
        context.assistantText.delete(sessionId);
        monitor.release(sessionId);
      }
    };
    connection.addEventListener('message', handler);
    return () => {
      connection.removeEventListener('message', handler);
      monitor.dispose();
    };
  }, []);

  const onSubmitToken = useCallback(async (token) => {
    setToken(token);
    await probe();
  }, [probe]);

  const toggleSidePanel = useStableCallback(() => {
    if (!responsiveSidebars.canDockRight || responsiveSidebars.popup === 'right') {
      responsiveSidebars.togglePopup('right');
      return;
    }
    responsiveSidebars.closePopup();
    const approval = rightPanelHidden(rightPanelPrefs, previewPanelVisible) ? true : requestPreviewLeave();
    return runAfterFileApproval(approval, () => {
      setUiPrefs((prev) => toggleRightPanel(prev, previewPanelVisible));
    });
  });

  const revealPreviewPanel = useStableCallback(() => {
    if (responsiveSidebars.requestRightPopup(true)) return;
    setUiPrefs(revealRightPanelDetails);
  });

  // 顶栏按钮与快捷键用的开合。右侧收着时「打开」先交给 ChatView 登记的回调(它知道页签数
  // 和详情是否被隐藏),回调接手就返回 true:没有页签时开一个「新标签页」只露出详情;有页签
  // 时只展开、列表保持收起前的样子。其余情况(收起、没有 ChatView 的页面)照旧开合。
  // ChatView 内部拿 toggleSidePanel 当「展开」用的那些调用点不走这里,否则会多出一个空白页签。
  const rightPanelOpenerRef = useRef(null);
  const registerRightPanelOpener = useCallback((opener) => {
    rightPanelOpenerRef.current = opener;
    return () => {
      if (rightPanelOpenerRef.current === opener) rightPanelOpenerRef.current = null;
    };
  }, []);
  const expandRightPanelKeepingList = useStableCallback(() => setUiPrefs(expandRightPanel));
  const toggleRightPanelFromChrome = useStableCallback(() => {
    const popupMode = !responsiveSidebars.canDockRight || responsiveSidebars.popup === 'right';
    const closed = popupMode
      ? responsiveSidebars.popup !== 'right'
      : rightPanelHidden(rightPanelPrefs, previewPanelVisible);
    if (closed) {
      // 停靠模式下原来的开合会先收掉别的弹出层(悬浮的摘要面板),回调接手时也要收。
      if (!popupMode) responsiveSidebars.closePopup();
      if (rightPanelOpenerRef.current?.({ popup: popupMode })) return undefined;
    }
    return toggleSidePanel();
  });

  const toggleSidePanelList = useStableCallback(() => {
    setUiPrefs((prev) => ({
      ...prev,
      sidePanelListCollapsed: !effectiveSidePanelListCollapsed(prev),
    }));
  });

  const revealSidePanelList = useStableCallback(() => {
    if (responsiveSidebars.requestRightPopup()) return;
    setUiPrefs((prev) => {
      if (!prev.sidePanelCollapsed && !effectiveSidePanelListCollapsed(prev)) return prev;
      return {
        ...prev,
        sidePanelCollapsed: false,
        sidePanelListCollapsed: false,
      };
    });
  });

  // 最大化 / 还原中间预览面板。沿用旧字段名保存偏好,但 UI 控件已迁到预览面板。
  // 最大化时强制确保右侧 SidePanel 未折叠,符合"右侧文件栏仍然可用"的行为。
  const toggleSidePanelMaximized = useStableCallback(() => {
    setUiPrefs((prev) => {
      const nextMax = !prev.sidePanelMaximized;
      return {
        ...prev,
        sidePanelMaximized: nextMax,
        sidePanelCollapsed: nextMax ? false : prev.sidePanelCollapsed,
      };
    });
  });

  const requestWorkspaceEdit = useStableCallback((workspaceHash) => {
    if (!workspaceHash) return;
    setWorkspaceEditRequest((previous) => ({
      requestId: (previous?.requestId || 0) + 1,
      workspaceHash,
    }));
  });

  const toggleProjectSidebar = useStableCallback(() => {
    if (!responsiveSidebars.canDockLeft || responsiveSidebars.popup === 'left') {
      responsiveSidebars.togglePopup('left');
      return;
    }
    responsiveSidebars.closePopup();
    setUiPrefs((prev) => ({
      ...prev,
      sidebarCollapsed: !prev.sidebarCollapsed,
    }));
  });

  const showAboutAceCode = useCallback(async () => {
    const result = await showDesktopAboutDialog();
    if (!result?.ok) openSettingsSection('about');
  }, [openSettingsSection]);

  const exitAceCode = useCallback(async () => {
    const result = await requestDesktopAppExit();
    if (result?.ok) return;
    toast({
      kind: 'err',
      text: result?.unavailable
        ? '当前环境不支持退出 ACECode'
        : '退出 ACECode 失败:' + (result?.error || '未知错误'),
    });
  }, []);

  const chooseDesktopCloseAction = useStableCallback(async (behavior) => {
    if (desktopCloseBusy) return;
    setDesktopCloseBusy(true);
    const result = await performDesktopCloseChoice({
      behavior,
      remember: rememberDesktopCloseChoice,
      persist: setDesktopCloseBehavior,
      hideToTray: hideDesktopToTray,
      exitApp: requestDesktopAppExit,
    });
    if (!result?.ok) {
      toast({
        kind: 'err',
        text: result?.stage === 'persist'
          ? '保存关闭窗口设置失败:' + (result?.error || '未知错误')
          : '关闭窗口操作失败:' + (result?.error || '未知错误'),
      });
      setDesktopCloseBusy(false);
      return;
    }
    setDesktopCloseDialogOpen(false);
    setRememberDesktopCloseChoice(false);
    setDesktopCloseBusy(false);
  });

  const cancelUpdate = useStableCallback(async () => {
    if (!updateJob?.job_id
        || !updateJobIsActive(updateJob)
        || updateJob?.can_cancel === false
        || updateJob?.cancel_requested
        || updateCancelling) return;
    setUpdateCancelling(true);
    try {
      const job = await api.cancelUpdate(updateJob.job_id);
      setUpdateJob(job);
    } catch (e) {
      if (e?.code === 'UPDATE_NOT_CANCELLABLE' && e?.body?.job) {
        setUpdateJob(e.body.job);
        toast({ kind: 'info', text: '升级已进入安装阶段，不能再取消' });
        return;
      }
      toast({ kind: 'err', text: '取消升级失败:' + (e?.message || '未知错误') });
    } finally {
      setUpdateCancelling(false);
    }
  });

  const restartAfterUpdate = useStableCallback(async () => {
    if (updateRestarting
        || updateJob?.state !== 'succeeded'
        || !updateJob?.restart_required) return;
    setUpdateRestarting(true);
    try {
      await requestDesktopUpdateRestart();
    } catch (e) {
      setUpdateRestarting(false);
      toast({ kind: 'err', text: '自动重启失败:' + (e?.message || '未知错误') });
    }
  });

  const openHomeForWorkspace = useStableCallback((workspace = null, { composerFeedback = false } = {}) => {
    const current = activeRefRef.current || {};
    if (composerFeedback && view === 'single' && !sessionJumpId(current)
        && !current?.loop && !current?.expertComponents && !current?.plugins && !current?.peer) {
      setHomeComposerAttentionRequest((request) => request + 1);
    }
    const target = workspace == null ? noHomeWorkspaceOption() : workspace;
    const next = homeRefFromWorkspace(target, activeRefRef.current, health);
    void refreshWorkspaceGitInfo(createApi(next), next).catch(() => {});
    navigateToRef(next);
  });

  const openLoopPage = useCallback(() => {
    navigateToRef({ loop: true });
  }, [navigateToRef]);

  const openExpertComponents = useStableCallback(() => {
    const current = activeRefRef.current || {};
    const base = homeRefFromWorkspace(current, current, health);
    navigateToRef({
      ...base,
      home: false,
      expertComponents: true,
    });
  });

  const startConversationalExpertCreation = useStableCallback(() => {
    const current = activeRefRef.current || {};
    const base = homeRefFromWorkspace(current, current, health);
    void refreshWorkspaceGitInfo(createApi(base), base).catch(() => {});
    navigateToRef({
      ...base,
      initialDraftText: expertManagerCreationDraft(),
    });
    return true;
  });

  const startAiThemeCreation = useStableCallback(() => {
    const next = aiThemeCreationRef(activeRefRef.current || {}, health);
    setShowSettings(false);
    navigateToRef(next);
  });

  const openSharedTaskPage = useStableCallback((peer) => {
    const next = sharedTaskRef(peer);
    if (next) navigateToRef(next);
  });

  // 正在看的共享任务被移除后,这一页已经没有可看的东西,回到新建任务首页。
  const leaveRemovedSharedTask = useStableCallback((peer) => {
    if (sharedTaskIdOfRef(activeRefRef.current) === peer?.id) openHomeForWorkspace(null);
  });

  const openPluginsPage = useStableCallback(() => {
    const current = activeRefRef.current || {};
    const base = homeRefFromWorkspace(current, current, health);
    navigateToRef({ ...base, home: false, plugins: true });
  });

  // 插件页「添加 > 用对话创建」:新任务输入框预填一句,模型会按 plugin-creator 技能走。
  const startPluginCreation = useStableCallback(() => {
    setShowSettings(false);
    const current = activeRefRef.current || {};
    const base = homeRefFromWorkspace(current, current, health);
    void refreshWorkspaceGitInfo(createApi(base), base).catch(() => {});
    navigateToRef({ ...base, initialDraftText: '帮我创建一个新插件' });
  });

  const startScheduledTaskCreation = useStableCallback(() => {
    const next = scheduledTaskCreationRef(activeRefRef.current || {}, health);
    void refreshWorkspaceGitInfo(createApi(next), next).catch(() => {});
    navigateToRef(next);
  });

  const dispatchExpertToNewTask = useStableCallback((expert, prompt = expert?.quick_prompts?.[0] || '') => {
    const expertId = String(expert?.id || '');
    if (!expertId) return false;
    const current = activeRefRef.current || {};
    const base = homeRefFromWorkspace(current, current, health);
    void refreshWorkspaceGitInfo(createApi(base), base).catch(() => {});
    navigateToRef({
      ...base,
      expertId,
      expert_id: expertId,
      expert,
      ...(prompt ? { initialDraftText: String(prompt) } : {}),
    });
    rememberRecentExpert(expert);
    return true;
  });

  const selectHomeIntentPrompt = useStableCallback((item, workspace) => {
    navigateToRef(homeIntentPromptRef(item, workspace, activeRefRef.current, health));
  });

  const consumeInitialDraftText = useCallback(() => {
    replaceActiveRef((current) => {
      if (!current || (!Object.prototype.hasOwnProperty.call(current, 'initialDraftText')
          && !Object.prototype.hasOwnProperty.call(current, 'initialHomePrompt'))) {
        return current;
      }
      const { initialDraftText: _consumed, initialHomePrompt: _homePrompt, ...next } = current;
      return next;
    });
  }, [replaceActiveRef]);

  const replaceActiveSessionExpert = useCallback((sessionId, expert) => {
    const expertId = String(expert?.id || '');
    replaceActiveRef((current) => {
      const currentSessionId = sessionJumpId(current);
      if (sessionId ? currentSessionId !== sessionId : !!currentSessionId) {
        return current;
      }
      return {
        ...current,
        expertId,
        expert_id: expertId,
        expert: expertId ? expert : null,
      };
    });
  }, [replaceActiveRef]);

  const replaceHomeWorkspace = useStableCallback((workspace) => {
    return replaceActiveRef((current) => {
      const next = homeRefFromWorkspace(workspace, current, health);
      if (['ai-theme', 'scheduled-task'].includes(current?.composerDraftScope)) {
        next.composerDraftScope = current.composerDraftScope;
      }
      void refreshWorkspaceGitInfo(createApi(next), next).catch(() => {});
      return next;
    });
  });

  const abortGuidedTour = useCallback(() => {
    setGuidedTourRun(false);
    setGuidedTourPreparing(false);
    setGuidedTourForced(false);
  }, []);

  const dismissGuidedTour = useCallback(async ({ openModels = false } = {}) => {
    setGuidedTourRun(false);
    setGuidedTourPreparing(false);
    setGuidedTourForced(false);
    try {
      const state = await api.dismissDesktopOnboarding();
      setGuidedTourState((prev) => ({
        ...prev,
        loaded: true,
        dismissed: !!state?.dismissed,
      }));
    } catch (e) {
      toast({ kind: 'err', text: '指引已关闭，但状态保存失败，下次启动可能再次显示：' + (e?.message || '') });
    }
    if (openModels) openSettingsSection('models');
  }, [openSettingsSection]);

  const replayGuidedTour = useStableCallback(async () => {
    setShowSettings(false);
    setSearchOpen(false);
    setGuidedTourRun(false);
    setGuidedTourForced(true);
    navigateToRef(homeRefFromWorkspace(activeRefRef.current || {}, activeRefRef.current, health));
    try {
      const models = await api.listModels(true);
      setGuidedTourState((prev) => ({
        ...prev,
        hasModel: desktopGuidedTourHasModel(models),
      }));
    } catch {
      // 重播仍可继续；模型列表读取失败时沿用最近一次已知状态。
    } finally {
      setGuidedTourPreparing(true);
    }
  });

  useEffect(() => {
    if (guidedTourForced) return;
    const shouldStart = shouldAutoStartDesktopGuidedTour({
      mode: desktopModeRef.current,
      authState,
      stateLoaded: guidedTourState.loaded,
      dismissed: guidedTourState.dismissed,
      startupNavigationSettled,
      hasActiveSession: guidedTourHasActiveSession,
      blocked: guidedTourBlocked,
      attempted: guidedTourAutoAttemptedRef.current,
    });
    if (!shouldStart) return;
    guidedTourAutoAttemptedRef.current = true;
    setGuidedTourPreparing(true);
  }, [
    authState,
    guidedTourBlocked,
    guidedTourForced,
    guidedTourHasActiveSession,
    guidedTourState.dismissed,
    guidedTourState.loaded,
    startupNavigationSettled,
  ]);

  useEffect(() => {
    if (!guidedTourPreparing || !shouldPrepareDesktopGuidedTour({
      mode: desktopModeRef.current,
      authState,
      startupNavigationSettled,
      hasActiveSession: guidedTourHasActiveSession,
      blocked: guidedTourBlocked,
    })) {
      return undefined;
    }
    let timer = null;
    let attempt = 0;
    const probeTargets = () => {
      const action = desktopGuidedTourTargetProbeAction({
        targetsReady: desktopGuidedTourTargetsReady(),
        attempt,
        maxAttempts: DESKTOP_GUIDED_TOUR_TARGET_MAX_ATTEMPTS,
      });
      if (action === 'start') {
        setGuidedTourRun(true);
        setGuidedTourPreparing(false);
        return;
      }
      if (action === 'abort') {
        abortGuidedTour();
        return;
      }
      attempt += 1;
      timer = window.setTimeout(
        probeTargets,
        DESKTOP_GUIDED_TOUR_TARGET_RETRY_MS,
      );
    };
    timer = window.setTimeout(
      probeTargets,
      DESKTOP_GUIDED_TOUR_TARGET_RETRY_MS,
    );
    return () => {
      if (timer !== null) window.clearTimeout(timer);
    };
  }, [
    abortGuidedTour,
    authState,
    guidedTourBlocked,
    guidedTourHasActiveSession,
    guidedTourPreparing,
    startupNavigationSettled,
  ]);

  useEffect(() => {
    if (!guidedTourHasActiveSession) return;
    // 导航到会话属于非终止性中断；回到 Home 后允许当前未关闭版本重新尝试。
    guidedTourAutoAttemptedRef.current = false;
    if (guidedTourPreparing || guidedTourRun) abortGuidedTour();
  }, [abortGuidedTour, guidedTourHasActiveSession, guidedTourPreparing, guidedTourRun]);

  const createDesktopTraySession = useStableCallback(async () => {
    if (loginBlocking) return;
    if (!await requestPreviewLeave()) return;
    cancelLastSessionRestore();
    try {
      const next = await createNewSessionForActiveWorkspace(api, activeRefRef.current, health);
      void refreshWorkspaceGitInfo(createApi(next), next).catch(() => {});
      const sessionId = next?.sessionId || next?.id || '';
      const noWorkspace = !!(next?.noWorkspace || next?.no_workspace);
      notifySessionListChanged({
        reason: 'session-created',
        sessionId,
        workspaceHash: noWorkspace ? '' : (next?.workspaceHash || next?.workspace_hash || ''),
        noWorkspace,
        session: {
          ...next,
          id: sessionId,
          workspace_hash: noWorkspace ? '' : (next?.workspaceHash || next?.workspace_hash || ''),
          no_workspace: noWorkspace,
        },
      });
      await waitForSessionHistory(prefetchSessionHistory(next));
      const opened = await navigateToRef(next);
      return opened ? next : null;
    } catch (e) {
      toast({ kind: 'err', text: '新建会话失败:' + (e.message || '') });
    }
  });

  const handleSubagentTasksChange = useCallback((info) => {
    const parentId = info?.parentId || '';
    const titles = info?.titles && typeof info.titles === 'object' ? info.titles : {};
    const nextIndex = { parentId, titles };
    subagentIndexRef.current = nextIndex;
    setSubagentIndex(nextIndex);
    if (!parentId || Object.keys(titles).length === 0) return;
    setSubagentDirectory((previous) => {
      const owners = { ...previous.owners };
      const mergedTitles = { ...previous.titles };
      for (const [childId, title] of Object.entries(titles)) {
        if (!childId) continue;
        owners[childId] = parentId;
        mergedTitles[childId] = title;
      }
      const next = { owners, titles: mergedTitles };
      subagentDirectoryRef.current = next;
      return next;
    });
  }, []);

  const handlePermissionDecision = useCallback((request, choice) => {
    if (!request?.request_id || !choice) return;
    setPermReqs((prev) => markPermissionSubmitting(prev, request.request_id, choice));
    connection.sendDecision(request.request_id, choice, request.session_id);
  }, []);

  const handleDesktopNotificationsChanged = useCallback((notifications) => {
    setHealth((previous) => {
      const next = {
        ...(previous || {}),
        notifications: {
          ...(previous?.notifications || {}),
          ...(notifications || {}),
        },
      };
      healthRef.current = next;
      return next;
    });
  }, []);

  // 暴露 aceDesktop_createNewSession 给 desktop 壳的托盘 "新建会话" 菜单调用。
  // 设计:openspec/changes/enhance-desktop-tray-menu。
  useEffect(() => {
    if (typeof window === 'undefined') return undefined;
    window.aceDesktop_createNewSession = () => {
      createDesktopTraySession();
    };
    return () => {
      if (window.aceDesktop_createNewSession) delete window.aceDesktop_createNewSession;
    };
  }, [createDesktopTraySession]);

  const shortcutNewSessionPending = useRef(false);
  useAppShortcuts(authState === 'ok' && !configRecoveryBlocking && !loginBlocking ? {
    search: () => setSearchOpen((open) => !open),
    console: () => { if (!consoleAvailable) return false; toggleConsoleDock(); },
    settings: () => { if (!showSettings) openSettingsSection('general'); },
    shortcuts: () => {
      openSettingsSection('shortcuts');
      requestAnimationFrame(() => document.querySelector('[data-shortcut-search]')?.focus());
    },
    toggleSidebar: toggleProjectSidebar,
    toggleRightPanel: () => { void toggleRightPanelFromChrome(); },
    previewPresentation: togglePreviewPresentation,
    forward: () => { if (navHistoryRef.current.forward.length) void goForwardActiveRef(); },
    back: () => { if (navHistoryRef.current.back.length) void goBackActiveRef(); },
    newSession: () => {
      if (shortcutNewSessionPending.current) return;
      shortcutNewSessionPending.current = true;
      void createDesktopTraySession().then((next) => {
        if (!next) return;
        requestAnimationFrame(() => {
          if (activeRefRef.current?.sessionId !== next.sessionId
              || !appShortcutContextAllows('focusInput', document.activeElement)) return;
          document.querySelector('[data-main-composer="true"] [contenteditable="true"]')?.focus();
        });
      }).finally(() => { shortcutNewSessionPending.current = false; });
    },
  } : {});

  const setSidebarPopupWidth = useCallback((width) => {
    setSingleLayout((prev) => width > 0 && prev.sidebarPopup !== width ? { ...prev, sidebarPopup: width } : prev);
  }, [setSingleLayout]);
  const setRightPanelPopupWidth = useCallback((width) => {
    setSingleLayout((prev) => width > 0 && prev.rightPanelPopup !== width ? { ...prev, rightPanelPopup: width } : prev);
  }, [setSingleLayout]);

  const setSidebarWidth = useStableCallback((nextWidth, shellWidth = 0) => {
    const sidePanelVisible = !sidePanelNavigationCollapsed;
    setSingleLayout((prev) => {
      const sidebar = normalizeSidebarWidth(nextWidth, {
        shellWidth,
        sidePanelWidth: prev.sidePanel,
        sidePanelVisible,
        previewPanelWidth: prev.previewPanel,
        previewPanelVisible,
      });
      return sidebar === prev.sidebar ? prev : { ...prev, sidebar };
    });
  });

  const setSidePanelWidth = useStableCallback((nextWidth, contentWidth = 0) => {
    setSingleLayout((prev) => {
      const sidePanel = normalizeSidePanelWidth(nextWidth, {
        contentWidth,
        previewPanelWidth: prev.previewPanel,
        previewPanelVisible,
        previewPanelMaximized: sidePanelMaximized,
      });
      return sidePanel === prev.sidePanel ? prev : { ...prev, sidePanel };
    });
  });

  const setPreviewPanelWidth = useStableCallback((nextWidth, contentWidth = 0) => {
    const sidePanelVisible = !sidePanelNavigationCollapsed;
    setSingleLayout((prev) => {
      const previewPanel = normalizePreviewPanelWidth(nextWidth, {
        contentWidth,
        sidePanelWidth: prev.sidePanel,
        sidePanelVisible,
        sidePanelCollapsed: sidePanelNavigationCollapsed,
      });
      if (previewPanel === prev.previewPanel && prev.previewPanelUserSized === true) {
        return prev;
      }
      return { ...prev, previewPanel, previewPanelUserSized: true };
    });
  });

  const setSummaryPanelWidth = useCallback((nextWidth) => {
    setSingleLayout((prev) => {
      const summaryPanel = normalizeSummaryPanelWidth(nextWidth);
      return summaryPanel === prev.summaryPanel ? prev : { ...prev, summaryPanel };
    });
  }, [setSingleLayout]);

  const startSidebarResize = useStableCallback((event) => {
    if (view !== 'single') return;
    if (event.button != null && event.button !== 0) return;
    if (sidebarResizeActiveRef.current) return;
    sidebarResizeActiveRef.current = true;
    event.preventDefault();
    const shellWidth = singleShellRef.current?.getBoundingClientRect().width || 0;
    const startX = event.clientX;
    const startWidth = singleLayout.sidebar;
    document.body.classList.add('ace-resizing');
    if (event.pointerId != null) event.currentTarget.setPointerCapture?.(event.pointerId);

    const onMove = (moveEvent) => {
      setSidebarWidth(startWidth + moveEvent.clientX - startX, shellWidth);
    };
    const onStop = () => {
      sidebarResizeActiveRef.current = false;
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

  const onSidebarHandleKeyDown = useStableCallback((event) => {
    if (view !== 'single') return;
    const step = event.shiftKey ? 32 : 12;
    if (event.key === 'ArrowLeft' || event.key === 'ArrowRight') {
      event.preventDefault();
      const delta = event.key === 'ArrowRight' ? step : -step;
      const shellWidth = singleShellRef.current?.getBoundingClientRect().width || 0;
      setSidebarWidth(singleLayout.sidebar + delta, shellWidth);
    }
  });

  const activeId = activeRef?.sessionId || activeRef?.id || '';
  // 共享会话页的顶栏标题:对方会话的标题,旁边是分享者。
  const activeSharedTaskTitle = activeRef?.peer
    ? { title: sharedTaskTitle(activeRef.peer), label: activeRef.peer.owner || '' }
    : null;
  const openLoopRun = useCallback((run) => {
    const sessionId = run?.session_id || '';
    if (!sessionId) return;
    resumeAndOpenSession({
      id: sessionId,
      sessionId,
      workspaceHash: run.workspace_hash || '',
      cwd: run.workspace_cwd || '',
      no_workspace: !run.workspace_hash,
      active: false,
    }, { forceResume: true });
  }, [resumeAndOpenSession]);
  const activeRefConsoleCwd = consoleCwdForContext({ activeRef, health });
  const preferredConsoleCwd = activeId ? activeRefConsoleCwd : (consoleCwd || activeRefConsoleCwd);
  const permissionOwnership = useMemo(() => ({
    owners: subagentDirectory.owners,
    titles: {
      ...subagentDirectory.titles,
      ...subagentIndex.titles,
    },
    parentId: subagentIndex.parentId,
  }), [subagentDirectory, subagentIndex]);
  const visiblePermissionEntries = useMemo(
    () => visiblePermissionRequests(permReqs, activeId, permissionOwnership)
      .map((entry) => ({
        ...entry,
        origin_label: permissionOriginLabel(entry, permissionOwnership),
      })),
    [activeId, permReqs, permissionOwnership],
  );
  const visiblePermissionUnresolved = hasUnresolvedPermission(visiblePermissionEntries);
  const pendingPermissionSessionIdsForSidebar = useMemo(
    () => pendingPermissionSessionIds(permReqs, activeId, permissionOwnership),
    [activeId, permReqs, permissionOwnership],
  );
  const pendingQuestionSessionIdsForSidebar = useMemo(
    () => pendingQuestionSessionIds(questionReqs, activeId, permissionOwnership),
    [questionReqs, activeId, permissionOwnership],
  );
  // Keep every hook above the authentication early returns.
  useAndroidPetActivity(pendingPermissionSessionIdsForSidebar.size > 0 || pendingQuestionSessionIdsForSidebar.size > 0);
  usePhoneApproval(permReqs, handlePermissionDecision);
  const visibleQuestionReq = useMemo(() => {
    if (visiblePermissionUnresolved) return null;
    const request = visibleQuestionRequest(questionReqs, activeId, permissionOwnership);
    return request
      ? {
          ...request,
          origin_label: questionOriginLabel(request, permissionOwnership),
        }
      : null;
  }, [visiblePermissionUnresolved, questionReqs, activeId, permissionOwnership]);
  if (authState === 'checking') {
    if (desktopModeRef.current === 'shell') {
      const desktopStartupStatus = desktopStartupProgress?.current || null;
      return (
        <>
          <div
            className="ace-desktop-startup-screen"
            data-desktop-startup-screen="true"
          >
            <InteractiveHomeLogo
              className="ace-desktop-startup-logo"
              enabled={false}
            />
            <div
              className="ace-desktop-startup-status"
              data-desktop-startup-status={desktopStartupStatus?.stage || 'daemon_connecting'}
            >
              <span className="ace-spinner ace-desktop-startup-spinner" />
              <span>{desktopStartupStatus?.message || t('desktop.startupConnecting')}</span>
            </div>
          </div>
          {resizeHandles}
          <DesktopContextMenu />
          <Toaster />
        </>
      );
    }
    return (
      <>
        <div className="h-full flex items-center justify-center text-fg-mute text-sm">
          <span className="ace-spinner mr-2" /> 连接 daemon…
        </div>
        {resizeHandles}
        <DesktopContextMenu />
        <Toaster />
      </>
    );
  }
  if (authState === 'need-token') {
    return (
      <>
        <TokenPrompt onSubmit={onSubmitToken} />
        {resizeHandles}
        <DesktopContextMenu />
        <Toaster />
      </>
    );
  }

  const sidebarCollapsed = view !== 'single'
    || ((projectSidebarCollapsed || responsiveSidebars.leftAutoCollapsed)
      && !guidedTourPreparing && !guidedTourRun);
  const sidebarPopup = responsiveSidebars.popup === 'left';
  const rightSidebarPopup = responsiveSidebars.popup === 'right';
  const sidebarPopupRange = popupWidthRange(responsiveSidebars.shellWidth, MIN_SIDEBAR_WIDTH);
  const renderedSidebarWidth = sidebarPopup
    ? clampPopupWidth(singleLayout.sidebarPopup ?? singleLayout.sidebar, sidebarPopupRange)
    : singleLayout.sidebar;

  const nativeSurfacesVisible = !showSettings
    && !loginBlocking
    && !showFeedback
    && !searchOpen
    && !updateDialogOpen
    && !desktopCloseDialogOpen
    && !configRecoveryBlocking
    && !guidedTourPreparing
    && !guidedTourRun
    && !sessionNavigationPending;
  const resolveVisibleQuestion = () => {
    if (!visibleQuestionReq?.request_id) return;
    setQuestionReqs((prev) => closePendingQuestionRequest(prev, visibleQuestionReq, {
      ownerSessionId: visibleQuestionReq.owner_session_id || '',
    }));
  };
  const autoFocusChatOnDesktopWindowFocus = shouldAutoFocusDesktopComposer({
    desktopMode: desktopModeRef.current,
    chatVisible: view === 'single' && !activeRef?.loop && !activeRef?.expertComponents && !activeRef?.plugins && !activeRef?.peer,
    blockingSurfaceOpen: showSettings || showFeedback || searchOpen || updateDialogOpen
      || loginBlocking
      || desktopCloseDialogOpen || configRecoveryBlocking
      || !!visibleQuestionReq || guidedTourPreparing || guidedTourRun,
  });
  const conversationFindEnabled = canOpenConversationFind({
    view,
    activeSessionId: activeId,
    loop: !!activeRef?.loop,
    showSettings: showSettings || showFeedback,
    searchOpen,
    updateDialogOpen: updateDialogOpen || desktopCloseDialogOpen || configRecoveryBlocking || loginBlocking,
    permissionOpen: false,
    questionOpen: !!visibleQuestionReq,
    guidedTourPreparing,
    guidedTourRun,
  });

  // 新建任务首页正在显示:主题壁纸或自定义背景只铺在这一页。
  const homePageVisible = view === 'single' && !activeId && !activeRef?.loop && !activeRef?.expertComponents
    && !activeRef?.plugins && !activeRef?.peer && !showSettings && !showFeedback;
  // 主题自带的首页动画跟着主题壁纸走:用户换了自己的背景就不画;画的时候首页不再画天气。
  const homeSceneOn = !homeBackgroundImage && !!themeScene;
  const homeSceneVisible = homePageVisible && homeSceneOn;

  return (
    <DesktopAccountContext.Provider value={desktopAccount}>
    <SlashCommandsProvider workspaceHash={commandWorkspaceHash}>
    <SubagentAvatarStyleProvider value={subagentAvatarStyle}>
    <WeatherPlacementProvider value={weatherPlacement}>
    <HomeSceneProvider value={homeSceneOn}>
    <div
      className={[
        'ace-app-shell h-full w-full flex flex-col text-fg font-sans bg-bg',
      ].join(' ')}
      data-home-wallpaper={homePageVisible && !homeBackgroundImage ? 'true' : undefined}
      data-home-background={homePageVisible && homeBackgroundImage ? 'custom' : undefined}
      style={{
        '--ace-home-sidebar-width': sidebarCollapsed ? '0px' : `${singleLayout.sidebar || 0}px`,
        ...(homeBackgroundImage ? { '--ace-home-custom-background-image': homeBackgroundImage } : {}),
      }}
    >
      <HomeThemeScene scene={themeScene} visible={homeSceneVisible} />
      <SharingHost />
      <TopBar
        windowState={windowState}
        sessionTitleRef={setSessionTitleTarget}
        sessionActionsRef={setSessionActionsTarget}
        onOpenSearch={() => setSearchOpen(true)}
        onToggleConsole={toggleConsoleDock}
        consoleAvailable={consoleAvailable}
        consoleOpen={consoleDock.open}
        rightPanelCollapsed={!rightSidebarPopup && (responsiveSidebars.rightAutoCollapsed || rightPanelHidden(rightPanelPrefs, previewPanelVisible))}
        onToggleRightPanel={toggleRightPanelFromChrome}
        sidebarCollapsed={sidebarCollapsed && !sidebarPopup}
        sidebarWidth={sidebarPopup ? 0 : singleLayout.sidebar}
        onToggleSidebar={toggleProjectSidebar}
        onGoBack={goBackActiveRef}
        onGoForward={goForwardActiveRef}
        canGoBack={navHistory.back.length > 0}
        canGoForward={navHistory.forward.length > 0}
        themeSoundStyle={themeSoundStyle}
        themeSoundsOn={themeSounds}
        onToggleThemeSounds={() => {
          const next = !themeSounds;
          // The sound module still reads "muted" until the next render.
          if (next) playThemeSound('toggle', { force: true });
          changeAppearance({ themeSounds: next });
        }}
      />
      <div
        ref={singleShellRef}
        className={[
          'flex-1 flex overflow-hidden relative min-h-0 ace-single-shell',
          activeRef?.expertComponents ? 'ace-expert-components-shell' : '',
        ].filter(Boolean).join(' ')}
      >
        <ResponsiveSidebar side="left" popup={sidebarPopup}
          hidden={sidebarCollapsed && !sidebarPopup}
          onResize={setSidebarPopupWidth} resizeRange={sidebarPopupRange}
          style={{ width: renderedSidebarWidth }}>
        <Sidebar
          activeId={activeId}
          activeRef={activeRef}
          onSelect={openSessionRef}
          onBeforeNavigate={requestPreviewLeave}
          onSessionLoadStateChange={setSidebarSessionLoadState}
          sessionLoadResetSequence={sidebarSessionLoadResetSequence}
          collapsed={sidebarCollapsed && !sidebarPopup}
          width={renderedSidebarWidth}
          onOpenHome={openHomeForWorkspace}
          onNewTask={() => openHomeForWorkspace(null, { composerFeedback: true })}
          onNewLoop={openLoopPage}
          appVersion={health?.version || ''}
          workspaceActivationRequest={workspaceActivationRequest}
          workspaceEditRequest={workspaceEditRequest}
          onOpenSettingsSection={openSettingsSection}
          office={office}
          onOpenFeedback={() => setShowFeedback(true)}
          onOpenExpertComponents={openExpertComponents}
          onOpenPlugins={openPluginsPage}
          onOpenSharedTask={openSharedTaskPage}
          onSharedTaskRemoved={leaveRemovedSharedTask}
          onOpenSearch={() => setSearchOpen(true)}
          onAbout={showAboutAceCode}
          onCheckUpdates={checkForUpdates}
          onExit={exitAceCode}
          updateChecking={updateChecking}
          updateStatus={updateStatus}
          updateStarting={updateStarting}
          updateFailed={updateFailed}
          updateRunning={updateJobIsActive(updateJob)}
          updateReady={updateJob?.state === 'succeeded' && !!updateJob?.restart_required}
          updateProgress={updateJobProgress(updateJob)}
          onStartUpdate={openUpdateDialog}
          pendingPermissionSessionIds={pendingPermissionSessionIdsForSidebar}
          pendingQuestionSessionIds={pendingQuestionSessionIdsForSidebar}
          showSessionTime={sidebarSessionTime}
        />
        </ResponsiveSidebar>
        {view === 'single' && !sidebarCollapsed && (
          <div
            role="separator"
            aria-label="调整左侧栏宽度"
            aria-orientation="vertical"
            tabIndex={0}
            className="ace-resize-handle ace-resize-handle-left"
            onPointerDown={startSidebarResize}
            onMouseDown={startSidebarResize}
            onKeyDown={onSidebarHandleKeyDown}
            title="拖动调整左侧栏宽度"
          />
        )}
        <div
          className={[
            'ace-main-content flex-1 flex flex-col overflow-hidden transition-all duration-200 bg-surface',
            'opacity-100 scale-100',
          ].join(' ')}
        >
          <div className="relative flex-1 flex overflow-hidden min-h-0">
            {restoringLastSession ? (
              <SessionContentLoading
                phase="loading"
                label={t('sessionNavigation.opening')}
                onCancel={cancelLastSessionRestore}
              />
            ) : view === 'single' && (
              <ChatView
                titleTarget={sessionTitleTarget}
                actionsTarget={sessionActionsTarget}
                auxiliaryTitle={activeSharedTaskTitle}
                sessionRef={activeRef}
                homeLogoEffectEnabled={homeLogoEffectEnabled}
                homeCorner={seasonalThemeChoice
                  ? <SeasonalThemeChoice onRestore={restorePreviousTheme} onKeep={keepSeasonalTheme} />
                  : null}
                homeTitleNoWorkspace={homeTitleNoWorkspace}
                homeTitleWorkspace={homeTitleWorkspace}
                homeIconUrl={homeAppearanceImages.urls.icon}
                homeIconHidden={homeIconHidden}
                homeIconSize={homeIconSize}
                homeIconShape={homeIconShape}
                homeIntentSuggestions={homeIntentState.suggestions}
                onHomeIntentPrompt={selectHomeIntentPrompt}
                homeComposerDrafts={homeComposerDrafts}
                onHomeComposerDraftLoad={loadHomeComposerDraft}
                homeComposerAttentionRequest={homeComposerAttentionRequest}
                onHomeComposerDraftChange={updateHomeComposerDraft}
                onHomeComposerDraftAccepted={acceptHomeComposerDraft}
                onHomeComposerDraftPatch={patchHomeComposerDraft}
                modelProfileRevision={modelProfileRevision}
                settingsOpen={showSettings}
                onSessionPromoted={promoteSessionRef}
                onRegisterPreviewLeaveGuard={registerPreviewLeaveGuard}
                onSessionExpertChanged={replaceActiveSessionExpert}
                onHomeWorkspaceChange={replaceHomeWorkspace}
                onCommandWorkspaceChange={setCommandWorkspaceHash}
                onConsoleCwdChange={setConsoleCwd}
                onFindInConversation={openConversationFind}
                onOpenModelSettings={() => openSettingsSection('models')}
                health={health}
                autoFocusOnDesktopWindowFocus={autoFocusChatOnDesktopWindowFocus}
                showSidePanel
                responsiveSidebars={responsiveSidebars}
                rightPanelPopupWidth={singleLayout.rightPanelPopup}
                onRightPanelPopupResize={setRightPanelPopupWidth}
                sidePanelWidth={singleLayout.sidePanel}
                onSidePanelResize={setSidePanelWidth}
                previewPanelWidth={singleLayout.previewPanel}
                previewPanelAutoFit={!previewPanelUserSized}
                onPreviewPanelResize={setPreviewPanelWidth}
                summaryPanelWidth={singleLayout.summaryPanel}
                summaryPanelOpen={responsiveSidebars.summaryPanelOpen}
                onToggleSummaryPanel={responsiveSidebars.toggleSummaryPanel}
                onSummaryPanelResize={setSummaryPanelWidth}
                onEditWorkspace={requestWorkspaceEdit}
                onPreviewPanelVisibleChange={setPreviewPanelVisible}
                onPreviewListReservedChange={setPreviewListReserved}
                sidePanelCollapsed={rightSidebarPopup ? false : sidePanelCollapsed}
                sidePanelListCollapsed={sidePanelListCollapsed}
                panelWindow={panelWindow}
                onToggleSidePanel={toggleSidePanel}
                onRegisterRightPanelOpener={registerRightPanelOpener}
                onExpandRightPanel={expandRightPanelKeepingList}
                onRevealPreviewPanel={revealPreviewPanel}
                onToggleSidePanelList={toggleSidePanelList}
                onRevealSidePanelList={revealSidePanelList}
                sidePanelMaximized={sidePanelMaximized}
                onToggleSidePanelMaximized={toggleSidePanelMaximized}
                previewPresenting={previewPresenting}
                onTogglePreviewPresentation={togglePreviewPresentation}
                showAceCodeAvatar={showAceCodeAvatar}
                showSessionTime={sidebarSessionTime}
                messageAutoCollapse={messageAutoCollapse}
                followUpPrompts={followUpPrompts}
                busySendMode={busySendMode}
                nextStepBox={nextStepBox}
                showThinking={showThinking}
                confirmMessageEdit={confirmMessageEdit}
                onConfirmMessageEditChange={changeConfirmMessageEdit}
                sideChatRetention={sideChatRetention}
                permissionRequests={visiblePermissionEntries}
                onPermissionDecision={handlePermissionDecision}
                questionRequest={visibleQuestionReq}
                onQuestionResolve={resolveVisibleQuestion}
                onSubagentTasksChange={handleSubagentTasksChange}
                recentExpertIds={recentExpertIds}
                onRememberExpert={rememberRecentExpert}
                onInitialDraftConsumed={consumeInitialDraftText}
                nativeSurfacesVisible={nativeSurfacesVisible}
              >
                {activeRef?.peer ? (
                  <RemoteSessionView
                    key={sharedTaskViewKey(activeRef)}
                    api={api}
                    peer={activeRef.peer}
                    messageAutoCollapse={messageAutoCollapse}
                  />
                ) : activeRef?.loop ? (
                  <LoopPage onOpenSession={openLoopRun} onSmartAdd={startScheduledTaskCreation} />
                ) : activeRef?.plugins ? (
                  <PluginsPage onCreateWithChat={startPluginCreation} />
                ) : activeRef?.expertComponents ? (
                  <ExpertComponentsPage
                    workspaceHash={activeRef?.workspaceHash || ''}
                    recentExpertIds={recentExpertIds}
                    onRememberExpert={rememberRecentExpert}
                    onDispatchToNewTask={dispatchExpertToNewTask}
                    onStartConversationalCreation={startConversationalExpertCreation}
                  />
                ) : null}
              </ChatView>
            )}
            <SessionContentLoading
              phase={activeRef?.resumePending ? '' : (sidebarSessionLoadState?.phase || '')}
              title={sidebarSessionLoadState?.title || ''}
              anchorSelector="[data-session-content-loading-anchor='true']"
            />
          </div>
          {consoleAvailable && consoleDockMounted && (
            <Suspense fallback={null}>
              <ConsoleDock
                owner={workbenchOwner}
                open={consoleDock.open}
                height={consoleDock.height}
                onHeightChange={setConsoleDockHeight}
                onToggle={setConsoleDockOpen}
                consoleInfo={health?.console}
                preferredCwd={preferredConsoleCwd}
              />
            </Suspense>
          )}
        </div>
        {showFeedback && <FeedbackForm onClose={() => setShowFeedback(false)} />}
        {showSettings && (
          <SettingsPage
            office={office}
            onClose={() => setShowSettings(false)}
            onCheckUpdates={() => {
              setShowSettings(false);
              void checkForUpdates();
            }}
            onCreatePluginWithChat={startPluginCreation}
            initialNavKey={settingsNavKey}
            navigationRequest={settingsNavRequest}
            initialSearch={settingsSearchSeed}
            health={health}
            activeSessionId={activeId}
            activeWorkspaceHash={commandWorkspaceHash}
            onModelProfileUpdated={() => setModelProfileRevision((value) => value + 1)}
            onDesktopNotificationsChanged={handleDesktopNotificationsChanged}
            onReplayGuidedTour={desktopGuidedTourModeEligible(desktopModeRef.current)
              ? replayGuidedTour
              : undefined}
            fontSize={fontSize}
            onThemeChange={(nextTheme) => changeAppearance({ theme: nextTheme })}
            onColorThemeChange={(nextColorTheme) => (
              // 在设置里自己选了主题,就不用再问要不要还原。
              keepSeasonalTheme(),
              themeDownloads.controller.select(nextColorTheme)
            )}
            themeDownloads={themeDownloads}
            onCreateAiTheme={startAiThemeCreation}
            onFontSizeChange={(nextFontSize) => changeAppearance({ fontSize: nextFontSize })}
            sidebarSessionTime={sidebarSessionTime}
            onSidebarSessionTimeChange={(next) => changeAppearance({ sidebarSessionTime: next })}
            messageAutoCollapse={messageAutoCollapse}
            onMessageAutoCollapseChange={(next) => changeAppearance({ messageAutoCollapse: next })}
            subagentAvatarStyle={subagentAvatarStyle}
            onSubagentAvatarStyleChange={(next) => changeAppearance({ subagentAvatarStyle: next })}
            followUpPrompts={followUpPrompts}
            onFollowUpPromptsChange={(next) => changeAppearance({ followUpPrompts: next })}
            homeIntentPrompts={homeIntentPrompts}
            onHomeIntentPromptsChange={(next) => changeAppearance({ homeIntentPrompts: next })}
            newSessionLastModel={newSessionLastModel}
            onNewSessionLastModelChange={(next) => changeAppearance({ newSessionLastModel: next })}
            busySendMode={busySendMode}
            onBusySendModeChange={(next) => changeAppearance({ busySendMode: next })}
            nextStepBox={nextStepBox}
            onNextStepBoxChange={(next) => changeAppearance({ nextStepBox: next })}
            showThinking={showThinking}
            onShowThinkingChange={(next) => changeAppearance({ showThinking: next })}
            confirmMessageEdit={confirmMessageEdit}
            onConfirmMessageEditChange={changeConfirmMessageEdit}
            sideChatRetention={sideChatRetention}
            onSideChatRetentionChange={(next) => changeAppearance({ sideChatRetention: next })}
            onThemeVariantChange={(next) => changeAppearance({ themeVariant: next })}
            onThemeEffectsChange={(next) => changeAppearance({ themeEffects: next })}
            weatherPlacement={weatherPlacement}
            onWeatherPlacementChange={(next) => changeAppearance({ weatherPlacement: next })}
            homeTitleNoWorkspace={homeTitleNoWorkspace}
            homeTitleWorkspace={homeTitleWorkspace}
            onHomeTitlesChange={changeAppearance}
            homeIconHidden={homeIconHidden}
            onHomeIconHiddenChange={(next) => changeAppearance({ homeIconHidden: next })}
            homeIconSize={homeIconSize}
            homeIconShape={homeIconShape}
            onHomeIconStyleChange={changeAppearance}
            homeAppearanceImages={homeAppearanceImages}
          />
        )}
        <ThemeDownloadFailureDialog failure={themeDownloads.failure} onClose={() => themeDownloads.controller.dismissFailure()} />
        <PathPickerHost />
        <SearchPalette
          open={searchOpen}
          onClose={() => setSearchOpen(false)}
          currentWorkspaceHash={activeRef?.workspaceHash || ''}
          onSelectSession={handleSelectSession}
          onSelectWorkspace={handleSelectWorkspace}
          onSelectSetting={handleSelectSetting}
        />
      </div>
      {resizeHandles}
      <GlobalFindOverlay
        enabled={conversationFindEnabled}
        openRequest={conversationFindRequest}
        scopeKey={activeId}
      />
      <DesktopContextMenu />
      <WorkspaceCleanupNotice enabled={authState === 'ok' && !!health && !configRecoveryBlocking} />
      <ProxyAuthDialog enabled={authState === 'ok' && !configRecoveryBlocking} />
      <ConfigRecoveryDialog
        open={configRecoveryDialogOpen}
        notice={configRecoveryNotice}
        busy={configRecoveryAckBusy}
        onAcknowledge={acknowledgeConfigRecovery}
      />
      <UpdateDialog
        open={updateDialogOpen && !configRecoveryBlocking}
        updateStatus={updateStatus}
        job={updateJob}
        starting={updateStarting}
        startingRollback={updateStartingRollback}
        cancelling={updateCancelling}
        restarting={updateRestarting}
        restartAvailable={desktopUpdateRestartAvailable()}
        onConfirm={startUpdate}
        onCancel={cancelUpdate}
        onRetry={startUpdate}
        onRollback={startRollback}
        onRestart={restartAfterUpdate}
        onClose={() => setUpdateDialogOpen(false)}
      />
      <DesktopCloseDialog
        open={desktopCloseDialogOpen}
        remember={rememberDesktopCloseChoice}
        busy={desktopCloseBusy}
        trayAvailable={desktopTrayAvailable}
        onRememberChange={setRememberDesktopCloseChoice}
        onMinimizeToTray={() => chooseDesktopCloseAction(
          DESKTOP_CLOSE_BEHAVIORS.MINIMIZE_TO_TRAY,
        )}
        onExit={() => chooseDesktopCloseAction(DESKTOP_CLOSE_BEHAVIORS.EXIT)}
        onClose={() => {
          if (desktopCloseBusy) return;
          setDesktopCloseDialogOpen(false);
          setRememberDesktopCloseChoice(false);
        }}
      />
      {guidedTourMounted && (
        <Suspense fallback={null}>
          <DesktopGuidedTour
            run={guidedTourRun && !guidedTourBlocked}
            hasModel={guidedTourState.hasModel}
            onDismiss={dismissGuidedTour}
            onAbort={abortGuidedTour}
          />
        </Suspense>
      )}
      <SessionNavigationMask
        open={sessionNavigationPending}
        onCancel={cancelSessionNavigation}
      />
      <PluginEffectsLayer />
      {loginBlocking && (
        <DesktopLoginDialog account={desktopAccount} onConfigureModels={() => openSettingsSection('models')} />
      )}
      <Toaster />
    </div>
    </HomeSceneProvider>
    </WeatherPlacementProvider>
    </SubagentAvatarStyleProvider>
    </SlashCommandsProvider>
    </DesktopAccountContext.Provider>
  );
}
