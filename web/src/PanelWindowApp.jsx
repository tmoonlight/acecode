// 面板窗口的根页面:右侧详情面板被「拉出」成独立系统窗口后,新窗口里跑的就是它。
//
// 它不是主界面的一个模式,而是另一个很小的外壳:没有顶栏、侧栏、设置、通知这些只该有
// 一份的东西,只挂一个 ChatView(对话区不显示,面板占满窗口)。显示哪个会话、开着哪些页签
// 都跟着主窗口走,见 lib/panelWindow.js 与 docs/web-chat/panel-window.md。

import { useEffect, useMemo, useRef, useState } from 'react';
import { useTranslation } from 'react-i18next';
import { ChatView } from './components/ChatView.jsx';
import { DesktopContextMenu } from './components/DesktopContextMenu.jsx';
import { SubagentAvatarStyleProvider } from './components/GeometricAvatar.jsx';
import { SlashCommandsProvider } from './components/SlashCommandsContext.jsx';
import { Toaster, toast } from './components/Toast.jsx';
import { api } from './lib/api.js';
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
  const [view, setView] = useState(null);
  const [health, setHealth] = useState(null);
  const [listWidth, setListWidth] = useState(DEFAULT_LIST_WIDTH);
  const [listCollapsed, setListCollapsed] = useState(false);
  const clientRef = useRef(null);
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
      onWelcome: (welcome) => {
        // 远程访问时接口要带令牌;新页面没有主页面的 sessionStorage,由主窗口交过来。
        if (welcome.token) setToken(welcome.token);
        applyAppearance(welcome.appearance);
        setWelcomed(true);
      },
      onView: setView,
      onAppearance: applyAppearance,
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

  const panelWindow = useMemo(() => ({
    role: 'panel',
    available: false,
    attached: true,
    dock: () => clientRef.current?.dock(),
    sendIntent: (name, args) => clientRef.current?.sendIntent(name, args) ?? false,
  }), []);
  const resizeList = useStableCallback((next) => {
    const width = typeof next === 'function' ? next(listWidth) : next;
    if (Number.isFinite(width)) setListWidth(Math.min(MAX_LIST_WIDTH, Math.max(MIN_LIST_WIDTH, Math.round(width))));
  });
  const toggleList = useStableCallback(() => setListCollapsed((collapsed) => !collapsed));
  const revealList = useStableCallback(() => setListCollapsed(false));

  return (
    <SlashCommandsProvider workspaceHash={view?.workspaceHash || ''}>
      <SubagentAvatarStyleProvider value={appearance.subagentAvatarStyle}>
        <div className="ace-app-shell ace-panel-window-shell h-full w-full flex flex-col text-fg font-sans bg-bg">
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
            <div className="ace-panel-window-placeholder">
              {ready ? '在主窗口打开一个会话' : (<><span className="ace-spinner mr-2" />正在连接主窗口…</>)}
            </div>
          )}
        </div>
        <DesktopContextMenu />
        <Toaster />
      </SubagentAvatarStyleProvider>
    </SlashCommandsProvider>
  );
}
