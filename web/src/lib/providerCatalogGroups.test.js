import assert from 'node:assert/strict';
import { filterSavedModels } from './modelManager.js';
import { modelAliasProviderName } from './modelSettings.js';
import {
  groupCatalogProviders,
  providerDisplayName,
  PROVIDER_GROUP_ORDER,
} from './providerCatalogGroups.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const providers = [
  { id: 'openrouter', name: 'OpenRouter', group: 'catalog' },
  { id: 'anthropic', name: 'Anthropic', group: 'native' },
  { id: 'acemodel', name: 'ACEModel', group: 'custom' },
  { id: 'custom-openai', name: 'Custom OpenAI-compatible API', group: 'custom' },
  { id: 'xai', name: 'xAI API', group: 'catalog' },
  { id: 'grok', name: 'Grok Coding Plan', group: 'native' },
  { id: 'openai', name: 'OpenAI', group: 'native' },
  { id: 'kimi-for-coding', name: 'Kimi For Coding', group: 'catalog' },
  { id: 'deepseek', name: 'DeepSeek', group: 'catalog' },
  { id: 'zhipuai', name: 'Zhipu AI', group: 'catalog' },
  { id: 'copilot', name: 'GitHub Copilot', group: 'native' },
  { id: 'ollama', name: 'Ollama', group: 'local' },
];

run('自定义模型置顶且自营模型紧随其后', () => {
  const groups = groupCatalogProviders(providers);
  assert.deepEqual(PROVIDER_GROUP_ORDER, [
    'custom',
    'first_party',
    'popular',
    'native',
    'local',
    'catalog',
  ]);
  assert.deepEqual(groups.map((group) => group.group), PROVIDER_GROUP_ORDER);
  assert.deepEqual(groups[0].items.map((provider) => provider.id), ['custom-openai']);
  assert.deepEqual(groups[1].items.map((provider) => provider.id), ['acemodel']);
  assert.deepEqual(groups[2].items.map((provider) => provider.id), [
    'deepseek',
    'zhipuai',
    'kimi-for-coding',
    'openai',
    'anthropic',
    'grok',
  ]);
  assert.deepEqual(groups[3].items.map((provider) => provider.id), ['copilot']);
});

run('热门模型使用用户可识别品牌名并保留原名称搜索', () => {
  assert.equal(providerDisplayName(providers.find((provider) => provider.id === 'zhipuai')), 'GLM');
  assert.equal(providerDisplayName(providers.find((provider) => provider.id === 'kimi-for-coding')), 'Kimi');
  assert.equal(providerDisplayName(providers.find((provider) => provider.id === 'grok')), 'Grok');
  assert.deepEqual(
    groupCatalogProviders(providers, 'glm')[0].items.map((provider) => provider.id),
    ['zhipuai'],
  );
  assert.deepEqual(
    groupCatalogProviders(providers, 'xai')[0].items.map((provider) => provider.id),
    ['xai'],
  );
});

run('Ark 和火山方舟跨语言命中相同的供应商，保留原有子串结果及自动别名', () => {
  const ark = Object.freeze({ id: 'volcengine', name: 'Volcengine Ark', group: 'catalog' });
  const plan = { id: 'volcengine-coding-plan', name: 'Volcengine Ark Coding Plan' };
  const other = { id: 'moark', name: 'Moark' };
  const list = [other, ark, plan];
  const search = (query) => groupCatalogProviders(list, query).flatMap((group) => group.items);
  assert.deepEqual(search('  ArK '), [ark, plan, other]);
  for (const query of ['火山方舟', '方舟', '火山引擎', 'Volcengine Ark', 'volcengine']) {
    assert.deepEqual(search(query), [ark, plan]);
  }
  assert.deepEqual(search('volcengine-coding-plan'), [plan]);
  assert.deepEqual(search(''), list);
  assert.equal(providerDisplayName(ark, 'zh-CN'), '火山方舟');
  assert.equal(providerDisplayName(plan, 'zh-CN'), '火山方舟 Coding Plan');
  assert.equal(providerDisplayName(ark, 'en-US'), ark.name);
  assert.equal(providerDisplayName(other, 'zh-CN'), other.name);
  assert.equal(modelAliasProviderName(ark), ark.name);
  const saved = { name: 'personal', provider: 'openai', models_dev_provider_id: ark.id };
  for (const query of ['ark', '火山方舟', 'Volcengine Ark', 'volcengine', 'openai personal']) {
    assert.deepEqual(filterSavedModels([saved], query), [saved]);
  }
});

run('中文品牌名称区分地区和套餐，英文简称及目录原名仍可搜索', () => {
  for (const [id, name, label, alias] of [
    ['alibaba-cn', 'Alibaba (China)', '阿里云百炼（国内）', 'Qwen'],
    ['moonshotai-cn', 'Moonshot AI (China)', '月之暗面（国内）', 'Kimi'],
    ['zhipuai', 'Zhipu AI', '智谱 AI GLM', 'GLM'],
    ['siliconflow', 'SiliconFlow', '硅基流动', 'siliconflow'],
    ['deepseek', 'DeepSeek', '深度求索 DeepSeek', '深度求索'],
  ]) {
    const item = { id, name };
    assert.equal(providerDisplayName(item, 'zh-CN'), label);
    for (const query of [name, label, alias, id]) {
      assert.equal(groupCatalogProviders([item], query)[0].items[0], item);
    }
  }
});
