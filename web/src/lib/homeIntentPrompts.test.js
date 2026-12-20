import assert from 'node:assert/strict';
import {
  DEFAULT_HOME_INTENT_PROMPTS, HOME_INTENT_CATEGORIES, HOME_INTENT_REFRESH_MS,
  createHomeIntentController, homeIntentErrorMessage, homeIntentPromptRef,
  isHomeIntentRefreshShortcut, normalizeHomeIntentPrompts,
} from './homeIntentPrompts.js';
import { homeWorkspaceOptionForHash } from './homeWorkspaceSelection.js';

const generated = {
  category: 'execution', title: '完成任务', description: '验证剩余修改', prompt: '请完成剩余任务并验证。',
  workspace: { hash: 'other', cwd: 'N:/other', name: 'Other', noWorkspace: false },
  source_session_id: 'source',
};
async function test(name, fn) { await fn(); console.log(`[pass] home intent: ${name}`); }
function fixture() {
  let time = 1000;
  const timers = new Map();
  const calls = [];
  const errors = [];
  let timerId = 0;
  const response = () => ({ suggestions: [generated], next_refresh_at_ms: time + HOME_INTENT_REFRESH_MS });
  const api = {
    async getHomeIntentPrompts() { calls.push('read'); return { suggestions: [], next_refresh_at_ms: 0 }; },
    async refreshHomeIntentPrompts(force) { calls.push(force ? 'force' : 'refresh'); return response(); },
  };
  const controller = createHomeIntentController({ api, now: () => time, onError: (error) => errors.push(error),
    setTimer: (callback, delay) => { const id = ++timerId; timers.set(id, { callback, at: time + delay }); return id; },
    clearTimer: (id) => timers.delete(id),
  });
  return { api, controller, calls, errors, timers, response,
    advance(ms) { time += ms; },
    async flush() { for (let i = 0; i < 15; i += 1) await Promise.resolve(); },
    async tick(ms = 0) {
      time += ms;
      for (const [id, timer] of [...timers]) if (timer.at <= time) { timers.delete(id); timer.callback(); }
      for (let i = 0; i < 15; i += 1) await Promise.resolve();
    },
  };
}

await test('four editable defaults and the original SVG mapping', () => {
  assert.equal(DEFAULT_HOME_INTENT_PROMPTS.length, 4);
  assert.deepEqual(DEFAULT_HOME_INTENT_PROMPTS.map((x) => HOME_INTENT_CATEGORIES[x.category].icon),
    ['edit', 'searchSparkle', 'run', 'lightbulb']);
  assert.ok(DEFAULT_HOME_INTENT_PROMPTS.every((item) => item.prompt.length > 30));
});

// 场景：模型建议生成失败时首页展示默认卡片。
// 期望：每张默认卡片都有标题下方的灰色说明。
// 回归：说明字段曾被删掉，首页卡片只剩粗体标题。
await test('default cards keep a one-line description under the title', () => {
  for (const item of DEFAULT_HOME_INTENT_PROMPTS) {
    assert.equal(typeof item.description, 'string');
    assert.ok(item.description.trim().length > 0, item.title);
    assert.notEqual(item.description, item.title);
  }
});

// 场景：手动按 Ctrl+Y 刷新失败，失败可能来自服务端错误码、请求超时或旧版 daemon 没有该接口。
// 期望：每种原因给出能指导下一步的提示；只有模型请求失败时才让用户检查模型。
// 回归：曾经所有失败都提示「请检查模型配置」，实际多为超时或 daemon 过旧(404)。
await test('failure messages follow the error code', () => {
  const messages = ['TIMEOUT', 'MODEL_UNAVAILABLE', 'GENERATION_FAILED', 'INVALID_RESPONSE']
    .map((code) => homeIntentErrorMessage(code));
  assert.equal(new Set(messages).size, 4);
  assert.ok(messages[0].includes('超时'));
  assert.ok(messages[1].includes('摘要生成'));
  assert.equal(homeIntentErrorMessage({ status: 408, code: 'TIMEOUT' }), messages[0]);
  const stale = homeIntentErrorMessage({ status: 404, message: 'HTTP 404: 404 Not Found' });
  assert.ok(stale.includes('重启'));
  const unknown = homeIntentErrorMessage(new Error('offline'));
  assert.ok(!messages.includes(unknown) && unknown !== stale);
  assert.equal(homeIntentErrorMessage('__proto__'), unknown);
  assert.ok(messages.slice(0, 2).concat(stale, unknown).every((text) => !text.includes('检查')));
});

await test('validates generated categories and explicit workspace identity', () => {
  assert.equal(normalizeHomeIntentPrompts([generated]).length, 1);
  assert.equal(normalizeHomeIntentPrompts([{ ...generated, category: '__proto__' }]).length, 0);
  assert.equal(normalizeHomeIntentPrompts([{ ...generated, workspace: { cwd: 'N:/guess' } }]).length, 0);
  assert.equal(normalizeHomeIntentPrompts(Array(5).fill(generated)).length, 0);
  const [noWorkspace] = normalizeHomeIntentPrompts([{ ...generated,
    workspace: { noWorkspace: true, hash: 'stale', cwd: 'N:/cache/private' } }]);
  assert.equal(noWorkspace.workspace.cwd, '');
  assert.equal(noWorkspace.workspace.hash, '');
});

await test('prefill keeps workspace source and hidden workspace before list hydration', () => {
  const current = { workspaceHash: 'old', cwd: 'N:/old', port: 1234, token: 'local-test' };
  const next = homeIntentPromptRef(generated, null, current, {});
  assert.equal(next.workspaceHash, 'other');
  assert.equal(next.cwd, 'N:/other');
  assert.equal(next.initialHomePrompt, generated.prompt);
  assert.equal(next.sessionId, undefined);
  assert.equal(homeWorkspaceOptionForHash([], 'other', generated.workspace).cwd, 'N:/other');
  const empty = homeIntentPromptRef({ ...generated, workspace: { noWorkspace: true } }, null, current, {});
  assert.equal(empty.noWorkspace, true);
  assert.equal(empty.cwd, '');
  assert.equal(empty.workspaceHash, '');
  const preset = homeIntentPromptRef(DEFAULT_HOME_INTENT_PROMPTS[0], generated.workspace, current, {});
  assert.equal(preset.workspaceHash, 'other');
});

await test('only Ctrl+Y triggers debug refresh', () => {
  assert.equal(isHomeIntentRefreshShortcut({ ctrlKey: true, key: 'Y' }), true);
  for (const extra of [{ altKey: true }, { shiftKey: true }, { metaKey: true }, { isComposing: true }])
    assert.equal(isHomeIntentRefreshShortcut({ ctrlKey: true, key: 'y', ...extra }), false);
  assert.equal(isHomeIntentRefreshShortcut({ key: 'y' }), false);
});

await test('loads cache then refreshes every half hour without homepage dependence', async () => {
  const f = fixture();
  await f.controller.start();
  await f.tick();
  assert.deepEqual(f.calls, ['read', 'refresh']);
  await f.tick(HOME_INTENT_REFRESH_MS - 1);
  assert.equal(f.calls.length, 2);
  await f.tick(1);
  assert.equal(f.calls.at(-1), 'refresh');
  assert.equal(f.calls.length, 3);
  f.controller.dispose();
  assert.equal(f.timers.size, 0);
});

// The backend owns the activity gate; an idle check returns cached suggestions
// with a future deadline. The controller must not turn it into a tight retry.
await test('generated cache schedules only one lightweight check per idle interval', async () => {
  const f = fixture();
  f.api.getHomeIntentPrompts = async () => {
    f.calls.push('read'); return { ...f.response(), generated: true };
  };
  f.api.refreshHomeIntentPrompts = async (force) => {
    f.calls.push(force ? 'force' : 'cache-check'); return { ...f.response(), generated: true };
  };
  await f.controller.start();
  for (let cycle = 0; cycle < 5; cycle += 1) {
    await f.tick(HOME_INTENT_REFRESH_MS);
    await f.tick();
    await f.controller.wake();
    assert.equal(f.calls.length, cycle + 2);
    assert.equal(f.controller.snapshot().generated, true);
  }
  assert.equal(f.calls.filter((call) => call === 'cache-check').length, 5);
  await f.controller.refresh();
  assert.equal(f.calls.at(-1), 'force');
  assert.equal(f.controller.snapshot().suggestions[0].prompt, generated.prompt);
  f.controller.dispose();
});

// 场景：半小时没有用户对话，服务端在检查时回 idle: true（后台任务叫醒、定时任务都不算对话）。
// 期望：不再挂任何定时器，过多久都不再请求；用户发消息后重新挂上，半小时后才检查一次，
// 仍然没有新对话就再次停掉。
// 回归：定时器曾经无限续期，没人操作的夜里每半小时都会检查，被后台叫醒时还会连带扣费。
await test('idle reply ends the timer until the user sends a message', async () => {
  const f = fixture();
  let idle = false;
  f.api.refreshHomeIntentPrompts = async () => { f.calls.push('refresh'); return { ...f.response(), idle }; };
  await f.controller.start();
  await f.tick();
  assert.deepEqual(f.calls, ['read', 'refresh']);
  assert.equal(f.timers.size, 1);
  idle = true;
  await f.tick(HOME_INTENT_REFRESH_MS);
  assert.equal(f.calls.length, 3);
  assert.equal(f.timers.size, 0);
  await f.tick(HOME_INTENT_REFRESH_MS * 20);
  assert.equal(f.calls.length, 3);

  f.controller.activate();
  f.controller.activate();
  assert.equal(f.timers.size, 1);
  assert.equal(f.calls.length, 3);
  await f.tick(HOME_INTENT_REFRESH_MS - 1);
  assert.equal(f.calls.length, 3);
  await f.tick(1);
  assert.equal(f.calls.length, 4);
  assert.equal(f.timers.size, 0);
  f.controller.dispose();
});

// 场景：定时器已停，用户在别处（消息通道、另一个窗口）聊了天，再切回这个窗口。
// 期望：上一批还没到期时只读一次状态；服务端说不再空闲就按原来的到期时间重新计时。
await test('returning to an idle window only reads the state', async () => {
  const f = fixture();
  f.api.refreshHomeIntentPrompts = async () => { f.calls.push('refresh'); return { ...f.response(), idle: true }; };
  f.api.getHomeIntentPrompts = async () => { f.calls.push('read'); return { ...f.response(), idle: false }; };
  await f.controller.refresh();
  assert.equal(f.timers.size, 0);
  await f.tick(60_000);
  await f.controller.wake();
  await f.flush();
  assert.deepEqual(f.calls, ['refresh', 'read']);
  assert.equal(f.timers.size, 1);
  f.controller.dispose();
});

// 场景：检查请求还没回来时用户刚好发出消息，服务端回的 idle 是发消息之前的状态。
// 期望：不按过时的 idle 停掉，半小时后再检查一次。
await test('a message sent during the check keeps the timer', async () => {
  const f = fixture(); let resolve;
  f.api.refreshHomeIntentPrompts = () => { f.calls.push('refresh'); return new Promise((r) => { resolve = r; }); };
  const pending = f.controller.refresh(); await f.flush();
  f.controller.activate();
  resolve({ ...f.response(), idle: true }); await pending; await f.flush();
  assert.equal(f.timers.size, 1);
  await f.tick(HOME_INTENT_REFRESH_MS - 1);
  assert.equal(f.calls.length, 1);
  await f.tick(1);
  assert.equal(f.calls.length, 2);
  f.controller.dispose();
});

// 场景：页面所在电脑的时钟比后台服务快 12 小时（远程打开网页、改过系统时间），服务端给的
// 下次检查时间在页面看来早就过了。
// 期望：仍然每半小时检查一次，不会一个接一个地请求。
await test('a fast page clock does not turn checks into a tight loop', async () => {
  const f = fixture();
  f.api.refreshHomeIntentPrompts = async () => {
    f.calls.push('refresh'); return { ...f.response(), next_refresh_at_ms: 1, idle: false };
  };
  await f.controller.refresh();
  for (let i = 0; i < 5; i += 1) await f.tick();
  assert.equal(f.calls.length, 1);
  await f.tick(HOME_INTENT_REFRESH_MS);
  for (let i = 0; i < 5; i += 1) await f.tick();
  assert.equal(f.calls.length, 2);
  f.controller.dispose();
});

// 场景：请求失败（后台服务连不上），期间没有人发消息。
// 期望：失败也不会让定时器无限重试；有人刚发过消息时才再试一次。
await test('a failed check without recent messages does not retry forever', async () => {
  const f = fixture();
  f.api.refreshHomeIntentPrompts = async () => { f.calls.push('refresh'); throw new Error('offline'); };
  await f.controller.refresh();
  assert.equal(f.timers.size, 0);
  f.controller.activate();
  assert.equal(f.timers.size, 1);
  await f.tick(HOME_INTENT_REFRESH_MS);
  assert.equal(f.calls.length, 2);
  f.controller.dispose();
});

await test('manual refresh is immediate and concurrent presses deduplicate', async () => {
  const f = fixture(); let resolve;
  f.api.refreshHomeIntentPrompts = (force) => { f.calls.push(force); return new Promise((r) => { resolve = r; }); };
  const first = f.controller.refresh(); await f.flush();
  const second = f.controller.refresh();
  assert.equal(first, second);
  resolve(f.response()); await first; await f.flush();
  assert.deepEqual(f.calls, [true]);
  f.controller.dispose();
});

await test('sleep wake catches up once and errors preserve earlier cards', async () => {
  const f = fixture(); await f.controller.refresh();
  f.advance(HOME_INTENT_REFRESH_MS * 4);
  await f.controller.wake();
  assert.equal(f.calls.length, 2);
  f.api.refreshHomeIntentPrompts = async () => { throw new Error('offline'); };
  await f.controller.refresh();
  assert.equal(f.controller.snapshot().suggestions[0].prompt, generated.prompt);
  assert.deepEqual(f.errors.map((error) => error.message), ['offline']);
  await f.controller.wake();
  assert.equal(f.errors.length, 1);
  f.controller.dispose();
});

await test('multi-window generation polls GET without launching another model request', async () => {
  const f = fixture();
  f.api.refreshHomeIntentPrompts = async () => { f.calls.push('force'); return { ...f.response(), refreshing: true }; };
  f.api.getHomeIntentPrompts = async () => { f.calls.push('read'); return f.response(); };
  await f.controller.refresh();
  await f.tick(1500);
  assert.deepEqual(f.calls, ['force', 'read']);
  f.controller.dispose();
});

await test('dispose aborts reads and ignores their late results', async () => {
  const f = fixture(); let resolve; let signal;
  f.api.getHomeIntentPrompts = (options) => { signal = options.signal; return new Promise((r) => { resolve = r; }); };
  const pending = f.controller.start(); await f.flush();
  f.controller.dispose(); assert.equal(signal.aborted, true);
  resolve(f.response()); await pending;
  assert.equal(f.controller.snapshot().suggestions.length, 0);
  assert.equal(f.timers.size, 0);
});

// 场景：另一个窗口发起的生成一直没结束，本窗口手动刷新后持续轮询。
// 期望：服务端两段预算(找会话 30 秒 + 模型 60 秒)之内不判超时；超过 120 秒后
// 上报带 TIMEOUT 码的错误，提示文案与服务端超时一致。
await test('manual refresh polling past the limit reports a timeout code', async () => {
  const f = fixture();
  f.api.refreshHomeIntentPrompts = async () => ({ ...f.response(), refreshing: true });
  f.api.getHomeIntentPrompts = async () => ({ ...f.response(), refreshing: true });
  await f.controller.refresh();
  for (let i = 0; i < 62; i += 1) await f.tick(1500);
  assert.equal(f.errors.length, 0);
  for (let i = 0; i < 30 && !f.errors.length; i += 1) await f.tick(1500);
  assert.equal(f.errors.length, 1);
  assert.equal(homeIntentErrorMessage(f.errors[0]), homeIntentErrorMessage('TIMEOUT'));
  f.controller.dispose();
});

await test('manual refresh reports a failure delivered by another windows pending request', async () => {
  const f = fixture();
  f.api.refreshHomeIntentPrompts = async () => ({ ...f.response(), refreshing: true });
  f.api.getHomeIntentPrompts = async () => ({ ...f.response(), error: 'INVALID_RESPONSE' });
  await f.controller.refresh();
  await f.tick(1500);
  assert.deepEqual(f.errors, ['INVALID_RESPONSE']);
  f.controller.dispose();
});
