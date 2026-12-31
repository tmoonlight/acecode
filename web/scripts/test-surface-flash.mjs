// 切换会话、打开 / 关闭弹窗时有没有「先暗一下再变回来」:真实 daemon + 无头浏览器,逐帧量颜色。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-surface-flash.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist);ACE_SHOTS 指定目录时把每一帧存下来。
// ACE_THEME=light / dark 只跑一种明暗(两种可以各开一个进程同时跑);默认两种都跑。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
//   1. 切换会话(要恢复的、已在内存里的、读记录很慢的):会话区底色和输入框始终不变;
//      旧内容直接换成新内容,中间没有空白,标题和正文始终是同一个会话;连点两个只认后一个;
//      切过去之后停在末尾;首页、插件页、后退按钮回到会话同样没有空白;首页发消息能进新会话;切走再切回正在回复的会话,正文不缺字;
//      每个会话各用一个模型:输入框的模型名和标题一起换,读模型的接口再慢也不会留着上一个会话的;
//      接口正常时思考深度按钮不会消失一下再出来;权限按钮同样跟着会话走;
//      设置里改了默认权限首页跟着变;从完全访问权限的会话回首页立刻发消息、从托盘新建,新会话用的都是后台的默认权限;
//      改权限失败时退回原样;分叉时模型和权限不空一下;
//   2. 恢复很慢时提示只出现一次,不会中途消失再出现;恢复失败时说明一直留着;
//   3. 打开 / 关闭设置一步到位;全局搜索、首页、定时任务、插件页之间切换时明暗不来回跳。
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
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
// 元旦那几天第一次打开会自动换成深色的元旦主题(lib/seasonalTheme.js):放上「已领取」标记,按配置里的主题测。
for (const dir of [workspace, path.join(profile, '.acecode', 'themes', '.new-year-2027-attempted'), path.join(profile, 'AppData')]) fs.mkdirSync(dir, { recursive: true });
// 假模型:一段一段地吐出连续编号,缺一个就能看出来。
// 同一个服务还充当更新服务器,每次检查更新都拖 UPDATE_DELAY_MS:页面一打开就会检查,
// 这期间切换会话不能被它拖住。
const UPDATE_DELAY_MS = 8000;
let updateChecks = 0;
const STREAM_PARTS = 120;
const model = http.createServer((req, res) => {
  if (req.method === 'GET') {
    updateChecks += 1;
    setTimeout(() => { res.writeHead(404); res.end(); }, UPDATE_DELAY_MS);
    return;
  }
  req.resume();
  req.on('end', async () => {
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache' });
    const chunk = (delta, finish = null) => res.write(`data: ${JSON.stringify({ id: 'x', object: 'chat.completion.chunk',
      model: 'main-model', choices: [{ index: 0, delta, finish_reason: finish }] })}\n\n`);
    for (let part = 1; part <= STREAM_PARTS; part += 1) {
      chunk({ ...(part === 1 ? { role: 'assistant' } : {}), content: `n${part} ` });
      await sleep(30);
    }
    chunk({}, 'stop');
    res.end('data: [DONE]\n\n');
  });
});
const modelPort = await freePort();
await new Promise((resolve) => model.listen(modelPort, '127.0.0.1', resolve));
fs.writeFileSync(path.join(profile, '.acecode', 'config.json'), JSON.stringify({
  saved_models: [1, 2, 3, 4, 5].map((n) => ({ name: `模型 ${n}`, provider: 'openai', base_url: `http://127.0.0.1:${modelPort}/v1`,
    api_key: 'fixture', model: 'main-model',
    reasoning: { supported: true, mandatory: false, default_enabled: true, supported_efforts: ['low', 'high'], default_effort: 'high', supports_max_tokens: false } })),
  default_model_name: '模型 1',
  network: { proxy_mode: 'off' },
  upgrade: { base_url: `http://127.0.0.1:${modelPort}/` },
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
// 相邻切换的两个会话权限不同;第 1 个是完全访问权限,后台默认是默认权限。
const MODES = [['yolo', '完全访问权限'], ['default', '默认权限'], ['auto', '自动模式'], ['default', '默认权限'], ['auto', '自动模式']];
// 长短不一:切换时滚动位置要各归各的。第 5 个不满一屏。
const LENGTHS = [12, 40, 60, 40, 2];
const transcript = (n) => Array.from({ length: LENGTHS[n - 1] }, (_, i) => JSON.stringify({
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
    const [, created] = await api('POST', `${url}/api/workspaces/${hash}/sessions`, { name: `模型 ${n}`, permission_mode: MODES[n - 1][0] });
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
      window.painted = [];
      window.paintedModel = [];
      window.paintedPermission = [];
      const number = (text) => (/会话 (\d)/.exec(text || '') || ['', '-'])[1];
      const sample = () => {
        const panel = document.querySelector('.ace-session-panel');
        const state = [
          panel ? number(document.querySelector('.ace-topbar')?.innerText) : '首页',
          panel ? number(panel.querySelector('[data-chat-row="true"]')?.innerText) : '首页',
          number(document.querySelector('.ace-sidebar-session-row.is-tree-active')?.innerText),
        ].join('/');
        const last = window.painted[window.painted.length - 1];
        if (!last || last[1] !== state) window.painted.push([Math.round(performance.now()), state]);
        const label = panel?.querySelector('.ace-composer-model-label')?.textContent || '';
        const shown = [state.split('/')[0], panel ? (/模型 (\d)/.exec(label) || ['', label || '-'])[1] : '首页',
          panel?.querySelector('[aria-label^="思考深度"]') ? '有深度' : '无深度'].join('/');
        const lastModel = window.paintedModel[window.paintedModel.length - 1];
        if (!lastModel || lastModel[1] !== shown) window.paintedModel.push([Math.round(performance.now()), shown]);
        const permission = `${state.split('/')[0]}/${(panel || document.querySelector('.ace-home-composer'))
          ?.querySelector('[data-composer-control="permission"] button')?.getAttribute('aria-label') || '无'}`;
        if (window.paintedPermission.at(-1)?.[1] !== permission) window.paintedPermission.push([Math.round(performance.now()), permission]);
        requestAnimationFrame(sample);
      };
      requestAnimationFrame(sample);
    });
    const slow = { messages: 0, resume: 0, model: 0, permissions: 0, 'default-permission-mode': 0 };
    let failResume = false;
    let failPermission = false;
    await page.route(/\/api\/.*\/(messages|resume|model|permissions|default-permission-mode)(\?|$)/, async (route) => {
      const wait = slow[/\/(messages|resume|model|permissions|default-permission-mode)(\?|$)/.exec(route.request().url())[1]];
      if (wait) await sleep(wait);
      if ((failResume && route.request().url().includes('/resume'))
        || (failPermission && route.request().method() === 'PUT')) {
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
    const startPainted = () => page.evaluate(() => {
      window.noticeShown = 0;
      window.painted = [];
      window.paintedModel = [];
      window.paintedPermission = [];
      window.addEventListener('pointerdown', () => { window.clicked = performance.now(); }, { capture: true, once: true });
    });
    const readPainted = async () => {
      const painted = await page.evaluate(() => window.painted.map(([at, state]) => [Math.round(at - window.clicked), state]));
      console.log(`    标题/正文/侧栏高亮: ${JSON.stringify(painted)}`);
      return painted;
    };
    const readPermissions = () => page.evaluate(() => window.paintedPermission.map(([at, state]) => [Math.round(at - window.clicked), state]));
    const whole = (painted) => painted.every(([, state]) => {
      const [heading, body] = state.split('/');
      return heading === body && body !== '-';
    });
    const switching = [
      ['要恢复的会话', second, {}],
      ['已在内存里的会话', first, {}],
      ['读记录慢 120 毫秒', second, { messages: 120 }],
      ['读模型和权限慢 1.5 秒', first, { model: 1500, permissions: 1500 }],
      ['恢复很慢', third, { messages: 400, resume: 900 }],
    ];
    for (const [name, id, delay] of switching) {
      Object.assign(slow, { messages: 0, resume: 0, model: 0, permissions: 0 }, delay);
      await startPainted();
      const series = await record(`${theme}-切换-${name}`, blank, () => row(id).click(), delay.resume ? 1300 : 700);
      if (name === '要恢复的会话') check(`${theme} 主题真的生效`, theme === 'dark' ? series.底色中[0][1] < 60 : series.底色中[0][1] > 200, { applied, series });
      check(`${theme} 切换会话底色不变:${name}`, Object.values(series).every(steady), series);
      const painted = await readPainted();
      const models = await page.evaluate(() => window.paintedModel.map(([at, state]) => [Math.round(at - window.clicked), state]));
      console.log(`    标题/模型名/思考深度: ${JSON.stringify(models)}`);
      check(`${theme} 模型名和标题一起换:${name}`, models.length > 1 && models.every(([, state]) => {
        const [heading, label] = state.split('/');
        return heading === label;
      }), models);
      const permissions = await readPermissions();
      check(`${theme} 权限和标题一起换:${name}`, permissions.length > 1 && permissions.every(([, state]) => {
        const [heading, label] = state.split('/');
        return label === MODES[Number(heading) - 1]?.[1];
      }), permissions);
      if (!delay.model && !delay.resume) {
        check(`${theme} 思考深度按钮不闪:${name}`, models.every(([, state]) => state.endsWith('/有深度')), models);
      }
      if (delay.model) {
        await sleep(1500);
        const late = await page.evaluate(() => window.paintedModel.at(-1)[1]);
        check(`${theme} 读到模型后补上思考深度`, late.endsWith('/有深度'), late);
      }
      if (!delay.resume) check(`${theme} 切换会话没有空白、标题和正文一起换:${name}`, whole(painted), painted);
      if (delay.resume) {
        const shown = await page.evaluate(() => window.noticeShown);
        check(`${theme} 恢复很慢时提示只出现一次`, shown === 1, shown);
      }
    }
    Object.assign(slow, { messages: 0, resume: 0, model: 0, permissions: 0 });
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

    const numberOf = (id) => String(ids.indexOf(id) + 1);
    await row(first).click();
    await sleep(500);
    slow.messages = 80;
    await startPainted();
    await page.evaluate(([one, two]) => {
      for (const id of [one, two]) document.querySelector(`.ace-sidebar-session-row[data-desktop-session-id="${id}"]`).click();
    }, [second, third]);
    await sleep(600);
    let painted = await readPainted();
    check(`${theme} 连点两个会话只切到后一个`, whole(painted) && painted.at(-1)[1].startsWith(`${numberOf(third)}/`)
      && !painted.some(([, state]) => state.startsWith(`${numberOf(second)}/`)), painted);
    slow.messages = 0;
    await row(first).click();
    await sleep(500);
    await startPainted();
    await page.locator('[data-navigation-history="back"]').first().click();
    await sleep(700);
    painted = await readPainted();
    check(`${theme} 后退到上一个会话没有空白`, whole(painted) && painted.at(-1)[1].startsWith(`${numberOf(third)}/`), painted);

    // 在一个会话里滚到顶部再切走,新会话仍要停在末尾;切回来也是。
    const viewport = page.locator('.ace-chat-transcript-scroll');
    const gap = () => viewport.evaluate((el) => Math.round(el.scrollHeight - el.clientHeight - el.scrollTop));
    const gaps = [];
    for (const [from, to] of [[first, second], [second, third], [third, first]]) {
      await row(from).click();
      await sleep(400);
      await viewport.hover();
      for (let i = 0; i < 6; i += 1) await page.mouse.wheel(0, -4000);
      await sleep(250);
      const scrolled = await gap();
      await row(to).click();
      await sleep(600);
      gaps.push([numberOf(from), scrolled, numberOf(to), await gap()]);
    }
    check(`${theme} 切换后停在末尾`, gaps.every(([, , , after]) => after <= 2) && gaps.some(([, scrolled]) => scrolled > 200), gaps);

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
      await startPainted();
      series = await record(`${theme}-${name}`, main, open, 700);
      check(`${theme} 打开${name}明暗不来回跳`, Object.values(series).every(oneWay), series);
      painted = await readPainted();
      if (name.includes('回到会话')) check(`${theme} ${name}没有空白`, whole(painted), painted);
    }
    // 在设置里改默认权限,关掉设置后首页跟着变(曾经留着旧值,还会拿它去建会话)。
    await page.locator('[data-tour-target="sidebar-new-task"]').click();
    const homePermission = page.locator('.ace-home-composer [data-composer-control="permission"] button').first();
    const labels = [];
    const defaultMode = async () => (await api('GET', url + '/api/config/default-permission-mode'))[1].mode;
    for (const [mode, label] of [['auto', '自动模式'], ['default', '默认权限']]) {
      await page.keyboard.press('Control+,');
      const select = page.locator('[data-settings-permission-mode]');
      const current = await defaultMode();
      await until(async () => await select.inputValue() === current); // 设置页自己的值读回来之后再改
      await sleep(200);
      await select.selectOption(mode);
      await until(async () => await defaultMode() === mode);
      await page.keyboard.press('Escape');
      await page.locator('[data-settings-window]').waitFor({ state: 'detached' });
      await until(async () => await homePermission.getAttribute('aria-label') === label, 3000);
      labels.push(await homePermission.getAttribute('aria-label'));
    }
    check(`${theme} 设置里改默认权限后首页跟着变`, labels.join() === '自动模式,默认权限', labels);

    const sessionPermission = (label) => page.locator(`.ace-session-panel [data-composer-control="permission"] button[aria-label="${label}"]`);
    await row(first).click();
    await sessionPermission('完全访问权限').waitFor();
    await sleep(300);
    failPermission = true;
    await sessionPermission('完全访问权限').click();
    await page.locator('.ace-composer-permission-menu').getByText('默认权限', { exact: true }).click();
    await page.getByText(/权限模式切换失败/).first().waitFor();
    await sleep(300);
    check(`${theme} 改权限失败时退回原样`, await sessionPermission('完全访问权限').count() === 1);
    failPermission = false;

    // 后台默认改成自动模式:和首页上次显示的、刚才那个会话的都不同,才分得清新会话拿到的是哪一个。
    await api('PUT', url + '/api/config/default-permission-mode', { mode: 'auto' });
    // 从托盘新建:不沿用正开着的会话的模型和权限。
    await page.evaluate(() => window.aceDesktop_createNewSession());
    await sessionPermission('自动模式').waitFor({ timeout: 5000 }).catch(() => {});
    check(`${theme} 从托盘新建的会话是后台默认权限`, await sessionPermission('自动模式').count() === 1);

    // 首页发出第一条消息:进新会话,消息和回复都在。刚从完全访问权限的会话过来,默认权限还没读回来。
    await row(first).click();
    await sessionPermission('完全访问权限').waitFor();
    slow['default-permission-mode'] = 3000;
    await page.locator('[data-tour-target="sidebar-new-task"]').click();
    const input = page.locator('.ace-home-composer [data-slate-editor="true"]');
    await input.click();
    await page.keyboard.type('hello from home');
    const homeLabel = await page.locator('.ace-home-composer [data-composer-control="permission"] button').first().getAttribute('aria-label');
    const creating = page.waitForResponse((response) => response.request().method() === 'POST' && /\/sessions$/.test(new URL(response.url()).pathname));
    await page.keyboard.press('Enter');
    const response = await creating;
    const { session_id: made } = await response.json();
    const sentMode = response.request().postDataJSON().permission_mode;
    const [, madeMode] = await api('GET', `${url}/api/sessions/${made}/permissions`);
    check(`${theme} 从完全访问权限的会话回首页发消息,新会话用后台的默认权限`,
      homeLabel !== '完全访问权限' && sentMode === undefined && madeMode.mode === 'auto', { homeLabel, sentMode, madeMode });
    slow['default-permission-mode'] = 0;
    await api('PUT', url + '/api/config/default-permission-mode', { mode: 'default' });
    const sent = await page.locator('.ace-session-panel [data-chat-row="true"]').filter({ hasText: 'hello from home' }).first()
      .waitFor({ timeout: 8000 }).then(() => true, () => false);
    const answered = await until(async () => /\bn3\b/.test((await page.locator('.ace-session-panel').innerText().catch(() => '')) || ''), 8000);
    check(`${theme} 首页发出第一条消息进入新会话`, sent && answered && await page.locator('[data-session-content-loading]').count() === 0, { sent, answered });

    // 正在回复时来回切:每次切回都要接上,最后一个编号都不能少。
    await row(first).click();
    await sleep(300);
    await api('POST', `${url}/api/sessions/${first}/messages`, { text: '数数' });
    for (let turn = 0; turn < 5; turn += 1) {
      await sleep(350);
      await row(turn % 2 ? first : second).click();
    }
    await sleep(200);
    await row(first).click();
    await until(async () => (await api('GET', `${url}/api/sessions/${first}/runtime`))[1]?.busy === false, 15000);
    await sleep(500);
    const body = await page.locator('.ace-session-panel [data-chat-row="true"]').allInnerTexts();
    const got = new Set((body.join(' ').match(/\bn\d+\b/g) || []));
    const missing = Array.from({ length: STREAM_PARTS }, (_, i) => `n${i + 1}`).filter((part) => !got.has(part));
    check(`${theme} 切回正在回复的会话不缺字`, missing.length === 0, missing);

    // 分叉:新会话照抄原会话的模型和权限,读得再慢也不空一下。只在最后做,它会往侧栏里多加一行。
    if (theme === themes.at(-1)) {
      const [, history] = await api('GET', `${url}/api/sessions/${first}/messages?limit=200`);
      const answer = history.messages.filter((message) => message.role === 'assistant').at(-1);
      Object.assign(slow, { model: 1000, permissions: 1000 });
      await startPainted();
      const forking = page.waitForResponse((response) => /\/fork$/.test(new URL(response.url()).pathname));
      await page.evaluate((messageId) => {
        window.clicked = performance.now();
        window.dispatchEvent(new CustomEvent('acecode:desktop-context-action', { detail: { action: 'fork_message', target: { type: 'message', messageId } } }));
      }, answer.id || answer.uuid);
      const forked = await (await forking).json();
      await sleep(600);
      const states = { model: await page.evaluate(() => window.paintedModel.map(([, state]) => state)), permission: (await readPermissions()).map(([, state]) => state) };
      const heading = await page.locator('.ace-topbar').first().innerText();
      check(`${theme} 分叉后模型和权限不空一下`, heading.includes(forked.title)
        && states.model.every((state) => state === '1/1/有深度') && states.permission.every((state) => state === '1/完全访问权限'), { heading, states });
    }
    await context.close();
  }
  check('切换期间确实有检查更新在进行', updateChecks > 0, updateChecks);
  check('页面没有报错', pageErrors.length === 0, pageErrors);
} finally {
  await browser?.close();
  await stopDaemon(daemon);
  model.close();
  model.closeAllConnections?.();
  fs.closeSync(log);
  if (results.length > 0 && results.every(([, ok]) => ok)) fs.rmSync(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
  else console.log('kept for inspection: ' + root);
}
const failed = results.filter(([, ok]) => !ok).length;
console.log(`${results.length - failed}/${results.length} passed`);
if (failed > 0) process.exitCode = 1;
