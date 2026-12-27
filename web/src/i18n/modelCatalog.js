// Catalog data stays bilingual even when the UI language changes. Keep the
// lookup keyed by provider ID so refreshed names and custom gateways are safe.
const providers = new Map();

function brand(aliases, labels) {
  for (const [id, zh] of Object.entries(labels)) {
    providers.set(id, { zh, aliases });
  }
}

brand(['Volcengine Ark', 'Ark', '火山引擎', '字节跳动', '豆包', 'Doubao'], {
  volcengine: '火山方舟',
  'volcengine-coding-plan': '火山方舟 Coding Plan',
});
brand(['Alibaba', '阿里巴巴', '通义千问', 'Qwen', 'DashScope'], {
  alibaba: '阿里云百炼',
  'alibaba-cn': '阿里云百炼（国内）',
  'alibaba-coding-plan': '阿里云百炼 Coding Plan',
  'alibaba-coding-plan-cn': '阿里云百炼 Coding Plan（国内）',
  'alibaba-token-plan': '阿里云百炼 Token Plan',
  'alibaba-token-plan-cn': '阿里云百炼 Token Plan（国内）',
});
brand(['Moonshot AI', 'Kimi'], {
  moonshotai: '月之暗面',
  'moonshotai-cn': '月之暗面（国内）',
  'kimi-for-coding': '月之暗面 Kimi 编程',
  'kimi-code-plan-cn': '月之暗面 Kimi 编程（国内）',
  'kimi-code-plan-global': '月之暗面 Kimi 编程（国际）',
});
brand(['Zhipu AI', '智谱 AI', 'GLM', '智谱清言'], {
  zhipuai: '智谱 AI GLM',
  'zhipuai-coding-plan': '智谱 AI Coding Plan',
  zai: '智谱 Z.AI',
  'zai-coding-plan': '智谱 Z.AI Coding Plan',
});
brand(['SiliconFlow'], {
  siliconflow: '硅基流动',
  'siliconflow-cn': '硅基流动（国内）',
});
brand(['DeepSeek'], { deepseek: '深度求索 DeepSeek' });
brand(['MiniMax'], {
  minimax: '稀宇 MiniMax',
  'minimax-cn': '稀宇 MiniMax（国内）',
  'minimax-coding-plan': '稀宇 Token Plan',
  'minimax-cn-coding-plan': '稀宇 Token Plan（国内）',
});
brand(['StepFun'], {
  stepfun: '阶跃星辰（国内）',
  'stepfun-ai': '阶跃星辰（国际）',
  'stepfun-step-plan': '阶跃星辰 Step Plan（国内）',
  'stepfun-ai-step-plan': '阶跃星辰 Step Plan（国际）',
});
brand(['Tencent', '混元', 'Hunyuan'], {
  'tencent-tokenhub': '腾讯云 TokenHub',
  'tencent-coding-plan': '腾讯云 Coding Plan（国内）',
  'tencent-token-plan': '腾讯云 Token Plan',
  'tencent-token-plan-intl': '腾讯云 Token Plan（国际）',
});
brand(['Xiaomi', 'MiMo'], {
  xiaomi: '小米 MiMo',
  'xiaomi-token-plan-cn': '小米 Token Plan（国内）',
  'xiaomi-token-plan-ams': '小米 Token Plan（欧洲）',
  'xiaomi-token-plan-sgp': '小米 Token Plan（新加坡）',
});
brand(['Huawei Cloud'], { 'huawei-maas': '华为云 MaaS' });
brand(['ModelScope'], { modelscope: '魔搭社区' });
brand(['Qiniu'], { 'qiniu-ai': '七牛云' });
brand(['SenseNova'], { sensenova: '商汤日日新' });
brand(['LongCat'], { longcat: '美团 LongCat' });
brand(['Bailing'], { bailing: '蚂蚁百灵' });

export function catalogProviderBrand(id) {
  return providers.get(id);
}

// First alias is the display prefix. The English token also works with the
// daemon's case-insensitive substring search on the original name and ID.
const families = new Map([
  ['qwen', ['通义千问', '千问', '通义']],
  ['deepseek', ['深度求索']],
  ['doubao', ['豆包']],
  ['glm', ['智谱']],
  ['kimi', ['月之暗面']],
  ['minimax', ['稀宇']],
  ['hunyuan', ['腾讯混元', '混元']],
  ['mimo', ['小米']],
  ['sensenova', ['商汤日日新', '日日新']],
  ['longcat', ['美团']],
]);
const familyToken = new RegExp(`(?:^|[^a-z0-9])(${[...families.keys()].join('|')})(?![a-z])`, 'i');

export function modelFamilyAliases(model) {
  const token = familyToken.exec(model?.name) || familyToken.exec(model?.id);
  return token ? families.get(token[1].toLowerCase()) : [];
}

export function catalogModelDisplayName(model, locale) {
  const name = model.name || model.id;
  if (locale !== 'zh-CN') return name;
  const [zh] = modelFamilyAliases(model);
  return zh && !name.includes(zh) ? `${zh} ${name}` : name;
}

export function modelFamilyQuery(query) {
  for (const [token, aliases] of families) {
    const alias = aliases.find((value) => query.startsWith(value));
    if (!alias) continue;
    const rest = query.slice(alias.length);
    // A pasted label may have the family token only in its ID, e.g.
    // "豆包 Seed 2.1 Pro". Look up the original name and verify its family.
    const useOriginal = /^\s/.test(rest) || rest.toLowerCase().includes(token);
    return { text: useOriginal ? rest.trim() : token + rest, alias };
  }
  return null;
}
