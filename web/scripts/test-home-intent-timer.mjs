// 首页任务建议的定时器是有限的:真实 daemon + 假模型服务 + 无头浏览器(时钟可快进)。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-home-intent-timer.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist)。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
//   1. 打开页面检查一次;本进程没有人聊过天,定时器随即停掉,过 12 小时也不再请求;
//   2. 在页面上发一条消息:不马上检查,半小时后检查一次;再过半小时再检查一次,不会连续请求。
// 只有页面的时钟能快进,服务端看来半小时还没到,所以这里始终不调模型;什么时候调模型由
// C++ 测试(HomeIntentPrompts.* 与 WebServerHttp.HomeIntentPrompts*)守着。
// 起因:用户反馈半夜自动消耗 token,定时器曾经无限续期。
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const web = fileURLToPath(new URL('../', import.meta.url));
const repo = path.resolve(web, '..');
const binary = process.env.ACE_DAEMON_BINARY;
if (!binary) throw new Error('set ACE_DAEMON_BINARY to a built acecode executable');
const dist = path.resolve(process.env.ACE_WEB_DIST || path.join(web, 'dist'));
const modulePath = process.env.ACE_PLAYWRIGHT_MODULE;
const { chromium } = await import(modulePath ? pathToFileURL(path.resolve(modulePath)).href : 'playwright');

const HALF_HOUR = 30 * 60 * 1000;
const results = [];
const check = (name, ok, detail = '') => {
  results.push([name, !!ok]);
  console.log((ok ? '[pass] ' : '[FAIL] ') + name + (ok ? '' : ' :: ' + String(detail).slice(0, 600)));
};
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const freePort = () => new Promise((resolve) => {
  const server = net.createServer();
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => resolve(port)); });
});
async function api(method, url, body) {
  const response = await fetch(url, { method, headers: body ? { 'Content-Type': 'application/json' } : {},
    body: body ? JSON.stringify(body) : undefined });
  const text = await response.text();
  try { return [response.status, JSON.parse(text)]; } catch { return [response.status, text]; }
}
async function until(read, timeoutMs = 20000) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const value = await read();
    if (value || Date.now() > deadline) return value;
    await sleep(100);
  }
}

// 短的真实路径,避开目录联接与 MAX_PATH。
const tempBase = process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(process.env.TMPDIR || '/tmp');
const root = fs.mkdtempSync(path.join(tempBase, 'ace-home-timer-'));
const workspace = path.join(root, 'workspace');
fs.mkdirSync(workspace);

let suggestionCalls = 0;
const model = http.createServer((req, res) => {
  let raw = '';
  req.on('data', (chunk) => { raw += chunk; });
  req.on('end', () => {
    let body = {};
    try { body = JSON.parse(raw || '{}'); } catch { /* 当成空请求 */ }
    const usage = { prompt_tokens: 10, completion_tokens: 5, total_tokens: 15 };
    if (!body.stream) {
      const suggestions = raw.includes('source_index');
      if (suggestions) suggestionCalls += 1;
      const content = suggestions ? JSON.stringify({ suggestions: [{ category: 'execution', title: 'generated card',
        description: 'from the fake model', prompt: 'Continue the work.', source_index: 0 }] }) : 'ok';
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ id: 'x', object: 'chat.completion', model: 'main-model', usage,
        choices: [{ index: 0, finish_reason: 'stop', message: { role: 'assistant', content } }] }));
      return;
    }
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache' });
    const chunk = (delta, finish = null) => res.write(`data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk',
      model: 'main-model', ...(finish ? { usage } : {}), choices: [{ index: 0, delta, finish_reason: finish }] })}\n\n`);
    chunk({ role: 'assistant', content: 'reply from the model' });
    chunk({}, 'stop');
    res.write('data: [DONE]\n\n');
    res.end();
  });
});

const pkg = path.join(root, 'package');
fs.mkdirSync(path.join(pkg, 'share/acecode'), { recursive: true });
const staged = path.join(pkg, path.basename(binary));
fs.copyFileSync(binary, staged);
if (process.platform !== 'win32') fs.chmodSync(staged, 0o755);
for (const name of ['seed', 'models_dev']) {
  fs.cpSync(path.join(repo, 'assets', name), path.join(pkg, 'share/acecode', name), { recursive: true });
}
const profile = path.join(root, 'profile');
fs.mkdirSync(path.join(profile, '.acecode'), { recursive: true });
fs.mkdirSync(path.join(profile, 'AppData'));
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
const port = await freePort();
const url = `http://127.0.0.1:${port}`;
const log = fs.openSync(path.join(root, 'daemon.log'), 'w');
const daemon = spawn(staged, ['daemon', '--foreground', `--port=${port}`, '--token=ui-check-fixture',
  `--cwd=${workspace}`, `--run-dir=${path.join(root, 'run')}`, `--static-dir=${dist}`],
  { cwd: workspace, env, stdio: ['ignore', log, log] });

const pageErrors = [];
let browser;
try {
  if (!await until(async () => {
    if (daemon.exitCode !== null) throw new Error('daemon exited');
    try { return (await api('GET', url + '/api/health'))[0] === 200; } catch { return false; }
  }, 40000)) throw new Error('daemon did not start');
  const [, created] = await api('POST', url + '/api/sessions', { permission_mode: 'yolo', model: 'main' });
  const sid = created.session_id;

  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const page = await browser.newPage({ viewport: { width: 1280, height: 820 }, locale: 'zh-CN' });
  page.setDefaultTimeout(20000);
  page.on('pageerror', (error) => pageErrors.push(error.message));
  const checks = [];
  page.on('response', async (response) => {
    if (response.request().method() !== 'POST' || !response.url().endsWith('/api/home/intent-prompts')) return;
    checks.push(await response.json().catch(() => null));
  });
  await page.clock.install();
  await page.goto(`${url}/?open=${sid}&workspace=${created.workspace_hash}`, { waitUntil: 'domcontentloaded' });
  const composer = page.locator('[data-main-composer="true"] [data-slate-editor="true"]');
  await composer.waitFor();

  // 1
  await until(() => checks.length > 0);
  await sleep(500);
  check('打开页面只检查一次,服务端报告空闲', checks.length === 1 && checks[0]?.idle === true, JSON.stringify(checks));
  for (let hour = 0; hour < 12; hour += 1) { await page.clock.fastForward(60 * 60 * 1000); await sleep(60); }
  await sleep(500);
  check('没有人聊天,过 12 小时也不再检查', checks.length === 1 && suggestionCalls === 0,
    JSON.stringify([checks.length, suggestionCalls]));

  // 2
  await composer.click();
  await page.keyboard.type('please review the build');
  await page.keyboard.press('Enter');
  await page.getByText('reply from the model').first().waitFor();
  await sleep(500);
  await page.clock.fastForward(HALF_HOUR - 60 * 1000);
  await sleep(500);
  check('发消息后半小时之内不检查', checks.length === 1, JSON.stringify(checks));
  await page.clock.fastForward(90 * 1000);
  await until(() => checks.length > 1);
  await sleep(500);
  check('半小时到了检查一次,服务端报告有人在聊', checks.length === 2 && checks[1]?.idle === false,
    JSON.stringify([checks.length, checks[1]]));
  await page.clock.fastForward(HALF_HOUR + 1000);
  await until(() => checks.length > 2);
  await sleep(1000);
  check('再过半小时只多检查一次,全程不调模型', checks.length === 3 && suggestionCalls === 0,
    JSON.stringify([checks.length, suggestionCalls]));
  check('页面没有报错', pageErrors.length === 0, pageErrors.join(' | '));
} catch (error) {
  check('脚本跑完', false, error?.stack || error);
} finally {
  await browser?.close().catch(() => {});
  daemon.kill();
  model.close();
  model.closeAllConnections?.();
  await sleep(800);
  fs.closeSync(log);
  if (results.every(([, ok]) => ok)) fs.rmSync(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 300 });
  else console.log('kept ' + root);
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed}/${results.length} passed`);
process.exit(failed ? 1 : 0);
