// 分叉落点的核对:真实 daemon + 假模型服务 + 无头浏览器。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-fork-position.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist);ACE_SHOTS 指定目录时中途出错会截图。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
// 每一轮 task_complete 的工具结果都是同一句回执,助手回复也可能一字不差,它们的消息 id
// 因此相同;只凭 id 分叉会落到更早的那条(以前点最后一轮的总结,得到的是第一轮的会话)。
//   1. 三轮总结 + 三轮相同的回复,不刷新页面,逐条点分叉,新会话都到被点的那一轮为止;
//   2. 刷新后(消息从记录里读回来)再逐条点一遍;
//   3. 等待时只有被点的那一行转圈;
//   4. 右键菜单的「分叉到新会话」落点相同;
//   5. 只调了工具、没说话就失败或被停止的一轮:不刷新直接点,新会话带着做过的那一步
//      (实时的工具行没有 id,以前会退到更早的位置);什么都没做就失败的,退回提问并回填;
//   6. 不拦截请求,点一次,界面切到新会话,里面没有后面几轮。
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

const results = [];
const check = (name, ok, detail = '') => {
  results.push(!!ok);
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
  return [response.status, await response.json().catch(() => null)];
}
async function until(read, timeoutMs = 20000) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const value = await read();
    if (value || Date.now() > deadline) return value;
    await sleep(100);
  }
}

// 假模型:提问里有 DONE 时用 task_complete 收尾,否则每次都回同一句话。
const contentText = (content) => (typeof content === 'string' ? content
  : Array.isArray(content) ? content.map((part) => part?.text || '').join('') : '');
let calls = 0;
const model = http.createServer((req, res) => {
  let raw = '';
  req.on('data', (chunk) => { raw += chunk; });
  req.on('end', () => {
    const body = JSON.parse(raw || '{}');
    const usage = { prompt_tokens: 10, completion_tokens: 5, total_tokens: 15 };
    if (!body.stream) {
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ id: 'x', object: 'chat.completion', model: 'main-model', usage,
        choices: [{ index: 0, finish_reason: 'stop', message: { role: 'assistant', content: 'ok' } }] }));
      return;
    }
    const prompt = contentText([...body.messages].reverse().find((message) => message.role === 'user')?.content);
    const done = prompt.match(/DONE (\d)/);
    const stepDone = body.messages.at(-1).role === 'tool';
    if (prompt.includes('FAIL') && (stepDone || !prompt.includes('STEP'))) {
      res.writeHead(400, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ error: { message: 'fixture rejects this request', type: 'invalid_request_error' } }));
      return;
    }
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache' });
    const chunk = (delta, finish = null) => res.write(`data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk',
      model: 'main-model', ...(finish ? { usage } : {}), choices: [{ index: 0, delta, finish_reason: finish }] })}\n\n`);
    if (prompt.includes('STEP')) {
      if (stepDone) return; // 不再出字,等测试点停止
      calls += 1;
      chunk({ role: 'assistant', tool_calls: [{ index: 0, id: `call-${calls}`, type: 'function',
        function: { name: 'glob', arguments: JSON.stringify({ pattern: '*.step' }) } }] });
    } else if (done) {
      calls += 1;
      chunk({ role: 'assistant', tool_calls: [{ index: 0, id: `call-${calls}`, type: 'function',
        function: { name: 'task_complete', arguments: JSON.stringify({ summary: `summary ${done[1]}` }) } }] });
    } else {
      chunk({ role: 'assistant', content: 'same reply' });
    }
    chunk({}, done || prompt.includes('STEP') ? 'tool_calls' : 'stop');
    res.end('data: [DONE]\n\n');
  });
});

// 短的真实路径,避开目录联接与 MAX_PATH。
const tempBase = process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(process.env.TMPDIR || '/tmp');
const root = fs.mkdtempSync(path.join(tempBase, 'ace-fork-ui-'));
const workspace = path.join(root, 'workspace');
fs.mkdirSync(workspace);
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
  const snapshot = async (id) => (await api('GET', `${url}/api/sessions/${id}/messages`))[1] || {};
  const prompts = ['q1 DONE 1', 'q2 DONE 2', 'q3 DONE 3', 'q4 say', 'q5 say', 'q6 say'];
  // 只看测试发出去的提问,内部的上下文记录也是 user 角色。
  const questions = async (id) => ((await snapshot(id)).messages || [])
    .map((message) => message.content).filter((content) => prompts.includes(content));

  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const page = await browser.newPage({ viewport: { width: 1280, height: 900 }, locale: 'zh-CN' });
  page.setDefaultTimeout(20000);
  page.on('pageerror', (error) => pageErrors.push(error.message));
  const composer = page.locator('[data-main-composer="true"] [data-slate-editor="true"]');
  const summaries = page.locator('[data-chat-kind="completion_summary"]');
  const replies = page.locator('[data-chat-row="true"][data-desktop-message-role="assistant"]', { hasText: 'same reply' });
  const open = async () => {
    await page.goto(`${url}/?open=${sid}&workspace=${created.workspace_hash}`, { waitUntil: 'domcontentloaded' });
    await composer.waitFor();
    await sleep(500);
  };
  for (const [index, prompt] of prompts.entries()) {
    if (index === 0) {
      // 空会话打不开,第一条用接口发;其余在页面里发,走实时推送。
      await api('POST', `${url}/api/sessions/${sid}/messages`, { text: prompt });
      await until(async () => (await snapshot(sid)).busy === false);
      await open();
    } else {
      await composer.click();
      await page.keyboard.type(prompt);
      await page.keyboard.press('Enter');
    }
    await (index < 3 ? summaries.nth(index) : replies.nth(index - 3)).waitFor();
    await until(async () => (await snapshot(sid)).busy === false);
  }
  await sleep(500);

  // 让 daemon 真的分叉,但回给页面一个失败:页面留在原会话,可以接着点下一条。
  const forks = [];
  let release = null;
  const intercept = async (route) => {
    const response = await route.fetch();
    if (release) await release.promise;
    forks.push({ request: route.request().postDataJSON(), status: response.status(), body: await response.json() });
    await route.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"held by test"}' });
  };
  const lastFork = async (count) => {
    if (!await until(() => forks.length > count, 10000)) return ['no fork request'];
    const { status, body } = forks.at(-1);
    return status === 200 ? questions(body.session_id) : [`HTTP ${status} ${JSON.stringify(body)}`];
  };
  const forkButton = (row) => row.getByRole('button', { name: '分叉到新会话' });
  const forkable = async () => { await until(async () => await page.locator('[data-fork-loading="true"]').count() === 0); };
  const clickEveryRow = async (label) => {
    for (let turn = 0; turn < prompts.length; turn += 1) {
      const row = turn < 3 ? summaries.nth(turn) : replies.nth(turn - 3);
      const count = forks.length;
      await row.hover();
      await forkButton(row).click();
      const got = await lastFork(count);
      check(`${label}:点第 ${turn + 1} 轮,新会话到第 ${turn + 1} 轮为止`,
        JSON.stringify(got) === JSON.stringify(prompts.slice(0, turn + 1)), JSON.stringify([got, forks.at(-1)?.request]));
      await forkable();
    }
  };

  // 1
  await page.route('**/api/sessions/*/fork', intercept);
  await clickEveryRow('不刷新');
  const byTurn = forks.map((fork) => fork.request.at_message_id);
  check('三轮总结的 id 相同,三条回复的 id 相同(前提)',
    new Set(byTurn.slice(0, 3)).size === 1 && new Set(byTurn.slice(3)).size === 1, JSON.stringify(byTurn));

  // 2
  await open();
  await replies.nth(2).waitFor();
  await clickEveryRow('刷新后');

  // 3
  release = {};
  release.promise = new Promise((resolve) => { release.resolve = resolve; });
  const held = forks.length;
  await summaries.nth(1).hover();
  await forkButton(summaries.nth(1)).click();
  await page.locator('.ace-msg-actions[data-fork-loading="true"]').first().waitFor();
  check('等待时只有被点的那一行转圈', await page.locator('.ace-msg-actions[data-fork-loading="true"]').count() === 1
    && await summaries.nth(1).locator('.ace-msg-actions[data-fork-loading="true"]').count() === 1,
  await page.locator('.ace-msg-actions[data-fork-loading="true"]').count());
  release.resolve();
  release = null;
  await lastFork(held);
  await forkable();

  // 4:桌面右键菜单读的是行上的 data 属性,点「分叉」后派发同一个事件。
  const beforeMenu = forks.length;
  await summaries.nth(2).evaluate((node) => {
    const row = node.closest('[data-desktop-message-id]');
    window.dispatchEvent(new CustomEvent('acecode:desktop-context-action', { detail: { action: 'fork_message', target: {
      type: 'message', messageId: row.dataset.desktopMessageId, itemId: row.dataset.desktopMessageItemId } } }));
  });
  const fromMenu = await lastFork(beforeMenu);
  check('右键菜单分叉第 3 轮的总结', JSON.stringify(fromMenu) === JSON.stringify(prompts.slice(0, 3)), JSON.stringify(fromMenu));
  await forkable();

  // 5
  const say = async (text) => { await composer.click(); await page.keyboard.type(text); await page.keyboard.press('Enter'); };
  const errors = page.locator('[data-chat-row="true"][data-chat-role="error"]');
  const records = async (id) => ((await snapshot(id)).messages || []);
  // 新会话里这一轮留下了什么:提问在不在、那一步的结果在不在。
  const kept = async (prompt) => {
    const { status, body } = forks.at(-1);
    if (status !== 200) return `HTTP ${status} ${JSON.stringify(body)}`;
    const all = await records(body.session_id);
    const at = all.findIndex((message) => message.content === prompt);
    return JSON.stringify([at >= 0, at >= 0 && all.slice(at).some((message) => message.role === 'tool'), body.restored_prompt || '']);
  };
  const forkRow = async (row) => {
    const count = forks.length;
    await row.hover();
    await forkButton(row).click();
    await lastFork(count);
    await forkable();
  };
  await say('STEP then FAIL');
  await errors.nth(0).waitFor();
  await until(async () => (await snapshot(sid)).busy === false);
  await sleep(300);
  await forkRow(errors.nth(0));
  check('做过一步后出错,不刷新点分叉:提问和那一步都在', await kept('STEP then FAIL') === '[true,true,""]', await kept('STEP then FAIL'));
  await say('STEP then stop');
  await until(async () => (await records(sid)).filter((message) => message.role === 'tool').length >= 5);
  await page.locator('[data-main-composer="true"]').getByRole('button', { name: /停止/ }).click();
  const notice = page.locator('[data-chat-kind="termination_notice"]');
  await forkButton(notice).waitFor({ state: 'attached' });
  await until(async () => (await snapshot(sid)).busy === false);
  await sleep(300);
  await forkRow(notice);
  check('做过一步后点停止,不刷新点分叉:提问和那一步都在', await kept('STEP then stop') === '[true,true,""]', await kept('STEP then stop'));
  await say('FAIL now');
  await errors.nth(1).waitFor();
  await until(async () => (await snapshot(sid)).busy === false);
  await sleep(300);
  await forkRow(errors.nth(1));
  check('什么都没做就失败:退回提问并回填', await kept('FAIL now') === '[false,false,"FAIL now"]', await kept('FAIL now'));
  prompts.push('STEP then FAIL', 'STEP then stop', 'FAIL now');

  // 6
  await page.unroute('**/api/sessions/*/fork', intercept);
  await summaries.nth(1).hover();
  await forkButton(summaries.nth(1)).click();
  const switched = await until(async () => await summaries.count() === 2 && await replies.count() === 0, 10000);
  check('界面切到新会话:有第 2 轮的总结,没有后面几轮', switched
    && await page.getByText('q2 DONE 2').count() > 0 && await page.getByText('q3 DONE 3').count() === 0,
  JSON.stringify([await summaries.count(), await replies.count()]));
  check('原会话没有变', JSON.stringify(await questions(sid)) === JSON.stringify(prompts));
  check('页面没有报错', pageErrors.length === 0, pageErrors.join('\n'));
} catch (error) {
  const failedPage = browser?.contexts()[0]?.pages()[0];
  if (process.env.ACE_SHOTS) await failedPage?.screenshot({ path: path.join(process.env.ACE_SHOTS, 'fork-position-error.png') });
  throw error;
} finally {
  await browser?.close();
  daemon.kill();
  model.close();
  await sleep(500);
  fs.closeSync(log);
  fs.rmSync(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 300 });
}
const failed = results.filter((ok) => !ok).length;
console.log(`${results.length - failed} passed, ${failed} failed`);
process.exitCode = failed ? 1 : 0;
