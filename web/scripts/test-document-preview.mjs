// Word 和 Excel 预览的端到端核对:真实 daemon(桌面版托管、隔离的用户目录)+ 假模型服务 + 完整的 ACECode 页面。
// 不在 pnpm test 里。先 `pnpm build`,再在 web 目录运行:
//   ACE_DAEMON_BINARY=<acecode(.exe)> ACE_PLAYWRIGHT_MODULE=<playwright/index.mjs> [ACE_CHROMIUM_EXECUTABLE=…] \
//     node scripts/test-document-preview.mjs [--keep=<目录>]
// --keep 留下截图。
//   1. Word:选中文字能向 AI 提要求,引用标着段落编号,预览里显示编号;同一段里两处要求分开;
//   2. Excel:点格子看到地址和公式,拖选几格、点按钮、右键都能提要求;
//   3. 一起发送后模型拿到位置和版本号,按它直接改得动;改完两个预览自己换成新内容,编号收起,看到的位置不变;
//   4. 别的程序改了文件:预览跟着变;写到一半的文件不会把预览弄坏;正在写要求时先不换;
//   5. 切到别的文件再回来,停在原来的工作表和滚动位置;删掉的文件、设了密码的文件说明原因。
import { spawn } from 'node:child_process';
import crypto from 'node:crypto';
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
async function until(read, timeoutMs = 12000) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const value = await read();
    if (value || Date.now() > deadline) return value;
    await sleep(100);
  }
}

const TOKEN = 'document-preview-fixture';
const root = fs.mkdtempSync(path.join(process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(os.tmpdir()), 'ace-documents-'));
const workspace = path.join(root, 'workspace');
const profile = path.join(root, 'profile');
for (const dir of [workspace, path.join(profile, '.acecode'), path.join(profile, 'AppData')]) fs.mkdirSync(dir, { recursive: true });
const word = path.join(workspace, 'report.docx');
const book = path.join(workspace, 'book.xlsx');
fs.copyFileSync(path.join(repo, 'tests/fixtures/documents/features.docx'), word);
fs.copyFileSync(path.join(repo, 'tests/fixtures/documents/features.xlsx'), book);
fs.writeFileSync(path.join(workspace, 'locked.docx'), Buffer.concat([Buffer.from('d0cf11e0a1b11ae1', 'hex'), Buffer.alloc(600)]));
const shortHash = (file) => crypto.createHash('sha256').update(fs.readFileSync(file)).digest('hex').slice(0, 12);

// 假模型:用户消息里 CALL 后面的 JSON 是要依次调用的工具;调完回一句话。REVISION(<文件>) 换成那条消息里引用带来的版本号。
const requests = [];
const contentText = (content) => (typeof content === 'string' ? content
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

  // 1
  await page.locator('button[aria-label^="展开整个右侧面板"]').first().click();
  await page.getByRole('button', { name: /^文件/ }).first().click();
  await open('report.docx');
  await paragraph(5).waitFor({ timeout: 30000 });
  await page.waitForTimeout(500);
  check('every paragraph is numbered as docx_read numbers it',
    (await paragraph(5).innerText()).includes('1200') && (await paragraph(4).innerText()).includes('一、经营情况'));
  await shot('1-word');
  await selectWords(5, '1200 万元');
  await popover.waitFor();
  const buttons = await popover.locator('button').allInnerTexts();
  check('selected text offers a request to the AI', buttons.map((text) => text.trim()).join('|').startsWith('引用到聊天|向 AI 提要求'), buttons);
  await shot('1-actions');
  await popover.getByText('向 AI 提要求').click();
  await request('改成 1300 万元');
  await selectWords(5, '本季度');
  await popover.getByText('向 AI 提要求').click();
  await request('写明是第四季度');
  check('two requests in one paragraph are numbered separately', (await marks()).join() === '1,2', await marks());
  check('the quote names the paragraph', await composer.getByText('report.docx 第 5 段').count() === 2, await composer.innerText());
  await shot('1-requests');

  // 右键菜单
  await selectWords(7, '华东区');
  await popover.waitFor();
  const at = await page.evaluate(() => { const r = getSelection().getRangeAt(0).getBoundingClientRect(); return [r.left + r.width / 2, r.top + r.height / 2]; });
  await page.mouse.click(...at, { button: 'right' });
  await page.getByRole('menuitem', { name: '向 AI 提要求' }).click();
  await popover.locator('textarea').press('Escape');
  await popover.waitFor({ state: 'detached' });

  // 2
  await open('book.xlsx');
  await sheetView.locator('.x-spreadsheet-overlayer').waitFor({ timeout: 30000 });
  await sheetView.locator('[data-sheet-address]').waitFor();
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
  await clickCell('D2');
  check('the bar shows the formula of the selected cell', (await sheetView.locator('[data-sheet-content]').innerText()).startsWith('='), await sheetView.locator('[data-sheet-content]').innerText());
  check('one selected cell does not cover its neighbours with buttons', await popover.count() === 0);
  await sheetView.getByRole('button', { name: '向 AI 提要求' }).click();
  await request('金额保留两位小数');
  const from = await clickCell('A2');
  const to = await clickCell('B3');
  await page.mouse.move(...from);
  await page.mouse.down();
  await page.mouse.move(...to, { steps: 6 });
  await page.mouse.up();
  await popover.waitFor();
  await shot('2-range');
  await popover.getByText('向 AI 提要求').click();
  await request('数量改成 99');
  check('cells carry their own numbers', (await marks()).join() === '1,2', await marks());
  check('the quote names sheet and cells', await composer.getByText('book.xlsx 销售!A2:B3').count() === 1, await composer.innerText());
  await shot('2-sheet');
  const right = await clickCell('B4');
  await page.mouse.click(...right, { button: 'right' });
  await page.getByRole('menuitem', { name: '向 AI 提要求' }).waitFor();
  check('the cell menu offers the same actions', await sheetView.locator('[data-sheet-address]').innerText() === 'B4'
    && await page.getByRole('menuitem', { name: '引用到聊天' }).count() === 1);
  await page.keyboard.press('Escape');

  // 3
  const revisions = [shortHash(word), shortHash(book)];
  const plan = [
    ['docx_edit', { file_path: 'report.docx', revision: 'REVISION(report.docx)', edits: [
      { action: 'replace_text', paragraph: 5, find: '1200', replace: '1300' }, { action: 'replace_text', paragraph: 5, find: '本季度', replace: '第四季度' }] }],
    ['xlsx_edit', { file_path: 'book.xlsx', revision: 'REVISION(book.xlsx)', edits: [{ action: 'set_cells', sheet: '销售', cell: 'B2', values: [[99]] }] }],
  ];
  await composer.locator('[data-slate-editor="true"]').click();
  await page.keyboard.insertText(`按批注改 CALL ${JSON.stringify(plan)}`);
  await page.keyboard.press('Enter');
  await until(() => requests.length > 0);
  await idle();
  const prompt = contentText(requests[0].messages.filter((message) => message.role === 'user').at(-1).content);
  check('the model gets places and versions', prompt.includes(`report.docx (paragraph 5, revision ${revisions[0]})`)
    && prompt.includes(`book.xlsx (销售!A2:B3, revision ${revisions[1]})`), prompt);
  check('the model gets what was selected and what was asked', ['1200 万元', '改成 1300 万元', '写明是第四季度', 'D2: =', 'A2: 华东 | B2: 12', '数量改成 99'].every((text) => prompt.includes(text)), prompt);
  const results = requests.at(-1).messages.filter((message) => message.role === 'tool').map((message) => contentText(message.content));
  check('both files are changed without reading them first', shortHash(word) !== revisions[0] && shortHash(book) !== revisions[1], results);
  check('the open sheet shows the new value', await until(async () => {
    await clickCell('B2');
    return await sheetView.locator('[data-sheet-content]').innerText() === '99';
  }), await sheetView.locator('[data-sheet-content]').innerText());
  await clickCell('B8');
  check('a formula waiting to be recalculated is still there', await sheetView.locator('[data-sheet-content]').innerText() === '=SUM(B2:B5)',
    await sheetView.locator('[data-sheet-content]').innerText());
  check('numbers are put away once the file has changed', await until(async () => (await marks()).length === 0), await marks());
  await shot('3-sheet-after');
  await open('report.docx');
  check('the document shows the new text', await until(async () => (await paragraph(5).innerText().catch(() => '')).includes('1300')), await paragraph(5).innerText());
  check('old numbers do not come back on the changed document', (await marks()).length === 0, await marks());
  await shot('3-word-after');

  // 4
  const scroller = wordView.locator('.ace-side-docx-preview');
  const top = await scroller.evaluate((node) => { node.scrollTo(0, 240); return new Promise((done) => { requestAnimationFrame(() => requestAnimationFrame(() => done(node.scrollTop))); }); });
  const edited = fs.readFileSync(word);
  fs.writeFileSync(word, edited.subarray(0, 4000));
  await page.waitForTimeout(2600);
  check('a half-written file leaves the preview as it was', await paragraph(5).innerText().then((text) => text.includes('1300'), () => false));
  fs.copyFileSync(path.join(repo, 'tests/fixtures/documents/features.docx'), word);
  check('a file changed by another program is shown', await until(async () => (await paragraph(5).innerText().catch(() => '')).includes('1200')));
  check('the scroll position stays', top > 0 && Math.abs(await scroller.evaluate((node) => node.scrollTop) - top) < 2, top);
  await selectWords(7, '华东区');
  await popover.getByText('向 AI 提要求').click();
  await popover.locator('textarea').fill('写到一半');
  fs.writeFileSync(word, edited);
  await page.waitForTimeout(2600);
  check('writing a request is not interrupted by an update', await popover.locator('textarea').inputValue() === '写到一半' && (await paragraph(5).innerText()).includes('1200'));
  await popover.locator('textarea').press('Escape');
  check('the update follows afterwards', await until(async () => (await paragraph(5).innerText().catch(() => '')).includes('1300')));

  // 5
  const kept = await scroller.evaluate((node) => { node.scrollTo(0, 300); return new Promise((done) => { requestAnimationFrame(() => requestAnimationFrame(() => done(node.scrollTop))); }); });
  await open('book.xlsx');
  await sheetView.locator('[data-sheet-address]').waitFor();
  await sheetView.locator('.x-spreadsheet-bottombar li').filter({ hasText: /^汇总 表$/ }).click();
  await clickCell('B2');
  check('the bar follows the sheet', await sheetView.locator('[data-sheet-content]').innerText() === '=总数+1', await sheetView.locator('[data-sheet-content]').innerText());
  await open('report.docx');
  await paragraph(5).waitFor();
  check('a reopened document stays where it was', Math.abs(await scroller.evaluate((node) => node.scrollTop) - kept) < 2, [kept, await scroller.evaluate((node) => node.scrollTop)]);
  await open('book.xlsx');
  await sheetView.locator('[data-sheet-address]').waitFor();
  check('a reopened workbook keeps its sheet and cell', await sheetView.locator('[data-sheet-address]').innerText() === 'B2'
    && await sheetView.locator('[data-sheet-content]').innerText() === '=总数+1', await sheetView.innerText());
  await shot('5-reopened');
  await open('locked.docx');
  await page.getByText('这个文件设了密码，无法打开').waitFor();
  check('a protected file says why it cannot be shown', true);
  await shot('5-locked');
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
