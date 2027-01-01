// 手机配对弹窗(components/mobilePairing)。真实 daemon + 无头浏览器;桌面壳的桥接函数由脚本代答。
// Run from web (after `pnpm build`):
//   ACE_DAEMON_BINARY=<acecode 可执行文件> node scripts/test-mobile-pairing.mjs
// ACE_PAIRING_ARTIFACTS 指定截图目录;ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const web = fileURLToPath(new URL('../', import.meta.url));
const binary = process.env.ACE_DAEMON_BINARY;
if (!binary) throw new Error('set ACE_DAEMON_BINARY to a built acecode executable');
const modulePath = process.env.ACE_PLAYWRIGHT_MODULE;
const { chromium } = await import(modulePath ? pathToFileURL(path.resolve(modulePath)).href : 'playwright');
let failed = 0;
const check = (name, ok, detail = '') => {
  if (!ok) failed += 1;
  console.log(`${ok ? '[pass]' : '[FAIL]'} ${name}${ok ? '' : ` :: ${detail}`}`);
};
const port = await new Promise((resolve) => {
  const server = net.createServer();
  server.listen(0, '127.0.0.1', () => { const { port: free } = server.address(); server.close(() => resolve(free)); });
});
const root = fs.mkdtempSync(path.join(fs.realpathSync(os.tmpdir()), 'ace-pair-'));
const artifacts = process.env.ACE_PAIRING_ARTIFACTS || root;
const profile = path.join(root, 'profile');
fs.mkdirSync(path.join(profile, '.acecode'), { recursive: true });
fs.mkdirSync(path.join(root, 'Alpha'));
fs.writeFileSync(path.join(profile, '.acecode', 'config.json'), JSON.stringify({ network: { proxy_mode: 'off' } }));
// 不带 --desktop-managed:后台不会去读本机真实的登录凭据。
const daemon = spawn(binary, ['daemon', '--foreground', `--port=${port}`, `--run-dir=${path.join(root, 'run')}`,
  `--cwd=${path.join(root, 'Alpha')}`, `--static-dir=${path.join(web, 'dist')}`], {
  env: { ...process.env, HOME: profile, USERPROFILE: profile, APPDATA: profile, LOCALAPPDATA: profile }, stdio: 'ignore' });
const base = `http://127.0.0.1:${port}`;
let browser;
try {
  for (let i = 0; i < 100; i += 1) {
    if (await fetch(`${base}/api/health`).then((r) => r.ok, () => false)) break;
    await new Promise((resolve) => setTimeout(resolve, 150));
  }
  browser = await chromium.launch({ executablePath: process.env.ACE_CHROMIUM_EXECUTABLE, headless: true });
  const page = await browser.newPage({ viewport: { width: 1280, height: 860 } });
  // 图标和「登录」同一个条件:后台在账号接口里回答连不连得上 acecode.cc。由脚本代答,不碰真实登录。
  const service = { available: false, asked: 0, direct: 0, account: null, pending: false, logins: 0 };
  await page.route(/\/api\/desktop\/account(\/|\?|$)/, (route) => {
    service.asked += 1;
    if (route.request().url().includes('login')) { service.logins += 1; service.pending = true; }
    return route.fulfill({ json: { available: service.available, pending: service.pending, account: service.account, persistent: true, error: '', revision: 0 } });
  });
  // 登录后页面会等这个账号的模型出现才收起登录框,给它一个。
  await page.route(/\/api\/models(\?|$)/, async (route) => {
    const response = await route.fetch();
    const body = await response.json();
    const own = { name: '(acecode:7) aurora', provider: 'openai', model: 'aurora', managed: true };
    if (service.account) (Array.isArray(body) ? body : body.models).push(own);
    return route.fulfill({ response, json: body });
  });
  await page.route('https://acecode.cc/**', (route) => { service.direct += 1; return route.abort(); });
  await page.addInitScript(() => {
    window.__ACECODE_DESKTOP_SHELL__ = true; // 只有桌面版才同步账号
    window.__pairing = [];
    const devices = [
      { ref: 'a', since: 1798500000, everything: true, projects: [] },
      { ref: 'b', since: 1798500000, everything: false, projects: ['Alpha'] },
    ];
    // 短码有两种:ACE2 加 16 个字符;较早的 ACE1,112 个字符,下面换成它再看一次。
    window.__code = 'ACE20123456789ABCDEF';
    window.__life = 180;
    let enabled = true;
    let shown = null;
    window.aceDesktop_mobilePairing = async (args) => {
      window.__pairing.push(args);
      if (args.action === 'disable') { enabled = false; return { state: 'disabled' }; }
      if (args.action === 'begin') {
        enabled = enabled || !!args.enable;
        return { state: enabled ? 'opening' : 'disabled', devices };
      }
      // 和真实主机一样:码只给一次,之后是等待,到期后是失效。
      if (args.action === 'status') {
        if (window.__refused) return { state: window.__refused, until: 1893456000 };
        const now = Math.floor(Date.now() / 1000);
        if (shown?.id === args.id) return { state: shown.expires > now && !window.__taken ? 'waiting' : 'expired' };
        shown = { id: args.id, expires: now + window.__life };
        return { state: 'qr', invitation: { code: window.__code, expires: shown.expires } };
      }
      return { state: 'expired' };
    };
  });
  await page.goto(base);
  const open = page.getByRole('button', { name: '手机远程控制' });
  // 触发场景:连不上 acecode.cc,随后恢复,再断开。期望行为:图标和快捷菜单里的登录一起没有、一起出现,页面不另外探测。
  const menu = page.getByRole('button', { name: 'ACECode 快捷菜单' });
  const login = page.getByRole('menuitem', { name: '登陆ACEModel账号' });
  const visible = async (reachable) => {
    service.available = reachable;
    await menu.click(); // 打开菜单会重新同步一次
    await login.waitFor({ state: reachable ? 'visible' : 'hidden', timeout: 15000 });
    await open.waitFor({ state: reachable ? 'visible' : 'hidden', timeout: 5000 });
    const both = [await login.count(), await open.count()];
    await page.keyboard.press('Escape');
    return both;
  };
  await menu.waitFor({ timeout: 15000 });
  await page.waitForTimeout(500);
  check('连不上时没有登录也没有手机图标', service.asked > 0 && String(await visible(false)) === '0,0');
  check('连上后两个一起出现', String(await visible(true)) === '1,1');
  check('又断开时两个一起消失', String(await visible(false)) === '0,0');
  await visible(true);
  check('页面不自己探测 acecode.cc', service.direct === 0, String(service.direct));
  await open.locator('xpath=..').screenshot({ path: path.join(artifacts, 'pairing-button.png') });
  await open.click();
  const panel = page.getByRole('dialog', { name: '手机配对' });
  // 触发场景:电脑没登录就打开弹窗。期望行为:只有「登录」,不出二维码、没有开关,也不去向后台要码;登录完当场出码。
  const signIn = panel.getByRole('button', { name: '登录', exact: true });
  await signIn.waitFor({ timeout: 5000 });
  await page.waitForTimeout(600);
  check('没登录时只有登录按钮', await panel.getByRole('img').count() === 0 && await panel.getByRole('switch').count() === 0);
  check('没登录时不要码', await page.evaluate(() => window.__pairing.length) === 0);
  await panel.screenshot({ path: path.join(artifacts, 'pairing-sign-in.png') });
  await signIn.click();
  const waiting = page.locator('dialog[open][aria-labelledby="desktop-login-label"]');
  await waiting.waitFor({ timeout: 5000 });
  check('点登录只发起一次登录', service.logins === 1, String(service.logins));
  service.account = { id: 7, username: 'tester', wallet_balance: 0 };
  service.pending = false;
  await waiting.waitFor({ state: 'detached', timeout: 15000 });
  const image = panel.getByRole('img', { name: '手机配对二维码' });
  await image.waitFor({ timeout: 8000 });
  // 触发场景:打开配对弹窗。期望行为:只有二维码、已授权设备和一个开关,没有倒计时和刷新按钮,不选项目,也不提局域网。
  const words = await panel.innerText();
  check('没有项目选择', await panel.getByRole('combobox').count() === 0 && !words.includes('项目'), words);
  check('不提局域网', !words.includes('局域网'), words);
  check('没有倒计时和刷新按钮', !/\d:\d\d/.test(words) && await panel.getByRole('button').count() === 0, words);
  const asked = await page.evaluate(() => window.__pairing.filter((item) => item.action === 'begin').at(-1));
  check('不带授权范围', !('workspace' in asked), JSON.stringify(asked));
  // 33 = 25 格图案加四周各 4 格留白。中间盖了 logo,短码用最高一档纠错,比默认那档多 4 格。
  // 触发场景:二维码中间的 logo。期望行为:图片真的加载得到、居中,白边落在格线上,且不超过图案边长的四分之一(再大会扫不出)。
  const inspect = () => image.evaluate(async (svg) => {
    const picture = svg.querySelector('image');
    const source = new Image();
    source.src = picture.getAttribute('href');
    await source.decode();
    const number = (node, name) => Number(node.getAttribute(name));
    const border = svg.querySelector('rect');
    return { cells: svg.viewBox.baseVal.width, loaded: source.naturalWidth > 0, left: number(border, 'x'),
      border: number(border, 'width'), width: number(picture, 'width'),
      center: number(picture, 'x') + number(picture, 'width') / 2 };
  });
  const sound = (logo) => logo.loaded && Math.abs(logo.center - logo.cells / 2) < 0.01 && Number.isInteger(logo.left)
    && logo.border > logo.width && logo.border <= (logo.cells - 8) / 4;
  const short = await inspect();
  check('二维码足够稀疏', short.cells <= 33, String(short.cells));
  check('中间有带白边的 logo', sound(short), JSON.stringify(short));
  await panel.locator('summary').click();
  const rows = await panel.locator('details').innerText();
  check('只有限定了项目的旧授权才写范围', rows.includes('iPhone\n') && rows.includes('iPhone · Alpha') && !rows.includes('全部'), rows);
  await panel.screenshot({ path: path.join(artifacts, 'pairing.png') });
  // 触发场景:关掉再打开开关。期望行为:关掉后二维码消失、已授权设备还在;打开时带 enable,后台据此恢复。
  const toggle = panel.getByRole('switch', { name: '允许手机连接', exact: true });
  await toggle.click();
  await image.waitFor({ state: 'detached', timeout: 5000 });
  check('关掉后不再显示二维码,授权记录保留', await toggle.getAttribute('aria-checked') === 'false'
    && (await panel.locator('summary').innerText()).includes('(2)'));
  await panel.screenshot({ path: path.join(artifacts, 'pairing-off.png') });
  await toggle.click();
  await image.waitFor({ timeout: 5000 });
  check('再打开时重新启用', await page.evaluate(() => window.__pairing.filter((item) => item.action === 'begin').at(-1).enable === true)
    && await toggle.getAttribute('aria-checked') === 'true');
  // 触发场景:弹窗一直开着,二维码到期。期望行为:不用点,自己换一张新的,不提示失效;等新码时弹窗高度不变。
  const begins = () => page.evaluate(() => window.__pairing.filter((item) => item.action === 'begin').length);
  const height = () => panel.evaluate((node) => node.offsetHeight);
  await page.evaluate(() => { window.__life = 2; });
  await toggle.click();
  await toggle.click();
  await image.waitFor({ timeout: 5000 });
  const before = { begins: await begins(), height: await height() };
  await page.evaluate(() => {
    window.__life = 180;
    window.__code = 'ACE1100KB0*M0DY0W016C1PN1:Y1FGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGW69L4NPHPSNH0VV4*092FDATHACECODE.ASIA';
    window.__said = [];
    const dialog = document.querySelector('[role=dialog]');
    window.__watch = new MutationObserver(() => window.__said.push([dialog.offsetHeight, dialog.innerText.includes('二维码已失效')]));
    window.__watch.observe(dialog, { childList: true, subtree: true, characterData: true });
  });
  await page.waitForFunction((count) => window.__pairing.filter((item) => item.action === 'begin').length > count, before.begins, { timeout: 8000 });
  await image.waitFor({ timeout: 5000 });
  const seen = await page.evaluate(() => { window.__watch.disconnect(); return window.__said; });
  check('到期自动换一张新码,只换一次', await begins() === before.begins + 1, String(await begins() - before.begins));
  check('换码时不提示失效,弹窗不跳动', seen.length > 0
    && seen.every(([tall, said]) => !said && Math.abs(tall - before.height) <= 1), JSON.stringify([before.height, seen]));
  // 45 = 37 格图案加留白:这种码本来就有富余的纠错,加了 logo 也不该变密。
  const long = await inspect();
  check('换上的是新码', long.cells > short.cells && long.cells <= 45, String(long.cells));
  check('较早的短码中间也有 logo', sound(long), JSON.stringify(long));
  await panel.screenshot({ path: path.join(artifacts, 'pairing-long.png') });
  // 触发场景:另一个窗口也打开了配对弹窗,这边的码没到时间就被顶掉。
  // 期望行为:提示已失效,不自动换(否则两个窗口互相顶个不停);点「重新配对」才换。
  const held = await begins();
  await page.evaluate(() => { window.__taken = true; });
  await panel.getByText('二维码已失效').waitFor({ timeout: 5000 });
  await page.waitForTimeout(1500);
  check('被别的窗口顶掉时不抢回来', await begins() === held && await image.count() === 0);
  await page.evaluate(() => { window.__taken = false; });
  await panel.getByRole('button', { name: '重新配对' }).click();
  await image.waitFor({ timeout: 5000 });
  check('重新配对换一张新码', await begins() === held + 1);
  // 触发场景:中继要求登录,或这个账号的电脑满了。期望行为:说清原因、不出二维码、不自动重试;处理完点「重新配对」就好。
  for (const [state, said] of [['account', '请先登录 ACECode 账号'], ['full', '此账号连接的电脑已达上限'],
    ['blocked', '此账号的手机连接已被停用']]) {
    await page.evaluate((why) => { window.__refused = why; }, state);
    await toggle.click();
    await toggle.click();
    await panel.getByText(said).waitFor({ timeout: 5000 });
    const tries = await begins();
    await page.waitForTimeout(800);
    check(`中继拒绝时说明原因(${state})`, await image.count() === 0 && await begins() === tries);
    await panel.screenshot({ path: path.join(artifacts, `pairing-${state}.png`) });
    await page.evaluate(() => { window.__refused = ''; });
    await panel.getByRole('button', { name: '重新配对' }).click();
    await image.waitFor({ timeout: 5000 });
  }
} finally {
  await browser?.close();
  daemon.kill();
  await new Promise((resolve) => setTimeout(resolve, 500));
  if (artifacts !== root) fs.rmSync(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
}
if (failed) process.exit(1);
