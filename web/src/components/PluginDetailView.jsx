// 插件详情:已安装的插件或官方目录里的条目。结构照 Claude 桌面版:返回、图标与名字、
// 一行作者 / 版本 / 组成、右侧操作;下面是「概览 / 内容 / 设置」页签。

import { useEffect, useState } from 'react';
import { clsx } from '../lib/format.js';
import { pluginRunsAndUrls } from '../lib/plugins.js';
import { kindPhrase, pluginComponentCounts, pluginHooksPending, pluginPublisher } from '../lib/pluginsPage.js';
import { requestOpenSetting } from '../lib/settingsNavigation.js';
import { Toggle } from './Modal.jsx';
import { VsIcon } from './Icon.jsx';
import { Badge, OfficialMark, PluginIcon, PluginMoreMenu, primaryButtonClass, secondaryButtonClass } from './PluginParts.jsx';
import { CompatList, ComponentRow, RunsList } from './PluginDialogs.jsx';

const selectClass = 'min-w-0 max-w-full h-8 px-2 rounded-md border border-border bg-surface-alt text-fg text-[12px] outline-none focus:border-accent';
const SOURCE_TEXT = { bundled: '随 ACECode 预装', official: '官方插件', claude: '从 Claude Code 导入', local: '本地文件夹', zip: '本地 .zip' };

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

function RailRow({ label, children }) {
  if (!children) return null;
  return (
    <div className="mb-3">
      <div className="text-[11px] text-fg-mute">{label}</div>
      <div className="text-[12px] text-fg break-words">{children}</div>
    </div>
  );
}

function contentsOf(plugin, entry) {
  if (plugin) {
    return {
      skills: plugin.skills,
      commands: plugin.commands,
      hooks: plugin.hookEvents,
      mcp: plugin.mcp.map((server) => server.id),
      effects: plugin.effects,
      agents: plugin.agents,
      channels: plugin.channels.map((channel) => channel.label),
    };
  }
  return entry.components;
}

export function PluginDetailView({
  plugin = null, entry = null, workspace = '', busy = '',
  onBack, onToggle, onLayer, onOption, onRemove, onInstall, onTrustHooks,
}) {
  const [tab, setTab] = useState('overview');
  const name = plugin?.displayName || entry?.displayName || '';
  const contents = contentsOf(plugin, entry);
  const counts = plugin ? pluginComponentCounts(plugin) : entry.counts;
  const contentCount = Object.values(contents).reduce((sum, list) => sum + list.length, 0);
  const author = plugin ? pluginPublisher(plugin) : entry.author;
  const version = plugin?.version || entry?.version || '';
  const working = busy === (plugin?.name || entry?.name);
  const update = entry && entry.installed && entry.updateAvailable ? entry : null;
  const official = plugin ? ['bundled', 'official'].includes(plugin.source.type) : true;
  const showSettings = !!plugin && (plugin.options.length > 0 || !!workspace);
  const tabs = [
    { id: 'overview', label: '概览' },
    { id: 'contents', label: '内容', count: contentCount },
    showSettings && { id: 'settings', label: '设置' },
  ].filter(Boolean);
  const activeTab = tabs.some((t) => t.id === tab) ? tab : 'overview';
  const { runs, urls } = plugin ? pluginRunsAndUrls(plugin) : { runs: [], urls: [] };
  const byline = [author, version && `v${version}`, kindPhrase(counts)].filter(Boolean).join(' · ');

  return (
    <div data-plugin-detail={plugin?.name || entry?.name}>
      <button type="button" onClick={onBack}
        className="mb-5 inline-flex h-7 items-center gap-1 rounded-md px-1.5 -ml-1.5 text-[12px] text-fg-mute hover:bg-surface-hi hover:text-fg transition">
        <VsIcon name="arrowLeft" size={14} />
        插件
      </button>
      <div className="flex flex-wrap items-start gap-3">
        <PluginIcon large />
        <div className="min-w-0 flex-1">
          <div className="flex min-w-0 items-center gap-2">
            <h2 className="m-0 truncate text-[20px] font-semibold text-fg">{name}</h2>
            {official && <OfficialMark />}
            {plugin && !plugin.enabled && <Badge>已停用</Badge>}
          </div>
          {byline && <div className="mt-0.5 text-[12px] text-fg-mute">{byline}</div>}
        </div>
        <div className="flex shrink-0 items-center gap-2">
          {plugin ? (
            <>
              {update && (
                <button type="button" className={secondaryButtonClass} disabled={working} onClick={() => onInstall(update)}>
                  {`更新到 ${update.version}`}
                </button>
              )}
              {pluginHooksPending(plugin) && onTrustHooks && (
                <button type="button" className={secondaryButtonClass} disabled={working} onClick={() => onTrustHooks(plugin)}>
                  信任钩子
                </button>
              )}
              {plugin.enabled && plugin.channels.length > 0 && (
                <button type="button" className={secondaryButtonClass} onClick={() => requestOpenSetting({ section: 'channels' })}>
                  去连接
                </button>
              )}
              <Toggle on={plugin.enabled} disabled={working} ariaLabel={`启用 ${name}`}
                onChange={(next) => onToggle(plugin, next)} />
              <PluginMoreMenu label={`${name} 的更多操作`} items={[
                { label: '卸载', danger: true, onSelect: () => onRemove(plugin), disabled: working },
              ]} />
            </>
          ) : (
            <button type="button" className={primaryButtonClass} disabled={working} onClick={() => onInstall(entry)}>
              {working ? <span className="ace-spinner" /> : '添加'}
            </button>
          )}
        </div>
      </div>

      <div role="tablist" aria-label={`${name} 详情`} className="mt-6 flex gap-1 border-b border-border">
        {tabs.map((t) => (
          <button key={t.id} type="button" role="tab" aria-selected={activeTab === t.id ? 'true' : 'false'}
            onClick={() => setTab(t.id)}
            className={clsx('-mb-px h-8 px-2.5 text-[13px] border-b-2 transition',
              activeTab === t.id ? 'border-fg text-fg font-medium' : 'border-transparent text-fg-mute hover:text-fg')}>
            {t.label}
            {Number.isFinite(t.count) && <span className="ml-1 text-fg-mute tabular-nums">{`· ${t.count}`}</span>}
          </button>
        ))}
      </div>

      <div className="pt-5">
        {activeTab === 'overview' && (
          <div className="flex flex-col gap-6 md:flex-row">
            <div className="min-w-0 flex-1">
              {(plugin?.description || entry?.description) && (
                <p className="m-0 text-[13px] leading-relaxed text-fg-2 whitespace-pre-wrap">{plugin?.description || entry?.description}</p>
              )}
              <RunsList runs={runs} urls={urls} />
              {plugin && <CompatList plugin={plugin} />}
            </div>
            <div className="md:w-56 shrink-0">
              <RailRow label="来源">{plugin ? SOURCE_TEXT[plugin.source.type] || plugin.source.type : '官方插件'}</RailRow>
              <RailRow label="作者">{author}</RailRow>
              <RailRow label="版本">{version}</RailRow>
              <RailRow label="许可">{entry?.license}</RailRow>
              <RailRow label="主页">
                {entry?.homepage && (
                  <a href={entry.homepage} target="_blank" rel="noopener noreferrer" className="text-accent hover:underline break-all">
                    {entry.homepage}
                  </a>
                )}
              </RailRow>
            </div>
          </div>
        )}
        {activeTab === 'contents' && (
          <div className="max-w-3xl">
            {contentCount === 0 && <div className="text-[12px] text-fg-mute">没有可加载的组件</div>}
            <ComponentRow label="技能" items={contents.skills} />
            <ComponentRow label="命令" items={contents.commands.map((item) => '/' + item)} />
            <ComponentRow label="钩子" items={contents.hooks} />
            <ComponentRow label="MCP 服务器" items={contents.mcp} />
            <ComponentRow label="特效" items={contents.effects} />
            <ComponentRow label="消息通道" items={contents.channels} />
            <ComponentRow label="子代理" items={contents.agents} />
          </div>
        )}
        {activeTab === 'settings' && plugin && (
          <div className="max-w-3xl">
            {workspace && (
              <>
                <div className="text-[14px] font-semibold mb-2">启用</div>
                <div className="flex items-center justify-between gap-4 px-3.5 py-2.5 rounded-md bg-surface border border-border mb-2">
                  <div className="text-[13px] font-medium">全局</div>
                  <Toggle on={plugin.userEnabled} disabled={working} ariaLabel="全局"
                    onChange={(next) => onLayer(plugin, 'user', next)} />
                </div>
                <LayerSelect label="本工作区（团队共享）" value={plugin.projectEnabled} disabled={working}
                  onChange={(value) => onLayer(plugin, 'project', value)} />
                <LayerSelect label="本工作区（仅自己）" value={plugin.localEnabled} disabled={working}
                  onChange={(value) => onLayer(plugin, 'local', value)} />
              </>
            )}
            {plugin.options.length > 0 && (
              <>
                <div className={clsx('text-[14px] font-semibold mb-2', workspace && 'mt-6')}>选项</div>
                {plugin.options.map((option) => (
                  <OptionRow key={option.key} option={option} disabled={working || !(plugin.enabled || plugin.userEnabled)}
                    onChange={(opt, value) => onOption(plugin, opt, value)} />
                ))}
              </>
            )}
          </div>
        )}
      </div>
    </div>
  );
}
