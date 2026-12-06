// 设置页为共用插件管理界面提供工作区范围、旧式集成和窗口层级。

import { useEffect, useState } from 'react';
import { api } from '../lib/api.js';
import { normalizeConnectorList, applyConnectorToggle } from '../lib/connectors.js';
import { normalizeWorkspaceList } from '../lib/skillsSettings.js';
import { Toggle } from './Modal.jsx';
import { PluginManager } from './PluginsPage.jsx';
import { PLUGIN_SETTINGS_LAYERS, PluginIcon, PluginLayerContext, SectionHeader } from './PluginParts.jsx';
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

export function PluginsSettings({ onCreateWithChat }) {
  const [workspace, setWorkspace] = useState('');
  const [workspaces, setWorkspaces] = useState([]);
  const data = usePluginsData({ workspace });
  const [connectors, setConnectors] = useState([]);
  const [connectorBusy, setConnectorBusy] = useState('');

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

  const scopeSelector = (
    <select aria-label="插件配置范围" value={workspace} disabled={data.loading || !!data.busy}
      onChange={(event) => setWorkspace(event.target.value)} className={selectClass}>
      <option value="">全局（所有项目）</option>
      {workspaces.map((ws) => <option key={ws.hash} value={ws.hash}>{ws.name || ws.cwd}</option>)}
    </select>
  );
  return (
    <PluginLayerContext.Provider value={PLUGIN_SETTINGS_LAYERS}>
      <PluginManager data={data} workspace={workspace} scopeSelector={scopeSelector} onCreateWithChat={onCreateWithChat}>
        <LegacyConnectors connectors={connectors} savingId={connectorBusy} onToggle={toggleConnector} />
      </PluginManager>
    </PluginLayerContext.Provider>
  );
}
