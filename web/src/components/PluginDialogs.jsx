// 插件页的对话框:上传(本地文件夹或 .zip)、从 Claude Code 导入、卸载确认、
// 官方插件安装确认(带 MCP 服务器的插件才弹)、安装后的钩子信任确认。

import { useEffect, useId, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import { clsx } from '../lib/format.js';
import { pickPreviewFile } from '../lib/desktopPreviewFilePicker.js';
import { compatItemText, importableClaudePlugins, normalizePlugin, pluginRunsAndUrls } from '../lib/plugins.js';
import { pickWorkspaceFolder } from '../lib/workspaceFolderPicker.js';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { Modal } from './Modal.jsx';
import { VsIcon } from './Icon.jsx';
import { primaryButtonClass, secondaryButtonClass, dangerButtonClass, usePluginLayers } from './PluginParts.jsx';
import { pluginErrorText } from './usePluginsData.js';
import { toast } from './Toast.jsx';

const inputClass = 'w-full h-8 px-2 text-[12px] rounded-md border border-border bg-surface-alt text-fg outline-none focus:border-accent transition';
const MENU_ITEM_CLASS = 'w-full h-8 px-2 rounded-md flex items-center gap-2 text-[13px] text-fg-2 hover:bg-surface-hi hover:text-fg transition text-left';

export function ComponentRow({ label, items }) {
  if (!items.length) return null;
  return (
    <div className="flex gap-3 px-3.5 py-2 rounded-md bg-surface border border-border mb-2 text-[12px]">
      <div className="w-24 shrink-0 text-fg-mute">{label}</div>
      <div className="flex-1 min-w-0 break-words">{items.join('、')}</div>
    </div>
  );
}

export function RunsList({ runs, urls, title = '会运行的程序' }) {
  if (!runs.length && !urls.length) return null;
  return (
    <>
      <div className="text-[14px] font-semibold mt-6 mb-2">{title}</div>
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

export function CompatList({ plugin }) {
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

// 「浏览」:文件夹(原生目录对话框,没有桌面壳时走网页选择器)或 .zip 文件。
function BrowseButton({ disabled, onPicked }) {
  const layers = usePluginLayers();
  const anchorRef = useRef(null);
  const [open, setOpen] = useState(false);
  const pick = async (kind) => {
    setOpen(false);
    try {
      const path = kind === 'folder'
        ? await pickWorkspaceFolder({ api })
        : (await pickPreviewFile('', { api }))?.path;
      if (path) onPicked(path);
    } catch (e) {
      toast({ kind: 'err', text: pluginErrorText(e) });
    }
  };
  return (
    <>
      <button ref={anchorRef} type="button" disabled={disabled} aria-haspopup="menu" aria-expanded={open ? 'true' : 'false'}
        className={clsx(secondaryButtonClass, 'inline-flex items-center gap-1')} onClick={() => setOpen((value) => !value)}>
        浏览
        <VsIcon name="expandDown" size={12} />
      </button>
      {open && (
        <AnchoredMenu anchorRef={anchorRef} onClose={() => setOpen(false)} width={180} align="end" role="menu"
          aria-label="浏览" className={clsx(layers.dialogMenu, 'rounded-lg border border-border bg-surface p-1 ace-shadow-lg')}>
          <button type="button" role="menuitem" className={MENU_ITEM_CLASS} onClick={() => pick('folder')}>
            <VsIcon name="folder" size={15} />
            文件夹
          </button>
          <button type="button" role="menuitem" className={MENU_ITEM_CLASS} onClick={() => pick('zip')}>
            <VsIcon name="file" size={15} />
            .zip 文件
          </button>
        </AnchoredMenu>
      )}
    </>
  );
}

export function UploadPluginDialog({ onClose, onInstalled }) {
  const layers = usePluginLayers();
  const titleId = useId();
  const [path, setPath] = useState('');
  const [preview, setPreview] = useState(null);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');

  const inspect = async (target = path) => {
    const value = String(target || '').trim();
    if (!value) return;
    setBusy(true);
    setError('');
    try {
      const result = await api.inspectPlugin(value);
      setPreview(normalizePlugin(result?.plugin));
    } catch (e) {
      setPreview(null);
      setError(pluginErrorText(e));
    } finally {
      setBusy(false);
    }
  };

  const install = async () => {
    setBusy(true);
    setError('');
    try {
      const result = await api.installPlugin(path.trim());
      toast({ kind: 'ok', text: result?.updated ? '插件已更新' : '插件已安装' });
      onInstalled(result?.plugin);
    } catch (e) {
      setError(pluginErrorText(e));
      setBusy(false);
    }
  };

  const { runs, urls } = preview ? pluginRunsAndUrls(preview) : { runs: [], urls: [] };
  return (
    <Modal onClose={onClose} width={560} labelledBy={titleId} dismissOnBackdrop={false} layerClassName={layers.dialog}>
      <div className="p-5">
        <div id={titleId} className="text-[15px] font-semibold mb-4">上传插件</div>
        <div className="flex gap-2">
          <input
            aria-label="插件路径"
            value={path}
            placeholder="插件文件夹或 .zip 的路径"
            onChange={(e) => { setPath(e.target.value); setPreview(null); }}
            onKeyDown={(e) => { if (e.key === 'Enter' && !preview) inspect(); }}
            className={inputClass}
          />
          <BrowseButton disabled={busy} onPicked={(picked) => { setPath(picked); setPreview(null); inspect(picked); }} />
          <button type="button" className={secondaryButtonClass} disabled={busy || !path.trim()} onClick={() => inspect()}>检查</button>
        </div>
        {error && <div className="mt-3 text-[12px] text-danger break-words">{error}</div>}
        {busy && !preview && !error && (
          <div className="mt-3 text-[12px] text-fg-mute"><span className="ace-spinner mr-2" />检查中</div>
        )}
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
            <ComponentRow label="消息通道" items={preview.channels.map((channel) => channel.label)} />
            <RunsList runs={runs} urls={urls} />
            <CompatList plugin={preview} />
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

export function ClaudeImportDialog({ onClose, onImported }) {
  const layers = usePluginLayers();
  const titleId = useId();
  const [items, setItems] = useState(null);
  const [selected, setSelected] = useState(() => new Set());
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');

  useEffect(() => {
    let cancelled = false;
    api.listClaudePlugins()
      .then((data) => { if (!cancelled) setItems(importableClaudePlugins(data)); })
      .catch((e) => { if (!cancelled) { setItems([]); setError(pluginErrorText(e)); } });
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
      setError(pluginErrorText(e));
    } finally {
      setBusy(false);
    }
  };

  return (
    <Modal onClose={onClose} width={520} labelledBy={titleId} dismissOnBackdrop={false} layerClassName={layers.dialog}>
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

export function RemovePluginDialog({ plugin, onClose, onConfirm }) {
  const layers = usePluginLayers();
  const titleId = useId();
  const [purge, setPurge] = useState(false);
  return (
    <Modal onClose={onClose} width={420} labelledBy={titleId} layerClassName={layers.dialog}>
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

// 装好的插件带钩子时当场问一次:列出真实命令,用户点「信任」之后这些钩子才会运行。
// 选「暂不信任」插件照常可用,钩子留在待信任,之后在插件详情里随时可以信任。
export function TrustHooksDialog({ plugin, busy = false, onClose, onTrust }) {
  const layers = usePluginLayers();
  const titleId = useId();
  return (
    <Modal onClose={onClose} width={520} labelledBy={titleId} dismissOnBackdrop={false} layerClassName={layers.dialog}>
      <div className="p-5" data-plugin-trust-hooks={plugin.name}>
        <div id={titleId} className="text-[15px] font-semibold mb-3">{`信任 ${plugin.displayName} 的钩子?`}</div>
        <ComponentRow label="触发时机" items={plugin.hookEvents} />
        <div className="max-h-[40vh] overflow-y-auto rounded-md bg-surface border border-border px-3.5 py-2 space-y-1">
          {plugin.hookCommands.map((command, index) => (
            <div key={index} className="font-mono text-[11px] break-all">{command}</div>
          ))}
        </div>
        <div className="mt-5 flex justify-end gap-2">
          <button type="button" className={secondaryButtonClass} disabled={busy} onClick={onClose}>暂不信任</button>
          <button type="button" data-ace-dialog-primary="true" className={primaryButtonClass}
            disabled={busy} onClick={() => onTrust(plugin)}>信任</button>
        </div>
      </div>
    </Modal>
  );
}

// 设置页按钮第一次运行插件里的程序前问一次(插件升级后命令变了再问):列出实际要运行的命令。
export function ActionTrustDialog({ plugin, action, command, busy = false, onClose, onRun }) {
  const layers = usePluginLayers();
  const titleId = useId();
  return (
    <Modal onClose={onClose} width={520} labelledBy={titleId} dismissOnBackdrop={false} layerClassName={layers.dialog}>
      <div className="p-5" data-plugin-action-trust={`${plugin.name}:${action.id}`}>
        <div id={titleId} className="text-[15px] font-semibold mb-3">{`运行 ${plugin.displayName} 的「${action.title}」?`}</div>
        <div className="max-h-[40vh] overflow-y-auto rounded-md bg-surface border border-border px-3.5 py-2">
          <div className="font-mono text-[11px] break-all">{command}</div>
        </div>
        <div className="mt-5 flex justify-end gap-2">
          <button type="button" className={secondaryButtonClass} disabled={busy} onClick={onClose}>取消</button>
          <button type="button" data-ace-dialog-primary="true" className={primaryButtonClass}
            disabled={busy} onClick={onRun}>运行</button>
        </div>
      </div>
    </Modal>
  );
}

// 官方插件带 MCP 服务器时,安装前说清楚它会做什么(MCP 服务器一装上就会启动)。
export function CatalogInstallDialog({ entry, onClose, onConfirm }) {
  const layers = usePluginLayers();
  const titleId = useId();
  return (
    <Modal onClose={onClose} width={460} labelledBy={titleId} layerClassName={layers.dialog}>
      <div className="p-5">
        <div id={titleId} className="text-[15px] font-semibold mb-3">{`安装 ${entry.displayName}?`}</div>
        <div className="text-[12px] text-fg-2 mb-3">这个插件会在本机运行程序。</div>
        <ComponentRow label="钩子" items={entry.components.hooks} />
        <ComponentRow label="MCP 服务器" items={entry.components.mcp} />
        <div className="mt-5 flex justify-end gap-2">
          <button type="button" className={secondaryButtonClass} onClick={onClose}>取消</button>
          <button type="button" data-ace-dialog-primary="true" className={primaryButtonClass}
            onClick={() => onConfirm(entry)}>安装</button>
        </div>
      </div>
    </Modal>
  );
}
