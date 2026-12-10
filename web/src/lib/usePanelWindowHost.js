import { useEffect, useMemo, useRef, useState } from 'react';
import { hasNativeAgentBrowser } from './agentBrowser.js';
import { getToken } from './auth.js';
import { desktopUiMode } from './desktopShellMode.js';
import {
  PANEL_WINDOW_CLOSED_EVENT,
  canOpenPanelWindow,
  createPanelWindowHost,
  ensurePanelWindowHostId,
  newPanelWindowId,
  openPanelWindowChannel,
  panelWindowFeatures,
  panelWindowOwnsPanel,
  panelWindowTarget,
  panelWindowUrl,
  panelWindowView,
  readPanelWindowSize,
} from './panelWindow.js';
import { sessionWorkbench } from './sessionWorkbench.js';
import { createWorkbenchReplica } from './workbenchReplica.js';

// 主窗口一侧:管着「详情面板有没有被拉出成独立窗口」。
// activeRef:主窗口当前页面;appearance:当前外观(主题、字号…),面板窗口跟着它变。
export function usePanelWindowHost({ activeRef, appearance, onOpenFailed }) {
  const available = useMemo(() => canOpenPanelWindow(), []);
  const [status, setStatus] = useState('docked');
  // 浏览器页签此刻在不在面板窗口里(接上时商定,见 lib/panelWindow.js)。
  const [browser, setBrowser] = useState(false);
  const hostRef = useRef(null);
  const intentHandlerRef = useRef(null);
  const latest = useRef(null);
  latest.current = { appearance, onOpenFailed };

  useEffect(() => {
    if (!available) return undefined;
    const hostId = ensurePanelWindowHostId();
    const channel = openPanelWindowChannel();
    let host = null;
    const replica = createWorkbenchReplica({
      store: sessionWorkbench,
      writer: `host-${newPanelWindowId()}`,
      role: 'host',
      send: (batch) => host?.sendBatch(batch),
    });
    host = createPanelWindowHost({
      hostId,
      channel,
      replica,
      openWindow: (size, position) => {
        const url = panelWindowUrl({
          origin: window.location.origin,
          pathname: window.location.pathname,
          hostId,
          compat: desktopUiMode() !== 'browser',
        });
        if (!url) return false;
        // 桌面壳自己接手建窗口,这里拿不到窗口对象;之后只等新页面在通道上报到。
        window.open(url, panelWindowTarget(hostId), panelWindowFeatures(size, position));
        return true;
      },
      getToken,
      getAppearance: () => latest.current.appearance || null,
      browserCapable: hasNativeAgentBrowser(),
      onChange: (next) => {
        setStatus(next);
        setBrowser(host?.browser() === true);
      },
      onOpenFailed: () => latest.current.onOpenFailed?.(),
      onIntent: (name, args) => intentHandlerRef.current?.(name, args),
    });
    hostRef.current = host;
    host.start();
    // 放映的观众窗口也是桌面壳建的独立窗口,关掉时同样有这个事件;只认自己的编号。
    const onClosed = (event) => { if (!event.detail?.id || event.detail.id === hostId) host.notifyClosed(); };
    const onLeave = () => host.leave();
    window.addEventListener(PANEL_WINDOW_CLOSED_EVENT, onClosed);
    window.addEventListener('pagehide', onLeave);
    return () => {
      window.removeEventListener(PANEL_WINDOW_CLOSED_EVENT, onClosed);
      window.removeEventListener('pagehide', onLeave);
      host.leave();
      hostRef.current = null;
      replica.dispose();
      channel.close();
      setStatus('docked');
      setBrowser(false);
    };
  }, [available]);

  const view = useMemo(() => panelWindowView(activeRef), [activeRef]);
  const viewKey = view ? JSON.stringify(view) : '';
  const owner = view ? sessionWorkbench.ownerFor(activeRef) : '';
  const viewRef = useRef(view);
  viewRef.current = view;
  useEffect(() => {
    hostRef.current?.setView(viewRef.current, owner);
  }, [available, owner, viewKey]);

  const appearanceKey = JSON.stringify(appearance || null);
  useEffect(() => {
    hostRef.current?.sendAppearance(latest.current.appearance || null);
  }, [appearanceKey]);

  // 这个页面的面板归不归面板窗口。不能用「面板窗口此刻显示不显示它」(viewKey)来判:会话
  // 还在恢复的那一小段时间 viewKey 是空的,主窗口会把面板在自己这边再摆一份。
  const ownsPanel = panelWindowOwnsPanel(activeRef);

  return useMemo(() => ({
    role: 'host',
    available,
    // 当前页面的面板在不在别的窗口里:拉出了,而且这个页面的面板归面板窗口(是会话页)。
    attached: status === 'attached' && ownsPanel,
    browser: status === 'attached' && browser,
    // position:新窗口左上角的屏幕坐标(把页签拖到窗口外松手时给),可不给。
    open: (position = null) => hostRef.current?.open(readPanelWindowSize(), position) ?? false,
    dock: () => hostRef.current?.dock(),
    focus: () => hostRef.current?.focus(),
    // 要在面板窗口里做、等它结果的动作(编辑那边浏览器页签里的批注)。
    requestIntent: (name, args) => (
      hostRef.current?.requestIntent(name, args) ?? Promise.resolve({ ok: false, error: '面板窗口已断开' })
    ),
    // 面板窗口里做的、要落到主窗口上的动作由谁来接(ChatView 登记)。
    setIntentHandler: (handler) => {
      intentHandlerRef.current = handler;
      return () => {
        if (intentHandlerRef.current === handler) intentHandlerRef.current = null;
      };
    },
  }), [available, browser, ownsPanel, status]);
}
