import { useEffect, useRef, useState, useSyncExternalStore } from 'react';
import { openedDocuments } from './openedDocuments.js';

const CHECK_INTERVAL_MS = 2000;
const noSubscribe = () => () => {};
const noVersion = () => 0;

// 正在给 AI 写要求时先不换内容:换内容会让写要求的小框跟着消失。写完或取消后下一轮补上。
export const documentWriting = () => !!document.querySelector('.ace-selection-action-popover[data-mode="annotation"], [data-document-preview] .ace-slide-ask');

// 取用一份打开着的 Word 或 Excel,看得见的时候每两秒问一次文件变了没有。还没取到时返回 null。
export function useOpenedDocument(kind, api, cwd, path, reloadRevision) {
  const [store, setStore] = useState(null);
  useEffect(() => {
    const lease = openedDocuments(kind).acquire(api, cwd, path);
    setStore(lease.store);
    return () => {
      setStore(null);
      lease.release();
    };
  }, [api, cwd, kind, path]);
  useSyncExternalStore(store?.subscribe ?? noSubscribe, store?.getVersion ?? noVersion, store?.getVersion ?? noVersion);

  useEffect(() => {
    if (!store) return undefined;
    const check = () => { if (!document.hidden && !documentWriting()) void store.checkRevision(); };
    const timer = setInterval(check, CHECK_INTERVAL_MS);
    document.addEventListener('visibilitychange', check);
    return () => {
      clearInterval(timer);
      document.removeEventListener('visibilitychange', check);
    };
  }, [store]);

  // 用户点了刷新。
  const reloaded = useRef(reloadRevision);
  useEffect(() => {
    if (!store || reloaded.current === reloadRevision) return;
    reloaded.current = reloadRevision;
    if (store.status === 'error') void store.load();
    else void store.checkRevision();
  }, [reloadRevision, store]);
  return store;
}
