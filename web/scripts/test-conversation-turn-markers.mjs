// 对话左侧回合圆点的核对:真实 daemon + 假模型服务 + 无头浏览器。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-conversation-turn-markers.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist);ACE_SHOTS 指定目录时逐步截图。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
//   1. 86 轮的会话只加载最近一页,圆点仍按 86 轮算,后台任务通知不算;停在末尾时亮的是末尾的轮次;
//   2. 没加载的轮次悬停也有问题和回答的预览;
//   3. 点没加载的圆点会取回那段记录并跳到那条提问,总数不变;
//   4. 接着发新消息,圆点加一;
//   5. 往上翻页加载更早的消息,总数不变;
//   6. 最后一轮很长(首页一条提问都没有)时圆点照样出现;
//   7. 旧版 daemon 没有目录接口时退回只数已加载的,翻页后跟着变多。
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
  const text = detail && typeof detail === 'object' ? JSON.stringify(detail) : String(detail);
  console.log((ok ? '[pass] ' : '[FAIL] ') + name + (ok ? '' : ' :: ' + text.slice(0, 600)));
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
async function until(read, timeoutMs = 10000) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const value = await read();
    if (value || Date.now() > deadline) return value;
    await sleep(80);
  }
}

const tempBase = process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(process.env.TMPDIR || '/tmp');
const root = fs.mkdtempSync(path.join(tempBase, 'ace-turn-markers-'));
const workspace = path.join(root, 'workspace');
fs.mkdirSync(workspace);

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
    const chunk = (delta, finish = null) => res.write(`data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk',
      model: 'main-model', ...(finish ? { usage } : {}), choices: [{ index: 0, delta, finish_reason: finish }] })}\n\n`);
    chunk({ role: 'assistant', content: '收到。' });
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
  web_ui: { follow_up_prompts: false, home_intent_prompts: false },
}, null, 2));
const env = { ...process.env, HOME: profile, USERPROFILE: profile, APPDATA: path.join(profile, 'AppData'),
  LOCALAPPDATA: path.join(profile, 'AppData'), NO_PROXY: '127.0.0.1,localhost', HTTP_PROXY: '', HTTPS_PROXY: '', ALL_PROXY: '' };
const log = fs.openSync(path.join(root, 'daemon.log'), 'w');
let url = '';
async function startDaemon() {
  const port = await freePort();
  url = `http://127.0.0.1:${port}`;
  const child = spawn(staged, ['daemon', '--foreground', `--port=${port}`, '--token=ui-check-fixture',
    `--cwd=${workspace}`, `--run-dir=${path.join(root, 'run')}`, `--static-dir=${dist}`],
  { cwd: workspace, env, stdio: ['ignore', log, log] });
  const ready = await until(async () => {
    if (child.exitCode !== null) throw new Error('daemon exited');
    try { return (await api('GET', url + '/api/health'))[0] === 200; } catch { return false; }
  }, 40000);
  if (!ready) throw new Error('daemon did not start');
  return child;
}
async function stopDaemon(child) {
  if (!child || child.exitCode !== null) return;
  const exited = new Promise((resolve) => child.once('exit', resolve));
  child.kill();
  await exited;
}

// 按 serialize_message 的写法造记录:键按字母序、紧凑。
const sorted = (value) => (Array.isArray(value) ? value.map(sorted)
  : value && typeof value === 'object'
    ? Object.fromEntries(Object.keys(value).sort().map((key) => [key, sorted(value[key])]))
    : value);
let clock = Date.parse('2026-12-01T00:00:00Z');
const record = (role, content, extra = {}) => {
  clock += 1000;
  return JSON.stringify(sorted({ role, ...(content ? { content } : {}), timestamp: new Date(clock).toISOString(), ...extra }));
};
let serial = 0;
const toolStep = () => {
  const id = `call-${serial += 1}`;
  return [
    record('assistant', '', { tool_calls: [{ id, type: 'function', function: { name: 'bash', arguments: '{"command":"ls"}' } }] }),
    record('tool', 'a.txt\nb.txt', { tool_call_id: id, metadata: { tool_success: true, tool_name: 'bash' } }),
  ];
};
const uuid = (n) => `00000000-0000-4000-8000-${String(n).padStart(12, '0')}`;
const conversation = (turns, stepsOf, offset) => {
  const lines = [];
  for (let turn = 1; turn <= turns; turn += 1) {
    lines.push(record('user', `第 ${turn} 问:这一步做什么`, { uuid: uuid(offset + turn) }));
    for (let step = 0; step < stepsOf(turn); step += 1) lines.push(...toolStep());
    if (turn % 4 === 0) {
      lines.push(record('user', '<background-task id="t">\n后台命令已结束\n</background-task>', {
        uuid: uuid(offset + 5000 + turn),
        metadata: { background_task: { id: `t${turn}`, kind: 'shell', event: 'finished', state: 'completed', title: 'build' } },
      }));
    }
    lines.push(record('assistant', `第 ${turn} 答。\n\n${'这一段是回复正文,用来撑开高度。\n\n'.repeat(6)}`));
  }
  return lines.join('\n') + '\n';
};
function transcriptPath(sid) {
  const projects = path.join(profile, '.acecode', 'projects');
  for (const dir of fs.readdirSync(projects)) {
    const file = path.join(projects, dir, `${sid}.jsonl`);
    if (fs.existsSync(file)) return file;
  }
  throw new Error(`transcript of ${sid} not found`);
}

const pageErrors = [];
let browser;
let daemon;
try {
  daemon = await startDaemon();
  const sessions = [];
  for (const text of ['长会话', '最后一轮很长']) {
    const [, created] = await api('POST', url + '/api/sessions', { permission_mode: 'yolo', model: 'main' });
    await api('POST', `${url}/api/sessions/${created.session_id}/messages`, { text });
    await until(async () => (await api('GET', `${url}/api/sessions/${created.session_id}/runtime`))[1]?.busy === false);
    await sleep(300);
    sessions.push(created);
  }
  const [long, tail] = sessions;
  await stopDaemon(daemon);
  fs.writeFileSync(transcriptPath(long.session_id), conversation(86, () => 5, 0));
  fs.writeFileSync(transcriptPath(tail.session_id), conversation(9, (turn) => (turn === 9 ? 450 : 1), 10000));
  daemon = await startDaemon();

  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const page = await browser.newPage({ viewport: { width: 1280, height: 860 }, locale: 'zh-CN' });
  page.setDefaultTimeout(20000);
  page.on('pageerror', (error) => pageErrors.push(error.message));
  const shot = async (name) => { if (shots) await page.screenshot({ path: path.join(shots, `${name}.png`) }); };
  const rail = page.locator('[data-conversation-turn-scrubber="true"]');
  const markers = rail.locator('.ace-conversation-turn-scrubber-hit');
  const viewport = page.locator('.ace-chat-transcript-scroll');
  const userRows = page.locator('[data-chat-row="true"][data-chat-user-message="true"]');
  // 轨道最多画 20 个圆点;整个会话的轮数看翻到底之后窗口的终点。
  const state = async () => (await rail.count() === 0 ? null : {
    start: Number(await rail.getAttribute('data-window-start')),
    end: Number(await rail.getAttribute('data-window-end')),
    shown: await markers.count(),
    last: await markers.last().getAttribute('aria-label'),
    more: await rail.locator('[data-conversation-turn-page-control="next"]:not([disabled])').count() > 0,
    active: await rail.locator('[data-active="true"]').getAttribute('aria-label').catch(() => ''),
  });
  const open = async (session) => {
    await page.goto(`${url}/?open=${session.session_id}&workspace=${session.workspace_hash}`, { waitUntil: 'domcontentloaded' });
    await page.locator('[data-main-composer="true"] [data-slate-editor="true"]').waitFor();
    await page.locator('[data-chat-row="true"]').first().waitFor();
  };
  const settled = (read) => until(async () => { const value = await state(); return value && read(value) ? value : null; }, 8000);
  const step = async (direction, times) => {
    const button = rail.locator(`[data-conversation-turn-page-control="${direction}"]`);
    for (let i = 0; i < times && await button.isEnabled(); i += 1) await button.click();
  };

  await open(long);
  let seen = await settled((value) => value.end === 86 && !value.more);
  check('86 轮的会话按 86 轮算,后台任务通知不算', !!seen && seen.shown === 20 && seen.start === 66, seen || await state());
  // 末尾两轮都在视口里,亮的是视口顶部那一轮。
  check('停在末尾时亮的是末尾的轮次', /^第 8[56] 个问题/.test(seen?.active || ''), seen);
  const loadedRows = await userRows.count();
  check('打开时确实只加载了最近一页', loadedRows > 0 && loadedRows < 30, loadedRows);
  await shot('1-open');

  await step('previous', 66);
  seen = await state();
  const first = markers.first();
  check('能翻到第 1 轮', seen.start === 0 && /^第 1 个问题：第 1 问/.test(await first.getAttribute('aria-label')), seen);
  await first.hover();
  const preview = page.locator('.ace-conversation-turn-preview');
  await preview.waitFor();
  const previewText = await preview.innerText();
  check('没加载的轮次也有预览', previewText.includes('第 1 问') && previewText.includes('第 1 答'), previewText);
  await shot('2-preview');

  const target = rail.locator('[aria-label^="第 10 个问题"]');
  const before = await userRows.count();
  await target.click();
  const row = userRows.filter({ hasText: '第 10 问' });
  await row.first().waitFor();
  const offset = await until(async () => {
    const box = await row.first().boundingBox();
    const host = await viewport.boundingBox();
    const top = box && host ? box.y - host.y : null;
    return top !== null && top > -5 && top < 120 ? top : null;
  });
  check('点没加载的圆点会取回记录并跳到那条提问', offset !== null && await userRows.count() > before, { offset, before });
  seen = await settled((value) => /^第 10 个问题/.test(value.active || ''));
  check('跳过去之后亮的是第 10 轮', !!seen, seen || await state());
  await sleep(900);
  seen = await state();
  check('圆点重算之后仍是第 10 轮', /^第 10 个问题/.test(seen.active || ''), seen);
  await shot('3-jumped');
  await step('next', 80);
  seen = await state();
  check('取回更早的记录后总数不变', seen.end === 86 && !seen.more && /^第 86 个问题/.test(seen.last), seen);

  await api('POST', `${url}/api/sessions/${long.session_id}/messages`, { text: '第 87 问:再来一轮' });
  await userRows.filter({ hasText: '第 87 问' }).first().waitFor();
  seen = await settled((value) => value.end === 87 || value.more);
  await step('next', 87);
  seen = await settled((value) => value.end === 87 && !value.more);
  check('接着聊,圆点加一', !!seen && /^第 87 个问题：第 87 问/.test(seen.last), seen || await state());

  // 往上翻页:滚到顶再滚一下就会取更早的一页。
  const scrollUp = async () => {
    const rows = await userRows.count();
    await viewport.evaluate((el) => { el.scrollTop = 0; });
    const box = await viewport.boundingBox();
    await page.mouse.move(box.x + box.width / 2, box.y + 160);
    await page.mouse.wheel(0, -200);
    return until(async () => await userRows.count() > rows, 5000);
  };
  await open(long);
  await settled((value) => value.end === 87 && !value.more);
  check('翻页加载了更早的消息', await scrollUp() && await scrollUp());
  await sleep(900);
  await step('next', 87);
  seen = await state();
  check('翻页之后总数不变', seen.end === 87 && !seen.more, seen);

  await open(tail);
  seen = await settled((value) => value.end === 9);
  check('最后一轮很长时圆点照样出现', !!seen && seen.shown === 9 && await userRows.count() === 0, [seen || await state(), await userRows.count()]);
  check('最后一轮很长时亮的是最后一轮', /^第 9 个问题/.test(seen?.active || ''), seen);
  await shot('4-long-tail');
  await rail.locator('[aria-label^="第 2 个问题"]').click();
  await userRows.filter({ hasText: '第 2 问' }).first().waitFor();
  seen = await settled((value) => /^第 2 个问题/.test(value.active || ''));
  check('从长长的最后一轮跳回第 2 轮', !!seen, seen || await state());
  await sleep(900);
  seen = await state();
  check('跳过去之后不会被拉回末尾', /^第 2 个问题/.test(seen.active || '') && await viewport.evaluate((el) => (
    el.scrollHeight - el.clientHeight - el.scrollTop > 200)), seen);

  await page.route('**/api/sessions/*/turns*', (route) => route.fulfill({ status: 404, contentType: 'application/json', body: '{"error":"NOT_FOUND"}' }));
  await open(long);
  seen = await settled((value) => value.end > 0 && !value.more);
  const loadedOnly = seen?.end || 0;
  check('没有目录接口时退回只数已加载的', loadedOnly > 5 && loadedOnly < 30, seen);
  await scrollUp();
  await scrollUp();
  await step('next', 60);
  seen = await settled((value) => value.end > loadedOnly || value.start > 0 || value.more);
  await step('next', 60);
  seen = await state();
  check('没有目录接口时翻页后圆点跟着变多', seen.end > loadedOnly, { loadedOnly, seen });

  check('页面没有报错', pageErrors.length === 0, pageErrors);
} finally {
  await browser?.close();
  await stopDaemon(daemon);
  model.close();
  fs.closeSync(log);
  if (results.length > 0 && results.every(([, ok]) => ok)) fs.rmSync(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
  else console.log('kept for inspection: ' + root);
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed}/${results.length} passed`);
if (failed > 0) process.exitCode = 1;
