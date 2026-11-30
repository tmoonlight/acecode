import { useEffect, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import {
  detectedProxyKind, networkProxyDraft, networkProxyErrorKind, networkProxyNeedsUrl, networkProxyPatchFor,
} from '../lib/networkProxySettings.js';

// 设置 > 配置「网络代理」。全局一份:模型请求、网页搜索、升级检查共用。
export function NetworkProxySettings({ disabled = false }) {
  const [saved, setSaved] = useState(null);
  const [draft, setDraft] = useState(null);
  const [busy, setBusy] = useState('loading');
  const [error, setError] = useState('');
  const [done, setDone] = useState(false);
  const [focusUrlRequest, setFocusUrlRequest] = useState(0);
  const mounted = useRef(false);
  const operation = useRef(false);
  // 最新的服务端快照与保存期间排队的改动:失焦保存还没回来时又切了代理方式,
  // 等前一次完成再按最新快照提交最后一次改动,不能丢。
  const savedRef = useRef(null);
  const pendingRef = useRef(null);
  const urlRef = useRef(null);

  useEffect(() => {
    mounted.current = true;
    return () => { mounted.current = false; };
  }, []);

  useEffect(() => {
    let cancelled = false;
    api.getNetworkSettings().then((value) => {
      if (cancelled) return;
      savedRef.current = value;
      setSaved(value);
      setDraft(networkProxyDraft(value));
    }).catch(() => {
      if (!cancelled) setError('load_failed');
    }).finally(() => { if (!cancelled) setBusy(''); });
    return () => { cancelled = true; };
  }, []);

  useEffect(() => {
    if (focusUrlRequest) urlRef.current?.focus();
  }, [focusUrlRequest]);

  const save = async (next) => {
    if (operation.current) { pendingRef.current = next; return; }
    const patch = networkProxyPatchFor(next, savedRef.current);
    if (!patch) return;
    operation.current = true;
    setBusy('saving'); setError(''); setDone(false);
    try {
      const value = await api.setNetworkSettings(patch);
      savedRef.current = value;
      if (!mounted.current) return;
      setSaved(value);
      if (!pendingRef.current) setDraft(networkProxyDraft(value));
      setDone(true);
    } catch (err) {
      if (mounted.current) setError(networkProxyErrorKind(err));
    } finally {
      operation.current = false;
      if (mounted.current) setBusy('');
      const queued = pendingRef.current;
      pendingRef.current = null;
      if (queued && mounted.current) void save(queued);
    }
  };

  const unavailable = disabled || !draft || busy === 'loading';
  const detected = saved?.detected;
  const detectedKind = detectedProxyKind(saved);
  const changeMode = (mode) => {
    const next = { ...draft, mode };
    setDraft(next); setError(''); setDone(false);
    if (networkProxyNeedsUrl(next)) { setFocusUrlRequest((value) => value + 1); return; }
    void save(next);
  };
  const editField = (field) => (event) => {
    setDraft({ ...draft, [field]: event.target.value });
    setDone(false);
  };
  const blurOnEnter = (event) => { if (event.key === 'Enter') event.currentTarget.blur(); };

  return (
    <section className="ace-settings-group" aria-labelledby="network-proxy-heading">
      <h3 id="network-proxy-heading">网络代理</h3>
      <div className="ace-settings-row">
        <div className="ace-settings-label">
          <label htmlFor="network-proxy-mode">代理方式</label>
          {draft?.mode === 'auto' && saved && <small className="break-all">
            {detectedKind === 'pac' && <>系统设置脚本 · {detected.value}</>}
            {detectedKind === 'auto_detect' && <>系统自动检测</>}
            {detectedKind === 'proxy' && <>系统代理 · {detected.value}</>}
            {detectedKind === 'none' && <>系统未设置代理</>}
          </small>}
        </div>
        <div className="ace-settings-value">
          <select id="network-proxy-mode" value={draft?.mode || 'auto'} disabled={unavailable}
            onChange={(event) => changeMode(event.target.value)}>
            <option value="auto">跟随系统</option>
            <option value="manual">手动</option>
            <option value="off">不使用代理</option>
          </select>
        </div>
      </div>
      {draft?.mode === 'manual' && <div className="ace-settings-row">
        <label className="ace-settings-label" htmlFor="network-proxy-url">代理地址</label>
        <div className="ace-settings-value">
          <input id="network-proxy-url" ref={urlRef} value={draft.proxy_url} disabled={unavailable}
            placeholder="http://proxy:8080 / socks5://proxy:1080" spellCheck={false}
            onChange={editField('proxy_url')} onBlur={() => { void save(draft); }} onKeyDown={blurOnEnter} />
        </div>
      </div>}
      {draft && draft.mode !== 'off' && <div className="ace-settings-row">
        <label className="ace-settings-label" htmlFor="network-proxy-bypass">不走代理的地址</label>
        <div className="ace-settings-value">
          <input id="network-proxy-bypass" value={draft.no_proxy} disabled={unavailable}
            placeholder="localhost, .example.com" spellCheck={false}
            onChange={editField('no_proxy')} onBlur={() => { void save(draft); }} onKeyDown={blurOnEnter} />
        </div>
      </div>}
      {saved?.fallback?.active && <p className="break-all text-warn">{saved.fallback.original_url} 无法连接 · 已改为直连</p>}
      <div className="min-h-6 text-[12px]" role="status" aria-live="polite">
        {error === 'load_failed' && <span className="text-danger">加载代理设置失败</span>}
        {error === 'save_failed' && <span className="text-danger">保存代理设置失败</span>}
        {error === 'invalid_proxy_url' && <span className="text-danger">代理地址无法识别</span>}
        {(error === 'manual_requires_url' || (!error && networkProxyNeedsUrl(draft))) && <span className="text-fg-mute">请填写代理地址</span>}
        {!error && !networkProxyNeedsUrl(draft) && (busy === 'loading' ? '加载中…' : done ? <span className="text-fg-mute">已保存</span> : null)}
      </div>
    </section>
  );
}
