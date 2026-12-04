// 插件页的搜索框与「全部 / MCP 服务器 / 技能」分段;主页面与设置页共用。

import { clsx } from '../lib/format.js';
import { PLUGIN_TYPE_FILTERS } from '../lib/pluginsPage.js';
import { RefreshIcon, VsIcon } from './Icon.jsx';

export function PluginSearchBar({ query, type, onQuery, onType, refreshing = false, onRefresh = null, children = null }) {
  return (
    <div className="flex flex-wrap items-center gap-2">
      <label className="flex h-8 min-w-48 flex-1 items-center gap-2 rounded-md border border-border bg-surface-alt px-2 focus-within:border-accent transition">
        <VsIcon name="search" size={14} className="shrink-0 text-fg-mute" />
        <input
          type="search"
          aria-label="搜索插件"
          placeholder="搜索"
          maxLength={200}
          value={query}
          onChange={(e) => onQuery(e.target.value)}
          onKeyDown={(e) => { if (e.key === 'Escape' && query) { e.stopPropagation(); onQuery(''); } }}
          className="min-w-0 flex-1 bg-transparent text-[12px] text-fg outline-none"
        />
      </label>
      <div role="radiogroup" aria-label="插件类型" data-settings-surface="true" className="flex h-8 shrink-0 items-center rounded-md border border-border bg-surface p-0.5">
        {PLUGIN_TYPE_FILTERS.map((option) => (
          <button key={option.id} type="button" role="radio" aria-checked={type === option.id ? 'true' : 'false'}
            onClick={() => onType(option.id)}
            className={clsx('h-full rounded px-2.5 text-[12px] transition',
              type === option.id ? 'bg-surface-hi text-fg font-medium' : 'text-fg-mute hover:text-fg')}>
            {option.label}
          </button>
        ))}
      </div>
      {children}
      {onRefresh && (
        <button type="button" onClick={onRefresh} disabled={refreshing} aria-label="刷新"
          className="h-8 w-8 inline-flex items-center justify-center rounded-md border border-border bg-surface text-fg-2 hover:bg-surface-hi transition disabled:opacity-50">
          <RefreshIcon size={15} className={clsx(refreshing && 'animate-spin')} />
        </button>
      )}
    </div>
  );
}
