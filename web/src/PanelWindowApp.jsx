// 面板窗口的根页面:右侧详情面板被「拉出」成独立系统窗口后,新窗口里跑的就是它。
//
// 它不是主界面的一个模式,而是另一个很小的外壳:没有顶栏、侧栏、设置、通知这些只该有
// 一份的东西,只挂一个 ChatView(对话区不显示,面板占满窗口)。显示哪个会话、开着哪些页签
// 都跟着主窗口走,见 lib/panelWindow.js 与 docs/web-chat/panel-window.md。
// 桌面壳把窗口建成没有系统标题栏时,页签栏兼作标题条,右上角的窗口按钮由这个外壳画
// (components/PanelWindowChrome.jsx)。
// 桌面壳支持时内嵌浏览器页签也跟过来(lib/panelAgentBrowserBridge.js 在入口处装好转发)。

import { useEffect, useMemo, useRef, useState } from 'react';
import { useTranslation } from 'react-i18next';
import { ChatView } from './components/ChatView.jsx';
import { DesktopContextMenu } from './components/DesktopContextMenu.jsx';
import {
  PanelWindowControls,
  PanelWindowResizeHandles,
  PanelWindowTitleStrip,
  usePanelWindowChrome,
} from './components/PanelWindowChrome.jsx';
import { SubagentAvatarStyleProvider } from './components/GeometricAvatar.jsx';
import { SlashCommandsProvider } from './components/SlashCommandsContext.jsx';
import { Toaster, toast } from './components/Toast.jsx';
import { api } from './lib/api.js';
import { hasNativeAgentBrowser } from './lib/agentBrowser.js';
import {
  installAgentBrowserPageListener,
  reconcileAgentBrowserPageStore,
} from './lib/agentBrowserPages.js';
import { NATIVE_SURFACE_RECLAIM_EVENT } from './lib/agentBrowserSurfaceCoordinator.js';
import { initialAppearancePreferences } from './lib/appearancePreferences.js';
import { setToken } from './lib/auth.js';
import {
  PANEL_WINDOW_CLOSING_EVENT,
  closePanelWindow,
  createPanelWindowClient,
  focusPanelWindow,
  newPanelWindowId,
  openPanelWindowChannel,
  panelWindowDocumentTitle,
  writePanelWindowSize,
} from './lib/panelWindow.js';
import { sessionWorkbench } from './lib/sessionWorkbench.js';
import { useStableCallback } from './lib/useStableCallback.js';
import { createWorkbenchReplica } from './lib/workbenchReplica.js';
import { useTheme } from './theme.jsx';
import './styles/panel-window.css';

const DEFAULT_LIST_WIDTH = 280;
const MIN_LIST_WIDTH = 180;
const MAX_LIST_WIDTH = 520;

export function PanelWindowApp({ hostId }) {
  useTranslation();
  const theme = useTheme();
  const themeRef = useRef(theme);
  themeRef.current = theme;
  const [appearance, setAppearance] = useState(() => initialAppearancePreferences());
  const [status, setStatus] = useState('connecting');
  const [welcomed, setWelcomed] = useState(false);
  // 浏览器页签在这个窗口里(主窗口接上时商定)。
  const [browser, setBrowser] = useState(false);
  const [view, setView] = useState(null);
  const [health, setHealth] = useState(null);
  const [listWidth, setListWidth] = useState(DEFAULT_LIST_WIDTH);
  const [listCollapsed, setListCollapsed] = useState(false);
  const windowChrome = usePanelWindowChrome();
  const clientRef = useRef(null);
  const intentHandlerRef = useRef(null);
  // 一次页面加载只有一个编号:组件被重新挂载时主窗口认得出还是这个窗口,不会把它当成
  // 多出来的第二个面板窗口关掉。
  const panelIdRef = useRef('');
  if (!panelIdRef.current) panelIdRef.current = newPanelWindowId();

  // 主窗口换了主题 / 字号,这里跟着换;只改本窗口的显示,不往 daemon 里存(那是主窗口的事)。
  const applyAppearance = useStableCallback((next) => {
    if (!next) return;
    const current = themeRef.current;
    if (next.theme) current.set?.(next.theme);
    if (next.colorTheme) current.setColorTheme?.(next.colorTheme);
    if (next.themeVariant !== undefined) current.setThemeVariant?.(next.themeVariant);
    if (next.themeEffects !== undefined) current.setThemeEffects?.(next.themeEffects);
    if (next.codeTheme) current.setCodeTheme?.(next.codeTheme);
    setAppearance((previous) => ({ ...previous, ...next }));
  });

  useEffect(() => {
    document.documentElement.setAttribute('data-font-size', appearance.fontSize || 'medium');
  }, [appearance.fontSize]);

  const ready = welcomed && status === 'attached' && health;
  const showingSession = Boolean(ready && view);
  // 显示会话时标题由 ChatView 按会话标题设置;连接中、主窗口没开会话时只有前半段。
  useEffect(() => {
    if (!showingSession) document.title = panelWindowDocumentTitle('');
  }, [showingSession]);

  useEffect(() => {
    const channel = openPanelWindowChannel();
    const panelId = panelIdRef.current;
    let client = null;
    const replica = createWorkbenchReplica({
      store: sessionWorkbench,
      writer: `panel-${panelId}`,
      role: 'panel',
      send: (batch) => client?.sendBatch(batch),
    });
    client = createPanelWindowClient({
      hostId,
      panelId,
      channel,
      replica,
      closeWindow: () => closePanelWindow(window),
      focusWindow: () => focusPanelWindow(window),
      browserCapable: hasNativeAgentBrowser(),
      onWelcome: (welcome) => {
        // 远程访问时接口要带令牌;新页面没有主页面的 sessionStorage,由主窗口交过来。
        if (welcome.token) setToken(welcome.token);
        applyAppearance(welcome.appearance);
        setBrowser(welcome.browser);
        setWelcomed(true);
        // 重新接上(主窗口刷新、断线重连)时主窗口可能已经把浏览器视图要回去了:这里的
        // 浏览器页签把位置再报一次,视图回到这个窗口。
        if (welcome.browser) window.dispatchEvent(new Event(NATIVE_SURFACE_RECLAIM_EVENT));
      },
      onView: setView,
      onAppearance: applyAppearance,
      onIntent: (name, args) => intentHandlerRef.current?.(name, args),
      onChange: setStatus,
    });
    clientRef.current = client;
    client.start();
    const onLeave = () => client.leave();
    window.addEventListener('pagehide', onLeave);
    window.addEventListener(PANEL_WINDOW_CLOSING_EVENT, onLeave);
    return () => {
      window.removeEventListener('pagehide', onLeave);
      window.removeEventListener(PANEL_WINDOW_CLOSING_EVENT, onLeave);
      clientRef.current = null;
      client.stop();
      replica.dispose();
      channel.close();
    };
  }, [applyAppearance, hostId]);

  // 浏览器页面归属登记表:与主窗口一样镜像原生状态事件(桌面壳也发到面板窗口),
  // 页签的标题、批注编辑找页面都靠它。
  useEffect(() => {
    if (!hasNativeAgentBrowser()) return undefined;
    const dispose = installAgentBrowserPageListener();
    void reconcileAgentBrowserPageStore();
    return dispose;
  }, []);

  useEffect(() => {
    if (!welcomed) return undefined;
    let cancelled = false;
    api.health().then((next) => {
      if (!cancelled) setHealth(next);
    }).catch((error) => {
      if (!cancelled) toast({ kind: 'err', text: '连接 daemon 失败:' + (error?.message || '') });
    });
    return () => { cancelled = true; };
  }, [welcomed]);

  // 记住窗口大小,下次拉出时照这个大小开。
  useEffect(() => {
    let timer = 0;
    const remember = () => {
      window.clearTimeout(timer);
      timer = window.setTimeout(() => {
        writePanelWindowSize({ width: window.innerWidth, height: window.innerHeight });
      }, 400);
    };
    window.addEventListener('resize', remember);
    return () => {
      window.clearTimeout(timer);
      window.removeEventListener('resize', remember);
    };
  }, []);

  const dockPanel = useStableCallback(() => clientRef.current?.dock());
  const panelWindow = useMemo(() => ({
    role: 'panel',
    available: false,
    attached: true,
    browser,
    // 自己画标题条时页签栏兼作标题条(没有时为 null,窗口还带着系统标题栏)。
    chrome: windowChrome.chrome,
    dock: dockPanel,
    sendIntent: (name, args) => clientRef.current?.sendIntent(name, args) ?? false,
    requestIntent: (name, args) => (
      clientRef.current?.requestIntent(name, args) ?? Promise.resolve({ ok: false, error: '没有连上主窗口' })
    ),
    // 主窗口要在这里做的动作(编辑这边浏览器页签里的批注)由谁来接(ChatView 登记)。
    setIntentHandler: (handler) => {
      intentHandlerRef.current = handler;
      return () => {
        if (intentHandlerRef.current === handler) intentHandlerRef.current = null;
      };
    },
  }), [browser, dockPanel, windowChrome.chrome]);
  const resizeList = useStableCallback((next) => {
    const width = typeof next === 'function' ? next(listWidth) : next;
    if (Number.isFinite(width)) setListWidth(Math.min(MAX_LIST_WIDTH, Math.max(MIN_LIST_WIDTH, Math.round(width))));
  });
  const toggleList = useStableCallback(() => setListCollapsed((collapsed) => !collapsed));
  const revealList = useStableCallback(() => setListCollapsed(false));

  return (
    <SlashCommandsProvider workspaceHash={view?.workspaceHash || ''}>
      <SubagentAvatarStyleProvider value={appearance.subagentAvatarStyle}>
        <div
          className="ace-app-shell ace-panel-window-shell h-full w-full flex flex-col text-fg font-sans bg-bg"
          data-window-chrome={windowChrome.platform || undefined}
          data-window-fullscreen={windowChrome.state.fullscreen ? 'true' : undefined}
          data-window-maximized={windowChrome.state.maximized ? 'true' : undefined}
        >
          {showingSession ? (
            <ChatView
              sessionRef={view}
              health={health}
              panelWindow={panelWindow}
              showSidePanel
              sidePanelWidth={listWidth}
              onSidePanelResize={resizeList}
              sidePanelListCollapsed={listCollapsed}
              onToggleSidePanelList={toggleList}
              onRevealSidePanelList={revealList}
              messageAutoCollapse={appearance.messageAutoCollapse !== false}
              followUpPrompts={false}
            />
          ) : (
            <>
              <PanelWindowTitleStrip chrome={windowChrome.chrome} />
              <div className="ace-panel-window-placeholder">
                {ready ? '在主窗口打开一个会话' : (<><span className="ace-spinner mr-2" />正在连接主窗口…</>)}
              </div>
            </>
          )}
          <PanelWindowControls platform={windowChrome.platform} state={windowChrome.state} onDock={dockPanel} />
          <PanelWindowResizeHandles platform={windowChrome.platform} state={windowChrome.state} />
        </div>
        <DesktopContextMenu />
        <Toaster />
      </SubagentAvatarStyleProvider>
    </SlashCommandsProvider>
  );
}
