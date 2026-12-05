import { topSiteFavicon, topSiteTitle, topSiteUrlKey } from './agentBrowserTopSites.js';

export function normalizeAgentBrowserHistorySuggestions(response) {
  const seen = new Set();
  const suggestions = [];
  for (const site of Array.isArray(response?.sites) ? response.sites : []) {
    const url = topSiteUrlKey(site?.url);
    if (!url || seen.has(url)) continue;
    try {
      const address = new URL(url);
      if (address.username || address.password) continue;
    } catch {
      continue;
    }
    seen.add(url);
    suggestions.push({
      url,
      displayUrl: url.replace(/^https?:\/\//i, ''),
      title: topSiteTitle(site?.title),
      favicon: topSiteFavicon(site?.favicon),
    });
    if (suggestions.length === 8) break;
  }
  return suggestions;
}

export function nextAddressHistoryIndex(index, length, direction) {
  if (!length) return -1;
  if (index < 0) return direction > 0 ? 0 : length - 1;
  const next = index + direction;
  return next >= 0 && next < length ? next : -1;
}
