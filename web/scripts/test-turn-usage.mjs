// 每轮回复末尾「共消耗 N Token + 模型」的核对:真实 daemon + 假模型服务 + 无头浏览器。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-turn-usage.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist);ACE_SHOTS 指定目录时逐步截图。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
//   1. 普通回合:回合一结束末尾栏就出现用量与模型,不用刷新;
//   2. 带工具的回合:各步之和;换模型后新回合显示新模型,旧回合不变;
//   3. 回合中途插话:总数只在最后一段回复下面;
//   4. 停止的回合:已经花掉的照样显示;
//   5. 后台命令跑完叫醒会话:用量并进这一轮;
//   6. 刷新页面后每一轮的数字与刷新前一致;窄屏不溢出;英文界面用英文。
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
const root = fs.mkdtempSync(path.join(tempBase, 'ace-usage-ui-'));
const workspace = path.join(root, 'workspace');
fs.mkdirSync(workspace);
fs.writeFileSync(path.join(workspace, 'note.txt'), 'hello\n');

// 假模型:每一步固定报 5000 + 1234 = 6234(加上缓存命中,应当只算进输入一次)。
// 用户的话里有 TOOL 时先读一次文件;有 SLOW 时慢慢出字;有 BACKGROUND 时先起一个后台命令。
const STEP_TOKENS = 6234;
const usage = { prompt_tokens: 5000, completion_tokens: 1234, total_tokens: STEP_TOKENS,
  prompt_tokens_details: { cached_tokens: 4000 } };
const contentText = (content) => (typeof content === 'string' ? content
  : Array.isArray(content) ? content.map((part) => part?.text || '').join('') : '');
let calls = 0;
const model = http.createServer((req, res) => {
  let raw = '';
  req.on('data', (chunk) => { raw += chunk; });
  req.on('end', () => {
    let body = {};
    try { body = JSON.parse(raw || '{}'); } catch { /* 当成空请求 */ }
    const messages = Array.isArray(body.messages) ? body.messages : [];
    if (!body.stream) {
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ id: 'x', object: 'chat.completion', model: body.model, usage,
        choices: [{ index: 0, finish_reason: 'stop', message: { role: 'assistant', content: 'ok' } }] }));
      return;
    }
    const last = messages[messages.length - 1];
    const prompt = contentText([...messages].reverse().find((message) => message.role === 'user')?.content);
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache' });
    const chunk = (delta, finish = null) => res.write(`data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk',
      model: body.model, ...(finish ? { usage } : {}), choices: [{ index: 0, delta, finish_reason: finish }] })}\n\n`);
    const finish = (reason) => { chunk({}, reason); res.write('data: [DONE]\n\n'); res.end(); };
    const callTool = (name, args) => {
      calls += 1;
      chunk({ role: 'assistant', tool_calls: [{ index: 0, id: `call-${calls}`, type: 'function',
        function: { name, arguments: JSON.stringify(args) } }] });
      finish('tool_calls');
    };
    const asked = last.role === 'user';
    if (asked && prompt.includes('TOOL')) { callTool('file_read', { file_path: path.join(workspace, 'note.txt') }); return; }
    if (asked && prompt.includes('BACKGROUND')) {
      callTool('bash', { command: process.platform === 'win32' ? 'ping -n 4 127.0.0.1' : 'sleep 3', run_in_background: true });
      return;
    }
    const answer = `reply to ${prompt.split('\n')[0].trim().slice(-60)}`;
    if (!prompt.includes('SLOW')) { chunk({ role: 'assistant', content: answer }); finish('stop'); return; }
    let sent = 0;
    const timer = setInterval(() => {
      sent += 1;
      chunk({ content: `part ${sent} ` });
      if (sent >= 10) { clearInterval(timer); finish('stop'); }
    }, 300);
    // 挂在响应上:挂在请求上的话请求体一读完就触发,一个字都发不出去。
    res.on('close', () => clearInterval(timer));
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
  saved_models: ['main', 'second'].map((name) => ({ name, provider: 'openai',
    base_url: `http://127.0.0.1:${modelPort}/v1`, api_key: 'fixture', model: `${name}-model` })),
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
  const idle = () => until(async () => { const now = await snapshot(); return now.busy === false && now; }, 60000);
  const send = async (text) => {
    const [status, body] = await api('POST', `${url}/api/sessions/${sid}/messages`, { text });
    if (status >= 300) throw new Error(`send failed ${status} ${JSON.stringify(body)}`);
  };
  await send('first question');
  await idle();

  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const open = async (options = {}) => {
    const page = await browser.newPage({ viewport: { width: 1280, height: 820 }, locale: 'zh-CN', deviceScaleFactor: 2, ...options });
    page.setDefaultTimeout(20000);
    page.on('pageerror', (error) => pageErrors.push(error.message));
    page.on('console', (message) => {
      if (message.type() === 'error' && !message.text().startsWith('Failed to load resource')) pageErrors.push('console: ' + message.text());
    });
    await page.goto(`${url}/?open=${sid}&workspace=${created.workspace_hash}`, { waitUntil: 'domcontentloaded' });
    await page.getByText('reply to first question').first().waitFor();
    await sleep(500);
    return page;
  };
  // 每个末尾栏:[同一行回复的开头, 用量文字, 模型]。
  const footers = (target) => target.locator('[data-turn-usage="true"]').evaluateAll((nodes) => nodes.map((node) => [
    node.closest('.group')?.querySelector('.ace-chat-message-content')?.innerText.trim().slice(0, 40) || '',
    ...[...node.children].map((child) => child.textContent),
  ]));
  // 等末尾栏的数量与最后一条的数字都到位(回合结束事件送到页面要一点时间)。
  const waitFooters = async (target, count, tokens) => {
    await until(async () => {
      const now = await footers(target);
      return now.length === count && now[count - 1][1] === tokens;
    }, 15000);
    return footers(target);
  };
  const label = (steps) => {
    const total = steps * STEP_TOKENS;
    return `共消耗 ${total >= 10000 ? `${String(Number((total / 10000).toFixed(2)))}万` : total} Token`;
  };
  const page = await open();
  const shot = async (name, target = page) => { if (shots) await target.screenshot({ path: path.join(shots, `${name}.png`) }); };

  // 1
  let now = await waitFooters(page, 1, label(1));
  check('打开已有会话:回复末尾有用量与模型', JSON.stringify(now) === JSON.stringify([['reply to first question', label(1), 'main']]), JSON.stringify(now));
  await send('plain question');
  now = await waitFooters(page, 2, label(1));
  check('回合一结束就出现,不用刷新', now.length === 2 && now[1][0] === 'reply to plain question' && now[1][1] === label(1), JSON.stringify(now));

  // 2
  await send('TOOL question');
  now = await waitFooters(page, 3, label(2));
  check('带工具的回合显示各步之和', now[2]?.[1] === label(2) && now[2]?.[2] === 'main', JSON.stringify(now));
  const [switched] = await api('POST', `${url}/api/sessions/${sid}/model`, { name: 'second' });
  await send('after switching');
  now = await waitFooters(page, 4, label(1));
  check('换模型后新回合显示新模型,旧回合不变', switched < 300 && now[3]?.[2] === 'second' && now[2]?.[2] === 'main', JSON.stringify([switched, now]));
  await shot('1-turns');

  // 3
  await send('SLOW question');
  await page.getByText('part 2').first().waitFor();
  check('回合进行中没有末尾栏数字', (await footers(page)).length === 4, JSON.stringify(await footers(page)));
  const editor = page.locator('[data-main-composer="true"] [data-slate-editor="true"]');
  await editor.click();
  await page.keyboard.type('steered words');
  await page.keyboard.press('Enter');
  await idle();
  now = await waitFooters(page, 5, label(2));
  const steered = ((await snapshot()).messages || []).filter((message) => message.metadata?.turn_steer === true).length;
  check('插话进了同一回合,总数只在最后一段下面', steered === 1 && now.length === 5
    && now[4][0].startsWith('reply to steered') && now[4][1] === label(2), JSON.stringify([steered, now]));
  await shot('2-steer');

  // 4
  await send('TOOL SLOW question');
  await until(async () => (await page.getByText('part 1').count()) > 1, 15000);
  await sleep(300);
  await page.locator('[data-main-composer="true"]').getByRole('button', { name: /停止/ }).click();
  await idle();
  now = await waitFooters(page, 6, label(1));
  check('停止的回合显示已经花掉的用量', now.length === 6 && now[5][1] === label(1), JSON.stringify(now));
  await shot('3-stopped');

  // 5
  await send('BACKGROUND question');
  await idle();
  const beforeWake = await waitFooters(page, 7, label(2));
  now = await waitFooters(page, 7, label(3));
  check('后台命令叫醒的回合并进这一轮', beforeWake[6]?.[1] === label(2) && now.length === 7 && now[6][1] === label(3),
    JSON.stringify([beforeWake, now]));
  await sleep(300);
  await shot('4-wake');

  // 6
  const reloaded = await open();
  const after = await waitFooters(reloaded, 7, label(3));
  check('刷新后每一轮都一致', JSON.stringify(after.map((row) => row.slice(1))) === JSON.stringify(now.map((row) => row.slice(1))),
    JSON.stringify([now, after]));
  check('内部记录没有出现在对话里', !(await reloaded.locator('body').innerText()).includes('[Turn'));
  const narrow = await open({ viewport: { width: 360, height: 740 } });
  await waitFooters(narrow, 7, label(3));
  const layout = await narrow.locator('[data-turn-usage="true"]').evaluateAll((nodes) => nodes.map((node) => {
    const line = node.parentElement.getBoundingClientRect();
    return line.height <= 28 && line.right <= window.innerWidth && node.scrollWidth <= node.clientWidth + 1;
  }));
  check('窄屏一行放得下', layout.length === 7 && layout.every(Boolean), JSON.stringify(layout));
  await shot('5-narrow', narrow);
  const sizes = await page.locator('[data-turn-usage="true"]').first().evaluate((node) => [node, node.nextElementSibling]
    .map((item) => getComputedStyle(item).fontSize));
  check('字号与旁边的时间一致', sizes[0] === sizes[1], JSON.stringify(sizes));
  await api('PUT', url + '/api/config/ui-locale', { locale: 'en-US' });
  const english = await open();
  await until(async () => (await footers(english)).length === 7, 15000);
  const text = (await footers(english))[0];
  check('英文界面', text[1] === 'Used 6.23K tokens', JSON.stringify(text));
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
