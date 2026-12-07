// WindowControls:frameless desktop 模式下的标题栏窗口控制三连
// (minimize / maximize ↔ restore / close)。

import { VsIcon } from './Icon.jsx';
import { useEffect, useState } from 'react';
import { clsx } from '../lib/format.js';
import { isMacDesktopShell } from '../lib/desktopShellMode.js';

export function isFramelessDesktop() {
  return typeof window !== 'undefined'
    && window.__ACECODE_FRAMELESS_WINDOW__ === true
    && typeof window.aceDesktop_startWindowDrag === 'function';
}

export function isInteractiveTarget(target) {
  return !!target?.closest?.('button,a,input,textarea,select,[contenteditable="true"],[role="button"],[data-ace-no-window-drag="true"]');
}

export function nativePointerEvent(event) {
  return {
    button: (event?.button ?? 0) + 1,
    screenX: event?.screenX ?? 0,
    screenY: event?.screenY ?? 0,
    time: Math.max(0, Math.floor(event?.timeStamp ?? 0)),
  };
}

// App 统一订阅窗口状态，供标题栏和缩放边缘共用。
export function useFramelessWindowState() {
  const framelessDesktop = isFramelessDesktop();
  const [isMaximized, setIsMaximized] = useState(null);
  const [isFullscreen, setIsFullscreen] = useState(null);

  useEffect(() => {
    if (!framelessDesktop) return undefined;
    let cancelled = false;
    const fetchInitial = async () => {
      let state;
      try {
        const raw = await window.aceDesktop_isWindowMaximized?.();
        state = typeof raw === 'string' ? JSON.parse(raw) : raw;
      } catch {
        // 兼容无法提供初始状态的桌面壳，按普通窗口处理。
      }
      if (!cancelled) {
        // 查询期间收到的原生推送比初始快照更新。
        setIsMaximized(current => current ?? !!state?.maximized);
        setIsFullscreen(current => current ?? !!state?.fullscreen);
      }
    };

    const prev = window.aceDesktop_onMaximizeStateChanged;
    const prevFullscreen = window.aceDesktop_onFullscreenStateChanged;
    window.aceDesktop_onMaximizeStateChanged = (m) => {
      setIsMaximized(!!m);
      if (typeof prev === 'function') prev(m);
    };
    window.aceDesktop_onFullscreenStateChanged = (fullscreen) => {
      setIsFullscreen(!!fullscreen);
      if (typeof prevFullscreen === 'function') prevFullscreen(fullscreen);
    };
    fetchInitial();

    return () => {
      cancelled = true;
      window.aceDesktop_onMaximizeStateChanged = prev || undefined;
      window.aceDesktop_onFullscreenStateChanged = prevFullscreen || undefined;
    };
  }, [framelessDesktop]);

  return { framelessDesktop, isMaximized, isFullscreen };
}

const WINDOW_GLYPHS = Object.freeze({
  minimize: 'Minimize',
  maximize: 'Maximize',
  restore: 'Restore',
  close: 'close',
});

function WindowGlyph({ type }) {
  return <VsIcon name={WINDOW_GLYPHS[type] || 'close'} size={14} />;
}

export function WindowControl({ type, title, onClick }) {
  return (
    <button
      type="button"
      data-ace-no-window-drag="true"
      title={title}
      aria-label={title}
      onClick={onClick}
      className={clsx('ace-window-control', type === 'close' && 'ace-window-control-close')}
    >
      <WindowGlyph type={type} />
    </button>
  );
}

// 主窗口的窗口命令走桌面壳直接绑的函数;面板窗口传自己的(PanelWindowChrome.jsx)。
const MAIN_WINDOW_COMMANDS = Object.freeze({
  minimize: () => window.aceDesktop_minimizeWindow?.(),
  toggleMaximize: () => window.aceDesktop_toggleMaximizeWindow?.(),
  close: () => window.aceDesktop_closeWindow?.(),
});

// 三连组合:主窗口顶栏和面板窗口共用这一份,样式也只有 globals.css 的 .ace-window-control 一份。
// children 排在最小化左边、与三连同样式(面板窗口的「放回主窗口」)。
// captionButtons 为假时不画三连:macOS keeps AppKit's native traffic lights in the transparent title bar.
export function WindowControls({
  isMaximized,
  commands = MAIN_WINDOW_COMMANDS,
  captionButtons = !isMacDesktopShell(),
  className,
  children,
}) {
  if (!captionButtons && !children) return null;

  return (
    <div className={clsx('ace-window-controls', className)} data-ace-no-window-drag="true">
      {children}
      {captionButtons && (
        <>
          <WindowControl type="minimize" title="最小化" onClick={commands.minimize} />
          <WindowControl
            type={isMaximized ? 'restore' : 'maximize'}
            title={isMaximized ? '还原' : '最大化'}
            onClick={commands.toggleMaximize}
          />
          <WindowControl type="close" title="关闭" onClick={commands.close} />
        </>
      )}
    </div>
  );
}
