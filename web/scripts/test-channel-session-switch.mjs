// 会话右键菜单「消息通道」的核对:真实 daemon + 两个假通道插件 + 无头浏览器。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> ACE_FAKE_CHANNEL_PLUGIN=<fake_channel_plugin 可执行文件> \
//     node scripts/test-channel-session-switch.mjs
// fake_channel_plugin 随 acecode_unit_tests 一起构建(tests/channels/helpers)。
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist),ACE_SHOTS 给了目录就存截图。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
//   1. 没有通道在运行时菜单里没有「消息通道」,停掉后也随之消失;
//   2. 选一个平台后侧栏与顶栏的电脑图标立即移动(上限 2 秒,不靠侧栏 5 秒一次的轮询),
//      当前打开的会话不变,机主私聊收到提示;
//   3. 同一会话换到另一个平台、从顶栏右键换回来都生效,打勾的始终是现在连着的;
//   4. 只在内存里的新会话(项目内、无项目)也能换;子代理、已归档、不存在的会话被拒。
//   5. 只有一个平台时，再点已勾选项解除绑定，图标随之消失，平台仍能重新绑定。
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const web = fileURLToPath(new URL('../', import.meta.url));
const binary = process.env.ACE_DAEMON_BINARY;
const plugin = process.env.ACE_FAKE_CHANNEL_PLUGIN;
if (!binary || !plugin) throw new Error('set ACE_DAEMON_BINARY and ACE_FAKE_CHANNEL_PLUGIN');
const dist = path.resolve(process.env.ACE_WEB_DIST || path.join(web, 'dist'));
const modulePath = process.env.ACE_PLAYWRIGHT_MODULE;
const { chromium } = await import(modulePath ? pathToFileURL(path.resolve(modulePath)).href : 'playwright');
const ICON_MS = 2000;

let failed = 0;
const check = (name, ok, detail = '') => {
  if (!ok) failed += 1;
  console.log((ok ? '[pass] ' : '[FAIL] ') + name + (ok ? '' : ' :: ' + String(detail).slice(0, 400)));
};
const sleep = (ms) => new Promise((resolve) => { setTimeout(resolve, ms); });
async function until(probe, ms = 15000) {
  const end = Date.now() + ms;
  do {
    try {
      const value = await probe();
      if (value) return value;
    } catch { /* 还没准备好 */ }
    await sleep(50);
  } while (Date.now() < end);
  return null;
}
const port = await new Promise((resolve) => {
  const server = net.createServer();
  server.listen(0, '127.0.0.1', () => { const { port: free } = server.address(); server.close(() => resolve(free)); });
});
const base = `http://127.0.0.1:${port}`;
async function call(method, url, body) {
  const response = await fetch(base + url, {
    method,
    headers: { 'Content-Type': 'application/json' },
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  const text = await response.text();
  let json = null;
  try { json = JSON.parse(text); } catch { /* 非 JSON */ }
  return { status: response.status, json, text };
}

const home = fs.mkdtempSync(path.join(os.tmpdir(), 'ace-channel-switch-'));
const data = path.join(home, '.acecode');
const project = path.join(home, 'project-a');
for (const dir of [data, project, path.join(home, 'AppData', 'Roaming'), path.join(home, 'AppData', 'Local')]) {
  fs.mkdirSync(dir, { recursive: true });
}
fs.writeFileSync(path.join(data, 'config.json'), JSON.stringify({
  saved_models: [{ name: 'fake', provider: 'openai', api_protocol: 'chat_completions', base_url: 'http://127.0.0.1:9/v1', api_key: 'x', model: 'fake' }],
  default_model_name: 'fake',
  network: { proxy_mode: 'off' },
}));
for (const [name, label] of [['alpha', 'Alpha IM'], ['beta', 'Beta IM']]) {
  const dir = path.join(data, 'connectors', name);
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, 'channel-platform.json'), JSON.stringify({
    schema: 'acecode.channel-platform.v1', name, label, command: path.resolve(plugin), account: 'self',
    args: ['--log', '${manifest_dir}/frames.log', '--account', 'me', '--name', 'Tester', '--no-inbound'],
  }));
}
const frames = (name) => fs.readFileSync(path.join(data, 'connectors', name, 'frames.log'), 'utf8');

const daemon = spawn(path.resolve(binary), ['daemon', '--foreground', `--port=${port}`,
  `--run-dir=${path.join(home, 'run')}`, `--static-dir=${dist}`], {
  cwd: project,
  stdio: 'ignore',
  env: {
    ...process.env, USERPROFILE: home, HOME: home,
    APPDATA: path.join(home, 'AppData', 'Roaming'), LOCALAPPDATA: path.join(home, 'AppData', 'Local'),
  },
});
const exited = new Promise((resolve) => { daemon.on('exit', resolve); });
let browser;
try {
  if (!await until(async () => (await call('GET', '/api/health')).status === 200, 30000)) throw new Error('daemon did not start');
  const { hash } = (await call('POST', '/api/workspaces', { cwd: project })).json;
  const create = async (title, options = {}) => {
    const created = (await call('POST', options.no_workspace ? '/api/sessions' : `/api/workspaces/${hash}/sessions`, options)).json;
    const id = created.session_id || created.id;
    if (title) await call('PUT', `/api/workspaces/${hash}/sessions/${id}/title`, { title });
    return id;
  };
  const one = await create('Session One');
  const two = await create('Session Two');
  const fresh = await create('');
  const loose = await create('', { no_workspace: true });

  browser = await chromium.launch({ executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const page = await (await browser.newContext({ locale: 'zh-CN', viewport: { width: 1280, height: 800 } })).newPage();
  const errors = [];
  page.on('pageerror', (error) => errors.push(String(error)));
  const shot = (name) => (process.env.ACE_SHOTS ? page.screenshot({ path: path.join(process.env.ACE_SHOTS, `${name}.png`) }) : null);
  await page.goto(`${base}/?open=${one}&workspace=${hash}`);
  const row = (id) => page.locator(`.ace-sidebar-session-row[data-desktop-session-id="${id}"]`).first();
  await row(one).waitFor({ timeout: 20000 });
  await row(two).waitFor();
  const icon = (id) => row(id).locator('[data-channel-session-icon]');
  const platformOf = async (id) => (await icon(id).count() ? icon(id).getAttribute('data-channel-session-icon') : '');
  const titleIcon = page.locator('[data-channel-title-icon]');
  const title = page.locator('.ace-session-title-text');
  const entry = page.locator('.ace-desktop-context-menu [role="menuitem"]', { hasText: '消息通道' });
  const openMenu = async (target) => {
    await page.keyboard.press('Escape');
    await target.click({ button: 'right' });
    await page.locator('.ace-desktop-context-menu').first().waitFor();
  };
  // 打开二级菜单,返回 [[平台, 是否打勾]...] 与点击函数。
  const channels = async (target) => {
    await openMenu(target);
    await entry.hover();
    const items = page.locator('.ace-desktop-context-submenu [role="menuitem"]');
    await items.first().waitFor();
    const listed = await items.evaluateAll((nodes) => nodes.map((node) => [node.textContent.trim(), node.getAttribute('aria-current') === 'true']));
    return { listed: JSON.stringify(listed), pick: (label) => items.filter({ hasText: label }).click() };
  };
  const listed = (alpha, beta) => JSON.stringify([['Alpha IM', alpha], ['Beta IM', beta]]);

  await openMenu(row(one));
  check('没有通道在运行时没有菜单项', await entry.count() === 0);
  await call('POST', '/api/channels/alpha/enabled', { enabled: true });
  check('首个通道已连接', await until(async () => (await call('GET', '/api/channels')).json.platforms
    .some((item) => item.platform === 'alpha' && item.state === 'connected' && item.owner_chat)));
  let menu = await channels(row(one));
  await menu.pick('Alpha IM');
  check('绑定后侧栏和顶栏显示图标', await until(async () => await platformOf(one) === 'alpha' && await titleIcon.count() === 1, ICON_MS));
  menu = await channels(row(one));
  check('唯一的平台已勾选', menu.listed === JSON.stringify([['Alpha IM', true]]), menu.listed);
  await shot('single-channel-checked');
  await menu.pick('Alpha IM');
  check('再点一次解除绑定，侧栏和顶栏图标消失', await until(async () => await platformOf(one) === '' && await titleIcon.count() === 0, ICON_MS));
  menu = await channels(row(one));
  check('平台仍可用且勾选已清除', menu.listed === JSON.stringify([['Alpha IM', false]]), menu.listed);
  await shot('single-channel-unchecked');
  await page.keyboard.press('Escape');

  await call('POST', '/api/channels/beta/enabled', { enabled: true });
  check('两个通道都在运行', await until(async () => (await call('GET', '/api/channels')).json.platforms
    .filter((item) => item.state === 'connected' && item.owner_chat).length === 2));

  menu = await channels(row(one));
  check('列出两个平台,都没打勾', menu.listed === listed(false, false), menu.listed);
  await menu.pick('Alpha IM');
  check('侧栏图标立即出现', await until(async () => await platformOf(one) === 'alpha', ICON_MS));
  check('顶栏图标立即出现', await until(async () => await titleIcon.count() === 1, ICON_MS));
  check('机主私聊收到提示', await until(() => frames('alpha').includes('Session One')));

  menu = await channels(row(two));
  await menu.pick('Alpha IM');
  check('图标立即移到另一个会话', await until(async () => await platformOf(one) === '' && await platformOf(two) === 'alpha', ICON_MS));
  check('顶栏图标随之消失', await until(async () => await titleIcon.count() === 0, ICON_MS));
  check('打开的会话不变', (await title.innerText()).includes('Session One'));
  const stale = await call('DELETE', `/api/channels/alpha/sessions/${one}`);
  check('过期的解除请求保留新绑定', stale.status === 200 && stale.json.platforms
    .some((item) => item.platform === 'alpha' && item.owner_chat?.session_id === two));

  menu = await channels(row(two));
  check('打勾的是现在连着的平台', menu.listed === listed(true, false), menu.listed);
  await shot('sidebar-menu');
  await menu.pick('Beta IM');
  check('同一会话换到另一个平台', await until(async () => await platformOf(two) === 'beta', ICON_MS));
  check('被换下的平台收到转移提示', await until(() => frames('alpha').includes('Beta IM')));

  menu = await channels(title);
  await menu.pick('Alpha IM');
  check('顶栏右键换绑打开的会话', await until(async () => await platformOf(one) === 'alpha' && await titleIcon.count() === 1, ICON_MS));
  await shot('title-icon');

  menu = await channels(row(loose));
  await menu.pick('Beta IM');
  check('只在内存里的无项目会话能换', await until(async () => await platformOf(loose) === 'beta', ICON_MS));
  const unsaved = await call('POST', `/api/channels/beta/sessions/${fresh}?workspace=${hash}`, {});
  check('只在内存里的项目会话能换', unsaved.status === 200, unsaved.text);

  const metaDir = path.join(data, 'projects', hash);
  const meta = JSON.parse(fs.readFileSync(path.join(metaDir, `${two}.meta.json`), 'utf8'));
  const child = `${two}-child`;
  fs.writeFileSync(path.join(metaDir, `${child}.meta.json`), JSON.stringify({ ...meta, id: child, parent_session_id: two }));
  fs.writeFileSync(path.join(metaDir, `${child}.jsonl`), '');
  await call('PUT', `/api/workspaces/${hash}/sessions/${two}/archive`, {});
  for (const [name, id] of [['子代理会话', child], ['已归档会话', two], ['不存在的会话', 'missing-1']]) {
    const refused = await call('POST', `/api/channels/alpha/sessions/${id}?workspace=${hash}`, {});
    check(`${name}被拒`, refused.status === 400 && refused.json?.message === '这个会话不能连接消息通道', refused.text);
  }
  check('被拒之后绑定不变', await platformOf(one) === 'alpha');

  await page.route('**/api/channels/*/sessions/*', (route) => {
    const message = route.request().method() === 'DELETE' ? '无法保存通道状态' : '会话不存在或无法打开';
    return route.fulfill({
      status: 400, contentType: 'application/json', body: JSON.stringify({ error: 'CHANNEL_ERROR', message }),
    });
  });
  menu = await channels(title);
  await menu.pick('Alpha IM');
  check('解除失败时显示原因', await until(async () => (await page.locator('body').innerText()).includes('无法保存通道状态'), 3000));
  menu = await channels(row(one));
  check('解除失败后仍有勾选和图标', menu.listed === listed(true, false) && await platformOf(one) === 'alpha' && await titleIcon.count() === 1);
  await menu.pick('Beta IM');
  check('失败时提示原因', await until(async () => (await page.locator('body').innerText()).includes('切换消息通道失败:会话不存在或无法打开'), 3000));

  for (const name of ['alpha', 'beta']) await call('POST', `/api/channels/${name}/enabled`, { enabled: false });
  check('通道停掉后菜单项消失', await until(async () => { await openMenu(row(one)); return await entry.count() === 0; }));
  check('页面没有报错', errors.length === 0, errors.join(' | '));
} finally {
  await browser?.close();
  daemon.kill();
  await exited;
  fs.rmSync(home, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
}
if (failed) process.exitCode = 1;
