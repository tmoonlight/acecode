// 「我现在打开的是什么」的端到端核对:真实 daemon(隔离的用户目录)+ 假模型服务 + 完整的 ACECode 页面。
// 不在 pnpm test 里。先构建前端,再在 web 目录运行:
//   ACE_DAEMON_BINARY=<acecode(.exe)> ACE_PLAYWRIGHT_MODULE=<playwright/index.mjs> [ACE_CHROMIUM_EXECUTABLE=…] \
//     [ACE_WEB_DIST=<前端构建目录>] node scripts/test-detail-panel-context.mjs [--keep=<目录>]
// 假模型的做法:用户消息以 ASK 开头时先调 detail_panel_read,拿到结果后按结果作答
// (没有页签 / 面板收着 / 当前页签的类型和路径),相当于一个只会照工具结果回答的 AI。
//   1. 没开任何页签:不加提示行,回答「没有打开任何页签」;
//   2. 打开文件:提示行写相对路径,回答文件;同一页签再问一次不再加提示行;用户气泡只有自己打的字;
//   3. 打开幻灯片、新建终端、切回文件页签:每次都答对;终端标题不进提示行;
//   4. 面板拉出成独立窗口:提示行写明在独立窗口,回答仍对;
//   5. 收起面板:提示行说没有看得到的页签;关掉全部页签:回答「没有打开任何页签」。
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
if (!binary) throw new Error('ACE_DAEMON_BINARY is required');
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const keep = process.argv.find((arg) => arg.startsWith('--keep='))?.slice(7) || '';
const dist = path.resolve(process.env.ACE_WEB_DIST || path.join(web, 'dist'));
if (keep) fs.mkdirSync(keep, { recursive: true });

let failed = 0;
const check = (name, ok, detail = '') => {
  console.log(`[${ok ? 'pass' : 'FAIL'}] ${name}${ok ? '' : ` :: ${JSON.stringify(detail).slice(0, 900)}`}`);
  if (!ok) failed += 1;
};
const sleep = (ms) => new Promise((resolve) => { setTimeout(resolve, ms); });
const freePort = () => new Promise((resolve) => {
  const server = net.createServer();
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => resolve(port)); });
});
async function until(read, timeoutMs = 20000) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const value = await read();
    if (value || Date.now() > deadline) return value;
    await sleep(100);
  }
}

const TOKEN = 'detail-panel-fixture';
const root = fs.mkdtempSync(path.join(process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(os.tmpdir()), 'ace-detail-panel-'));
const workspace = path.join(root, 'workspace');
const profile = path.join(root, 'profile');
for (const dir of [path.join(workspace, 'docs'), path.join(profile, '.acecode'), path.join(profile, 'AppData')]) fs.mkdirSync(dir, { recursive: true });
fs.writeFileSync(path.join(workspace, 'docs', 'plan.md'), '# 计划\n\n第一步\n第二步\n');
fs.copyFileSync(path.join(repo, 'tests/fixtures/slides/features.pptx'), path.join(workspace, 'deck.pptx'));

// 假模型。每个 ASK 记下模型收到的那条用户消息正文和工具结果,回答写成 REPLY <n>: …。
const asks = [];
const toolSizes = [];
const contentText = (content) => (typeof content === 'string' ? content
  : Array.isArray(content) ? content.map((part) => part?.text || '').join('') : '');
function answer(result) {
  if (result.panel === 'unknown') return '不知道面板状态';
  if (!Array.isArray(result.tabs) || result.tabs.length === 0) return '没有打开任何页签';
  if (/hidden/.test(result.note || '')) return '面板收着,看不到页签';
  const details = result.details || {};
  return `${details.kind} ${details.path || details.title || details.page_id || ''}`.trim();
}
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
    const tool = (body.tools || []).find((item) => item.function?.name === 'detail_panel_read');
    if (tool) toolSizes.push(JSON.stringify(tool).length);
    const messages = body.messages || [];
    const lastUser = messages.map((message, index) => [message, index]).filter(([message]) => message.role === 'user').at(-1);
    const text = lastUser ? contentText(lastUser[0].content) : '';
    const after = lastUser ? messages.slice(lastUser[1] + 1) : [];
    const result = after.find((message) => message.role === 'tool');
    res.writeHead(200, { 'Content-Type': 'text/event-stream' });
    const chunk = (delta, finish = null) => res.write(`data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk',
      model: 'main-model', ...(finish ? { usage } : {}), choices: [{ index: 0, delta, finish_reason: finish }] })}\n\n`);
    if (text.startsWith('ASK') && !result) {
      chunk({ role: 'assistant', tool_calls: [{ index: 0, id: `call-${asks.length}`, type: 'function',
        function: { name: 'detail_panel_read', arguments: '{}' } }] });
      chunk({}, 'tool_calls');
    } else if (text.startsWith('ASK')) {
      let parsed = {};
      try { parsed = JSON.parse(contentText(result.content)); } catch { /* 留空 */ }
      asks.push({ text, result: parsed });
      chunk({ role: 'assistant', content: `REPLY ${asks.length}: ${answer(parsed)}` });
      chunk({}, 'stop');
    } else {
      chunk({ role: 'assistant', content: 'ok' });
      chunk({}, 'stop');
    }
    res.end('data: [DONE]\n\n');
  });
});
const modelPort = await freePort();
await new Promise((resolve) => { model.listen(modelPort, '127.0.0.1', resolve); });
fs.writeFileSync(path.join(profile, '.acecode/config.json'), JSON.stringify({
  saved_models: [{ name: 'main', provider: 'openai', base_url: `http://127.0.0.1:${modelPort}/v1`, api_key: 'fixture', model: 'main-model' }],
  default_model_name: 'main', network: { proxy_mode: 'off' }, web_ui: { follow_up_prompts: false, home_intent_prompts: false },
}));
const port = await freePort();
const url = `http://127.0.0.1:${port}`;
const log = fs.openSync(path.join(root, 'daemon.log'), 'w');
const daemon = spawn(binary, ['daemon', '--foreground', `--port=${port}`, `--token=${TOKEN}`, `--cwd=${workspace}`,
  `--run-dir=${path.join(root, 'run')}`, `--static-dir=${dist}`], {
  cwd: workspace,
  stdio: ['ignore', log, log],
  env: { ...process.env, HOME: profile, USERPROFILE: profile, APPDATA: path.join(profile, 'AppData'),
    LOCALAPPDATA: path.join(profile, 'AppData'), NO_PROXY: '127.0.0.1', HTTP_PROXY: '', HTTPS_PROXY: '', ALL_PROXY: '',
    ACECODE_MODELS_DEV_DIR: path.join(repo, 'assets/models_dev') },
});

let browser;
try {
  if (!await until(() => fetch(`${url}/api/health`).then((r) => r.ok, () => false), 40000)) throw new Error('daemon did not start');
  const headers = { 'X-ACECode-Token': TOKEN, 'Content-Type': 'application/json' };
  const api = async (method, route, body) => {
    const response = await fetch(url + route, { method, headers, body: body ? JSON.stringify(body) : undefined });
    return [response.status, await response.json().catch(() => null)];
  };
  const [, created] = await api('POST', '/api/sessions', { permission_mode: 'default', model: 'main' });
  const sid = created.session_id || created.id;

  browser = await chromium.launch({ headless: true, ...(process.env.ACE_CHROMIUM_EXECUTABLE ? { executablePath: process.env.ACE_CHROMIUM_EXECUTABLE } : { channel: 'msedge' }) });
  const context = await browser.newContext({ viewport: { width: 1600, height: 900 }, locale: 'zh-CN' });
  context.setDefaultTimeout(20000);
  const errors = [];
  context.on('page', (opened) => opened.on('pageerror', (error) => errors.push(error.stack || error.message)));
  const page = await context.newPage();
  const shot = async (name, target = page) => { if (keep) await target.screenshot({ path: path.join(keep, `${name}.png`) }); };
  await page.goto(`${url}/?token=${TOKEN}&open=${sid}`);
  const composer = page.locator('[data-main-composer="true"] [data-slate-editor="true"]');
  await composer.waitFor();

  // 在输入框里打字发送,等假模型的回答出现在对话里。
  const ask = async (label) => {
    const before = asks.length;
    await composer.click();
    await page.keyboard.insertText(`ASK ${label}`);
    await page.keyboard.press('Enter');
    await until(() => asks.length > before, 30000);
    const reply = `REPLY ${asks.length}:`;
    await page.getByText(reply).first().waitFor();
    const item = asks.at(-1);
    return { ...item, reply: (await page.getByText(reply).first().innerText()).slice(reply.length).trim() };
  };
  const hasLine = (text) => text.includes('[Detail panel:');

  // 1
  let turn = await ask('我现在打开的是什么');
  check('no tabs: the reply says nothing is open', turn.reply === '没有打开任何页签', turn);
  check('no tabs: no note is added to the message', !hasLine(turn.text), turn.text);

  // 2
  await page.locator('button[aria-label^="展开整个右侧面板"]').first().click();
  await page.getByRole('button', { name: /^文件/ }).first().click();
  await page.locator('[data-desktop-file-path="docs"]').first().click();
  await page.locator('[data-desktop-file-path="docs/plan.md"]').first().click();
  await page.locator('[data-desktop-preview-path="docs/plan.md"]').first().waitFor();
  turn = await ask('现在呢');
  check('file: the note names the file by its relative path', turn.text.includes('file "docs/plan.md"'), turn.text);
  check('file: the reply names the file', turn.reply.startsWith('file ') && turn.reply.endsWith('docs/plan.md'), turn);
  check('file: the tool gives size and lines, not content', turn.result.details?.lines === 4 && !JSON.stringify(turn.result).includes('第一步'), turn.result);
  const bubbles = await page.locator('body').innerText();
  check('the note never shows in the chat', !bubbles.includes('[Detail panel:') && bubbles.includes('ASK 现在呢'));
  await shot('2-file');
  turn = await ask('再看一次');
  check('same tab again: no second note', !hasLine(turn.text), turn.text);
  check('same tab again: the reply is still right', turn.reply.endsWith('docs/plan.md'), turn);

  // 3
  await page.locator('[data-desktop-file-path="deck.pptx"]').first().click();
  await page.locator('[data-desktop-preview-path="deck.pptx"]').first().waitFor();
  turn = await ask('换成幻灯片了');
  check('slides: the note says slide deck', turn.text.includes('slide deck "deck.pptx"'), turn.text);
  check('slides: the reply says slide deck', turn.reply.startsWith('slide deck ') && turn.reply.endsWith('deck.pptx'), turn);
  check('slides: the tool points at pptx_read', turn.result.details?.read_with === 'pptx_read', turn.result);
  await shot('3-slides');

  await page.locator('button[aria-label="新标签页"]').first().click();
  await page.getByRole('button', { name: /^终端/ }).first().click();
  await page.locator('.xterm').first().waitFor({ timeout: 30000 });
  turn = await ask('终端呢');
  check('terminal: the note says terminal and leaves the title out', /terminal "[^"]+"/.test(turn.text) && !/pwsh|cmd\.exe|bash/i.test(turn.text.split('[Detail panel:')[1] || ''), turn.text);
  check('terminal: the reply says terminal', turn.reply.startsWith('terminal'), turn);
  await shot('3-terminal');

  await page.locator('[data-desktop-preview-tab-path="deck.pptx"]').first().click();
  turn = await ask('切回来了');
  check('switching back: the reply follows the tab', turn.reply.startsWith('slide deck '), turn);

  // 4
  const [panel] = await Promise.all([
    context.waitForEvent('page'),
    page.locator('[data-panel-window-action="pop-out"]:visible').first().click(),
  ]);
  await panel.locator('.ace-preview-details-panel').waitFor();
  await page.waitForFunction(() => !document.querySelector('.ace-preview-details-panel'));
  turn = await ask('拉出去之后呢');
  check('separate window: the note says so', turn.text.includes('separate window'), turn.text);
  check('separate window: the reply is still the active tab', turn.reply.startsWith('slide deck '), turn);
  await shot('4-window-main');
  await shot('4-window-panel', panel);
  await Promise.all([
    panel.waitForEvent('close'),
    panel.locator('[data-panel-window-action="dock"]:visible').first().click().catch(() => {}),
  ]);
  await page.locator('.ace-preview-details-panel').waitFor();

  // 5
  await page.getByRole('button', { name: '隐藏详情面板' }).first().click();
  await page.waitForFunction(() => !document.querySelector('.ace-preview-details-panel'));
  turn = await ask('收起来以后');
  check('hidden panel: the note says no tab is visible', turn.text.includes('no tab was visible'), turn.text);
  check('hidden panel: the reply says the panel is hidden', turn.reply.startsWith('面板收着'), turn);

  await page.locator('button[aria-label^="展开整个右侧面板"]').first().click();
  await page.locator('.ace-preview-details-panel').waitFor();
  for (let i = 0; i < 6; i += 1) {
    const tabs = page.locator('.ace-preview-details-tab');
    if (await tabs.count() === 0) break;
    await tabs.first().click({ button: 'middle' });
    await page.waitForTimeout(300);
  }
  turn = await ask('全关了');
  check('all tabs closed: the reply says nothing is open', turn.reply === '没有打开任何页签', turn);
  await shot('5-closed');

  const lines = asks.map((item) => item.text.split('[Detail panel:')[1]).filter(Boolean).map((line) => `[Detail panel:${line}`);
  console.log(`[measure] notes added in ${lines.length} of ${asks.length} messages, ${Math.max(...lines.map((line) => line.length))} bytes at most; tool definition ${toolSizes[0]} bytes`);
  check('no page errors', errors.length === 0, errors);
} catch (error) {
  failed += 1;
  console.error(error);
  const pages = browser?.contexts()[0]?.pages() || [];
  if (keep) await pages[0]?.screenshot({ path: path.join(keep, 'failure.png') }).catch(() => {});
} finally {
  await browser?.close();
  daemon.kill();
  model.close();
  model.closeAllConnections?.();
  await sleep(800);
  fs.closeSync(log);
  if (failed && keep) fs.copyFileSync(path.join(root, 'daemon.log'), path.join(keep, 'daemon.log'));
  fs.rmSync(root, { recursive: true, force: true, maxRetries: 8, retryDelay: 300 });
}
process.exitCode = failed ? 1 : 0;
