import { useEffect, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import { connection } from '../lib/connection.js';
import {
  nextProxyAuthPending, normalizeProxyAuthPending, proxyAuthPendingFromMessage, proxyAuthSubmitError,
} from '../lib/proxyAuth.js';
import { Modal } from './Modal.jsx';

const inputClass = 'w-full h-8 px-2.5 text-[13px] rounded-md border border-border bg-surface-alt text-fg outline-none focus:border-accent transition';

// 网络代理要求登录(407)时弹出。账号存进 Windows 凭据管理器,不在设置页、不进聊天。
export function ProxyAuthDialog({ enabled }) {
  const [pending, setPending] = useState(null);
  const [username, setUsername] = useState('');
  const [password, setPassword] = useState('');
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');
  const pendingRef = useRef(null);
  const submittingRef = useRef(false);

  useEffect(() => {
    if (!enabled) return undefined;
    let cancelled = false;
    const show = (incoming) => {
      if (cancelled) return;
      const next = nextProxyAuthPending(pendingRef.current, incoming);
      if (!next || next === pendingRef.current) return;
      pendingRef.current = next;
      setPending(next);
      setUsername(next.username);
      setPassword('');
      setError(next.rejected ? 'rejected' : '');
    };
    api.getProxyAuth().then((value) => show(normalizeProxyAuthPending(value?.pending))).catch(() => {});
    const handler = (event) => show(proxyAuthPendingFromMessage(event.detail));
    connection.addEventListener('message', handler);
    return () => {
      cancelled = true;
      connection.removeEventListener('message', handler);
    };
  }, [enabled]);

  if (!enabled || !pending) return null;

  const close = () => { pendingRef.current = null; setPending(null); setPassword(''); setError(''); };
  const cancel = () => {
    if (busy) return;
    const proxy = pending.proxy;
    close();
    api.dismissProxyAuth(proxy).catch(() => {});
  };
  const submit = async (event) => {
    event?.preventDefault?.();
    if (submittingRef.current || !username.trim()) return;
    submittingRef.current = true;
    setBusy(true);
    setError('');
    let outcome;
    try {
      outcome = proxyAuthSubmitError({ result: await api.submitProxyAuth({
        proxy: pending.proxy, username: username.trim(), password,
      }) });
    } catch (err) {
      outcome = proxyAuthSubmitError({ error: err });
    }
    submittingRef.current = false;
    setBusy(false);
    if (outcome === null || outcome === 'expired') { close(); return; }
    setError(outcome);
    if (outcome === 'rejected') setPassword('');
  };

  return (
    <Modal onClose={cancel} width={380} dismissOnBackdrop={false} layerClassName="z-[430]"
      labelledBy="proxy-auth-dialog-title">
      <form className="p-4" onSubmit={submit}>
        <div id="proxy-auth-dialog-title" className="text-[14px] font-semibold">代理需要登录</div>
        <div className="text-[12px] text-fg-mute break-all mt-1 mb-3">{pending.proxy}</div>
        <label className="block text-[12px] text-fg-mute mb-1" htmlFor="proxy-auth-username">用户名</label>
        <input id="proxy-auth-username" className={inputClass} value={username} disabled={busy}
          autoComplete="username" spellCheck={false} autoFocus={!pending.username}
          onChange={(event) => setUsername(event.target.value)} />
        <label className="block text-[12px] text-fg-mute mt-3 mb-1" htmlFor="proxy-auth-password">密码</label>
        <input id="proxy-auth-password" type="password" className={inputClass} value={password} disabled={busy}
          autoComplete="current-password" autoFocus={!!pending.username}
          onChange={(event) => setPassword(event.target.value)} />
        <div className="min-h-5 mt-2 text-[12px]" role="status" aria-live="polite">
          {error === 'rejected' && <span className="text-danger">用户名或密码不对</span>}
          {error === 'failed' && <span className="text-danger">保存失败</span>}
        </div>
        <div className="flex justify-end gap-2 mt-2">
          <button type="button" disabled={busy} onClick={cancel}
            className="px-3 py-1.5 text-[12.5px] rounded-lg border border-border hover:bg-surface-hi transition disabled:opacity-60">
            取消
          </button>
          <button type="submit" data-ace-dialog-primary="true" disabled={busy || !username.trim()}
            className="px-3 py-1.5 text-[12.5px] rounded-lg bg-accent text-white hover:opacity-90 transition-opacity disabled:opacity-60">
            {busy ? '验证中…' : '登录'}
          </button>
        </div>
      </form>
    </Modal>
  );
}
