// 插件网页配置页(settingsActions 的 page 动作):对话框里一个隔离框,页面经 window.acecode.plugin
// 读写本插件的选项、请宿主提示 / 打开网址 / 运行本插件的动作。规则见 lib/pluginPageBridge.js。

import { useEffect, useId, useMemo, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import { openExternalUrl } from '../lib/externalUrl.js';
import { pluginActionErrorText } from '../lib/pluginActions.js';
import {
  buildPluginPageSrcdoc,
  newPluginPageChannel,
  parsePluginPageMessage,
  pluginPageInvokableAction,
  pluginPageNotice,
  pluginPageOptionsSnapshot,
  pluginPageUrlDecision,
} from '../lib/pluginPageBridge.js';
import { Modal } from './Modal.jsx';
import { VsIcon } from './Icon.jsx';
import { ActionTrustDialog } from './PluginDialogs.jsx';
import { primaryButtonClass, secondaryButtonClass, usePluginLayers } from './PluginParts.jsx';
import { pluginErrorText } from './usePluginsData.js';
import { toast } from './Toast.jsx';

const FRAME_STYLE = { width: '100%', height: '70vh', border: 0, display: 'block', background: 'transparent' };

function ExternalUrlDialog({ url, onClose, onOpen }) {
  const layers = usePluginLayers();
  const titleId = useId();
  return (
    <Modal onClose={onClose} width={460} labelledBy={titleId} layerClassName={layers.dialogMenu}>
      <div className="p-5">
        <div id={titleId} className="text-[15px] font-semibold mb-3">在浏览器中打开?</div>
        <div className="rounded-md bg-surface border border-border px-3.5 py-2 font-mono text-[11px] break-all">{url}</div>
        <div className="mt-5 flex justify-end gap-2">
          <button type="button" className={secondaryButtonClass} onClick={onClose}>取消</button>
          <button type="button" data-ace-dialog-primary="true" className={primaryButtonClass} onClick={onOpen}>打开</button>
        </div>
      </div>
    </Modal>
  );
}

export function PluginPageDialog({ plugin, action, onClose, onRunAction }) {
  const layers = usePluginLayers();
  const titleId = useId();
  const channel = useMemo(() => newPluginPageChannel(), []);
  const frameRef = useRef(null);
  const pluginRef = useRef(plugin);
  pluginRef.current = plugin;
  const changedRef = useRef(new Set());
  const closedRef = useRef(false);
  // 隔离框里的 CSP 只管 srcdoc 这份文档;页面自己跳到别的网址(location.href = ...)后就能联网,
  // contentWindow 却还是同一个。所以第二次 load 即作废桥接,不再处理它发来的任何消息。
  const loadsRef = useRef(0);
  const revokedRef = useRef(false);
  const [srcdoc, setSrcdoc] = useState('');
  const [error, setError] = useState('');
  const [confirmUrl, setConfirmUrl] = useState(null);
  const [trust, setTrust] = useState(null);

  const finish = () => {
    if (closedRef.current) return;
    closedRef.current = true;
    onClose([...changedRef.current]);
  };

  useEffect(() => {
    let cancelled = false;
    api.getPluginPage(plugin.name, action.id)
      .then((html) => { if (!cancelled) setSrcdoc(buildPluginPageSrcdoc(html, channel)); })
      .catch((e) => { if (!cancelled) setError(pluginActionErrorText(e) || pluginErrorText(e)); });
    return () => { cancelled = true; };
  }, []);

  const postToPage = (message) => {
    const target = frameRef.current?.contentWindow;
    if (target) target.postMessage({ acecodePluginPage: channel, ...message }, '*');
  };

  // 别处改了选项(设置页、另一个窗口、插件程序):推给页面。
  const lastRevision = useRef(plugin.optionsRevision);
  useEffect(() => {
    if (plugin.optionsRevision === lastRevision.current) return;
    lastRevision.current = plugin.optionsRevision;
    postToPage({ event: 'options', payload: pluginPageOptionsSnapshot(plugin, plugin.optionsChanged) });
  }, [plugin.optionsRevision]);

  const runInvoke = async (target, args, trusted) => {
    const result = await onRunAction(pluginRef.current, target, { args, trust: trusted, wait: true, quiet: true });
    if (result?.needsTrust) {
      return new Promise((resolve, reject) => setTrust({ action: target, command: result.command, args, resolve, reject }));
    }
    if (!result?.ok) throw new Error('failed');
    if (result.exit) {
      if (result.exit.ok === false) throw new Error(result.exit.message || result.exit.reason || 'failed');
      return { ok: true, message: result.exit.message || '', data: result.exit.data ?? null };
    }
    const reply = result.reply || {};
    if (reply.ok === false) throw new Error(reply.message || 'failed');
    return { ok: true, message: reply.message || '', data: reply.data ?? null };
  };

  useEffect(() => {
    const onMessage = async (event) => {
      const frame = frameRef.current;
      if (revokedRef.current || !frame || event.source !== frame.contentWindow) return;
      const message = parsePluginPageMessage(event.data, channel);
      if (!message) return;
      const reply = (ok, value) => postToPage(ok ? { id: message.id, ok: true, result: value ?? null }
        : { id: message.id, ok: false, error: String(value || 'failed') });
      if (message.invalid) {
        reply(false, `unknown method ${message.method}`);
        return;
      }
      const current = pluginRef.current;
      try {
        switch (message.method) {
          case 'getOptions':
            reply(true, pluginPageOptionsSnapshot(current));
            return;
          case 'setOptions': {
            const patch = message.params && typeof message.params === 'object' ? message.params : {};
            const result = await api.updatePlugin(current.name, { options: patch });
            for (const key of result?.changed || []) changedRef.current.add(key);
            reply(true, { changed: result?.changed || [], revision: result?.plugin?.optionsRevision ?? null });
            return;
          }
          case 'notify': {
            const notice = pluginPageNotice(message.params);
            if (notice.text) toast(notice);
            reply(true, null);
            return;
          }
          case 'openExternal': {
            const url = String(message.params?.url || '');
            const decision = pluginPageUrlDecision(url, action.externalOrigins);
            if (decision === 'reject') {
              reply(false, 'only http(s) addresses can be opened');
            } else if (decision === 'open') {
              reply(true, (await openExternalUrl(url)).ok === true);
            } else {
              setConfirmUrl({ url, resolve: (opened) => reply(true, opened) });
            }
            return;
          }
          case 'invoke': {
            const target = pluginPageInvokableAction(current, message.params?.action);
            if (!target) {
              reply(false, 'unknown action');
              return;
            }
            const args = message.params?.args && typeof message.params.args === 'object' ? message.params.args : {};
            reply(true, await runInvoke(target, args, false));
            return;
          }
          case 'close':
            reply(true, null);
            finish();
            return;
          default:
            reply(false, 'unknown method');
        }
      } catch (e) {
        reply(false, e?.body?.message || e?.message || String(e));
      }
    };
    window.addEventListener('message', onMessage);
    return () => window.removeEventListener('message', onMessage);
  }, []);

  return (
    <Modal onClose={finish} width={760} labelledBy={titleId} dismissOnBackdrop={false} layerClassName={layers.dialog}>
      <div data-plugin-page={`${plugin.name}:${action.id}`}>
        <div className="flex items-center justify-between px-4 h-11 border-b border-border">
          <h2 id={titleId} className="m-0 text-[14px] font-semibold truncate">{action.title}</h2>
          <button type="button" aria-label="关闭" onClick={finish}
            className="rounded-md p-1 text-fg-mute hover:bg-surface-hi hover:text-fg">
            <VsIcon name="close" size={16} />
          </button>
        </div>
        {error ? (
          <div className="p-5 text-[12px] text-danger">{error}</div>
        ) : srcdoc ? (
          <iframe
            ref={frameRef}
            title={action.title}
            sandbox="allow-scripts allow-forms allow-modals"
            referrerPolicy="no-referrer"
            srcDoc={srcdoc}
            onLoad={() => {
              loadsRef.current += 1;
              if (loadsRef.current < 2) return;
              revokedRef.current = true;
              setError('配置页离开了插件自己的内容，已停止');
            }}
            style={FRAME_STYLE}
          />
        ) : (
          <div className="flex items-center justify-center" style={{ height: '70vh' }}><span className="ace-spinner" /></div>
        )}
      </div>
      {confirmUrl && (
        <ExternalUrlDialog url={confirmUrl.url}
          onClose={() => { confirmUrl.resolve(false); setConfirmUrl(null); }}
          onOpen={async () => {
            const { url, resolve } = confirmUrl;
            setConfirmUrl(null);
            resolve((await openExternalUrl(url)).ok === true);
          }} />
      )}
      {trust && (
        <ActionTrustDialog plugin={plugin} action={trust.action} command={trust.command}
          onClose={() => { trust.reject(new Error('cancelled')); setTrust(null); }}
          onRun={() => {
            const pending = trust;
            setTrust(null);
            runInvoke(pending.action, pending.args, true).then(pending.resolve, pending.reject);
          }} />
      )}
    </Modal>
  );
}
