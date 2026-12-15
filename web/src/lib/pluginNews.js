// 官方插件「新插件」红点的纯函数。daemon 启动时与之后每隔 3~4 小时(随机)查一次官方目录,
// 目录里出现以前没见过、本机也没装的插件就记为新插件:名单经 GET /api/plugins/catalog/news 取,
// 变化时经 WS 事件 plugin_catalog_news 推来。侧栏「插件」、设置「插件」和对应插件的图标右上角
// 画红点;用户打开插件页即算看过(POST /api/plugins/catalog/news/seen),这一次进页面时
// 卡片上的红点保留到点开或安装那个插件为止。

export const PLUGIN_NEWS_EVENT = 'plugin_catalog_news';

const EMPTY = Object.freeze([]);

// GET / POST 的返回体 { unseen } 或直接是名字数组 → 去重、去空的名字数组(冻结,可直接当快照)。
export function normalizePluginNews(value) {
  const raw = Array.isArray(value) ? value : Array.isArray(value?.unseen) ? value.unseen : [];
  const names = [];
  for (const item of raw) {
    const name = typeof item === 'string' ? item.trim() : '';
    if (name && name.length <= 64 && !names.includes(name)) names.push(name);
  }
  return names.length ? Object.freeze(names) : EMPTY;
}

export function pluginNewsFromMessage(message) {
  if (!message || message.type !== PLUGIN_NEWS_EVENT) return null;
  return normalizePluginNews(message.payload);
}

export function samePluginNews(a, b) {
  if (a === b) return true;
  if (!Array.isArray(a) || !Array.isArray(b) || a.length !== b.length) return false;
  return a.every((name) => b.includes(name));
}

export function mergePluginNews(current, incoming) {
  const merged = normalizePluginNews([...(current || []), ...(incoming || [])]);
  return samePluginNews(current, merged) ? current : merged;
}

export function withoutPluginNews(current, removed) {
  const list = current || EMPTY;
  const drop = new Set(removed || []);
  if (!list.some((name) => drop.has(name))) return list;
  return normalizePluginNews(list.filter((name) => !drop.has(name)));
}

// 卡片上要不要画红点:这次进页面时还是新插件,且还没装上。
export function catalogEntryIsNew(entry, visitNews) {
  return !!entry?.name && entry.installed !== true && (visitNews || EMPTY).includes(entry.name);
}

// 新插件在页面上的目录里还没有(页面开着时才检测到,或桌面版另一个 daemon 检测到、这个
// daemon 的目录缓存还是旧的):返回这些名字中还没为它们强制刷新过目录的,调用方据此
// 跳过缓存重取一次。每个名字只重取一次,已下架的名字不会让页面反复刷新。
export function pluginNewsMissingFromCatalog(news, entries, refreshed) {
  const tried = refreshed || new Set();
  return (news || EMPTY).filter((name) => !tried.has(name)
    && !(entries || EMPTY).some((entry) => entry.name === name));
}
