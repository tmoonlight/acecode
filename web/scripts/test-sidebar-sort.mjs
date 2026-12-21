// 侧栏「工作区」「任务」两个分区的配置菜单与排序。真实 daemon + 假模型服务 + 无头浏览器。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-sidebar-sort.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist);ACE_SIDEBAR_ARTIFACTS 指定截图目录。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const web = fileURLToPath(new URL('../', import.meta.url));
const repo = path.resolve(web, '..');
const binary = process.env.ACE_DAEMON_BINARY;
if (!binary) throw new Error('set ACE_DAEMON_BINARY to a built acecode executable');
const dist = path.resolve(process.env.ACE_WEB_DIST || path.join(web, 'dist'));
const modulePath = process.env.ACE_PLAYWRIGHT_MODULE;
const { chromium } = await import(modulePath ? pathToFileURL(path.resolve(modulePath)).href : 'playwright');

const results = [];
const check = (name, ok, detail = '') => {
  results.push([name, !!ok]);
  console.log((ok ? '[pass] ' : '[FAIL] ') + name + (ok ? '' : ' :: ' + String(detail).slice(0, 500)));
};
const same = (name, actual, expected) => check(name, JSON.stringify(actual) === JSON.stringify(expected),
  `got ${JSON.stringify(actual)} want ${JSON.stringify(expected)}`);
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const freePort = () => new Promise((resolve) => {
  const server = net.createServer();
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => resolve(port)); });
});

// 假模型:流式请求约一秒答完(足够看到「回复中」),其它请求直接回一句话。
const model = http.createServer((req, res) => {
  let raw = '';
  req.on('data', (chunk) => { raw += chunk; });
  req.on('end', () => {
    let body = {};
    try { body = JSON.parse(raw || '{}'); } catch { /* 当成空请求 */ }
    const usage = { prompt_tokens: 10, completion_tokens: 5, total_tokens: 15 };
    if (!body.stream) {
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ id: 'x', object: 'chat.completion', model: 'main-model', usage,
        choices: [{ index: 0, finish_reason: 'stop', message: { role: 'assistant', content: 'ok' } }] }));
      return;
    }
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache' });
    const send = (choice, extra = {}) => res.write(`data: ${JSON.stringify({ id: 'x',
      object: 'chat.completion.chunk', model: 'main-model', ...extra, choices: [{ index: 0, ...choice }] })}\n\n`);
    send({ delta: { role: 'assistant', content: 'done' }, finish_reason: null });
    const timer = setTimeout(() => {
      send({ delta: {}, finish_reason: 'stop' }, { usage });
      res.end('data: [DONE]\n\n');
    }, 1000);
    res.on('close', () => clearTimeout(timer));
  });
});

const root = fs.mkdtempSync(path.join(fs.realpathSync(os.tmpdir()), 'ace-sort-'));
const pkg = path.join(root, 'package');
fs.mkdirSync(path.join(pkg, 'share/acecode'), { recursive: true });
const staged = path.join(pkg, path.basename(binary));
fs.copyFileSync(binary, staged);
if (process.platform !== 'win32') fs.chmodSync(staged, 0o755);
for (const name of ['seed', 'models_dev']) {
  fs.cpSync(path.join(repo, 'assets', name), path.join(pkg, 'share/acecode', name), { recursive: true });
}
const artifacts = process.env.ACE_SIDEBAR_ARTIFACTS || path.join(root, 'artifacts');
fs.mkdirSync(artifacts, { recursive: true });
const profile = path.join(root, 'profile');
fs.mkdirSync(path.join(profile, '.acecode'), { recursive: true });
fs.mkdirSync(path.join(profile, 'AppData'));
const workspaceNames = ['web10', 'Docs', 'web2', 'empty'];
for (const name of workspaceNames) fs.mkdirSync(path.join(root, 'work', name), { recursive: true });

const modelPort = await freePort();
await new Promise((resolve) => model.listen(modelPort, '127.0.0.1', resolve));
fs.writeFileSync(path.join(profile, '.acecode', 'config.json'), JSON.stringify({
  saved_models: [{ name: 'main', provider: 'openai', base_url: `http://127.0.0.1:${modelPort}/v1`,
    api_key: 'fixture', model: 'main-model' }],
  default_model_name: 'main',
  network: { proxy_mode: 'off' },
  web_ui: { follow_up_prompts: false },
}, null, 2));
const env = { ...process.env, HOME: profile, USERPROFILE: profile, APPDATA: path.join(profile, 'AppData'),
  LOCALAPPDATA: path.join(profile, 'AppData'), NO_PROXY: '127.0.0.1,localhost', HTTP_PROXY: '', HTTPS_PROXY: '', ALL_PROXY: '' };

const log = fs.openSync(path.join(root, 'daemon.log'), 'w');
let daemon;
let url;
async function api(method, route, body) {
  const response = await fetch(url + route, { method, headers: body ? { 'Content-Type': 'application/json' } : {},
    body: body ? JSON.stringify(body) : undefined });
  const text = await response.text();
  if (!response.ok) throw new Error(`${method} ${route}: ${response.status} ${text}`);
  return text ? JSON.parse(text) : null;
}
async function startDaemon() {
  const port = await freePort();
  url = `http://127.0.0.1:${port}`;
  daemon = spawn(staged, ['daemon', '--foreground', `--port=${port}`, '--token=ui-check-fixture',
    `--cwd=${path.join(root, 'work')}`, `--run-dir=${path.join(root, 'run')}`, `--static-dir=${dist}`],
  { cwd: path.join(root, 'work'), env, stdio: ['ignore', log, log] });
  for (let i = 0; ; i += 1) {
    try { await api('GET', '/api/health'); return; } catch { /* 还没起来 */ }
    if (i > 120 || daemon.exitCode !== null) throw new Error('daemon did not start');
    await sleep(300);
  }
}
async function stopDaemon() {
  const exited = new Promise((resolve) => daemon.once('exit', resolve));
  daemon.kill();
  await exited;
}
async function runTurn(id, text) {
  await api('POST', `/api/sessions/${id}/messages`, { text });
  for (let i = 0; i < 200; i += 1) {
    await sleep(200);
    if ((await api('GET', `/api/sessions/${id}/messages`)).busy === false) return;
  }
  throw new Error(`turn did not finish: ${id}`);
}

const pageErrors = [];
let browser;
try {
  await startDaemon();
  const hashes = {};
  for (const name of workspaceNames) {
    hashes[name] = (await api('POST', '/api/workspaces', { cwd: path.join(root, 'work', name) })).hash;
  }
  const manualOrder = ['web2', 'empty', 'web10', 'Docs'];
  await api('PUT', '/api/workspaces/order', { hashes: manualOrder.map((name) => hashes[name]) });
  // 会话更新时间精确到秒,隔开一点才分得出先后。
  const sessions = {};
  for (const name of ['web10', 'Docs', 'web2']) {
    const created = await api('POST', `/api/workspaces/${hashes[name]}/sessions`, { model: 'main' });
    sessions[name] = created.session_id || created.id;
    await runTurn(sessions[name], `work in ${name}`);
    await sleep(1100);
  }
  const tasks = {};
  for (const title of ['b 10', 'C', 'b 2']) {
    const created = await api('POST', '/api/sessions', { model: 'main', no_workspace: true });
    tasks[title] = created.session_id;
    await runTurn(created.session_id, title);
    await api('PUT', `/api/sessions/${created.session_id}/title`, { title });
    await sleep(1100);
  }

  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  // 每次都是全新的浏览器数据,等同于桌面版换端口后 localStorage 为空。
  const openPage = async () => {
    const context = await browser.newContext({ viewport: { width: 1100, height: 760 }, locale: 'zh-CN', deviceScaleFactor: 2 });
    await context.addInitScript(() => { window.__ACECODE_DESKTOP_SHELL__ = true; });
    const page = await context.newPage();
    page.setDefaultTimeout(15000);
    page.on('pageerror', (error) => pageErrors.push(error.message));
    page.on('request', (request) => {
      if (request.method() === 'PUT' && request.url().endsWith('/api/workspaces/order')) orderWrites += 1;
      if (request.method() === 'POST' && request.url().includes('/session-sidebar')) taskMoves += 1;
      if (request.method() === 'GET' && new URL(request.url()).pathname === '/api/session-sidebar') {
        taskRequests.push(new URL(request.url()).searchParams);
      }
    });
    await page.goto(url, { waitUntil: 'domcontentloaded' });
    await page.locator(`[data-desktop-session-id="${tasks.C}"]`).first().waitFor();
    return page;
  };
  let orderWrites = 0;
  let taskMoves = 0;
  const taskRequests = [];
  let page = await openPage();
  const workspaceOrder = () => page.locator('[data-desktop-workspace-id]').evaluateAll((rows) => rows.map((row) => row.dataset.desktopWorkspaceName));
  const taskRows = () => page.locator('.ace-sidebar-session-row[data-desktop-session-id]:not([data-desktop-session-pinned="true"])');
  const taskOrder = async () => {
    const ids = await taskRows().evaluateAll((rows) => rows.map((row) => row.dataset.desktopSessionId));
    return ids.map((id) => Object.keys(tasks).find((title) => tasks[title] === id)).filter(Boolean);
  };
  const until = async (read, expected, timeout = 9000) => {
    const deadline = Date.now() + timeout;
    let value;
    do {
      value = await read();
      if (JSON.stringify(value) === JSON.stringify(expected)) break;
      await sleep(150);
    } while (Date.now() < deadline);
    return value;
  };
  const menuButton = (section) => page.locator(`[data-sidebar-section-menu="${section}"]`);
  const openMenu = async (section) => {
    await page.locator(`[data-sidebar-section="${section}"]`).hover();
    await menuButton(section).click();
  };
  const menuLabels = (menu) => menu.locator(':scope > button').evaluateAll((items) => items.map((item) => item.textContent.trim()));
  const sortWorkspaces = async (label) => {
    await openMenu('workspaces');
    await page.getByRole('menuitem', { name: '排序方式' }).hover();
    await page.getByRole('menuitemradio', { name: label }).click();
  };
  const sortTasks = async (label) => {
    await openMenu('tasks');
    await page.getByRole('menuitemradio', { name: label }).click();
  };
  const drag = async (from, to) => {
    const source = await from.boundingBox();
    const target = await to.boundingBox();
    await page.mouse.move(source.x + 60, source.y + source.height / 2);
    await page.mouse.down();
    await page.mouse.move(target.x + 60, target.y + target.height / 2, { steps: 8 });
    await page.mouse.move(target.x + 60, target.y + target.height - 2, { steps: 4 });
    await page.mouse.up();
    await sleep(700);
  };
  const shot = (name) => page.screenshot({ path: path.join(artifacts, `${name}.png`), clip: { x: 0, y: 0, width: 640, height: 620 } });

  same('default keeps the saved manual workspace order', await until(workspaceOrder, manualOrder), manualOrder);
  const manualTasks = await taskOrder();

  await openMenu('workspaces');
  const workspaceMenu = page.getByRole('menu', { name: '工作区选项' });
  same('workspace menu has exactly sort and collapse-all', await menuLabels(workspaceMenu), ['排序方式', '折叠所有工作区']);
  await page.getByRole('menuitem', { name: '排序方式' }).hover();
  const submenu = page.getByRole('menu', { name: '排序方式' });
  same('submenu lists the three modes', await menuLabels(submenu), ['最近更新', '名称', '手动排序']);
  same('manual is checked by default', await submenu.locator('[aria-checked="true"]').allTextContents(), ['手动排序']);
  const [menuBox, subBox] = [await workspaceMenu.boundingBox(), await submenu.boundingBox()];
  check('submenu opens to the right of the menu', subBox.x >= menuBox.x + menuBox.width, JSON.stringify({ menuBox, subBox }));
  await page.mouse.move(subBox.x + 60, subBox.y + 50, { steps: 6 });
  await sleep(250);
  check('submenu stays open while the pointer moves into it', await submenu.isVisible());
  check('the button stays visible while its menu is open',
    await menuButton('workspaces').evaluate((node) => getComputedStyle(node.parentElement).opacity) === '1');
  await shot('workspace-menu');
  await page.keyboard.press('Escape');
  check('Escape closes the menu', await workspaceMenu.count() === 0);

  await sortWorkspaces('名称');
  const byName = ['Docs', 'empty', 'web2', 'web10'];
  same('name order ignores case and compares numbers', await until(workspaceOrder, byName), byName);
  await sortWorkspaces('最近更新');
  const byTime = ['web2', 'Docs', 'web10', 'empty'];
  same('recent order covers collapsed workspaces; empty ones go last', await until(workspaceOrder, byTime), byTime);

  const row = (name) => page.locator(`[data-desktop-workspace-id="${hashes[name]}"]`);
  same('web10 is collapsed before its next turn', await row('web10').getAttribute('aria-expanded'), 'false');
  await drag(row('web2'), row('Docs'));
  same('workspaces cannot be dragged while sorted automatically', [await workspaceOrder(), orderWrites], [byTime, 0]);
  await runTurn(sessions.web10, 'again');
  const afterTurn = ['web10', 'web2', 'Docs', 'empty'];
  same('a turn in a collapsed workspace moves it to the top', await until(workspaceOrder, afterTurn), afterTurn);

  await openMenu('tasks');
  const taskMenu = page.getByRole('menu', { name: '任务选项' });
  same('task menu lists the three modes directly', await menuLabels(taskMenu), ['最近更新', '名称', '手动排序']);
  await shot('task-menu');
  await page.keyboard.press('Escape');
  await sortTasks('名称');
  const tasksByName = ['b 2', 'b 10', 'C'];
  same('tasks sort by name', await until(taskOrder, tasksByName), tasksByName);
  const taskRow = (title) => page.locator(`.ace-sidebar-session-row[data-desktop-session-id="${tasks[title]}"]`).first();
  await drag(taskRow('b 2'), taskRow('C'));
  same('top-level tasks cannot change places while sorted automatically', [await taskOrder(), taskMoves], [tasksByName, 0]);
  await runTurn(tasks['b 10'], 'again');
  await sortTasks('最近更新');
  const tasksByTime = ['b 10', 'b 2', 'C'];
  same('tasks sort by last update', await until(taskOrder, tasksByTime), tasksByTime);
  await sortTasks('名称');

  // 换端口、浏览器数据为空:排序方式与折叠工作区的更新时间都要能恢复。
  await page.context().close();
  await stopDaemon();
  await startDaemon();
  page = await openPage();
  same('both modes survive a new port and empty browser storage',
    [await until(workspaceOrder, afterTurn), await until(taskOrder, tasksByName)], [afterTurn, tasksByName]);

  const expandedRows = page.locator('[data-desktop-workspace-id][aria-expanded="true"]');
  if (await expandedRows.count() === 0) await row('web2').click();
  const expandedBefore = await expandedRows.count();
  await openMenu('workspaces');
  await page.getByRole('menuitem', { name: '折叠所有工作区' }).click();
  same('collapse all closes every workspace', [expandedBefore > 0, await expandedRows.count()], [true, 0]);

  await sortWorkspaces('手动排序');
  await sortTasks('手动排序');
  same('switching back restores the manual orders',
    [await until(workspaceOrder, manualOrder), [...await until(taskOrder, manualTasks)].sort()],
    [manualOrder, [...manualTasks].sort()]);
  await drag(row('web2'), row('Docs'));
  same('manual mode can be dragged again', [await workspaceOrder(), orderWrites], [['empty', 'web10', 'Docs', 'web2'], 1]);
  const before = await taskOrder();
  await drag(taskRow(before[0]), taskRow(before[2]));
  const moved = [before[1], before[2], before[0]];
  same('tasks can be dragged again in manual mode', [await until(taskOrder, moved), taskMoves], [moved, 1]);

  // 任务多于一页:列表按页取,顺序由服务端先排好再切出第一页。
  // 再建 6 个任务(共 9 个)。手动顺序里新任务排在前面,前面那三个任务都被挤到第一页(5 行)之后。
  for (let index = 1; index <= 6; index += 1) {
    const created = await api('POST', '/api/sessions', { model: 'main', no_workspace: true });
    await runTurn(created.session_id, `z ${index}`);
    await api('PUT', `/api/sessions/${created.session_id}/title`, { title: `z ${index}` });
  }
  await page.reload({ waitUntil: 'domcontentloaded' });
  const taskIds = () => page.locator('.ace-sidebar-session-row[data-desktop-session-no-workspace="true"]')
    .evaluateAll((rows) => rows.map((row) => row.dataset.desktopSessionId));
  const taskHeading = async () => (await page.locator('[data-sidebar-section="tasks"]').textContent()).match(/任务 \(\d+\)/)?.[0];
  const lastTaskRequest = () => { const query = taskRequests.at(-1); return [query.get('limit'), query.get('sort')]; };
  same('the section counts every task while only one batch is loaded',
    [await until(taskHeading, '任务 (9)'), (await until(async () => (await taskIds()).length, 5))], ['任务 (9)', 5]);
  same('the task list is requested five rows at a time', lastTaskRequest(), ['5', null]);
  same('the older tasks are beyond the first manual page', (await taskOrder()).length, 0);
  await sleep(1100);
  // daemon 中途重启过,这个任务只在磁盘上:先恢复再发消息。
  await api('POST', `/api/sessions/${tasks.C}/resume`, {});
  await runTurn(tasks.C, 'once more');
  await sortTasks('最近更新');
  same('most recently updated task comes first even though it was beyond the manual page',
    await until(async () => (await taskIds())[0], tasks.C), tasks.C);
  same('the server sorts by update time before paging', lastTaskRequest(), ['5', 'recent']);
  await sortTasks('名称');
  same('name order still loads every task and sorts on the page', await until(taskOrder, tasksByName), tasksByName);
  same('name order asks for the whole list', lastTaskRequest(), [null, null]);
  same('name order does not expand the list', (await taskIds()).length, 5);
  await sortTasks('手动排序');
  same('manual order goes back to one batch', await until(async () => lastTaskRequest()[0], '5'), '5');
  await page.getByRole('button', { name: '展开显示' }).first().click();
  same('expanding loads the next batch', [await until(async () => (await taskIds()).length, 9), lastTaskRequest()[0]], [9, '10']);

  same('no page errors', pageErrors, []);
} catch (error) {
  check('script completed', false, error.stack || error);
} finally {
  if (browser) await browser.close().catch(() => {});
  daemon?.kill();
  model.close();
  model.closeAllConnections?.();
  fs.closeSync(log);
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`\n${results.length - failed}/${results.length} checks passed`);
if (failed) console.log(`daemon log: ${path.join(root, 'daemon.log')}`);
else fs.rmSync(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 300 });
process.exit(failed ? 1 : 0);
