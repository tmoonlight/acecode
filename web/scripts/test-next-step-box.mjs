// 设置 > 常规 > 对话「任务结束时询问下一步」的核对:真实 daemon + 假模型服务 + 无头浏览器。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-next-step-box.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist);ACE_SHOTS 指定目录时逐步截图。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
//   1. 默认开:回合末尾有框和按钮;
//   2. 关掉:当前的框立刻消失、问题留作文字,存进 daemon,重新载入仍是关;
//   3. 关掉后的请求带着「只给 summary」的说明,系统提示与工具定义不变;
//   4. 模型不照做时也不画框,问题不丢;
//   5. 重新打开:框回来,说明被收回,按钮照常可用。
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
const shots = process.env.ACE_SHOTS ? path.resolve(process.env.ACE_SHOTS) : '';
if (shots) fs.mkdirSync(shots, { recursive: true });
const modulePath = process.env.ACE_PLAYWRIGHT_MODULE;
const { chromium } = await import(modulePath ? pathToFileURL(path.resolve(modulePath)).href : 'playwright');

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
const root = fs.mkdtempSync(path.join(tempBase, 'ace-next-step-'));
const workspace = path.join(root, 'workspace');
fs.mkdirSync(workspace);

// 假模型:每个回合先写一句正文再调 task_complete;请求内容留下来核对。
const requests = [];
const bodies = [];
const contentText = (content) => (typeof content === 'string' ? content
  : Array.isArray(content) ? content.map((part) => part?.text || '').join('') : '');
const model = http.createServer((req, res) => {
  let raw = '';
  req.on('data', (chunk) => { raw += chunk; });
  req.on('end', () => {
    let body = {};
    try { body = JSON.parse(raw || '{}'); } catch { /* 当成空请求 */ }
    const messages = Array.isArray(body.messages) ? body.messages : [];
    const usage = { prompt_tokens: 10, completion_tokens: 5, total_tokens: 15 };
    if (!body.stream) {
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ id: 'x', object: 'chat.completion', model: 'main-model', usage,
        choices: [{ index: 0, finish_reason: 'stop', message: { role: 'assistant', content: 'ok' } }] }));
      return;
    }
    requests.push(messages.filter((message) => message.role !== 'system').map((message) => contentText(message.content)).join('\n'));
    const last = messages[messages.length - 1];
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache' });
    const chunk = (delta, finish = null) => res.write(`data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk',
      model: 'main-model', ...(finish ? { usage } : {}), choices: [{ index: 0, delta, finish_reason: finish }] })}\n\n`);
    const finish = (reason) => { chunk({}, reason); res.write('data: [DONE]\n\n'); res.end(); };
    // 照做的模型:请求里有生效的「只给 summary」说明就不带问题,否则带问题和两个按钮。
    // 提问里有 IGNORE 时模拟不照做的模型。
    if (last.role !== 'tool') {
      const all = messages.map((m) => contentText(m.content)).join('\n');
      const offAt = all.lastIndexOf('turned off the question box');
      const onAt = all.lastIndexOf('<next_step>\nThis section is no longer active.');
      const off = offAt > onAt;
      const args = { summary: `总结 ${requests.length}：改好了，没有提交。` };
      if (!off || all.includes('IGNORE')) Object.assign(args, { ask: '要提交这次改动吗？', actions: [{ label: '提交' }, { label: '先不提交' }] });
      bodies.push({ off, system: contentText(messages[0].content), tools: JSON.stringify(body.tools) });
      chunk({ role: 'assistant', content: '正文说明。', tool_calls: [{ index: 0, id: `call-${requests.length}`, type: 'function',
        function: { name: 'task_complete', arguments: JSON.stringify(args) } }] });
      finish('tool_calls');
      return;
    }
    chunk({ role: 'assistant', content: 'ok' });
    finish('stop');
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
  web_ui: { follow_up_prompts: false, home_intent_prompts: false },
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
  const snapshot = async () => (await api('GET', `${url}/api/sessions/${sid}/messages`))[1] || {};
  const send = async (text) => {
    const [status, out] = await api('POST', `${url}/api/sessions/${sid}/messages`, { text });
    if (status >= 300) throw new Error(`send failed ${status} ${JSON.stringify(out)}`);
    await sleep(300);
    await until(async () => (await snapshot()).busy === false, 60000);
    await sleep(700);
  };
  const prefs = async () => (await api('GET', url + '/api/config/ui-preferences'))[1];
  const configFile = () => JSON.parse(fs.readFileSync(path.join(profile, '.acecode', 'config.json'), 'utf8'));
  await send('first');
  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const page = await browser.newPage({ viewport: { width: 1280, height: 860 }, locale: 'zh-CN', deviceScaleFactor: 1.5 });
  page.setDefaultTimeout(20000);
  page.on('pageerror', (error) => pageErrors.push(error.message));
  page.on('console', (m) => { if (m.type() === 'error' && !m.text().startsWith('Failed to load resource')) pageErrors.push('console: ' + m.text()); });
  const shot = async (name) => { if (shots) await page.screenshot({ path: path.join(shots, `${name}.png`) }); };
  const composer = page.locator('[data-main-composer="true"] [data-slate-editor="true"]');
  const open = async () => {
    await page.goto(`${url}/?open=${sid}&workspace=${created.workspace_hash}`, { waitUntil: 'domcontentloaded' });
    await composer.waitFor();
    await page.getByText('正文说明').first().waitFor();
    await sleep(800);
  };
  const box = page.locator('[data-next-step-box="true"]');
  const question = page.getByText('要提交这次改动吗？');
  const toggle = page.getByRole('switch', { name: '任务结束时询问下一步' });
  const openSettings = async () => { await page.keyboard.press('Control+,'); await toggle.waitFor(); await toggle.scrollIntoViewIfNeeded(); await sleep(300); };
  const closeSettings = async () => { await page.keyboard.press('Escape'); await toggle.waitFor({ state: 'detached' }); await sleep(300); };
  await open();
  check('默认开:有框和两个按钮', await box.count() === 1 && await box.getByRole('button', { name: /提交/ }).count() === 2);
  await shot('1-on');

  await openSettings();
  check('设置里默认是开', await toggle.getAttribute('aria-checked') === 'true');
  await shot('2-settings-on');
  await toggle.click();
  await until(async () => (await prefs()).next_step_box === false, 5000);
  check('关掉后 daemon 与 config.json 都是关', (await prefs()).next_step_box === false && configFile().web_ui?.next_step_box === false);
  await shot('3-settings-off');
  await closeSettings();
  check('当前回合的框立刻消失,问题留作文字', await box.count() === 0 && await question.count() === 1, [await box.count(), await question.count()]);
  await shot('4-off-old-turn');

  // 框没了以后 Ctrl+Enter 归输入框:没有文字时不该发出任何东西。
  const before = requests.length;
  await composer.click();
  await page.keyboard.press('Control+Enter');
  await sleep(800);
  check('关掉后 Ctrl+Enter 不再替用户回复', requests.length === before, requests.length - before);

  await send('second');
  check('关掉后的请求带着说明', bodies.at(-1).off === true);
  check('系统提示与工具定义没有变', bodies.at(-1).system === bodies[0].system && bodies.at(-1).tools === bodies[0].tools);
  check('新回合有总结,没有框也没有新问题', await page.getByText('总结 2').count() >= 1 && await box.count() === 0 && await question.count() === 1,
    [await page.getByText('总结 2').count(), await box.count(), await question.count()]);
  await shot('5-off-new-turn');

  await open();
  check('重新载入页面后仍是关', await box.count() === 0);
  await send('IGNORE third');
  check('模型不照做时也不画框,问题不丢', await box.count() === 0 && await question.count() === 2, [await box.count(), await question.count()]);

  await openSettings();
  check('重新载入后设置里显示关', await toggle.getAttribute('aria-checked') === 'false');
  await toggle.click();
  await until(async () => (await prefs()).next_step_box === true, 5000);
  check('改回开后不落盘这个键', configFile().web_ui?.next_step_box === undefined);
  await closeSettings();
  check('重新打开后框回来', await box.count() === 1);
  await send('fourth');
  check('重新打开后说明被收回', bodies.at(-1).off === false);
  check('新回合照常有框', await box.count() === 1);
  await box.getByRole('button', { name: '先不提交' }).click();
  await until(async () => ((await snapshot()).messages || []).some((m) => m.role === 'user' && m.content === '先不提交'), 10000);
  check('按钮照常可用', ((await snapshot()).messages || []).some((m) => m.role === 'user' && m.content === '先不提交'));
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
