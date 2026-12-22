// Word / Excel 浏览器脚本的公用部分:真实 daemon(桌面版托管、隔离的用户目录)+ 假模型服务 + 完整的 ACECode 页面。
// 用法见 test-document-preview.mjs。工作区里放好 report.docx 和 book.xlsx,都是 tests/fixtures/documents 里的样例。
import { spawn } from 'node:child_process';
import crypto from 'node:crypto';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

export const web = fileURLToPath(new URL('../', import.meta.url));
export const repo = path.resolve(web, '..');
const binary = process.env.ACE_DAEMON_BINARY;
if (!binary) throw new Error('ACE_DAEMON_BINARY is required');
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const keep = process.argv.find((arg) => arg.startsWith('--keep='))?.slice(7) || '';
const dist = path.resolve(process.env.ACE_WEB_DIST || path.join(web, 'dist'));
if (keep) fs.mkdirSync(keep, { recursive: true });

let failed = 0;
export const check = (name, ok, detail = '') => {
  console.log(`[${ok ? 'pass' : 'FAIL'}] ${name}${ok ? '' : ` :: ${JSON.stringify(detail).slice(0, 900)}`}`);
  if (!ok) failed += 1;
};
export const sleep = (ms) => new Promise((resolve) => { setTimeout(resolve, ms); });
const freePort = () => new Promise((resolve) => {
  const server = net.createServer();
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => resolve(port)); });
});
export async function until(read, timeoutMs = 12000) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const value = await read();
    if (value || Date.now() > deadline) return value;
    await sleep(100);
  }
}

const TOKEN = 'document-fixture';
const root = fs.mkdtempSync(path.join(process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(os.tmpdir()), 'ace-documents-'));
export const workspace = path.join(root, 'workspace');
const profile = path.join(root, 'profile');
for (const dir of [workspace, path.join(profile, '.acecode'), path.join(profile, 'AppData')]) fs.mkdirSync(dir, { recursive: true });
export const word = path.join(workspace, 'report.docx');
export const book = path.join(workspace, 'book.xlsx');
fs.copyFileSync(path.join(repo, 'tests/fixtures/documents/features.docx'), word);
fs.copyFileSync(path.join(repo, 'tests/fixtures/documents/features.xlsx'), book);
export const shortHash = (file) => crypto.createHash('sha256').update(fs.readFileSync(file)).digest('hex').slice(0, 12);

// 假模型:用户消息里 CALL 后面的 JSON 是要依次调用的工具;调完回一句话。REVISION(<文件>) 换成那条消息里引用带来的版本号。
export const requests = [];
export const contentText = (content) => (typeof content === 'string' ? content
  : Array.isArray(content) ? content.map((part) => part?.text || '').join('') : '');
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
    requests.push(body);
    const messages = body.messages || [];
    let asked = -1;
    let plan = [];
    messages.forEach((message, index) => {
      const text = contentText(message.content);
      const at = message.role === 'user' ? text.indexOf('CALL ') : -1;
      if (at < 0) return;
      asked = index;
      const revisionOf = (name) => text.split('\n').find((line) => line.startsWith('Source: ') && line.includes(name))?.match(/revision ([0-9a-f]+)/)?.[1] || 'missing';
      plan = JSON.parse(text.slice(at + 5).split('\n')[0].replace(/REVISION\(([^)]+)\)/g, (_, name) => revisionOf(name)));
    });
    const answered = messages.slice(asked + 1).filter((message) => message.role === 'tool').length;
    res.writeHead(200, { 'Content-Type': 'text/event-stream' });
    const chunk = (delta, finish = null) => res.write(`data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk',
      model: 'main-model', ...(finish ? { usage } : {}), choices: [{ index: 0, delta, finish_reason: finish }] })}\n\n`);
    const call = plan[answered];
    if (call) {
      chunk({ role: 'assistant', tool_calls: [{ index: 0, id: `call-${requests.length}`, type: 'function',
        function: { name: call[0], arguments: JSON.stringify(call[1]) } }] });
    } else {
      chunk({ role: 'assistant', content: `finished ${requests.length}` });
    }
    chunk({}, call ? 'tool_calls' : 'stop');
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
  `--run-dir=${path.join(root, 'run')}`, '--supervised', `--guid=${TOKEN}`, '--desktop-managed', '--desktop-protocol=1',
  `--desktop-owner-pid=${process.pid}`, `--desktop-owner-instance=${TOKEN}`, `--static-dir=${dist}`], {
  cwd: workspace,
  stdio: ['ignore', log, log],
  env: { ...process.env, HOME: profile, USERPROFILE: profile, APPDATA: path.join(profile, 'AppData'),
    LOCALAPPDATA: path.join(profile, 'AppData'), NO_PROXY: '127.0.0.1', HTTP_PROXY: '', HTTPS_PROXY: '', ALL_PROXY: '',
    ACECODE_MODELS_DEV_DIR: path.join(repo, 'assets/models_dev') },
});

// 起好环境后跑 test;结束后检查页面报错和外部请求,再收拾干净。
export async function runDocumentTest(test) {
  let browser;
  try {
    if (!await until(() => fetch(`${url}/api/health`).then((r) => r.ok, () => false), 40000)) throw new Error('daemon did not start');
    const headers = { 'X-ACECode-Token': TOKEN, 'Content-Type': 'application/json' };
    const api = async (method, route, body) => {
      const response = await fetch(url + route, { method, headers, body: body ? JSON.stringify(body) : undefined });
      return [response.status, await response.json().catch(() => null)];
    };
    const [, created] = await api('POST', '/api/sessions', { permission_mode: 'yolo', model: 'main' });
    const sid = created.session_id || created.id;
    const idle = () => until(async () => (await api('GET', `/api/sessions/${sid}/messages`))[1]?.busy === false, 60000);

    browser = await chromium.launch({ headless: true, ...(process.env.ACE_CHROMIUM_EXECUTABLE ? { executablePath: process.env.ACE_CHROMIUM_EXECUTABLE } : { channel: 'msedge' }) });
    const page = await browser.newPage({ viewport: { width: 1600, height: 900 }, locale: 'zh-CN' });
    page.setDefaultTimeout(12000);
    const errors = [];
    const outside = [];
    page.on('pageerror', (error) => errors.push(error.stack || error.message));
    page.on('request', (request) => { if (!/^(http:\/\/127\.0\.0\.1|blob:|data:)/.test(request.url())) outside.push(request.url()); });
    await page.addInitScript(() => { window.__ACECODE_DESKTOP_SHELL__ = true; });
    const shot = async (name) => { if (keep) await page.screenshot({ path: path.join(keep, `${name}.png`) }); };
    await page.goto(`${url}/?token=${TOKEN}&open=${sid}`);
    const composer = page.locator('[data-main-composer="true"]');
    await composer.locator('[data-slate-editor="true"]').waitFor();

    const wordView = page.locator('[data-document-preview="word"]');
    const sheetView = page.locator('[data-document-preview="spreadsheet"]');
    const paragraph = (n) => wordView.locator(`[data-document-paragraph="${n}"]`);
    const popover = page.locator('.ace-selection-action-popover');
    const marks = () => page.locator('.ace-document-requests .ace-selection-annotation-bubble-number').allInnerTexts();
    const open = (name) => page.locator(`button[data-desktop-file-preview][data-desktop-file-path$="${name}"]`).click();
    const request = async (text) => {
      await popover.locator('textarea').fill(text);
      await popover.locator('textarea').press('Enter');
      await popover.waitFor({ state: 'detached' });
    };
    // 用鼠标在一段里拖选某几个字。
    const selectWords = async (n, words) => {
      await paragraph(n).scrollIntoViewIfNeeded();
      const box = await paragraph(n).evaluate((node, text) => {
        const walker = document.createTreeWalker(node, NodeFilter.SHOW_TEXT);
        for (let current = walker.nextNode(); current; current = walker.nextNode()) {
          const at = current.data.indexOf(text);
          if (at < 0) continue;
          const range = document.createRange();
          range.setStart(current, at);
          range.setEnd(current, at + text.length);
          const rect = range.getBoundingClientRect();
          return { left: rect.left, right: rect.right, y: rect.top + rect.height / 2 };
        }
        return null;
      }, words);
      if (!box) throw new Error(`no text ${words} in paragraph ${n}`);
      await page.mouse.move(box.left + 1, box.y);
      await page.mouse.down();
      await page.mouse.move((box.left + box.right) / 2, box.y, { steps: 4 });
      await page.mouse.move(box.right - 0.5, box.y, { steps: 4 });
      await page.mouse.up();
    };
    const cellPoint = (address) => sheetView.evaluate((node, name) => {
      const [, letters, row] = name.match(/^([A-Z]+)(\d+)$/);
      const grid = node.querySelector('.x-spreadsheet-overlayer').getBoundingClientRect();
      const hooks = node.querySelector('canvas');
      return { grid: [grid.left, grid.top], column: letters.charCodeAt(0) - 65, row: Number(row) - 1, scale: grid.width / node.querySelector('.x-spreadsheet-overlayer').offsetWidth, canvas: !!hooks };
    }, address);
    // 逐格点过去,直到地址栏显示要的那一格;列宽来自文件,这里不去算。
    const clickCell = async (address) => {
      const { grid, column, row, scale } = await cellPoint(address);
      let x = grid[0] + 70 * scale;
      for (let guard = 0; guard < 60; guard += 1) {
        await page.mouse.click(x, grid[1] + (28 + row * 25) * scale);
        const shown = await sheetView.locator('[data-sheet-address]').innerText();
        const [first] = shown.split(':');
        if (first === address) return [x, grid[1] + (28 + row * 25) * scale];
        x += (first.charCodeAt(0) - 65 < column ? 30 : -30) * scale;
      }
      throw new Error(`cell ${address} not reached`);
    };

    await page.locator('button[aria-label^="展开整个右侧面板"]').first().click();
    await page.getByRole('button', { name: /^文件/ }).first().click();
    await test({ page, api, idle, shot, composer, wordView, sheetView, paragraph, popover, marks, open, request, selectWords, clickCell });
    check('no page errors', errors.length === 0, errors);
    check('no requests leave this machine', outside.length === 0, outside);
  } catch (error) {
    failed += 1;
    console.error(error);
    const page = browser?.contexts()[0]?.pages()[0];
    if (keep) await page?.screenshot({ path: path.join(keep, 'failure.png') }).catch(() => {});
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
}
