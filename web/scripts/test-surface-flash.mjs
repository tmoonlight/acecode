// 切换会话、打开 / 关闭弹窗时有没有「先暗一下再变回来」:真实 daemon + 无头浏览器,逐帧量颜色。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-surface-flash.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist);ACE_SHOTS 指定目录时把每一帧存下来。
// ACE_THEME=light / dark 只跑一种明暗(两种可以各开一个进程同时跑);默认两种都跑。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
//   1. 切换会话(要恢复的、已在内存里的、读记录很慢的):会话区底色和输入框始终不变;
//   2. 恢复很慢时提示只出现一次,不会中途消失再出现;恢复失败时说明一直留着;
//   3. 打开 / 关闭设置一步到位;全局搜索、首页、定时任务、插件页之间切换时明暗不来回跳。
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const web = fileURLToPath(new URL('../', import.meta.url));
const binary = process.env.ACE_DAEMON_BINARY;
if (!binary) throw new Error('set ACE_DAEMON_BINARY to a built acecode executable');
const dist = path.resolve(process.env.ACE_WEB_DIST || path.join(web, 'dist'));
const shots = process.env.ACE_SHOTS ? path.resolve(process.env.ACE_SHOTS) : '';
if (shots) fs.mkdirSync(shots, { recursive: true });
const modulePath = process.env.ACE_PLAYWRIGHT_MODULE;
const { chromium } = await import(modulePath ? pathToFileURL(path.resolve(modulePath)).href : 'playwright');

const themes = process.env.ACE_THEME ? [process.env.ACE_THEME] : ['light', 'dark'];
const results = [];
const check = (name, ok, detail = '') => {
  results.push([name, !!ok]);
  console.log((ok ? '[pass] ' : '[FAIL] ') + name + (ok ? '' : ' :: ' + JSON.stringify(detail).slice(0, 700)));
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
    await sleep(60);
  }
}

const tempBase = process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(process.env.TMPDIR || '/tmp');
const root = fs.mkdtempSync(path.join(tempBase, 'ace-surface-flash-'));
const workspace = path.join(root, 'workspace');
const profile = path.join(root, 'profile');
for (const dir of [workspace, path.join(profile, '.acecode'), path.join(profile, 'AppData')]) fs.mkdirSync(dir, { recursive: true });
fs.writeFileSync(path.join(profile, '.acecode', 'config.json'), JSON.stringify({
  saved_models: [{ name: 'main', provider: 'openai', base_url: 'http://127.0.0.1:9/v1', api_key: 'fixture', model: 'main-model' }],
  default_model_name: 'main',
  network: { proxy_mode: 'off' },
  web_ui: { follow_up_prompts: false, home_intent_prompts: false },
}));
const env = { ...process.env, HOME: profile, USERPROFILE: profile, APPDATA: path.join(profile, 'AppData'),
  LOCALAPPDATA: path.join(profile, 'AppData'), NO_PROXY: '127.0.0.1,localhost', HTTP_PROXY: '', HTTPS_PROXY: '', ALL_PROXY: '' };
const log = fs.openSync(path.join(root, 'daemon.log'), 'w');
let url = '';
async function startDaemon() {
  const port = await freePort();
  url = `http://127.0.0.1:${port}`;
  const child = spawn(binary, ['daemon', '--foreground', `--port=${port}`, `--cwd=${workspace}`,
    `--run-dir=${path.join(root, 'run')}`, `--static-dir=${dist}`],
  { cwd: workspace, env, windowsHide: true, stdio: ['ignore', log, log] });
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
const transcript = (n) => Array.from({ length: 12 }, (_, i) => JSON.stringify({
  content: i % 2 ? `会话 ${n} 第 ${i} 答。\n\n${'这一段是回复正文。\n\n'.repeat(4)}` : `会话 ${n} 第 ${i} 问`,
  role: i % 2 ? 'assistant' : 'user',
  timestamp: new Date(Date.parse('2026-12-01T00:00:00Z') + (n * 100 + i) * 1000).toISOString(),
  uuid: `00000000-0000-4000-8000-${String(n * 100 + i).padStart(12, '0')}`,
})).join('\n') + '\n';

// 逐帧录像:浏览器每画一帧就给一张图,再在另一个页面里取各采样点的亮度。
async function recorder(page, reader) {
  const cdp = await page.context().newCDPSession(page);
  let frames = [];
  cdp.on('Page.screencastFrame', ({ data, sessionId, metadata }) => {
    frames.push({ data, at: metadata.timestamp * 1000 });
    void cdp.send('Page.screencastFrameAck', { sessionId }).catch(() => {});
  });
  return async (name, points, act, settleMs = 900) => {
    frames = [];
    await cdp.send('Page.startScreencast', { format: 'png', everyNthFrame: 1 });
    await sleep(150);
    await act();
    await sleep(settleMs);
    await cdp.send('Page.stopScreencast');
    const taken = frames;
    if (shots) taken.forEach((frame, i) => fs.writeFileSync(path.join(shots, `${name}-${String(i).padStart(3, '0')}.png`), Buffer.from(frame.data, 'base64')));
    const colors = await reader.evaluate(async ({ images, samples }) => {
      const out = [];
      for (const data of images) {
        const bitmap = await createImageBitmap(await (await fetch(`data:image/png;base64,${data}`)).blob());
        const canvas = new OffscreenCanvas(bitmap.width, bitmap.height);
        const context = canvas.getContext('2d', { willReadFrequently: true });
        context.drawImage(bitmap, 0, 0);
        out.push(samples.map(([x, y]) => {
          const [r, g, b] = context.getImageData(Math.round(x), Math.round(y), 1, 1).data;
          return Math.round(0.299 * r + 0.587 * g + 0.114 * b);
        }));
      }
      return out;
    }, { images: taken.map((frame) => frame.data), samples: Object.values(points) });
    const start = taken[0]?.at || 0;
    const series = {};
    Object.keys(points).forEach((key, index) => {
      series[key] = [];
      colors.forEach((row, i) => {
        if (i === 0 || row[index] !== colors[i - 1][index]) series[key].push([Math.round(taken[i].at - start), row[index]]);
      });
    });
    console.log(`  ${name}: ${taken.length} 帧 ${JSON.stringify(series)}`);
    return series;
  };
}
const steady = (series) => series.length === 1;
// 明暗只朝一个方向变(允许 2 级取整误差)。
const oneWay = (series) => {
  const steps = series.slice(1).map(([, value], i) => value - series[i][1]).filter((delta) => Math.abs(delta) > 2);
  return steps.every((delta) => delta > 0) || steps.every((delta) => delta < 0);
};

const pageErrors = [];
let browser;
let daemon;
try {
  daemon = await startDaemon();
  const [, { hash }] = await api('POST', url + '/api/workspaces', { cwd: workspace });
  const ids = [];
  for (let n = 1; n <= 5; n += 1) {
    const [, created] = await api('POST', `${url}/api/workspaces/${hash}/sessions`, {});
    await api('PUT', `${url}/api/workspaces/${hash}/sessions/${created.session_id}/title`, { title: `会话 ${n}` });
    ids.push(created.session_id);
  }
  await stopDaemon(daemon);
  const projects = path.join(profile, '.acecode', 'projects');
  for (const [n, id] of ids.entries()) {
    const dir = fs.readdirSync(projects).find((name) => fs.existsSync(path.join(projects, name, `${id}.meta.json`)));
    fs.writeFileSync(path.join(projects, dir, `${id}.jsonl`), transcript(n + 1));
  }
  daemon = await startDaemon();
  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const reader = await browser.newPage();

  for (const theme of themes) {
    const context = await browser.newContext({ viewport: { width: 1280, height: 800 }, locale: 'zh-CN', colorScheme: theme });
    const page = await context.newPage();
    page.setDefaultTimeout(15000);
    page.on('pageerror', (error) => pageErrors.push(error.message));
    await page.addInitScript(() => {
      window.noticeShown = 0;
      let seen = false;
      new MutationObserver(() => {
        const now = !!document.querySelector('[data-session-content-loading] .ace-spinner');
        if (now && !seen) window.noticeShown += 1;
        seen = now;
      }).observe(document, { childList: true, subtree: true });
    });
    const slow = { messages: 0, resume: 0 };
    let failResume = false;
    await page.route(/\/api\/.*\/(messages|resume)(\?|$)/, async (route) => {
      const wait = slow[/\/resume(\?|$)/.test(route.request().url()) ? 'resume' : 'messages'];
      if (wait) await sleep(wait);
      if (failResume && route.request().url().includes('/resume')) {
        await route.fulfill({ status: 500, json: { error: 'fixture' } });
        return;
      }
      await route.continue().catch(() => {});
    });
    // 侧栏每个项目先只列 5 个会话。两种明暗用不同的会话,保证各有还没恢复过的。
    const [first, second, third] = theme === 'light' ? [ids[0], ids[1], ids[2]] : [ids[0], ids[3], ids[4]];
    await page.goto(`${url}/?open=${first}&workspace=${hash}`);
    await page.locator('[data-chat-row="true"]').first().waitFor();
    await sleep(1200);
    const applied = await page.evaluate(() => document.documentElement.dataset.theme || document.documentElement.className);
    const record = await recorder(page, reader);
    const row = (id) => page.locator(`.ace-sidebar-session-row[data-desktop-session-id="${id}"]`).first();
    const panel = await page.locator('.ace-session-panel').boundingBox();
    const composer = await page.locator('.ace-composer-card').first().boundingBox();
    // 会话区最左边一窄条没有文字,量到的就是底色;输入框取右侧没有文字和按钮的地方。
    const blank = { 底色上: [panel.x + 6, panel.y + 120], 底色中: [panel.x + 6, panel.y + panel.height / 2],
      输入框: [composer.x + composer.width * 0.6, composer.y + 14] };
    const switching = [
      ['要恢复的会话', second, {}],
      ['已在内存里的会话', first, {}],
      ['读记录慢 120 毫秒', second, { messages: 120 }],
      ['恢复很慢', third, { messages: 400, resume: 900 }],
    ];
    for (const [name, id, delay] of switching) {
      Object.assign(slow, { messages: 0, resume: 0 }, delay);
      await page.evaluate(() => { window.noticeShown = 0; });
      const series = await record(`${theme}-切换-${name}`, blank, () => row(id).click(), delay.resume ? 1300 : 700);
      if (name === '要恢复的会话') check(`${theme} 主题真的生效`, theme === 'dark' ? series.底色中[0][1] < 60 : series.底色中[0][1] > 200, { applied, series });
      check(`${theme} 切换会话底色不变:${name}`, Object.values(series).every(steady), series);
      if (delay.resume) {
        const shown = await page.evaluate(() => window.noticeShown);
        check(`${theme} 恢复很慢时提示只出现一次`, shown === 1, shown);
      }
    }
    Object.assign(slow, { messages: 0, resume: 0 });
    if (theme === 'light') {
      failResume = true;
      await row(ids[3]).click();
      const failed = page.locator('[data-session-content-loading="error"]');
      await failed.waitFor();
      await sleep(300);
      check('恢复失败时说明一直留着', await failed.innerText() !== '');
      if (shots) await page.screenshot({ path: path.join(shots, 'resume-failed.png') });
      failResume = false;
      await row(first).click();
      await failed.waitFor({ state: 'detached' });
      await sleep(5000); // 等「恢复失败」的浮动提示消失,它会盖住后面的采样点
    }

    // 四周 = 设置窗口外面;中间 = 设置窗口里没有文字的地方。
    const around = { 四周: [1230, 300], 中间: [1120, 330] };
    let series = await record(`${theme}-打开设置`, around, () => page.keyboard.press('Control+,'), 700);
    await page.locator('[data-settings-window]').waitFor();
    check(`${theme} 打开设置一步到位`, series.四周.length === 2 && series.中间.length <= 2, series);
    series = await record(`${theme}-关闭设置`, around, () => page.keyboard.press('Escape'), 500);
    await page.locator('[data-settings-window]').waitFor({ state: 'detached' });
    check(`${theme} 关闭设置一步到位`, series.四周.length === 2 && series.中间.length <= 2, series);
    series = await record(`${theme}-全局搜索`, around, () => page.keyboard.press('Control+k'), 400);
    check(`${theme} 打开全局搜索明暗不来回跳`, Object.values(series).every(oneWay), series);
    await page.keyboard.press('Escape');

    const main = { 主区上: [panel.x + 6, 130], 主区中: [panel.x + 6, 420], 主区右: [1268, 420] };
    const pages = [
      ['首页', () => page.locator('[data-tour-target="sidebar-new-task"]').click()],
      ['首页回到会话', () => row(first).click()],
      ['定时任务', () => page.locator('.ace-sidebar').getByText('定时任务', { exact: true }).first().click()],
      ['插件', () => page.locator('.ace-sidebar').getByText('插件', { exact: true }).first().click()],
      ['插件回到会话', () => row(second).click()],
    ];
    for (const [name, open] of pages) {
      series = await record(`${theme}-${name}`, main, open, 700);
      check(`${theme} 打开${name}明暗不来回跳`, Object.values(series).every(oneWay), series);
    }
    await context.close();
  }
  check('页面没有报错', pageErrors.length === 0, pageErrors);
} finally {
  await browser?.close();
  await stopDaemon(daemon);
  fs.closeSync(log);
  if (results.length > 0 && results.every(([, ok]) => ok)) fs.rmSync(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
  else console.log('kept for inspection: ' + root);
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed}/${results.length} passed`);
if (failed > 0) process.exitCode = 1;
