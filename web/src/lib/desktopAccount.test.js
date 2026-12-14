import assert from 'node:assert/strict';
import { topBarQuickActionsForShell } from './topBarQuickActions.js';
import { buildStatusBarModelMenu, normalizeModelOptions, inputMultiplier, resolveHomeModelName, sessionPickerOptions } from './sessionModel.js';
import { imageGenerationCanTest } from './imageGenerationSettings.js';

const desktop = signedIn => topBarQuickActionsForShell({ desktop: true, signedIn }).map(a => a.id);
assert.deepEqual(desktop(false), ['settings', 'virtual-office', 'appearance', 'about', 'check-updates', 'existing-links']);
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
