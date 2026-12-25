import assert from 'node:assert/strict';
import { normalizePlugin } from './plugins.js';
import {
  catalogEntryFor,
  catalogEntryRunsCode,
  catalogSubtitle,
  filterCatalog,
  filterPlugins,
  groupYourPlugins,
  kindPhrase,
  markCatalogInstalled,
  markCatalogUninstalled,
  normalizeCatalog,
  pluginComponentCounts,
  pluginHooksPending,
  pluginSubtitle,
  previewYourPlugins,
} from './pluginsPage.js';

function plugin(overrides = {}) {
  return normalizePlugin({ name: 'p', displayName: 'P', ...overrides });
}

// 场景:插件行第二行的「类型 · 作者」。
// 期望:组件类型按固定顺序用顿号和「和」连起来;没有组件写「插件」;作者没写时预装 / 官方
// 写 ACECode、从 Claude Code 导入的写 Claude Code,本地添加的不写。
{
  assert.equal(kindPhrase({ skills: 2, hooks: 1 }), '钩子和技能');
  assert.equal(kindPhrase({ skills: 1, mcp: 1, commands: 3 }), '命令、MCP 服务器和技能');
  assert.equal(kindPhrase({ effects: 1 }), '特效');
  assert.equal(kindPhrase({}), '插件');
  assert.equal(pluginSubtitle(plugin({ skills: [{ name: 'a' }], source: { type: 'bundled' } })), '技能 · ACECode');
  assert.equal(pluginSubtitle(plugin({ commands: [{ name: 'x' }], source: { type: 'claude' } })), '命令 · Claude Code');
  assert.equal(pluginSubtitle(plugin({ commands: [{ name: 'x' }], source: { type: 'local' } })), '命令');
  assert.equal(pluginSubtitle(plugin({ author: 'Ann', source: { type: 'official' } })), '插件 · Ann');
}

// 场景:插件带消息通道;另一个插件装好了但钩子还没被信任。
// 期望:类型短语把「消息通道」排在最前;钩子待信任的插件进「需要处理」组并排在预览最前
// (钩子不信任就不运行,要让用户看到);停用的插件不算(它的钩子本来就不加载)。
{
  const chat = plugin({ name: 'chat', channels: [{ name: 'example', label: 'Example IM' }],
    hooks: { events: ['SessionStart'], commands: ['sync'], pending: 1 } });
  assert.equal(pluginComponentCounts(chat).channels, 1);
  assert.equal(kindPhrase(pluginComponentCounts(chat)), '消息通道和钩子');
  assert.equal(pluginHooksPending(chat), true);
  const off = plugin({ name: 'off', enabled: false, hooks: { events: ['Stop'], commands: ['x'], pending: 1 } });
  assert.equal(pluginHooksPending(off), false);
  const plain = plugin({ name: 'plain' });
  assert.deepEqual(groupYourPlugins([plain, off, chat]).map((g) => [g.id, g.items.map((p) => p.name)]),
    [['attention', ['chat']], ['active', ['plain']], ['inactive', ['off']]]);
  assert.deepEqual(previewYourPlugins([plain, off, chat], 2).map((p) => p.name), ['chat', 'plain']);
}

// 场景:官方目录里一键安装前要不要先确认。
// 期望:带 MCP 服务器的要确认(一装上就启动);只带钩子的不在安装前问(装完拿到真实命令再弹
// 信任确认,信任之前不运行);只带消息通道的也不问(用户点「连接」才运行)。
{
  const { entries } = normalizeCatalog({
    plugins: [
      { key: 'h', name: 'hooks-only', components: { hooks: ['SessionStart'] } },
      { key: 'c', name: 'channel-only', components: { channels: ['example'] } },
      { key: 'm', name: 'with-mcp', components: { mcp: ['db'], hooks: ['Stop'] } },
    ],
  });
  assert.equal(catalogEntryRunsCode(entries[0]), false);
  assert.equal(catalogEntryRunsCode(entries[1]), false);
  assert.equal(entries[1].counts.channels, 1);
  assert.deepEqual(entries[1].components.channels, ['example']);
  assert.equal(catalogEntryRunsCode(entries[2]), true);
}

// 场景:设置页按状态分组;选了工作区时,工作区设置文件里写过启停的插件单独成组。
// 期望:每个插件只出现一次,顺序固定为 需要处理 > 本工作区 > 已启用 > 未启用,空组不出现。
{
  const list = [
    plugin({ name: 'broken', compat: { needs_fix: [{ code: 'posix_hook' }] } }),
    plugin({ name: 'proj', enabledSource: 'project' }),
    plugin({ name: 'on' }),
    plugin({ name: 'off', enabled: false }),
  ];
  const global = groupYourPlugins(list);
  assert.deepEqual(global.map((g) => g.id), ['attention', 'active', 'inactive']);
  assert.deepEqual(global.find((g) => g.id === 'active').items.map((p) => p.name), ['proj', 'on']);
  const scoped = groupYourPlugins(list, { workspace: 'abc' });
  assert.deepEqual(scoped.map((g) => g.id), ['attention', 'workspace', 'active', 'inactive']);
  assert.deepEqual(scoped.find((g) => g.id === 'workspace').items.map((p) => p.name), ['proj']);
  assert.equal(scoped.find((g) => g.id === 'workspace').title, '本工作区');
}

// 场景:主页面「你的插件」只露前几行。
// 期望:需要处理的排最前,其次已启用,最后未启用;只取 limit 个。
{
  const list = [
    plugin({ name: 'off', enabled: false }),
    plugin({ name: 'on' }),
    plugin({ name: 'bad', broken: true }),
  ];
  assert.deepEqual(previewYourPlugins(list, 2).map((p) => p.name), ['bad', 'on']);
}

// 场景:搜索框与「全部 / MCP 服务器 / 技能」分段筛选同时生效。
// 期望:类型按组件筛;搜索不区分大小写,匹配显示名、名字、描述、作者。
{
  const list = [
    plugin({ name: 'db', displayName: 'Database', mcp: [{ id: 'db', command: 'node' }] }),
    plugin({ name: 'writer', description: 'Writes DOCS', skills: [{ name: 'w' }] }),
  ];
  assert.deepEqual(filterPlugins(list, { type: 'mcp' }).map((p) => p.name), ['db']);
  assert.deepEqual(filterPlugins(list, { type: 'skills' }).map((p) => p.name), ['writer']);
  assert.deepEqual(filterPlugins(list, { query: 'docs' }).map((p) => p.name), ['writer']);
  assert.deepEqual(filterPlugins(list, { query: 'data', type: 'skills' }), []);
}

// 场景:官方目录接口的返回;工坊的 components 是名字数组,也兼容个数。
// 期望:缺 key / name 的条目丢掉;个数从数组长度算;主页非 http(s) 的丢掉;拿不到目录时给出原因。
{
  const { entries, error } = normalizeCatalog({
    plugins: [
      { key: 'k1', name: 'fireworks', displayName: '烟花', version: '1.0.0', author: 'ACECode',
        homepage: 'javascript:alert(1)', components: { effects: ['fireworks'], hooks: [] }, installed: true },
      { key: 'k2', name: 'db', components: { mcp: 2 }, hasIcon: true },
      { name: 'nokey' },
    ],
  });
  assert.equal(error, '');
  assert.deepEqual(entries.map((e) => e.name), ['fireworks', 'db']);
  assert.equal(entries[0].counts.effects, 1);
  assert.equal(entries[0].homepage, '');
  assert.equal(entries[0].installed, true);
  assert.equal(entries[0].hasIcon, false);
  assert.equal(entries[1].hasIcon, true);
  assert.equal(catalogSubtitle(entries[0]), '特效 · ACECode');
  assert.equal(catalogEntryRunsCode(entries[0]), false);
  assert.equal(catalogEntryRunsCode(entries[1]), true);
  assert.deepEqual(filterCatalog(entries, { type: 'mcp' }).map((e) => e.name), ['db']);

  const down = normalizeCatalog({ plugins: [], error: { code: 'PLUGIN_CATALOG_UNAVAILABLE', message: 'HTTP 404' } });
  assert.deepEqual(down.entries, []);
  assert.equal(down.error, 'HTTP 404');
}

// 场景:在页面里装上 / 卸载一个官方插件后,目录卡片要立即变成「已添加」/ 可添加,不重新拉目录。
// 期望:只改同名条目;「有更新」清掉(只由服务端判断,本地装的同名旧版不能被当成可更新)。
{
  const { entries } = normalizeCatalog({ plugins: [{ key: 'k', name: 'fw', version: '1.1.0' }, { key: 'j', name: 'x' }] });
  const installed = markCatalogInstalled(entries, { name: 'fw', version: '1.0.0' });
  assert.equal(installed[0].installed, true);
  assert.equal(installed[0].updateAvailable, false);
  assert.equal(installed[1].installed, false);
  assert.equal(catalogEntryFor({ name: 'fw' }, installed).key, 'k');
  const removed = markCatalogUninstalled(installed, 'fw');
  assert.equal(removed[0].installed, false);
  assert.equal(removed[0].updateAvailable, false);
}

console.log('pluginsPage tests passed');
