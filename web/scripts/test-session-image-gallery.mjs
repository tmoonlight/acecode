// 点开图片后左右看整个会话的图。真实 ChatView + 模拟接口 + 无头浏览器,不起 daemon。
// Run from web:
//   node scripts/test-session-image-gallery.mjs
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
// ACE_SHOT_DIR 有值时把几个关键画面截图存进去。
//
// 看的是:按钮、方向键、拖动、触控板横滑都能换;点重复出现的图从被点的那张开始;放大后拖动仍是
// 平移;滑动松手和点到头的按钮不会把大图关掉;翻到已加载的第一张还能接着翻更早的记录,
// 而背后的对话停在原处;正在看的时候来了新图,当前这张不动。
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
import {AttachmentStrip} from '/src/components/AttachmentStrip.jsx';
import {RemoteSessionView} from '/src/components/RemoteSessionView.jsx';
import {InputBar} from '/src/components/InputBar.jsx';
import {SlashCommandsProvider} from '/src/components/SlashCommandsContext.jsx';
import {appendComposerImageAttachments} from '/src/lib/composerImagePresentation.js';
import {composerContentText} from '/src/lib/composerContent.js';
import {connection} from '/src/lib/connection.js';
import {applyLocalePreference} from '/src/i18n/index.js';
import '/src/styles/globals.css';
await applyLocalePreference('zh-CN');
const root=createRoot(document.getElementById('root')), empty=[];
let sid='';
window.fixture={
 render(id){sid=id;root.render(<ChatView sessionRef={{sessionId:sid,title:'看图验证',workspaceHash:''}}
 health={{}} permissionRequests={empty} recentExpertIds={empty}/>);},
 // 不在会话里的两处:侧边聊天用的附件条、输入框里还没发出去的图。
 loose(list){const content=appendComposerImageAttachments({version:1,parts:[]},list);
  root.render(<main style={{padding:40,width:'100%'}}><div id="strip"><AttachmentStrip attachments={list}/></div>
  <SlashCommandsProvider><InputBar value={composerContentText(content)} composerContent={content} attachments={list}
   currentSessionId="loose" cwd="C:/fixture" onChange={()=>{}} onMediaFiles={()=>{}}/></SlashCommandsProvider></main>);},
 // 别人分享来的会话:尾页两张图,更早一页一张。
 shared(tail,older){const api={peerAttachmentUrl:(_peer,id)=>'/api/fixture-picture/'+id.replace('att-',''),
   peerMessages:async(_peer,before)=>before?{messages:older,has_older:false}:{messages:tail,has_older:true,before:'cursor'},
   peerSocket:()=>({send(){},close(){}}),listPeers:async()=>({peers:[]})};
  root.render(<RemoteSessionView api={api} peer={{id:'peer-1',title:'共享'}}/>);},
 event(type,payload){connection.dispatchEvent(new CustomEvent('message',{detail:{type,session_id:sid,payload}}));},
};
`;
const html = `<!doctype html><html><head><meta charset="UTF-8"/></head>
<body><div id="root" style="height:100vh;display:flex;width:100%;background:var(--ace-bg);color:var(--ace-fg)"></div>
<script>class FixtureWebSocket extends EventTarget {static OPEN=1;static CLOSED=3;constructor(){super();this.readyState=1;setTimeout(()=>this.dispatchEvent(new Event('open')),0);}send(){}close(){this.readyState=3;}}window.WebSocket=FixtureWebSocket;</script>
<script type="module" src="/@id/virtual:gallery-fixture"></script></body></html>`;
const server = await createServer({
  root: web, configFile: path.join(web, 'vite.config.js'), logLevel: 'error', server: { host: '127.0.0.1', port: 0 },
  plugins: [{ name: 'gallery-fixture', enforce: 'pre',
    resolveId(id) { if (id === 'virtual:gallery-fixture') return '\0virtual:gallery-fixture'; },
    async load(id) { if (id === '\0virtual:gallery-fixture') return (await transformWithEsbuild(entry, 'fixture.jsx', { loader: 'jsx', jsx: 'automatic' })).code; },
    configureServer(vite) { vite.middlewares.use('/gallery-fixture', async (_req, res) => {
      res.setHeader('Content-Type', 'text/html'); res.end(await vite.transformIndexHtml('/gallery-fixture', html));
    }); },
  }],
});

const COLORS = { a: '#2563eb', b: '#16a34a', c: '#dc2626', d: '#9333ea', e: '#ea580c', old: '#0891b2', older: '#ca8a04' };
const svg = (name) => `<svg xmlns="http://www.w3.org/2000/svg" width="900" height="560"><rect width="900" height="560" fill="${COLORS[name] || '#555'}"/><text x="450" y="320" font-size="160" fill="#fff" text-anchor="middle">${name}</text></svg>`;
const attachment = (name) => ({ id: `att-${name}`, name: `${name}.png`, kind: 'image', mime_type: 'image/png', blob_url: `/api/fixture-picture/${name}` });
const images = (...names) => names.map((name) => ({ type: 'image', attachment: attachment(name) }));

let position = 1000;
const at = (message) => ({ ...message, message_position: String(position += 1) });
const user = (id, text, ...names) => at({ id, role: 'user', content: text, content_parts: images(...names) });
const reply = (id, text) => at({ id, role: 'assistant', content: text });
const read = (callId, ...names) => [
  at({ id: `call-${callId}`, role: 'assistant', content: '', tool_calls: [{ id: callId, type: 'function', function: { name: 'file_read', arguments: '{}' } }] }),
  at({ id: `result-${names.join('-')}`, role: 'tool', tool_call_id: callId, content: 'Image', content_parts: images(...names) }),
];
const filler = (prefix, count) => Array.from({ length: count }, (_, index) => [
  user(`${prefix}-u${index}`, `${prefix} 问题 ${index}`), reply(`${prefix}-a${index}`, `${prefix} 回复 ${index}`),
]).flat();

// a b 用户发的;c d 读的;a 再读一次(与第一张同附件);e 用户发的。
const talk = () => [
  user('u1', '看这两张', 'a', 'b'), ...read('c1', 'c', 'd'), reply('a1', '看过了'),
  user('u2', '再看第一张'), ...read('c2', 'a'), reply('a2', '还是那张'),
  user('u3', '最后一张', 'e'), reply('a3', '好的'),
];
// 更早的两页:第一页一张图都没有,第二页才有。
const pages = {
  cursor1: () => ({ messages: filler('近', 20), has_more: true, before: 'cursor2' }),
  cursor2: () => ({ messages: [user('old-u', '更早的图', 'old'), ...filler('远', 4)], has_more: false }),
};
const sessions = {
  plain: () => ({ messages: talk(), has_more: false }),
  paged: () => ({ messages: [...filler('中', 12), ...talk()], has_more: true, before: 'cursor1' }),
  single: () => ({ messages: [user('only', '一张图', 'a'), reply('only-a', '好')], has_more: false }),
};

const errors = [], failures = [];
const check = (name, ok, detail = '') => {
  console.log((ok ? '[pass] ' : '[FAIL] ') + name + (ok ? '' : ` :: ${JSON.stringify(detail)}`));
  if (!ok) failures.push(name);
};
let browser;
try {
  await server.listen();
  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const open = async (sid, options = {}) => {
    const context = await browser.newContext({ viewport: { width: 1280, height: 800 }, ...options });
    const page = await context.newPage();
    page.requested = [];
    page.on('pageerror', (error) => errors.push(error.message));
    page.on('console', (message) => { if (/same key|Maximum update depth|Cannot update/.test(message.text())) errors.push(message.text().slice(0, 200)); });
    await page.route('**/api/**', async (route) => {
      const url = new URL(route.request().url());
      if (url.pathname.startsWith('/api/fixture-picture/')) {
        await route.fulfill({ contentType: 'image/svg+xml', body: svg(url.pathname.split('/').pop()) });
        return;
      }
      let data = {};
      if (url.pathname.endsWith('/messages')) {
        const before = url.searchParams.get('before');
        const id = decodeURIComponent(url.pathname.split('/').at(-2));
        if (before) { page.requested.push(before); await new Promise((resolve) => setTimeout(resolve, 120)); }
        data = { events: [], status: 'idle', ...(before ? pages[before]() : (sessions[id] || sessions.plain)()) };
      } else if (url.pathname.includes('models')) data = { models: [], profiles: [] };
      else if (url.pathname.includes('workspaces')) data = { workspaces: [] };
      else if (url.pathname.includes('history')) data = { items: [], history: [] };
      else if (url.pathname.includes('commands')) data = { commands: [] };
      else if (url.pathname.includes('skills')) data = { skills: [] };
      else if (url.pathname.includes('experts')) data = { experts: [] };
      else if (url.pathname.includes('subagents')) data = { tasks: [] };
      await route.fulfill({ contentType: 'application/json', body: JSON.stringify(data) });
    });
    await page.goto(`http://127.0.0.1:${server.httpServer.address().port}/gallery-fixture`);
    await page.waitForFunction(() => !!window.fixture);
    await page.evaluate((id) => window.fixture.render(id), sid);
    await page.locator('.ace-chat-transcript-scroll [data-desktop-attachment-id]').first().waitFor();
    await page.waitForTimeout(250);
    return page;
  };
  const thumb = (page, index) => page.locator('.ace-chat-transcript-scroll [data-desktop-attachment-id]').nth(index);
  const layer = (page) => page.locator('[role="dialog"][aria-label="图片预览"]');
  const button = (page, name) => layer(page).getByRole('button', { name, exact: true });
  const settle = (page) => page.waitForTimeout(320);
  // 正中间露出来的是哪张、计数写的是什么。
  const showing = (page) => page.evaluate(() => {
    const dialog = document.querySelector('[role="dialog"][aria-label="图片预览"]');
    if (!dialog) return 'closed';
    const middle = [...dialog.querySelectorAll('img')].filter((image) => {
      const box = image.getBoundingClientRect();
      return box.width > 0 && box.left < innerWidth / 2 && box.right > innerWidth / 2;
    }).map((image) => image.src.split('/').pop());
    return `${middle.join('+')} ${dialog.querySelector('[data-image-position]')?.textContent || '-'}`;
  });
  const expectShowing = async (page, name, expected) => {
    const actual = await showing(page);
    check(name, actual === expected, { actual, expected });
  };
  const shot = async (page, name) => {
    if (process.env.ACE_SHOT_DIR) await page.screenshot({ path: path.join(process.env.ACE_SHOT_DIR, `${name}.png`) });
  };
  const drag = async (page, from, to, { steps = 12, y = 400, release = true } = {}) => {
    await page.mouse.move(from, y);
    await page.mouse.down();
    await page.mouse.move(to, y, { steps });
    if (release) await page.mouse.up();
  };

  const buttonsAndKeys = async () => {
    const page = await open('plain');
    check('缩略图齐了', await page.locator('.ace-chat-transcript-scroll [data-desktop-attachment-id]').count() === 6);
    await thumb(page, 1).click();
    await layer(page).waitFor();
    await settle(page);
    await expectShowing(page, '点第二张从第二张开始', 'b 2 / 6');
    await shot(page, 'gallery-open');
    await button(page, '下一张图片').click(); await settle(page);
    await expectShowing(page, '按钮到下一张,跨到另一条消息', 'c 3 / 6');
    await page.keyboard.press('ArrowRight'); await settle(page);
    await expectShowing(page, '右方向键', 'd 4 / 6');
    await page.keyboard.press('ArrowLeft'); await settle(page);
    await expectShowing(page, '左方向键', 'c 3 / 6');
    for (let i = 0; i < 3; i += 1) await page.keyboard.press('ArrowRight');
    await settle(page);
    await expectShowing(page, '连按三下不漏', 'e 6 / 6');
    check('到头的按钮不能点', await button(page, '下一张图片').isDisabled());
    const box = await button(page, '下一张图片').boundingBox();
    await page.mouse.click(box.x + box.width / 2, box.y + box.height / 2); await settle(page);
    await expectShowing(page, '点到头的按钮不会关掉', 'e 6 / 6');
    await page.keyboard.press('ArrowRight'); await settle(page);
    await expectShowing(page, '到头再按停在原处', 'e 6 / 6');
    await shot(page, 'gallery-end');
    await page.keyboard.press('Escape'); await settle(page);
    check('Esc 关掉', await layer(page).count() === 0);
    await thumb(page, 4).click(); await settle(page);
    await expectShowing(page, '重复的图从被点的那张开始', 'a 5 / 6');
    await page.keyboard.press('ArrowLeft'); await settle(page);
    await expectShowing(page, '重复的图前一张是它自己的邻居', 'd 4 / 6');
    await page.mouse.click(8, 8); await settle(page);
    check('点空白处关掉', await layer(page).count() === 0);
    await page.context().close();
  };

  const dragging = async () => {
    const page = await open('plain');
    await thumb(page, 1).click(); await layer(page).waitFor(); await settle(page);
    await drag(page, 800, 560, { release: false });
    const half = await showing(page);
    check('拖动时图片跟手', half.startsWith('b'), half);
    await shot(page, 'gallery-dragging');
    await page.mouse.up(); await settle(page);
    await expectShowing(page, '往左拖到下一张,松手不关', 'c 3 / 6');
    await drag(page, 500, 800); await settle(page);
    await expectShowing(page, '往右拖回上一张', 'b 2 / 6');
    await drag(page, 600, 540, { steps: 30 }); await page.waitForTimeout(150); await settle(page);
    const still = await showing(page);
    check('拖一点点弹回或甩过去,但不会关掉', still !== 'closed', still);
    await page.keyboard.press('Escape'); await settle(page);
    await thumb(page, 1).click(); await settle(page);
    await page.mouse.click(640, 400); await settle(page);
    await expectShowing(page, '点图片本身不关', 'b 2 / 6');
    // 从图片上按下,拖到空白处松手:落点是背景,也不能关。
    await page.mouse.move(640, 400); await page.mouse.down(); await page.mouse.move(1240, 410, { steps: 10 }); await page.mouse.up(); await settle(page);
    await expectShowing(page, '拖到空白处松手不关', 'a 1 / 6');
    await page.keyboard.press('ArrowRight'); await settle(page);
    // 放大以后拖动是平移。
    for (let i = 0; i < 5; i += 1) await button(page, '放大预览').click();
    await settle(page);
    await drag(page, 800, 600); await settle(page);
    await expectShowing(page, '放大后拖动仍是平移', 'b 2 / 6');
    check('放大比例还在', await button(page, '适应窗口').innerText() !== '100%');
    await page.keyboard.press('ArrowRight'); await settle(page);
    await expectShowing(page, '放大时也能用方向键换', 'c 3 / 6');
    check('换过去是原始大小', await button(page, '适应窗口').innerText() === '100%');
    // 触控板横滑:一次手势发很多事件,只换一张。
    await page.mouse.move(640, 400);
    for (let i = 0; i < 15; i += 1) await page.mouse.wheel(30, 0);
    await settle(page);
    await expectShowing(page, '触控板横滑一次只换一张', 'd 4 / 6');
    await page.mouse.wheel(0, -120); await settle(page);
    check('竖滚轮照旧缩放', await button(page, '适应窗口').innerText() === '118%');
    await page.context().close();
  };

  // 停在底部跟随、往上翻着看,两种都走一遍。
  const older = async (scrolledUp) => {
    const name = (text) => `${scrolledUp ? '往上翻着看' : '停在底部'}:${text}`;
    const page = await open('paged');
    const scroller = page.locator('.ace-chat-transcript-scroll');
    if (scrolledUp) {
      await page.mouse.move(640, 300);
      await page.mouse.wheel(0, -260);
      await page.waitForTimeout(300);
    }
    await thumb(page, 0).click(); await layer(page).waitFor(); await settle(page);
    await expectShowing(page, name('从已加载的第一张开始'), 'a 1 / 6');
    const anchor = () => page.evaluate(() => {
      const row = [...document.querySelectorAll('.ace-chat-transcript-scroll [data-chat-row]')].find((el) => el.textContent.includes('看这两张'));
      return row ? Math.round(row.getBoundingClientRect().top) : null;
    });
    const before = await anchor();
    await button(page, '上一张图片').click();
    await page.waitForTimeout(40);
    check(name('往前找时按钮转圈'), await button(page, '上一张图片').getAttribute('aria-busy') === 'true');
    await shot(page, `gallery-loading-earlier-${scrolledUp}`);
    await page.waitForFunction(() => document.querySelector('[data-image-position]')?.textContent === '1 / 7', null, { timeout: 8000 }).catch(() => {});
    await settle(page);
    await expectShowing(page, name('没图的那一页跳过,翻到更早的图'), 'old 1 / 7');
    check(name('只取了两页'), page.requested.join() === 'cursor1,cursor2', page.requested);
    check(name('到头了'), await button(page, '上一张图片').isDisabled());
    const after = await anchor();
    check(name('背后的对话停在原处'), before !== null && Math.abs(before - after) <= 2, { before, after });
    await page.keyboard.press('ArrowRight'); await settle(page);
    await expectShowing(page, name('再往后是原来那张'), 'a 2 / 7');
    check(name('对话还能滚动'), await scroller.evaluate((el) => el.scrollHeight > el.clientHeight));
    await page.context().close();
  };

  const live = async () => {
    const page = await open('plain');
    const send = (type, payload) => page.evaluate(([t, p]) => window.fixture.event(t, p), [type, payload]);
    await thumb(page, 5).click(); await layer(page).waitFor(); await settle(page);
    await expectShowing(page, '正在看最后一张', 'e 6 / 6');
    await send('message', { id: 'u-live', role: 'user', content: '再来一张' });
    await send('busy_changed', { busy: true, turn_id: 'turn-1' });
    await send('tool_start', { tool: 'file_read', tool_call_id: 'live-1', args: {} });
    await send('tool_end', { tool: 'file_read', tool_call_id: 'live-1', success: true, output: 'Image', message_id: 'live-result', attachments: [{ ...attachment('old'), type: 'image' }] });
    await settle(page);
    await expectShowing(page, '来了新图,当前这张不动', 'e 6 / 7');
    await page.keyboard.press('ArrowRight'); await settle(page);
    await expectShowing(page, '能翻到刚来的那张', 'old 7 / 7');
    await send('message', { id: 'a-live', role: 'assistant', content: '好了' });
    await send('busy_changed', { busy: false, turn_id: 'turn-1' });
    await send('done', { turn_id: 'turn-1' }); await settle(page);
    await expectShowing(page, '回合结束后还开着', 'old 7 / 7');
    await page.context().close();
  };

  const alone = async () => {
    const page = await open('single');
    await thumb(page, 0).click(); await layer(page).waitFor(); await settle(page);
    check('只有一张图时没有左右按钮', await button(page, '下一张图片').count() === 0);
    await expectShowing(page, '只有一张图时没有计数', 'a -');
    await shot(page, 'gallery-single');
    await page.context().close();
  };

  const loose = async () => {
    const page = await open('single');
    await page.evaluate((list) => window.fixture.loose(list), [attachment('a'), attachment('b'), attachment('c')]);
    await page.locator('#strip [data-desktop-attachment-id]').nth(1).click(); await layer(page).waitFor(); await settle(page);
    await expectShowing(page, '侧边聊天的附件在自己几张里翻', 'b 2 / 3');
    await page.keyboard.press('ArrowRight'); await settle(page);
    await expectShowing(page, '侧边聊天的附件翻到下一张', 'c 3 / 3');
    await page.keyboard.press('Escape'); await settle(page);
    await page.locator('[data-composer-image-preview="true"]').nth(0).click(); await layer(page).waitFor(); await settle(page);
    await expectShowing(page, '输入框里的图从被点的那张开始', 'a 1 / 3');
    await page.keyboard.press('ArrowRight'); await page.keyboard.press('ArrowRight'); await settle(page);
    await expectShowing(page, '输入框里的图能翻到最后', 'c 3 / 3');
    await button(page, '关闭预览').click(); await settle(page);
    check('输入框里的图能关掉', await layer(page).count() === 0);
    await page.context().close();
  };

  const shared = async () => {
    const page = await open('single');
    await page.evaluate(([tail, older]) => window.fixture.shared(tail, older), [
      [user('s1', '分享的图', 'b'), ...read('sc', 'c'), reply('s2', '好')], [user('s0', '更早', 'a')],
    ]);
    await page.getByText('分享的图').first().waitFor();
    await settle(page);
    await thumb(page, 1).click(); await layer(page).waitFor(); await settle(page);
    await expectShowing(page, '共享会话也能翻', 'c 2 / 2');
    await page.keyboard.press('ArrowLeft'); await settle(page);
    await expectShowing(page, '共享会话翻到上一张', 'b 1 / 2');
    await page.keyboard.press('ArrowLeft'); await settle(page);
    await expectShowing(page, '共享会话接着翻更早的记录', 'a 1 / 3');
    await page.context().close();
  };

  const calm = async () => {
    const page = await open('plain', { reducedMotion: 'reduce' });
    await thumb(page, 1).click(); await layer(page).waitFor(); await settle(page);
    await page.keyboard.press('ArrowRight');
    await page.waitForTimeout(60);
    await expectShowing(page, '减少动态效果时直接换', 'c 3 / 6');
    await page.context().close();
  };

  const results = await Promise.allSettled([buttonsAndKeys(), dragging(), older(false), older(true), live(), alone(), loose(), shared(), calm()]);
  for (const result of results) if (result.status === 'rejected') check('场景跑完', false, String(result.reason?.message || result.reason).slice(0, 400));
  check('页面没有脚本错误', errors.length === 0, errors);
} finally {
  await browser?.close();
  await server.close();
}
if (failures.length) {
  console.error(`${failures.length} 项没通过`);
  process.exit(1);
}
