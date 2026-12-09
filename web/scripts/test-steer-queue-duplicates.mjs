// 回复中插话(Enter)的核对:同一条消息不能既出现在对话里、又留在输入框上方的队列里,
// 也不能被发两遍。真实 daemon + 假模型服务 + 无头浏览器。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-steer-queue-duplicates.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist)。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
// 前三条是用户反馈的现象出现的地方,后三条守住同一段代码管的其它行为:
//   1. 对话末尾有两条插话气泡时点其中一条的「立即发送」:服务端把两条一并提成后续回合,
//      另一条不能掉进队列(曾经:掉进暂停的队列,随后又在对话里出现一次);
//   2. 插话后切到另一个正在回复的会话再切回来,原会话还在跑同一个回合:气泡原样保留
//      (曾经:切换那一帧被当成回合结束,气泡变成排队卡片,回合结束后同一句话再发一遍);
//   3. 插话后切走,等原会话回合结束(插话已被读到)再切回来:对话里只有一条,队列为空,
//      不会重发;
//   4. 普通排队(Ctrl+Enter):回合结束后按顺序各发一次,队列清空;
//   5. 排队后点停止:队列暂停、不自动发;点「继续」后只发一次;
//   6. 插话后切走,原回合出错结束(插话被丢弃)再切回来:转回排队并暂停,不自动重发,
//      点「继续」后只发一次。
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
  results.push([name, !!ok]);
  console.log((ok ? '[pass] ' : '[FAIL] ') + name + (ok ? '' : ' :: ' + String(detail).slice(0, 500)));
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

// 假模型:最后一条用户消息里带 SLOW<秒数> 时按这个时长慢慢出字(回合保持「回复中」,
// 这期间的插话都排在服务端等着);带 FAIL<秒数> 时等这么久后回 401(不会重试,回合出错
// 结束,没读到的插话被丢弃);否则很快答完。标题等非流式请求直接回一句话。
function lastUserText(messages) {
  for (let index = messages.length - 1; index >= 0; index -= 1) {
    const message = messages[index];
    if (message?.role !== 'user') continue;
    if (typeof message.content === 'string') return message.content;
    if (Array.isArray(message.content)) return message.content.map((part) => part?.text || '').join('');
  }
  return '';
}
const model = http.createServer((req, res) => {
  if (req.method === 'GET') {
    res.writeHead(200, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({ object: 'list', data: [{ id: 'main-model', object: 'model' }] }));
    return;
  }
  let raw = '';
  req.on('data', (chunk) => { raw += chunk; });
  req.on('end', () => {
    let body = {};
    try { body = JSON.parse(raw || '{}'); } catch { /* 当成空请求 */ }
    const text = lastUserText(Array.isArray(body.messages) ? body.messages : []);
    const usage = { prompt_tokens: 10, completion_tokens: 5, total_tokens: 15 };
    if (!body.stream) {
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ id: 'x', object: 'chat.completion', model: 'main-model', usage,
        choices: [{ index: 0, finish_reason: 'stop', message: { role: 'assistant', content: 'ok' } }] }));
      return;
    }
    const fail = /FAIL(\d+)/.exec(text);
    if (fail) {
      const failTimer = setTimeout(() => {
        res.writeHead(401, { 'Content-Type': 'application/json' });
        res.end(JSON.stringify({ error: { message: 'fixture failure', type: 'authentication_error' } }));
      }, Number(fail[1]) * 1000);
      res.on('close', () => clearTimeout(failTimer));
      return;
    }
    const slow = /SLOW(\d+)/.exec(text);
    const steps = slow ? Math.max(1, Number(slow[1]) * 2) : 2;
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache' });
    const send = (payload) => res.write(`data: ${JSON.stringify(payload)}\n\n`);
    let sent = 0;
    const timer = setInterval(() => {
      sent += 1;
      send({ id: 'x', object: 'chat.completion.chunk', model: 'main-model',
        choices: [{ index: 0, delta: sent === 1 ? { role: 'assistant', content: 'part ' } : { content: `${sent} ` }, finish_reason: null }] });
      if (sent < steps) return;
      clearInterval(timer);
      send({ id: 'x', object: 'chat.completion.chunk', model: 'main-model', usage,
        choices: [{ index: 0, delta: {}, finish_reason: 'stop' }] });
      res.write('data: [DONE]\n\n');
      res.end();
    }, 500);
    // 挂在响应上:挂在请求上的话请求体一读完就触发,一个字都发不出去。
    res.on('close', () => clearInterval(timer));
  });
});

// 短的真实路径,避开目录联接与 MAX_PATH。
const tempBase = process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(process.env.TMPDIR || '/tmp');
const root = fs.mkdtempSync(path.join(tempBase, 'ace-steer-ui-'));
const pkg = path.join(root, 'package');
fs.mkdirSync(path.join(pkg, 'share/acecode'), { recursive: true });
const staged = path.join(pkg, path.basename(binary));
fs.copyFileSync(binary, staged);
if (process.platform !== 'win32') fs.chmodSync(staged, 0o755);
for (const name of ['seed', 'models_dev']) {
  fs.cpSync(path.join(repo, 'assets', name), path.join(pkg, 'share/acecode', name), { recursive: true });
}
const profile = path.join(root, 'profile');
const workspace = path.join(root, 'workspace');
fs.mkdirSync(path.join(profile, '.acecode'), { recursive: true });
fs.mkdirSync(path.join(profile, 'AppData'));
fs.mkdirSync(workspace);

const modelPort = await freePort();
await new Promise((resolve) => model.listen(modelPort, '127.0.0.1', resolve));
fs.writeFileSync(path.join(profile, '.acecode', 'config.json'), JSON.stringify({
  saved_models: [{ name: 'main', provider: 'openai', base_url: `http://127.0.0.1:${modelPort}/v1`,
    api_key: 'fixture', model: 'main-model' }],
  default_model_name: 'main',
  network: { proxy_mode: 'off' },
  // 预测消息会多发模型请求,和这里要看的事情无关。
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
  for (let i = 0; ; i += 1) {
    try { if ((await api('GET', url + '/api/health'))[0] === 200) break; } catch { /* 还没起来 */ }
    if (i > 120 || daemon.exitCode !== null) throw new Error('daemon did not start');
    await sleep(300);
  }
  const snapshot = async (sid) => (await api('GET', `${url}/api/sessions/${sid}/messages`))[1] || {};
  const idle = async (sid, timeoutMs = 90000) => {
    const deadline = Date.now() + timeoutMs;
    while (Date.now() < deadline) {
      const current = await snapshot(sid);
      if (current && current.busy === false) return current;
      await sleep(300);
    }
    return null;
  };
  const send = async (sid, text) => {
    const [status, body] = await api('POST', `${url}/api/sessions/${sid}/messages`, { text });
    if (status >= 300) throw new Error(`send failed ${status} ${JSON.stringify(body)}`);
  };
  // 记录里这句话作为用户消息出现了几次(服务端的真相:发了几遍)。
  const userCount = (current, text) => (current?.messages || [])
    .filter((message) => message.role === 'user' && String(message.content || '').includes(text)).length;
  // 空会话没有落盘记录,页面打不开它:每个会话先跑完一条很快的消息。
  const createSession = async (title) => {
    const [, created] = await api('POST', url + '/api/sessions', { permission_mode: 'yolo', model: 'main' });
    await send(created.session_id, `hello ${title}`);
    await idle(created.session_id);
    return created;
  };
  // 把工作目录登记成工作区:侧栏才会列出它的会话,后面要从侧栏点着切换。
  await api('POST', url + '/api/workspaces', { cwd: workspace });
  const first = await createSession('one');
  const second = await createSession('two');
  const sidA = first.session_id;
  const sidB = second.session_id;

  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const page = await browser.newPage({ viewport: { width: 1360, height: 900 }, locale: 'zh-CN' });
  page.setDefaultTimeout(30000);
  page.on('pageerror', (error) => pageErrors.push(error.message));
  page.on('console', (message) => {
    if (message.type() === 'error' && !message.text().startsWith('Failed to load resource')) pageErrors.push('console: ' + message.text());
  });
  await page.goto(`${url}/?open=${sidA}&workspace=${first.workspace_hash}`, { waitUntil: 'domcontentloaded' });
  const composer = page.locator('[data-slate-editor="true"]').first();
  await composer.waitFor();
  await sleep(1500);

  const bubbles = page.locator('[data-steered-message]');
  const cards = page.locator('[data-queue-card-state]');
  const sentBubble = (text) => page.locator('.ace-user-message-bubble:not(.ace-steered-message-bubble)', { hasText: text });
  const typeAndEnter = async (text) => {
    await composer.click();
    await page.keyboard.type(text);
    await page.keyboard.press('Enter');
  };
  // 等到页面认出回合在跑(有停止按钮可点 = busy 且拿到了回合号之后插话才会走 /turn/steer)。
  const waitBusy = async (sid) => {
    for (let i = 0; i < 60; i += 1) {
      const current = await snapshot(sid);
      if (current.busy && current.active_turn_id) break;
      await sleep(200);
    }
    await sleep(800);
  };
  // 一段时间内反复看队列卡片数,返回见过的最大值:卡片哪怕只闪现一下也算。
  const watchCards = async (until, timeoutMs) => {
    let peak = 0;
    const deadline = Date.now() + timeoutMs;
    while (Date.now() < deadline) {
      peak = Math.max(peak, await cards.count());
      if (await until()) break;
      await sleep(150);
    }
    return Math.max(peak, await cards.count());
  };
  // 从侧栏点过去(页面内切换会话,排队状态留在页面里);marker 是那个会话第一条消息的文字。
  const openSession = async (sid, marker) => {
    const row = page.locator(`[data-desktop-session-id="${sid}"]`).first();
    if (await row.count() === 0) {
      // 工作区分组收着时里面的会话行不渲染:先展开。
      const folder = page.locator(`[data-desktop-workspace-id="${first.workspace_hash}"]`).first();
      await folder.waitFor();
      if (await folder.getAttribute('data-desktop-workspace-expanded') !== 'true') await folder.click();
    }
    await row.click();
    await sentBubble(marker).first().waitFor();
    await sleep(1500);
  };

  // ---- 1. 两条插话 + 「立即发送」 ----------------------------------------
  await send(sidA, 'SLOW25 first long task');
  await waitBusy(sidA);
  await typeAndEnter('steer-alpha');
  await bubbles.first().waitFor();
  await typeAndEnter('steer-beta');
  await page.waitForFunction(() => document.querySelectorAll('[data-steered-message]').length === 2);
  check('two steers show as bubbles, not queue cards', await bubbles.count() === 2 && await cards.count() === 0);
  await bubbles.nth(1).locator('[data-steered-send-now]').click();
  const peakAfterSendNow = await watchCards(async () => {
    const current = await snapshot(sidA);
    return current.busy === false && userCount(current, 'steer-alpha') >= 1 && userCount(current, 'steer-beta') >= 1;
  }, 60000);
  await sleep(1500);
  let record = await idle(sidA);
  check('send-now: the other steer never lands in the queue', peakAfterSendNow === 0, `peak cards ${peakAfterSendNow}`);
  check('send-now: both messages reach the session exactly once',
    userCount(record, 'steer-alpha') === 1 && userCount(record, 'steer-beta') === 1,
    `alpha ${userCount(record, 'steer-alpha')} beta ${userCount(record, 'steer-beta')}`);
  check('send-now: both show once in the conversation and nothing is left pending',
    await sentBubble('steer-alpha').count() === 1 && await sentBubble('steer-beta').count() === 1
      && await bubbles.count() === 0 && await cards.count() === 0,
    `alpha ${await sentBubble('steer-alpha').count()} beta ${await sentBubble('steer-beta').count()} bubbles ${await bubbles.count()} cards ${await cards.count()}`);

  // ---- 2. 插话后切到另一个正在回复的会话再切回来,原回合还在跑 --------------
  await send(sidB, 'SLOW40 other session keeps working');
  await send(sidA, 'SLOW22 second long task');
  await waitBusy(sidA);
  await typeAndEnter('steer-gamma');
  await bubbles.first().waitFor();
  await openSession(sidB, 'hello two');
  await openSession(sidA, 'hello one');
  const stillRunning = (await snapshot(sidA)).busy === true;
  check('switch away and back mid-turn: the turn is still running (precondition)', stillRunning);
  check('switch away and back mid-turn: the steer stays a bubble, no queue card',
    await bubbles.count() === 1 && await cards.count() === 0,
    `bubbles ${await bubbles.count()} cards ${await cards.count()}`);
  const peakMidTurn = await watchCards(async () => (await snapshot(sidA)).busy === false, 60000);
  await sleep(2500);
  record = await idle(sidA);
  check('switch away and back mid-turn: no queue card until the turn ends', peakMidTurn === 0, `peak cards ${peakMidTurn}`);
  check('switch away and back mid-turn: the message is sent exactly once',
    userCount(record, 'steer-gamma') === 1, `count ${userCount(record, 'steer-gamma')}`);
  check('switch away and back mid-turn: shown once, nothing pending',
    await sentBubble('steer-gamma').count() === 1 && await bubbles.count() === 0 && await cards.count() === 0,
    `shown ${await sentBubble('steer-gamma').count()} bubbles ${await bubbles.count()} cards ${await cards.count()}`);

  // ---- 3. 插话后切走,原回合结束(插话已被读到)后再切回来 ------------------
  await idle(sidB);
  await send(sidB, 'SLOW40 other session works again');
  await send(sidA, 'SLOW8 third long task');
  await waitBusy(sidA);
  await typeAndEnter('steer-delta');
  await bubbles.first().waitFor();
  await openSession(sidB, 'hello two');
  record = await idle(sidA);
  check('switch back after the turn ended: the steer was read while away (precondition)',
    userCount(record, 'steer-delta') === 1 && (await snapshot(sidB)).busy === true,
    `count ${userCount(record, 'steer-delta')}`);
  await openSession(sidA, 'hello one');
  const peakAfterReturn = await watchCards(async () => false, 5000);
  record = await idle(sidA);
  check('switch back after the turn ended: no queue card appears', peakAfterReturn === 0, `peak cards ${peakAfterReturn}`);
  check('switch back after the turn ended: the message is not sent again',
    userCount(record, 'steer-delta') === 1, `count ${userCount(record, 'steer-delta')}`);
  check('switch back after the turn ended: shown once, nothing pending',
    await sentBubble('steer-delta').count() === 1 && await bubbles.count() === 0 && await cards.count() === 0,
    `shown ${await sentBubble('steer-delta').count()} bubbles ${await bubbles.count()} cards ${await cards.count()}`);

  // ---- 4. 普通排队(Ctrl+Enter):回合结束后按顺序各发一次 ----------------------
  const queueLater = async (text) => {
    await composer.click();
    await page.keyboard.type(text);
    await page.keyboard.press('Control+Enter');
  };
  const waitCards = (count) => page.waitForFunction(
    (expected) => document.querySelectorAll('[data-queue-card-state]').length === expected, count);
  const waitSent = async (sid, texts, timeoutMs = 60000) => {
    const deadline = Date.now() + timeoutMs;
    while (Date.now() < deadline) {
      const current = await snapshot(sid);
      if (current.busy === false && texts.every((text) => userCount(current, text) >= 1)) break;
      await sleep(300);
    }
    await sleep(2000);
    return idle(sid);
  };
  await idle(sidA);
  await send(sidA, 'SLOW8 fourth long task');
  await waitBusy(sidA);
  await queueLater('queued-one');
  await waitCards(1);
  await queueLater('queued-two');
  await waitCards(2);
  check('ctrl+enter while busy queues cards, not bubbles', await cards.count() === 2 && await bubbles.count() === 0);
  record = await waitSent(sidA, ['queued-one', 'queued-two']);
  const userTexts = (record?.messages || []).filter((message) => message.role === 'user').map((message) => String(message.content || ''));
  check('queued messages are sent once each, in order',
    userCount(record, 'queued-one') === 1 && userCount(record, 'queued-two') === 1
      && userTexts.findIndex((text) => text.includes('queued-one')) < userTexts.findIndex((text) => text.includes('queued-two')),
    `one ${userCount(record, 'queued-one')} two ${userCount(record, 'queued-two')}`);
  check('the queue is empty after it drains',
    await cards.count() === 0 && await bubbles.count() === 0
      && await sentBubble('queued-one').count() === 1 && await sentBubble('queued-two').count() === 1,
    `cards ${await cards.count()} one ${await sentBubble('queued-one').count()} two ${await sentBubble('queued-two').count()}`);

  // ---- 5. 排队后点停止:队列暂停,点「继续」后只发一次 ------------------------
  const banner = page.locator('[data-queue-paused]');
  await send(sidA, 'SLOW30 fifth long task');
  await waitBusy(sidA);
  await queueLater('queued-three');
  await waitCards(1);
  await page.getByTitle('停止当前任务').first().click();
  await banner.waitFor();
  await idle(sidA);
  await sleep(3000);
  record = await snapshot(sidA);
  check('stop pauses the queue: banner shown, card kept, nothing sent',
    await banner.getAttribute('data-queue-paused') === 'interrupted' && await cards.count() === 1
      && userCount(record, 'queued-three') === 0,
    `cards ${await cards.count()} sent ${userCount(record, 'queued-three')}`);
  await banner.locator('button.ace-queue-card-resume').click();
  record = await waitSent(sidA, ['queued-three']);
  check('continue sends the paused message exactly once',
    userCount(record, 'queued-three') === 1 && await cards.count() === 0 && await banner.count() === 0,
    `sent ${userCount(record, 'queued-three')} cards ${await cards.count()} banner ${await banner.count()}`);

  // ---- 6. 插话后切走,原回合出错结束(插话被丢弃)再切回来 ------------------
  await send(sidA, 'FAIL8 sixth task fails');
  await waitBusy(sidA);
  await typeAndEnter('steer-epsilon');
  await bubbles.first().waitFor();
  await openSession(sidB, 'hello two');
  record = await idle(sidA);
  check('turn failed while away: the steer was dropped unread (precondition)',
    userCount(record, 'steer-epsilon') === 0, `count ${userCount(record, 'steer-epsilon')}`);
  await openSession(sidA, 'hello one');
  const unconfirmed = page.locator('[data-queue-paused="steer_unconfirmed"]');
  const pausedOnReturn = await unconfirmed.waitFor({ timeout: 8000 }).then(() => true, () => false);
  await sleep(3500);
  record = await snapshot(sidA);
  check('turn failed while away: the steer returns to the queue paused and is not re-sent on its own',
    pausedOnReturn && await cards.count() === 1 && await bubbles.count() === 0 && userCount(record, 'steer-epsilon') === 0,
    `paused ${pausedOnReturn} cards ${await cards.count()} bubbles ${await bubbles.count()} sent ${userCount(record, 'steer-epsilon')}`);
  if (pausedOnReturn) await unconfirmed.locator('button.ace-queue-card-resume').click();
  record = await waitSent(sidA, ['steer-epsilon'], 20000);
  check('turn failed while away: continue sends it exactly once',
    userCount(record, 'steer-epsilon') === 1 && await cards.count() === 0,
    `sent ${userCount(record, 'steer-epsilon')} cards ${await cards.count()}`);

  check('no page errors', pageErrors.length === 0, pageErrors.join(' | '));
} catch (error) {
  check('script completed', false, error.stack || error);
} finally {
  if (browser) await browser.close().catch(() => {});
  daemon.kill();
  model.close();
  model.closeAllConnections?.();
  fs.closeSync(log);
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`\n${results.length - failed}/${results.length} checks passed`);
if (failed) console.log(`daemon log: ${path.join(root, 'daemon.log')}`);
else fs.rmSync(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 300 });
process.exit(failed ? 1 : 0);
