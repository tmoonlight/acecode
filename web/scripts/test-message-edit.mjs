// 编辑最后一条用户消息并重发的核对:真实 daemon + 假模型服务 + 无头浏览器。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-message-edit.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist);ACE_SHOTS 指定目录时逐步截图。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
//   1. 编辑按钮只在最后一条用户消息上,悬停时三个按钮都露出来;
//   2. 打开编辑:光标在文末,没改动时不能保存,Esc 取消后内容不变,焦点回到输入框;
//   3. Shift+Enter 换行、Enter 保存,弹确认框;取消确认后改到一半的内容还在;
//   4. 回退并发送:旧提问与旧回复从界面、落盘记录、发给模型的请求里都消失,前面的行不重建;
//   5. 「不再显示」存进 daemon,之后直接发送;设置里能看到它已关掉;
//   6. 那一轮改过文件时仍然要问,勾选后文件还原;
//   7. 回复进行中没有编辑按钮;两个窗口同时开着时另一个窗口跟着回退;
//   8. 点停止后马上编辑:停到一半的回复和「已终止」一起移出对话;
//   9. 编辑后的回合还在进行时新开一个窗口:补发的旧事件不会把旧内容带回来。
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
const root = fs.mkdtempSync(path.join(tempBase, 'ace-edit-ui-'));
const workspace = path.join(root, 'workspace');
fs.mkdirSync(workspace);
const written = path.join(workspace, '报告.txt');

// 假模型:最后一条用户消息里有 WRITEFILE 时先调写文件工具,有 SLOW 时慢慢出字,
// 否则回一句「reply to <提问>」。流式请求的消息全文留下来核对。
const requests = [];
const contentText = (content) => (typeof content === 'string' ? content
  : Array.isArray(content) ? content.map((part) => part?.text || '').join('') : '');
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
    requests.push(messages.filter((message) => message.role !== 'system').map((message) => contentText(message.content)).join('\n'));
    const last = messages[messages.length - 1];
    const prompt = contentText([...messages].reverse().find((message) => message.role === 'user')?.content);
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache' });
    const chunk = (delta, finish = null) => res.write(`data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk',
      model: 'main-model', ...(finish ? { usage } : {}), choices: [{ index: 0, delta, finish_reason: finish }] })}\n\n`);
    const finish = (reason) => { chunk({}, reason); res.write('data: [DONE]\n\n'); res.end(); };
    if (prompt.includes('WRITEFILE') && last.role === 'user') {
      chunk({ role: 'assistant', tool_calls: [{ index: 0, id: `call-${requests.length}`, type: 'function',
        function: { name: 'file_write', arguments: JSON.stringify({ file_path: written, content: 'draft\n' }) } }] });
      finish('tool_calls');
      return;
    }
    const answer = `reply to ${prompt.split('\n')[0].trim().slice(-60)}`;
    if (!prompt.includes('SLOW')) {
      chunk({ role: 'assistant', content: answer });
      finish('stop');
      return;
    }
    let sent = 0;
    const timer = setInterval(() => {
      sent += 1;
      chunk({ content: `part ${sent} ` });
      if (sent >= 8) { clearInterval(timer); finish('stop'); }
    }, 400);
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
  const idle = () => until(async () => { const now = await snapshot(); return now.busy === false && now; }, 60000);
  const send = async (text) => {
    const [status, body] = await api('POST', `${url}/api/sessions/${sid}/messages`, { text });
    if (status >= 300) throw new Error(`send failed ${status} ${JSON.stringify(body)}`);
    await idle();
  };
  const transcriptText = async () => ((await snapshot()).messages || [])
    .filter((message) => ['user', 'assistant'].includes(message.role)).map((message) => message.content).join('\n');
  await send('first question');
  await send('second question with a typo');

  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const open = async () => {
    const page = await browser.newPage({ viewport: { width: 1280, height: 820 }, locale: 'zh-CN', deviceScaleFactor: 2 });
    page.setDefaultTimeout(20000);
    page.on('pageerror', (error) => pageErrors.push(error.message));
    page.on('console', (message) => {
      if (message.type() === 'error' && !message.text().startsWith('Failed to load resource')) pageErrors.push('console: ' + message.text());
    });
    await page.goto(`${url}/?open=${sid}&workspace=${created.workspace_hash}`, { waitUntil: 'domcontentloaded' });
    await page.locator('[data-main-composer="true"] [data-slate-editor="true"]').waitFor();
    await page.getByText('reply to second question').first().waitFor();
    await sleep(800);
    return page;
  };
  const page = await open();
  const shot = async (name) => { if (shots) await page.screenshot({ path: path.join(shots, `${name}.png`) }); };
  const row = (text, target = page) => target.locator('[data-desktop-message-role="user"]', { hasText: text });
  const editor = page.locator('[data-message-editor="true"]');
  const input = editor.locator('[data-slate-editor="true"]');
  const saveButton = editor.getByRole('button', { name: '保存' });
  const dialog = page.locator('[data-message-edit-dialog="true"]');
  const startEdit = async (text) => {
    await row(text).locator('.ace-user-message-bubble').hover();
    await row(text).locator('[data-message-edit="true"]').click();
    await input.waitFor();
    // 焦点在编辑框画出来之后的下一帧才落下,早于它的按键会丢。
    await page.waitForFunction(() => !!document.activeElement?.closest('[data-message-editor="true"]'));
    await sleep(150);
  };

  // 1
  check('编辑按钮只在最后一条用户消息上', await page.locator('[data-message-edit="true"]').count() === 1
    && await row('second question').locator('[data-message-edit="true"]').count() === 1);
  await row('second question').locator('.ace-user-message-bubble').hover();
  await sleep(400);
  const actions = await row('second question').locator('.ace-msg-actions').evaluate((node) => {
    const box = node.getBoundingClientRect();
    return [...node.children].map((child) => child.getBoundingClientRect().right <= box.right + 0.5 && child.getBoundingClientRect().width > 0);
  });
  check('悬停时复制、编辑、分叉三个按钮都完整露出', actions.length === 3 && actions.every(Boolean), JSON.stringify(actions));
  await shot('1-hover');

  // 2
  const bubbleBox = await row('second question').locator('.ace-user-message-bubble').boundingBox();
  await startEdit('second question');
  const editorBox = await editor.locator('.ace-user-message-editor').boundingBox();
  check('编辑框接在气泡原位,右边缘与高度不跳', Math.abs((bubbleBox.x + bubbleBox.width) - (editorBox.x + editorBox.width)) < 1.5
    && Math.abs(bubbleBox.y - editorBox.y) < 1.5 && Math.abs(bubbleBox.height - editorBox.height) < 3,
  JSON.stringify([bubbleBox, editorBox]));
  check('没有改动时不能保存', await saveButton.isDisabled());
  check('光标在编辑框里', await input.evaluate((node) => node === document.activeElement));
  await page.keyboard.type(' XYZ');
  check('从文末接着写', (await input.innerText()).trim() === 'second question with a typo XYZ', await input.innerText());
  check('有改动后可以保存', await saveButton.isEnabled());
  await page.keyboard.press('Escape');
  await editor.waitFor({ state: 'detached' });
  await sleep(300);
  check('Esc 取消后原消息不变,焦点回到输入框', await row('second question with a typo').count() === 1
    && await row('XYZ').count() === 0
    && await page.evaluate(() => !!document.activeElement?.closest('[data-main-composer="true"]')));

  // 3
  await startEdit('second question');
  await page.keyboard.press('Control+A');
  await page.keyboard.type('second question fixed');
  await page.keyboard.press('Shift+Enter');
  await page.keyboard.type('another line');
  await shot('2-editing');
  await page.keyboard.press('Enter');
  await dialog.waitFor();
  check('保存前弹确认框,没有改过文件时勾选框是「不再显示」', (await dialog.innerText()).includes('不再显示'), await dialog.innerText());
  await shot('3-confirm');
  await dialog.getByRole('button', { name: '取消' }).click();
  await dialog.waitFor({ state: 'detached' });
  check('取消确认后改到一半的内容还在', /^second question fixed\n+another line$/.test((await input.innerText()).trim()),
    JSON.stringify(await input.innerText()));
  check('确认之前什么都没发', (await transcriptText()).includes('typo'));

  // 4
  const other = await open();
  await page.evaluate(() => { document.querySelector('[data-desktop-message-role="user"]').dataset.keptRow = 'yes'; });
  const before = requests.length;
  await saveButton.click();
  await dialog.getByRole('button', { name: '回退并发送' }).click();
  await page.getByText('reply to second question fixed').first().waitFor();
  await idle();
  await sleep(300);
  check('界面上旧提问、旧回复消失,只剩编辑后的一条', await page.getByText('with a typo').count() === 0
    && await row('second question').count() === 1 && await editor.count() === 0);
  check('前面的消息行没有重建', await page.locator('[data-kept-row="yes"]').count() === 1);
  const persisted = await transcriptText();
  check('落盘记录里没有旧内容', !persisted.includes('typo') && persisted.includes('second question fixed\nanother line'), persisted);
  check('模型看到第一轮和新提问,看不到旧内容', requests.length === before + 1 && requests.at(-1).includes('first question')
    && requests.at(-1).includes('second question fixed') && !requests.at(-1).includes('typo'), requests.at(-1));
  check('另一个窗口跟着回退', await until(async () => await other.getByText('with a typo').count() === 0
    && await other.getByText('reply to second question fixed').count() > 0, 8000));
  await other.close();
  await shot('4-resent');

  // 5
  await startEdit('second question fixed');
  await page.keyboard.press('Control+A');
  await page.keyboard.type('third try');
  await page.keyboard.press('Enter');
  await dialog.getByRole('checkbox').check();
  await page.keyboard.press('Enter');
  await page.getByText('reply to third try').first().waitFor();
  await idle();
  check('「不再显示」存进 daemon', await until(async () => (await api('GET', url + '/api/config/ui-preferences'))[1]?.confirm_message_edit === false, 5000));
  await startEdit('third try');
  await page.keyboard.type(' again');
  await page.keyboard.press('Enter');
  await page.getByText('reply to third try again').first().waitFor();
  check('之后直接发送,不再弹确认框', await dialog.count() === 0);
  await idle();
  await page.evaluate(() => window.dispatchEvent(new CustomEvent('acecode:open-setting', { detail: { section: 'general', label: '输入框' } })));
  const toggle = page.getByRole('switch', { name: '编辑消息前确认' });
  await toggle.waitFor();
  check('设置里对应开关是关的', await toggle.getAttribute('aria-checked') === 'false');
  await toggle.scrollIntoViewIfNeeded();
  await shot('5-settings');
  await page.keyboard.press('Escape');

  // 6
  await page.goto(`${url}/?open=${sid}&workspace=${created.workspace_hash}`, { waitUntil: 'domcontentloaded' });
  await page.getByText('reply to third try again').first().waitFor();
  await send('WRITEFILE now');
  await page.getByText('reply to WRITEFILE now').first().waitFor();
  await sleep(500);
  check('那一轮写了文件', fs.existsSync(written));
  await startEdit('WRITEFILE now');
  await page.keyboard.press('Control+A');
  await page.keyboard.type('do not write');
  await page.keyboard.press('Enter');
  await dialog.waitFor();
  check('改过文件时仍然要问,勾选框是还原文件', (await dialog.innerText()).includes('1 个文件'), await dialog.innerText());
  await dialog.getByRole('checkbox').check();
  await shot('6-restore-files');
  await dialog.getByRole('button', { name: '回退并发送' }).click();
  await page.getByText('reply to do not write').first().waitFor();
  check('勾选后新建的文件被还原掉', !fs.existsSync(written));
  await idle();

  // 7
  await page.locator('[data-main-composer="true"] [data-slate-editor="true"]').click();
  await page.keyboard.type('SLOW question');
  await page.keyboard.press('Enter');
  await page.getByText('part 2').first().waitFor();
  check('回复进行中没有编辑按钮', await page.locator('[data-message-edit="true"]').count() === 0);
  await idle();
  check('回复结束后编辑按钮回来', await until(async () => await page.locator('[data-message-edit="true"]').count() === 1, 5000));

  // 8
  await page.locator('[data-main-composer="true"] [data-slate-editor="true"]').click();
  await page.keyboard.type('SLOW stop-me');
  await page.keyboard.press('Enter');
  await row('stop-me').waitFor();
  await page.getByText('part 2').last().waitFor();
  await page.locator('[data-main-composer="true"]').getByRole('button', { name: /停止/ }).click();
  const stopped = page.locator('[data-chat-kind="termination_notice"]');
  await stopped.waitFor();
  await idle();
  check('回合确实是被停止的(前提)', await stopped.count() === 1);
  check('停止后可以编辑刚发的消息', await until(async () => await row('stop-me').locator('[data-message-edit="true"]').count() === 1, 8000));
  await startEdit('stop-me');
  await page.keyboard.press('Control+A');
  await page.keyboard.type('SLOW after-stop');
  await page.keyboard.press('Enter');
  await row('after-stop').waitFor();
  await until(async () => (await snapshot()).busy === true, 5000);
  await page.getByText('part 2').last().waitFor();

  // 9
  const late = await browser.newPage({ viewport: { width: 1280, height: 820 }, locale: 'zh-CN' });
  late.on('pageerror', (error) => pageErrors.push('late: ' + error.message));
  await late.goto(`${url}/?open=${sid}&workspace=${created.workspace_hash}`, { waitUntil: 'domcontentloaded' });
  await row('after-stop', late).waitFor();
  await sleep(800);
  const stillRunning = (await snapshot()).busy === true;
  const userRows = (target) => target.locator('[data-desktop-message-role="user"]')
    .evaluateAll((nodes) => nodes.map((node) => node.getAttribute('data-desktop-message-text')));
  const lateRows = await userRows(late);
  check('回合进行中新开的窗口没有旧内容', stillRunning && !lateRows.some((text) => /stop-me|typo|WRITEFILE/.test(text)),
    JSON.stringify([stillRunning, lateRows]));
  await idle();
  await sleep(500);
  const finalRows = await userRows(page);
  check('停止后编辑:旧提问与终止提示都不在了', !finalRows.some((text) => text.includes('stop-me'))
    && await stopped.count() === 0, JSON.stringify(finalRows));
  check('两个窗口内容一致', JSON.stringify(await userRows(late)) === JSON.stringify(finalRows),
    JSON.stringify([await userRows(late), finalRows]));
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
