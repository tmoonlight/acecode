// 回合末尾文件卡片的核对:真实 daemon + 假模型服务 + 无头浏览器。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-turn-output-cards.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist);ACE_SHOTS 指定目录时逐步截图。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
//   1. 一轮里 bash 写出 PDF、pptx_edit 新建 PPTX,回复还链接 TXT:PPTX、PDF 各一张卡片,TXT 没有;
//   2. 悬停时类型换成「打开预览」;
//   3. 点卡片在右侧预览打开对应文件的页签;
//   4. 只引用前一轮的文件时链接能打开、没有新卡片,再写 PDF 时只出 PDF,进行中不出卡片;
//   5. 同一轮既有卡片又有「已修改 N 个文件」时两行都在、卡片在上;
//   6. 重新载入页面(走历史记录)卡片照旧;
//   7. 一轮只用文件工具新建了一个 PDF(像 pptx_edit create 新建幻灯片那样,摘要是 Created、
//      也进回合净差异)时只有卡片,不出「已修改 N 个文件」(Codex 同样不画改动卡片);
//   8. 同一轮新建 PDF 又改了 md:卡片是 PDF,列表里只剩 md。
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
async function until(read, timeoutMs = 20000) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const value = await read();
    if (value || Date.now() > deadline) return value;
    await sleep(100);
  }
}

const tempBase = process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(process.env.TMPDIR || '/tmp');
const root = fs.mkdtempSync(path.join(tempBase, 'ace-output-cards-'));
const workspace = path.join(root, 'workspace');
fs.mkdirSync(workspace);
fs.writeFileSync(path.join(workspace, 'notes.txt'), 'hello\n');

// 假模型:「做文件」这一轮先调 bash 写出 report.pdf,再用 file_write 写一个 md(让「已修改
// N 个文件」同时出现),首次新建 PPTX。「慢一点」那轮只引用旧 PPTX,更新 PDF。
const contentText = (content) => (typeof content === 'string' ? content
  : Array.isArray(content) ? content.map((part) => part?.text || '').join('') : '');
let callSeq = 0;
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
    const last = messages[messages.length - 1];
    const lastUser = [...messages].reverse().find((m) => m.role === 'user');
    const ask = contentText(lastUser?.content);
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache' });
    const chunk = (delta, finish = null) => res.write(`data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk',
      model: 'main-model', ...(finish ? { usage } : {}), choices: [{ index: 0, delta, finish_reason: finish }] })}\n\n`);
    const finish = (reason) => { chunk({}, reason); res.write('data: [DONE]\n\n'); res.end(); };
    const call = (name, args, content = '') => {
      callSeq += 1;
      chunk({ role: 'assistant', content, tool_calls: [{ index: 0, id: `call-${callSeq}`, type: 'function',
        function: { name, arguments: JSON.stringify(args) } }] });
      finish('tool_calls');
    };
    if (ask.includes('只出PDF')) {
      const sinceUser = messages.slice(messages.lastIndexOf(lastUser) + 1).filter((m) => m.role === 'tool').length;
      if (sinceUser === 0) {
        call('file_write', { file_path: 'only.pdf', content: 'hi\n' });
        return;
      }
      if (sinceUser === 1) {
        call('task_complete', { summary: '已生成 [only.pdf](only.pdf)。' }, '只出了一个 PDF。');
        return;
      }
    }
    if (ask.includes('混合')) {
      const sinceUser = messages.slice(messages.lastIndexOf(lastUser) + 1).filter((m) => m.role === 'tool').length;
      if (sinceUser === 0) {
        call('file_write', { file_path: 'mix.pdf', content: 'hi\n' });
        return;
      }
      if (sinceUser === 1) {
        call('file_write', { file_path: 'mix-notes.md', content: '# 说明\n' });
        return;
      }
      if (sinceUser === 2) {
        call('task_complete', { summary: '已生成 [mix.pdf](mix.pdf),另写了说明。' }, '混合的一轮。');
        return;
      }
    }
    if (ask.includes('只引用')) {
      chunk({ role: 'assistant', content: '要对照[上轮演示](散步时,找个圆.pptx)和[上轮报告](report.pdf)吗?' });
      finish('stop');
      return;
    }
    if (ask.includes('做文件')) {
      const sinceUser = messages.slice(messages.lastIndexOf(lastUser) + 1).filter((m) => m.role === 'tool').length;
      if (sinceUser === 0) {
        const command = ask.includes('慢一点') ? 'sleep 2 && echo hi > report.pdf' : 'echo hi > report.pdf';
        call('bash', { command });
        return;
      }
      if (sinceUser === 1) {
        call('file_write', { file_path: `summary-${callSeq}.md`, content: '# 摘要\n' });
        return;
      }
      if (sinceUser === 2 && !ask.includes('慢一点')) {
        call('pptx_edit', { file_path: '散步时,找个圆.pptx', create: 'plain', edits: [] });
        return;
      }
      if (sinceUser === (ask.includes('慢一点') ? 2 : 3)) {
        call('task_complete', { summary: '已生成,见 [report.pdf](report.pdf)。' },
          '演示文稿:[散步时,找个圆.pptx](散步时,找个圆.pptx)。另有 [notes.txt](notes.txt)。');
        return;
      }
    }
    if (last.role === 'tool') {
      chunk({ role: 'assistant', content: 'ok' });
      finish('stop');
      return;
    }
    chunk({ role: 'assistant', content: '好的,随便聊聊。' });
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
  const post = async (text) => {
    const [status, out] = await api('POST', `${url}/api/sessions/${sid}/messages`, { text });
    if (status >= 300) throw new Error(`send failed ${status} ${JSON.stringify(out)}`);
    await sleep(300);
  };
  const idle = async () => { await until(async () => (await snapshot()).busy === false, 60000); await sleep(800); };

  await post('做文件');
  await idle();
  check('bash 写出了 report.pdf', fs.existsSync(path.join(workspace, 'report.pdf')));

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
    await page.getByText('演示文稿:').first().waitFor();
    await sleep(800);
  };
  const groups = page.locator('[data-chat-turn-outputs="true"]');
  const cards = page.locator('.ace-output-card');
  const cardNames = async () => cards.locator('.ace-output-card-name').allTextContents();

  await open();
  check('一组卡片:PPTX 在前(回复里的),PDF 在后(bash 产物),没有 TXT',
    await groups.count() === 1 && JSON.stringify(await cardNames()) === JSON.stringify(['散步时,找个圆.pptx', 'report.pdf']),
    [await groups.count(), await cardNames()]);
  check('类型显示 PowerPoint / PDF',
    JSON.stringify(await cards.locator('.ace-output-card-type').allTextContents()) === JSON.stringify(['PowerPoint', 'PDF']));
  const rowKinds = await page.locator('[data-chat-kind="turn_outputs"], [data-chat-kind="turn_files"]')
    .evaluateAll((els) => els.map((el) => el.getAttribute('data-chat-kind')));
  check('同一轮卡片与「已修改 N 个文件」都在,卡片在上', JSON.stringify(rowKinds) === JSON.stringify(['turn_outputs', 'turn_files']), rowKinds);
  check('TXT 仍是正文里的文件链接',
    await page.locator('.ace-md [data-file-path]').filter({ hasText: 'notes.txt' }).count() >= 1);
  await groups.first().scrollIntoViewIfNeeded();
  await shot('1-cards');

  const first = cards.first();
  await first.hover();
  await sleep(200);
  check('卡片落在对话的文件链接区域里(右键沿用文件链接菜单)',
    await first.evaluate((el) => !!el.closest('[data-file-link-root]') && el.getAttribute('data-file-path')?.endsWith('.pptx')));
  check('悬停时类型换成「打开预览」',
    await first.locator('.ace-output-card-hover').isVisible() && !await first.locator('.ace-output-card-type').isVisible());
  await shot('2-hover');

  await first.locator('.ace-output-card-target').click();
  const opened = await until(async () => {
    const paths = await page.locator('[data-desktop-preview-tab-path]').evaluateAll((els) => els.map((el) => el.getAttribute('data-desktop-preview-tab-path')));
    return paths.some((p) => /散步时,找个圆\.pptx$/.test(p || '')) ? paths : null;
  }, 10000);
  check('点卡片在右侧预览打开这个文件', !!opened, opened);
  await sleep(1500);
  await shot('3-opened');

  const deckTab = page.locator('[data-desktop-preview-tab-path$="散步时,找个圆.pptx"]');
  await deckTab.click({ button: 'middle' });
  await deckTab.waitFor({ state: 'detached' });
  await post('只引用上一轮的两个文件');
  await idle();
  const oldLinks = page.locator('.ace-md [data-file-path]').filter({ hasText: /上轮演示|上轮报告/ });
  await oldLinks.nth(1).waitFor();
  check('只引用两个旧文件时,正文链接保留、没有新卡片',
    await oldLinks.count() === 2 && await groups.count() === 1 && await cards.count() === 2, await cardNames());
  await shot('3-references');
  await oldLinks.filter({ hasText: '上轮演示' }).click();
  check('点旧文件链接仍能打开预览', await until(() => deckTab.isVisible(), 10000));

  // 回合进行中:慢的 bash 还没结束时末尾不出卡片,结束后才出。
  await post('慢一点 做文件');
  await sleep(1000);
  const busyGroups = await groups.count();
  await idle();
  check('回合进行中不出这轮的卡片', busyGroups === 1, busyGroups);
  check('本轮只更新了 PDF,引用的旧 PPTX 不出卡片(实时路径)',
    await groups.count() === 2 && JSON.stringify(await groups.nth(1).locator('.ace-output-card-name').allTextContents()) === JSON.stringify(['report.pdf']),
    [await groups.count(), await cardNames()]);

  await open();
  check('重新载入后引用仍是正文链接,卡片照旧(历史记录路径)',
    await oldLinks.count() === 2 && await groups.count() === 2
      && JSON.stringify(await cardNames()) === JSON.stringify(['散步时,找个圆.pptx', 'report.pdf', 'report.pdf']),
    [await groups.count(), await cardNames()]);
  await shot('4-reloaded');

  // 只出一个 PDF 的一轮:卡片在,改动列表不画。
  const fileRowsBefore = await page.locator('[data-chat-kind="turn_files"]').count();
  await post('只出PDF');
  await idle();
  check('file_write 写出了 only.pdf', fs.existsSync(path.join(workspace, 'only.pdf')));
  const onlyPdf = async () => {
    const kinds = await page.locator('[data-chat-kind="turn_outputs"], [data-chat-kind="turn_files"]')
      .evaluateAll((els) => els.map((el) => el.getAttribute('data-chat-kind')));
    const last = await groups.last().locator('.ace-output-card-name').allTextContents();
    return { kinds, last, fileRows: await page.locator('[data-chat-kind="turn_files"]').count() };
  };
  const live = await until(async () => {
    const state = await onlyPdf();
    return JSON.stringify(state.last) === JSON.stringify(['only.pdf']) ? state : null;
  }, 10000) || await onlyPdf();
  check('只出 PDF 的一轮:有卡片、没有「已修改 N 个文件」(实时路径)',
    JSON.stringify(live.last) === JSON.stringify(['only.pdf']) && live.fileRows === fileRowsBefore && live.kinds.at(-1) === 'turn_outputs', live);
  await groups.last().scrollIntoViewIfNeeded();
  await shot('5-only-pdf');
  await open();
  const reloaded = await onlyPdf();
  check('只出 PDF 的一轮:重新载入后仍然只有卡片',
    JSON.stringify(reloaded.last) === JSON.stringify(['only.pdf']) && reloaded.fileRows === fileRowsBefore && reloaded.kinds.at(-1) === 'turn_outputs', reloaded);

  // 同一轮新建 PDF 又写了 md:卡片是 PDF,列表里只剩 md。
  await post('混合');
  await idle();
  const mixed = await until(async () => {
    const last = await groups.last().locator('.ace-output-card-name').allTextContents();
    if (JSON.stringify(last) !== JSON.stringify(['mix.pdf'])) return null;
    const kinds = await page.locator('[data-chat-kind="turn_outputs"], [data-chat-kind="turn_files"]')
      .evaluateAll((els) => els.map((el) => el.getAttribute('data-chat-kind')));
    const listed = await page.locator('[data-chat-turn-files="true"]').last().locator('.ace-turn-file-path').allTextContents();
    const title = await page.locator('[data-chat-turn-files="true"]').last().locator('.ace-turn-files-title').innerText();
    return { last, kinds: kinds.slice(-2), listed, title };
  }, 10000);
  check('混合的一轮:卡片是 mix.pdf,列表只剩 mix-notes.md、标题是 1 个文件',
    !!mixed && JSON.stringify(mixed.kinds) === JSON.stringify(['turn_outputs', 'turn_files'])
      && JSON.stringify(mixed.listed) === JSON.stringify(['mix-notes.md']) && /1/.test(mixed.title), mixed);
  await groups.last().scrollIntoViewIfNeeded();
  await shot('6-mixed');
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
