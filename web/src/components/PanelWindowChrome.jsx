// 面板窗口自己画的标题条部件(桌面壳把窗口建成没有系统标题栏时才用,见 lib/panelWindowChrome.js)。
//
// 页签栏就是标题条(PreviewDetailsPanel),这里只有窗口外壳自己持有的那几样:右上角的
// 「放回主窗口」和窗口按钮、没有页签栏时垫在顶上的拖动条、Windows 的缩放把手。它们不放进
// 页签栏,因为连接中、主窗口没开会话这些状态下没有页签栏,窗口也得拖得动、关得掉。

import { useEffect, useMemo, useState } from 'react';
import {
  PANEL_WINDOW_STATE_EVENT,
  normalizePanelWindowState,
  panelWindowChromePlatform,
  panelWindowDragArea,
  panelWindowNeedsOutline,
  postPanelWindowCommand,
} from '../lib/panelWindowChrome.js';
import { FramelessResizeHandles } from './FramelessResizeHandles.jsx';
import { PanelWindowButton } from './PanelWindowButton.jsx';
import { WindowControls, isInteractiveTarget } from './WindowControls.jsx';

const PANEL_WINDOW_COMMANDS = Object.freeze({
  minimize: () => postPanelWindowCommand('minimize'),
  toggleMaximize: () => postPanelWindowCommand('toggle-maximize'),
});

// platform:'windows' | 'macos' | 'linux' | ''(系统标题栏还在,不画);state:窗口是否最大化 / 全屏;
// chrome:交给页签栏的拖动接口(没有自绘标题条时为 null);outline:要不要沿窗口画一条边线。
export function usePanelWindowChrome() {
  const platform = useMemo(() => panelWindowChromePlatform(), []);
  const [state, setState] = useState(() => normalizePanelWindowState(null));

  useEffect(() => {
    if (!platform) return undefined;
    const onState = (event) => setState(normalizePanelWindowState(event.detail));
    window.addEventListener(PANEL_WINDOW_STATE_EVENT, onState);
    postPanelWindowCommand('state');
    return () => window.removeEventListener(PANEL_WINDOW_STATE_EVENT, onState);
  }, [platform]);

  useEffect(() => {
    const shell = platform === 'linux' ? window.__webview__ : null;
    if (!shell) return undefined;
    shell.getDragArea = (event) => panelWindowDragArea(event.target, isInteractiveTarget(event.target));
    return () => { shell.getDragArea = null; };
  }, [platform]);

  const chrome = useMemo(() => (platform ? {
    platform,
    onDragStart: () => postPanelWindowCommand('drag'),
    onToggleMaximize: PANEL_WINDOW_COMMANDS.toggleMaximize,
  } : null), [platform]);

  const outline = panelWindowNeedsOutline() && !state.maximized && !state.fullscreen;
  return { platform, state, chrome, outline };
}

// 右上角:就是主窗口顶栏的那组窗口按钮(WindowControls),「放回主窗口」以同样式排在最小化
// 左边;macOS 的红绿灯是系统画的,这里只有「放回主窗口」。关闭等同放回主窗口(与原来点系统
// 标题栏的关闭按钮一样)。
export function PanelWindowControls({ platform, state, onDock }) {
  if (!platform) return null;
  return (
    <WindowControls
      className="ace-panel-window-controls"
      isMaximized={state.maximized}
      commands={{ ...PANEL_WINDOW_COMMANDS, close: onDock }}
      captionButtons={platform !== 'macos'}
    >
      <PanelWindowButton action={{ kind: 'dock', onClick: onDock }} className="ace-window-control" size={14} />
    </WindowControls>
  );
}

// 没有页签栏的状态(连接中、主窗口没开会话)下垫在顶上的标题条:拖动窗口、双击最大化。
export function PanelWindowTitleStrip({ chrome }) {
  if (!chrome) return null;
  return (
    <div
      className="ace-panel-window-titlestrip"
      onMouseDown={(event) => {
        if (event.button !== 0 || isInteractiveTarget(event.target)) return;
        event.preventDefault();
        if (event.detail >= 2) chrome.onToggleMaximize();
        else chrome.onDragStart(event);
      }}
    />
  );
}

const RESIZE_BRIDGE = Object.freeze({
  startResize: (direction) => postPanelWindowCommand(`resize:${direction}`),
  toggleMaximize: PANEL_WINDOW_COMMANDS.toggleMaximize,
});

// Windows:网页控件盖住了整个客户区,顶边和四角的缩放命中要页面自己接(与主窗口同理)。
// macOS 的窗口边缘由系统处理,Linux 由桌面壳处理。
export function PanelWindowResizeHandles({ platform, state }) {
  if (platform !== 'windows') return null;
  return (
    <FramelessResizeHandles
      windowState={{ framelessDesktop: true, isMaximized: state.maximized, isFullscreen: state.fullscreen }}
      bridge={RESIZE_BRIDGE}
    />
  );
}
