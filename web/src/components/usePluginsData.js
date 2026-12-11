// 插件页(主页面与设置页)共用的数据与操作:已安装列表(可按工作区分层)、官方目录、
// 启停 / 选项 / 卸载 / 从目录安装。目录与已安装列表分开加载,目录慢或拿不到不挡列表。

import { useEffect, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import {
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
    uninstall,
    installEntry,
    trustHooks,
  };
}
