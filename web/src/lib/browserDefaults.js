// WebView/Chromium defaults that feel like browser chrome rather than app UI.
// Keep these guards at the document edge so individual controls can stay simple.

import { isFindShortcut } from './globalFind.js';
import { isDesktopShell } from './desktopShellMode.js';
import { APP_SHORTCUT_BROWSER_GUARD, matchAppShortcut } from './appShortcuts.js';
import { CONTEXT_SHORTCUTS, isShortcut, isShortcutRecording, matchesShortcutBinding, shortcutDefaults } from './shortcutBindings.js';

const ZOOM_SHORTCUT_KEYS = new Set(['+', '=', '-', '_', '0']);
const ZOOM_SHORTCUT_CODES = new Set([
  'Equal',
  'Minus',
  'Digit0',
  'NumpadAdd',
  'NumpadSubtract',
  'Numpad0',
]);

function hasZoomModifier(event) {
  return !!(event && (event.ctrlKey || event.metaKey));
}

export function isBrowserZoomShortcut(event) {
  if (!hasZoomModifier(event)) return false;
  const key = typeof event.key === 'string' ? event.key : '';
  const code = typeof event.code === 'string' ? event.code : '';
  return ZOOM_SHORTCUT_KEYS.has(key) || ZOOM_SHORTCUT_CODES.has(code);
}

export function isBlockedBrowserDefaultShortcut(event) {
  const nativeFind = matchesShortcutBinding(event, shortcutDefaults().find);
  return event?.key === 'F5' || isBrowserZoomShortcut(event) || nativeFind || isFindShortcut(event);
}

// onZoomWheel:没被页面内部(图片 / 文档预览自己的 Ctrl+滚轮缩放)消费的 Ctrl+滚轮,
// 拦下浏览器默认缩放后交给它(桌面版页面缩放,见 desktopZoom.js)。
export function installBrowserDefaultGuards(target = globalThis.window, { onZoomWheel } = {}) {
  if (!target || typeof target.addEventListener !== 'function') {
    return () => {};
  }

  const root = target.document?.documentElement;
  const renderedSelects = !!(root && isDesktopShell(target)
    && target.__ACECODE_OS__ === 'windows'
    && target.CSS?.supports?.('appearance', 'base-select')
    && target.CSS?.supports?.('selector(::picker(select))'));
  const previousSelectFlag = root?.getAttribute('data-ace-webview-selects');
  if (renderedSelects) root.setAttribute('data-ace-webview-selects', 'true');

  const prevent = (event) => event.preventDefault();
  // 冒泡阶段才处理:预览控件先在自己身上 preventDefault + stopPropagation,
  // 这里看到的就只剩该缩放整个页面的 Ctrl+滚轮。
  const onWheel = (event) => {
    if (!hasZoomModifier(event) || event.defaultPrevented) return;
    event.preventDefault();
    onZoomWheel?.(event);
  };
  const onKeyDown = (event) => {
    if (isShortcutRecording(event)) return;
    if (renderedSelects && event.key === 'Escape') {
      const select = event.target?.closest?.('select');
      if (select?.matches(':open') && target.getComputedStyle(select).appearance === 'base-select') {
        // Let the browser dismiss its picker without closing the parent modal.
        event.stopImmediatePropagation();
        return;
      }
    }
    // Configured app chords take priority over browser defaults.
    const shortcut = matchAppShortcut(event);
    const browserDefault = isBlockedBrowserDefaultShortcut(event);
    if (browserDefault && (shortcut || Object.keys(CONTEXT_SHORTCUTS).some(id => isShortcut(event, id)))) {
      event.preventDefault();
      event[APP_SHORTCUT_BROWSER_GUARD] = true;
      return;
    }
    if (browserDefault) event.preventDefault();
  };

  const activeCapture = { capture: true, passive: false };
  const activeBubble = { passive: false };
  target.addEventListener('wheel', onWheel, activeBubble);
  target.addEventListener('keydown', onKeyDown, activeCapture);
  target.addEventListener('gesturestart', prevent, activeCapture);
  target.addEventListener('gesturechange', prevent, activeCapture);
  target.addEventListener('gestureend', prevent, activeCapture);

  return () => {
    if (renderedSelects) {
      if (previousSelectFlag == null) root.removeAttribute('data-ace-webview-selects');
      else root.setAttribute('data-ace-webview-selects', previousSelectFlag);
    }
    target.removeEventListener('wheel', onWheel, activeBubble);
    target.removeEventListener('keydown', onKeyDown, activeCapture);
    target.removeEventListener('gesturestart', prevent, activeCapture);
    target.removeEventListener('gesturechange', prevent, activeCapture);
    target.removeEventListener('gestureend', prevent, activeCapture);
  };
}
