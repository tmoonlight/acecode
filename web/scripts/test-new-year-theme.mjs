// 元旦主题在真实 daemon + 真实页面里的样子:第一次打开自动启用、两个按钮、首页动画、菜单遮挡、文字清晰度。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-new-year-theme.mjs
// ACE_WEB_DIST 可指定前端构建目录(默认 web/dist);ACE_SHOTS 指定目录时存截图。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
//   1. 元旦当天第一次打开:自动换上、首页右下角有「还原旧主题」「使用该主题」;没点就刷新,按钮还在;
//      点「还原旧主题」回到原来的主题且不再出现;点「使用该主题」保留主题、按钮消失;节日过后第一次打开不换;
//   2. 天上的光不依赖显卡把透明像素叠加上去;2027 顶替首页图标,与标题左右对齐、不被高楼挡住;关掉「天气效果」动画照样播;离开首页就停,回来直接是 2027;点夜空放一朵;换成别的主题后画布拆掉;
//   3. 项目、模型、权限、加号、斜杠菜单都不被输入框的几个图层盖住;窄窗口里按钮不压建议卡片;
//   4. 收起侧栏后动画层与壁纸对齐;输入框文字和占位提示的位置与别的主题一致;
//   5. 直接打开某个会话时(升级后回到上次会话)同样换上,不弹提示,回到首页右下角才有那两个按钮;
//   6. 首页的侧栏和卡片微微透出夜景、与后面的画面对得上;打开会话就恢复成不透明的底色;
//   7. 原来用自定义主题的人能还原回去;桌面版窗口隐藏时停画,回来接着画。
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import { createHash } from 'node:crypto';
import net from 'node:net';
import { deflateSync } from 'node:zlib';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { withoutAccount } from './no-account.mjs';

const web = fileURLToPath(new URL('../', import.meta.url));
const binary = process.env.ACE_DAEMON_BINARY;
if (!binary) throw new Error('set ACE_DAEMON_BINARY to a built acecode executable');
const dist = path.resolve(process.env.ACE_WEB_DIST || path.join(web, 'dist'));
const shots = process.env.ACE_SHOTS ? path.resolve(process.env.ACE_SHOTS) : '';
if (shots) fs.mkdirSync(shots, { recursive: true });
const modulePath = process.env.ACE_PLAYWRIGHT_MODULE;
const { chromium } = await import(modulePath ? pathToFileURL(path.resolve(modulePath)).href : 'playwright');

let failed = 0;
const check = (name, ok, detail = '') => {
  if (!ok) failed += 1;
  console.log((ok ? '[pass] ' : '[FAIL] ') + name + (ok ? '' : ' :: ' + JSON.stringify(detail).slice(0, 700)));
};
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const freePort = () => new Promise((resolve) => {
  const server = net.createServer();
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => resolve(port)); });
});
const tempBase = process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(process.env.TMPDIR || '/tmp');
const root = fs.mkdtempSync(path.join(process.env.ACE_TEMP || tempBase, 'ace-new-year-'));
const children = [];

// 每个用例一份全新的配置目录:自动启用每台电脑只有一次。
async function startDaemon(name, webUi = {}, prepare = () => {}) {
  const profile = path.join(root, name);
  const workspace = path.join(profile, 'work');
  for (const dir of [workspace, path.join(profile, '.acecode'), path.join(profile, 'AppData')]) fs.mkdirSync(dir, { recursive: true });
  const config = path.join(profile, '.acecode', 'config.json');
  if (!fs.existsSync(config)) fs.writeFileSync(config, JSON.stringify({
    saved_models: [{ name: '模型', provider: 'openai', base_url: 'http://127.0.0.1:9/v1', api_key: 'fixture', model: 'm' }],
    default_model_name: '模型',
    network: { proxy_mode: 'off' },
    upgrade: { base_url: 'http://127.0.0.1:9/' },
    web_ui: { follow_up_prompts: false, home_intent_prompts: false, theme: 'light', color_theme: 'orange', ...webUi },
  }));
  prepare(path.join(profile, '.acecode', 'themes'));
  const port = await freePort();
  const url = `http://127.0.0.1:${port}`;
  const env = { ...process.env, HOME: profile, USERPROFILE: profile, APPDATA: path.join(profile, 'AppData'),
    LOCALAPPDATA: path.join(profile, 'AppData'), NO_PROXY: '127.0.0.1,localhost', HTTP_PROXY: '', HTTPS_PROXY: '', ALL_PROXY: '' };
  const child = spawn(binary, ['daemon', '--foreground', `--port=${port}`, `--cwd=${workspace}`,
    `--run-dir=${path.join(profile, 'run')}`, `--static-dir=${dist}`],
  { cwd: workspace, env, windowsHide: true, stdio: ['ignore', fs.openSync(path.join(profile, 'daemon.log'), 'w'), 'ignore'] });
  children.push(child);
  for (let i = 0; i < 200; i += 1) {
    try { if ((await fetch(url + '/api/health')).ok) break; } catch { await sleep(100); }
  }
  const prefs = async () => (await fetch(url + '/api/config/ui-preferences')).json();
  const stop = () => new Promise((resolve) => { child.once('exit', resolve); child.kill(); });
  return { url, prefs, profile, workspace, stop };
}

const launchOptions = process.env.ACE_CHROMIUM_EXECUTABLE ? { executablePath: process.env.ACE_CHROMIUM_EXECUTABLE } : { channel: process.env.ACE_BROWSER_CHANNEL || undefined };
const browser = await chromium.launch({ headless: true, ...launchOptions, args: ['--enable-gpu', '--ignore-gpu-blocklist', '--enable-unsafe-swiftshader', ...(process.platform === 'win32' ? ['--use-angle=d3d11'] : [])] });
// 页面里的日期固定在某一天;时间照常往前走。
async function open(url, { date = '2027-01-01T09:00:00', width = 1600, height = 960, reducedMotion = 'reduce', ready = '.ace-home-composer', floatTargets = true } = {}) {
  const context = await browser.newContext({ viewport: { width, height }, reducedMotion });
  await withoutAccount(context);
  // 装作显卡不能画到浮点贴图。
  if (!floatTargets) await context.addInitScript(() => {
    const original = WebGL2RenderingContext.prototype.getExtension;
    WebGL2RenderingContext.prototype.getExtension = function getExtension(name) {
      if (name === 'EXT_color_buffer_float' || name === 'EXT_color_buffer_half_float') return null;
      return original.call(this, name);
    };
  });
  // 读得到画布上最后一帧。
  await context.addInitScript(() => {
    const getContext = HTMLCanvasElement.prototype.getContext;
    HTMLCanvasElement.prototype.getContext = function contextWithBuffer(type, options) {
      return getContext.call(this, type, type === 'webgl2' ? { ...options, preserveDrawingBuffer: true } : options);
    };
  });
  await context.addInitScript((start) => {
    const RealDate = Date;
    const shift = new RealDate(start).getTime() - RealDate.now();
    globalThis.Date = class extends RealDate {
      constructor(...args) { if (args.length) super(...args); else super(RealDate.now() + shift); }
      static now() { return RealDate.now() + shift; }
    };
  }, date);
  const page = await context.newPage();
  page.errors = [];
  page.on('pageerror', (error) => page.errors.push(String(error)));
  await page.goto(url);
  await page.waitForSelector(ready, { timeout: 30000 });
  return page;
}
const themeOf = (page) => page.evaluate(() => document.documentElement.getAttribute('data-color-theme'));
const waitTheme = (page, id) => page.waitForFunction((want) => document.documentElement.getAttribute('data-color-theme') === want, id, { timeout: 10000 }).then(() => true, () => false);
const choice = (page) => page.locator('.ace-seasonal-theme-choice');
const shot = (page, name) => (shots ? page.screenshot({ path: path.join(shots, `${name}.png`) }) : null);
// 画布在动:隔一会儿抓两次右侧天空与水面,像素不一样。
const moving = async (page) => {
  const canvas = page.locator('.ace-home-theme-scene > canvas');
  if (!await canvas.count()) return false;
  const clip = await page.evaluate(() => { const r = document.querySelector('.ace-home-theme-scene').getBoundingClientRect(); return { x: r.left, y: r.top + r.height * 0.86, width: 240, height: r.height * 0.12 }; });
  const a = await page.screenshot({ clip });
  await sleep(700);
  return !a.equals(await page.screenshot({ clip }));
};
// 水面会动也可能整片夜空都是透明的。读合成后的画布，要求亮点有足够的 alpha，
// 避免只在保留透明像素 RGB 的合成器上看得到。烟花的取样区域对应默认的宽窗口。
async function checkSkyLights(page, label) {
  const lights = await page.evaluate(async () => {
    const canvas = document.querySelector('.ace-home-theme-scene > canvas');
    const gl = canvas.getContext('webgl2');
    const count = (x, y, w, h) => {
      const width = Math.floor(w * canvas.width);
      const height = Math.floor(h * canvas.height);
      const pixels = new Uint8Array(width * height * 4);
      gl.readPixels(Math.floor(x * canvas.width), Math.floor((1 - y - h) * canvas.height),
        width, height, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
      let bright = 0;
      for (let i = 0; i < pixels.length; i += 4) {
        if (pixels[i + 3] > 128 && Math.max(pixels[i], pixels[i + 1], pixels[i + 2]) > 160) bright += 1;
      }
      return bright;
    };
    // 在绘制帧内读取，避开浏览器提交后清空的缓冲区。烟花位置、绽放时间有随机性。
    const layer = canvas.getBoundingClientRect();
    const year = document.querySelector('.ace-home-year').getBoundingClientRect();
    let digits = 0;
    let sparks = 0;
    for (let i = 0; i < 20; i += 1) {
      await new Promise(requestAnimationFrame);
      digits = Math.max(digits, count((year.left - layer.left) / layer.width, (year.top - layer.top) / layer.height, year.width / layer.width, year.height / layer.height));
      sparks = Math.max(sparks, count(0, 0.05, 0.22, 0.48));
      if (digits > 100 && sparks > 50) break;
      await new Promise((resolve) => setTimeout(resolve, 150));
    }
    return { digits, sparks };
  });
  check(`${label}标题上面的 2027 可见`, lights.digits > 100, lights);
  check(`${label}左侧夜空有烟花绽放`, lights.sparks > 50, lights);
}
// 标题上面 2027 的亮点:总数、最后一位的个数、看得见的左右边缘(CSS 像素),以及标题文字看得见的左右边缘。
const yearLights = (page) => page.evaluate(async () => {
  const canvas = document.querySelector('.ace-home-theme-scene > canvas');
  const gl = canvas.getContext('webgl2');
  const layer = canvas.getBoundingClientRect();
  const year = document.querySelector('.ace-home-year').getBoundingClientRect();
  const k = canvas.width / layer.width;
  const pad = 14;
  const [width, height] = [Math.round((year.width + pad * 2) * k), Math.round(year.height * k)];
  const data = new Uint8Array(width * height * 4);
  await new Promise(requestAnimationFrame);
  gl.bindFramebuffer(gl.FRAMEBUFFER, null);
  gl.readPixels(Math.round((year.left - pad - layer.left) * k), Math.round(canvas.height - (year.bottom - layer.top) * k), width, height, gl.RGBA, gl.UNSIGNED_BYTE, data);
  let [total, last, left, right] = [0, 0, Infinity, -Infinity];
  for (let at = 0; at < data.length; at += 4) {
    if (data[at + 3] < 120 || Math.max(data[at], data[at + 1], data[at + 2]) < 160) continue;
    const x = year.left - pad + ((at / 4) % width) / k;
    total += 1;
    if (x > year.left + year.width * 0.79) last += 1;
    left = Math.min(left, x);
    right = Math.max(right, x);
  }
  const title = document.querySelector('.ace-home-title');
  const style = getComputedStyle(title);
  const box = title.getBoundingClientRect();
  const context = document.createElement('canvas').getContext('2d');
  context.font = `${style.fontWeight} ${style.fontSize} ${style.fontFamily}`;
  context.letterSpacing = style.letterSpacing;
  const text = context.measureText(title.textContent);
  const start = box.left + (box.width - text.width) / 2;
  return { total, last, left, right, titleLeft: start - text.actualBoundingBoxLeft, titleRight: start + text.actualBoundingBoxRight, gap: box.top - year.bottom };
});
const overlaps = (a, b) => a.x < b.x + b.width - 1 && b.x < a.x + a.width - 1 && a.y < b.y + b.height - 1 && b.y < a.y + a.height - 1;

async function firstOpen() {
  const { url, prefs } = await startDaemon('restore');
  const page = await open(url);
  // 界面先换色，保存完成后才出现选择按钮。等到这时再读 daemon 的配置。
  await choice(page).waitFor({ timeout: 15000 });
  const saved = await prefs();
  check('元旦第一次打开自动换上', await themeOf(page) === 'new-year-2027' && saved.color_theme === 'new-year-2027', saved);
  check('右下角是还原旧主题和使用该主题', (await choice(page).locator('button').allTextContents()).join() === '还原旧主题,使用该主题');
  const box = await choice(page).boundingBox();
  check('首页图标让位给 2027', await page.locator('.ace-home-logo').count() === 0 && await page.locator('.ace-home-year').count() === 1);
  check('按钮在首页右下角', box.x + box.width > 1500 && box.y + box.height > 900, box);
  await page.waitForSelector('.ace-home-theme-scene > canvas[data-ready="true"]', { timeout: 15000 });
  await sleep(4300); await shot(page, 'first-2026');
  await sleep(4200); await shot(page, 'first-2027');
  await checkSkyLights(page, '');
  const wide = await yearLights(page);
  check('2027 紧贴标题,左右边缘对齐', Math.abs(wide.left - wide.titleLeft) < 3 && Math.abs(wide.right - wide.titleRight) < 3 && wide.gap >= 0 && wide.gap < 24, wide);
  // 窄高窗口里高楼正好在最后一位后面。
  await page.setViewportSize({ width: 900, height: 1100 });
  await sleep(700);
  const tall = await yearLights(page);
  check('高楼不挡 2027', tall.last > wide.last * 0.6, { wide, tall });
  await shot(page, 'tall');
  await page.setViewportSize({ width: 1600, height: 960 });
  await sleep(700);
  check('系统要求减少动态效果时动画照样播', await moving(page));
  // 颜色值超过透明度的像素只在一部分电脑上看得见:1.0.68 天上的烟花和无人机全是这种,别的电脑上只剩水里的倒影。
  const pixels = await page.evaluate(async () => {
    const canvas = document.querySelector('.ace-home-theme-scene > canvas');
    const gl = canvas.getContext('webgl2');
    await new Promise(requestAnimationFrame);
    const data = new Uint8Array(canvas.width * canvas.height * 4);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.readPixels(0, 0, canvas.width, canvas.height, gl.RGBA, gl.UNSIGNED_BYTE, data);
    let illegal = 0;
    for (let at = 0; at < data.length; at += 4) {
      const light = Math.max(data[at], data[at + 1], data[at + 2]);
      if (light > data[at + 3] + 1) illegal += 1;
    }
    return { illegal };
  });
  check('天上的光带着足够的透明度', pixels.illegal === 0 && wide.total > 200, { ...pixels, ...wide });
  await page.reload();
  await choice(page).waitFor({ timeout: 10000 }).catch(() => {});
  check('没点按钮就重开,按钮还在', await choice(page).count() === 1 && await themeOf(page) === 'new-year-2027');
  await choice(page).getByText('还原旧主题').click();
  check('还原旧主题', await waitTheme(page, 'orange'));
  await sleep(500);
  check('还原后配置写回、画布拆掉、按钮消失', (await prefs()).color_theme === 'orange' && await page.locator('.ace-home-theme-scene').count() === 0 && await choice(page).count() === 0, await prefs());
  await page.reload();
  await page.waitForSelector('.ace-home-composer');
  await sleep(1500);
  check('还原之后再打开不会又换上', await themeOf(page) === 'orange' && await choice(page).count() === 0);
  check('还原后图标回来、2027 的位置收走', await page.locator('.ace-home-year').count() === 0 && await page.locator('.ace-home-logo-fallback').getAttribute('data-custom-logo') === null);
  check('页面没有报错', page.errors.length === 0, page.errors);
  await page.context().close();
}

async function keepAndPlay() {
  const { url, prefs } = await startDaemon('keep', { theme_effects: false, code_theme: 'light' });
  const page = await open(url, { floatTargets: false });
  await waitTheme(page, 'new-year-2027');
  await choice(page).getByText('使用该主题').click();
  await page.waitForSelector('.ace-home-theme-scene > canvas[data-ready="true"]', { timeout: 15000 });
  check('使用该主题后按钮消失、主题保留', await choice(page).count() === 0 && await themeOf(page) === 'new-year-2027' && (await prefs()).color_theme === 'new-year-2027');
  check('关掉天气效果动画照样播', (await prefs()).theme_effects === false && await moving(page));
  check('首页不画天气', await page.locator('.ace-weather-back').count() === 0);
  await sleep(7000);
  await page.mouse.click(420, 220);
  await sleep(1500);
  await shot(page, 'click-sky');
  await checkSkyLights(page, '没有浮点颜色缓冲扩展时，');
  // 收侧栏:动画层与壁纸(外壳的 ::before)左边对齐。
  await page.locator('.ace-topbar button').first().click();
  await sleep(700);
  const edges = await page.evaluate(() => [document.querySelector('.ace-home-theme-scene').getBoundingClientRect().left,
    parseFloat(getComputedStyle(document.querySelector('.ace-app-shell'), '::before').left)]);
  check('收起侧栏后动画层与壁纸对齐', Math.abs(edges[0] - edges[1]) < 1, edges);
  await shot(page, 'sidebar-collapsed');
  await page.locator('.ace-topbar button').first().click();
  await sleep(500);
  // 菜单:每个菜单中心点最上层的元素必须属于这个菜单。
  const menus = [
    ['项目', () => page.locator('.ace-home-project-row').click(), '.ace-home-project-menu'],
    ['斜杠', async () => { await page.locator('.ace-rich-composer-input').click(); await page.keyboard.type('/'); }, '[role="listbox"], .ace-slash-dropdown, [data-composer-dropdown]'],
  ];
  for (const [name, act, selector] of menus) {
    await act();
    await sleep(500);
    const top = await page.evaluate((query) => {
      const menu = [...document.querySelectorAll(query)].find((node) => node.getBoundingClientRect().height > 20);
      if (!menu) return 'missing';
      const r = menu.getBoundingClientRect();
      for (const [fx, fy] of [[0.5, 0.5], [0.5, 0.1], [0.5, 0.9], [0.1, 0.5], [0.9, 0.5]]) {
        const hit = document.elementFromPoint(r.left + r.width * fx, Math.min(innerHeight - 2, r.top + r.height * fy));
        if (!menu.contains(hit)) return `covered by ${hit?.className}`;
      }
      return 'ok';
    }, selector);
    check(`${name}菜单没有被盖住`, top === 'ok', top);
    await shot(page, `menu-${name}`);
    await page.keyboard.press('Escape');
    await page.keyboard.press('Backspace');
    await sleep(200);
  }
  for (const [name, text] of [['权限', '默认权限'], ['模型', '模型']]) {
    await page.locator('[data-speech-footer="true"] button').filter({ hasText: text }).first().click();
    await sleep(500);
    await shot(page, `menu-${name}`);
    await page.keyboard.press('Escape');
    await sleep(200);
  }
  check('页面没有报错', page.errors.length === 0, page.errors);
  await page.context().close();
}

// 一份最小的已安装自定义主题。
function pngBytes(width, height, rgb) {
  const crcTable = Array.from({ length: 256 }, (_, n) => { let c = n; for (let k = 0; k < 8; k += 1) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; return c >>> 0; });
  const crc = (bytes) => { let c = 0xffffffff; for (const byte of bytes) c = crcTable[(c ^ byte) & 255] ^ (c >>> 8); return (c ^ 0xffffffff) >>> 0; };
  const chunk = (type, data) => {
    const body = Buffer.concat([Buffer.from(type), data]);
    const out = Buffer.alloc(body.length + 8);
    out.writeUInt32BE(data.length, 0); body.copy(out, 4); out.writeUInt32BE(crc(body), body.length + 4);
    return out;
  };
  const header = Buffer.alloc(13);
  header.writeUInt32BE(width, 0); header.writeUInt32BE(height, 4); header[8] = 8; header[9] = 2;
  const row = Buffer.concat([Buffer.from([0]), ...Array.from({ length: width }, () => Buffer.from(rgb))]);
  return Buffer.concat([Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]), chunk('IHDR', header),
    chunk('IDAT', deflateSync(Buffer.concat(Array.from({ length: height }, () => row)))), chunk('IEND', Buffer.alloc(0))]);
}
function installCustomTheme(themes) {
  const keys = ['bg', 'surface', 'surface-alt', 'surface-hi', 'shell-hi', 'shell-bg', 'border', 'border-soft', 'fg', 'fg-2', 'fg-mute', 'accent',
    'accent-bg', 'accent-soft', 'ok', 'ok-bg', 'ok-border', 'warn', 'warn-bg', 'danger', 'danger-bg', 'code-bg', 'code-fg', 'code-line',
    'selection', 'on-selection', 'send-bg', 'send-fg'];
  const image = pngBytes(64, 48, [40, 120, 80]);
  const asset = { bytes: image.length, sha256: createHash('sha256').update(image).digest('hex') };
  const dir = path.join(themes, 'ai-restore-me', '1.0.0');
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, 'theme.json'), JSON.stringify({ schema_version: 1, id: 'ai-restore-me', name: '旧主题', version: '1.0.0', mode: 'light',
    colors: Object.fromEntries(keys.map((key) => [key, key.includes('bg') || key.startsWith('surface') ? '#EAF5EE' : '#1F5A3A'])), background: asset, thumbnail: asset }));
  for (const name of ['background.png', 'thumbnail.png']) fs.writeFileSync(path.join(dir, name), image);
  fs.writeFileSync(path.join(themes, 'ai-restore-me', 'installed.json'), JSON.stringify({ version: '1.0.0' }));
}

// 用自定义主题的人:还原要回到那个主题,壁纸和配色都在。顺带看窗口隐藏时停不停。
async function restoreCustom() {
  const { url, prefs } = await startDaemon('custom', { color_theme: 'ai-restore-me' }, installCustomTheme);
  const page = await open(url);
  check('原来用自定义主题也自动换上', await waitTheme(page, 'new-year-2027'));
  await page.waitForSelector('.ace-home-theme-scene > canvas[data-ready="true"]', { timeout: 15000 });
  await sleep(1500);
  const window = (visible) => page.evaluate((detail) => dispatchEvent(new CustomEvent('acecode:desktop-window-visibility', { detail })), visible);
  await window(false);
  await sleep(300);
  check('桌面窗口最小化或收进托盘时停画', !await moving(page));
  await window(true);
  await sleep(300);
  check('窗口回来接着画', await moving(page));
  await choice(page).getByText('还原旧主题').click();
  const back = await waitTheme(page, 'ai-restore-me');
  await sleep(400);
  const state = await page.evaluate(() => ({ wallpaper: document.documentElement.getAttribute('data-theme-wallpaper'),
    installed: document.documentElement.getAttribute('data-installed-theme'), mode: document.documentElement.getAttribute('data-theme') }));
  check('还原到自定义主题', back && state.wallpaper === 'true' && state.installed === 'ai-restore-me' && state.mode === 'light'
    && (await prefs()).color_theme === 'ai-restore-me', state);
  check('页面没有报错', page.errors.length === 0, page.errors);
  await page.context().close();
}

async function layoutAndSeason() {
  const { url } = await startDaemon('layout');
  const late = await open(url, { date: '2027-02-01T09:00:00' });
  await sleep(1500);
  check('节日过后第一次打开不换', await themeOf(late) === 'orange' && await choice(late).count() === 0);
  // 相对输入框卡片量:2027 比首页图标高一点,整块内容会低几像素。
  const spots = (page) => page.evaluate(() => {
    const card = document.querySelector('.ace-inputbar-hero-card').getBoundingClientRect();
    const pick = (node) => { const range = document.createRange(); range.selectNodeContents(node); const r = range.getBoundingClientRect(); return [Math.round(r.left - card.left), Math.round(r.top - card.top)]; };
    return { placeholder: pick(document.querySelector('.ace-rich-composer-placeholder')), card: Math.round(card.height) };
  });
  const plain = await spots(late);
  await late.context().close();
  const page = await open(url);
  await waitTheme(page, 'new-year-2027');
  await sleep(800);
  const themed = await spots(page);
  check('占位提示和输入框高度与别的主题一致', JSON.stringify(plain) === JSON.stringify(themed), { plain, themed });
  await page.setViewportSize({ width: 1000, height: 680 });
  await sleep(600);
  const buttons = await choice(page).boundingBox();
  const cards = await Promise.all((await page.locator('.ace-home-hint-card').all()).map((card) => card.boundingBox()));
  check('窄窗口里按钮不压建议卡片', cards.every((card) => !overlaps(card, buttons)), { buttons, cards });
  await sleep(7500);
  await shot(page, 'narrow');
  await page.setViewportSize({ width: 1600, height: 960 });
  check('页面没有报错', page.errors.length === 0, page.errors);
  await page.context().close();
}

// 桌面版升级后会直接回到上次的会话,看不到首页右下角的按钮。
// 磨砂质感:侧栏(连顶栏左边那一截)和卡片的底图、底色、有没有实时模糊,以及底图偏离实际位置最多几像素。
const glass = (page) => page.evaluate(() => {
  const look = (selector, pseudo) => {
    const element = document.querySelector(selector);
    if (!element) return null;
    const style = getComputedStyle(element, pseudo);
    return { image: style.backgroundImage.includes('url('), color: style.backgroundColor, line: style.borderRightColor };
  };
  const scene = document.querySelector('.ace-home-theme-scene')?.getBoundingClientRect();
  const panes = [...document.querySelectorAll('.ace-home-hint-card, .ace-home-project-row, .ace-inputbar-hero-card, .ace-inputbar-hero-card .ace-rich-composer-input, .ace-inputbar-hero-card [data-speech-footer="true"]')];
  const off = Math.max(...panes.map((pane) => {
    const box = pane.getBoundingClientRect();
    const at = (name) => parseFloat(pane.style.getPropertyValue(name));
    const wrong = Math.max(Math.abs(at('--ace-glass-right') - (scene.right - box.left - pane.clientLeft)), Math.abs(at('--ace-glass-top') - (scene.top - box.top - pane.clientTop)));
    return Number.isFinite(wrong) ? wrong : 9999;
  }));
  return { panes: panes.length, off, sidebar: look('.ace-sidebar'), topbar: look('.ace-topbar', '::before'), card: look('.ace-home-hint-card', '::before'),
    live: [...document.querySelectorAll('.ace-app-shell *')].filter((element) => ['', '::before'].some((pseudo) => (getComputedStyle(element, pseudo || null).backdropFilter || 'none') !== 'none')).length };
});
// 主题自己的侧栏底色和边线(bundledThemes.js 的 shell-bg / border)。
const opaque = (part) => part && !part.image && part.color === 'rgb(15, 15, 15)' && part.line === 'rgb(51, 51, 51)';

async function fromSession() {
  const first = await startDaemon('session');
  const { profile, workspace } = first;
  const api = async (method, route, body) => (await fetch(first.url + route, { method, headers: { 'Content-Type': 'application/json' }, body: body ? JSON.stringify(body) : undefined })).json();
  const { hash } = await api('POST', '/api/workspaces', { cwd: workspace });
  const { session_id: id } = await api('POST', `/api/workspaces/${hash}/sessions`, {});
  // 空会话不落盘,起个标题才有记录文件。
  await api('PUT', `/api/workspaces/${hash}/sessions/${id}/title`, { title: '首页烟花' });
  await first.stop();
  const projects = path.join(profile, '.acecode', 'projects');
  const dir = fs.readdirSync(projects).find((name) => fs.existsSync(path.join(projects, name, `${id}.meta.json`)));
  const lines = [
    ['user', '帮我把首页的烟花改成两侧各放一朵'],
    ['assistant', '已经改好，两侧各放一朵：\n\n```js\nconst side = index % 2 ? \'left\' : \'right\';\nlaunch({ side, radius: 150 }); // 交替\n```\n\n| 位置 | 半径 |\n| --- | --- |\n| 左 | 150 |\n| 右 | 150 |\n\n`npm test` 通过，**没有**改动其它文件。'],
    ['user', '好，提交'],
  ];
  fs.writeFileSync(path.join(projects, dir, `${id}.jsonl`), lines.map(([role, content], i) => JSON.stringify({ role, content,
    timestamp: new Date(Date.parse('2027-01-01T00:00:00Z') + i * 1000).toISOString(), uuid: `00000000-0000-4000-8000-${String(i).padStart(12, '0')}` })).join('\n') + '\n');
  const { url, prefs } = await startDaemon('session');
  const page = await open(`${url}/?open=${id}&workspace=${hash}`, { ready: '.ace-session-panel, .ace-chat-transcript-scroll' });
  check('从会话开始时也自动换上', await waitTheme(page, 'new-year-2027'));
  check('会话页不挂首页动画', await page.locator('.ace-home-theme-scene[data-visible="true"]').count() === 0);
  await shot(page, 'session');
  await sleep(2500);
  const inSession = await glass(page);
  check('会话页的侧栏是原来的不透明底色', opaque(inSession.sidebar) && opaque(inSession.topbar), inSession);
  check('换上时不弹提示', await page.locator('[role="status"]').filter({ hasText: /元旦|主题/ }).count() === 0 && await page.getByText('使用该主题').count() === 0);
  await page.locator('.ace-sidebar').getByText('新建任务').first().click();
  await page.waitForSelector('.ace-home-composer');
  await sleep(800);
  const atHome = await glass(page);
  check('首页的侧栏和卡片透出夜景', atHome.sidebar.image && atHome.topbar.image && atHome.card.image, atHome);
  check('底图和后面的画面对得上,也没有实时模糊', atHome.panes >= 8 && atHome.off < 1 && atHome.live === 0, atHome);
  // 输入框变高、窗口缩放、收起侧栏都会让卡片挪位。
  await page.locator('.ace-rich-composer-input').click();
  for (let line = 0; line < 4; line += 1) { await page.keyboard.type('一行'); await page.keyboard.press('Shift+Enter'); }
  await sleep(200);
  const typed = await glass(page);
  await page.setViewportSize({ width: 1280, height: 1100 });
  await sleep(400);
  const resized = await glass(page);
  await page.locator('.ace-topbar-navigation button').first().click();
  await sleep(600);
  const collapsed = await glass(page);
  check('卡片挪位以后底图跟着走', typed.off < 1 && resized.off < 1 && collapsed.off < 1, { typed, resized, collapsed });
  await page.locator('.ace-topbar-navigation button').first().click();
  await page.setViewportSize({ width: 1600, height: 960 });
  await page.locator('.ace-rich-composer-input').click();
  await page.keyboard.press('ControlOrMeta+a');
  await page.keyboard.press('Backspace');
  await sleep(600);
  await shot(page, 'glass');
  check('回到首页右下角有两个按钮', await choice(page).locator('button').count() === 2);
  await choice(page).getByText('使用该主题').click();
  check('选过之后不再出现', await choice(page).count() === 0 && (await prefs()).color_theme === 'new-year-2027');
  await page.locator('.ace-sidebar-session-row').first().click();
  await page.waitForSelector('.ace-home-composer', { state: 'detached' });
  await sleep(600);
  const again = await glass(page);
  check('再打开会话又恢复不透明', opaque(again.sidebar) && opaque(again.topbar), again);
  await page.keyboard.press('ControlOrMeta+,');
  await sleep(900);
  await page.getByText('外观', { exact: true }).first().click().catch(() => {});
  await sleep(900);
  await shot(page, 'settings');
  await page.locator('[data-theme-id="new-year-2027"]').first().scrollIntoViewIfNeeded().catch(() => {});
  check('设置里有元旦卡片且显示使用中', /使用中/.test(await page.locator('[data-theme-id="new-year-2027"]').first().textContent().catch(() => '')));
  check('页面没有报错', page.errors.length === 0, page.errors);
  await page.context().close();
}

try {
  // ACE_CASE=fromSession 这样只跑一个用例。
  const cases = [firstOpen, keepAndPlay, restoreCustom, layoutAndSeason, fromSession].filter((job) => !process.env.ACE_CASE || job.name === process.env.ACE_CASE);
  await Promise.all(cases.map((job) => job().catch((error) => check('用例跑完', false, String(error)))));
} finally {
  await browser.close();
  for (const child of children) child.kill();
  await sleep(500);
  try { fs.rmSync(root, { recursive: true, force: true }); } catch { /* daemon 退出慢时留给系统清理 */ }
}
console.log(failed ? `${failed} failed` : 'all passed');
process.exit(failed ? 1 : 0);
