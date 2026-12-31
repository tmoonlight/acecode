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
for (const name of ['Alpha', 'Beta']) fs.mkdirSync(path.join(root, name));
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
  const hashes = {};
  for (const name of ['Alpha', 'Beta']) {
    const reply = await fetch(`${base}/api/workspaces`, { method: 'POST', headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ cwd: path.join(root, name) }) });
    hashes[name] = (await reply.json()).hash;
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
    window.aceDesktop_mobilePairing = async (args) => {
      window.__pairing.push(args);
      if (args.action === 'begin') return { state: 'opening', devices };
      if (args.action === 'status') {
        return window.__paired ? { state: 'paired', devices } : { state: 'qr', remote: !!window.__remote, invitation: { v: 1, host: 'h',
          relay: 'ace-lan://192.168.1.2:5000/mobile/v1', expires: Math.floor(Date.now() / 1000) + 180 } };
      }
      return { state: 'expired' };
    };
  });
  await page.goto(base);
  const open = page.getByRole('button', { name: '手机远程控制' });
  await open.waitFor({ timeout: 15000 });
  await open.click();
  const panel = page.getByRole('dialog', { name: '手机配对' });
  await panel.getByRole('img', { name: '手机配对二维码' }).waitFor({ timeout: 8000 });
  const scope = panel.getByRole('combobox');
  const asked = () => page.evaluate(() => window.__pairing.filter((item) => item.action === 'begin').at(-1).workspace);
  check('默认授权全部项目', (await scope.inputValue()) === '' && (await asked()) === '', await asked());
  const options = await scope.locator('option').allTextContents();
  check('先是全部项目,再是每个项目', options[0] === '全部项目' && options.includes('Alpha') && options.includes('Beta'), options.join('|'));
  await panel.locator('summary').click();
  const rows = await panel.locator('details').innerText();
  check('已授权设备写明范围', rows.includes('iPhone · 全部项目') && rows.includes('iPhone · Alpha'), rows);
  await panel.screenshot({ path: path.join(artifacts, 'pairing.png') });
  await scope.selectOption({ label: 'Beta' });
  await page.waitForFunction((hash) => window.__pairing.filter((item) => item.action === 'begin').at(-1).workspace === hash,
    hashes.Beta, { timeout: 5000 });
  check('选一个项目时重新签发只含它的二维码', true);
  const cancelled = await page.evaluate(() => window.__pairing.some((item) => item.action === 'cancel'));
  check('换范围时作废上一个二维码', cancelled);
  await panel.getByRole('img', { name: '手机配对二维码' }).waitFor({ timeout: 8000 });
  check('没有中继时写明同一局域网', (await panel.innerText()).includes('同一局域网')
    && await panel.getByRole('switch', { name: '允许手机局域网连接' }).count() === 1, await panel.innerText());
  await page.evaluate(() => { window.__remote = true; });
  await panel.getByRole('button', { name: '刷新二维码' }).click();
  await panel.getByRole('switch', { name: '允许手机连接', exact: true }).waitFor({ timeout: 5000 });
  check('有中继时不再说只能同一局域网', !(await panel.innerText()).includes('局域网'), await panel.innerText());
  await panel.screenshot({ path: path.join(artifacts, 'pairing-remote.png') });
} finally {
  await browser?.close();
  daemon.kill();
  await new Promise((resolve) => setTimeout(resolve, 500));
  if (artifacts !== root) fs.rmSync(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
}
if (failed) process.exit(1);
