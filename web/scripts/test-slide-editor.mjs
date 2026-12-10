// 幻灯片编辑器的真浏览器验收:真 daemon(隔离的用户目录、桌面版托管模式)+ 假模型服务 + 真实的文件详情面板。
// 不在 pnpm test 里。用法:
//   ACE_DAEMON_BINARY=<acecode(.exe)> ACE_PLAYWRIGHT_MODULE=<playwright/index.mjs> [ACE_CHROMIUM_EXECUTABLE=…] \
//     node scripts/test-slide-editor.mjs [--keep=<目录>]
// --keep 把每一步存出的 pptx 和截图留在目录里,拿去用真 PowerPoint 打开(自己渲染看不出文件损坏)。
// --measure=<pptx> 另外打开这份文件,打印打开耗时、拖动一步的耗时和页面内存。
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer } from 'vite';

const web = fileURLToPath(new URL('../', import.meta.url));
const repo = path.resolve(web, '..');
const binary = process.env.ACE_DAEMON_BINARY;
if (!binary) throw new Error('ACE_DAEMON_BINARY is required');
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const keep = process.argv.find((arg) => arg.startsWith('--keep='))?.slice(7) || '';
const measure = process.argv.find((arg) => arg.startsWith('--measure='))?.slice(10) || '';
if (keep) fs.mkdirSync(keep, { recursive: true });

const TOKEN = 'slide-editor-fixture';
const temporary = fs.mkdtempSync(path.join(process.platform === 'win32' ? path.parse(binary).root : os.tmpdir(), 'ace-slides-'));
const workspace = path.join(temporary, 'workspace');
const profile = path.join(temporary, 'profile');
const deck = path.join(workspace, '演示.pptx');
const sample = path.join(repo, 'tests/fixtures/slides/features.pptx');
for (const dir of [workspace, path.join(profile, '.acecode'), path.join(profile, 'AppData')]) fs.mkdirSync(dir, { recursive: true });
fs.copyFileSync(sample, deck);

const listen = (server) => new Promise((resolve) => { server.listen(0, '127.0.0.1', () => resolve(server.address().port)); });
let modelReply = '{}';
const modelRequests = [];
const model = http.createServer((req, res) => {
  let body = '';
  req.on('data', (chunk) => { body += chunk; });
  req.on('end', () => {
    modelRequests.push(body);
    const payload = {
      id: 'x', object: 'chat.completion', model: 'main-model', usage: { prompt_tokens: 1, completion_tokens: 1, total_tokens: 2 },
      choices: [{ index: 0, finish_reason: 'stop', message: { role: 'assistant', content: modelReply } }],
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
window.addEventListener(DESKTOP_CONTEXT_ACTION_EVENT,e=>{if(e.detail.selectionContext){window.chatContexts.push(e.detail.selectionContext);e.detail.handled=true;}});
const params=new URLSearchParams(location.search);
const api=createApi({origin:'',token:params.get('token')});
const acquire=slideDocuments.acquire;slideDocuments.acquire=(...args)=>{const lease=acquire(...args);window.store=lease.store;return lease;};
function Fixture(){
 const [visible,setVisible]=useState(true);
 window.fixture={setVisible};
 useAppShortcuts({search:()=>{window.searchOpened++;}});
 const tab={key:'deck',type:PREVIEW_TAB_TYPES.FILE,path:params.get('path')};
 return <><main style={{display:'flex',height:'100vh'}}><textarea id="composer" style={{width:120}}/>
  {visible&&<section style={{display:'flex',flex:1,minWidth:0}}><PreviewDetailsPanel owner="slides" api={api} sessionId="" cwd={params.get('cwd')} tabs={[tab]} activeTab={tab} onCloseTab={()=>{}} onEditFileTab={()=>{}}/></section>}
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
        res.setHeader('Content-Type', 'text/html');
        return res.end(html);
      });
    },
  }],
  server: { host: '127.0.0.1', port: 0, hmr: false, proxy: { '/api': { target: `http://127.0.0.1:${daemonPort}`, changeOrigin: true } } },
});

let browser;
let failed = 0;
try {
  for (let i = 0; ; i += 1) {
    const ok = await fetch(`http://127.0.0.1:${daemonPort}/api/health`).then((r) => r.ok, () => false);
    if (ok) break;
    if (i > 200 || daemon.exitCode !== null) throw new Error(`daemon did not start (exit ${daemon.exitCode})`);
    await new Promise((resolve) => { setTimeout(resolve, 200); });
  }
  await vite.listen();
  browser = await chromium.launch({ headless: true, ...(process.env.ACE_CHROMIUM_EXECUTABLE ? { executablePath: process.env.ACE_CHROMIUM_EXECUTABLE } : { channel: 'msedge' }) });
  const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });
  const errors = [];
  const outside = [];
  page.on('pageerror', (error) => errors.push(error.stack || error.message));
  page.on('request', (request) => { if (!/^(http:\/\/127\.0\.0\.1|blob:|data:)/.test(request.url())) outside.push(request.url()); });
  await page.goto(`http://127.0.0.1:${vite.httpServer.address().port}/__slide-editor?${new URLSearchParams({ token: TOKEN, cwd: workspace, path: '演示.pptx' })}`);
  await page.locator('.ace-slide-overlay').waitFor({ timeout: 60000 });

  const check = (name, value, detail = '') => {
    console.log(`[${value ? 'pass' : 'FAIL'}] ${name}${value ? '' : ` ${JSON.stringify(detail)}`}`);
    if (!value) failed += 1;
  };
  const store = (fn, arg) => page.evaluate(`(${fn})(window.store, ${JSON.stringify(arg ?? null)})`);
  const at = async (x, y) => {
    const box = await page.locator('.ace-slide-page').boundingBox();
    const k = box.width / 1280;
    return [box.x + x * k, box.y + y * k];
  };
  const drag = async (from, to, { release = true } = {}) => {
    await page.mouse.move(...from);
    await page.mouse.down();
    for (let i = 1; i <= 8; i += 1) await page.mouse.move(from[0] + (to[0] - from[0]) * i / 8, from[1] + (to[1] - from[1]) * i / 8);
    if (release) await page.mouse.up();
  };
  const saved = async () => {
    await page.waitForTimeout(750);
    await page.waitForFunction(() => window.store.saveState === 'saved' && !window.store.dirty && !window.store.saving, null, { timeout: 15000 });
  };
  const snapshot = (name) => { if (keep) fs.copyFileSync(deck, path.join(keep, `${name}.pptx`)); };
  const shot = async (name) => { if (keep) await page.screenshot({ path: path.join(keep, `${name}.png`) }); };
  const thumb = (i) => page.locator('.ace-slide-thumb').nth(i);
  const shapeX = (name) => store('(s,n)=>{const q=s.slide.shapes.find(x=>x.name===n);return (q.inherited??q).x/9525}', name);
  const storyText = () => store('s=>s.textOf(s.editing.storyId)');

  check('the deck opens for editing', await store('s=>s.editable&&s.snapshot.slides.length===6'));
  check('only the fonts\' measurements are downloaded', await page.evaluate(() => performance.getEntriesByType('resource').filter((e) => e.name.includes('/api/slides/font-file')).length === 0));
  const original = fs.readFileSync(deck);
  await page.waitForTimeout(2600);
  check('opening alone never writes the file', fs.readFileSync(deck).equals(original));

  // ---- 选中、拖动、吸附、缩放 ----
  await thumb(3).click();
  await page.mouse.click(...await at(580, 380));
  check('clicking selects the shape', (await store('s=>s.selectedShapes.map(x=>x.name).join()')) === 'LinkBox');
  await shot('selected');
  const x0 = await shapeX('LinkBox');
  await drag(await at(580, 380), await at(640, 383), { release: false });
  await page.waitForTimeout(60);
  await shot('dragging');
  check('dragging shows alignment guides', await page.locator('.ace-slide-overlay .is-guide').count() > 0);
  await page.mouse.up();
  const x1 = await shapeX('LinkBox');
  check('dragging moves the shape', x1 > x0 + 40, [x0, x1]);
  await page.keyboard.press('Control+z');
  check('one undo puts it back', Math.abs(await shapeX('LinkBox') - x0) < 0.1);
  await page.keyboard.press('Control+y');
  check('Ctrl+Y redoes', Math.abs(await shapeX('LinkBox') - x1) < 0.1);
  const corner = await page.locator('[data-handle=se]').boundingBox();
  const width = await store('s=>s.selectedShapes[0].width');
  await drag([corner.x + 4, corner.y + 4], [corner.x + 64, corner.y + 44], { release: false });
  await page.keyboard.press('Escape');
  await page.mouse.up();
  check('Escape cancels a resize', (await store('s=>s.selectedShapes[0].width')) === width);
  await page.keyboard.press('Shift+ArrowRight');
  check('arrow keys nudge', Math.abs(await shapeX('LinkBox') - x1 - 10) < 0.1);
  await page.keyboard.press('Control+k');
  check('Ctrl+K with a selection asks AI instead of opening search', await page.locator('.ace-slide-ask input').isVisible() && await page.evaluate(() => window.searchOpened) === 0);
  await page.keyboard.press('Escape');

  // ---- 不抢输入框的按键 ----
  await page.locator('#composer').click();
  await page.keyboard.type('a');
  await page.keyboard.press('Delete');
  await page.keyboard.press('Control+k');
  check('keys typed elsewhere stay there', (await page.locator('#composer').inputValue()) === 'a'
    && await store('s=>s.slide.shapes.some(x=>x.name==="LinkBox")&&!s.editing') && await page.evaluate(() => window.searchOpened) === 1);

  // ---- 改字、输入法、表格 ----
  await thumb(1).click();
  await page.mouse.dblclick(...await at(300, 100));
  check('double click edits text', !!(await store('s=>!!s.editing')));
  const title = await storyText();
  await page.keyboard.press('End');
  const cdp = await page.context().newCDPSession(page);
  await cdp.send('Input.imeSetComposition', { text: 'ni', selectionStart: 2, selectionEnd: 2 });
  await cdp.send('Input.imeSetComposition', { text: '你好', selectionStart: 2, selectionEnd: 2 });
  check('an input method composes in place', (await storyText()) === `${title}你好`, await storyText());
  await cdp.send('Input.insertText', { text: '你好' });
  check('committing does not repeat the text', (await storyText()) === `${title}你好`, await storyText());
  await page.keyboard.press('Shift+ArrowLeft');
  await page.keyboard.press('Control+b');
  check('bold applies to the selection', await store('s=>s.story(s.editing.storyId).paragraphs[0].runs.at(-1).style.bold===true'));
  await shot('editing');
  await page.keyboard.press('Enter');
  await page.keyboard.insertText('第二段');
  await page.keyboard.press('Escape');
  check('Escape leaves text but keeps the selection', await store('s=>!s.editing&&s.selection.length===1'));
  await thumb(4).click();
  await page.mouse.dblclick(...await at(420, 270));
  await page.keyboard.press('Control+a');
  await page.keyboard.insertText('1,350');
  check('a table cell can be edited', (await storyText()) === '1,350');
  await page.keyboard.press('Escape');
  await saved();
  snapshot('text-and-table');

  // ---- 页面:三种会让 PowerPoint 打不开的修改 ----
  await thumb(5).click({ button: 'right' });
  await page.getByRole('menuitem', { name: '复制一页' }).click();
  check('a slide with a chart is duplicated', (await store('s=>s.snapshot.slides.length')) === 7);
  await saved();
  snapshot('duplicate-chart');
  await thumb(2).click();
  await page.keyboard.press('Control+d');
  await saved();
  snapshot('duplicate-smartart');
  await thumb(0).click();
  await page.mouse.click(...await at(640, 410));
  await page.keyboard.press('Delete');
  check('an animated shape is deleted', (await store('s=>s.slide.shapes.length')) === 1);
  await saved();
  snapshot('delete-animated');
  await page.locator('.ace-slide-rail-add').click();
  const from = await thumb(1).boundingBox();
  const to = await thumb(4).boundingBox();
  await drag([from.x + 80, from.y + 40], [from.x + 80, to.y + to.height - 6]);
  check('dragging a thumbnail reorders', (await store('s=>s.slideIndex')) === 4);

  // ---- 插入与属性 ----
  await page.getByRole('button', { name: '插入文本框' }).click();
  await page.keyboard.insertText('新加的文字');
  check('a new text box is ready to type in', (await storyText()) === '新加的文字');
  await page.keyboard.press('Escape');
  await page.getByRole('button', { name: '插入形状' }).click();
  await page.getByRole('button', { name: '菱形' }).click();
  await page.getByRole('button', { name: '填充颜色' }).click();
  await page.locator('.ace-slide-popover').getByRole('button', { name: '#16A34A' }).click();
  check('shapes can be added and filled', await store('s=>s.selectedShapes[0].geometry==="diamond"&&/16A34A/i.test(s.selectedShapes[0].resolvedFillColor)'));
  await page.getByRole('button', { name: '属性', exact: true }).click();
  await page.getByLabel('横向位置').fill('100');
  await page.keyboard.press('Enter');
  check('the inspector sets exact positions', Math.abs(await store('s=>s.selectedShapes[0].x/9525') - 100) < 0.2);
  await page.locator('input[type=file]').setInputFiles(path.join(web, 'public/acecode-logo.png')).catch(async () => {
    await page.locator('input[type=file]').setInputFiles({ name: 'dot.png', mimeType: 'image/png', buffer: Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAoAAAAKCAIAAAACUFjqAAAAEklEQVR4nGP8z4APMOGVHbHSAEEsAROxCnMTAAAAAElFTkSuQmCC', 'base64') });
  });
  await page.waitForFunction(() => window.store.selectedShapes[0]?.kind === 'picture');
  check('a picture is inserted', true);
  await page.getByRole('button', { name: '备注', exact: true }).click();
  await page.getByRole('textbox', { name: '备注' }).fill('讲三分钟');
  await shot('inspector');
  await saved();
  snapshot('everything');
  check('notes are stored', (await store('s=>s.slide.notes')) === '讲三分钟');

  // ---- 加入对话、让 AI 改 ----
  await thumb(0).click();
  await page.mouse.click(...await at(640, 300));
  await page.mouse.click(...await at(640, 300), { button: 'right' });
  await page.getByRole('menuitem', { name: '加入对话' }).click();
  check('a selection can be added to the chat', /^Slide 1\n- shape id \d+/.test(await page.evaluate(() => window.chatContexts[0]?.text || '')), await page.evaluate(() => window.chatContexts));
  modelReply = '{"note":"已缩短标题","edits":[{"op":"text","story":"s1.t1","paragraphs":["四季度回顾"]}]}';
  await page.locator('.ace-slide-float').getByRole('button', { name: '让 AI 改' }).click();
  await page.locator('.ace-slide-ask input').fill('短一点');
  await page.keyboard.press('Enter');
  await page.waitForTimeout(150);
  await thumb(1).click();
  check('other slides stay usable while AI works', (await store('s=>s.slideIndex===1&&!!s.aiJob')));
  await page.getByRole('button', { name: '保留' }).waitFor({ timeout: 15000 });
  await shot('review');
  const first = 's=>s.textOf(s.snapshot.slides[0].shapes[0].textStories[0].id)';
  check('nothing changes before it is kept', !(await store(first)).startsWith('四季度'));
  check('the model sees the slide and the request', modelRequests.at(-1).includes('短一点') && modelRequests.at(-1).includes('s1.t1'));
  await page.getByRole('button', { name: '保留' }).click();
  check('keeping applies the edit', (await store(first)) === '四季度回顾');
  await saved();
  snapshot('ai-edit');

  // ---- 切走再回来、别处修改、冲突 ----
  await page.evaluate(() => window.fixture.setVisible(false));
  await page.evaluate(() => window.fixture.setVisible(true));
  await page.locator('.ace-slide-overlay').waitFor();
  await page.locator('[data-slide-stage]').focus();
  await page.keyboard.press('Control+z');
  check('undo still works after leaving and coming back', !(await store(first)).startsWith('四季度'));
  await saved();
  const generation = await store('s=>s.generation');
  fs.copyFileSync(sample, deck);
  await page.waitForFunction((g) => window.store.generation > g, generation, { timeout: 8000 });
  check('a file changed elsewhere is reloaded', await store('s=>s.snapshot.slides.length===6'));
  await thumb(1).click();
  await page.mouse.dblclick(...await at(300, 100));
  await page.keyboard.insertText('我');
  fs.appendFileSync(deck, Buffer.alloc(0));
  const other = fs.readFileSync(sample);
  fs.writeFileSync(deck, Buffer.concat([other.subarray(0, other.length - 2), Buffer.from([1, 0]), Buffer.from('x')])); // 换了内容(zip 注释)
  await page.locator('.ace-slide-notice [class=ace-slide-primary], .ace-slide-notice .ace-slide-primary').first().waitFor({ timeout: 8000 });
  await shot('conflict');
  check('a conflict asks instead of overwriting', fs.readFileSync(deck).at(-1) === 'x'.charCodeAt(0));
  await page.getByRole('button', { name: '保留我的' }).click();
  await page.keyboard.press('Escape');
  await saved();
  check('keeping mine saves', fs.readFileSync(deck).at(-1) !== 'x'.charCodeAt(0));

  // ---- 后台的把关 ----
  const revision = await store('s=>s.revision');
  const url = (extra) => `http://127.0.0.1:${daemonPort}/api/slides/document?${new URLSearchParams({ cwd: workspace, path: '演示.pptx', ...extra })}`;
  const put = (extra, body) => fetch(url(extra), { method: 'PUT', headers: { 'X-ACECode-Token': TOKEN }, body });
  check('broken content is refused', (await put({ revision }, 'not a pptx')).status === 422);
  check('an old revision is refused', (await put({ revision: 'old' }, fs.readFileSync(sample))).status === 409);
  const elsewhere = path.join(temporary, 'outside.pptx');
  fs.copyFileSync(sample, elsewhere);
  const readOnly = await fetch(url({ cwd: temporary, path: elsewhere }), { headers: { 'X-ACECode-Token': TOKEN } });
  check('a deck outside the workspace opens read-only', readOnly.ok && readOnly.headers.get('X-Slides-Editable') === '0');
  check('and cannot be written', (await put({ cwd: temporary, path: elsewhere, revision: readOnly.headers.get('X-Slides-Revision') }, fs.readFileSync(sample))).status === 403);
  check('no temporary files are left behind', fs.readdirSync(workspace).filter((name) => name.endsWith('.tmp')).length === 0, fs.readdirSync(workspace));
  // 右侧面板默认只有五百多像素宽:缩略图要横排在画布下方,仍然能看到、能点、能拖动排序。
  {
    const narrow = await browser.newPage({ viewport: { width: 650, height: 800 } });
    narrow.on('pageerror', (error) => errors.push(error.stack || error.message));
    fs.copyFileSync(sample, path.join(workspace, 'narrow.pptx'));
    await narrow.goto(page.url().replace(/path=[^&]*/, 'path=narrow.pptx'));
    await narrow.locator('.ace-slide-overlay').waitFor({ timeout: 60000 });
    const thumbs = narrow.locator('.ace-slide-thumb');
    const first = await thumbs.nth(0).boundingBox();
    const third = await thumbs.nth(2).boundingBox();
    const canvas = await narrow.locator('.ace-slide-page').boundingBox();
    check('a narrow panel shows the slides in a row under the canvas',
      first.y > canvas.y + canvas.height && Math.abs(first.y - third.y) < 2 && canvas.width > 400, { first, third, canvas });
    const name = (index) => narrow.evaluate((i) => window.store.snapshot.slides[i].id, index);
    const moved = await name(0);
    await narrow.mouse.move(first.x + 60, first.y + 40);
    await narrow.mouse.down();
    await narrow.mouse.move(first.x + 90, first.y + 40, { steps: 3 });
    await narrow.mouse.move(third.x + third.width - 8, third.y + 40, { steps: 6 });
    if (keep) await narrow.screenshot({ path: path.join(keep, 'narrow.png') });
    await narrow.mouse.up();
    check('slides are reordered by dragging sideways', await name(2) === moved);
    await narrow.getByRole('button', { name: '属性' }).first().click();
    await narrow.waitForTimeout(400);
    if (keep) await narrow.screenshot({ path: path.join(keep, 'narrow-inspector.png') });
    const squeezed = await narrow.locator('.ace-slide-page').boundingBox();
    check('the slide stays usable next to the format panel', squeezed.width >= 240, squeezed);
    await narrow.close();
  }
  // 本机一个字体都没有时,引擎会想去网上取自带的字体包;打包时那个模块已经换掉,这里守着它不回来。
  {
    const bare = await browser.newPage({ viewport: { width: 1280, height: 800 } });
    bare.on('request', (request) => { if (!/^(http:\/\/127\.0\.0\.1|blob:|data:)/.test(request.url())) outside.push(request.url()); });
    bare.on('pageerror', (error) => errors.push(error.stack || error.message));
    await bare.route('**/api/slides/fonts', async (route) => {
      const { faces } = route.request().postDataJSON();
      await route.fulfill({ json: { faces: faces.map(() => ({ found: false })) } });
    });
    const started = Date.now();
    await bare.goto(page.url());
    await bare.locator('.ace-slide-overlay').waitFor({ timeout: 60000 });
    const took = Date.now() - started;
    await bare.waitForTimeout(1500);
    if (keep) await bare.screenshot({ path: path.join(keep, 'no-fonts.png') });
    check('a machine without the fonts opens the file without waiting for downloads', took < 8000, took);
    await bare.close();
  }
  if (measure) {
    fs.copyFileSync(measure, path.join(workspace, 'measure.pptx'));
    const other2 = await browser.newPage({ viewport: { width: 1280, height: 800 } });
    const memory = async () => {
      const session = await other2.context().newCDPSession(other2);
      await session.send('HeapProfiler.collectGarbage');
      return Math.round((await other2.evaluate(() => performance.memory.usedJSHeapSize)) / 1e6);
    };
    await other2.goto(page.url().replace(/path=[^&]*/, 'path=measure.pptx'));
    const opened = Date.now();
    await other2.locator('.ace-slide-overlay').waitFor({ timeout: 60000 });
    const step = await other2.evaluate(async () => {
      const s = window.store;
      s.goTo(s.snapshot.slides.length - 1);
      const shape = s.slide.shapes[0];
      const times = [];
      for (let i = 0; i < 40; i += 1) {
        const started = performance.now();
        s.select([shape.id]);
        const [[id, rect]] = s.selectedRects();
        s.setRects([[id, { ...rect, x: rect.x + 1 }]], { boundary: false });
        await s.deck.paint(document.querySelector('.ace-slide-page canvas'), s.frame(), 0.6);
        times.push(performance.now() - started);
      }
      return times.sort((a, b) => a - b)[20];
    });
    const info = await (await browser.newBrowserCDPSession()).send('SystemInfo.getProcessInfo').catch(() => null);
    console.log(`[measure] ${await other2.evaluate(() => window.store.snapshot.slides.length)} slides, open ${Date.now() - opened} ms after load, drag step ${step.toFixed(1)} ms, JS heap ${await memory()} MB, renderer pids ${info?.processInfo.filter((p) => p.type === 'renderer').map((p) => p.id).join(',')}`);
    if (process.env.ACE_MEASURE_HOLD) await new Promise((resolve) => { setTimeout(resolve, Number(process.env.ACE_MEASURE_HOLD)); });
    await other2.close();
  }
  check('no page errors', errors.length === 0, errors);
  check('no requests leave this machine', outside.length === 0, outside);
} catch (error) {
  failed += 1;
  console.error(error);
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
