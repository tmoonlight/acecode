// 插件页(主页面与设置页)共用的数据与操作:已安装列表(可按工作区分层)、官方目录、
// 启停 / 选项 / 卸载 / 从目录安装。目录与已安装列表分开加载,目录慢或拿不到不挡列表。

import { useEffect, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import { connection } from '../lib/connection.js';
import { openExternalUrl } from '../lib/externalUrl.js';
import {
  actionTrustCommand,
  newPluginRunId,
  pluginActionErrorText,
  pluginActionExitNotice,
  pluginActionReplyEffects,
  pluginNotifyKind,
} from '../lib/pluginActions.js';
import {
  applyPluginActionEvent,
  applyPluginOptionsEvent,
  normalizePluginList,
  normalizeWorkspacePluginSettings,
  pluginOptionPatch,
  replacePlugin,
  workspaceTogglePatch,
} from '../lib/plugins.js';
import { markCatalogInstalled, markCatalogUninstalled, normalizeCatalog } from '../lib/pluginsPage.js';
import { toast } from './Toast.jsx';

export function pluginErrorText(e) {
  return e?.body?.message || e?.message || String(e);
}

// Settings can open over a mounted plugins page. Each view owns its scoped list.
const pluginChanges = new EventTarget();
function notifyPluginChange(detail) {
  pluginChanges.dispatchEvent(new CustomEvent('change', { detail }));
}

// 本页面发起的 command 运行(runId -> { quiet })。plugin_action 事件推给所有本机页面,打开网址与提示
// 只由发起的那个页面处理;放在模块里,详情页关掉之后运行结束的提示照样出现。quiet 是插件页面经
// invoke 发起的:结果交还给页面,不再弹「运行结束」的提示。
const ownRuns = new Map();
// 等运行结束(常驻的等到启动)的调用:runId -> resolve。
const runWaiters = new Map();
let ownRunListenerInstalled = false;
function ensureOwnRunListener() {
  if (ownRunListenerInstalled) return;
  ownRunListenerInstalled = true;
  connection.addEventListener('message', (event) => {
    const message = event.detail || {};
    if (message.type !== 'plugin_action') return;
    const payload = message.payload || {};
    const own = ownRuns.get(payload.runId);
    if (!own) return;
    if (payload.type === 'started' && payload.resident) {
      runWaiters.get(payload.runId)?.({ ok: true, started: true });
      runWaiters.delete(payload.runId);
    } else if (payload.type === 'open_url') {
      openExternalUrl(payload.url);
    } else if (payload.type === 'notify') {
      toast({ kind: pluginNotifyKind(payload.level), text: String(payload.text || '') });
    } else if (payload.type === 'options_rejected') {
      toast({ kind: 'err', text: '保存失败：' + String(payload.error || '') });
    } else if (payload.type === 'exit') {
      ownRuns.delete(payload.runId);
      runWaiters.get(payload.runId)?.(payload);
      runWaiters.delete(payload.runId);
      const notice = pluginActionExitNotice(payload);
      if (notice.kind && !own.quiet) toast({ kind: notice.kind, text: notice.text });
    }
  });
}

export function usePluginsData({ workspace = '' } = {}) {
  const [plugins, setPlugins] = useState([]);
  const [workspaceSettings, setWorkspaceSettings] = useState(null);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');
  const [busy, setBusy] = useState('');
  const [catalog, setCatalog] = useState({ entries: [], error: '', loading: true });
  const loadRevision = useRef(0);
  const catalogRequest = useRef(null);

  // 切换配置范围时旧请求可能晚到,只采用最后一次的结果。
  const reload = async () => {
    const revision = ++loadRevision.current;
    setLoading(true);
    setError('');
    try {
      const data = await api.listPlugins(workspace);
      if (revision !== loadRevision.current) return;
      setPlugins(normalizePluginList(data));
      setWorkspaceSettings(normalizeWorkspacePluginSettings(data));
    } catch (e) {
      if (revision === loadRevision.current) setError(pluginErrorText(e));
    } finally {
      if (revision === loadRevision.current) setLoading(false);
    }
  };

  const reloadCatalog = async (refresh = false) => {
    const request = api.getPluginCatalog(refresh);
    catalogRequest.current = request;
    setCatalog((prev) => ({ ...prev, loading: true }));
    try {
      const next = normalizeCatalog(await request);
      if (catalogRequest.current === request) setCatalog({ ...next, loading: false });
    } catch (e) {
      if (catalogRequest.current === request) setCatalog({ entries: [], error: pluginErrorText(e), loading: false });
    } finally {
      if (catalogRequest.current === request) catalogRequest.current = null;
    }
  };

  useEffect(() => { reloadCatalog(); }, []);
  // 选项在别处改了(另一个窗口、命令行、插件程序)、按钮动作开始 / 结束:就地更新。
  useEffect(() => {
    const onMessage = (event) => {
      const message = event.detail || {};
      if (message.type === 'plugin_options_changed') setPlugins((prev) => applyPluginOptionsEvent(prev, message.payload));
      else if (message.type === 'plugin_action') setPlugins((prev) => applyPluginActionEvent(prev, message.payload));
    };
    connection.addEventListener('message', onMessage);
    return () => connection.removeEventListener('message', onMessage);
  }, []);
  useEffect(() => {
    reload();
    const onChange = ({ detail }) => {
      // Install/import return global reports. Reload with the current workspace
      // to resolve its overrides and any formerly missing plugins.
      reload();
      if (detail.updated) {
        if (workspace === detail.workspace) setPlugins((prev) => replacePlugin(prev, detail.updated));
        return;
      }
      if (detail.removed) setPlugins((prev) => prev.filter((p) => p.name !== detail.removed));
      else if (!workspace) setPlugins((prev) => detail.installed.reduce(replacePlugin, prev));
      setCatalog((prev) => ({
        ...prev,
        entries: detail.removed ? markCatalogUninstalled(prev.entries, detail.removed)
          : detail.installed.reduce(markCatalogInstalled, prev.entries),
      }));
      if (catalogRequest.current) reloadCatalog();
    };
    pluginChanges.addEventListener('change', onChange);
    return () => pluginChanges.removeEventListener('change', onChange);
  }, [workspace]);

  const adoptInstalled = (installed) => notifyPluginChange({ installed: installed.filter((p) => p?.name) });

  const updatePlugin = async (plugin, patch, okText) => {
    setBusy(plugin.name);
    try {
      const result = await api.updatePlugin(plugin.name, patch, workspace);
      if (result?.plugin) notifyPluginChange({ updated: result.plugin, workspace });
      if (okText) toast({ kind: 'ok', text: okText });
    } catch (e) {
      toast({ kind: 'err', text: '保存失败：' + pluginErrorText(e) });
    } finally {
      setBusy('');
    }
  };

  const togglePlugin = (plugin, enabled) =>
    updatePlugin(plugin, workspace ? workspaceTogglePatch(plugin, enabled) : { enabled },
      enabled ? '插件已启用' : '插件已停用');

  const setLayer = (plugin, scope, enabled) => updatePlugin(plugin, { scope, enabled });

  const setOption = (plugin, option, value) => {
    const patch = pluginOptionPatch(option, value);
    if (!patch) {
      toast({ kind: 'err', text: '请输入数字' });
      return;
    }
    updatePlugin(plugin, { options: patch });
  };

  // 设置页按钮。command 动作还没确认过时返回 { needsTrust, command },页面确认后带 trust 再调一次。
  // wait:command 动作等到结束(常驻的等到启动)再返回,结果在 exit 里(插件页面的 invoke 用)。
  const runAction = async (plugin, action, { trust = false, args = {}, wait = false, quiet = false } = {}) => {
    if (action.kind === 'url') {
      const opened = await openExternalUrl(action.url);
      if (!opened.ok) toast({ kind: 'err', text: opened.error || '打不开浏览器' });
      return { ok: opened.ok };
    }
    ensureOwnRunListener();
    const runId = newPluginRunId();
    ownRuns.set(runId, { quiet });
    const waiter = wait && action.kind === 'command'
      ? new Promise((resolve) => {
        runWaiters.set(runId, resolve);
        if (!action.resident) {
          setTimeout(() => {
            if (!runWaiters.has(runId)) return;
            runWaiters.delete(runId);
            resolve({ ok: false, reason: 'timeout' });
          }, (action.timeoutMs || 60000) + 15000);
        }
      })
      : null;
    try {
      const reply = await api.runPluginAction(plugin.name, action.id, { runId, trust, args });
      if (reply?.kind !== 'command') {
        ownRuns.delete(runId);
        const effects = pluginActionReplyEffects(reply);
        if (effects.openUrl) openExternalUrl(effects.openUrl);
        if (effects.notice && !quiet) toast(effects.notice);
      }
      if (waiter) return { ok: true, reply, exit: await waiter };
      return { ok: true, reply };
    } catch (e) {
      ownRuns.delete(runId);
      runWaiters.delete(runId);
      const command = actionTrustCommand(e);
      if (command !== null) return { ok: false, needsTrust: true, command };
      toast({ kind: 'err', text: pluginActionErrorText(e) });
      return { ok: false };
    }
  };

  const stopAction = async (plugin, action) => {
    try {
      await api.stopPluginAction(plugin.name, action.id);
    } catch (e) {
      toast({ kind: 'err', text: pluginActionErrorText(e) });
    }
  };

  const uninstall = async (plugin, purge) => {
    setBusy(plugin.name);
    try {
      await api.uninstallPlugin(plugin.name, purge);
      notifyPluginChange({ removed: plugin.name });
      toast({ kind: 'ok', text: '插件已卸载' });
      return true;
    } catch (e) {
      toast({ kind: 'err', text: '卸载失败：' + pluginErrorText(e) });
      return false;
    } finally {
      setBusy('');
    }
  };

  // 从官方目录安装或更新。返回装好的插件(失败时为 null),调用方据此决定要不要弹钩子信任确认。
  const installEntry = async (entry) => {
    setBusy(entry.name);
    try {
      const result = await api.installCatalogPlugin(entry.key);
      adoptInstalled([result?.plugin]);
      toast({ kind: 'ok', text: result?.updated ? '插件已更新' : '插件已安装' });
      return result?.plugin || null;
    } catch (e) {
      toast({ kind: 'err', text: '安装失败：' + pluginErrorText(e) });
      return null;
    } finally {
      setBusy('');
    }
  };

  // 用户看过命令后信任这个插件的钩子。
  const trustHooks = async (plugin) => {
    setBusy(plugin.name);
    try {
      const result = await api.trustPluginHooks(plugin.name);
      if (result?.plugin) notifyPluginChange({ updated: result.plugin, workspace: '' });
      toast({ kind: 'ok', text: '钩子已信任' });
      return true;
    } catch (e) {
      toast({ kind: 'err', text: '信任失败：' + pluginErrorText(e) });
      return false;
    } finally {
      setBusy('');
    }
  };

  return {
    plugins,
    workspaceSettings,
    loading,
    error,
    busy,
    catalog,
    reload,
    reloadCatalog,
    adoptInstalled,
    togglePlugin,
    setLayer,
    setOption,
    runAction,
    stopAction,
    uninstall,
    installEntry,
    trustHooks,
  };
}
