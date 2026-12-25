// 幻灯片浏览器验收共用:真 daemon(隔离的用户目录、桌面版托管模式)、假模型服务、真实的文件详情面板。
// 环境变量和 --keep 见 test-slide-editor.mjs 开头。
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import zlib from 'node:zlib';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer } from 'vite';
import { withoutAccount } from './no-account.mjs';

export const web = fileURLToPath(new URL('../', import.meta.url));
const repo = path.resolve(web, '..');
const binary = process.env.ACE_DAEMON_BINARY;
if (!binary) throw new Error('ACE_DAEMON_BINARY is required');
export const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
export const keep = process.argv.find((arg) => arg.startsWith('--keep='))?.slice(7) || '';
if (keep) fs.mkdirSync(keep, { recursive: true });

const TOKEN = 'slide-editor-fixture';
export const temporary = fs.mkdtempSync(path.join(process.platform === 'win32' ? path.parse(binary).root : os.tmpdir(), 'ace-slides-'));
export const workspace = path.join(temporary, 'workspace');
const profile = path.join(temporary, 'profile');
export const deck = path.join(workspace, '演示.pptx');
export const sample = path.join(repo, 'tests/fixtures/slides/features.pptx');
for (const dir of [workspace, path.join(profile, '.acecode'), path.join(profile, 'AppData')]) fs.mkdirSync(dir, { recursive: true });
fs.copyFileSync(sample, deck);

const listen = (server) => new Promise((resolve) => { server.listen(0, '127.0.0.1', () => resolve(server.address().port)); });
const model = http.createServer((req, res) => {
  req.resume();
  req.on('end', () => {
    const payload = {
      id: 'x', object: 'chat.completion', model: 'main-model', usage: { prompt_tokens: 1, completion_tokens: 1, total_tokens: 2 },
      choices: [{ index: 0, finish_reason: 'stop', message: { role: 'assistant', content: 'ok' } }],
    };
    setTimeout(() => { res.setHeader('Content-Type', 'application/json'); res.end(JSON.stringify(payload)); }, 400);
  });
});
const modelPort = await listen(model);
const reserve = http.createServer();
const daemonPort = await listen(reserve);
await new Promise((resolve) => { reserve.close(resolve); });
fs.writeFileSync(path.join(profile, '.acecode/config.json'), JSON.stringify({
  saved_models: [{ name: 'main', provider: 'openai', base_url: `http://127.0.0.1:${modelPort}/v1`, api_key: 'fixture', model: 'main-model', api_protocol: 'chat_completions' }],
  default_model_name: 'main', sandbox: { enabled: false }, network: { proxy_mode: 'off' },
}));
const log = fs.openSync(path.join(temporary, 'daemon.log'), 'w');
const daemon = spawn(binary, ['daemon', '--foreground', `--port=${daemonPort}`, `--token=${TOKEN}`, `--cwd=${workspace}`,
  `--run-dir=${path.join(temporary, 'run')}`, '--supervised', '--guid=slide-editor-fixture', '--desktop-managed',
  '--desktop-protocol=1', `--desktop-owner-pid=${process.pid}`, '--desktop-owner-instance=slide-editor-fixture'], {
  cwd: workspace,
  stdio: ['ignore', log, log],
  env: { ...process.env, HOME: profile, USERPROFILE: profile, APPDATA: path.join(profile, 'AppData'),
    LOCALAPPDATA: path.join(profile, 'AppData'), NO_PROXY: '127.0.0.1', HTTP_PROXY: '', HTTPS_PROXY: '', ALL_PROXY: '',
    ACECODE_MODELS_DEV_DIR: path.join(repo, 'assets/models_dev') },
});

const fixture = String.raw`
import React,{useState} from 'react';
import {createRoot} from 'react-dom/client';
import {PreviewDetailsPanel} from '/src/components/PreviewDetailsPanel.jsx';
import {DesktopContextMenu} from '/src/components/DesktopContextMenu.jsx';
import {createApi} from '/src/lib/api.js';
import {DESKTOP_CONTEXT_ACTION_EVENT} from '/src/lib/desktopContextMenu.js';
import {PREVIEW_TAB_TYPES} from '/src/lib/previewTabs.js';
import {slideDocuments} from '/src/lib/slides/slideDocuments.js';
import {useAppShortcuts} from '/src/lib/useAppShortcuts.js';
import '/src/styles/globals.css';
window.__ACECODE_DESKTOP_SHELL__=true;
window.searchOpened=0;window.chatContexts=[];
window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT,e=>{if(e.detail.selectionContext){window.chatContexts.push(e.detail.selectionContext);window.fixture.setContexts([...window.chatContexts]);e.detail.handled=true;}});
const params=new URLSearchParams(location.search);
const api=createApi({origin:'',token:params.get('token')});
const acquire=slideDocuments.acquire;slideDocuments.acquire=(...args)=>{const lease=acquire(...args);window.store=lease.store;return lease;};
function Fixture(){
 const [visible,setVisible]=useState(true);
 const [contexts,setContexts]=useState([]); // 输入框里的引用
 const [path,setPath]=useState(params.get('path')); // 同一个窗口里换到另一份
 window.fixture={setVisible,setContexts,setPath};
 useAppShortcuts({search:()=>{window.searchOpened++;}});
 const tab={key:'deck',type:PREVIEW_TAB_TYPES.FILE,path};
 return <><main style={{display:'flex',height:'100vh'}}><textarea id="composer" style={{width:120}}/>
  {visible&&<section style={{display:'flex',flex:1,minWidth:0}}><PreviewDetailsPanel owner="slides" api={api} sessionId="" cwd={params.get('cwd')} tabs={[tab]} activeTab={tab} selectionContexts={contexts} onCloseTab={()=>{}} onEditFileTab={()=>{}}/></section>}
 </main><DesktopContextMenu/></>;
}
createRoot(document.getElementById('root')).render(<Fixture/>);
`;
const virtual = path.join(web, '__slide-editor.jsx').replaceAll('\\', '/');
const html = `<html data-theme="light" data-color-theme="blue"><body style="margin:0"><div id="root"></div><script type="module">
import RefreshRuntime from '/@react-refresh';RefreshRuntime.injectIntoGlobalHook(window);
window.$RefreshReg$=()=>{};window.$RefreshSig$=()=>type=>type;window.__vite_plugin_react_preamble_installed__=true;
</script><script type="module" src="/__slide-editor.jsx"></script></body></html>`;
const vite = await createServer({
  root: web,
  configFile: path.join(web, 'vite.config.js'),
  logLevel: 'error',
  cacheDir: path.join(temporary, 'vite'),
  plugins: [{
    name: 'slide-editor-fixture',
    enforce: 'pre',
    resolveId: (id) => (id === '/__slide-editor.jsx' ? virtual : undefined),
    load: (id) => (id.replaceAll('\\', '/') === virtual ? fixture : undefined),
    configureServer(server) {
      server.middlewares.use((req, res, next) => {
        if (req.url?.split('?')[0] !== '/__slide-editor') return next();
        if (req.url.includes('ace_show=1')) { req.url = `/index.html?${req.url.split('?')[1]}`; return next(); } // 放映的观众窗口用真正的入口
        res.setHeader('Content-Type', 'text/html');
        return res.end(html);
      });
    },
  }],
  server: { host: '127.0.0.1', port: 0, hmr: false, proxy: { '/api': { target: `http://127.0.0.1:${daemonPort}`, changeOrigin: true } } },
});



// pptx 里每一页的 XML(只认不压缩和 deflate 两种,够读我们和 PowerPoint 存的文件)。
export function slideParts(bytes) {
  const end = bytes.lastIndexOf(Buffer.from([0x50, 0x4b, 0x05, 0x06]));
  const out = [];
  let at = bytes.readUInt32LE(end + 16);
  for (let i = bytes.readUInt16LE(end + 10); i > 0; i -= 1) {
    const method = bytes.readUInt16LE(at + 10);
    const size = bytes.readUInt32LE(at + 20);
    const nameLength = bytes.readUInt16LE(at + 28);
    const name = bytes.toString('utf8', at + 46, at + 46 + nameLength);
    if (/^ppt\/slides\/slide\d+\.xml$/.test(name)) {
      const local = bytes.readUInt32LE(at + 42);
      const start = local + 30 + bytes.readUInt16LE(local + 26) + bytes.readUInt16LE(local + 28);
      const data = bytes.subarray(start, start + size);
      out.push((method === 8 ? zlib.inflateRawSync(data) : data).toString('utf8'));
    }
    at += 46 + nameLength + bytes.readUInt16LE(at + 30) + bytes.readUInt16LE(at + 32);
  }
  return out;
}

// 写着以 text 开头的那一截文字的 rPr;没有 rPr 是空串,找不到是 null。
export function runProperties(xml, text) {
  const at = xml.indexOf(`<a:t>${text}`);
  if (at < 0) return null;
  const run = xml.slice(xml.lastIndexOf('<a:r>', at) + 5, at);
  return run;
}

// 起好服务、打开样例,跑完收拾干净;有一项没过就以失败退出。
export async function runSlideChecks(work) {
  let browser;
  let failed = 0;
  const check = (name, value, detail = '') => {
    console.log(`[${value ? 'pass' : 'FAIL'}] ${name}${value ? '' : ` ${JSON.stringify(detail)}`}`);
    if (!value) failed += 1;
  };
  try {
    for (let i = 0; ; i += 1) {
      const ok = await fetch(`http://127.0.0.1:${daemonPort}/api/health`).then((r) => r.ok, () => false);
      if (ok) break;
      if (i > 200 || daemon.exitCode !== null) throw new Error(`daemon did not start (exit ${daemon.exitCode})`);
      await new Promise((resolve) => { setTimeout(resolve, 200); });
    }
    await vite.listen();
    browser = await chromium.launch({ headless: true, ...(process.env.ACE_CHROMIUM_EXECUTABLE ? { executablePath: process.env.ACE_CHROMIUM_EXECUTABLE } : { channel: 'msedge' }) });
    const context = await browser.newContext({ viewport: { width: 1280, height: 800 }, permissions: ['clipboard-read', 'clipboard-write'] });
    await withoutAccount(context);
    const page = await context.newPage();
    const errors = [];
    const outside = [];
    page.on('pageerror', (error) => errors.push(error.stack || error.message));
    page.on('request', (request) => { if (!/^(http:\/\/127\.0\.0\.1|blob:|data:)/.test(request.url())) outside.push(request.url()); });
    const urlOf = (file) => `http://127.0.0.1:${vite.httpServer.address().port}/__slide-editor?${new URLSearchParams({ token: TOKEN, cwd: workspace, path: file })}`;
    const open = async (file) => {
      await page.goto(urlOf(file));
      await page.locator('.ace-slide-overlay').waitFor({ timeout: 60000 });
    };
    await work({ page, context, browser, check, errors, outside, open, urlOf, daemonPort, TOKEN });
    check('no page errors', errors.length === 0, errors);
    check('no requests leave this machine', outside.length === 0, outside);
  } catch (error) {
    failed += 1;
    console.error(error);
    const page = browser?.contexts()[0]?.pages()[0];
    if (keep) await page?.screenshot({ path: path.join(keep, 'failure.png') }).catch(() => {});
    console.error(fs.readFileSync(path.join(temporary, 'daemon.log'), 'utf8').slice(-2000));
  } finally {
    await browser?.close();
    await vite.close();
    daemon.kill();
    model.close();
    await new Promise((resolve) => { if (daemon.exitCode !== null) resolve(); else daemon.once('exit', resolve); });
    fs.closeSync(log);
    fs.rmSync(temporary, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
  }
  assert.equal(failed, 0, `${failed} checks failed`);
}
