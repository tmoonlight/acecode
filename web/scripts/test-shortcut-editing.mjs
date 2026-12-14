import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer } from 'vite';
import { DEFAULT_SHORTCUTS } from '../src/lib/shortcutBindings.js';

// Real App/Settings/ChatView; all daemon requests and WebSockets are fixtures.
const web = fileURLToPath(new URL('../', import.meta.url));
const { chromium, webkit } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const mac = process.argv.includes('--mac');
const output = await fs.mkdtemp(path.join(os.tmpdir(), 'ace-shortcut-editing-'));
const server = await createServer({ root: web, configFile: path.join(web, 'vite.config.js'),
  cacheDir: path.join(output, 'vite-cache'),
  logLevel: 'error', server: { host: '127.0.0.1', port: 0, hmr: false } });
const channels = ['qq', 'weixin', 'feishu', 'dingtalk', 'telegram', 'discord', 'line'].map(platform => ({
  platform, configured: false, enabled: false, state: 'disabled', contacts: [], pending: [], bindings: [],
}));
const sessions = [];
const calls = [];
const errors = [];
const checks = [];
const pass = (name) => { checks.push(name); console.log('[pass]', name); };
const reasoning = { supported: true, default_enabled: true, supported_efforts: ['low', 'high', 'max'], default_effort: 'high' };
const model = (effort = null) => ({ name: 'fixture', provider: 'openai', model: 'fixture-model',
  reasoning: { ...reasoning, effort: effort || 'high' }, reasoning_effort: effort });
const efforts = {};
const drafts = {};
let browser;
let page;
async function run() {
  await server.listen();
  browser = process.argv.includes('--webkit')
    ? await webkit.launch({ headless: true, executablePath: process.env.ACE_WEBKIT_EXECUTABLE || undefined })
    : await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const browserContext = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  page = await browserContext.newPage();
  page.setDefaultTimeout(30000);
  page.on('pageerror', error => errors.push(error.message));
  await page.context().addInitScript(mac => {
    window.__ACECODE_OS__ = mac ? 'macos' : 'windows';
    if (mac) window.__ACECODE_DESKTOP_SHELL__ = true;
    window.keyRecords = [];
    window.addEventListener('keydown', event => {
      if (!event.ctrlKey && !event.metaKey) return;
      const row = { code: event.code, key: event.key, alt: event.altKey, shift: event.shiftKey, composing: event.isComposing,
        altGraph: event.getModifierState('AltGraph'), target: event.target.tagName,
        overlays: [...document.querySelectorAll('[data-ace-native-overlay="blocking"]')].filter(el => el.getClientRects().length).map(el => el.outerHTML.slice(0, 100)) };
      window.keyRecords.push(row);
      setTimeout(() => { row.prevented = event.defaultPrevented; }, 0);
    }, true);
    localStorage.setItem('ace.locale', 'zh-CN');
    class FixtureWebSocket extends EventTarget {
      static OPEN = 1; static CLOSED = 3;
      constructor() { super(); this.readyState = 1; setTimeout(() => this.dispatchEvent(new Event('open')), 0); }
      send() {} close() { this.readyState = 3; }
    }
    window.WebSocket = FixtureWebSocket;
    window.sentFrames = [];
    FixtureWebSocket.prototype.send = data => {
      try { window.sentFrames.push(JSON.parse(data)); }
      catch { window.sentFrames.push({ terminalData: data }); }
    };
  }, mac);
  await page.context().route('**/api/**', async route => {
    const req = route.request();
    const pathname = new URL(req.url()).pathname;
    const body = req.postData() ? req.postDataJSON() : null;
    calls.push({ path: pathname, method: req.method(), body });
    const sid = pathname.match(/\/sessions\/([^/]+)/)?.[1];
    let data = {};
    if (pathname === '/api/health') data = { status: 'ok', cwd: 'C:/shortcut-fixture', version: 'fixture', console: { available: true } };
    else if (pathname === '/api/home/intent-prompts') data = { suggestions: [], next_refresh_at_ms: Date.now() + 1800000 };
    else if (pathname === '/api/channels') data = { platforms: channels };
    else if (/\/channels\/[^/]+\/enabled$/.test(pathname)) {
      const channel = channels.find(item => pathname.includes(`/${item.platform}/`));
      Object.assign(channel, { enabled: body.enabled, state: body.enabled ? 'connected' : 'disabled' });
      data = { platforms: channels };
    } else if (/\/channels\/.*\/requests\//.test(pathname)) {
      channels.find(item => pathname.includes(`/${item.platform}/`)).pending = [];
      data = { platforms: channels };
    } else if (pathname.endsWith('/sessions') && req.method() === 'POST') {
      const session = { id: `shortcut-${sessions.length + 1}`, title: `Shortcut task ${sessions.length + 1}`,
        created_at: '2026-10-07T08:00:00Z', cwd: 'C:/shortcut-fixture', model: 'fixture-model', provider: 'openai' };
      sessions.push(session); data = { ...session, session_id: session.id };
    } else if (pathname.endsWith('/sessions')) data = { sessions };
    else if (pathname.endsWith('/draft')) {
      if (req.method() === 'PUT') drafts[sid] = body;
      data = drafts[sid] || { text: '' };
    }
    else if (pathname.endsWith('/reasoning')) { efforts[sid] = body.effort; data = model(body.effort); }
    else if (pathname.endsWith('/model')) data = model(efforts[sid]);
    else if (pathname.includes('/messages')) data = { messages: [], events: [], busy: false, status: 'idle' };
    else if (pathname.includes('models')) data = { models: [model()], profiles: [model()], default_model: 'fixture' };
    else if (pathname.includes('workspaces')) data = { workspaces: [] };
    else if (pathname.includes('history')) data = { items: [], history: [] };
    else if (pathname.includes('commands')) data = { commands: [] };
    else if (pathname.includes('skills')) data = { skills: [] };
    else if (pathname.includes('experts')) data = { experts: [] };
    else if (pathname.includes('subagents')) data = { tasks: [] };
    else if (pathname.includes('onboarding')) data = { dismissed: true, completed: true };
    else if (pathname.endsWith('/api/pty') && req.method() === 'POST') data = { id: 'fixture-pty' };
    await route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(data) });
    if (pathname === '/api/config/recovery-notice') {
      await req.frame().page().evaluate(() => { window.fixtureRecoveryReady = true; });
    }
  });
  await page.goto(`http://127.0.0.1:${server.httpServer.address().port}`, { waitUntil: 'domcontentloaded' });
  const recorder = page.locator('[data-shortcut-recorder]');
  const settings = page.locator('[data-settings-window]');
  const ready = async (target = page) => {
    await target.locator('.ace-topbar').waitFor();
    await target.waitForFunction(() => window.fixtureRecoveryReady);
    await target.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
  };
  const unblocked = () => page.waitForFunction(() => ![...document.querySelectorAll('[data-ace-native-overlay="blocking"]')]
    .some(el => el.getClientRects().length && !el.matches('[data-settings-mask]')));
  const open = async () => {
    await ready();
    await unblocked();
    await page.keyboard.press(mac ? 'Meta+/' : 'Control+/');
    await page.locator('[data-shortcut-search]').waitFor();
  };
  const edit = async id => {
    await page.locator(`[data-edit-shortcut="${id}"]`).click();
    await recorder.waitFor();
    assert.equal(await recorder.evaluate(el => el === document.activeElement), true);
  };
  const save = async () => {
    await page.getByRole('dialog').filter({ has: recorder }).getByRole('button', { name: '关闭', exact: true }).click();
    await recorder.waitFor({ state: 'detached' });
  };
  const assign = async (id, keys) => { await edit(id); await recorder.press(keys); await save(); };
  const emit = async (type, payload, session_id) => page.evaluate(async ({ type, payload, session_id }) => {
    const { connection } = await import('/src/lib/connection.js');
    connection.dispatchEvent(new CustomEvent('message', { detail: { type, payload, session_id } }));
  }, { type, payload, session_id });
  await open();
  assert.equal(await page.locator('[data-edit-shortcut]').count(), Object.keys(DEFAULT_SHORTCUTS).length);
  if (mac) {
    const search = page.locator('[data-shortcut-search]');
    const keys = id => page.locator(`[data-shortcut-id="${id}"] kbd`).allTextContents();
    assert.deepEqual(await keys('newSession'), ['⌘ Cmd', 'N']);
    assert.deepEqual(await keys('previewPresentation'), ['Ctrl', '⌘ Cmd', 'F']);
    assert.deepEqual(await keys('dictation'), ['⌘ Cmd', 'D']);
    assert.deepEqual(await keys('console'), ['Ctrl', '`']);
    assert.deepEqual(await keys('alternateSend'), ['⌘ Cmd', 'Enter']);
    assert.deepEqual(await keys('forkSend'), ['⌘ Cmd', 'Option', 'Enter']);
    await search.fill('⌥⌘[');
    assert.deepEqual(await keys('revealPreviewFile'), ['⌘ Cmd', 'Option', '[']);
    await search.fill('Command');
    assert.equal(await page.locator('[data-shortcut-id="console"]').count(), 0);
    await page.screenshot({ path: path.join(output, 'mac-command.png'), animations: 'disabled' });
    await search.fill('');
    await edit('newSession');
    await recorder.press('Meta+k');
    await page.getByText(/此快捷键已用于“全局搜索”/).waitFor();
    await recorder.press('Meta+q');
    await page.getByText(/此组合键由系统/).waitFor();
    await recorder.press('Control+Meta+j');
    assert.equal(await recorder.inputValue(), 'Ctrl+⌘ Cmd+J');
    assert.equal(sessions.length, 0);
    await save();
    await assign('forkSend', 'Meta+Alt+u');
    await page.reload({ waitUntil: 'domcontentloaded' });
    await open();
    assert.deepEqual(await keys('newSession'), ['Ctrl', '⌘ Cmd', 'J']);
    assert.deepEqual(await keys('forkSend'), ['⌘ Cmd', 'Option', 'U']);
    pass('Mac settings: Command search, system reservations, conflicts and automatic persistence');
    await page.keyboard.press('Escape');
    await settings.waitFor({ state: 'detached' });
    await page.keyboard.press('Meta+n');
    assert.equal(sessions.length, 0);
    await page.keyboard.press('Control+Meta+j');
    await page.waitForFunction(() => document.querySelector('.ace-topbar-session-title')?.textContent.includes('Shortcut task 1'));
    assert.equal(sessions.length, 1);
    await unblocked();
    await page.evaluate(() => document.activeElement.blur());
    await page.keyboard.press('Meta+Alt+i');
    await page.waitForFunction(() => document.activeElement?.closest('[data-main-composer="true"]'));
    await page.waitForFunction(() => document.querySelector('[data-main-composer] [data-send-shortcuts]')?.textContent.includes('⌘ CmdOptionU'));
    const sidebar = page.locator('[data-sidebar-toggle="left"]');
    const previous = await sidebar.getAttribute('aria-expanded');
    await page.keyboard.press('Meta+b');
    await page.waitForFunction(value => document.querySelector('[data-sidebar-toggle="left"]').getAttribute('aria-expanded') !== value, previous);
    await page.keyboard.press('Meta+k');
    await page.locator('[data-search-palette]').waitFor();
    await page.keyboard.press('Meta+k');
    await page.locator('[data-search-palette]').waitFor({ state: 'detached' });
    await page.keyboard.press('Meta+,');
    await settings.waitFor();
    await open();
    await edit('newSession');
    await page.getByRole('button', { name: '恢复默认', exact: true }).click();
    await save();
    assert.deepEqual(await keys('newSession'), ['⌘ Cmd', 'N']);
    assert.deepEqual(await keys('forkSend'), ['⌘ Cmd', 'Option', 'U']);
    await page.keyboard.press('Escape');
    await settings.waitFor({ state: 'detached' });
    await page.keyboard.press('Meta+n');
    await page.waitForFunction(() => document.querySelector('.ace-topbar-session-title')?.textContent.includes('Shortcut task 2'));
    assert.equal(sessions.length, 2);
    pass('Mac actions: rebound and restored new session, focus, sidebar, global search and settings');
    await unblocked();
    await page.keyboard.press('Meta+[');
    await page.waitForFunction(() => document.querySelector('.ace-topbar-session-title')?.textContent.includes('Shortcut task 1'));
    await unblocked();
    await page.keyboard.press('Meta+]');
    await page.waitForFunction(() => document.querySelector('.ace-topbar-session-title')?.textContent.includes('Shortcut task 2'));
    await unblocked();
    await page.keyboard.press('Control+Meta+f');
    assert.equal(await page.getByPlaceholder('搜索当前对话内容').count(), 0);
    await page.keyboard.press('Meta+f');
    await page.getByPlaceholder('搜索当前对话内容').waitFor();
    await page.keyboard.press('Escape');
    await page.getByPlaceholder('搜索当前对话内容').waitFor({ state: 'detached' });
    pass('Mac navigation and find remain distinct from reveal and presentation');
    return;
  }

  await edit('newSession');
  await recorder.press('Control+Alt+j');
  assert.equal(await recorder.inputValue(), 'Ctrl+Alt+J');
  assert.equal(sessions.length, 0, 'recording never executes an action');
  await save();
  assert.match(await page.locator('[data-shortcut-id="newSession"]').innerText(), /Ctrl\s*Alt\s*J/);
  await edit('newSession');
  await recorder.press('Control+k');
  await page.getByText(/此快捷键已用于“全局搜索”/).waitFor();
  assert.equal(await page.getByRole('button', { name: '保存', exact: true }).count(), 0);
  await recorder.press('Control+c');
  await page.getByText(/此组合键由系统/).waitFor();
  await recorder.press('Control+Alt+j');
  await save();
  await page.keyboard.press('Escape');
  await settings.waitFor({ state: 'detached' });
  await page.keyboard.press('Control+Alt+n');
  assert.equal(sessions.length, 0);
  await page.keyboard.press('Control+Alt+j');
  await page.waitForFunction(() => document.querySelector('.ace-topbar-session-title')?.textContent.includes('Shortcut task 1'));
  await page.waitForLoadState('domcontentloaded');
  pass('every key has an edit icon; capture/auto-save/conflict/reserved-key validation and live replacement');

  await page.reload({ waitUntil: 'domcontentloaded' });
  await ready();
  await page.keyboard.press('Control+Alt+j');
  await page.waitForFunction(() => document.querySelector('.ace-topbar-session-title')?.textContent.includes('Shortcut task 2'));
  await page.waitForLoadState('domcontentloaded');
  await open();
  await assign('search', 'Control+Alt+p');
  await assign('console', 'Control+Alt+t');
  await page.keyboard.press('Escape');
  await settings.waitFor({ state: 'detached' });
  await page.keyboard.press('Control+k');
  assert.equal(await page.locator('[data-search-palette]').count(), 0);
  await page.keyboard.press('Control+Alt+p');
  await page.locator('[data-search-palette]').waitFor();
  await page.keyboard.press('Control+Alt+p');
  await page.locator('[data-search-palette]').waitFor({ state: 'detached' });
  assert.equal(await page.locator('.ace-topbar button[title*="Ctrl+Alt+P"]').count(), 1);
  const consoleButton = page.locator('.ace-topbar button[title*="Ctrl+Alt+T"]');
  const beforeConsole = await consoleButton.getAttribute('aria-pressed');
  await page.keyboard.press('Control+Backquote');
  assert.equal(await consoleButton.getAttribute('aria-pressed'), beforeConsole);
  if (beforeConsole === 'false') await page.keyboard.press('Control+Alt+t');
  await page.getByRole('button', { name: '新建终端(默认 shell)', exact: true }).click();
  await page.locator('.xterm-helper-textarea').waitFor({ state: 'attached' });
  await page.locator('.xterm-helper-textarea').focus();
  await page.keyboard.press('Control+Alt+p');
  await page.locator('[data-search-palette]').waitFor();
  await page.keyboard.press('Control+Alt+p');
  await page.locator('[data-search-palette]').waitFor({ state: 'detached' });
  await page.locator('.xterm-helper-textarea').focus();
  await page.keyboard.press('Control+Alt+t');
  assert.equal(await consoleButton.getAttribute('aria-pressed'), 'false');
  pass('reload persistence, updated hints and remapped terminal forwarding');

  await open();
  const sibling = await page.context().newPage();
  await sibling.goto(page.url(), { waitUntil: 'domcontentloaded' });
  await ready(sibling);
  await sibling.keyboard.press('Control+/');
  await sibling.locator('[data-edit-shortcut="newSession"]').waitFor();
  await assign('newSession', 'Control+Alt+u');
  await sibling.waitForFunction(() => document.querySelector('[data-shortcut-id="newSession"]')?.textContent.includes('U'));
  await sibling.close();
  await edit('focusInput');
  await page.evaluate(() => {
    window.restoreSetItem = Storage.prototype.setItem;
    Storage.prototype.setItem = function(key, value) {
      if (key === 'acecode.shortcuts.v1') throw new Error('fixture quota error');
      return window.restoreSetItem.call(this, key, value);
    };
  });
  await recorder.press('Control+Alt+m');
  await page.getByText('无法保存快捷键，请检查本地存储后重试。').waitFor();
  await save();
  assert.match(await page.locator('[data-shortcut-id="focusInput"]').innerText(), /Ctrl\s*Alt\s*I/);
  await edit('focusInput');
  assert.equal(await recorder.inputValue(), 'Ctrl+Alt+M');
  await page.evaluate(() => { Storage.prototype.setItem = window.restoreSetItem; });
  await page.getByRole('button', { name: '重试', exact: true }).click();
  await save();
  assert.match(await page.locator('[data-shortcut-id="focusInput"]').innerText(), /Ctrl\s*Alt\s*M/);
  await edit('focusInput');
  await page.getByRole('button', { name: '恢复默认', exact: true }).click();
  await save();
  pass('other windows update immediately; failed storage retains the draft and supports retry');

  await assign('send', 'Control+Alt+s');
  await assign('forkSend', 'Control+Alt+h');
  await assign('newline', 'Control+Alt+Enter');
  await assign('historyPrevious', 'Control+Alt+ArrowUp');
  await assign('historyNext', 'Control+Alt+ArrowDown');
  await assign('find', 'Control+Alt+f');
  await assign('save', 'Control+Alt+g');
  await page.keyboard.press('Escape');
  await settings.waitFor({ state: 'detached' });
  const composer = page.locator('[data-main-composer="true"] [contenteditable="true"]');
  await page.keyboard.press('Control+Alt+i');
  await composer.fill('Custom input');
  const inputCalls = () => calls.filter(call => call.method === 'POST' && call.path.endsWith('/messages'));
  const inputsBefore = inputCalls().length;
  await page.keyboard.press('Enter');
  assert.equal(inputCalls().length, inputsBefore);
  await page.keyboard.type('second line');
  await page.keyboard.press('Control+Alt+Enter');
  await page.keyboard.type('third line');
  assert.match(await composer.innerText(), /Custom input[\s\S]*second line[\s\S]*third line/);
  const submitted = page.waitForResponse(response => response.request().method() === 'POST' && response.url().endsWith('/messages'));
  await page.keyboard.press('Control+Alt+s');
  await submitted;
  assert.equal(inputCalls().length, inputsBefore + 1);
  await emit('busy_changed', { busy: false }, 'shortcut-2');
  await composer.fill('');
  await page.keyboard.press('ArrowUp');
  assert.ok(!(await composer.innerText()).includes('Custom input'));
  await page.keyboard.press('Control+Alt+ArrowUp');
  await page.waitForFunction(() => document.querySelector('[data-main-composer="true"] [contenteditable="true"]')?.textContent.includes('Custom input'));
  await page.keyboard.press('Control+Alt+ArrowDown');
  await page.keyboard.press('Control+f');
  assert.equal(await page.getByPlaceholder('搜索当前对话内容').count(), 0);
  await page.keyboard.press('Control+Alt+f');
  await page.getByPlaceholder('搜索当前对话内容').waitFor();
  await page.keyboard.press('Escape');
  assert.equal(await page.evaluate(async () => {
    const { isShortcut } = await import('/src/lib/shortcutBindings.js');
    return !isShortcut({ key: 's', code: 'KeyS', ctrlKey: true }, 'save')
      && isShortcut({ key: 'g', code: 'KeyG', ctrlKey: true, altKey: true }, 'save');
  }), true);
  pass('custom send, newline, both history keys, find and save matching');

  await open();
  assert.match(await page.locator('[data-shortcut-id="undo"]').innerText(), /Ctrl\s*Z/);
  assert.match(await page.locator('[data-shortcut-id="redo"]').innerText(), /Ctrl\s*Shift\s*Z/);
  await assign('undo', 'Control+Alt+z');
  await assign('redo', 'Control+Alt+Shift+z');
  const searchInput = page.locator('[data-shortcut-search]');
  await searchInput.focus();
  await searchInput.pressSequentially('history test');
  await searchInput.press('Control+z');
  assert.equal(await searchInput.inputValue(), 'history test');
  await searchInput.press('Control+Alt+z');
  assert.notEqual(await searchInput.inputValue(), 'history test');
  await searchInput.press('Control+Alt+Shift+z');
  assert.equal(await searchInput.inputValue(), 'history test');
  await searchInput.fill('');
  await page.keyboard.press('Escape');
  await settings.waitFor({ state: 'detached' });
  await composer.fill('');
  await composer.pressSequentially('History draft');
  await composer.press('Control+z');
  assert.match(await composer.innerText(), /History draft/);
  await composer.press('Control+Alt+z');
  assert.ok(!(await composer.innerText()).includes('History draft'));
  await composer.press('Control+Shift+z');
  assert.ok(!(await composer.innerText()).includes('History draft'));
  await composer.press('Control+Alt+Shift+z');
  assert.match(await composer.innerText(), /History draft/);
  await open();
  await edit('undo');
  await page.getByRole('button', { name: '恢复默认', exact: true }).click();
  await save();
  await edit('redo');
  await page.getByRole('button', { name: '恢复默认', exact: true }).click();
  await save();
  await page.keyboard.press('Escape');
  await settings.waitFor({ state: 'detached' });
  await composer.focus();
  await composer.press('Control+z');
  assert.ok(!(await composer.innerText()).includes('History draft'));
  await composer.press('Control+Shift+z');
  assert.match(await composer.innerText(), /History draft/);
  pass('settings auto-save, native-input history and Slate undo/redo remapping/default restoration');

  await open();
  await edit('dismiss');
  await recorder.press('Escape');
  assert.equal(await recorder.isVisible(), true, 'Escape is captured without dismissing the editor');
  await recorder.press('Control+Alt+q');
  await save();
  await page.keyboard.press('Escape');
  assert.equal(await settings.isVisible(), true);
  await page.keyboard.press('Control+Alt+q');
  await settings.waitFor({ state: 'detached' });
  await open();
  await edit('newSession');
  await page.getByRole('button', { name: '恢复默认', exact: true }).click();
  await save();
  await recorder.waitFor({ state: 'detached' });
  assert.match(await page.locator('[data-shortcut-id="newSession"]').innerText(), /Ctrl\s*Alt\s*N/);
  assert.match(await page.locator('[data-shortcut-id="search"]').innerText(), /Ctrl\s*Alt\s*P/);
  pass('custom dismissal and individual default restoration');

  for (const [width, theme] of [[1440, 'light'], [420, 'dark']]) {
    await page.setViewportSize({ width, height: 900 });
    await page.evaluate(theme => document.documentElement.setAttribute('data-theme', theme), theme);
    await page.locator('.ace-settings-content').evaluate(el => { el.scrollTop = 0; });
    await page.screenshot({ path: path.join(output, `editable-shortcuts-${width}-${theme}.png`) });
    await edit('newSession');
    await recorder.press('Control+Alt+p');
    await page.getByText(/此快捷键已用于/).waitFor();
    await page.screenshot({ path: path.join(output, `shortcut-recorder-${width}-${theme}.png`) });
    await save();
  }
}

try {
  await run();
  assert.deepEqual(errors, []);
  await fs.writeFile(path.join(output, 'results.json'), JSON.stringify({ checks, errors }, null, 2));
  console.log('Evidence:', output);
} catch (error) {
  await page?.screenshot({ path: path.join(output, 'failure.png') });
  console.error('Runtime errors:', errors);
  console.error('Keys:', await page?.evaluate(() => window.keyRecords.slice(-6)));
  console.error('Frames:', await page?.evaluate(() => window.sentFrames.slice(-6)));
  console.error('Writes:', calls.filter(call => call.method !== 'GET').slice(-8));
  console.error('Page:', await page?.evaluate(() => document.body.innerText.slice(-1500)));
  console.error('Evidence:', output);
  throw error;
} finally {
  await browser?.close();
  await server.close();
}
