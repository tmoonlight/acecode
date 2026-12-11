// 图片查看层点什么都没反应的核对。真实 ChatView + 模拟接口 + 无头浏览器,不起 daemon。
// Run from web:
//   node scripts/test-image-preview-duplicates.mjs
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
//
// 用户反馈:图片查看层偶尔整个没反应,关不掉,悬停还能看到「关闭」提示;在开发者工具里删掉
// 那个 div,应用照常能用。原因是同一张图在会话里被读过两次:工具结果没有时间戳,消息 id 只剩
// 正文的哈希,两行「已查看 N 张图像」拿到同一个 React key。列表在它们前面一有变化,React 就把
// 前一行漏在页面上(既不复用也不删除),从那一行点开的图片层跟着失去响应。
//
// 各场景都先点开前一行的图片,再让列表在它前面发生变化:
//   1. 更早的历史补进来;两次调用的 tool call id 不同、相同(有的模型会重复使用)各跑一遍;
//   2. 同一回合里读了两次,回合结束、前面的工具行换成「已处理」;
//   3. 一次调用连着读了两张同样的图(同一行里两个相同的缩略图)。
import assert from 'node:assert/strict';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer, transformWithEsbuild } from 'vite';

const web = fileURLToPath(new URL('../', import.meta.url));
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');

const entry = `
import React from 'react';
import {createRoot} from 'react-dom/client';
import {ChatView} from '/src/components/ChatView.jsx';
import {connection} from '/src/lib/connection.js';
import {applyLocalePreference} from '/src/i18n/index.js';
import '/src/styles/globals.css';
await applyLocalePreference('zh-CN');
const root=createRoot(document.getElementById('root')), empty=[];
let sid='';
window.fixture={
 render(id){sid=id;root.render(<ChatView sessionRef={{sessionId:sid,title:'图片查看验证',workspaceHash:''}}
 health={{}} permissionRequests={empty} recentExpertIds={empty}/>);},
 event(type,payload){connection.dispatchEvent(new CustomEvent('message',{detail:{type,session_id:sid,payload}}));},
};
`;
const html = `<!doctype html><html><head><meta charset="UTF-8"/></head>
<body><div id="root" style="height:100vh;display:flex;width:100%;background:var(--ace-bg);color:var(--ace-fg)"></div>
<script>class FixtureWebSocket extends EventTarget {static OPEN=1;static CLOSED=3;constructor(){super();this.readyState=1;setTimeout(()=>this.dispatchEvent(new Event('open')),0);}send(){}close(){this.readyState=3;}}window.WebSocket=FixtureWebSocket;</script>
<script type="module" src="/@id/virtual:image-preview-fixture"></script></body></html>`;
const server = await createServer({
  root: web, configFile: path.join(web, 'vite.config.js'), logLevel: 'error', server: { host: '127.0.0.1', port: 0 },
  plugins: [{ name: 'image-preview-fixture', enforce: 'pre',
    resolveId(id) { if (id === 'virtual:image-preview-fixture') return '\0virtual:image-preview-fixture'; },
    async load(id) { if (id === '\0virtual:image-preview-fixture') return (await transformWithEsbuild(entry, 'fixture.jsx', { loader: 'jsx', jsx: 'automatic' })).code; },
    configureServer(vite) { vite.middlewares.use('/image-preview-fixture', async (_req, res) => {
      res.setHeader('Content-Type', 'text/html'); res.end(await vite.transformIndexHtml('/image-preview-fixture', html));
    }); },
  }],
});

const PICTURE = '<svg xmlns="http://www.w3.org/2000/svg" width="320" height="200"><rect width="320" height="200" fill="#4a7"/></svg>';
// 与真实会话一致:两次读同一张图,正文相同、没有时间戳,服务端算出来的消息 id 也相同。
const SAME_RESULT_ID = 'same-image-result';
const image = { id: 'same-attachment', name: 'shot.png', kind: 'image', mime_type: 'image/svg+xml', blob_url: '/api/fixture-picture' };
const user = (id, text) => ({ id, role: 'user', content: text });
const reply = (id, text) => ({ id, role: 'assistant', content: text });
const calls = (id, ...list) => ({ id, role: 'assistant', content: '',
  tool_calls: list.map(([callId, name]) => ({ id: callId, type: 'function', function: { name, arguments: '{}' } })) });
const imageResult = (callId, parts = 1) => ({ id: SAME_RESULT_ID, role: 'tool', tool_call_id: callId,
  content: 'Image: shot.png', content_parts: Array.from({ length: parts }, () => ({ type: 'image', attachment: image })) });
const textResult = (id, callId) => ({ id, role: 'tool', tool_call_id: callId, content: 'found' });

const twoReads = (first, second) => [
  user('u1', '看一下这张图'), calls('a1', [first, 'file_read']), imageResult(first), reply('a2', '看完了'),
  user('u2', '再看一次'), calls('a3', [second, 'file_read']), imageResult(second), reply('a4', '还是那张图'),
];
const older = [user('old-u', '更早的问题'), reply('old-a', '更早的回复\n\n'.repeat(40))];

const errors = [], keyWarnings = [], pending = [], failures = [];
const check = (name, ok, detail = '') => {
  console.log((ok ? '[pass] ' : '[FAIL] ') + name + (ok ? '' : ` :: ${JSON.stringify(detail)}`));
  if (!ok) failures.push(name);
};
let browser;
try {
  await server.listen();
  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const open = async (sid) => {
    const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });
    page.on('pageerror', (error) => errors.push(error.message));
    page.on('console', (message) => { if (/same key/.test(message.text())) keyWarnings.push(message.text().slice(0, 160)); });
    await page.route('**/api/**', async (route) => {
      const url = new URL(route.request().url());
      if (url.pathname === '/api/fixture-picture') {
        await route.fulfill({ contentType: 'image/svg+xml', body: PICTURE });
        return;
      }
      let data = {};
      if (url.pathname.endsWith('/messages')) {
        if (url.searchParams.has('before')) {
          await new Promise((resolve) => pending.push(async () => {
            await route.fulfill({ contentType: 'application/json', body: JSON.stringify({ messages: older, has_more: false }) });
            resolve();
          }));
          return;
        }
        data = url.pathname.includes('paged')
          ? { messages: twoReads('c1', url.pathname.includes('same-call') ? 'c1' : 'c2'), events: [], status: 'idle', has_more: true, before: 'cursor' }
          : { messages: [], events: [], status: 'idle', has_more: false };
      } else if (url.pathname.includes('models')) data = { models: [], profiles: [] };
      else if (url.pathname.includes('workspaces')) data = { workspaces: [] };
      else if (url.pathname.includes('history')) data = { items: [], history: [] };
      else if (url.pathname.includes('commands')) data = { commands: [] };
      else if (url.pathname.includes('skills')) data = { skills: [] };
      else if (url.pathname.includes('experts')) data = { experts: [] };
      else if (url.pathname.includes('subagents')) data = { tasks: [] };
      await route.fulfill({ contentType: 'application/json', body: JSON.stringify(data) });
    });
    await page.goto(`http://127.0.0.1:${server.httpServer.address().port}/image-preview-fixture`);
    await page.waitForFunction(() => !!window.fixture);
    await page.evaluate((id) => window.fixture.render(id), sid);
    return page;
  };
  const thumbs = (page) => page.locator('.ace-chat-transcript-scroll [data-desktop-attachment-id]');
  const layer = (page) => page.locator('[role="dialog"][aria-label="图片预览"]');
  const settle = (page) => page.waitForTimeout(250);
  // 变化之后:缩放要动,关闭要关得掉,页面上的缩略图个数要和记录一致(多出来的就是漏在页面上的行)。
  const verify = async (page, name, expectedThumbs) => {
    const before = await layer(page).count();
    if (before > 0) {
      await layer(page).first().getByRole('button', { name: '放大预览' }).click();
      await settle(page);
      const percent = await layer(page).first().getByRole('button', { name: '适应窗口' }).innerText();
      check(`${name}:放大有反应`, percent === '125%', percent);
      check(`${name}:悬停提示还在`, await layer(page).first().getByRole('button', { name: '关闭预览' }).getAttribute('title') === '关闭');
      await layer(page).first().getByRole('button', { name: '关闭预览' }).click();
      await settle(page);
    }
    check(`${name}:图片层能关掉`, await layer(page).count() === 0, await layer(page).count());
    check(`${name}:页面上没有多出来的图片`, await thumbs(page).count() === expectedThumbs, await thumbs(page).count());
  };

  for (const [sid, name] of [['paged', '补进更早的历史'], ['paged-same-call', '补进更早的历史(tool call id 相同)']]) {
    const page = await open(sid);
    await page.waitForFunction(() => document.querySelectorAll('.ace-chat-transcript-scroll [data-desktop-attachment-id]').length === 2);
    await settle(page);
    const viewport = page.locator('.ace-chat-transcript-scroll');
    await viewport.evaluate((el) => { el.scrollTop = 0; });
    const box = await viewport.boundingBox();
    await page.mouse.move(box.x + box.width / 2, box.y + 150);
    await page.mouse.wheel(0, -200);
    for (let i = 0; i < 60 && pending.length === 0; i += 1) await page.waitForTimeout(50);
    assert.ok(pending.length, '应当已经请求更早的历史');
    await thumbs(page).first().click();
    await layer(page).waitFor();
    await pending.shift()();
    await page.getByText('更早的问题').first().waitFor({ state: 'attached' });
    await settle(page);
    await verify(page, name, 2);
    await page.close();
  }

  // 逐个发事件,和 daemon 推送的顺序一致。
  const send = (page, type, payload) => page.evaluate(([t, p]) => window.fixture.event(t, p), [type, payload]);
  const runTool = async (page, callId, tool, attachments = []) => {
    await send(page, 'tool_start', { tool, tool_call_id: callId, args: {} });
    await send(page, 'tool_end', { tool, tool_call_id: callId, success: true, output: attachments.length ? 'Image: shot.png' : 'found',
      attachments, message_id: attachments.length ? SAME_RESULT_ID : `result-${callId}` });
  };
  const startTurn = async (page) => {
    await settle(page);
    await send(page, 'message', { id: 'u-live', role: 'user', content: '对比一下' });
    await send(page, 'busy_changed', { busy: true, turn_id: 'turn-1' });
  };
  const finishTurn = async (page) => {
    await send(page, 'message', { id: 'a-live', role: 'assistant', content: '对比完了' });
    await send(page, 'busy_changed', { busy: false, turn_id: 'turn-1' });
    await send(page, 'done', { turn_id: 'turn-1' });
    await settle(page);
  };

  {
    const page = await open('live');
    await startTurn(page);
    await runTool(page, 'g1', 'grep');
    await runTool(page, 'r1', 'file_read', [{ ...image, type: 'image' }]);
    await runTool(page, 'g2', 'grep');
    await runTool(page, 'r2', 'file_read', [{ ...image, type: 'image' }]);
    await settle(page);
    check('回合进行中两张图各占一行', await thumbs(page).count() === 2, await thumbs(page).count());
    await thumbs(page).first().click();
    await layer(page).waitFor();
    await finishTurn(page);
    await verify(page, '回合结束', 2);
    await page.close();
  }

  {
    const page = await open('same-row');
    await startTurn(page);
    await runTool(page, 'r1', 'file_read', [{ ...image, type: 'image' }]);
    await runTool(page, 'r2', 'file_read', [{ ...image, type: 'image' }]);
    await settle(page);
    await thumbs(page).first().click();
    await layer(page).waitFor();
    await runTool(page, 'r3', 'file_read', [{ ...image, type: 'image' }]);
    await finishTurn(page);
    await verify(page, '同一行里的相同图片', 3);
    await page.close();
  }

  check('React 没有报告重复 key', keyWarnings.length === 0, keyWarnings);
  check('页面没有脚本错误', errors.length === 0, errors);
} finally {
  await browser?.close();
  await server.close();
}
if (failures.length) {
  console.error(`${failures.length} 项没通过`);
  process.exit(1);
}
