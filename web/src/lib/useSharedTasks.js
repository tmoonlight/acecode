// 「共享任务」列表的共享状态:整个页面一份,侧栏与共享会话页都订阅它。
//
// 刷新时机:首次有人订阅、收到 SHARED_TASKS_CHANGED_EVENT(连接成功、移除、发现对方
// 已撤销)、最近一条到期、窗口重新获得焦点(已保存的对端所有工作区共用,可能是在另一个
// 窗口里连接或移除的;10 秒内最多一次)。不做定时轮询。内容没变时保持同一个数组引用,
// 订阅方不会因此重渲染。

import { useSyncExternalStore } from 'react';
import { api as defaultApi } from './api.js';
import {
  SHARED_TASKS_CHANGED_EVENT,
  activeSharedTasks,
  nextSharedTaskExpiryMs,
} from './sharedTasks.js';

const MAX_TIMER_MS = 2147483647;
const FOCUS_REFRESH_INTERVAL_MS = 10000;

export function createSharedTasksStore({
  listPeers,
  target = globalThis.window,
  now = () => Date.now(),
  setTimer = (fn, ms) => setTimeout(fn, ms),
  clearTimer = (id) => clearTimeout(id),
} = {}) {
  let tasks = [];
  let signature = '[]';
  let peers = [];
  let request = 0;
  let timer = null;
  let lastReloadAt = 0;
  const listeners = new Set();

  const publish = () => {
    const next = activeSharedTasks(peers, now());
    const nextSignature = JSON.stringify(next);
    if (nextSignature !== signature) {
      signature = nextSignature;
      tasks = next;
      listeners.forEach((listener) => listener());
    }
    if (timer !== null) { clearTimer(timer); timer = null; }
    const expiry = nextSharedTaskExpiryMs(peers, now());
    if (expiry && listeners.size) {
      timer = setTimer(publish, Math.min(MAX_TIMER_MS, Math.max(1000, expiry - now() + 500)));
    }
  };

  const reload = async () => {
    const current = ++request;
    lastReloadAt = now();
    try {
      const data = await listPeers();
      if (current !== request) return;
      peers = Array.isArray(data?.peers) ? data.peers : [];
      publish();
    } catch {
      // 读不到就保留上一份:一次失败的请求不该让共享任务从侧栏消失。
    }
  };

  const reloadOnFocus = () => {
    if (now() - lastReloadAt >= FOCUS_REFRESH_INTERVAL_MS) void reload();
  };

  const subscribe = (listener) => {
    listeners.add(listener);
    if (listeners.size === 1) {
      target?.addEventListener?.(SHARED_TASKS_CHANGED_EVENT, reload);
      target?.addEventListener?.('focus', reloadOnFocus);
      void reload();
    }
    return () => {
      listeners.delete(listener);
      if (listeners.size === 0) {
        target?.removeEventListener?.(SHARED_TASKS_CHANGED_EVENT, reload);
        target?.removeEventListener?.('focus', reloadOnFocus);
        if (timer !== null) { clearTimer(timer); timer = null; }
      }
    };
  };

  return { subscribe, getSnapshot: () => tasks, reload };
}

let sharedStore = null;
function store() {
  if (!sharedStore) sharedStore = createSharedTasksStore({ listPeers: () => defaultApi.listPeers() });
  return sharedStore;
}

export function useSharedTasks() {
  const current = store();
  return useSyncExternalStore(current.subscribe, current.getSnapshot, current.getSnapshot);
}
