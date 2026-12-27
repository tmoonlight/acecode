import { catalogProviderBrand } from '../i18n/modelCatalog.js';

const FIRST_PARTY_PROVIDER_SPECS = Object.freeze([
  Object.freeze({ id: 'acemodel', label: 'ACEModel' }),
]);

const POPULAR_PROVIDER_SPECS = Object.freeze([
  Object.freeze({ id: 'deepseek', label: 'DeepSeek' }),
  Object.freeze({ id: 'zhipuai', label: 'GLM' }),
  Object.freeze({ id: 'kimi-for-coding', label: 'Kimi' }),
  Object.freeze({ id: 'openai', label: 'OpenAI' }),
  Object.freeze({ id: 'anthropic', label: 'Anthropic' }),
  Object.freeze({ id: 'grok', label: 'Grok' }),
]);

const FIRST_PARTY_PROVIDER_BY_ID = new Map(
  FIRST_PARTY_PROVIDER_SPECS.map((item, index) => [item.id, { ...item, index }]),
);

const POPULAR_PROVIDER_BY_ID = new Map(
  POPULAR_PROVIDER_SPECS.map((item, index) => [item.id, { ...item, index }]),
);

export const PROVIDER_GROUP_LABELS = Object.freeze({
  first_party: '自营模型',
  custom: '自定义模型',
  popular: '热门模型',
  native: '原生与受管',
  local: '本地服务',
  catalog: '模型目录',
});

export const PROVIDER_GROUP_ORDER = Object.freeze([
  'custom',
  'first_party',
  'popular',
  'native',
  'local',
  'catalog',
]);

// Automatic profile names also use this helper, without a display locale.
export function providerDisplayName(provider, locale) {
  const zh = locale === 'zh-CN' && catalogProviderBrand(provider?.id)?.zh;
  if (zh) return zh;
  return FIRST_PARTY_PROVIDER_BY_ID.get(provider?.id)?.label
    || POPULAR_PROVIDER_BY_ID.get(provider?.id)?.label
    || provider?.name
    || provider?.id
    || '';
}

export function providerSearchText(provider) {
  const brand = catalogProviderBrand(provider?.id);
  return [
    providerDisplayName(provider),
    provider?.id,
    provider?.name,
    provider?.runtime_provider,
    provider?.models_dev_provider_id,
    brand?.zh,
    ...(brand?.aliases || []),
  ].filter(Boolean).join(' ').toLowerCase();
}

export function groupCatalogProviders(providers, query = '') {
  const needle = query.trim().toLowerCase();
  const groups = new Map();

  providers
    .filter((provider) => !needle || providerSearchText(provider).includes(needle))
    .forEach((provider) => {
      const firstParty = FIRST_PARTY_PROVIDER_BY_ID.get(provider.id);
      const popular = POPULAR_PROVIDER_BY_ID.get(provider.id);
      const group = firstParty ? 'first_party' : (popular ? 'popular' : (provider.group || 'catalog'));
      if (!groups.has(group)) groups.set(group, []);
      groups.get(group).push(provider);
    });

  const popularItems = groups.get('popular');
  if (popularItems) {
    popularItems.sort((left, right) => (
      POPULAR_PROVIDER_BY_ID.get(left.id).index - POPULAR_PROVIDER_BY_ID.get(right.id).index
    ));
  }

  // Keep substring matches (e.g. Moark), after direct brand matches (Ark).
  const catalog = groups.get('catalog');
  if (needle && catalog) {
    const direct = (item) => catalogProviderBrand(item.id)?.aliases
      .some((alias) => alias.toLowerCase() === needle) || false;
    catalog.sort((left, right) => Number(direct(right)) - Number(direct(left)));
  }

  return PROVIDER_GROUP_ORDER
    .filter((group) => groups.has(group))
    .map((group) => ({ group, items: groups.get(group) }));
}
