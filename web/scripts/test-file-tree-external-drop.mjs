// 从系统把文件拖进右侧文件树的端到端核对:真实 daemon(隔离的用户目录、桌面版托管模式)+ 完整的 ACECode 页面,
// 复制真的落到磁盘上再去核对。不在 pnpm test 里。先构建前端,再在 web 目录运行:
//   ACE_DAEMON_BINARY=<acecode(.exe)> ACE_PLAYWRIGHT_MODULE=<playwright/index.mjs> [ACE_CHROMIUM_EXECUTABLE=…] \
//     [ACE_WEB_DIST=<前端构建目录>] node scripts/test-file-tree-external-drop.mjs [--keep=<目录>]
// 系统级拖放没法由脚本发起,这里按桌面壳在各平台实际交给页面的东西模拟四种入口
// (docs/web-chat/file-tree-external-drop.md):
//   windows        树收到 DOM drop → 页面把 File 交给 chrome.webview → 照 main.cpp 的无坐标分支把路径交回;
//   windows-legacy 原生层合成悬停(__aceRouteNativeFileDrag)+ 带坐标的 __aceRouteNativeFileDrop;
//   macos          只有带坐标的 __aceRouteNativeFileDrop(没有悬停);
//   linux          树收到 DOM drop,路径在 text/uri-list 里(在 Windows 上跑时操作系统标记仍报 windows,
//                  这样 file:// 才换得回本机能用的盘符路径;走的是同一条 uri-list 分支)。
// 每种入口都核对:悬停高亮与悬停展开(有悬停的平台)、拖到文件夹行、拖到空白处、重名确认、
// 输入框没有跟着收下同一批路径、页面没有报错。
import { spawn } from 'node:child_process';
import { randomUUID } from 'node:crypto';
import fs from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { withoutAccount } from './no-account.mjs';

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
async function until(read, timeoutMs = 15000) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const value = await read();
    if (value || Date.now() > deadline) return value;
    await sleep(100);
  }
}
const readText = (file) => { try { return fs.readFileSync(file, 'utf8'); } catch { return null; } };

const TOKEN = 'file-tree-drop-fixture';
const MODES = ['windows', 'windows-legacy', 'macos', 'linux'];
const root = fs.mkdtempSync(path.join(process.platform === 'win32' ? path.parse(path.resolve(binary)).root : fs.realpathSync(os.tmpdir()), 'ace-tree-drop-'));
const workspace = path.join(root, 'workspace');
const outside = path.join(root, 'outside');
const profile = path.join(root, 'profile');
for (const dir of [path.join(workspace, 'docs'), path.join(profile, '.acecode'), path.join(profile, 'AppData')]) fs.mkdirSync(dir, { recursive: true });
fs.writeFileSync(path.join(workspace, 'docs', 'plan.md'), '# plan\n');
fs.writeFileSync(path.join(workspace, 'README.md'), 'original readme\n');
for (const mode of MODES) {
  const dir = path.join(outside, mode);
  fs.mkdirSync(path.join(dir, `assets-${mode}`, 'nested'), { recursive: true });
  fs.writeFileSync(path.join(dir, `note-${mode}.txt`), `note from ${mode}\n`);
  fs.writeFileSync(path.join(dir, `assets-${mode}`, 'nested', 'x.txt'), `asset ${mode}\n`);
  fs.writeFileSync(path.join(dir, 'README.md'), `readme from ${mode}\n`);
}
fs.writeFileSync(path.join(profile, '.acecode/config.json'), JSON.stringify({
  saved_models: [{ name: 'main', provider: 'openai', base_url: 'http://127.0.0.1:9/v1', api_key: 'fixture', model: 'main-model' }],
  default_model_name: 'main', network: { proxy_mode: 'off' }, web_ui: { follow_up_prompts: false, home_intent_prompts: false },
}));

const port = await freePort();
const url = `http://127.0.0.1:${port}`;
const log = fs.openSync(path.join(root, 'daemon.log'), 'w');
// 桌面版托管模式:接口只在这种 daemon 上开放。属主进程就是本脚本。
const daemon = spawn(binary, ['daemon', '--foreground', `--port=${port}`, `--token=${TOKEN}`, `--cwd=${workspace}`,
  `--run-dir=${path.join(root, 'run')}`, `--static-dir=${dist}`, '--supervised', `--guid=${randomUUID()}`,
  '--desktop-managed', '--desktop-protocol=1', `--desktop-owner-pid=${process.pid}`, '--desktop-owner-instance=fixture'], {
  cwd: workspace,
  stdio: ['ignore', log, log],
  env: { ...process.env, HOME: profile, USERPROFILE: profile, APPDATA: path.join(profile, 'AppData'),
    LOCALAPPDATA: path.join(profile, 'AppData'), NO_PROXY: '127.0.0.1', HTTP_PROXY: '', HTTPS_PROXY: '', ALL_PROXY: '',
    ACECODE_MODELS_DEV_DIR: path.join(repo, 'assets/models_dev') },
});

// 桌面壳在页面脚本之前注入的标记,按模式模拟各平台。
function desktopShellInit({ mode, windowsHost }) {
  window.__ACECODE_DESKTOP_SHELL__ = true;
  window.__ACECODE_OS__ = mode === 'macos' ? 'macos' : (mode === 'linux' && !windowsHost ? 'linux' : 'windows');
  window.__ACECODE_NATIVE_FILE_DROP__ = mode !== 'linux';
  window.__posted = [];
  window.__focusRequests = 0;
  // 输入框只在桌面壳给了这个桥接时才登记接收函数;记下调用,用来核对它没有跟着收下树上的那一批。
  window.__materialized = [];
  window.aceDesktop_materializeContextItems = async (paths) => {
    window.__materialized.push(paths);
    return { ok: true, items: paths.map((p) => ({ kind: 'file', path: p, name: p.split(/[\\/]/).pop(), reference_only: true, size_bytes: 1 })) };
  };
  window.aceDesktop_focusFileDropWindow = async () => { window.__focusRequests += 1; return { ok: true }; };
  const webview = { postMessage() {}, addEventListener() {}, removeEventListener() {} };
  if (mode === 'windows') {
    webview.postMessageWithAdditionalObjects = (message, objects) => {
      window.__posted.push({ message, names: Array.from(objects || []).map((file) => file.name) });
    };
  }
  window.chrome = window.chrome || {};
  window.chrome.webview = webview;
}

let browser;
try {
  if (!await until(() => fetch(`${url}/api/health`).then((r) => r.ok, () => false), 40000)) throw new Error('daemon did not start');
  const headers = { 'X-ACECode-Token': TOKEN, 'Content-Type': 'application/json' };
  const health = await fetch(`${url}/api/health`, { headers }).then((r) => r.json());
  check('daemon runs desktop-managed', health.desktop_managed === true, health);

  // 接口本身:非桌面版 / 远程的拒绝在单测和路由里;这里核对参数错误与目录越界。
  const post = async (body) => {
    const response = await fetch(`${url}/api/files/import`, { method: 'POST', headers, body: JSON.stringify(body) });
    return [response.status, await response.json().catch(() => null)];
  };
  let [status] = await post({ cwd: workspace, dir: '../', sources: [path.join(outside, 'windows', 'README.md')] });
  check('import refuses a target outside the workspace', status === 400, status);
  [status] = await post({ cwd: workspace, dir: '', sources: [] });
  check('import refuses an empty source list', status === 400, status);

  const [, created] = await fetch(`${url}/api/sessions`, { method: 'POST', headers, body: JSON.stringify({ permission_mode: 'default', model: 'main' }) })
    .then(async (r) => [r.status, await r.json()]);
  const sid = created.session_id || created.id;

  browser = await chromium.launch({ headless: true, ...(process.env.ACE_CHROMIUM_EXECUTABLE ? { executablePath: process.env.ACE_CHROMIUM_EXECUTABLE } : { channel: 'msedge' }) });

  for (const mode of MODES) {
    const context = await browser.newContext({ viewport: { width: 1500, height: 900 }, locale: 'zh-CN' });
    context.setDefaultTimeout(15000);
    await context.addInitScript(desktopShellInit, { mode, windowsHost: process.platform === 'win32' });
    const errors = [];
    await withoutAccount(context);
    const page = await context.newPage();
    page.on('pageerror', (error) => errors.push(error.stack || error.message));
    const shot = async (name) => { if (keep) await page.screenshot({ path: path.join(keep, `${mode}-${name}.png`) }); };
    await page.goto(`${url}/?token=${TOKEN}&open=${sid}`);
    await page.locator('[data-main-composer="true"] [data-slate-editor="true"]').waitFor();
    if (await page.locator('.ace-file-tree').count() === 0) {
      await page.locator('button[aria-label^="展开整个右侧面板"]').first().click();
      await page.getByRole('button', { name: /^文件/ }).first().click();
    }
    await page.locator('[data-file-tree-external-drop="true"] [data-desktop-file-path="docs"]').waitFor();
    // 有的模式里上一轮已经展开过 docs(展开状态记在会话工作台里),先收起来再测悬停展开。
    await page.locator('button[aria-label="全部折叠文件树"]').click();
    await page.locator('[data-desktop-file-path="docs/plan.md"]').waitFor({ state: 'detached' });
    const src = path.join(outside, mode);

    // 在命中的元素上模拟悬停 / 松手。selector 为 null 时落在树的空白处(底部)。
    const pointOf = (selector) => page.evaluate((sel) => {
      const tree = document.querySelector('[data-file-tree-external-drop="true"]');
      const target = sel ? document.querySelector(sel) : tree;
      const rect = target.getBoundingClientRect();
      const x = rect.left + Math.min(40, rect.width / 2);
      const y = sel ? rect.top + rect.height / 2 : rect.bottom - 6;
      return { x, y, xRatio: x / innerWidth, yRatio: y / innerHeight };
    }, selector);
    const domEvent = (type, point, paths) => page.evaluate(({ type: kind, point: at, paths: list }) => {
      const target = document.elementFromPoint(at.x, at.y);
      const transfer = new DataTransfer();
      transfer.items.add(new File(['x'], 'dragged.bin'));
      if (list) transfer.setData('text/uri-list', list.map((p) => `file:///${p.replace(/\\/g, '/').replace(/^\//, '')}`).join('\r\n'));
      target.dispatchEvent(new DragEvent(kind, { bubbles: true, cancelable: true, dataTransfer: transfer, clientX: at.x, clientY: at.y }));
    }, { type, point, paths });
    const hover = async (selector) => {
      const point = await pointOf(selector);
      if (mode === 'windows' || mode === 'linux') {
        await domEvent('dragenter', point);
        await domEvent('dragover', point);
      } else if (mode === 'windows-legacy') {
        await page.evaluate((at) => window.__aceRouteNativeFileDrag({ xRatio: at.xRatio, yRatio: at.yRatio }), point);
      }
      return point;
    };
    const drop = async (selector, paths) => {
      const point = await hover(selector);
      if (mode === 'windows') {
        const before = await page.evaluate(() => window.__posted.length);
        await domEvent('drop', point);
        const posted = await until(() => page.evaluate((n) => window.__posted.length > n, before), 3000);
        if (!posted) return false;
        // 照 main.cpp 的无坐标分支:先问文件树,认领了就返回;否则交给控制台、输入框。
        await page.evaluate((legacy) => {
          try { if (typeof window.__aceFileTreeAcceptFileDrop === 'function' && window.__aceFileTreeAcceptFileDrop(legacy) === true) return; } catch { /* 同桌面壳 */ }
          try { if (typeof window.__aceConsoleAcceptFileDrop === 'function') window.__aceConsoleAcceptFileDrop(legacy); } catch { /* 同桌面壳 */ }
          try { if (typeof window.__aceComposerAcceptFileDrop === 'function') window.__aceComposerAcceptFileDrop(legacy); } catch { /* 同桌面壳 */ }
        }, paths);
      } else if (mode === 'linux') {
        await domEvent('drop', point, paths);
      } else {
        if (mode === 'windows-legacy') await page.evaluate(() => window.__aceRouteNativeFileDrag(null));
        await page.evaluate(({ at, list }) => window.__aceRouteNativeFileDrop({ paths: list, location: { xRatio: at.xRatio, yRatio: at.yRatio } }), { at: point, list: paths });
      }
      return true;
    };

    // 输入框只在有原生拖放桥接的平台登记接收函数(Linux 走 DOM drop,不登记)。
    if (mode !== 'linux') {
      check(`${mode}: the composer registered its native receiver`, await page.evaluate(() => typeof window.__aceComposerAcceptFileDrop === 'function'));
    }

    // 0. Windows 旧版运行时:拖过一个收起的文件夹再离开(路由合成的 dragleave 不带 dataTransfer),
    // 高亮要清掉,也不能到时间又展开。
    if (mode === 'windows-legacy') {
      await hover('[data-desktop-file-path="docs"]');
      await until(() => page.locator('.ace-file-tree-drop-target').count(), 2000);
      await page.evaluate(() => window.__aceRouteNativeFileDrag(null));
      await sleep(800);
      check(`${mode}: leaving the tree clears the highlight`, await page.locator('.ace-file-tree-drop-target, .ace-file-tree[data-external-drop-root="true"]').count() === 0);
      check(`${mode}: leaving cancels the hover expansion`, await page.locator('[data-desktop-file-path="docs/plan.md"]').count() === 0);
    }

    // 1. 悬停:目标文件夹高亮、外层「拖到对话里」的遮罩不出现、停一会儿自动展开。
    if (mode !== 'macos') {
      await hover('[data-desktop-file-path="docs"]');
      const lit = await until(() => page.locator('.ace-file-tree-drop-target[data-file-tree-drop-dir="docs"]').count(), 2000);
      check(`${mode}: hovering a folder highlights it`, lit === 1, lit);
      check(`${mode}: the chat-wide drop overlay stays hidden`, await page.locator('[data-chat-file-drop-overlay="true"]').count() === 0);
      await shot('1-hover');
      // 悬停事件要持续到来,展开计时才不会被离开清掉;Windows 旧版运行时的原生层也是持续发的。
      for (let i = 0; i < 8; i += 1) { await sleep(100); await hover('[data-desktop-file-path="docs"]'); }
      check(`${mode}: hovering a collapsed folder expands it`, await page.locator('[data-desktop-file-path="docs/plan.md"]').count() === 1);
      await hover('[data-desktop-file-path="README.md"]');
      const rootLit = await until(() => page.locator('.ace-file-tree[data-external-drop-root="true"]').count(), 2000);
      check(`${mode}: a file row targets its parent (the root here)`, rootLit === 1, rootLit);
    } else {
      await page.locator('[data-desktop-file-path="docs"]').click();
      await page.locator('[data-desktop-file-path="docs/plan.md"]').waitFor();
    }

    // 2. 单个文件拖到文件夹行:进那个文件夹,复制完打开它。
    // Windows:先在输入框上悬停(它记下最近悬停、亮起整栏遮罩)、不离开就直接到树上松手 ——
    // 路径只能由树收下,遮罩也要随这次 drop 复位。
    if (mode === 'windows') {
      const composerPoint = await pointOf('[data-main-composer="true"]');
      await domEvent('dragenter', composerPoint);
      await domEvent('dragover', composerPoint);
      check(`${mode}: hovering the composer lights the chat overlay`, await until(() => page.locator('[data-chat-file-drop-overlay="true"]').count(), 2000) > 0);
    }
    const note = path.join(src, `note-${mode}.txt`);
    check(`${mode}: drop reaches the desktop bridge`, await drop('[data-desktop-file-path="docs"]', [note]));
    const copiedNote = path.join(workspace, 'docs', `note-${mode}.txt`);
    check(`${mode}: a file dropped on a folder row lands in that folder`, await until(() => readText(copiedNote) === `note from ${mode}\n`), readText(copiedNote));
    const opened = await until(() => page.locator(`[data-desktop-preview-path="docs/note-${mode}.txt"]`).count(), 8000);
    check(`${mode}: a single dropped file is opened`, opened > 0, opened);
    check(`${mode}: the tree shows the new file`, await until(() => page.locator(`[data-desktop-file-path="docs/note-${mode}.txt"]`).count(), 5000) === 1);
    const composerText = await page.locator('[data-main-composer="true"] [data-slate-editor="true"]').innerText();
    const materialized = await page.evaluate(() => window.__materialized);
    check(`${mode}: the composer did not take the same drop`, !composerText.includes('note-') && materialized.length === 0, { composerText, materialized });
    check(`${mode}: the chat overlay is cleared after the drop`, await page.locator('[data-chat-file-drop-overlay="true"]').count() === 0);
    check(`${mode}: the original is left in place`, readText(note) === `note from ${mode}\n`);
    await shot('2-file');

    // 3. 文件夹拖到空白处:进工作区根目录,子目录一起复制。
    await drop(null, [path.join(src, `assets-${mode}`)]);
    const nested = path.join(workspace, `assets-${mode}`, 'nested', 'x.txt');
    check(`${mode}: a folder dropped on empty space lands in the root with its contents`, await until(() => readText(nested) === `asset ${mode}\n`), readText(nested));
    check(`${mode}: the tree shows the new folder`, await until(() => page.locator(`[data-desktop-file-path="assets-${mode}"]`).count(), 5000) === 1);

    // 4. 重名:先问,不写;按模式分别选「保留两者」「覆盖」「取消」。
    const readmesBefore = fs.readdirSync(workspace).filter((name) => /^README( \(\d+\))?\.md$/.test(name)).length;
    await drop('[data-desktop-file-path="README.md"]', [path.join(src, 'README.md')]);
    const dialog = page.getByRole('heading', { name: '“README.md”已存在' });
    check(`${mode}: a name clash asks first`, await until(() => dialog.count(), 5000) === 1);
    check(`${mode}: nothing is written before the answer`, readText(path.join(workspace, 'README.md')) === 'original readme\n'
      && fs.readdirSync(workspace).filter((name) => /^README( \(\d+\))?\.md$/.test(name)).length === readmesBefore);
    await shot('4-conflict');
    if (mode === 'linux') {
      await page.getByRole('button', { name: '覆盖', exact: true }).click();
      check(`${mode}: replace overwrites the file`, await until(() => readText(path.join(workspace, 'README.md')) === `readme from ${mode}\n`));
      fs.writeFileSync(path.join(workspace, 'README.md'), 'original readme\n');
    } else if (mode === 'macos') {
      await page.getByRole('button', { name: '取消', exact: true }).click();
      await sleep(500);
      check(`${mode}: cancel writes nothing`, readText(path.join(workspace, 'README.md')) === 'original readme\n'
        && fs.readdirSync(workspace).filter((name) => /^README( \(\d+\))?\.md$/.test(name)).length === readmesBefore);
    } else {
      await page.keyboard.press('Enter');
      const numbered = await until(() => fs.readdirSync(workspace)
        .filter((name) => /^README \(\d+\)\.md$/.test(name))
        .find((name) => readText(path.join(workspace, name)) === `readme from ${mode}\n`), 5000);
      check(`${mode}: Enter keeps both with a numbered copy`, !!numbered, fs.readdirSync(workspace));
      check(`${mode}: the original stays`, readText(path.join(workspace, 'README.md')) === 'original readme\n');
    }

    // 5. 把工作区自己拖进它的子目录:拒绝并在树底部说明。紧接在上一批之后拖,
    // 上一批的请求可能还没返回,这一批要排队而不是被丢掉。
    if (mode === 'windows') {
      await drop('[data-desktop-file-path="docs"]', [workspace]);
      const message = await until(() => page.getByText('不能复制到它自己里面').count(), 5000);
      check(`${mode}: dropping the workspace into itself is refused`, message > 0 && !fs.existsSync(path.join(workspace, 'docs', path.basename(workspace))));
      await shot('5-into-itself');
    }
    check(`${mode}: no page errors`, errors.length === 0, errors);
    await context.close();
  }
} catch (error) {
  failed += 1;
  console.error(error);
} finally {
  await browser?.close();
  daemon.kill();
  await sleep(800);
  fs.closeSync(log);
  if (failed && keep) fs.copyFileSync(path.join(root, 'daemon.log'), path.join(keep, 'daemon.log'));
  fs.rmSync(root, { recursive: true, force: true, maxRetries: 8, retryDelay: 300 });
}
process.exitCode = failed ? 1 : 0;
