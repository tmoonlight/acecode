// Run after pnpm build. ACE_DAEMON_BINARY points at this tree's acecode executable.
// Hold the actual resume response until after the user has made a choice.
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import { fileURLToPath, pathToFileURL } from 'node:url';

if (!process.env.ACE_DAEMON_BINARY) throw new Error('Set ACE_DAEMON_BINARY');
const binary = fs.realpathSync(process.env.ACE_DAEMON_BINARY);
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const dist = fileURLToPath(new URL('../dist/', import.meta.url));
const port = await new Promise((resolve, reject) => {
  const server = net.createServer().on('error', reject);
  server.listen(0, '127.0.0.1', () => {
    const { port } = server.address();
    server.close(() => resolve(port));
  });
});
const base = 'http://127.0.0.1:' + port;
const home = fs.mkdtempSync(path.join(os.tmpdir(), 'ace-startup-restore-'));
const project = path.join(home, 'project');
const data = path.join(home, '.acecode');
const env = { ...process.env, USERPROFILE: home, HOME: home,
  APPDATA: path.join(home, 'AppData/Roaming'), LOCALAPPDATA: path.join(home, 'AppData/Local') };
for (const dir of [project, data, env.APPDATA, env.LOCALAPPDATA]) fs.mkdirSync(dir, { recursive: true });
fs.writeFileSync(path.join(data, 'config.json'), JSON.stringify({
  saved_models: [{ name: 'fake', provider: 'openai', model: 'fake', api_key: 'x', base_url: 'http://127.0.0.1:9/v1' }],
  default_model_name: 'fake', network: { proxy_mode: 'off' },
}));
const daemon = spawn(binary, ['daemon', '--foreground', '--port=' + port,
  '--run-dir=' + path.join(home, 'run'), '--static-dir=' + dist],
{ cwd: project, env, windowsHide: true, stdio: 'ignore' });
const exited = new Promise(resolve => daemon.once('exit', resolve));
let browser;
try {
  const deadline = Date.now() + 30000;
  while (!await fetch(base + '/api/health').then(r => r.ok, () => false)) {
    if (Date.now() > deadline || daemon.exitCode !== null) throw new Error('Test daemon unavailable');
    await sleep(50);
  }
  const call = async (endpoint, body, method = 'POST') => {
    const response = await fetch(base + endpoint, { method,
      headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
    assert.ok(response.ok, endpoint + ' returned ' + response.status);
    return response.json();
  };
  const { hash } = await call('/api/workspaces', { cwd: project });
  const sessions = '/api/workspaces/' + hash + '/sessions';
  const { session_id: one } = await call(sessions, {});
  const { session_id: two } = await call(sessions, {});
  assert.ok(hash && one && two && one !== two);
  // An untouched new session is in memory only. Renaming persists its metadata.
  await call(sessions + '/' + one + '/title', { title: 'Remembered session' }, 'PUT');
  await call(sessions + '/' + two + '/title', { title: 'Other session' }, 'PUT');
  browser = await chromium.launch({ executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  for (const action of ['switch', 'new', 'search', 'escape', 'timeout', 'success', 'missing', 'readonly', 'explicit']) {
    const page = await browser.newPage({ locale: 'zh-CN', viewport: { width: 1280, height: 800 } });
    page.setDefaultTimeout(8000);
    const errors = [];
    page.on('pageerror', error => errors.push(error.message));
    if (action === 'timeout') await page.clock.install();
    await page.addInitScript(() => {
      window.records = [];
      window.aceDesktop_setLastSession = value => { window.records.push(value); };
      window.calls = [];
      const request = window.fetch.bind(window);
      window.fetch = async (...args) => {
        const url = new URL(args[0], location.href);
        window.calls.push(url.pathname);
        const response = await request(...args);
        if (url.pathname.startsWith('/api/workspaces/') && url.pathname.endsWith('/resume')) {
          window.resumeStatus = response.status;
          await new Promise(resolve => { window.release = resolve; });
        }
        return response;
      };
    });
    const explicit = action === 'explicit';
    const readOnly = action === 'readonly';
    const id = action === 'missing' ? 'missing' : one;
    await page.goto(base + '/?open=' + id + '&workspace=' + hash
      + (explicit ? '' : '&restore=1') + (readOnly ? '&read_only=1' : ''));
    const mask = page.locator('[data-session-navigation-mask]');
    const load = page.locator('[data-session-content-loading]');
    const homeComposer = page.locator('.ace-home-composer');
    const row = page.locator('.ace-sidebar-session-row[data-desktop-session-id="' + two + '"]').first();
    if (!readOnly) {
      await page.waitForFunction(() => !!window.release);
      assert.equal(await page.evaluate(() => window.resumeStatus), action === 'missing' ? 404 : 200);
      await row.waitFor();
      const calls = await page.evaluate(() => window.calls);
      console.log(action, 'resume request number', calls.findIndex(url => url.endsWith('/resume')) + 1);
      assert.equal(await mask.isVisible(), explicit, 'only explicit jumps may block the whole window');
      if (!explicit) {
        await load.waitFor();
        assert.equal(await homeComposer.count(), 0);
        const resume = calls.indexOf(sessions + '/' + id + '/resume');
        assert.ok(resume > 0 && resume < calls.indexOf('/api/workspaces'));
      }
      assert.deepEqual(await page.evaluate(() => window.records), []);
      if (action === 'switch') await row.click();
      if (action === 'new') await page.locator('[data-tour-target="sidebar-new-task"]').click();
      if (action === 'timeout') await page.clock.fastForward(60000);
      if (action === 'search') {
        await page.keyboard.press(process.platform === 'darwin' ? 'Meta+k' : 'Control+k');
        await page.locator('[data-search-palette]').waitFor();
        await page.keyboard.press('Escape');
        await page.locator('[data-search-palette]').waitFor({ state: 'hidden' });
        await load.waitFor();
        await page.locator('[data-tour-target="sidebar-new-task"]').click();
      }
      if (explicit) await page.evaluate(() => document.activeElement?.blur());
      if (action === 'escape' || explicit) await page.keyboard.press('Escape');
      if (explicit) {
        await mask.waitFor({ state: 'hidden' });
      } else if (action !== 'success' && action !== 'missing') {
        await page.waitForFunction(() => window.records.length > 0);
      }
      await page.evaluate(() => window.release());
    }
    await page.waitForFunction(() => window.records.length > 0);
    await page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(() => resolve()))));
    const expected = action === 'switch' ? two : action === 'success' || readOnly ? one : null;
    const records = await page.evaluate(() => window.records);
    assert.deepEqual(records, [expected ? { session_id: expected, workspace_hash: hash,
      ...(readOnly ? { read_only: true } : {}) } : null], action);
    if (!expected) await homeComposer.waitFor();
    if (readOnly) assert.ok(!await page.evaluate(() => window.calls.some(u => u.endsWith('/resume'))));
    assert.equal(await mask.count(), 0);
    assert.ok(!new URL(page.url()).searchParams.has('open'));
    assert.ok(!new URL(page.url()).searchParams.has('restore'));
    assert.deepEqual(errors, []);
    await page.close();
    console.log('[pass]', action);
  }
} finally {
  await browser?.close();
  daemon.kill();
  await exited;
  fs.rmSync(home, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
}
