// 设置 > 集成 > 插件:只列你的插件,按状态分组(需要处理 / 本工作区 / 已启用 / 未启用),
// 与侧栏「插件」主页面共用行、详情与对话框部件(照 Claude 桌面版设置里的插件页)。
// 添加与官方插件在主页面。旧版 config.json 的 connectors 条目仍在底部显示并可开关。
// 「配置范围」选了工作区时,行上显示该工作区的实际启用状态,开关写本机层
// (.acecode/settings.local.json);详情的「设置」页签里可以分别设置全局 / 项目 / 本机三层。

import { useEffect, useState } from 'react';
import { api } from '../lib/api.js';
import { normalizeConnectorList, applyConnectorToggle } from '../lib/connectors.js';
import { catalogEntryFor, filterPlugins, groupYourPlugins } from '../lib/pluginsPage.js';
import { normalizeWorkspaceList } from '../lib/skillsSettings.js';
import { Toggle } from './Modal.jsx';
import { RemovePluginDialog } from './PluginDialogs.jsx';
import { PluginDetailView } from './PluginDetailView.jsx';
import { PLUGIN_SETTINGS_LAYERS, PluginIcon, PluginLayerContext, PluginRow, SectionHeader, secondaryButtonClass } from './PluginParts.jsx';
import { PluginSearchBar } from './PluginSearchBar.jsx';
import { toast } from './Toast.jsx';
import { pluginErrorText, usePluginsData } from './usePluginsData.js';

const selectClass = 'min-w-0 max-w-[240px] h-8 px-2 rounded-md border border-border bg-surface-alt text-fg text-[12px] outline-none focus:border-accent';

function LegacyConnectors({ connectors, savingId, onToggle }) {
  if (!connectors.length) return null;
  return (
    <section className="mt-8">
      <SectionHeader title="旧式集成" count={connectors.length} />
      {connectors.map((connector) => (
        <div key={connector.id} className="flex items-center gap-3 rounded-lg px-3 py-2.5">
          <PluginIcon />
          <div className="flex-1 min-w-0">
            <div className="text-[13px] font-medium text-fg truncate">{connector.name || connector.id}</div>
            {connector.description && (
              <div className="text-[12px] text-fg-mute truncate">{connector.description}</div>
            )}
          </div>
          <Toggle on={connector.enabled} disabled={!!savingId} ariaLabel={connector.name || connector.id}
            onChange={(next) => onToggle(connector, next)} />
        </div>
      ))}
    </section>
  );
}

export function PluginsSettings(props) {
  return (
    <PluginLayerContext.Provider value={PLUGIN_SETTINGS_LAYERS}>
      <PluginsSettingsBody {...props} />
    </PluginLayerContext.Provider>
  );
}

function PluginsSettingsBody({ onBrowsePlugins = null }) {
  const [workspace, setWorkspace] = useState('');
  const [workspaces, setWorkspaces] = useState([]);
  const data = usePluginsData({ workspace });
  const [connectors, setConnectors] = useState([]);
  const [connectorBusy, setConnectorBusy] = useState('');
  const [query, setQuery] = useState('');
  const [type, setType] = useState('all');
  const [selectedName, setSelectedName] = useState('');
  const [removing, setRemoving] = useState(null);

  useEffect(() => {
    let cancelled = false;
    api.listWorkspaces().then((rows) => {
      if (!cancelled) setWorkspaces(normalizeWorkspaceList(rows));
    }).catch(() => {});
    api.getConnectors().then((rows) => {
      if (!cancelled) setConnectors(normalizeConnectorList(rows));
    }).catch(() => {});
    return () => { cancelled = true; };
  }, []);

  const toggleConnector = async (connector, enabled) => {
    const before = connectors;
    const next = applyConnectorToggle(connectors, connector.id, enabled);
    setConnectors(next);
    setConnectorBusy(connector.id);
    try {
      setConnectors(normalizeConnectorList(await api.setConnectors({ connectors: next })));
    } catch (e) {
      setConnectors(before);
      toast({ kind: 'err', text: '保存失败：' + pluginErrorText(e) });
    } finally {
      setConnectorBusy('');
    }
  };

  const remove = async (plugin, purge) => {
    setRemoving(null);
    if (await data.uninstall(plugin, purge)) setSelectedName('');
  };

  const selected = data.plugins.find((p) => p.name === selectedName);
  if (selected) {
    return (
      <>
        <PluginDetailView plugin={selected} entry={catalogEntryFor(selected, data.catalog.entries)}
          workspace={workspace} busy={data.busy}
          onBack={() => setSelectedName('')}
          onToggle={data.togglePlugin}
          onLayer={data.setLayer}
          onOption={data.setOption}
          onRemove={setRemoving}
          onInstall={data.installEntry} />
        {removing && <RemovePluginDialog plugin={removing} onClose={() => setRemoving(null)} onConfirm={remove} />}
      </>
    );
  }

  const filtered = !!query.trim() || type !== 'all';
  const groups = groupYourPlugins(filterPlugins(data.plugins, { query, type }), { workspace });
  const rowHandlers = {
    busy: data.busy,
    update: null,
    onOpen: (plugin) => setSelectedName(plugin.name),
    onToggle: data.togglePlugin,
    onUpdate: data.installEntry,
    onRemove: setRemoving,
  };

  return (
    <>
      <h2 className="text-xl font-bold mb-5">插件</h2>
      <PluginSearchBar query={query} type={type} onQuery={setQuery} onType={setType}
        refreshing={data.loading} onRefresh={data.reload}>
        <select aria-label="插件配置范围" value={workspace} disabled={data.loading || !!data.busy}
          onChange={(event) => setWorkspace(event.target.value)} className={selectClass}>
          <option value="">全局（所有项目）</option>
          {workspaces.map((ws) => <option key={ws.hash} value={ws.hash}>{ws.name || ws.cwd}</option>)}
        </select>
      </PluginSearchBar>
      {workspace && data.workspaceSettings?.missing.length > 0 && (
        <div className="mt-3 text-[12px] text-fg-mute break-words">
          {`这个工作区启用了未安装的插件：${data.workspaceSettings.missing.join('、')}`}
        </div>
      )}
      {data.error && (
        <div className="mt-3 px-3 py-2 rounded-md border border-danger bg-surface text-danger text-[12px]">{data.error}</div>
      )}

      {data.loading && !data.plugins.length ? (
        <div className="mt-6 px-3 py-4 text-[12px] text-fg-mute"><span className="ace-spinner mr-2" />加载中</div>
      ) : groups.length === 0 ? (
        <div className="mt-6 flex items-center justify-between gap-3 rounded-lg border border-border px-4 py-3 text-[13px]">
          <span className="text-fg-mute">{filtered ? '没有匹配的插件' : '还没有安装插件'}</span>
          {!filtered && onBrowsePlugins && (
            <button type="button" className={secondaryButtonClass} onClick={onBrowsePlugins}>浏览插件</button>
          )}
        </div>
      ) : (
        groups.map((group) => (
          <section key={group.id} className="mt-6">
            <SectionHeader title={group.title} count={group.items.length} />
            {group.items.map((plugin) => (
              <PluginRow key={plugin.name} plugin={plugin} {...rowHandlers} />
            ))}
          </section>
        ))
      )}

      <LegacyConnectors connectors={connectors} savingId={connectorBusy} onToggle={toggleConnector} />
      {removing && <RemovePluginDialog plugin={removing} onClose={() => setRemoving(null)} onConfirm={remove} />}
    </>
  );
}
