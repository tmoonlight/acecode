// 对话里改 PPT 的端到端核对:真实 daemon(桌面版托管、隔离的用户目录)+ 假模型服务 + 完整的 ACECode 页面。
// 不在 pnpm test 里。先 `pnpm build`,再在 web 目录运行:
//   ACE_DAEMON_BINARY=<acecode(.exe)> ACE_PLAYWRIGHT_MODULE=<playwright/index.mjs> [ACE_CHROMIUM_EXECUTABLE=…] \
//     node scripts/test-slide-tools.mjs [--embedded] [--keep=<目录>]
// ACE_WEB_DIST 指定前端构建目录(默认 web/dist);--embedded 改用程序自带的前端,连同引擎文件是否完整一起核对。
// --keep 留下截图和改过的 pptx,拿去用真 PowerPoint 打开。
//   1. 从文件树打开 PPT,默认面板宽度下缩略图看得见;
//   2. 模型先读后改,默认权限弹确认框,逐条写明要改什么;拒绝后文件不变;
//   3. 同意后文件改好,开着的编辑器自己换成新内容;在编辑器里撤销能退回改之前,重做再回来;
//   4. 编辑器里不写文字的「添加批注」给出的编号,工具按它能改到同一个对象;
//   5. 按检查点还原,文件逐字节回到改之前。
//      等待审批时从详情页接口改标题，批准旧指令也不能覆盖。重读后能改其他页。
//   6. 模型从零做一份新的:同意之前不落盘,做好后进「产物」,按检查点还原时新文件被删掉;
//   7. 新标签页的「幻灯片」卡片:在项目目录里新建一份并打开,能直接打字;选外观再建一份不会重名。
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { blocked, withoutAccount } from './no-account.mjs';

const web = fileURLToPath(new URL('../', import.meta.url));
const repo = path.resolve(web, '..');
const binary = process.env.ACE_DAEMON_BINARY;
if (!binary) throw new Error('ACE_DAEMON_BINARY is required');
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const keep = process.argv.find((arg) => arg.startsWith('--keep='))?.slice(7) || '';
const embedded = process.argv.includes('--embedded');
const dist = path.resolve(process.env.ACE_WEB_DIST || path.join(web, 'dist'));
if (keep) fs.mkdirSync(keep, { recursive: true });

let failed = 0;
const check = (name, ok, detail = '') => {
  console.log(`[${ok ? 'pass' : 'FAIL'}] ${name}${ok ? '' : ` :: ${JSON.stringify(detail).slice(0, 700)}`}`);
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

const TOKEN = 'slide-tools-fixture';
const root = fs.mkdtempSync(path.join(process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(os.tmpdir()), 'ace-slide-tools-'));
const workspace = path.join(root, 'workspace');
const profile = path.join(root, 'profile');
for (const dir of [workspace, path.join(profile, '.acecode'), path.join(profile, 'AppData')]) fs.mkdirSync(dir, { recursive: true });
const deck = path.join(workspace, 'deck.pptx');
fs.copyFileSync(path.join(repo, 'tests/fixtures/slides/features.pptx'), deck);
const original = fs.readFileSync(deck);

// 假模型:用户消息里 CALL 后面的 JSON 是要依次调用的工具;调完回一句话。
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
      const at = message.role === 'user' ? contentText(message.content).indexOf('CALL ') : -1;
      if (at < 0) return;
      asked = index;
      plan = JSON.parse(contentText(message.content).slice(at + 5).split('\n')[0]);
    });
    const results = messages.slice(asked + 1).filter((message) => message.role === 'tool');
    res.writeHead(200, { 'Content-Type': 'text/event-stream' });
    const chunk = (delta, finish = null) => res.write(`data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk',
      model: 'main-model', ...(finish ? { usage } : {}), choices: [{ index: 0, delta, finish_reason: finish }] })}\n\n`);
    const call = plan[results.length];
    if (call) {
      // 从刚完成的工具结果取版本。不允许假模型自行查询磁盘上的新版本。
      if (call[0] === 'pptx_edit' && !call[1].create) {
        call[1].revision = contentText(results.at(-1)?.content).match(/revision: ([a-f0-9]{12})\b/)?.[1];
      }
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
const modelUrl = `http://127.0.0.1:${modelPort}/v1`;
fs.writeFileSync(path.join(profile, '.acecode/config.json'), JSON.stringify({
  saved_models: [{ name: 'main', provider: 'openai', base_url: modelUrl, api_key: 'fixture', model: 'main-model', api_protocol: 'chat_completions' }],
  default_model_name: 'main', network: { proxy_mode: 'off' }, web_ui: { follow_up_prompts: false, home_intent_prompts: false },
}));
const port = await freePort();
const url = `http://127.0.0.1:${port}`;
const log = fs.openSync(path.join(root, 'daemon.log'), 'w');
const daemon = spawn(binary, ['daemon', '--foreground', `--port=${port}`, `--token=${TOKEN}`, `--cwd=${workspace}`,
  `--run-dir=${path.join(root, 'run')}`, '--supervised', '--guid=slide-tools-fixture', '--desktop-managed', '--desktop-protocol=1',
  `--desktop-owner-pid=${process.pid}`, '--desktop-owner-instance=slide-tools-fixture', ...(embedded ? [] : [`--static-dir=${dist}`])], {
  cwd: workspace,
  stdio: ['ignore', log, log],
  env: { ...process.env, HOME: profile, USERPROFILE: profile, APPDATA: path.join(profile, 'AppData'),
    LOCALAPPDATA: path.join(profile, 'AppData'), NO_PROXY: '127.0.0.1', HTTP_PROXY: '', HTTPS_PROXY: '', ALL_PROXY: '',
    ACECODE_PROVIDER: 'openai', ACECODE_OPENAI_BASE_URL: modelUrl, ACECODE_OPENAI_API_KEY: 'fixture', ACECODE_MODEL: 'main-model',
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
  if (embedded) {
    for (const name of fs.readdirSync(path.join(dist, 'assets')).filter((file) => file.endsWith('.wasm'))) {
      const response = await fetch(`${url}/assets/${name}`, { headers });
      const body = Buffer.from(await response.arrayBuffer());
      check(`embedded ${name} is complete`, response.headers.get('content-type') === 'application/wasm'
        && body.equals(fs.readFileSync(path.join(dist, 'assets', name))), [response.status, body.length]);
    }
  }
  const [, created] = await api('POST', '/api/sessions', { permission_mode: 'default', model: 'main' });
  const sid = created.session_id || created.id;
  const send = (text) => api('POST', `/api/sessions/${sid}/messages`, { text });
  const idle = () => until(async () => (await api('GET', `/api/sessions/${sid}/messages`))[1]?.busy === false, 60000);

  browser = await chromium.launch({ headless: true, ...(process.env.ACE_CHROMIUM_EXECUTABLE ? { executablePath: process.env.ACE_CHROMIUM_EXECUTABLE } : { channel: 'msedge' }) });
  const page = await browser.newPage({ viewport: { width: 1600, height: 900 }, locale: 'zh-CN' });
  await page.route(/^https?:\/\/(?!127\.0\.0\.1:)/, (route) => route.abort());
  await withoutAccount(page);
  page.setDefaultTimeout(20000);
  const errors = [];
  const outside = [];
  page.on('pageerror', (error) => errors.push(error.stack || error.message));
  page.on('request', (request) => { if (!/^(http:\/\/127\.0\.0\.1|blob:|data:)/.test(request.url())) outside.push(request.url()); });
  await page.addInitScript(() => { window.__ACECODE_DESKTOP_SHELL__ = true; });
  const shot = async (name) => { if (keep) await page.screenshot({ path: path.join(keep, `${name}.png`) }); };
  await page.goto(`${url}/?token=${TOKEN}&open=${sid}`);
  await page.locator('[data-main-composer="true"] [data-slate-editor="true"]').waitFor();

  // 1
  await page.locator('button[aria-label^="展开整个右侧面板"]').first().click();
  await page.getByRole('button', { name: /^文件/ }).first().click();
  await page.getByText('deck.pptx').first().click();
  await page.locator('.ace-slide-overlay').waitFor({ timeout: 30000 });
  await page.locator('.ace-slide-thumb').nth(1).waitFor();
  const canvas = await page.locator('.ace-slide-page').boundingBox();
  const thumb = await page.locator('.ace-slide-thumb').nth(0).boundingBox();
  check('the default panel shows the slide and the thumbnails', canvas.width > 400 && thumb.y > canvas.y + canvas.height, { canvas, thumb });
  await shot('1-open');

  // 2
  const edits = [{ action: 'set_text', slide: 1, shape: 2, text: '对话里改的标题' }, { action: 'duplicate_slide', slide: 6 }];
  const readDeck = ['pptx_read', { file_path: 'deck.pptx', slides: '1,2,6' }];
  const plan = [readDeck, ['pptx_edit', { file_path: 'deck.pptx', edits }]];
  await send(`请改标题 CALL ${JSON.stringify(plan)}`);
  await page.getByText('第 1 页 改文字').first().waitFor();
  check('the confirmation says what will change', await page.getByText('对话里改的标题').count() > 0 && await page.getByText('第 6 页 复制页面').count() > 0);
  const toolNames = (requests.at(-1).tools || []).map((tool) => tool.function?.name);
  check('the model is offered both tools', toolNames.includes('pptx_read') && toolNames.includes('pptx_edit'), toolNames);
  const sizes = (requests.at(-1).tools || []).filter((tool) => tool.function?.name?.startsWith('pptx_')).map((tool) => `${tool.function.name} ${JSON.stringify(tool).length} B`);
  console.log(`[measure] ${sizes.join(', ')}`);
  const reading = requests.at(-1).messages.filter((message) => message.role === 'tool').map((message) => contentText(message.content)).join('\n');
  check('reading returns ids and text', reading.includes('- shape 2 "标题 1"') && reading.includes('2026 年第四季度经营回顾'), reading);
  check('reading identifies the file revision', /revision: [a-f0-9]{12}\b/.test(reading));
  await shot('2-confirm');
  await page.getByRole('button', { name: /^(拒绝|不允许)/ }).first().click();
  await idle();
  check('a refused change leaves the file alone', fs.readFileSync(deck).equals(original));

  // 3
  await send(`再来一次 CALL ${JSON.stringify(plan)}`);
  await page.getByText('第 1 页 改文字').first().waitFor();
  await page.getByRole('button', { name: /^(允许一次|允许|仅此一次)/ }).first().click();
  await idle();
  check('an approved change is on disk', !fs.readFileSync(deck).equals(original));
  if (keep) fs.copyFileSync(deck, path.join(keep, 'tool-edit.pptx'));
  check('the open editor picks up the change', await until(async () => await page.locator('.ace-slide-thumb').count() === 7, 10000),
    await page.locator('.ace-slide-thumb').count());
  check('there is no conflict question', await page.getByText('这个文件刚在别处被改过').count() === 0);
  await page.waitForTimeout(800);
  await shot('3-edited');
  await page.getByText(/^已处理/).last().click();
  await page.waitForTimeout(500);
  const transcript = await page.evaluate(() => document.body.innerText);
  check('the folded work is named in plain words', transcript.includes('修改 PPT') || transcript.includes('已编辑 1 个文件'), transcript.slice(0, 900));
  await shot('3-expanded');

  await page.getByRole('button', { name: '撤销' }).first().click();
  check('undo in the editor takes back the change made in the chat',
    await until(async () => fs.readFileSync(deck).equals(original) && await page.locator('.ace-slide-thumb').count() === 6, 10000));
  await page.getByRole('button', { name: '重做' }).first().click();
  check('redo brings it back', await until(async () => await page.locator('.ace-slide-thumb').count() === 7, 10000));
  await page.waitForTimeout(500);

  // 4
  const [, history] = await api('GET', `/api/sessions/${sid}/messages`);
  const user = history.messages.filter((message) => message.role === 'user').at(-1);
  await page.mouse.click(canvas.x + canvas.width / 2, (await page.locator('.ace-slide-page').boundingBox()).y + canvas.height * 0.46);
  await page.locator('.ace-slide-overlay').click({ button: 'right', position: { x: canvas.width / 2, y: canvas.height * 0.46 } });
  await page.getByRole('menuitem', { name: '添加批注', exact: true }).click();
  await page.locator('.ace-slide-ask input').press('Enter');
  await page.locator('[data-main-composer="true"] [data-slate-editor="true"]').click();
  const second = [readDeck, ['pptx_edit', { file_path: 'deck.pptx', edits: [{ action: 'format', slide: 1, shape: 2, bold: true }] }]];
  await page.keyboard.insertText(`把这个加粗 CALL ${JSON.stringify(second)}`);
  await page.keyboard.press('Enter');
  await page.getByText('第 1 页 改样式').first().waitFor();
  const pinned = contentText(requests.at(-1).messages.filter((message) => message.role === 'user').at(-1).content);
  check('quoting gives the model the same slide and shape numbers', pinned.includes('Slide 1') && pinned.includes('shape id 2 "标题 1"'), pinned);
  await page.getByRole('button', { name: /^(允许一次|允许|仅此一次)/ }).first().click();
  await idle();
  await shot('4-second');

  // 5
  const target = user.id || user.uuid || user.message_id;
  const [status, restored] = await api('POST', `/api/sessions/${sid}/file-checkpoints/${encodeURIComponent(target)}/restore`, {});
  check('restoring the checkpoint brings back the exact file', status === 200 && fs.readFileSync(deck).equals(original), [status, restored]);
  check('the editor follows the restored file', await until(async () => await page.locator('.ace-slide-thumb').count() === 6, 10000));

  const allow = page.getByRole('button', { name: /^(允许一次|允许|仅此一次)/ }).first();
  const lastResult = () => contentText(requests.at(-1).messages.filter((message) => message.role === 'tool').at(-1)?.content);
  await send(`等我确认再改 CALL ${JSON.stringify(plan)}`);
  await allow.waitFor();
  const file = { cwd: workspace, path: 'deck.pptx' };
  const [, current] = await api('GET', `/api/slides/revision?${new URLSearchParams(file)}`);
  const mine = '用户在审批期间修改的标题';
  const [written] = await api('POST', '/api/slides/edit', { ...file, revision: current.revision,
    edits: [{ action: 'set_text', slide: 1, shape: 2, text: mine }] });
  const saved = fs.readFileSync(deck);
  check('the editor saved while approval was pending', written === 200 && !saved.equals(original));
  await allow.click();
  await idle();
  check('approval cannot overwrite the intervening user save', fs.readFileSync(deck).equals(saved));
  check('the tool asks for a fresh read after a conflict', lastResult().includes('pptx_read') && !lastResult().includes('revision: '), lastResult());
  const resume = [readDeck, ['pptx_edit', { file_path: file.path, edits: [{ action: 'set_notes', slide: 2, text: '重读后补的备注' }] }], readDeck];
  await send(`保留标题补备注 CALL ${JSON.stringify(resume)}`);
  await allow.waitFor();
  check('reread sees the user title', lastResult().includes(mine));
  await allow.click();
  await idle();
  check('the next edit preserves the title and updates notes', lastResult().includes(mine) && lastResult().includes('重读后补的备注'));

  // 6
  const brief = '2026 年终汇报';
  const build = [['pptx_edit', { file_path: '年终汇报.pptx', create: 'business', edits: [
    { action: 'set_text', slide: 1, shape: 2, text: brief }, { action: 'set_text', slide: 1, shape: 3, text: '经营管理部' },
    { action: 'add_slide', slide: 1, layout: '标题和内容', texts: ['三件事', '收入增长 18%\n客户续费率 92%\n交付周期缩短 6 天'] },
    { action: 'add_slide', slide: 2, layout: '仅标题', texts: ['各区收入'] },
    { action: 'add_chart', slide: 3, chart: 'column', x: 80, y: 170, width: 1120, height: 480, categories: ['华东', '华南', '华北'], series: [{ name: '2026', values: [42, 31, 27] }] }] }]];
  await send(`做一份年终汇报 CALL ${JSON.stringify(build)}`);
  await page.getByText('新建 PPT：商务').first().waitFor();
  await shot('6-confirm');
  const made = path.join(workspace, '年终汇报.pptx');
  check('nothing is written before the new deck is approved', !fs.existsSync(made));
  await page.getByRole('button', { name: /^(允许一次|允许|仅此一次)/ }).first().click();
  await idle();
  check('the new deck is on disk', fs.existsSync(made));
  if (keep && fs.existsSync(made)) fs.copyFileSync(made, path.join(keep, 'tool-new.pptx'));
  const [, outputs] = await api('GET', `/api/sessions/${sid}/outputs`);
  check('the new deck is listed as an output', JSON.stringify(outputs).includes('年终汇报.pptx'), outputs);
  const [, after] = await api('GET', `/api/sessions/${sid}/messages`);
  const asked = after.messages.filter((message) => message.role === 'user').at(-1);
  await api('POST', `/api/sessions/${sid}/file-checkpoints/${encodeURIComponent(asked.id || asked.uuid || asked.message_id)}/restore`, {});
  check('restoring the checkpoint removes the new deck', !fs.existsSync(made));

  // 7
  const card = async (theme = '') => {
    await page.locator('button[aria-label="新标签页"]').first().click();
    if (theme) {
      await page.getByRole('button', { name: '选择外观' }).click();
      await shot('7-card');
      await page.getByRole('menuitem', { name: theme }).click();
    } else {
      await page.getByRole('button', { name: /^幻灯片/ }).click();
    }
  };
  await card();
  const blank = path.join(workspace, '演示文稿.pptx');
  check('the card makes a deck in the project folder', await until(() => fs.existsSync(blank)));
  await page.waitForFunction(() => document.querySelectorAll('.ace-slide-thumb').length === 1);
  const sheet = await page.locator('.ace-slide-page').boundingBox();
  await shot('7-blank');
  const empty = fs.readFileSync(blank);
  await page.mouse.click(sheet.x + sheet.width / 2, sheet.y + sheet.height * 0.42);
  await page.keyboard.insertText('第一页标题');
  check('it opens ready for typing and saves', await until(() => {
    try { return !fs.readFileSync(blank).equals(empty); } catch { return false; } // 正在存盘的那一瞬间读不了
  }, 8000));
  await page.waitForTimeout(600);
  await shot('7-typed');
  if (keep) fs.copyFileSync(blank, path.join(keep, 'card-new.pptx'));
  // 新建的文件有九个版式,「新建页面」旁的版式选择排成三行三列,每格画出占位符的虚线框(空白那格没有)。
  await page.getByRole('button', { name: '选择版式' }).click();
  const grid = page.locator('.ace-slide-popover .ace-slide-layouts');
  await grid.locator('.ace-slide-layout-page i').first().waitFor();
  const cells = await grid.locator('button').evaluateAll((items) => items.map((item) => {
    const box = item.getBoundingClientRect();
    return { name: item.textContent, top: Math.round(box.top), left: Math.round(box.left), boxes: item.querySelectorAll('i').length };
  }));
  const rows = [...new Set(cells.map((cell) => cell.top))];
  const columns = [...new Set(cells.map((cell) => cell.left))];
  check('a new deck offers nine layouts in three rows of three', cells.length === 9 && rows.length === 3 && columns.length === 3, cells);
  check('each layout shows where its placeholders go', cells.every((cell) => (cell.name === '空白') === (cell.boxes === 0)), cells);
  await shot('7-layouts');
  await grid.getByRole('button', { name: '两栏内容', exact: true }).click();
  check('picking a layout adds a slide with it', await until(async () => await page.locator('.ace-slide-thumb').count() === 2, 8000));
  await card('深色');
  check('a second one gets its own name', await until(() => fs.existsSync(path.join(workspace, '演示文稿 (2).pptx'))));
  await page.waitForTimeout(1200);
  await shot('7-dark');
  if (keep) fs.copyFileSync(path.join(workspace, '演示文稿 (2).pptx'), path.join(keep, 'card-dark.pptx'));
  check('no page errors', errors.length === 0, errors);
  check('the desktop account endpoint is isolated', blocked.count > 0);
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
