import assert from 'node:assert/strict';
import {
  compatItemText,
  importableClaudePlugins,
  normalizePluginList,
  pluginOptionPatch,
  pluginRunsAndUrls,
  replacePlugin,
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
