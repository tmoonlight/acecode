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
import { blocked, withoutAccount } from './no-account.mjs';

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

// 压缩包里每个部件的校验和与大小,用来看保存动了哪些部件。
export function zipParts(file) {
  const bytes = readBytes(file);
  let at = bytes.readUInt32LE(bytes.lastIndexOf(Buffer.from('504b0506', 'hex')) + 16);
  const parts = new Map();
  while (bytes.readUInt32LE(at) === 0x02014b50) {
    const [name, extra, comment] = [28, 30, 32].map((offset) => bytes.readUInt16LE(at + offset));
    parts.set(bytes.toString('utf8', at + 46, at + 46 + name), `${bytes.readUInt32LE(at + 16)}/${bytes.readUInt32LE(at + 24)}`);
    at += 46 + name + extra + comment;
  }
  return parts;
}
export const changedParts = (before, after) => [...new Set([...before.keys(), ...after.keys()])].filter((name) => before.get(name) !== after.get(name)).sort();

const TOKEN = 'document-fixture';
const root = fs.mkdtempSync(path.join(process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(os.tmpdir()), 'ace-documents-'));
export const workspace = path.join(root, 'workspace');
const profile = path.join(root, 'profile');
for (const dir of [workspace, path.join(profile, '.acecode'), path.join(profile, 'AppData')]) fs.mkdirSync(dir, { recursive: true });
export const word = path.join(workspace, 'report.docx');
export const book = path.join(workspace, 'book.xlsx');
fs.copyFileSync(path.join(repo, 'tests/fixtures/documents/features.docx'), word);
fs.copyFileSync(path.join(repo, 'tests/fixtures/documents/features.xlsx'), book);
// 正在存盘的那一瞬间读不了,等一下再读。
export function readBytes(file) {
  for (let left = 40; ; left -= 1) {
    try {
      return fs.readFileSync(file);
    } catch (error) {
      if (!left || !['EBUSY', 'EPERM', 'ENOENT'].includes(error.code)) throw error;
      Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 25);
    }
  }
}
export const shortHash = (file) => crypto.createHash('sha256').update(readBytes(file)).digest('hex').slice(0, 12);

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
    let latest = -1;
    let plan = [];
    messages.forEach((message, index) => {
      const text = contentText(message.content);
      const at = message.role === 'user' ? text.indexOf('CALL ') : -1;
      if (at < 0) return;
      latest = index;
      const revisionOf = (name) => text.split('\n').find((line) => line.startsWith('Source: ') && line.includes(name))?.match(/revision ([0-9a-f]+)/)?.[1] || 'missing';
      plan = JSON.parse(text.slice(at + 5).split('\n')[0].replace(/REVISION\(([^)]+)\)/g, (_, name) => revisionOf(name)));
    });
    const answered = messages.slice(latest + 1).filter((message) => message.role === 'tool').length;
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
    // 别的程序改了文件:在副本上改好再盖过去,不进这份文件的撤销历史。
    const changeElsewhere = async (file, edits) => {
      const copy = path.join(workspace, `copy-${Date.now()}${path.extname(file)}`);
      fs.copyFileSync(file, copy);
      const name = path.basename(copy);
      const [, now] = await api('GET', `/api/documents/revision?${new URLSearchParams({ cwd: workspace, path: name })}`);
      const [status, body] = await api('POST', '/api/documents/edit', { cwd: workspace, path: name, revision: now.revision, edits });
      if (status !== 200) throw new Error(JSON.stringify(body));
      fs.copyFileSync(copy, file);
      fs.rmSync(copy);
    };
    const [, created] = await api('POST', '/api/sessions', { permission_mode: 'yolo', model: 'main' });
    const sid = created.session_id || created.id;
    const idle = () => until(async () => (await api('GET', `/api/sessions/${sid}/messages`))[1]?.busy === false, 60000);

    browser = await chromium.launch({ headless: true, ...(process.env.ACE_CHROMIUM_EXECUTABLE ? { executablePath: process.env.ACE_CHROMIUM_EXECUTABLE } : { channel: 'msedge' }) });
    // ACE_USER_AGENT 写一个不含 Chrome 的,Word 预览就用 macOS 上的那种画法。ACE_SCALE=1.5 是系统缩放 150% 的屏幕。
    const page = await browser.newPage({ viewport: { width: 1600, height: 900 }, locale: 'zh-CN', userAgent: process.env.ACE_USER_AGENT, deviceScaleFactor: Number(process.env.ACE_SCALE) || 1 });
    page.setDefaultTimeout(12000);
    await withoutAccount(page);
    const errors = [];
    const outside = [];
    page.on('pageerror', (error) => errors.push(error.stack || error.message));
    page.on('request', (request) => { if (!/^(http:\/\/127\.0\.0\.1|blob:|data:)/.test(request.url())) outside.push(request.url()); });
    await page.addInitScript(() => { window.__ACECODE_DESKTOP_SHELL__ = true; });
    const shot = async (name) => { if (keep) await page.screenshot({ path: path.join(keep, `${name}.png`) }); };
    const address = `${url}/?token=${TOKEN}&open=${sid}`;
    await page.goto(address);
    const composer = page.locator('[data-main-composer="true"]');
    await composer.locator('[data-slate-editor="true"]').waitFor();

    const wordView = page.locator('[data-document-preview="word"]');
    const sheetView = page.locator('[data-document-preview="spreadsheet"]');
    const paragraph = (n) => wordView.locator(`[data-document-paragraph="${n}"]`);
    const formula = () => sheetView.locator('[data-sheet-content]').inputValue();
    const popover = page.locator('.ace-selection-action-popover');
    const float = page.locator('.ace-slide-float');
    const annotate = () => float.getByRole('button', { name: '添加批注', exact: true }).click();
    const marks = () => page.locator('.ace-document-requests .ace-selection-annotation-bubble-number').allInnerTexts();
    // 每个气泡的尖角落在哪儿(屏幕坐标),离它标的那一块有多远。
    const tips = (target = '.ace-annotation-area') => page.locator('.ace-selection-annotation-layer').evaluate((layer, selector) => {
      const areas = [...document.querySelectorAll(selector)].map((node) => node.getBoundingClientRect());
      return [...layer.querySelectorAll('.ace-selection-annotation-bubble-shape path')].map((path) => {
        const tip = path.getPointAtLength(0).matrixTransform(path.getScreenCTM());
        const away = areas.map((area) => Math.hypot(Math.max(area.left - tip.x, 0, tip.x - area.right), Math.max(area.top - tip.y, 0, tip.y - area.bottom)));
        return Math.round(Math.min(...away) * 10) / 10;
      });
    }, target);
    const open = (name) => page.locator(`button[data-desktop-file-preview][data-desktop-file-path$="${name}"]`).click();
    const request = async (text) => {
      await popover.locator('textarea').fill(text);
      await popover.locator('textarea').press('Enter');
      await popover.waitFor({ state: 'detached' });
    };
    // 用鼠标在一段里拖选某几个字。
    const selectWords = (n, words) => selectIn(paragraph(n), words);
    const selectIn = async (scope, words) => {
      await scope.evaluate((node) => node.scrollIntoView({ block: 'nearest' })); // 刚改完时整篇会换一遍
      const box = await scope.evaluate((node, text) => {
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
      if (!box) throw new Error(`no text ${words}`);
      await page.mouse.move(box.left + 1, box.y);
      await page.mouse.down();
      await page.mouse.move((box.left + box.right) / 2, box.y, { steps: 4 });
      await page.mouse.move(box.right - 0.5, box.y, { steps: 4 });
      await page.mouse.up();
    };
    // 选中一格:先点左上角那块,再用方向键走过去(行高列宽来自文件,目标也可能在眼前之外)。返回它在屏幕上的位置。
    const clickCell = async (address) => {
      const grid = await sheetView.locator('.x-spreadsheet-overlayer').boundingBox();
      await page.mouse.click(grid.x + 20, grid.y + 12);
      if ((await sheetView.locator('[data-sheet-address]').innerText()).includes(':')) { // 原来选着几格:先收成一格
        await page.keyboard.press('ArrowDown');
        await sleep(100);
      }
      const place = async () => {
        const [, letter, row] = (await sheetView.locator('[data-sheet-address]').innerText()).match(/^([A-Z])(\d+)/);
        return [letter.charCodeAt(0) - 65, Number(row)];
      };
      const target = [address.charCodeAt(0) - 65, Number(address.slice(1))];
      for (let guard = 0; guard < 80; guard += 1) {
        const now = await place();
        if (now[0] === target[0] && now[1] === target[1]) {
          const box = await sheetView.locator('.x-spreadsheet-selector-area:visible').first().boundingBox();
          return [box.x + box.width / 2, box.y + box.height / 2];
        }
        if (now[1] !== target[1]) await page.keyboard.press(now[1] < target[1] ? 'ArrowDown' : 'ArrowUp');
        else await page.keyboard.press(now[0] < target[0] ? 'ArrowRight' : 'ArrowLeft');
      }
      throw new Error(`cell ${address} not reached`);
    };

    await page.locator('button[aria-label^="展开整个右侧面板"]').first().click();
    await page.getByRole('button', { name: /^文件/ }).first().click();
    await test({ page, address, api, idle, shot, changeElsewhere, composer, wordView, sheetView, formula, paragraph, popover, float, annotate, marks, tips, open, request, selectWords, selectIn, clickCell });
    check('no page errors', errors.length === 0, errors);
    check('the signed-in account is left alone', blocked.count > 0);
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
    if (keep) for (const file of [word, book]) fs.copyFileSync(file, path.join(keep, path.basename(file))); // 用真 Office 打开核对
    fs.rmSync(root, { recursive: true, force: true, maxRetries: 8, retryDelay: 300 });
  }
  process.exitCode = failed ? 1 : 0;
}
