import assert from 'node:assert/strict';
import {
  actionTrustCommand,
  newPluginRunId,
  pluginActionErrorText,
  pluginActionExitNotice,
  pluginActionReplyEffects,
  pluginNotifyKind,
} from './pluginActions.js';
import {
  applyPluginActionEvent,
  applyPluginOptionsEvent,
  normalizePluginList,
  pluginOptionPatch,
  pluginRunsAndUrls,
  visiblePluginActions,
} from './plugins.js';

// 插件设置页按钮与敏感选项(openspec add-plugin-settings-actions)的前端整形。

const raw = {
  plugins: [{
    name: 'chat',
    optionsRevision: 4,
    options: [
      { key: 'region', type: 'string', title: 'Region', value: 'cn' },
      { key: 'token', type: 'string', title: 'Token', sensitive: true, hasValue: true, value: 'leak?' },
    ],
    actions: [
      { id: 'console', title: '控制台', kind: 'url', url: 'https://example.com' },
      { id: 'login', title: '登录', kind: 'connector', action: 'login' },
      { id: 'setup', title: '配置', kind: 'command', command: 'bin/tool setup', resident: true, trusted: false },
      { id: 'probe', title: '', kind: 'command', command: 'bin/tool probe', hidden: true },
      { id: 'page', title: '页面', kind: 'page', page: 'ui/setup.html' },
      { id: '', kind: 'url' },
    ],
    runningActions: ['setup'],
  }],
};

// 场景:报告里的敏感选项万一带了 value、按钮列表里有隐藏的、还没支持的 kind、缺 id 的。
// 期望:敏感值一律丢成 null、只留 hasValue;缺 id 的按钮丢掉;画在设置页上的只有可见且支持的种类;
// 会运行的程序与会访问的地址里带上 command 与 url 按钮(安装确认、概览里让用户看到)。
{
  const [plugin] = normalizePluginList(raw);
  const token = plugin.options.find((o) => o.key === 'token');
  assert.equal(token.value, null);
  assert.equal(token.hasValue, true);
  assert.equal(plugin.optionsRevision, 4);
  assert.deepEqual(plugin.actions.map((a) => a.id), ['console', 'login', 'setup', 'probe', 'page']);
  assert.deepEqual(visiblePluginActions(plugin).map((a) => a.id), ['console', 'login', 'setup', 'page']);
  assert.deepEqual(visiblePluginActions(plugin, ['url', 'connector', 'command']).map((a) => a.id),
    ['console', 'login', 'setup']);
  const { runs, urls } = pluginRunsAndUrls(plugin);
  assert.ok(runs.includes('bin/tool setup'));
  assert.ok(runs.includes('bin/tool probe'));
  assert.ok(urls.includes('https://example.com'));
  assert.deepEqual(plugin.runningActions, ['setup']);
}

// 场景:敏感选项提交密钥、提交 null(清除)、提交空串。
// 期望:密钥原样字符串;null 与空串都是 null(清除),不会把空串当密钥存进去。
{
  const token = { key: 'token', type: 'string', sensitive: true };
  assert.deepEqual(pluginOptionPatch(token, 'abc'), { token: 'abc' });
  assert.deepEqual(pluginOptionPatch(token, null), { token: null });
  assert.deepEqual(pluginOptionPatch(token, ''), { token: null });
}

// 场景:收到 plugin_options_changed;一条 revision 比手上新,一条比手上旧(接口返回先到了)。
// 期望:新的换掉选项并记下 revision,敏感值仍然只有 hasValue;旧的丢掉;别的插件不动。
{
  const list = normalizePluginList(raw);
  const next = applyPluginOptionsEvent(list, {
    plugin: 'chat',
    revision: 5,
    changed: ['region', 'token'],
    options: [
      { key: 'region', type: 'string', title: 'Region', value: 'eu' },
      { key: 'token', type: 'string', title: 'Token', sensitive: true, hasValue: false },
    ],
  });
  assert.notEqual(next, list);
  assert.equal(next[0].options[0].value, 'eu');
  assert.equal(next[0].options[1].hasValue, false);
  assert.equal(next[0].optionsRevision, 5);
  assert.deepEqual(next[0].optionsChanged, ['region', 'token']);
  const stale = applyPluginOptionsEvent(next, { plugin: 'chat', revision: 3, options: [] });
  assert.equal(stale, next);
  assert.equal(applyPluginOptionsEvent(next, { plugin: 'other', revision: 9, options: [] }), next);
}

// 场景:plugin_action 的 started / exit,以及其它类型的事件。
// 期望:started 把动作加进「还在运行」,exit 去掉;别的类型不动列表(同一对象)。
{
  const list = normalizePluginList(raw);
  const started = applyPluginActionEvent(list, { plugin: 'chat', action: 'probe', type: 'started' });
  assert.deepEqual(started[0].runningActions, ['setup', 'probe']);
  const exited = applyPluginActionEvent(started, { plugin: 'chat', action: 'setup', type: 'exit' });
  assert.deepEqual(exited[0].runningActions, ['probe']);
  assert.equal(applyPluginActionEvent(exited, { plugin: 'chat', action: 'probe', type: 'notify' }), exited);
}

// 场景:运行编号、409 需要确认、各种失败。
// 期望:编号只用服务端接受的字符;需要确认时拿到命令行;别的错误不算需要确认;错误码换成人话。
{
  assert.match(newPluginRunId(() => 0.123456789, () => 1700000000000), /^[A-Za-z0-9_-]{1,64}$/);
  const needsTrust = { status: 409, body: { error: 'ACTION_NEEDS_TRUST', command: 'bin/tool setup' } };
  assert.equal(actionTrustCommand(needsTrust), 'bin/tool setup');
  assert.equal(actionTrustCommand({ status: 409, body: { error: 'CONNECTOR_NOT_RUNNING' } }), null);
  assert.equal(pluginActionErrorText({ body: { error: 'CONNECTOR_NOT_RUNNING', message: 'x' } }), '消息通道没有连接');
  assert.equal(pluginActionErrorText({ body: { error: 'ACTION_START_FAILED', message: 'missing' } }),
    '程序没能启动：missing');
}

// 场景:command 动作结束的各种原因;notify 的 level;connector 动作的返回。
// 期望:用户自己停的、成功且没话说都不提示;失败给原因;非 http(s) 的网址不打开。
{
  assert.deepEqual(pluginActionExitNotice({ reason: 'stopped', ok: false }), { kind: '', text: '' });
  assert.deepEqual(pluginActionExitNotice({ reason: 'exited', ok: true }), { kind: '', text: '' });
  assert.deepEqual(pluginActionExitNotice({ reason: 'result', ok: true, message: '已登录' }), { kind: 'ok', text: '已登录' });
  assert.deepEqual(pluginActionExitNotice({ reason: 'result', ok: false }), { kind: 'err', text: '运行失败' });
  assert.deepEqual(pluginActionExitNotice({ reason: 'exit_code', exitCode: 2 }), { kind: 'err', text: '程序退出码 2' });
  assert.equal(pluginActionExitNotice({ reason: 'timeout' }).kind, 'err');
  assert.equal(pluginNotifyKind('error'), 'err');
  assert.equal(pluginNotifyKind('whatever'), 'info');
  assert.deepEqual(pluginActionReplyEffects({ ok: true, openUrl: 'javascript:alert(1)', message: '' }),
    { openUrl: '', notice: null });
  assert.deepEqual(pluginActionReplyEffects({ ok: true, openUrl: 'https://sso.example/a', message: '请登录' }),
    { openUrl: 'https://sso.example/a', notice: { kind: 'ok', text: '请登录' } });
  assert.equal(pluginActionReplyEffects({ ok: false }).notice.kind, 'err');
}

console.log('pluginActions tests passed');
