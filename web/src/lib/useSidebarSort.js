import { useEffect, useSyncExternalStore } from 'react';
import { toast } from '../components/Toast.jsx';
import { api } from './api.js';
import { desktopUiMode } from './desktopShellMode.js';
import { createSidebarSortPreferences } from './sidebarSort.js';
import { useStableCallback } from './useStableCallback.js';

let store;
function sidebarSortStore() {
  if (!store) {
    let storage = null;
    try { storage = window.localStorage; } catch { /* Storage can be disabled. */ }
    store = createSidebarSortPreferences({
      storage,
      desktopApi: desktopUiMode() === 'browser' ? null : api,
    });
  }
  return store;
}

// 返回 [{ workspaces, tasks }, (sectionId, mode) => void]。
export function useSidebarSort() {
  const preferences = sidebarSortStore();
  const sort = useSyncExternalStore(preferences.subscribe, preferences.getSnapshot);
  useEffect(() => { void preferences.restore().catch(() => {}); }, [preferences]);
  const changeSort = useStableCallback((sectionId, mode) => {
    preferences.change({ ...sort, [sectionId]: mode });
    preferences.flush().catch(() => toast({ kind: 'err', text: '保存失败，请重试' }));
  });
  return [sort, changeSort];
}
