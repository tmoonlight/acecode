import { normalizeModelReasoning } from './modelReasoning.js';
// web/src/lib/modelManager.js
// 提交前的快速校验,避免没必要的 4xx 往返。规则与后端 saved_models_editor
// 保持一致;后端是真值源,前端不重复实现复杂分支。

import { expandModelAliases } from './modelAlias.js';
import { providerSearchText } from './providerCatalogGroups.js';
import { modelFamilyAliases, modelFamilyQuery } from '../i18n/modelCatalog.js';

export const MODEL_CAPABILITY_OPTIONS = [
  {
    id: 'vision',
    label: '视觉',
    icon: 'eye',
    colorClass: 'border-capability-vision text-capability-vision',
    aliases: ['vision', 'image', 'multimodal', 'mm', '看图', '图像'],
  },
  {
    id: 'web_search',
    label: '联网',
    icon: 'globe',
    colorClass: 'border-capability-web text-capability-web',
    aliases: ['websearch', 'web_search', 'web', 'search', '联网', '搜索'],
  },
  {
    id: 'reasoning',
    label: '推理',
    icon: 'brain',
    colorClass: 'border-capability-reasoning text-capability-reasoning',
    aliases: ['reasoning', 'think', 'thinking', '推理', '思考'],
  },
  {
    id: 'tool_use',
    label: '工具',
    icon: 'tool',
    colorClass: 'border-capability-tool text-capability-tool',
    aliases: ['tool', 'tools', 'tool_use', 'function', 'function_calling', '工具', '函数'],
  },
  {
    id: 'rerank',
    label: '重排',
    icon: 'list',
    colorClass: 'border-capability-rerank text-capability-rerank',
    aliases: ['rerank', 'rank', 'ranking', '重排', '排序'],
  },
  {
    id: 'embedding',
    label: '嵌入',
    icon: 'embedding',
    colorClass: 'border-capability-embedding text-capability-embedding',
    aliases: ['embedding', 'embed', 'vector', '向量', '嵌入'],
  },
];

const MODEL_CAPABILITY_BY_ID = new Map(
  MODEL_CAPABILITY_OPTIONS.map((option) => [option.id, option]),
);

export function modelCapabilityPresentation(capability) {
  const id = typeof capability === 'string' ? capability : '';
  const definition = MODEL_CAPABILITY_BY_ID.get(id);
  if (definition) return { ...definition, known: true };
  return {
    id,
    label: id,
    icon: 'tool',
    colorClass: 'border-capability-unknown text-capability-unknown',
    aliases: [],
    known: false,
  };
}

export const DEFAULT_MODEL_CAPABILITIES = ['tool_use'];
export const OPENAI_DEFAULT_BASE_URL = 'https://api.openai.com/v1';
export const ANTHROPIC_DEFAULT_BASE_URL = 'https://api.anthropic.com/v1';

export function defaultBaseUrlForProvider(provider) {
  if (provider === 'openai') return OPENAI_DEFAULT_BASE_URL;
  if (provider === 'anthropic') return ANTHROPIC_DEFAULT_BASE_URL;
  return '';
}

export function baseUrlForProviderSwitch(provider, currentBaseUrl = '') {
  const current = String(currentBaseUrl || '').trim();
  const defaultUrl = defaultBaseUrlForProvider(provider);
  if (!defaultUrl) return '';
  if (!current) return defaultUrl;
  if (provider === 'openai' && current === ANTHROPIC_DEFAULT_BASE_URL) return defaultUrl;
  if (provider === 'anthropic' && current === OPENAI_DEFAULT_BASE_URL) return defaultUrl;
  return current;
}

function isValidCapabilityTag(tag) {
  return typeof tag === 'string' && tag.length > 0 && !/[\u0000-\u001f\u007f]/.test(tag);
}

const HEADER_NAME_RE = /^[A-Za-z0-9!#$%&'*+\-.^_`|~]+$/;
const ENV_NAME_RE = /^[A-Za-z0-9_]+$/;
const RELAXED_JSON_WHITESPACE_RE = /\s/u;

function hasControlChars(value) {
  return /[\u0000-\u001f\u007f]/.test(value);
}

function validateHeaderTemplate(value) {
  let pos = 0;
  while (pos < value.length) {
    const open = value.indexOf('{env:', pos);
    const closeBeforeOpen = value.indexOf('}', pos);
    if (open === -1) return closeBeforeOpen === -1;
    if (closeBeforeOpen !== -1 && closeBeforeOpen < open) return false;
    const close = value.indexOf('}', open + 5);
    if (close === -1) return false;
    const name = value.slice(open + 5, close);
    if (!ENV_NAME_RE.test(name)) return false;
    pos = close + 1;
  }
  return true;
}

export function validateRequestHeaders(headers, provider = 'openai') {
  if (headers === undefined || headers === null) return { ok: true };
  if (typeof headers !== 'object' || Array.isArray(headers)) {
    return { ok: false, code: 'INVALID_REQUEST_HEADER' };
  }
  const entries = Object.entries(headers);
  if (entries.length === 0) return { ok: true };
  if (provider !== 'openai' && provider !== 'anthropic') {
    return { ok: false, code: 'INVALID_REQUEST_HEADER' };
  }

  const seen = new Set();
  for (const [name, value] of entries) {
    if (typeof value !== 'string') return { ok: false, code: 'INVALID_REQUEST_HEADER' };
    if (!name || !HEADER_NAME_RE.test(name)) return { ok: false, code: 'INVALID_REQUEST_HEADER' };
    const lower = name.toLowerCase();
    if (seen.has(lower)) return { ok: false, code: 'INVALID_REQUEST_HEADER' };
    seen.add(lower);
    if (lower === 'content-type') return { ok: false, code: 'INVALID_REQUEST_HEADER' };
    if (hasControlChars(value)) return { ok: false, code: 'INVALID_REQUEST_HEADER' };
    if (!validateHeaderTemplate(value)) return { ok: false, code: 'INVALID_REQUEST_HEADER' };
  }
  return { ok: true };
}

function normalizeRequestHeadersJsonText(raw) {
  let normalized = '';
  let inString = false;
  let escaped = false;

  for (let index = 0; index < raw.length; index += 1) {
    const ch = raw[index];
    if (inString) {
      normalized += ch;
      if (escaped) escaped = false;
      else if (ch === '\\') escaped = true;
      else if (ch === '"') inString = false;
      continue;
    }

    if (ch === '"') {
      inString = true;
      normalized += ch;
      continue;
    }
    if (ch === ',') {
      let next = index + 1;
      while (next < raw.length && RELAXED_JSON_WHITESPACE_RE.test(raw[next])) next += 1;
      if (raw[next] === '}' || raw[next] === ']') continue;
    }
    normalized += RELAXED_JSON_WHITESPACE_RE.test(ch) ? ' ' : ch;
  }
  return normalized;
}

export function parseRequestHeadersJson(value, provider = 'openai') {
  const raw = String(value ?? '').trim();
  if (!raw) return { ok: true, headers: undefined };
  let parsed;
  try {
    parsed = JSON.parse(normalizeRequestHeadersJsonText(raw));
  } catch {
    return { ok: false, code: 'INVALID_REQUEST_HEADER' };
  }
  const valid = validateRequestHeaders(parsed, provider);
  if (!valid.ok) return valid;
  return { ok: true, headers: parsed };
}

export function formatRequestHeadersJson(headers) {
  if (!headers || typeof headers !== 'object' || Array.isArray(headers)) return '';
  if (Object.keys(headers).length === 0) return '';
  return JSON.stringify(headers, null, 2);
}

export function normalizeModelCapabilities(capabilities) {
  if (!Array.isArray(capabilities)) return [];
  const seen = new Set();
  const out = [];
  capabilities.forEach((tag) => {
    if (!isValidCapabilityTag(tag) || seen.has(tag)) return;
    seen.add(tag);
    out.push(tag);
  });
  return out;
}

export function validateModelDraft(draft) {
  if (!draft || typeof draft !== 'object') return { ok: false, code: 'BAD_REQUEST' };
  const { name, provider, model, base_url, api_key, context_window, capabilities, request_headers } = draft;
  if (!name || typeof name !== 'string' || name.length === 0)
    return { ok: false, code: 'INVALID_NAME' };
  if (name.startsWith('(')) return { ok: false, code: 'RESERVED_NAME' };
  if (provider !== 'openai' && provider !== 'anthropic' && provider !== 'copilot')
    return { ok: false, code: 'UNKNOWN_PROVIDER' };
  if (!model) return { ok: false, code: 'MISSING_MODEL' };
  if (provider === 'openai' || provider === 'anthropic') {
    if (!base_url) return { ok: false, code: 'MISSING_BASE_URL' };
    if (!api_key) return { ok: false, code: 'INVALID_API_KEY' };
  }
  if (context_window !== undefined && context_window !== null) {
    const parsed = Number(context_window);
    if (!Number.isInteger(parsed) || parsed < 0 || parsed > 2147483647) {
      return { ok: false, code: 'INVALID_CONTEXT_WINDOW' };
    }
  }
  if (capabilities !== undefined && capabilities !== null) {
    if (!Array.isArray(capabilities)) return { ok: false, code: 'INVALID_CAPABILITY' };
    const normalized = normalizeModelCapabilities(capabilities);
    if (normalized.length !== capabilities.length) {
      return { ok: false, code: 'INVALID_CAPABILITY' };
    }
  }
  const requestHeaders = validateRequestHeaders(request_headers, provider);
  if (!requestHeaders.ok) return requestHeaders;
  return { ok: true };
}

export function splitModelIds(value) {
  const seen = new Set();
  const out = [];
  String(value || '')
    .split(',')
    .map((s) => s.trim())
    .filter(Boolean)
    .forEach((id) => {
      if (seen.has(id)) return;
      seen.add(id);
      out.push(id);
    });
  return out;
}

export function filterModelIds(models, query) {
  const ids = Array.isArray(models) ? models : [];
  const terms = String(query || '')
    .trim()
    .toLowerCase()
    .split(/\s+/)
    .filter(Boolean);
  if (terms.length === 0) return ids;
  return ids.filter((id) => {
    const haystack = String(id || '').toLowerCase();
    return terms.every((term) => haystack.includes(term));
  });
}

function modelSearchTerms(query) {
  return String(query || '')
    .trim()
    .toLowerCase()
    .split(/\s+/)
    .filter(Boolean)
    .map((term) => ({ term, family: modelFamilyQuery(term) }));
}

function matchesModelTerms(terms, model, fields) {
  const aliases = modelFamilyAliases(model);
  const text = [...fields, ...aliases].filter(Boolean).join(' ').toLowerCase();
  return terms.every(({ term, family }) => text.includes(term)
    || (family && aliases.includes(family.alias) && text.includes(family.text)));
}

export function filterProviderModels(models, query) {
  const list = Array.isArray(models) ? models : [];
  const terms = modelSearchTerms(query);
  if (terms.length === 0) return list;
  return list.filter((model) => matchesModelTerms(terms, model, [model?.id, model?.name]));
}

export function capabilitySearchText(capabilities) {
  const ids = normalizeModelCapabilities(capabilities);
  if (ids.length === 0) return '';
  const definitionById = new Map(MODEL_CAPABILITY_OPTIONS.map((item) => [item.id, item]));
  return ids
    .flatMap((id) => {
      const def = definitionById.get(id);
      return def ? [id, def.label, ...(def.aliases || [])] : [id];
    })
    .join(' ')
    .toLowerCase();
}

export function filterSavedModels(models, query) {
  const list = Array.isArray(models) ? models : [];
  const terms = modelSearchTerms(query);
  if (terms.length === 0) return list;
  return list.filter((model) => matchesModelTerms(terms, { id: model?.model }, [
    model?.name,
    model?.provider,
    model?.model,
    providerSearchText({ id: model?.models_dev_provider_id }),
    capabilitySearchText(model?.capabilities),
  ]));
}

export function canDeleteSavedModel({ name = '', busy = false } = {}) {
  const target = String(name || '');
  if (!target || busy) return false;
  return true;
}

export function isIntegerContextWindowKInput(value) {
  return /^\d*$/.test(String(value ?? ''));
}

export function parseContextWindowK(value) {
  const raw = String(value ?? '').trim();
  if (!raw) return { ok: true, tokens: null };
  if (!/^\d+$/.test(raw)) {
    return { ok: false, code: 'INVALID_CONTEXT_WINDOW' };
  }
  const k = Number(raw);
  const tokens = k * 1000;
  if (!Number.isFinite(k) || k <= 0 || tokens <= 0 || tokens > 2147483647) {
    return { ok: false, code: 'INVALID_CONTEXT_WINDOW' };
  }
  return { ok: true, tokens };
}

export function formatContextWindowK(tokens) {
  const value = Number(tokens);
  if (!Number.isFinite(value) || value <= 0) return '';
  const k = Math.floor(value / 1000);
  return k > 0 ? String(k) : '';
}

function positiveContextWindow(value) {
  const parsed = Number(value);
  if (!Number.isInteger(parsed) || parsed <= 0 || parsed > 2147483647) return 0;
  return parsed;
}

export function normalizeModelProbeResult(result) {
  const models = [];
  const seen = new Set();
  const contextWindows = {};
  const capabilitiesByModel = {};
  const reasoningByModel = {};
  const addContext = (id, tokens) => {
    const key = String(id || '').trim();
    if (!key) return;
    const parsed = positiveContextWindow(tokens);
    if (parsed > 0) contextWindows[key] = parsed;
  };
  const addModel = (id, tokens) => {
    const key = String(id || '').trim();
    if (!key) return;
    if (!seen.has(key)) {
      seen.add(key);
      models.push(key);
    }
    addContext(key, tokens);
  };
  const addCapabilities = (id, capabilities) => {
    const key = String(id || '').trim();
    if (!key) return;
    const normalized = normalizeModelCapabilities(capabilities);
    if (normalized.length > 0) capabilitiesByModel[key] = normalized;
  };

  const rawModels = Array.isArray(result?.models) ? result.models : [];
  rawModels.forEach((item) => {
    if (typeof item === 'string') {
      addModel(item, result?.model_context_windows?.[item]);
      return;
    }
    if (!item || typeof item !== 'object') return;
    const id = item.id || item.model || item.name;
    addModel(id, item.context_window || item.contextWindow);
    addCapabilities(id, item.capabilities);
  });

  const map = result?.model_context_windows;
  if (map && typeof map === 'object' && !Array.isArray(map)) {
    Object.entries(map).forEach(([id, tokens]) => addContext(id, tokens));
  }

  const capabilityMap = result?.model_capabilities;
  if (capabilityMap && typeof capabilityMap === 'object' && !Array.isArray(capabilityMap)) {
    Object.entries(capabilityMap).forEach(([id, capabilities]) => {
      addCapabilities(id, capabilities);
    });
  }

  for (const id of models) {
    reasoningByModel[id] = normalizeModelReasoning(result?.model_reasoning?.[id]);
  }
  return { models, contextWindows, capabilitiesByModel, reasoningByModel };
}

// 把多选草稿拆成每个模型一份的单模型草稿。名字按 modelAlias.js 的规则展开:
// 单选 = 别名原样(空则模型 ID),多选 = <别名前缀>-<模型 ID>,并对 existingNames
// (已保存条目)去重。editing 模式只拆不改名 —— 编辑现有条目时空名应当报
// INVALID_NAME 而不是悄悄改成模型 ID,交给 buildModelMutationPayload 处理。
export function buildModelDraftsFromSelection(
  draft,
  { existingNames = [], editing = false } = {},
) {
  const ids = splitModelIds(draft?.model);
  if (ids.length === 0) return [];
  const alias = String(draft?.name || '').trim();
  const names = editing
    ? ids.map(() => alias)
    : expandModelAliases(alias, ids, { existingNames });
  return ids.map((modelId, index) => ({
    ...draft,
    name: names[index],
    model: modelId,
  }));
}
