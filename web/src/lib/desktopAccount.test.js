import assert from 'node:assert/strict';
import { topBarQuickActionsForShell } from './topBarQuickActions.js';
import { buildStatusBarModelMenu, normalizeModelOptions, inputMultiplier, resolveHomeModelName, retainedModelOptions, sessionPickerOptions } from './sessionModel.js';
import { imageGenerationCanTest } from './imageGenerationSettings.js';
import { desktopLoginPhase, desktopPickerPhase } from './desktopLogin.js';

const desktop = signedIn => topBarQuickActionsForShell({ desktop: true, signedIn }).map(a => a.id);
assert.deepEqual(desktop(false), ['settings', 'virtual-office', 'appearance', 'about', 'feedback', 'check-updates', 'existing-links']);
assert.deepEqual(desktop(true), ['balance', 'wallet', 'switch-account', ...desktop(false), 'logout']);
const menu = options => topBarQuickActionsForShell({ desktop: true, loginAvailable: true, ...options });
assert.deepEqual(menu().map(a => a.id), [...desktop(false), 'login']);
assert.equal(menu().at(-1).label, '登陆ACEModel账号');
assert.deepEqual(menu({ loginAvailable: false }).map(a => a.id), desktop(false));
assert.deepEqual(menu({ signedIn: true }).map(a => a.id), desktop(true));
assert.deepEqual(menu({ loginPending: true }).map(a => a.id), [...desktop(false), 'cancel-login']);
assert.equal(menu({ androidApp: true }).some(a => a.id === 'login'), false);
assert.equal(menu({ desktop: false }).some(a => a.id === 'login'), false);
const options = normalizeModelOptions([
  { name: 'moonlight', model: 'moonlight', provider: 'openai' },
  { name: '(acecode:12) moonlight', model: 'moonlight', managed: true, input_multiplier: 0.05 },
]);
const result = buildStatusBarModelMenu({ modelOptions: options, selectedModelName: options[1].name });
assert.equal(result.items.length, 2);
const customOnly = [options[0]];
assert.equal(sessionPickerOptions(customOnly, options[1]), customOnly);
assert.deepEqual(sessionPickerOptions([], { name: options[1].name, deleted: true }), []);
assert.equal(sessionPickerOptions([], options[0])[0].name, 'moonlight');
assert.equal(resolveHomeModelName(customOnly, '', options[1].name), 'moonlight');
// 读列表失败时保留屏幕上的列表,只去掉不属于当前账号的模型。
assert.deepEqual(retainedModelOptions(options, 12), options);
assert.deepEqual(retainedModelOptions(options, 1), customOnly);
assert.deepEqual(retainedModelOptions(options, null), customOnly);
assert.deepEqual(retainedModelOptions(undefined, 12), []);
assert.equal(result.items[0].rate, undefined);
assert.equal(result.items[1].rate, '0.05×');
assert.equal(result.displayLabel, 'Moonlight');
assert.equal(inputMultiplier(0.002), '<0.01×');
assert.equal(inputMultiplier(null), '—');
assert.equal(resolveHomeModelName(options, 'moonlight'), 'moonlight');
assert.equal(resolveHomeModelName(options, 'moonlight', options[1].name), options[1].name);
assert.equal(resolveHomeModelName([], '', options[1].name), '');
assert.equal(imageGenerationCanTest({ source:'account' }, { account_available:true }), true);
assert.equal(imageGenerationCanTest({ source:'account' }, { account_available:false }), false);
console.log('[pass] Desktop account menu, managed models and images');

const signedOut = { account: null, revision: 0 };
const pending = { ...signedOut, pending: true };
const signedIn = { account: { id: 12 }, revision: 2 };
const switching = { ...signedIn, pending: true };
const other = { account: { id: 42 }, revision: 4 };
assert.equal(desktopLoginPhase({}, 'restore', signedOut), '');
assert.equal(desktopLoginPhase({}, 'restore', { ...signedOut, error: 'offline' }), '');
// 服务连不上但后台给出了存盘的账号:不弹等待框,直接用上次的模型。
assert.equal(desktopLoginPhase({}, 'restore', { ...signedIn, error: 'offline' }), '');
assert.equal(desktopLoginPhase({}, 'restore', signedIn), 'loading');
assert.equal(desktopLoginPhase(signedOut, 'login', pending), 'pending');
assert.equal(desktopLoginPhase(pending, 'status', pending), 'pending');
assert.equal(desktopLoginPhase(pending, 'cancel', signedOut), '');
assert.equal(desktopLoginPhase(pending, 'status', signedIn), 'loading');
assert.equal(desktopLoginPhase(switching, 'cancel', signedIn), '');
assert.equal(desktopLoginPhase(switching, 'status', other), 'loading');
assert.equal(desktopLoginPhase(switching, 'cancel', other), 'loading');
assert.equal(desktopLoginPhase(signedIn, 'sync', { ...signedIn, revision: 3 }), '');
assert.equal(desktopLoginPhase(signedIn, 'sync', other), 'loading');
assert.equal(desktopLoginPhase(signedIn, 'logout', signedOut), '');
for (const error of ['timeout', 'exchange', 'expired']) {
  assert.equal(desktopLoginPhase(pending, 'status', { ...signedOut, error }), '');
}
assert.equal(desktopLoginPhase(pending, 'status', { ...signedOut, error: 'offline' }), 'retry');
assert.equal(desktopLoginPhase(signedIn, 'retry', { ...signedIn, error: 'offline' }), 'failed');

const firstRead = { ...signedIn, phase: 'loading' };
const retryRead = { ...signedIn, phase: desktopLoginPhase(signedIn, 'retry', signedIn) };
assert.equal(retryRead.phase, 'reloading');
assert.equal(desktopPickerPhase(firstRead, options), '');
assert.equal(desktopPickerPhase(retryRead, options), '');
for (const missing of [null, [], customOnly]) {
  assert.equal(desktopPickerPhase(firstRead, missing), 'retry');
  assert.equal(desktopPickerPhase(retryRead, missing), missing === null ? 'failed' : 'empty');
}
assert.equal(desktopPickerPhase({ ...firstRead, ...other }, options), 'retry');
assert.equal(desktopPickerPhase({ ...retryRead, ...other }, options), 'failed');
assert.equal(desktopPickerPhase({ ...other, phase: 'pending' }, options), 'pending');
assert.equal(desktopPickerPhase({ ...signedIn, phase: '' }, []), '');
console.log('[pass] Desktop login waits for the current account picker and bounds automatic retries');
