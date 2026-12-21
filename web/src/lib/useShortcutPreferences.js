import { useEffect, useSyncExternalStore } from 'react';
import { api } from './api.js';
import { desktopUiMode } from './desktopShellMode.js';
import { shortcutStore } from './shortcutBindings.js';

// 桌面版(含 Edge 兼容模式)的自定义快捷键以 daemon 的 state.json 为准:升级后 daemon 换端口,
// 本地存储跟着换来源,只存在本地会丢。普通浏览器的来源稳定,仍只存本地。
function shortcutRemote() {
  if (desktopUiMode() === 'browser') return null;
  return {
    read: () => api.getShortcutPreferences(),
    write: (value, options) => api.setShortcutPreferences(value, options),
  };
}

export function useShortcutPreferences() {
  const store = shortcutStore();
  useEffect(() => { void store.restore(shortcutRemote()).catch(() => {}); }, [store]);
  return useSyncExternalStore(store.subscribe, store.getSnapshot, store.getSnapshot);
}
