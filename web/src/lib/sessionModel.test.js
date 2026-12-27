import assert from 'node:assert/strict';
import {
  buildStatusBarModelMenu,
  isEmptyModelState,
  modelDisplayLabel,
  modelSelectValue,
  normalizeModelOptions,
  normalizeModelState,
  optionLabel,
  resolveHomeModelName,
  sessionModelReloadFeedback,
  selectedModelName,
  visibleSessionModelState,
  withCreateSessionModel,
  withCreateSessionPreferences,
} from './sessionModel.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('footer model label uses session model name instead of placeholder', () => {
  const state = normalizeModelState({ name: 'gpt-5', provider: 'copilot', model: 'gpt-5' });
  assert.equal(modelDisplayLabel(state, '—'), 'gpt-5');
});

run('deleted session model labels preserve missing saved model name', () => {
  const state = normalizeModelState({ name: 'fast', deleted: true, provider: 'copilot', model: 'old-model' });
  assert.equal(state.deleted, true);
  assert.equal(modelDisplayLabel(state, '—'), 'fast (deleted)');
  assert.equal(optionLabel(state), 'fast (deleted)');
});

run('session switch refresh can display a different selected model', () => {
  const a = normalizeModelState({ name: 'gpt-5', provider: 'copilot', model: 'gpt-5' });
  const b = normalizeModelState({ name: 'gpt-5.4', provider: 'copilot', model: 'gpt-5.4' });
  assert.equal(modelDisplayLabel(a), 'gpt-5');
  assert.equal(modelDisplayLabel(b), 'gpt-5.4');
});

run('empty model state displays unconfigured fallback', () => {
  const state = normalizeModelState({ name: '', provider: '', model: '' });
  assert.equal(isEmptyModelState(state), true);
  assert.equal(modelDisplayLabel(state, '未配置模型'), '未配置模型');
});

run('model options dedupe by preset name', () => {
  const options = normalizeModelOptions([
    { name: 'fast', provider: 'copilot', model: 'gpt-5' },
    { name: 'fast', provider: 'copilot', model: 'gpt-5' },
    { name: 'slow', provider: 'copilot', model: 'gpt-4o' },
  ]);
  assert.equal(options.length, 2);
  assert.equal(options[1].name, 'slow');
  assert.equal(optionLabel(options[0]), 'fast (copilot/gpt-5)');
});

run('model options preserve the catalog provider used by prefix icons', () => {
  const options = normalizeModelOptions([
    {
      name: 'aurora-moonlight',
      provider: 'openai',
      model: 'moonlight',
      models_dev_provider_id: 'acemodel',
    },
  ]);
  assert.equal(options[0].models_dev_provider_id, 'acemodel');

  const menu = buildStatusBarModelMenu({
    modelOptions: options,
    selectedModelName: 'aurora-moonlight',
  });
  assert.equal(menu.selectedOption.models_dev_provider_id, 'acemodel');
  assert.equal(menu.items[0].models_dev_provider_id, 'acemodel');
  assert.equal(menu.displayLabel, 'aurora-moonlight (acemodel/moonlight)');
  assert.equal(menu.items[0].label, 'aurora-moonlight (acemodel/moonlight)');
});

run('catalog identity replaces only the runtime provider in model labels', () => {
  assert.equal(optionLabel({
    name: 'Aurora-starrylight',
    provider: 'openai',
    model: 'starrylight',
    models_dev_provider_id: 'acemodel',
  }), 'Aurora-starrylight (acemodel/starrylight)');
  assert.equal(optionLabel({
    name: 'custom-gpt',
    provider: 'openai',
    model: 'gpt-5',
  }), 'custom-gpt (openai/gpt-5)');
  assert.equal(modelDisplayLabel({
    provider: 'openai',
    model: 'starrylight',
    models_dev_provider_id: 'acemodel',
  }), 'acemodel/starrylight');
});

run('pending select value rolls back to previous model when pending clears', () => {
  const previous = normalizeModelState({ name: 'slow', provider: 'copilot', model: 'slow-model' });
  assert.equal(selectedModelName(previous), 'slow');
  assert.equal(modelSelectValue(previous, 'fast'), 'fast');
  assert.equal(modelSelectValue(previous, ''), 'slow');
});

run('status bar model menu marks selected option active', () => {
  const menu = buildStatusBarModelMenu({
    selectedModelName: 'fast',
    modelOptions: [
      { name: 'fast', provider: 'openai', model: 'gpt-5' },
      { name: 'slow', provider: 'copilot', model: 'gpt-4o' },
    ],
    fallbackLabel: '加载中',
  });
  assert.equal(menu.displayLabel, 'fast (openai/gpt-5)');
  assert.deepEqual(menu.items.map((item) => [item.name, item.active]), [
    ['fast', true],
    ['slow', false],
  ]);
  assert.equal(menu.widthLabel, 'slow (copilot/gpt-4o)');
});

run('status bar model menu exposes deleted selected option state', () => {
  const menu = buildStatusBarModelMenu({
    selectedModelName: 'fast',
    modelOptions: [
      { name: 'fast', deleted: true },
      { name: 'slow', provider: 'copilot', model: 'gpt-4o' },
    ],
    fallbackLabel: '加载中',
  });
  assert.equal(menu.displayLabel, 'fast (deleted)');
  assert.equal(menu.displayDeleted, true);
  assert.deepEqual(menu.items.map((item) => [item.name, item.label, item.deleted, item.active]), [
    ['fast', 'fast (deleted)', true, true],
    ['slow', 'slow (copilot/gpt-4o)', false, false],
  ]);
});

run('status bar model menu uses fallback when no selection exists', () => {
  const menu = buildStatusBarModelMenu({
    selectedModelName: '',
    modelOptions: [{ name: 'fast', provider: 'openai', model: 'gpt-5' }],
    fallbackLabel: '加载中',
  });
  assert.equal(menu.displayLabel, '加载中');
  assert.equal(menu.items[0].active, false);
});

run('status bar model menu can display unconfigured fallback with no options', () => {
  const menu = buildStatusBarModelMenu({
    selectedModelName: '',
    modelOptions: [],
    fallbackLabel: '未配置模型',
  });
  assert.equal(menu.displayLabel, '未配置模型');
  assert.deepEqual(menu.items, []);
});

run('status bar model menu displays missing selected name without fake option', () => {
  const menu = buildStatusBarModelMenu({
    selectedModelName: 'manual-model',
    modelOptions: [{ name: 'fast', provider: 'openai', model: 'gpt-5' }],
    fallbackLabel: '加载中',
  });
  assert.equal(menu.displayLabel, 'manual-model');
  assert.deepEqual(menu.items.map((item) => item.name), ['fast']);
  assert.equal(menu.items.some((item) => item.active), false);
});

run('status bar model menu exposes longest label for intrinsic sizing', () => {
  const longLabel = 'very-long-model-profile-name-for-desktop-status-bar (openai/provider/model-with-a-very-long-routing-name)';
  const menu = buildStatusBarModelMenu({
    selectedModelName: 'short',
    modelOptions: [
      { name: 'short', provider: 'openai', model: 'gpt-5' },
      {
        name: 'very-long-model-profile-name-for-desktop-status-bar',
        provider: 'openai',
        model: 'provider/model-with-a-very-long-routing-name',
      },
    ],
    fallbackLabel: '加载中',
  });

  assert.equal(menu.widthLabel, longLabel);
});

run('home model selection initializes from configured default', () => {
  const options = [
    { name: 'fast', provider: 'openai', model: 'gpt-5' },
    { name: 'slow', provider: 'copilot', model: 'gpt-4o' },
  ];
  assert.equal(resolveHomeModelName(options, 'slow', ''), 'slow');
});

run('home model selection preserves an existing valid user choice', () => {
  const options = [
    { name: 'fast', provider: 'openai', model: 'gpt-5' },
    { name: 'slow', provider: 'copilot', model: 'gpt-4o' },
  ];
  assert.equal(resolveHomeModelName(options, 'slow', 'fast'), 'fast');
});

run('home model selection falls back to first option when default is unavailable', () => {
  const options = [
    { name: 'fast', provider: 'openai', model: 'gpt-5' },
  ];
  assert.equal(resolveHomeModelName(options, 'missing', ''), 'fast');
});

// 触发场景:「新会话沿用上次选择的模型」开着,用户在某个会话里把模型换成 fast 后回到首页
// (页面里还留着进会话前首页选的 slow),daemon 在 last_selected_model 里给 fast。
// 期望行为:首页用 fast,压过默认模型和页面里的旧选择。
run('home model selection follows the remembered last choice when the daemon sends one', () => {
  const options = [
    { name: 'fast', provider: 'openai', model: 'gpt-5' },
    { name: 'slow', provider: 'copilot', model: 'gpt-4o' },
  ];
  assert.equal(resolveHomeModelName(options, 'slow', '', 'fast'), 'fast');
  assert.equal(resolveHomeModelName(options, 'slow', 'slow', 'fast'), 'fast');
});

// 触发场景:开关关着,daemon 不带 last_selected_model(空串)。
// 期望行为:与原来完全一样 —— 页面里的选择 > 默认模型 > 第一个。
run('home model selection keeps the old order when no remembered choice is sent', () => {
  const options = [
    { name: 'fast', provider: 'openai', model: 'gpt-5' },
    { name: 'slow', provider: 'copilot', model: 'gpt-4o' },
  ];
  assert.equal(resolveHomeModelName(options, 'slow', '', ''), 'slow');
  assert.equal(resolveHomeModelName(options, 'slow', 'fast', ''), 'fast');
});

// 触发场景:上次选的模型后来被删了(或登录账号的模型目录还没同步到页面),列表里没有它。
// 期望行为:不选一个不存在的模型,退回默认模型。
run('home model selection ignores a remembered model that is no longer listed', () => {
  const options = [
    { name: 'fast', provider: 'openai', model: 'gpt-5' },
    { name: 'slow', provider: 'copilot', model: 'gpt-4o' },
  ];
  assert.equal(resolveHomeModelName(options, 'slow', '', 'deleted-model'), 'slow');
});

run('create session options include selected home model without mutating source', () => {
  const base = { initial_user_message: 'hello', auto_start: true };
  const next = withCreateSessionModel(base, 'fast');
  assert.deepEqual(next, { initial_user_message: 'hello', auto_start: true, name: 'fast' });
  assert.deepEqual(base, { initial_user_message: 'hello', auto_start: true });
});

run('create session options omit empty home model', () => {
  assert.deepEqual(withCreateSessionModel({ auto_start: false }, '  '), { auto_start: false });
});

run('create session preferences include selected model and permission mode', () => {
  const base = { initial_user_message: 'hello', auto_start: true };
  const next = withCreateSessionPreferences(base, { modelName: 'fast', permissionMode: 'yolo' });
  assert.deepEqual(next, {
    initial_user_message: 'hello',
    auto_start: true,
    name: 'fast',
    permission_mode: 'yolo',
  });
  assert.deepEqual(base, { initial_user_message: 'hello', auto_start: true });
});

run('create session preferences normalize removed plan mode to default', () => {
  const next = withCreateSessionPreferences({}, { permissionMode: 'plan' });
  assert.deepEqual(next, { permission_mode: 'default' });
});

run('create session preferences normalize permission mode aliases', () => {
  const next = withCreateSessionPreferences({}, { permissionMode: 'acceptEdits' });
  assert.deepEqual(next, { permission_mode: 'auto' });
});

run('create session preferences omit empty permission mode', () => {
  assert.deepEqual(withCreateSessionPreferences({ auto_start: false }, { permissionMode: '  ' }), {
    auto_start: false,
  });
});

// 触发场景:活动会话刷新返回三种成功 outcome;期望文案明确区分是否重建、
// 已是最新和无法解析。旧实现只说“模型列表已刷新”,会把普通 GET 当成重载。
run('session model reload outcomes have distinct feedback', () => {
  assert.deepEqual(sessionModelReloadFeedback('reloaded'), {
    kind: 'ok',
    text: '模型配置已重新加载',
  });
  assert.deepEqual(sessionModelReloadFeedback('already_current'), {
    kind: 'ok',
    text: '当前模型配置已是最新',
  });
  assert.deepEqual(sessionModelReloadFeedback('unresolvable'), {
    kind: 'ok',
    text: '模型配置不可用，已保留当前连接',
  });
});

// 触发场景:Provider 已发布但元数据持久化返回安全 warning;期望仍是成功/信息
// 提示并附加 warning,不能误报“刷新失败”而诱导重复操作。
run('session model reload warning stays non-error feedback', () => {
  assert.deepEqual(
    sessionModelReloadFeedback('reloaded', 'session metadata could not be persisted'),
    {
      kind: 'info',
      text: '模型配置已重新加载；session metadata could not be persisted',
    },
  );
});

// 触发场景:A 会话用 Pro、B 会话用 Plus,从 A 切到 B,B 的模型接口还没返回。
// 期望:立刻显示 B 的模型:先用切换前预取到的(带思考深度),没有就用侧栏行自带的名字。
// 回归:一直挂着 A 的模型,接口慢时要 5 秒才变成 B 的。
run('切到另一个会话后不再显示上一个会话的模型', () => {
  const loaded = { sid: 'a', state: normalizeModelState({ name: 'Pro', provider: 'openai', model: 'pro' }) };
  const ref = { model_name: 'Plus', provider: 'openai', model: 'plus', context_window: 8000 };
  const fromRow = visibleSessionModelState({ sid: 'b', loaded, ref });
  assert.equal(fromRow.name, 'Plus');
  assert.equal(fromRow.contextWindow, 8000);
  const prefetched = visibleSessionModelState({ sid: 'b', loaded, ref, prefetched: {
    name: 'Plus', provider: 'openai', model: 'plus', reasoning_effort: 'low' } });
  assert.equal(prefetched.reasoningEffort, 'low');
});

// 触发场景:B 的模型已读到之后,恢复完成又送来一份资料更旧的导航目标。
// 期望:继续用读到的那份(同一个对象),不退回导航目标自带的,否则思考深度会闪一下。
run('读到之后只认读到的那份', () => {
  const state = normalizeModelState({ name: 'Plus', provider: 'openai', model: 'plus' });
  const visible = visibleSessionModelState({ sid: 'b', loaded: { sid: 'b', state },
    prefetched: { name: 'Old' }, ref: { model_name: 'Old' } });
  assert.equal(visible, state);
});

// 触发场景:从搜索、通知等入口打开会话,导航目标不带模型信息;或者在首页。
// 期望:null,界面显示「加载中」。返回空状态会被当成「未配置模型」。
run('什么都不知道时是加载中而不是未配置模型', () => {
  const loaded = { sid: 'a', state: normalizeModelState({ name: 'Pro' }) };
  assert.equal(visibleSessionModelState({ sid: 'b', loaded, ref: { sessionId: 'b' } }), null);
  assert.equal(visibleSessionModelState({ sid: '', loaded, ref: null }), null);
});

run('session and saved model normalization preserves reasoning without mutating either input', () => {
  const reasoning = { supported: true, default_enabled: true, supported_efforts: ['low', 'high'], default_effort: 'high' };
  const saved = { name: 'fake', provider: 'openai', reasoning };
  const state = normalizeModelState({ ...saved, reasoning_effort: 'low' });
  assert.equal(state.reasoningEffort, 'low');
  assert.deepEqual(state.reasoning.supported_efforts, ['low', 'high']);
  assert.equal(normalizeModelState(state).reasoningEffort, 'low');
  assert.equal(normalizeModelOptions([saved])[0].reasoningEffort, null);
  assert.equal(Object.hasOwn(saved, 'reasoning_effort'), false);
  state.reasoning.supported_efforts.push('max');
  assert.deepEqual(saved.reasoning.supported_efforts, ['low', 'high']);
});

run('new task effort is passed only to session creation with explicit default reset', () => {
  const source = { cwd: '/tmp/fake' };
  const selected = withCreateSessionPreferences(source, { modelName: 'fake', reasoningEffort: 'high' });
  assert.equal(selected.reasoning_effort, 'high');
  assert.equal(source.reasoning_effort, undefined);
  assert.equal(withCreateSessionPreferences(selected, { reasoningEffort: null }).reasoning_effort, null);
  assert.equal(Object.hasOwn(withCreateSessionPreferences(source), 'reasoning_effort'), false);
});
