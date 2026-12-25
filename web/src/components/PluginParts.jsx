// 插件页的公共部件:图标块、分组标题、「你的插件」行、更多菜单、官方插件卡片。
// 行与卡片的结构照 Claude 桌面版插件页:行尾的启停按钮悬停 / 聚焦时才出现,
// 已停用的插件直接露出「启用」;卡片右侧一个「+」,装好后变成对勾。

import { createContext, useContext, useEffect, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import { clsx } from '../lib/format.js';
import { createPluginIconCache } from '../lib/pluginIcon.js';
import { catalogSubtitle, isOfficialPlugin, pluginHooksPending, pluginNeedsAttention, pluginSubtitle } from '../lib/pluginsPage.js';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { VsIcon } from './Icon.jsx';
import { NewDot } from './PluginNewsDot.jsx';

export const primaryButtonClass = 'h-7 px-3 text-[12px] font-medium bg-accent text-white rounded-md disabled:opacity-60 shrink-0';
export const secondaryButtonClass = 'h-7 px-3 text-[12px] rounded-md border border-border bg-surface hover:bg-surface-hi transition disabled:opacity-50 shrink-0';
export const dangerButtonClass = 'h-7 px-3 text-[12px] bg-danger text-white rounded-md disabled:opacity-60 shrink-0';
const ghostIconButtonClass = 'h-7 w-7 inline-flex items-center justify-center rounded-md text-fg-mute hover:bg-surface-hi hover:text-fg transition disabled:opacity-50 shrink-0';
const MENU_ITEM_CLASS = 'w-full h-8 px-2 rounded-md flex items-center gap-2 text-[13px] text-fg-2 hover:bg-surface-hi hover:text-fg transition text-left disabled:opacity-50 disabled:cursor-default';

// 对话框和菜单都挂到 body 上:主页面用默认层级;设置窗口自己在 z-[300],
// 在里面打开的对话框与菜单要更高(PluginsSettings 提供)。
export const PLUGIN_PAGE_LAYERS = Object.freeze({ dialog: 'z-[200]', menu: 'z-50', dialogMenu: 'z-[210]' });
export const PLUGIN_SETTINGS_LAYERS = Object.freeze({ dialog: 'z-[310]', menu: 'z-[320]', dialogMenu: 'z-[330]' });
export const PluginLayerContext = createContext(PLUGIN_PAGE_LAYERS);
export const usePluginLayers = () => useContext(PluginLayerContext);

const pluginIcons = createPluginIconCache({ read: (name, version) => api.readPluginIcon(name, version) });
// 目录的包摘要与已安装文件的指纹分别缓存，两份插件可能不是同一版本。
const catalogIcons = createPluginIconCache({ read: (_, key) => api.readCatalogPluginIcon(key) });

export const pluginIconBoxClass = 'h-[42px] w-[42px] rounded-xl';

// 返回图标地址;没有图标、取不到时是空串,还没有结果时是 null。
function usePluginIconUrl(cache, name, version, target) {
  const [loaded, setLoaded] = useState(null);
  useEffect(() => {
    if (!version || !name) return undefined;
    let active = true;
    const load = () => cache.load(name, version).then((url) => {
      if (active) setLoaded({ cache, name, version, url });
    });
    // 目录可能很长，只向工坊请求即将进入视野的图标。
    let observer;
    if (cache === catalogIcons && !cache.peek(name, version) && typeof IntersectionObserver === 'function') {
      observer = new IntersectionObserver(([entry]) => {
        if (!active || !entry.isIntersecting) return;
        observer.disconnect();
        load();
      }, { rootMargin: '160px' });
      observer.observe(target.current);
    } else load();
    return () => { active = false; observer?.disconnect(); };
  }, [cache, name, version, target]);
  if (!version || !name) return '';
  return loaded?.cache === cache && loaded.name === name && loaded.version === version
    ? loaded.url : cache.peek(name, version) || null;
}

// 插件自带图标时画它自己的,没有或图坏了时画插头;还在取时只留底块,不先闪一下插头。
// isNew:官方目录里新上架、用户这次进页面才看到的插件,右上角画红点。
export function PluginIcon({ plugin, entry, large = false, isNew = false }) {
  const target = useRef(null);
  const name = plugin?.name || entry?.name || '';
  const catalogKey = !plugin?.icon && entry?.hasIcon ? entry.key : '';
  const url = usePluginIconUrl(catalogKey ? catalogIcons : pluginIcons, name, catalogKey || plugin?.icon || '', target);
  const [brokenUrl, setBrokenUrl] = useState('');
  const own = !!url && url !== brokenUrl;
  const loading = url === null;
  return (
    <span ref={target} className={clsx(
      'pointer-events-none relative flex shrink-0 items-center justify-center',
      large ? 'h-[66px] w-[66px] rounded-2xl' : pluginIconBoxClass,
      loading ? 'bg-surface-hi' : !own && 'border border-border bg-surface text-fg-mute',
    )}>
      {own && <img src={url} alt="" draggable="false" data-plugin-icon={name} onError={() => setBrokenUrl(url)}
        className={clsx('h-full w-full object-contain', large ? 'rounded-2xl' : 'rounded-xl')} />}
      {!own && !loading && <VsIcon name="plug" size={large ? 33 : 24} />}
      {isNew && <NewDot label="新插件" className="-top-1 -right-1" />}
    </span>
  );
}

export function OfficialMark() {
  return (
    <span role="img" aria-label="官方" title="官方" className="inline-flex shrink-0 text-fg-mute">
      <VsIcon name="StatusOK" size={13} />
    </span>
  );
}

export function Badge({ tone = 'neutral', children }) {
  return (
    <span className={clsx(
      'inline-flex shrink-0 items-center h-5 px-1.5 rounded-full text-[11px] font-medium',
      tone === 'warn' ? 'bg-warn-bg text-warn' : tone === 'accent' ? 'bg-accent-bg text-accent' : 'bg-surface-hi text-fg-mute',
    )}>
      {children}
    </span>
  );
}

export function SectionHeader({ title, count, onShowAll, children }) {
  return (
    <div className="flex min-h-7 items-center justify-between gap-3 mb-1">
      <div className="flex min-w-0 items-center gap-2">
        <h2 className="m-0 truncate text-[15px] font-semibold text-fg">{title}</h2>
        {Number.isFinite(count) && <span className="text-[12px] text-fg-mute tabular-nums">{count}</span>}
      </div>
      <div className="flex shrink-0 items-center gap-2">
        {children}
        {onShowAll && (
          <button type="button" onClick={onShowAll}
            className="inline-flex h-7 items-center gap-1 rounded-md px-2 text-[12px] text-fg-2 hover:bg-surface-hi hover:text-fg transition">
            显示全部
            <VsIcon name="arrowRight" size={13} />
          </button>
        )}
      </div>
    </div>
  );
}

export function PluginMoreMenu({ label, items }) {
  const layers = usePluginLayers();
  const anchorRef = useRef(null);
  const [open, setOpen] = useState(false);
  const visible = items.filter(Boolean);
  if (!visible.length) return null;
  return (
    <>
      <button ref={anchorRef} type="button" aria-label={label} aria-haspopup="menu" aria-expanded={open ? 'true' : 'false'}
        className={ghostIconButtonClass} onClick={() => setOpen((value) => !value)}>
        <VsIcon name="ellipsis" size={16} />
      </button>
      {open && (
        <AnchoredMenu anchorRef={anchorRef} onClose={() => setOpen(false)} width={180} align="end" role="menu"
          aria-label={label} className={clsx(layers.menu, 'rounded-lg border border-border bg-surface p-1 ace-shadow-lg')}>
          {visible.map((item) => (item === 'separator' ? (
            <div key={`sep-${item}`} role="separator" className="h-px bg-border mx-1 my-1" />
          ) : (
            <button key={item.label} type="button" role="menuitem" disabled={item.disabled}
              className={clsx(MENU_ITEM_CLASS, item.danger && 'text-danger hover:text-danger')}
              onClick={() => { setOpen(false); item.onSelect(); }}>
              <span className="flex-1 min-w-0 truncate">{item.label}</span>
            </button>
          )))}
        </AnchoredMenu>
      )}
    </>
  );
}

// 「你的插件」一行。整行可点打开详情;右侧依次是状态、操作按钮、更多菜单。
export function PluginRow({ plugin, busy, update, onOpen, onToggle, onUpdate, onRemove }) {
  const attention = pluginNeedsAttention(plugin);
  const working = busy === plugin.name;
  const action = update && plugin.enabled
    ? { label: '更新', onClick: () => onUpdate(update), always: true }
    : plugin.enabled
      ? { label: '停用', onClick: () => onToggle(plugin, false), always: false }
      : { label: '启用', onClick: () => onToggle(plugin, true), always: true };
  return (
    <div data-plugin-row={plugin.name}
      className="group/plugin-row relative flex items-center gap-3 rounded-lg px-3 py-2.5 hover:bg-surface-hi transition focus-within:bg-surface-hi after:absolute after:inset-x-3 after:bottom-0 after:h-px after:bg-border last:after:hidden">
      <button type="button" aria-label={`查看 ${plugin.displayName}`} onClick={() => onOpen(plugin)}
        className="absolute inset-0 rounded-lg outline-none focus-visible:ring-2 focus-visible:ring-accent" />
      <PluginIcon plugin={plugin} />
      <div className="relative min-w-0 flex-1 pointer-events-none">
        <div className="flex min-w-0 items-center gap-1.5">
          <span className="truncate text-[13px] font-medium text-fg">{plugin.displayName}</span>
          {isOfficialPlugin(plugin) && <OfficialMark />}
        </div>
        <div className="truncate text-[12px] text-fg-mute">{pluginSubtitle(plugin)}</div>
      </div>
      <div className="relative flex shrink-0 items-center gap-2">
        {attention && <Badge tone="warn">需要修改</Badge>}
        {!attention && pluginHooksPending(plugin) && <Badge tone="warn">钩子待信任</Badge>}
        {!attention && !plugin.enabled && <Badge>已停用</Badge>}
        <button type="button" disabled={working} onClick={action.onClick}
          className={clsx(secondaryButtonClass, !action.always
            && '[clip-path:inset(50%)] group-hover/plugin-row:[clip-path:none] group-focus-within/plugin-row:[clip-path:none]')}>
          {working ? <span className="ace-spinner" /> : action.label}
        </button>
        <PluginMoreMenu label={`${plugin.displayName} 的更多操作`} items={[
          { label: plugin.enabled ? '停用' : '启用', onSelect: () => onToggle(plugin, !plugin.enabled), disabled: working },
          update && { label: `更新到 ${update.version}`, onSelect: () => onUpdate(update), disabled: working },
          'separator',
          { label: '卸载', danger: true, onSelect: () => onRemove(plugin), disabled: working },
        ]} />
      </div>
    </div>
  );
}

// 官方插件卡片:点名字看详情,点「+」安装;装好的显示对勾。
export function CatalogCard({ entry, installedPlugin, busy, isNew = false, onOpen, onAdd }) {
  const working = busy === entry.name;
  return (
    <div data-catalog-card={entry.name}
      className="group/catalog-card relative flex items-center gap-3 rounded-lg px-3 py-3 hover:bg-surface-hi transition focus-within:bg-surface-hi border-b border-border">
      <button type="button" aria-label={`查看 ${entry.displayName}`} onClick={() => onOpen(entry)}
        className="absolute inset-0 rounded-lg outline-none focus-visible:ring-2 focus-visible:ring-accent" />
      <PluginIcon entry={entry} plugin={entry.hasIcon ? null : installedPlugin} isNew={isNew} />
      <div className="relative min-w-0 flex-1 pointer-events-none">
        <div className="flex min-w-0 items-center gap-1.5">
          <span className="truncate text-[13px] font-medium text-fg">{entry.displayName}</span>
          <OfficialMark />
        </div>
        <div className="truncate text-[12px] text-fg-mute">{entry.description || catalogSubtitle(entry)}</div>
        {entry.description && <div className="truncate text-[11px] text-fg-mute">{catalogSubtitle(entry)}</div>}
      </div>
      <div className="relative shrink-0">
        {entry.installed && !entry.updateAvailable ? (
          <span role="img" aria-label={`已添加 ${entry.displayName}`} title="已添加"
            className="h-7 w-7 inline-flex items-center justify-center rounded-md text-fg-mute">
            <VsIcon name="check" size={15} />
          </span>
        ) : (
          <button type="button" disabled={working} onClick={() => onAdd(entry)}
            aria-label={entry.installed ? `更新 ${entry.displayName}` : `添加 ${entry.displayName}`}
            title={entry.installed ? `更新到 ${entry.version}` : '添加'}
            className="h-7 w-7 inline-flex items-center justify-center rounded-md border border-border bg-surface text-fg-2 hover:bg-surface-hi transition disabled:opacity-60">
            {working ? <span className="ace-spinner" /> : <VsIcon name={entry.installed ? 'Download' : 'add'} size={15} />}
          </button>
        )}
      </div>
    </div>
  );
}
