// 侧栏和设置共用插件管理界面。外壳提供配置范围、滚动容器和浮层层级。

import { useEffect, useRef, useState } from 'react';
import { clsx } from '../lib/format.js';
import { pluginsAwaitingHookTrust } from '../lib/plugins.js';
import { catalogEntryIsNew, mergePluginNews, pluginNewsMissingFromCatalog, withoutPluginNews } from '../lib/pluginNews.js';
import { acknowledgePluginNews } from '../lib/pluginNewsStore.js';
import {
  catalogEntryFor,
  catalogEntryRunsCode,
  filterCatalog,
  filterPlugins,
  groupYourPlugins,
  isOfficialPlugin,
  previewYourPlugins,
} from '../lib/pluginsPage.js';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { VsIcon } from './Icon.jsx';
import { CatalogInstallDialog, ClaudeImportDialog, RemovePluginDialog, TrustHooksDialog, UploadPluginDialog } from './PluginDialogs.jsx';
import { PluginDetailView } from './PluginDetailView.jsx';
import { usePluginNews } from './PluginNewsDot.jsx';
import { CatalogCard, PluginRow, SectionHeader, pluginIconBoxClass, secondaryButtonClass, usePluginLayers } from './PluginParts.jsx';
import { PluginSearchBar } from './PluginSearchBar.jsx';
import { usePluginsData } from './usePluginsData.js';

const PREVIEW_ROWS = 4;
const pluginGridClass = 'grid grid-cols-[repeat(auto-fill,minmax(min(300px,100%),1fr))] gap-x-8';
const MENU_ITEM_CLASS = 'w-full h-8 px-2 rounded-md flex items-center gap-2 text-[13px] text-fg-2 hover:bg-surface-hi hover:text-fg transition text-left';

function AddMenu({ onUpload, onCreate, onImport }) {
  const layers = usePluginLayers();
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
          aria-label="添加插件" className={clsx(layers.menu, 'rounded-lg border border-border bg-surface p-1 ace-shadow-lg')}>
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

function CatalogShelf({ catalog, entries, plugins, busy, filtered, visitNews, onOpen, onAdd, onRetry }) {
  if (catalog.loading && !catalog.entries.length) {
    return (
      <div className="grid grid-cols-[repeat(auto-fill,minmax(min(300px,100%),1fr))] gap-x-8">
        {[0, 1, 2, 3].map((i) => (
          <div key={i} className="flex items-center gap-3 px-3 py-3 border-b border-border">
            <span className={clsx(pluginIconBoxClass, 'bg-surface-hi animate-pulse')} />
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
  // 旧工坊没有图片接口。只复用官方来源的本地图标，避免同名的第三方插件替换官方卡片。
  const installed = new Map(plugins.filter(isOfficialPlugin).map((plugin) => [plugin.name, plugin]));
  return (
    <div className={pluginGridClass}>
      {entries.map((entry) => (
        <CatalogCard key={entry.key} entry={entry} installedPlugin={installed.get(entry.name)}
          busy={busy} isNew={catalogEntryIsNew(entry, visitNews)}
          onOpen={onOpen} onAdd={onAdd} />
      ))}
    </div>
  );
}

export function PluginsPage({ onCreateWithChat }) {
  const data = usePluginsData();
  return (
    <main data-plugins-page="true" className="flex-1 min-w-0 overflow-y-auto bg-bg">
      <div className="mx-auto max-w-[820px] px-4 pb-14 pt-8 sm:px-7">
        <PluginManager data={data} onCreateWithChat={onCreateWithChat} />
      </div>
    </main>
  );
}

export function PluginManager({ data, onCreateWithChat, workspace = '', scopeSelector, children }) {
  const [query, setQuery] = useState('');
  const [type, setType] = useState('all');
  const [showAll, setShowAll] = useState(false);
  const [selected, setSelected] = useState(null);
  const [dialog, setDialog] = useState(null);
  // 装好后还有钩子没被信任的插件:其它对话框关掉之后逐个弹信任确认。
  const [trustQueue, setTrustQueue] = useState([]);
  // 新插件:进页面(或页面开着时检测到)就告诉 daemon 看过了,侧栏和设置的红点随即消失;
  // 窗口在后台(最小化、收进托盘)时等用户真的看到页面再报。卡片上的红点在这次进页面
  // 期间保留,点开或安装那个插件时去掉。
  const news = usePluginNews();
  const [visitNews, setVisitNews] = useState(news);
  const [pageVisible, setPageVisible] = useState(() => document.visibilityState !== 'hidden');
  const newsRefreshed = useRef(new Set());
  useEffect(() => {
    const onVisibility = () => setPageVisible(document.visibilityState !== 'hidden');
    document.addEventListener('visibilitychange', onVisibility);
    return () => document.removeEventListener('visibilitychange', onVisibility);
  }, []);
  useEffect(() => {
    if (!news.length) return;
    setVisitNews((prev) => mergePluginNews(prev, news));
    if (pageVisible) acknowledgePluginNews(news);
  }, [news, pageVisible]);
  useEffect(() => {
    if (data.catalog.loading) return;
    const missing = pluginNewsMissingFromCatalog(visitNews, data.catalog.entries, newsRefreshed.current);
    if (!missing.length) return;
    for (const name of missing) newsRefreshed.current.add(name);
    data.reloadCatalog(true);
  }, [visitNews, data.catalog.loading]);
  const seenEntry = (entry) => setVisitNews((prev) => withoutPluginNews(prev, [entry?.name]));

  const filtered = !!query.trim() || type !== 'all';
  const yours = filterPlugins(data.plugins, { query, type });
  const catalogEntries = filterCatalog(data.catalog.entries, { query, type });
  const updateFor = (plugin) => {
    const entry = catalogEntryFor(plugin, data.catalog.entries);
    return entry?.updateAvailable ? entry : null;
  };

  const askTrust = (rawPlugins) => {
    const waiting = pluginsAwaitingHookTrust(rawPlugins);
    if (waiting.length) setTrustQueue((queue) => [...queue.filter((p) => !waiting.some((w) => w.name === p.name)), ...waiting]);
  };
  const adoptInstalled = (rawPlugins) => {
    data.adoptInstalled(rawPlugins);
    askTrust(rawPlugins);
  };
  const installNow = async (entry) => askTrust([await data.installEntry(entry)]);
  const install = (entry) => {
    seenEntry(entry);
    if (catalogEntryRunsCode(entry)) setDialog({ kind: 'install', entry });
    else installNow(entry);
  };
  const closeTrust = () => setTrustQueue((queue) => queue.slice(1));
  const trust = async (plugin) => {
    if (await data.trustHooks(plugin)) closeTrust();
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

  const selectedPlugin = data.plugins.find((plugin) => plugin.name === selected?.name);
  const selectedEntry = selected?.key
    ? data.catalog.entries.find((entry) => entry.key === selected.key)
    : selectedPlugin && catalogEntryFor(selectedPlugin, data.catalog.entries);

  const dialogs = (
    <>
      {dialog?.kind === 'upload' && (
        <UploadPluginDialog onClose={() => setDialog(null)}
          onInstalled={(raw) => { adoptInstalled([raw]); setDialog(null); }} />
      )}
      {dialog?.kind === 'claude' && (
        <ClaudeImportDialog onClose={() => setDialog(null)}
          onImported={(imported, close) => { adoptInstalled(imported); if (close) setDialog(null); }} />
      )}
      {dialog?.kind === 'remove' && (
        <RemovePluginDialog plugin={dialog.plugin} onClose={() => setDialog(null)} onConfirm={remove} />
      )}
      {dialog?.kind === 'install' && (
        <CatalogInstallDialog entry={dialog.entry} onClose={() => setDialog(null)}
          onConfirm={(entry) => { setDialog(null); installNow(entry); }} />
      )}
      {!dialog && trustQueue.length > 0 && (
        <TrustHooksDialog key={trustQueue[0].name} plugin={trustQueue[0]} busy={data.busy === trustQueue[0].name}
          onClose={closeTrust} onTrust={trust} />
      )}
    </>
  );

  if (selectedPlugin || selectedEntry) {
    return (
      <>
        <PluginDetailView plugin={selectedPlugin} entry={selectedEntry} busy={data.busy} workspace={workspace}
          onBack={() => setSelected(null)} onToggle={data.togglePlugin} onLayer={data.setLayer}
          onOption={data.setOption} onRemove={rowHandlers.onRemove} onInstall={install}
          onTrustHooks={(plugin) => setTrustQueue([plugin])}
          onAction={data.runAction} onStopAction={data.stopAction} />
        {dialogs}
      </>
    );
  }

  const Heading = scopeSelector ? 'h2' : 'h1';
  const grouped = showAll || !!workspace;
  const rows = (items) => (
    <div className={pluginGridClass}>
      {items.map((plugin) => (
        <PluginRow key={plugin.name} plugin={plugin} update={updateFor(plugin)} {...rowHandlers} />
      ))}
    </div>
  );
  return (
    <>
      {showAll && (
        <button type="button" onClick={() => setShowAll(false)}
          className="mb-4 inline-flex h-7 items-center gap-1 rounded-md px-1.5 -ml-1.5 text-[12px] text-fg-mute hover:bg-surface-hi hover:text-fg transition">
          <VsIcon name="arrowLeft" size={14} />
          插件
        </button>
      )}
      <header className="flex items-center justify-between gap-4 mb-5">
        <Heading className={clsx('m-0 text-fg', scopeSelector ? 'text-xl font-bold' : 'text-[22px] font-semibold')}>
          {showAll ? '你的插件' : '插件'}
        </Heading>
        <AddMenu onUpload={() => setDialog({ kind: 'upload' })} onCreate={onCreateWithChat}
          onImport={() => setDialog({ kind: 'claude' })} />
      </header>
      <PluginSearchBar query={query} type={type} onQuery={setQuery} onType={setType}
        refreshing={data.loading || data.catalog.loading}
        onRefresh={() => { data.reload(); data.reloadCatalog(true); }}>
        {scopeSelector}
      </PluginSearchBar>
      {workspace && data.workspaceSettings?.missing.length > 0 && (
        <div className="mt-3 text-[12px] text-fg-mute break-words">
          {`这个工作区启用了未安装的插件：${data.workspaceSettings.missing.join('、')}`}
        </div>
      )}
      {data.error && (
        <div className="mt-4 px-3 py-2 rounded-md border border-danger bg-surface text-danger text-[12px]">{data.error}</div>
      )}
      {grouped && yours.length > 0 ? (
        groupYourPlugins(yours, { workspace }).map((group) => (
          <section key={group.id} className="mt-6">
            <SectionHeader title={group.title} count={group.items.length} />
            {rows(group.items)}
          </section>
        ))
      ) : (
        <section className="mt-6">
          {!showAll && <SectionHeader title="你的插件"
            onShowAll={!filtered && yours.length > PREVIEW_ROWS ? () => setShowAll(true) : null} />}
          {data.loading && !data.plugins.length ? (
            <div className="px-3 py-4 text-[12px] text-fg-mute"><span className="ace-spinner mr-2" />加载中</div>
          ) : yours.length === 0 ? (
            <div className="px-3 py-4 text-[12px] text-fg-mute">{filtered ? '没有匹配的插件' : '还没有安装插件'}</div>
          ) : (
            rows(filtered ? yours : previewYourPlugins(yours, PREVIEW_ROWS))
          )}
        </section>
      )}
      {!showAll && (
        <section className="mt-8">
          <SectionHeader title="官方插件" />
          <CatalogShelf catalog={data.catalog} entries={catalogEntries} plugins={data.plugins} busy={data.busy} filtered={filtered}
            visitNews={visitNews}
            onOpen={(entry) => { seenEntry(entry); setSelected({ key: entry.key, name: entry.name }); }}
            onAdd={install} onRetry={() => data.reloadCatalog(true)} />
        </section>
      )}
      {!showAll && children}
      {dialogs}
    </>
  );
}
