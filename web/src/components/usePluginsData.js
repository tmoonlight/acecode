// 插件页(主页面与设置页)共用的数据与操作:已安装列表(可按工作区分层)、官方目录、
// 启停 / 选项 / 卸载 / 从目录安装。目录与已安装列表分开加载,目录慢或拿不到不挡列表。

import { useEffect, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import {
  normalizePlugin,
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

export function usePluginsData({ workspace = '', withCatalog = false } = {}) {
  const [plugins, setPlugins] = useState([]);
  const [workspaceSettings, setWorkspaceSettings] = useState(null);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');
  const [busy, setBusy] = useState('');
  const [catalog, setCatalog] = useState({ entries: [], error: '', loading: withCatalog });
  const loadRevision = useRef(0);
  const catalogRevision = useRef(0);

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
    if (!withCatalog) return;
    const revision = ++catalogRevision.current;
    setCatalog((prev) => ({ ...prev, loading: true }));
    try {
      const next = normalizeCatalog(await api.getPluginCatalog(refresh));
      if (revision === catalogRevision.current) setCatalog({ ...next, loading: false });
    } catch (e) {
      if (revision === catalogRevision.current) setCatalog({ entries: [], error: pluginErrorText(e), loading: false });
    }
  };

  useEffect(() => { reload(); }, [workspace]);
  useEffect(() => { reloadCatalog(false); }, [withCatalog]);

  const adoptInstalled = (raw) => {
    const plugin = normalizePlugin(raw);
    if (!plugin.name) return null;
    setPlugins((prev) => replacePlugin(prev, raw));
    setCatalog((prev) => ({ ...prev, entries: markCatalogInstalled(prev.entries, plugin) }));
    return plugin;
  };

  const updatePlugin = async (plugin, patch, okText) => {
    setBusy(plugin.name);
    try {
      const result = await api.updatePlugin(plugin.name, patch, workspace);
      if (result?.plugin) setPlugins((prev) => replacePlugin(prev, result.plugin));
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
      setPlugins((prev) => prev.filter((p) => p.name !== plugin.name));
      setCatalog((prev) => ({ ...prev, entries: markCatalogUninstalled(prev.entries, plugin.name) }));
      toast({ kind: 'ok', text: '插件已卸载' });
      return true;
    } catch (e) {
      toast({ kind: 'err', text: '卸载失败：' + pluginErrorText(e) });
      return false;
    } finally {
      setBusy('');
    }
  };

  // 从官方目录安装或更新。成功返回装好的插件。
  const installEntry = async (entry) => {
    setBusy(entry.name);
    try {
      const result = await api.installCatalogPlugin(entry.key);
      const plugin = adoptInstalled(result?.plugin);
      toast({ kind: 'ok', text: result?.updated ? '插件已更新' : '插件已安装' });
      return plugin;
    } catch (e) {
      toast({ kind: 'err', text: '安装失败：' + pluginErrorText(e) });
      return null;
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
  };
}
