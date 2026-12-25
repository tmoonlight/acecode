// 插件页(侧栏「插件」主页面与 设置 > 插件)的数据整形:类型短语、分组、筛选与官方目录。

const KIND_ORDER = [
  ['channels', '消息通道'],
  ['hooks', '钩子'],
  ['commands', '命令'],
  ['mcp', 'MCP 服务器'],
  ['effects', '特效'],
  ['skills', '技能'],
];

export const PLUGIN_TYPE_FILTERS = [
  { id: 'all', label: '全部' },
  { id: 'mcp', label: 'MCP 服务器' },
  { id: 'skills', label: '技能' },
];

function count(value) {
  if (Array.isArray(value)) return value.length;
  const n = Number(value);
  return Number.isFinite(n) && n > 0 ? Math.floor(n) : 0;
}

export function pluginComponentCounts(plugin) {
  return {
    channels: plugin?.channels?.length || 0,
    hooks: plugin?.hookEvents?.length || 0,
    commands: plugin?.commands?.length || 0,
    mcp: plugin?.mcp?.length || 0,
    effects: plugin?.effects?.length || 0,
    skills: plugin?.skills?.length || 0,
  };
}

// 「钩子和技能」「命令、MCP 服务器和技能」:按固定顺序列出有的组件类型。
export function kindPhrase(counts) {
  const words = KIND_ORDER.filter(([key]) => count(counts?.[key]) > 0).map(([, word]) => word);
  if (!words.length) return '插件';
  if (words.length === 1) return words[0];
  return `${words.slice(0, -1).join('、')}和${words[words.length - 1]}`;
}

export function pluginPublisher(plugin) {
  if (plugin?.author) return plugin.author;
  const type = plugin?.source?.type;
  if (type === 'bundled' || type === 'official') return 'ACECode';
  if (type === 'claude') return 'Claude Code';
  return '';
}

export function isOfficialPlugin(plugin) {
  const type = plugin?.source?.type;
  return type === 'bundled' || type === 'official';
}

export function pluginSubtitle(plugin) {
  return [kindPhrase(pluginComponentCounts(plugin)), pluginPublisher(plugin)].filter(Boolean).join(' · ');
}

export function pluginNeedsAttention(plugin) {
  return plugin?.broken === true || (plugin?.compat?.needsFix?.length || 0) > 0;
}

// 已启用、但还有钩子命令没被信任:这些钩子不会运行,列表里标出来等用户处理。
export function pluginHooksPending(plugin) {
  return plugin?.enabled === true && (plugin?.hooksPending || 0) > 0;
}

function matchesType(counts, type) {
  if (type === 'mcp') return count(counts.mcp) > 0;
  if (type === 'skills') return count(counts.skills) > 0;
  return true;
}

function matchesQuery(fields, query) {
  const q = String(query || '').trim().toLocaleLowerCase();
  if (!q) return true;
  return fields.some((field) => String(field || '').toLocaleLowerCase().includes(q));
}

export function filterPlugins(plugins, { query = '', type = 'all' } = {}) {
  return (plugins || []).filter((plugin) => matchesType(pluginComponentCounts(plugin), type)
    && matchesQuery([plugin.displayName, plugin.name, plugin.description, plugin.author], query));
}

export function filterCatalog(entries, { query = '', type = 'all' } = {}) {
  return (entries || []).filter((entry) => matchesType(entry.counts, type)
    && matchesQuery([entry.displayName, entry.name, entry.description, entry.author], query));
}

const SECTION_TITLES = {
  attention: '需要处理',
  workspace: '本工作区',
  active: '已启用',
  inactive: '未启用',
};

// 设置页的分组:需要处理 > 本工作区(工作区设置里写了启停的)> 已启用 > 未启用,每个插件只出现一次。
export function groupYourPlugins(plugins, { workspace = '' } = {}) {
  const buckets = { attention: [], workspace: [], active: [], inactive: [] };
  for (const plugin of plugins || []) {
    if (pluginNeedsAttention(plugin) || pluginHooksPending(plugin)) buckets.attention.push(plugin);
    else if (workspace && plugin.enabledSource !== 'user') buckets.workspace.push(plugin);
    else if (plugin.enabled) buckets.active.push(plugin);
    else buckets.inactive.push(plugin);
  }
  return Object.entries(buckets)
    .filter(([, items]) => items.length > 0)
    .map(([id, items]) => ({ id, title: SECTION_TITLES[id], items }));
}

// 主页面「你的插件」只露几行:需要处理的在前,然后已启用、未启用。
export function previewYourPlugins(plugins, limit = 4) {
  const rank = (plugin) => (pluginNeedsAttention(plugin) || pluginHooksPending(plugin) ? 0 : plugin.enabled ? 1 : 2);
  return [...(plugins || [])].sort((a, b) => rank(a) - rank(b)).slice(0, limit);
}

function names(value) {
  return Array.isArray(value) ? value.map(String).filter(Boolean) : [];
}

export function normalizeCatalogEntry(raw) {
  const e = raw && typeof raw === 'object' ? raw : {};
  const components = e.components && typeof e.components === 'object' ? e.components : {};
  const lists = {
    skills: names(components.skills),
    commands: names(components.commands),
    hooks: names(components.hooks),
    mcp: names(components.mcp),
    effects: names(components.effects),
    agents: names(components.agents),
    channels: names(components.channels),
  };
  const counts = {};
  for (const [key] of KIND_ORDER) counts[key] = Array.isArray(components[key]) ? lists[key].length : count(components[key]);
  return {
    key: String(e.key || ''),
    name: String(e.name || ''),
    displayName: String(e.displayName || e.name || ''),
    version: String(e.version || ''),
    description: String(e.description || ''),
    author: String(e.author || ''),
    license: String(e.license || ''),
    homepage: /^https?:\/\//u.test(String(e.homepage || '')) ? String(e.homepage) : '',
    bytes: Number(e.bytes) > 0 ? Number(e.bytes) : 0,
    hasIcon: e.hasIcon === true,
    components: lists,
    counts,
    installed: e.installed === true,
    installedVersion: String(e.installedVersion || ''),
    updateAvailable: e.updateAvailable === true,
  };
}

// GET /api/plugins/catalog:{ plugins, error? }。拿不到目录时 entries 为空、error 有值。
export function normalizeCatalog(data) {
  const raw = Array.isArray(data?.plugins) ? data.plugins : [];
  const entries = raw.map(normalizeCatalogEntry).filter((entry) => entry.key && entry.name);
  const error = data?.error ? String(data.error.message || data.error.code || data.error) : '';
  return { entries, error };
}

export function catalogSubtitle(entry) {
  return [kindPhrase(entry?.counts), entry?.author].filter(Boolean).join(' · ');
}

// 带 MCP 服务器的插件一装上就会在本机运行程序:一键安装前先确认。
// 钩子不在这里问:装完后拿到真实命令再弹信任确认,没信任之前钩子不运行;
// 消息通道要用户自己点「连接」才运行。
export function catalogEntryRunsCode(entry) {
  return count(entry?.counts?.mcp) > 0;
}

export function catalogEntryFor(plugin, entries) {
  return (entries || []).find((entry) => entry.name === plugin?.name) || null;
}

// 安装或更新之后,把目录里对应条目标成已安装(不必重新拉目录)。「有更新」只由服务端判断
// (目录版本更新、且本机那份来自官方),这里一律清掉,下次拉目录时再以服务端为准。
export function markCatalogInstalled(entries, plugin) {
  return (entries || []).map((entry) => (entry.name === plugin?.name
    ? { ...entry, installed: true, installedVersion: plugin.version, updateAvailable: false }
    : entry));
}

export function markCatalogUninstalled(entries, name) {
  return (entries || []).map((entry) => (entry.name === name
    ? { ...entry, installed: false, installedVersion: '', updateAvailable: false }
    : entry));
}
