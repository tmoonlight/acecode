import assert from 'node:assert/strict';
import {
  PLUGIN_NEWS_EVENT,
  catalogEntryIsNew,
  mergePluginNews,
  normalizePluginNews,
  pluginNewsFromMessage,
  pluginNewsMissingFromCatalog,
  samePluginNews,
  withoutPluginNews,
} from './pluginNews.js';

function test(name, fn) { fn(); console.log(`[pass] ${name}`); }

// 场景:GET /api/plugins/catalog/news 与 POST .../seen 返回 { unseen },也可能拿到坏数据。
// 期望:只留非空字符串、去重保序;空名单总是同一个冻结的空数组(订阅方不会因此重渲染)。
test('plugin news normalization', () => {
  assert.deepEqual(normalizePluginNews({ unseen: ['weather', '', 3, 'weather', ' typesafe '] }), ['weather', 'typesafe']);
  assert.deepEqual(normalizePluginNews(['a']), ['a']);
  assert.equal(normalizePluginNews(null), normalizePluginNews({ unseen: 'x' }));
  assert.ok(Object.isFrozen(normalizePluginNews(['a'])));
  assert.deepEqual(normalizePluginNews([`x${'y'.repeat(64)}`]), []);
});

// 场景:WS 上来的各种消息里混着 plugin_catalog_news。
// 期望:只认这个事件类型;名单清空(用户在别的窗口看过了)也要能传达。
test('plugin news from websocket messages', () => {
  assert.deepEqual(pluginNewsFromMessage({ type: PLUGIN_NEWS_EVENT, payload: { unseen: ['weather'] } }), ['weather']);
  assert.deepEqual(pluginNewsFromMessage({ type: PLUGIN_NEWS_EVENT, payload: { unseen: [] } }), []);
  assert.equal(pluginNewsFromMessage({ type: 'proxy_auth_required', payload: { unseen: ['x'] } }), null);
  assert.equal(pluginNewsFromMessage(null), null);
});

// 场景:插件页开着时又来了一批新插件;用户点开 / 安装了其中一个。
// 期望:合并不丢原来的;内容没变时返回原数组(setState 不触发重渲染);去掉只去点名的那个。
test('merge and remove keep identity when nothing changes', () => {
  const visit = normalizePluginNews(['a', 'b']);
  assert.equal(mergePluginNews(visit, ['b']), visit);
  assert.deepEqual(mergePluginNews(visit, ['c']), ['a', 'b', 'c']);
  assert.equal(withoutPluginNews(visit, ['z']), visit);
  assert.deepEqual(withoutPluginNews(visit, ['a']), ['b']);
  assert.ok(samePluginNews(['a', 'b'], ['b', 'a']));
  assert.ok(!samePluginNews(['a'], ['a', 'b']));
});

// 场景:官方插件卡片判断要不要画红点。
// 期望:这次进页面时是新插件、且还没装上才画;装好了(或本来就装着)不画。
test('catalog card shows the dot only for new, uninstalled entries', () => {
  const visit = ['weather'];
  assert.equal(catalogEntryIsNew({ name: 'weather', installed: false }, visit), true);
  assert.equal(catalogEntryIsNew({ name: 'weather', installed: true }, visit), false);
  assert.equal(catalogEntryIsNew({ name: 'fireworks', installed: false }, visit), false);
  assert.equal(catalogEntryIsNew(null, visit), false);
});

// 场景:插件页开着时检测到新插件,或桌面版另一个 daemon 检测到、这个 daemon 的目录缓存还旧。
// 期望:目录里缺的新插件才需要跳过缓存重取;同一个名字只重取一次(已下架的名字一直缺,
// 不能让页面反复刷新)。
test('catalog refresh only for new plugins missing from the page, once each', () => {
  const entries = [{ name: 'fireworks' }, { name: 'weather' }];
  assert.deepEqual(pluginNewsMissingFromCatalog(['weather'], entries), []);
  assert.deepEqual(pluginNewsMissingFromCatalog(['weather', 'typesafe'], entries), ['typesafe']);
  assert.deepEqual(pluginNewsMissingFromCatalog(['typesafe'], entries, new Set(['typesafe'])), []);
  assert.deepEqual(pluginNewsMissingFromCatalog([], []), []);
});
