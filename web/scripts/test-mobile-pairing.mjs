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
  await page.route('https://acecode.cc/**', (route) => route.fulfill({ status: 200, body: '',
    headers: { 'Access-Control-Allow-Origin': '*' } }));
  await page.addInitScript(() => {
    window.__pairing = [];
    const devices = [
      { ref: 'a', since: 1798500000, everything: true, projects: [] },
      { ref: 'b', since: 1798500000, everything: false, projects: ['Alpha'] },
    ];
    // 电脑端实际给出的样子(acecode-mobile 的 host/tests/main.cpp 用同一个例子)。
    window.__code = 'ACE1100KB0*M0DY0W016C1PN1:Y1FGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGWFGW69L4NPHPSNH0VV4*092FDATHACECODE.ASIA';
    let enabled = true;
    window.aceDesktop_mobilePairing = async (args) => {
      window.__pairing.push(args);
      if (args.action === 'disable') { enabled = false; return { state: 'disabled' }; }
      if (args.action === 'begin') {
        enabled = enabled || !!args.enable;
        return { state: enabled ? 'opening' : 'disabled', devices };
      }
      if (args.action === 'status') return { state: 'qr', invitation: { code: window.__code, expires: Math.floor(Date.now() / 1000) + 180 } };
      return { state: 'expired' };
    };
  });
  await page.goto(base);
  const open = page.getByRole('button', { name: '手机远程控制' });
  await open.waitFor({ timeout: 15000 });
  await open.locator('xpath=..').screenshot({ path: path.join(artifacts, 'pairing-button.png') });
  await open.click();
  const panel = page.getByRole('dialog', { name: '手机配对' });
  const image = panel.getByRole('img', { name: '手机配对二维码' });
  await image.waitFor({ timeout: 8000 });
  // 触发场景:打开配对弹窗。期望行为:只有二维码、倒计时、已授权设备和一个开关,不选项目,也不提局域网。
  const words = await panel.innerText();
  check('没有项目选择', await panel.getByRole('combobox').count() === 0 && !words.includes('项目'), words);
  check('不提局域网', !words.includes('局域网'), words);
  const asked = await page.evaluate(() => window.__pairing.filter((item) => item.action === 'begin').at(-1));
  check('不带授权范围', !('workspace' in asked), JSON.stringify(asked));
  // 45 = 37 格图案加四周各 4 格留白。以前把整段 JSON 塞进去,是 77 到 81。
  const cells = Number((await image.getAttribute('viewBox')).split(' ')[2]);
  check('二维码足够稀疏', cells <= 45, String(cells));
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
} finally {
  await browser?.close();
  daemon.kill();
  await new Promise((resolve) => setTimeout(resolve, 500));
  if (artifacts !== root) fs.rmSync(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
}
if (failed) process.exit(1);
