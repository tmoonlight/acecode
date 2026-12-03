// 侧栏「插件」打开的主页面,布局照 Claude 桌面版:标题与「添加」菜单,搜索与类型分段,
// 「你的插件」前几行(显示全部 → 完整列表),下面是可安装的官方插件。点任意一项在本页
// 打开详情。设置 > 插件 是同一套部件的「只看你的插件」版本(PluginsSettings)。

import { useRef, useState } from 'react';
import { clsx } from '../lib/format.js';
import {
  catalogEntryFor,
  catalogEntryRunsCode,
  filterCatalog,
  filterPlugins,
  groupYourPlugins,
  previewYourPlugins,
} from '../lib/pluginsPage.js';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { VsIcon } from './Icon.jsx';
import { CatalogInstallDialog, ClaudeImportDialog, RemovePluginDialog, UploadPluginDialog } from './PluginDialogs.jsx';
import { PluginDetailView } from './PluginDetailView.jsx';
import { CatalogCard, PluginRow, SectionHeader, secondaryButtonClass } from './PluginParts.jsx';
import { PluginSearchBar } from './PluginSearchBar.jsx';
import { usePluginsData } from './usePluginsData.js';

const PREVIEW_ROWS = 4;
const MENU_ITEM_CLASS = 'w-full h-8 px-2 rounded-md flex items-center gap-2 text-[13px] text-fg-2 hover:bg-surface-hi hover:text-fg transition text-left';

function AddMenu({ onUpload, onCreate, onImport }) {
  const anchorRef = useRef(null);
  const [open, setOpen] = useState(false);
  const choose = (action) => { setOpen(false); action(); };
  return (
    <>
      <button ref={anchorRef} type="button" aria-haspopup="menu" aria-expanded={open ? 'true' : 'false'}
        onClick={() => setOpen((value) => !value)}
        className="inline-flex h-8 items-center gap-1 rounded-md bg-fg px-3 text-[13px] font-medium text-bg hover:opacity-90 transition">
        添加
        <VsIcon name="expandDown" size={13} />
      </button>
      {open && (
        <AnchoredMenu anchorRef={anchorRef} onClose={() => setOpen(false)} width={220} align="end" role="menu"
          aria-label="添加插件" className="z-50 rounded-lg border border-border bg-surface p-1 ace-shadow-lg">
          <button type="button" role="menuitem" className={MENU_ITEM_CLASS} onClick={() => choose(onUpload)}>
            <VsIcon name="upload" size={15} />
            上传插件
          </button>
          {onCreate && (
            <button type="button" role="menuitem" className={MENU_ITEM_CLASS} onClick={() => choose(onCreate)}>
              <VsIcon name="chat" size={15} />
              用对话创建
            </button>
          )}
          <button type="button" role="menuitem" className={MENU_ITEM_CLASS} onClick={() => choose(onImport)}>
            <VsIcon name="Download" size={15} />
            从 Claude Code 导入
          </button>
        </AnchoredMenu>
      )}
    </>
  );
}

function CatalogShelf({ catalog, entries, busy, filtered, onOpen, onAdd, onRetry }) {
  if (catalog.loading && !catalog.entries.length) {
    return (
      <div className="grid grid-cols-[repeat(auto-fill,minmax(min(300px,100%),1fr))] gap-x-8">
        {[0, 1, 2, 3].map((i) => (
          <div key={i} className="flex items-center gap-3 px-3 py-3 border-b border-border">
            <span className="h-7 w-7 rounded-lg bg-surface-hi animate-pulse" />
            <span className="h-3 flex-1 rounded bg-surface-hi animate-pulse" />
          </div>
        ))}
      </div>
    );
  }
  if (catalog.error && !catalog.entries.length) {
    return (
      <div className="flex items-center justify-between gap-3 rounded-lg border border-border px-4 py-3 text-[12px]">
        <span className="min-w-0 text-fg-mute break-words">无法连接官方插件目录</span>
        <button type="button" className={secondaryButtonClass} onClick={onRetry}>重试</button>
      </div>
    );
  }
  if (!entries.length) {
    return <div className="px-3 py-3 text-[12px] text-fg-mute">{filtered ? '没有匹配的插件' : '暂无官方插件'}</div>;
  }
  return (
    <div className="grid grid-cols-[repeat(auto-fill,minmax(min(300px,100%),1fr))] gap-x-8">
      {entries.map((entry) => (
        <CatalogCard key={entry.key} entry={entry} busy={busy} onOpen={onOpen} onAdd={onAdd} />
      ))}
    </div>
  );
}

export function PluginsPage({ onCreateWithChat }) {
  const data = usePluginsData({ withCatalog: true });
  const [query, setQuery] = useState('');
  const [type, setType] = useState('all');
  const [showAll, setShowAll] = useState(false);
  const [selected, setSelected] = useState(null); // { name } 已安装 / { key } 目录条目
  const [dialog, setDialog] = useState(null);

  const filtered = !!query.trim() || type !== 'all';
  const yours = filterPlugins(data.plugins, { query, type });
  const catalogEntries = filterCatalog(data.catalog.entries, { query, type });
  const updateFor = (plugin) => {
    const entry = catalogEntryFor(plugin, data.catalog.entries);
    return entry?.updateAvailable ? entry : null;
  };

  const install = (entry) => {
    if (!entry.installed && catalogEntryRunsCode(entry)) setDialog({ kind: 'install', entry });
    else data.installEntry(entry);
  };
  const openEntry = (entry) => {
    const plugin = data.plugins.find((p) => p.name === entry.name);
    setSelected(plugin ? { name: plugin.name } : { key: entry.key });
  };
  const remove = async (plugin, purge) => {
    setDialog(null);
    if (await data.uninstall(plugin, purge)) setSelected(null);
  };

  const rowHandlers = {
    busy: data.busy,
    onOpen: (plugin) => setSelected({ name: plugin.name }),
    onToggle: data.togglePlugin,
    onUpdate: install,
    onRemove: (plugin) => setDialog({ kind: 'remove', plugin }),
  };

  const selectedPlugin = selected?.name ? data.plugins.find((p) => p.name === selected.name) : null;
  const selectedEntry = selected?.key
    ? data.catalog.entries.find((e) => e.key === selected.key)
    : selectedPlugin ? catalogEntryFor(selectedPlugin, data.catalog.entries) : null;

  const dialogs = (
    <>
      {dialog?.kind === 'upload' && (
        <UploadPluginDialog onClose={() => setDialog(null)}
          onInstalled={(raw) => { setDialog(null); data.adoptInstalled(raw); }} />
      )}
      {dialog?.kind === 'claude' && (
        <ClaudeImportDialog onClose={() => setDialog(null)}
          onImported={(imported, close) => { imported.forEach(data.adoptInstalled); if (close) setDialog(null); }} />
      )}
      {dialog?.kind === 'remove' && (
        <RemovePluginDialog plugin={dialog.plugin} onClose={() => setDialog(null)} onConfirm={remove} />
      )}
      {dialog?.kind === 'install' && (
        <CatalogInstallDialog entry={dialog.entry} onClose={() => setDialog(null)}
          onConfirm={(entry) => { setDialog(null); data.installEntry(entry); }} />
      )}
    </>
  );

  let body;
  if (selectedPlugin || (selected?.key && selectedEntry)) {
    body = (
      <PluginDetailView plugin={selectedPlugin} entry={selectedEntry} busy={data.busy}
        onBack={() => setSelected(null)}
        onToggle={data.togglePlugin}
        onLayer={data.setLayer}
        onOption={data.setOption}
        onRemove={(plugin) => setDialog({ kind: 'remove', plugin })}
        onInstall={async (entry) => {
          if (!entry.installed && catalogEntryRunsCode(entry)) { setDialog({ kind: 'install', entry }); return; }
          const plugin = await data.installEntry(entry);
          if (plugin) setSelected({ name: plugin.name });
        }} />
    );
  } else if (showAll) {
    const groups = groupYourPlugins(yours);
    body = (
      <>
        <button type="button" onClick={() => setShowAll(false)}
          className="mb-4 inline-flex h-7 items-center gap-1 rounded-md px-1.5 -ml-1.5 text-[12px] text-fg-mute hover:bg-surface-hi hover:text-fg transition">
          <VsIcon name="arrowLeft" size={14} />
          插件
        </button>
        <h1 className="m-0 mb-4 text-[22px] font-semibold text-fg">你的插件</h1>
        <PluginSearchBar query={query} type={type} onQuery={setQuery} onType={setType} />
        {groups.length === 0 && <div className="px-3 py-6 text-[12px] text-fg-mute">没有匹配的插件</div>}
        {groups.map((group) => (
          <section key={group.id} className="mt-6">
            <SectionHeader title={group.title} count={group.items.length} />
            {group.items.map((plugin) => (
              <PluginRow key={plugin.name} plugin={plugin} update={updateFor(plugin)} {...rowHandlers} />
            ))}
          </section>
        ))}
      </>
    );
  } else {
    const preview = filtered ? yours : previewYourPlugins(yours, PREVIEW_ROWS);
    body = (
      <>
        <header className="flex items-center justify-between gap-4 mb-5">
          <h1 className="m-0 text-[22px] font-semibold text-fg">插件</h1>
          <AddMenu onUpload={() => setDialog({ kind: 'upload' })} onCreate={onCreateWithChat}
            onImport={() => setDialog({ kind: 'claude' })} />
        </header>
        <PluginSearchBar query={query} type={type} onQuery={setQuery} onType={setType}
          refreshing={data.loading || data.catalog.loading}
          onRefresh={() => { data.reload(); data.reloadCatalog(true); }} />
        {data.error && (
          <div className="mt-4 px-3 py-2 rounded-md border border-danger bg-surface text-danger text-[12px]">{data.error}</div>
        )}
        <section className="mt-6">
          <SectionHeader title="你的插件"
            onShowAll={!filtered && yours.length > PREVIEW_ROWS ? () => setShowAll(true) : null} />
          {data.loading && !data.plugins.length ? (
            <div className="px-3 py-4 text-[12px] text-fg-mute"><span className="ace-spinner mr-2" />加载中</div>
          ) : preview.length === 0 ? (
            <div className="px-3 py-4 text-[12px] text-fg-mute">{filtered ? '没有匹配的插件' : '还没有安装插件'}</div>
          ) : (
            preview.map((plugin) => (
              <PluginRow key={plugin.name} plugin={plugin} update={updateFor(plugin)} {...rowHandlers} />
            ))
          )}
        </section>
        <section className="mt-8">
          <SectionHeader title="官方插件" />
          <CatalogShelf catalog={data.catalog} entries={catalogEntries} busy={data.busy} filtered={filtered}
            onOpen={openEntry} onAdd={install} onRetry={() => data.reloadCatalog(true)} />
        </section>
      </>
    );
  }

  return (
    <main data-plugins-page="true" className="flex-1 min-w-0 overflow-y-auto bg-bg">
      <div className={clsx('mx-auto max-w-[820px] px-4 pb-14 pt-8 sm:px-7')}>
        {body}
      </div>
      {dialogs}
    </main>
  );
}
