// Settings > 集成 > 插件:插件卡片、详情(选项 / 组成 / 兼容性 / 卸载)、添加与从 Claude Code 导入。
// 旧版 config.json 的 connectors 条目仍在页面底部显示并可开关。
// 「配置范围」选了工作区时,卡片显示该工作区的实际启用状态,开关写本机层
// (.acecode/settings.local.json);详情里可以分别设置全局 / 项目 / 本机三层。

import { useEffect, useId, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import { clsx } from '../lib/format.js';
import { normalizeConnectorList, applyConnectorToggle } from '../lib/connectors.js';
import {
  compatItemText,
  importableClaudePlugins,
  normalizePlugin,
  normalizePluginList,
  normalizeWorkspacePluginSettings,
  pluginOptionPatch,
  pluginRunsAndUrls,
  replacePlugin,
  workspaceTogglePatch,
} from '../lib/plugins.js';
import { normalizeWorkspaceList } from '../lib/skillsSettings.js';
import { observeThemeWorkshopUrl } from '../lib/themeImports.js';
import { Modal, Toggle } from './Modal.jsx';
import { RefreshIcon, VsIcon } from './Icon.jsx';
import { toast } from './Toast.jsx';

const primaryButtonClass = 'px-3 py-1 text-[12px] bg-accent text-white rounded disabled:opacity-60 shrink-0';
const secondaryButtonClass = 'px-3 py-1 text-[12px] rounded border border-border bg-surface hover:bg-surface-hi transition disabled:opacity-50 shrink-0';
const dangerButtonClass = 'px-3 py-1 text-[12px] bg-danger text-white rounded disabled:opacity-60 shrink-0';
const iconButtonClass = 'h-8 w-8 inline-flex items-center justify-center rounded-md border border-border bg-surface text-fg-2 hover:bg-surface-hi transition disabled:opacity-50';
const inputClass = 'w-full h-8 px-2 text-[12px] rounded-md border border-border bg-surface-alt text-fg outline-none focus:border-accent transition';
const selectClass = 'min-w-0 max-w-full h-8 px-2 rounded-md border border-border bg-surface-alt text-fg text-[12px] outline-none focus:border-accent';
const SOURCE_LABEL = { project: '项目设置', local: '本机设置' };

function errorText(e) {
  return e?.body?.message || e?.message || String(e);
}

function PluginIcon() {
  return (
    <div data-settings-surface="true" className="h-9 w-9 rounded-md border border-border bg-surface-alt flex items-center justify-center text-fg-2 shrink-0">
      <VsIcon name="extension" size={18} />
    </div>
  );
}

function ComponentRow({ label, items }) {
  if (!items.length) return null;
  return (
    <div className="flex gap-3 px-3.5 py-2 rounded-md bg-surface border border-border mb-2 text-[12px]">
      <div className="w-24 shrink-0 text-fg-mute">{label}</div>
      <div className="flex-1 min-w-0 break-words">{items.join('、')}</div>
    </div>
  );
}

function RunsList({ runs, urls }) {
  if (!runs.length && !urls.length) return null;
  return (
    <>
      <div className="text-[14px] font-semibold mt-6 mb-2">会运行的程序</div>
      <div className="rounded-md bg-surface border border-border px-3.5 py-2 space-y-1">
        {runs.map((run, index) => (
          <div key={`run-${index}`} className="font-mono text-[11px] break-all">{run}</div>
        ))}
        {urls.map((url, index) => (
          <div key={`url-${index}`} className="font-mono text-[11px] break-all">{url}</div>
        ))}
      </div>
    </>
  );
}

function CompatList({ plugin }) {
  const groups = [
    { key: 'needsFix', label: '需要作者修改', tone: 'text-danger' },
    { key: 'ignored', label: '已忽略', tone: 'text-fg-mute' },
    { key: 'converted', label: '已自动转换', tone: 'text-fg-mute' },
  ].filter((group) => plugin.compat[group.key].length > 0);
  if (!groups.length) return null;
  return (
    <>
      <div className="text-[14px] font-semibold mt-6 mb-2">兼容性</div>
      <div className="rounded-md bg-surface border border-border px-3.5 py-2 space-y-1.5">
        {groups.map((group) => plugin.compat[group.key].map((item, index) => (
          <div key={`${group.key}-${index}`} className="flex gap-3 text-[12px]">
            <span className={clsx('w-24 shrink-0', group.tone)}>{group.label}</span>
            <span className="flex-1 min-w-0 break-words">{compatItemText(item)}</span>
          </div>
        )))}
      </div>
    </>
  );
}

function OptionRow({ option, disabled, onChange }) {
  const [draft, setDraft] = useState(option.value ?? '');
  useEffect(() => { setDraft(option.value ?? ''); }, [option.value]);
  const commit = () => {
    if (String(draft) !== String(option.value ?? '')) onChange(option, draft);
  };
  return (
    <div className="flex items-center justify-between gap-4 px-3.5 py-2.5 rounded-md bg-surface border border-border mb-2">
      <div className="min-w-0">
        <div className="text-[13px] font-medium">{option.title}</div>
        {option.description && <div className="text-[11px] text-fg-mute mt-0.5">{option.description}</div>}
      </div>
      {option.sensitive ? (
        <span className="text-[11px] text-fg-mute shrink-0">暂不支持</span>
      ) : option.type === 'boolean' ? (
        <Toggle on={option.value === true} disabled={disabled} ariaLabel={option.title}
          onChange={(next) => onChange(option, next)} />
      ) : (
        <input
          aria-label={option.title}
          type={option.type === 'number' ? 'number' : 'text'}
          value={draft}
          disabled={disabled}
          onChange={(e) => setDraft(e.target.value)}
          onBlur={commit}
          onKeyDown={(e) => { if (e.key === 'Enter') commit(); }}
          className="w-48 h-7 px-2 text-[12px] rounded-md border border-border bg-surface-alt text-fg outline-none focus:border-accent transition"
        />
      )}
    </div>
  );
}

function LayerSelect({ label, value, disabled, onChange }) {
  const current = value === true ? 'on' : value === false ? 'off' : 'inherit';
  return (
    <div className="flex items-center justify-between gap-4 px-3.5 py-2.5 rounded-md bg-surface border border-border mb-2">
      <div className="text-[13px] font-medium min-w-0">{label}</div>
      <select aria-label={label} value={current} disabled={disabled} className={selectClass}
        onChange={(e) => onChange(e.target.value === 'on' ? true : e.target.value === 'off' ? false : null)}>
        <option value="inherit">跟随上一级</option>
        <option value="on">启用</option>
        <option value="off">停用</option>
      </select>
    </div>
  );
}

function EnableLayers({ plugin, busy, onLayer }) {
  return (
    <>
      <div className="text-[14px] font-semibold mt-6 mb-2">启用</div>
      <div className="flex items-center justify-between gap-4 px-3.5 py-2.5 rounded-md bg-surface border border-border mb-2">
        <div className="text-[13px] font-medium">全局</div>
        <Toggle on={plugin.userEnabled} disabled={!!busy} ariaLabel="全局"
          onChange={(next) => onLayer(plugin, 'user', next)} />
      </div>
      <LayerSelect label="本工作区（团队共享）" value={plugin.projectEnabled} disabled={!!busy}
        onChange={(value) => onLayer(plugin, 'project', value)} />
      <LayerSelect label="本工作区（仅自己）" value={plugin.localEnabled} disabled={!!busy}
        onChange={(value) => onLayer(plugin, 'local', value)} />
    </>
  );
}

function PluginDetail({ plugin, busy, workspace, onBack, onToggle, onLayer, onOption, onUninstall }) {
  const { runs, urls } = pluginRunsAndUrls(plugin);
  return (
    <>
      <button type="button" onClick={onBack}
        className="mb-4 inline-flex items-center gap-1 text-[12px] text-fg-mute hover:text-fg transition">
        <VsIcon name="back" size={14} />
        插件
      </button>
      <div className="flex items-start gap-3 mb-2 max-w-3xl">
        <PluginIcon />
        <div className="flex-1 min-w-0">
          <div className="flex items-baseline gap-2 min-w-0">
            <h2 className="text-xl font-bold truncate">{plugin.displayName}</h2>
            {plugin.version && <span className="text-[12px] text-fg-mute shrink-0">{plugin.version}</span>}
          </div>
          {plugin.description && <div className="text-[12px] text-fg-mute mt-1">{plugin.description}</div>}
        </div>
        <Toggle on={plugin.enabled} disabled={!!busy} ariaLabel={plugin.displayName}
          onChange={(next) => onToggle(plugin, next)} />
      </div>
      <div className="max-w-3xl">
        {workspace && <EnableLayers plugin={plugin} busy={busy} onLayer={onLayer} />}
        {plugin.options.length > 0 && (
          <>
            <div className="text-[14px] font-semibold mt-6 mb-2">选项</div>
            {plugin.options.map((option) => (
              <OptionRow key={option.key} option={option} disabled={!!busy || !(plugin.enabled || plugin.userEnabled)}
                onChange={(opt, value) => onOption(plugin, opt, value)} />
            ))}
          </>
        )}
        <div className="text-[14px] font-semibold mt-6 mb-2">组成</div>
        <ComponentRow label="技能" items={plugin.skills} />
        <ComponentRow label="命令" items={plugin.commands.map((name) => '/' + name)} />
        <ComponentRow label="钩子" items={plugin.hookEvents} />
        <ComponentRow label="MCP 服务器" items={plugin.mcp.map((server) => server.id)} />
        <ComponentRow label="特效" items={plugin.effects} />
        <ComponentRow label="子代理" items={plugin.agents} />
        <RunsList runs={runs} urls={urls} />
        <CompatList plugin={plugin} />
        <div className="mt-8">
          <button type="button" className={dangerButtonClass} disabled={!!busy} onClick={() => onUninstall(plugin)}>
            卸载
          </button>
        </div>
      </div>
    </>
  );
}

function AddPluginDialog({ onClose, onInstalled }) {
  const titleId = useId();
  const [path, setPath] = useState('');
  const [preview, setPreview] = useState(null);
  const [trustHooks, setTrustHooks] = useState(false);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');

  const inspect = async () => {
    if (!path.trim()) return;
    setBusy(true);
    setError('');
    try {
      const result = await api.inspectPlugin(path.trim());
      setPreview(normalizePlugin(result?.plugin));
    } catch (e) {
      setPreview(null);
      setError(errorText(e));
    } finally {
      setBusy(false);
    }
  };

  const install = async () => {
    setBusy(true);
    setError('');
    try {
      const result = await api.installPlugin(path.trim(), { trustHooks });
      toast({ kind: 'ok', text: result?.updated ? '插件已更新' : '插件已安装' });
      onInstalled(result?.plugin);
    } catch (e) {
      setError(errorText(e));
      setBusy(false);
    }
  };

  const { runs, urls } = preview ? pluginRunsAndUrls(preview) : { runs: [], urls: [] };
  return (
    <Modal onClose={onClose} width={560} labelledBy={titleId} dismissOnBackdrop={false}>
      <div className="p-5">
        <div id={titleId} className="text-[15px] font-semibold mb-4">添加插件</div>
        <div className="flex gap-2">
          <input
            aria-label="插件路径"
            value={path}
            placeholder="插件文件夹或 .zip 的路径"
            onChange={(e) => { setPath(e.target.value); setPreview(null); }}
            onKeyDown={(e) => { if (e.key === 'Enter' && !preview) inspect(); }}
            className={inputClass}
          />
          <button type="button" className={secondaryButtonClass} disabled={busy || !path.trim()} onClick={inspect}>检查</button>
        </div>
        {error && <div className="mt-3 text-[12px] text-danger break-words">{error}</div>}
        {preview && (
          <div className="mt-4 max-h-[50vh] overflow-y-auto">
            <div className="flex items-baseline gap-2 mb-2">
              <span className="text-[14px] font-semibold">{preview.displayName}</span>
              <span className="text-[12px] text-fg-mute">{preview.version}</span>
            </div>
            <ComponentRow label="技能" items={preview.skills} />
            <ComponentRow label="命令" items={preview.commands.map((name) => '/' + name)} />
            <ComponentRow label="钩子" items={preview.hookEvents} />
            <ComponentRow label="MCP 服务器" items={preview.mcp.map((server) => server.id)} />
            <ComponentRow label="特效" items={preview.effects} />
            <RunsList runs={runs} urls={urls} />
            <CompatList plugin={preview} />
            {preview.hookCommands.length > 0 && (
              <label className="mt-4 flex items-center gap-2 text-[12px]">
                <input type="checkbox" checked={trustHooks} onChange={(e) => setTrustHooks(e.target.checked)} />
                信任这些钩子命令
              </label>
            )}
          </div>
        )}
        <div className="mt-5 flex justify-end gap-2">
          <button type="button" className={secondaryButtonClass} onClick={onClose}>取消</button>
          <button type="button" data-ace-dialog-primary="true" className={primaryButtonClass}
            disabled={busy || !preview} onClick={install}>安装</button>
        </div>
      </div>
    </Modal>
  );
}

function ClaudeImportDialog({ onClose, onImported }) {
  const titleId = useId();
  const [items, setItems] = useState(null);
  const [selected, setSelected] = useState(() => new Set());
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');

  useEffect(() => {
    let cancelled = false;
    api.listClaudePlugins()
      .then((data) => { if (!cancelled) setItems(importableClaudePlugins(data)); })
      .catch((e) => { if (!cancelled) { setItems([]); setError(errorText(e)); } });
    return () => { cancelled = true; };
  }, []);

  const toggle = (id) => {
    setSelected((prev) => {
      const next = new Set(prev);
      if (next.has(id)) next.delete(id);
      else next.add(id);
      return next;
    });
  };

  const runImport = async () => {
    setBusy(true);
    setError('');
    try {
      const result = await api.importClaudePlugins([...selected]);
      const results = Array.isArray(result?.results) ? result.results : [];
      const failed = results.filter((item) => !item.ok);
      if (failed.length) setError(failed.map((item) => `${item.id}: ${item.message || ''}`).join('\n'));
      const imported = results.filter((item) => item.ok).map((item) => item.plugin);
      if (imported.length) {
        toast({ kind: 'ok', text: `已导入 ${imported.length} 个插件` });
        onImported(imported, failed.length === 0);
      }
    } catch (e) {
      setError(errorText(e));
    } finally {
      setBusy(false);
    }
  };

  return (
    <Modal onClose={onClose} width={520} labelledBy={titleId} dismissOnBackdrop={false}>
      <div className="p-5">
        <div id={titleId} className="text-[15px] font-semibold mb-4">从 Claude Code 导入</div>
        {items === null ? (
          <div className="text-[12px] text-fg-mute"><span className="ace-spinner mr-2" />加载中</div>
        ) : items.length === 0 ? (
          <div className="text-[12px] text-fg-mute">Claude Code 里没有已安装的插件</div>
        ) : (
          <div className="max-h-[45vh] overflow-y-auto space-y-1">
            {items.map((item) => {
              const unavailable = !item.exists || item.imported;
              return (
                <label key={item.id} className={clsx(
                  'flex items-center gap-2 px-3 py-2 rounded-md border border-border bg-surface text-[12px]',
                  unavailable && 'opacity-60',
                )}>
                  <input type="checkbox" disabled={unavailable || busy} checked={selected.has(item.id)}
                    onChange={() => toggle(item.id)} />
                  <span className="flex-1 min-w-0 truncate">{item.id}</span>
                  <span className="text-fg-mute shrink-0">
                    {item.imported ? '已导入' : !item.exists ? '文件夹不存在' : item.version}
                  </span>
                </label>
              );
            })}
          </div>
        )}
        {error && <div className="mt-3 text-[12px] text-danger whitespace-pre-wrap break-words">{error}</div>}
        <div className="mt-5 flex justify-end gap-2">
          <button type="button" className={secondaryButtonClass} onClick={onClose}>取消</button>
          <button type="button" data-ace-dialog-primary="true" className={primaryButtonClass}
            disabled={busy || selected.size === 0} onClick={runImport}>导入</button>
        </div>
      </div>
    </Modal>
  );
}

function UninstallDialog({ plugin, onClose, onConfirm }) {
  const titleId = useId();
  const [purge, setPurge] = useState(false);
  return (
    <Modal onClose={onClose} width={420} labelledBy={titleId}>
      <div className="p-4">
        <div id={titleId} className="text-[14px] font-semibold mb-3">{`卸载 ${plugin.displayName}?`}</div>
        <label className="flex items-center gap-2 text-[12px] mb-4">
          <input type="checkbox" checked={purge} onChange={(e) => setPurge(e.target.checked)} />
          同时删除插件数据
        </label>
        <div className="flex justify-end gap-2">
          <button type="button" className={secondaryButtonClass} onClick={onClose}>取消</button>
          <button type="button" data-ace-dialog-primary="true" className={dangerButtonClass}
            onClick={() => onConfirm(plugin, purge)}>卸载</button>
        </div>
      </div>
    </Modal>
  );
}

function LegacyConnectors({ connectors, savingId, onToggle }) {
  if (!connectors.length) return null;
  return (
    <>
      <div className="text-[14px] font-semibold mt-8 mb-3">旧式集成</div>
      <div className="space-y-2 max-w-5xl">
        {connectors.map((connector) => (
          <div key={connector.id} className="flex items-start gap-3 rounded-lg border border-border bg-surface px-4 py-3">
            <PluginIcon />
            <div className="flex-1 min-w-0">
              <div className="text-[13px] text-fg truncate">{connector.name || connector.id}</div>
              {connector.description && (
                <div className="mt-1 text-[11px] text-fg-mute break-words">{connector.description}</div>
              )}
            </div>
            <Toggle on={connector.enabled} disabled={!!savingId} ariaLabel={connector.name || connector.id}
              onChange={(next) => onToggle(connector, next)} />
          </div>
        ))}
      </div>
    </>
  );
}

export function PluginsSettings() {
  const [workspace, setWorkspace] = useState('');
  const [workspaces, setWorkspaces] = useState([]);
  const [workspaceSettings, setWorkspaceSettings] = useState(null);
  const [plugins, setPlugins] = useState([]);
  const [connectors, setConnectors] = useState([]);
  const [loading, setLoading] = useState(true);
  const [busy, setBusy] = useState('');
  const [error, setError] = useState('');
  const [selectedName, setSelectedName] = useState('');
  const [dialog, setDialog] = useState(null);
  const [marketUrl, setMarketUrl] = useState('');
  const loadRevision = useRef(0);

  // 切换配置范围时旧请求可能晚到,只采用最后一次的结果。
  const load = async () => {
    const revision = ++loadRevision.current;
    setLoading(true);
    setError('');
    try {
      const [pluginData, connectorData] = await Promise.all([
        api.listPlugins(workspace),
        api.getConnectors().catch(() => ({ connectors: [] })),
      ]);
      if (revision !== loadRevision.current) return;
      setPlugins(normalizePluginList(pluginData));
      setWorkspaceSettings(normalizeWorkspacePluginSettings(pluginData));
      setConnectors(normalizeConnectorList(connectorData));
    } catch (e) {
      if (revision === loadRevision.current) setError(errorText(e));
    } finally {
      if (revision === loadRevision.current) setLoading(false);
    }
  };

  useEffect(() => { load(); }, [workspace]);

  useEffect(() => {
    let cancelled = false;
    api.listWorkspaces().then((rows) => {
      if (!cancelled) setWorkspaces(normalizeWorkspaceList(rows));
    }).catch(() => {});
    return () => { cancelled = true; };
  }, []);

  // 插件市场是主题工坊网站的一个页签,地址跟着更新源走。
  useEffect(() => observeThemeWorkshopUrl({
    loadConfig: () => api.getUpgradeConfig(),
    onUrl: (url) => setMarketUrl(url ? url + '#plugins' : ''),
    onError: () => setMarketUrl(''),
  }), []);

  const updatePlugin = async (plugin, patch, okText) => {
    setBusy(plugin.name);
    try {
      const result = await api.updatePlugin(plugin.name, patch, workspace);
      if (result?.plugin) setPlugins((prev) => replacePlugin(prev, result.plugin));
      if (okText) toast({ kind: 'ok', text: okText });
    } catch (e) {
      toast({ kind: 'err', text: '保存失败：' + errorText(e) });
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
    setDialog(null);
    setBusy(plugin.name);
    try {
      await api.uninstallPlugin(plugin.name, purge);
      setPlugins((prev) => prev.filter((p) => p.name !== plugin.name));
      setSelectedName('');
      toast({ kind: 'ok', text: '插件已卸载' });
    } catch (e) {
      toast({ kind: 'err', text: '卸载失败：' + errorText(e) });
    } finally {
      setBusy('');
    }
  };

  const toggleConnector = async (connector, enabled) => {
    const before = connectors;
    const next = applyConnectorToggle(connectors, connector.id, enabled);
    setConnectors(next);
    setBusy(connector.id);
    try {
      setConnectors(normalizeConnectorList(await api.setConnectors({ connectors: next })));
    } catch (e) {
      setConnectors(before);
      toast({ kind: 'err', text: '保存失败：' + errorText(e) });
    } finally {
      setBusy('');
    }
  };

  const selected = plugins.find((p) => p.name === selectedName);
  if (selected) {
    return (
      <>
        <PluginDetail plugin={selected} busy={busy} workspace={workspace}
          onBack={() => setSelectedName('')}
          onToggle={togglePlugin}
          onLayer={setLayer}
          onOption={setOption}
          onUninstall={(plugin) => setDialog({ kind: 'uninstall', plugin })} />
        {dialog?.kind === 'uninstall' && (
          <UninstallDialog plugin={dialog.plugin} onClose={() => setDialog(null)} onConfirm={uninstall} />
        )}
      </>
    );
  }

  return (
    <>
      <div className="flex items-start justify-between gap-4 mb-5">
        <h2 className="text-xl font-bold">插件</h2>
        <div className="flex items-center gap-2">
          {marketUrl && (
            <a className={secondaryButtonClass} href={marketUrl} target="_blank" rel="noopener noreferrer">插件市场</a>
          )}
          <button type="button" className={secondaryButtonClass} onClick={() => setDialog({ kind: 'claude' })}>
            从 Claude Code 导入
          </button>
          <button type="button" className={primaryButtonClass} onClick={() => setDialog({ kind: 'add' })}>
            添加插件
          </button>
          <button type="button" onClick={load} disabled={loading} aria-label="刷新" className={iconButtonClass}>
            <RefreshIcon size={15} className={clsx(loading && 'animate-spin')} />
          </button>
        </div>
      </div>

      <label className="flex flex-wrap items-center gap-3 mb-3 text-[13px]">
        <span>配置范围</span>
        <select
          aria-label="插件配置范围"
          value={workspace}
          disabled={loading || !!busy}
          onChange={(event) => setWorkspace(event.target.value)}
          className={selectClass}
        >
          <option value="">全局（所有项目）</option>
          {workspaces.map((ws) => <option key={ws.hash} value={ws.hash}>{ws.name || ws.cwd}</option>)}
        </select>
      </label>
      {workspace && workspaceSettings?.missing.length > 0 && (
        <div className="mb-3 text-[12px] text-fg-mute break-words">
          {`这个工作区启用了未安装的插件：${workspaceSettings.missing.join('、')}`}
        </div>
      )}

      {error && (
        <div className="mb-3 px-3 py-2 rounded-md border border-danger bg-surface text-danger text-[12px]">{error}</div>
      )}

      {loading ? (
        <div className="px-3.5 py-8 rounded-md bg-surface border border-border text-[12px] text-fg-mute text-center">
          <span className="ace-spinner mr-2" /> 加载中
        </div>
      ) : plugins.length === 0 ? (
        <div className="rounded-lg border border-border bg-surface px-4 py-4 max-w-3xl text-[13px] text-fg">暂无插件</div>
      ) : (
        <div className="grid grid-cols-1 sm:grid-cols-2 gap-3 max-w-5xl">
          {plugins.map((plugin) => (
            <div
              key={plugin.name}
              role="button"
              tabIndex={0}
              onClick={() => setSelectedName(plugin.name)}
              onKeyDown={(e) => {
                if (e.target !== e.currentTarget) return;
                if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); setSelectedName(plugin.name); }
              }}
              className="flex items-start gap-3 rounded-lg border border-border bg-surface px-4 py-3 cursor-pointer hover:bg-surface-hi transition"
            >
              <PluginIcon />
              <div className="flex-1 min-w-0">
                <div className="flex items-baseline gap-2 min-w-0">
                  <span className="text-[13px] font-medium truncate">{plugin.displayName}</span>
                  {plugin.version && <span className="text-[11px] text-fg-mute shrink-0">{plugin.version}</span>}
                  {workspace && SOURCE_LABEL[plugin.enabledSource] && (
                    <span className="text-[11px] text-fg-mute shrink-0">{SOURCE_LABEL[plugin.enabledSource]}</span>
                  )}
                </div>
                {plugin.description && (
                  <div className="mt-1 text-[11px] text-fg-mute line-clamp-2">{plugin.description}</div>
                )}
              </div>
              <div onClick={(e) => e.stopPropagation()} onKeyDown={(e) => e.stopPropagation()}>
                <Toggle on={plugin.enabled} disabled={busy === plugin.name} ariaLabel={plugin.displayName}
                  onChange={(next) => togglePlugin(plugin, next)} />
              </div>
            </div>
          ))}
        </div>
      )}

      <LegacyConnectors connectors={connectors} savingId={busy} onToggle={toggleConnector} />

      {dialog?.kind === 'add' && (
        <AddPluginDialog
          onClose={() => setDialog(null)}
          onInstalled={(plugin) => {
            setDialog(null);
            if (plugin) setPlugins((prev) => replacePlugin(prev, plugin));
          }}
        />
      )}
      {dialog?.kind === 'claude' && (
        <ClaudeImportDialog
          onClose={() => setDialog(null)}
          onImported={(imported, close) => {
            setPlugins((prev) => imported.reduce((list, plugin) => replacePlugin(list, plugin), prev));
            if (close) setDialog(null);
          }}
        />
      )}
    </>
  );
}
