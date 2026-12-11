import assert from 'node:assert/strict';
import {
  compatItemText,
  importableClaudePlugins,
  normalizePluginList,
  normalizeWorkspacePluginSettings,
  pluginOptionPatch,
  pluginRunsAndUrls,
  pluginsAwaitingHookTrust,
  replacePlugin,
  workspaceTogglePatch,
} from './plugins.js';

// 场景:服务端返回两个插件,其中一个缺字段、一个带钩子和 MCP。
// 期望:按显示名排序;缺字段补成空;会运行的程序把钩子命令与 stdio MCP 命令都列出来。
{
  const list = normalizePluginList({
    plugins: [
      {
        name: 'zeta',
        displayName: 'Zeta',
        enabled: false,
        hooks: { events: ['Stop'], commands: ['python hook.py'] },
        mcp: [{ id: 'zeta:db', command: 'node server.js' }, { id: 'zeta:web', url: 'https://x/mcp' }],
        compat: { needs_fix: [{ code: 'posix_hook', detail: 'Stop' }] },
      },
      { name: 'fireworks', displayName: '烟花', options: [{ key: 'celebrate', type: 'boolean', value: true }] },
      { displayName: 'no name' },
    ],
  });
  assert.deepEqual(list.map((p) => p.name).sort(), ['fireworks', 'zeta']);
  const zeta = list.find((p) => p.name === 'zeta');
  assert.equal(zeta.enabled, false);
  const { runs, urls } = pluginRunsAndUrls(zeta);
  assert.deepEqual(runs, ['python hook.py', 'node server.js']);
  assert.deepEqual(urls, ['https://x/mcp']);
  assert.equal(zeta.compat.needsFix.length, 1);
  const fireworks = list.find((p) => p.name === 'fireworks');
  assert.equal(fireworks.options[0].value, true);
}

// 场景:插件根目录带消息通道清单,钩子还没被信任(服务端报告里 hooks.pending = 1)。
// 期望:通道的名字与启动命令被读出来,命令也列进「会运行的程序」;待信任条数是非负整数,
// 老版本服务端不给 pending 时按 0 处理(不会凭空弹信任确认)。
{
  const [chat] = normalizePluginList({
    plugins: [{
      name: 'chat',
      hooks: { events: ['SessionStart'], commands: ['python3 sync.py'], pending: 1 },
      channels: [{ name: 'example', label: 'Example IM', command: 'bin/connector --channel-transport' }, { label: 'no name' }],
    }],
  });
  assert.deepEqual(chat.channels, [{ name: 'example', label: 'Example IM', command: 'bin/connector --channel-transport' }]);
  assert.equal(chat.hooksPending, 1);
  assert.deepEqual(pluginRunsAndUrls(chat).runs, ['python3 sync.py', 'bin/connector --channel-transport']);
  const [legacy] = normalizePluginList({ plugins: [{ name: 'old', hooks: { events: ['Stop'], commands: ['x'] } }] });
  assert.equal(legacy.hooksPending, 0);
  assert.deepEqual(legacy.channels, []);
  assert.equal(compatItemText({ code: 'channel_manifest', detail: 'channel-platform.json: bad' }),
    '消息通道清单有问题：channel-platform.json: bad');
}

// 场景:安装 / 导入接口一次返回几个插件,要决定给哪些弹「信任钩子」确认。
// 期望:只有已启用、还有待信任钩子且拿得到命令原文的插件;停用的插件钩子不加载,不问;
// 已经信任过(pending = 0)的不问;接口失败时传进来的 null 被忽略。
{
  const waiting = pluginsAwaitingHookTrust([
    { name: 'a', hooks: { events: ['Stop'], commands: ['run a'], pending: 1 } },
    { name: 'b', hooks: { events: ['Stop'], commands: ['run b'], pending: 0 } },
    { name: 'c', enabled: false, hooks: { events: ['Stop'], commands: ['run c'], pending: 1 } },
    { name: 'd', hooks: { events: [], commands: [], pending: 2 } },
    null,
  ]);
  assert.deepEqual(waiting.map((p) => p.name), ['a']);
  assert.deepEqual(pluginsAwaitingHookTrust(null), []);
}

// 场景:启停或改选项后服务端回来一份新报告。期望:原位替换,不重复。
{
  const list = normalizePluginList({ plugins: [{ name: 'a', displayName: 'A' }, { name: 'b', displayName: 'B' }] });
  const next = replacePlugin(list, { name: 'a', displayName: 'A', enabled: false });
  assert.equal(next.length, 2);
  assert.equal(next.find((p) => p.name === 'a').enabled, false);
}

// 场景:兼容性条目的文字。期望:已知代码有中文说明,未知代码原样带出细节。
{
  assert.match(compatItemText({ code: 'agents', detail: '9' }), /9/);
  assert.equal(compatItemText({ code: 'unknown_code', detail: 'x' }), 'unknown_code: x');
}

// 场景:选项输入。期望:布尔按开关值,数字非法时不提交。
{
  assert.deepEqual(pluginOptionPatch({ key: 'on', type: 'boolean' }, true), { on: true });
  assert.equal(pluginOptionPatch({ key: 'n', type: 'number' }, 'abc'), null);
  assert.deepEqual(pluginOptionPatch({ key: 's', type: 'string' }, 'v'), { s: 'v' });
}

// 场景:Claude Code 已装插件列表。期望:缺 id 的丢弃,布尔字段规整。
{
  const items = importableClaudePlugins({ plugins: [{ id: 'x@m', exists: true }, { name: 'bad' }] });
  assert.equal(items.length, 1);
  assert.equal(items[0].exists, true);
  assert.equal(items[0].imported, false);
}

console.log('plugins tests passed');

// 场景:带工作区读取时服务端给出各层的值;不带工作区的旧响应没有这些字段。
// 期望:各层值原样保留(没写的层为 null),来源不认识时退回 user;旧响应的全局层等于 enabled。
{
  const [layered] = normalizePluginList({
    plugins: [{ name: 'a', enabled: false, userEnabled: true, projectEnabled: false, localEnabled: null, enabledSource: 'project' }],
  });
  assert.equal(layered.enabled, false);
  assert.equal(layered.userEnabled, true);
  assert.equal(layered.projectEnabled, false);
  assert.equal(layered.localEnabled, null);
  assert.equal(layered.enabledSource, 'project');
  const [legacy] = normalizePluginList({ plugins: [{ name: 'b', enabled: false, enabledSource: 'weird' }] });
  assert.equal(legacy.userEnabled, false);
  assert.equal(legacy.projectEnabled, null);
  assert.equal(legacy.enabledSource, 'user');
}

// 场景:选了工作区后在卡片上切换开关。
// 期望:写本机层;新值等于上一级(项目层优先,没有项目层看全局)时写 null 删掉覆盖,不等时写明确的值。
{
  const plugin = { userEnabled: true, projectEnabled: null };
  assert.deepEqual(workspaceTogglePatch(plugin, false), { scope: 'local', enabled: false });
  assert.deepEqual(workspaceTogglePatch(plugin, true), { scope: 'local', enabled: null });
  const projectOff = { userEnabled: true, projectEnabled: false };
  assert.deepEqual(workspaceTogglePatch(projectOff, false), { scope: 'local', enabled: null });
  assert.deepEqual(workspaceTogglePatch(projectOff, true), { scope: 'local', enabled: true });
}

// 场景:列表响应里的工作区段。期望:有工作区时给出文件位置与缺失插件;没有时为 null。
{
  const w = normalizeWorkspacePluginSettings({ workspace: { projectRoot: '/r', localSettings: '/r/.acecode/settings.local.json', missing: ['ghost', ''] } });
  assert.equal(w.projectRoot, '/r');
  assert.deepEqual(w.missing, ['ghost']);
  assert.equal(normalizeWorkspacePluginSettings({ workspace: null }), null);
}
