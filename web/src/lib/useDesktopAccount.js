import { createContext, useCallback, useEffect, useRef, useState } from 'react';
import { api } from './api.js';
import { desktopLoginPhase, desktopPickerPhase } from './desktopLogin.js';
import { openExternalUrl } from './externalUrl.js';
import { toast } from '../components/Toast.jsx';

export const DesktopAccountContext = createContext(null);

const errors = {
  expired: '登录已过期，请重新登录',
  timeout: '登录超时，请重试',
  exchange: '登录失败，请重试',
  revoke: '已在本机退出，请在用户中心确认设备已注销',
};

export function useDesktopAccount(enabled, onModelsChanged) {
  const [state, setState] = useState({ phase: 'restore' });
  const latest = useRef(state);
  const sequence = useRef(0);
  const publish = useCallback(next => {
    latest.current = next;
    setState(next);
  }, []);
  const send = useCallback(async (action) => {
    const previous = latest.current;
    if (previous.phase && (action === 'sync' || action === 'login')) return;
    if (action === 'status' && previous.phase !== 'pending') return;
    const id = ++sequence.current;
    const resync = action === 'restore' || action === 'retry';
    if (resync || action === 'login' || action === 'cancel' || action === 'logout') {
      publish({ ...previous, phase: action === 'retry' ? 'syncing' : action });
    }
    try {
      const next = await api.desktopAccount(resync ? 'sync' : action);
      if (id !== sequence.current) return;
      const phase = desktopLoginPhase(previous, action, next);
      publish({ ...next, phase });
      if (phase === 'loading' || phase === 'reloading' ||
          (previous.revision !== next.revision && (previous.account || next.account))) {
        onModelsChanged(n => n + 1);
        if (previous.pending && next.account) window.focus();
      }
      if (action === 'logout' && next.account) {
        toast({ kind: 'err', text: '账号操作失败，请重试' });
      }
      if (errors[next.error] && previous.error !== next.error) {
        toast({ kind: 'err', text: errors[next.error] });
      }
      if (next.account && !next.persistent && previous.persistent !== false) {
        toast({ kind: 'err', text: '系统凭据库不可用，本次登录仅在当前进程有效' });
      }
      if (action === 'login') {
        if (!next.url || !(await openExternalUrl(next.url)).ok) {
          if (id !== sequence.current) return;
          await send('cancel');
          toast({ kind: 'err', text: '无法打开登录页，请重试' });
        }
      }
    } catch {
      if (id !== sequence.current) return;
      if (action === 'sync' || action === 'restore') {
        publish({ ...previous, available: false, phase: '' });
      } else if (action === 'status' || action === 'retry') {
        publish({ ...previous, phase: action === 'status' ? 'retry' : 'failed' });
      } else {
        publish(previous);
        toast({ kind: 'err', text: '账号操作失败，请重试' });
      }
    }
  }, [onModelsChanged, publish]);

  useEffect(() => {
    if (!enabled) return;
    void send('restore');
    const sync = () => { void send('sync'); };
    const timer = setInterval(sync, 5 * 60 * 1000);
    window.addEventListener('online', sync);
    return () => {
      sequence.current++;
      clearInterval(timer);
      window.removeEventListener('online', sync);
    };
  }, [enabled, send]);

  useEffect(() => {
    if (!enabled || state.phase !== 'pending') return;
    let active = true;
    let timer;
    const poll = async () => {
      await send('status');
      if (active && latest.current.phase === 'pending') timer = setTimeout(poll, 1000);
    };
    timer = setTimeout(poll, 800);
    return () => { active = false; clearTimeout(timer); };
  }, [enabled, state.phase, send]);

  useEffect(() => {
    if (!enabled || state.phase !== 'retry') return;
    const timer = setTimeout(() => void send('retry'), 1000);
    return () => clearTimeout(timer);
  }, [enabled, state.phase, send]);

  // The picker captures this callback with the revision that triggered its read.
  // A late completion must not unlock a later login or account switch.
  const modelsLoaded = (options) => {
    if (latest.current !== state) return;
    const phase = desktopPickerPhase(state, options);
    if (phase !== state.phase) {
      publish({ ...state, phase, hasCustomModels: phase === 'empty' && options.length > 0 });
    }
  };
  const continueWithCustomModels = () => {
    if (latest.current === state && state.phase === 'empty') publish({ ...state, phase: '' });
  };
  return enabled ? { ...state, send, modelsLoaded, continueWithCustomModels } : null;
}
