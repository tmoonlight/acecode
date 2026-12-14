import { createContext, useCallback, useEffect, useRef, useState } from 'react';
import { api } from './api.js';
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
  const [state, setState] = useState({});
  const latest = useRef({});
  const sequence = useRef(0);
  const send = useCallback(async (action) => {
    const id = ++sequence.current;
    try {
      const next = await api.desktopAccount(action);
      if (id !== sequence.current) return;
      const previous = latest.current;
      latest.current = next;
      setState(next);
      if (previous.revision !== next.revision && (previous.account || next.account)) {
        onModelsChanged(n => n + 1);
        if (previous.pending && next.account) window.focus();
      }
      if (errors[next.error] && previous.error !== next.error) {
        toast({ kind: 'err', text: errors[next.error] });
      }
      if (next.account && !next.persistent && previous.persistent !== false) {
        toast({ kind: 'err', text: '系统凭据库不可用，本次登录仅在当前进程有效' });
      }
      if (action === 'login') {
        if (!next.url || !(await openExternalUrl(next.url)).ok) {
          await send('cancel');
          toast({ kind: 'err', text: '无法打开登录页，请重试' });
        }
      }
    } catch {
      if (action === 'sync' && id === sequence.current) {
        latest.current = { ...latest.current, available: false };
        setState(latest.current);
      }
      if (!['status', 'sync'].includes(action)) toast({ kind: 'err', text: '账号操作失败，请重试' });
    }
  }, [onModelsChanged]);

  useEffect(() => {
    if (!enabled) return;
    void send('sync');
    const sync = () => { if (!latest.current.pending) void send('sync'); };
    const timer = setInterval(sync, 5 * 60 * 1000);
    window.addEventListener('online', sync);
    return () => {
      sequence.current++;
      clearInterval(timer);
      window.removeEventListener('online', sync);
    };
  }, [enabled, send]);

  useEffect(() => {
    if (!enabled || !state.pending) return;
    let active = true;
    let timer;
    const poll = async () => {
      await send('status');
      if (active && latest.current.pending) timer = setTimeout(poll, 1000);
    };
    timer = setTimeout(poll, 800);
    return () => { active = false; clearTimeout(timer); };
  }, [enabled, state.pending, send]);

  return enabled ? { ...state, send } : null;
}
