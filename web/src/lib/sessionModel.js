import { normalizeModelReasoning } from './modelReasoning.js';
import { normalizePermissionMode } from './permissionMode.js';

export function inputMultiplier(value) {
  if (!Number.isFinite(value) || value < 0) return '—';
  if (value > 0 && value < 0.01) return '<0.01×';
  return Number(value.toFixed(2)) + '×';
}

const accountModel = /^\(acecode:\d+\) (.+)$/;
export function accountModelLabel(name) {
  const id = accountModel.exec(name)?.[1];
  if (!id) return name;
  return ({ aurora: 'Aurora', moonlight: 'Moonlight', starrylight: 'Starrylight' })[id] || id;
}

export function normalizeModelState(raw) {
  if (!raw || typeof raw !== 'object') return null;
  return {
    name: String(raw.name || raw.model_name || raw.model_preset || ''),
    ...(raw.managed ? { managed: true, input_multiplier: raw.input_multiplier } : {}),
    provider: String(raw.provider || ''),
    reasoning: normalizeModelReasoning(raw.reasoning),
    reasoningEffort: raw.reasoning_effort ?? raw.reasoningEffort ?? null,
    model: String(raw.model || ''),
    models_dev_provider_id: String(raw.models_dev_provider_id || raw.modelsDevProviderId || ''),
    contextWindow: Number(raw.context_window || raw.contextWindow || 0) || 0,
    deleted: !!(raw.deleted || raw.model_deleted || raw.modelDeleted),
  };
}

export function modelDisplayLabel(state, fallback = '加载中') {
  const normalized = normalizeModelState(state);
  if (!normalized) return fallback;
  if (accountModel.test(normalized.name)) {
    return accountModelLabel(normalized.name) + (normalized.deleted ? ' (deleted)' : '');
  }
  if (normalized.deleted && normalized.name) return `${normalized.name} (deleted)`;
  if (normalized.name) return normalized.name;
  const displayProvider = normalized.models_dev_provider_id || normalized.provider;
  if (displayProvider && normalized.model) return `${displayProvider}/${normalized.model}`;
  return normalized.model || fallback;
}

export function isEmptyModelState(state) {
  const normalized = normalizeModelState(state);
  return !!normalized && !normalized.name && !normalized.provider && !normalized.model;
}

// 会话行 / 导航目标自带的模型信息(没有思考深度)。
export function sessionRefModelState(ref) {
  return normalizeModelState({
    name: ref?.model_name || ref?.model_preset,
    provider: ref?.provider,
    model: ref?.model,
    context_window: ref?.context_window,
    deleted: ref?.deleted || ref?.model_deleted || ref?.modelDeleted,
  });
}

// 输入框该显示哪个模型状态。loaded = {sid, state} 是最近一次读到的,只认它自己的会话:切换会话
// 后新会话的还没读回来时,用切换前预取到的,再不行用导航目标自带的,绝不显示上一个会话的。
// 都没有时返回 null(显示「加载中」),不能返回空状态:那表示「这个会话没有配置模型」。
export function visibleSessionModelState({ sid, loaded, prefetched, ref } = {}) {
  if (!sid) return null;
  if (loaded?.sid === sid) return loaded.state;
  const known = normalizeModelState(prefetched) || sessionRefModelState(ref);
  return isEmptyModelState(known) ? null : known;
}

export function selectedModelName(state) {
  return normalizeModelState(state)?.name || '';
}

export function modelSelectValue(state, pendingName = '') {
  return String(pendingName || '') || selectedModelName(state);
}

export function normalizeModelOptions(list) {
  const source = Array.isArray(list) ? list : [];
  const seen = new Set();
  const out = [];
  for (const item of source) {
    const state = normalizeModelState(item);
    if (!state?.name || seen.has(state.name)) continue;
    seen.add(state.name);
    out.push(state);
  }
  return out;
}

export function sessionPickerOptions(options, current) {
  const state = normalizeModelState(current);
  // A running session can still reference a model no longer published.
  if (!state?.name || state.managed || accountModel.test(state.name) ||
      options.some(option => option.name === state.name)) return options;
  return [state, ...options];
}

export function optionLabel(option) {
  const state = normalizeModelState(option);
  if (!state) return '';
  if (state.managed) return accountModelLabel(state.name);
  if (state.deleted && state.name) return `${state.name} (deleted)`;
  const displayProvider = state.models_dev_provider_id || state.provider;
  if (state.name && displayProvider && state.model) {
    return `${state.name} (${displayProvider}/${state.model})`;
  }
  return modelDisplayLabel(state, '');
}

function visualColumns(text) {
  let columns = 0;
  for (const ch of String(text || '')) {
    columns += ch.charCodeAt(0) > 127 ? 2 : 1;
  }
  return columns;
}

export function buildStatusBarModelMenu({ modelOptions = [], selectedModelName = '', fallbackLabel = '—' } = {}) {
  const options = normalizeModelOptions(modelOptions);
  const selected = String(selectedModelName || '');
  const selectedOption = options.find((option) => option.name === selected);
  const displayLabel = selectedOption
    ? optionLabel(selectedOption)
    : (selected || String(fallbackLabel || '—'));
  const items = options.map((option) => ({
    ...(option.managed ? { managed: true, rate: inputMultiplier(option.input_multiplier) } : {}),
    name: option.name,
    label: optionLabel(option),
    provider: option.provider,
    model: option.model,
    models_dev_provider_id: option.models_dev_provider_id,
    deleted: option.deleted,
    active: option.name === selected,
  }));
  const widthLabel = [displayLabel, ...items.map((item) => item.label)]
    .reduce((longest, label) => (
      visualColumns(label) > visualColumns(longest) ? label : longest
    ), '');
  return {
    displayLabel,
    displayDeleted: !!selectedOption?.deleted,
    selectedOption: selectedOption || null,
    widthLabel: widthLabel || displayLabel,
    items,
  };
}

// rememberedName = daemon 在 GET /api/config/default-model 里给的 last_selected_model:只有
// 「新会话沿用上次选择的模型」开着时才有。它压过页面里留着的旧选择(在会话里换过模型再回首页);
// 没有或已不在列表里时照旧:页面里的选择 > 默认模型 > 第一个。
// A failed read says nothing about which models exist. Keep the list on screen,
// except account models that belong to a login no longer in use.
export function retainedModelOptions(previous = [], accountId = null) {
  const prefix = accountId == null ? '' : `(acecode:${accountId}) `;
  return previous.filter(option => !option.managed || (!!prefix && option.name.startsWith(prefix)));
}

export function resolveHomeModelName(modelOptions = [], defaultModelName = '', previousName = '', rememberedName = '') {
  const options = normalizeModelOptions(modelOptions);
  const hasOption = (name) => !!name && options.some((option) => option.name === name);
  const remembered = String(rememberedName || '');
  if (hasOption(remembered)) return remembered;
  const previous = String(previousName || '');
  if (hasOption(previous)) return previous;
  const defaultName = String(defaultModelName || '');
  if (hasOption(defaultName)) return defaultName;
  return options[0]?.name || (accountModel.test(previous) ? '' : previous) || defaultName || '';
}

export function sessionModelReloadFeedback(outcome, warning = '') {
  const text = {
    reloaded: '模型配置已重新加载',
    already_current: '当前模型配置已是最新',
    unresolvable: '模型配置不可用，已保留当前连接',
  }[String(outcome || '')] || '模型配置已检查';
  const sanitizedWarning = String(warning || '').trim();
  return {
    kind: sanitizedWarning ? 'info' : 'ok',
    text: sanitizedWarning ? `${text}；${sanitizedWarning}` : text,
  };
}

export function withCreateSessionModel(options = {}, modelName = '') {
  return withCreateSessionPreferences(options, { modelName });
}

export function withCreateSessionPreferences(options = {}, { modelName = '', permissionMode = '', reasoningEffort = undefined } = {}) {
  const next = { ...(options && typeof options === 'object' ? options : {}) };
  const name = String(modelName || '').trim();
  if (name) next.name = name;
  if (reasoningEffort !== undefined) next.reasoning_effort = reasoningEffort;
  const mode = String(permissionMode || '').trim();
  if (mode) next.permission_mode = normalizePermissionMode(mode);
  return next;
}
