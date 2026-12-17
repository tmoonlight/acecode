import { useEffect, useMemo, useSyncExternalStore } from 'react';
import { api, apiConnectionScope } from './api.js';
import { createHomeAppearanceImageStore } from './homeAppearance.js';

// 设置 > 外观 > 首页的背景 / 图标图片:登录后读一次,设置页上传 / 删除后就地更新。
export function useHomeAppearanceImages(authState) {
  const scope = apiConnectionScope(api);
  const store = useMemo(() => createHomeAppearanceImageStore({ api }), [scope]);
  const snapshot = useSyncExternalStore(store.subscribe, store.getSnapshot);
  useEffect(() => {
    if (authState !== 'ok') return undefined;
    store.activate();
    void store.load();
    return () => store.deactivate();
  }, [authState, store]);
  return {
    images: snapshot.images,
    urls: snapshot.urls,
    upload: store.upload,
    remove: store.remove,
  };
}
