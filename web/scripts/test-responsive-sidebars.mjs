import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer } from 'vite';

// 窗口变宽变窄时三块区域(左侧会话列表 / 对话 / 右侧详情面板)怎么让位:在真实浏览器里挂上整个
// App(顶栏、侧栏、ChatView、偏好持久化)走一遍。接口全是夹具,不连用户的 daemon,也不复用浏览器配置。
// 运行:node scripts/test-responsive-sidebars.mjs(加 --popup-resize-only 只跑悬浮侧栏那几段)
// (本机没有装 playwright 自带浏览器时用 ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE 指过去;
//  截图放在 ACE_RESPONSIVE_TEST_OUTPUT,不给就放系统临时目录)
//
// 右侧面板只有详情页签这一块,列表在页签里面(docs/web-chat/preview-new-tab.md),所以右侧最窄占多宽
// 看开着哪些页签:
//   没有页签 / 用户收起 / 详情被隐藏          右侧不在
//   只有不带列表的页签(新标签页、终端这类)   详情最窄 420
//   开着文件或变更页签,列表展开               详情 420 + 列表 280
//   同上,列表收起                             详情 420
// 窗口放不下时只有左侧会话列表让位:左栏收起的临界宽度 = 左栏 + 右侧最窄宽度 + 对话保底,收起后要
// 再宽 64px 才回来。右侧不自动收(触屏窄窗口除外,那时两边都是弹出层)。
//
// 下面这几个数故意另写一份,不从源码里引:脚本验的是页面量出来的宽度符合这套算法。
const LEFT_WIDTH = 270;        // 左侧会话列表的默认宽度
const TRANSCRIPT_MIN = 350;    // 对话正文的保底宽度
const TRANSCRIPT_GUTTER = 6;   // 对话栏右边的留白,也占实际宽度
const DETAILS_MIN = 420;       // 详情(页签内容)最窄
const DETAILS_DEFAULT = 640;   // 详情的默认宽度
const LIST_WIDTH = 280;        // 页签里的列表的默认宽度
const RESTORE_MARGIN = 64;     // 左栏被挤掉之后,要多出这么多才回来
const leftCollapseWidth = (rightMinimum) => LEFT_WIDTH + rightMinimum + TRANSCRIPT_MIN + TRANSCRIPT_GUTTER;
const SOURCE_TEXT = 'export const answer = 42;\n';
const EDITED_TEXT = 'export const edited = 123;\n';

const full = !process.argv.includes('--popup-resize-only');
const web = fileURLToPath(new URL('../', import.meta.url));
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const output = process.env.ACE_RESPONSIVE_TEST_OUTPUT || await fs.mkdtemp(path.join(os.tmpdir(), 'ace-responsive-sidebars-'));
await fs.mkdir(output, { recursive: true });
const server = await createServer({ root: web, configFile: path.join(web, 'vite.config.js'), logLevel: 'error',
  server: { host: '127.0.0.1', port: 0, open: false, hmr: false } });
const session = { id: 'resize-session', session_id: 'resize-session', title: 'Resize fixture',
  cwd: 'C:/fixture-with-a-long-workspace-directory-name', workspace_hash: 'fixture', active: true, updated_at: '2026-10-17T10:00:00Z' };
const messages = [
  { id: 'user-1', role: 'user', content: '请检查工作台缩放时的对话阅读体验。' },
  { id: 'assistant-1', role: 'assistant', content: '这里是用于验证布局的对话正文。窗口变窄时,对话应优先保留足够的阅读空间。\n\n打开 [source.js](source.js) 查看文件预览。\n\n' + '继续阅读这段内容,侧栏自动收起后,消息和输入框仍应完整可见。'.repeat(12) },
  { id: 'tool-1', role: 'tool', content: 'edited', metadata: {
    tool_summary: { verb: 'Edit', object: 'source.js', metrics: [['+', '999'], ['-', '123']] },
    tool_hunks: [{ old_start: 1, old_count: 1, new_start: 1, new_count: 1, lines: [] }],
  } },
  { id: 'user-2', role: 'user', content: '请继续检查文件变更和待办事项在窄窗口的显示。' },
];
let browser;
const errors = [];
try {
  await server.listen();
  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const page = await browser.newPage({ viewport: { width: 1920, height: 1080 } });
  page.setDefaultTimeout(30000);
  page.on('pageerror', e => { errors.push(e.message); console.error('[pageerror]', e.message); });
  await page.addInitScript(() => {
    window.__ACECODE_FRAMELESS_WINDOW__ = true;
    window.aceDesktop_startWindowDrag = () => {};
    class FixtureWebSocket extends EventTarget {
      static OPEN = 1; static CLOSED = 3;
      constructor() { super(); this.readyState = 1; setTimeout(() => { this.onopen?.({}); this.dispatchEvent(new Event('open')); }, 0); }
      send() {} close() { this.readyState = 3; }
    }
    window.WebSocket = FixtureWebSocket;
    if (!localStorage.getItem('responsive-fixture-seeded')) {
      localStorage.setItem('acecode.uiPrefs.v1', JSON.stringify({ view: 'single', sidebarCollapsed: false,
        sidePanelCollapsed: false, sidePanelListCollapsed: false, fontSize: 'medium' }));
      localStorage.setItem('responsive-fixture-seeded', 'true');
    }
    // 最后一段(触屏窄窗口)才打开:把 (pointer: coarse) 报成真,页面按触屏设备布局。
    if (localStorage.getItem('responsive-fixture-touch') === '1') {
      const original = window.matchMedia.bind(window);
      window.matchMedia = (query) => (String(query).includes('pointer: coarse')
        ? { matches: true, media: query, addEventListener() {}, removeEventListener() {}, addListener() {}, removeListener() {} }
        : original(query));
    }
  });
  await page.route('**/api/**', async route => {
    const { pathname, searchParams } = new URL(route.request().url());
    let data = {};
    if (pathname === '/api/health') data = { status: 'ok', version: '1.0.0', cwd: session.cwd };
    else if (pathname === '/api/config/ui-preferences') data = { theme: 'light', color_theme: 'blue', font_size: 'medium' };
    else if (pathname === '/api/workspaces') data = [{ hash: 'fixture', cwd: session.cwd, name: path.basename(session.cwd) }];
    else if (pathname.endsWith('/messages')) data = { messages, events: [], busy: false, title: session.title, cwd: session.cwd,
      todos: [{ id: 'step', content: 'Review the change', status: 'in_progress' }] };
    else if (pathname.endsWith('/sessions') || pathname.endsWith('/session-sidebar')) data = pathname === '/api/session-sidebar' ? []
      : searchParams.has('parent') ? [{ ...session, id: 'resize-child', session_id: 'resize-child', title: 'Child transcript', parent_session_id: searchParams.get('parent') }] : [session];
    else if (pathname.endsWith('/resume') || /^\/api\/sessions\/[^/]+$/.test(pathname)) {
      const id = pathname.match(/\/sessions\/([^/]+)/)?.[1] || session.id;
      data = { ...session, id, session_id: id };
    }
    else if (pathname.endsWith('/model')) data = { name: 'fixture', provider: 'openai', model: 'test' };
    else if (pathname.includes('models')) data = { models: [], profiles: [] };
    else if (pathname.includes('history')) data = { items: [], history: [] };
    else if (pathname.includes('commands')) data = { commands: [] };
    else if (pathname.includes('skills')) data = { skills: [] };
    else if (pathname.includes('experts')) data = { experts: [] };
    else if (pathname.includes('subagents')) data = { tasks: [] };
    else if (pathname.includes('loops') || pathname.includes('/pty') || pathname.includes('/themes')) data = [];
    else if (pathname === '/api/files') data = [{ name: 'source.js', path: 'source.js', kind: 'file' }];
    else if (pathname.includes('/files/content')) {
      await route.fulfill({ status: 200, contentType: 'text/plain', body: SOURCE_TEXT }); return;
    } else if (pathname.includes('/files/edit')) data = { text: SOURCE_TEXT, read_id: 'fixture-read' };
    await route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(data) });
  });
  const settle = async () => {
    await page.evaluate(() => new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r))));
    await page.waitForTimeout(300);
  };
  const geometry = () => page.evaluate(() => {
    const rect = selector => {
      const e = document.querySelector(selector); const r = e?.getBoundingClientRect();
      return { width: r?.width || 0, x: r?.x || 0, right: r?.right || 0, visible: !!e && r.width > 0 && r.height > 0 && getComputedStyle(e).visibility !== 'hidden' };
    };
    const right = rect('.ace-responsive-sidebar-right');
    return { left: rect('.ace-responsive-sidebar-left'), right,
      transcript: rect('[data-conversation-find-root]'), chat: rect('.ace-session-panel'),
      popup: document.querySelector('[data-sidebar-popup]')?.getAttribute('data-sidebar-popup') || null,
      overflow: document.documentElement.scrollWidth > innerWidth,
      // 外壳会把伸出去的部分裁掉,scrollWidth 看不出来:单独量右侧面板有没有超出窗口。
      rightFits: !right.visible || (right.x >= -0.5 && right.right <= innerWidth + 0.5) };
  });
  // 右侧开着哪些页签(按类型排序,带 * 的是当前页签)。右侧收起或详情被隐藏时页签栏不在,是空的。
  const tabs = () => page.evaluate(() => [...document.querySelectorAll('.ace-preview-details-tab')]
    .filter(e => e.getClientRects().length)
    .map(e => `${e.getAttribute('data-desktop-preview-tab-type')}${e.getAttribute('aria-selected') === 'true' ? '*' : ''}`)
    .sort());
  // 当前页签右边的列表;没有列表或列表收着时是 null。
  const list = () => page.evaluate(() => {
    const e = document.querySelector('.ace-preview-details-list:not([hidden])');
    if (!e?.getClientRects().length) return null;
    return { mode: e.querySelector('[data-list-mode]')?.getAttribute('data-list-mode') || '', width: Math.round(e.getBoundingClientRect().width) };
  });
  // 弹出层里一处点了不会触发任何动作的空白(侧栏顶上排着按钮,不能随手取个坐标)。
  const blankPointInside = selector => page.evaluate(selector => {
    const root = document.querySelector(selector);
    const r = root.getBoundingClientRect();
    const interactive = 'button, a, input, textarea, select, [role="button"], [role="menuitem"], [role="treeitem"], [tabindex], [draggable="true"]';
    for (let y = r.bottom - 12; y > r.top; y -= 16) for (let x = r.left + 12; x < r.right - 12; x += 16) {
      const e = document.elementFromPoint(x, y);
      if (!e || !root.contains(e)) continue;
      const hit = e.closest(interactive);
      if (!hit || hit === root || !root.contains(hit)) return { x, y };
    }
    return null;
  }, selector);
  const tab = type => page.locator(`.ace-preview-details-tab[data-desktop-preview-tab-type="${type}"]`);
  const closeTab = async type => { await tab(type).hover(); await tab(type).locator('.ace-preview-details-tab-close').click(); await settle(); };
  const prefs = () => page.evaluate(async () => {
    const { sessionWorkbench } = await import('/src/lib/sessionWorkbench.js');
    sessionWorkbench.flush();
    return { global: JSON.parse(localStorage.getItem('acecode.uiPrefs.v1')),
      panels: sessionWorkbench.get('session:resize-session', 'panels', {}),
      widths: localStorage.getItem('acecode.singleLayoutWidths.v1') };
  });
  // 偏好 + 页签:右侧显不显示现在还取决于开着哪些页签,「什么都没被改动」要把两样都比上。
  const snapshot = async () => ({ ...(await prefs()), tabs: await tabs() });
  const resize = async width => { await page.setViewportSize({ width, height: 1080 }); await settle(); return geometry(); };
  const left = page.locator('[data-sidebar-toggle="left"]');
  const right = page.locator('[data-sidebar-toggle="right"]');
  // 左栏在「右侧最窄占 rightMinimum」这一档的收起与回来。先回到宽窗口,清掉上一档留下的回弹余量。
  const checkLeftThreshold = async (label, rightMinimum) => {
    const edge = leftCollapseWidth(rightMinimum);
    await resize(1920);
    let at = await resize(edge);
    assert.equal(at.left.visible, true, `${label}: ${edge}px 还放得下左栏`);
    assert.equal(at.transcript.width, TRANSCRIPT_MIN, `${label}: 临界宽度下对话正文正好 ${TRANSCRIPT_MIN}px`);
    assert.equal(at.right.visible, rightMinimum > 0, `${label}: 右侧在不在`);
    if (rightMinimum) assert.equal(Math.round(at.right.width), rightMinimum, `${label}: 右侧压到最窄`);
    at = await resize(edge - 1);
    assert.equal(at.left.visible, false, `${label}: ${edge - 1}px 左栏让位`);
    assert.equal(at.right.visible, rightMinimum > 0, `${label}: 右侧不跟着收`);
    assert.equal(at.popup, null, `${label}: 不弹出层`);
    assert.equal(at.rightFits, true, `${label}: 右侧不超出窗口`);
    at = await resize(edge + RESTORE_MARGIN - 1);
    assert.equal(at.left.visible, false, `${label}: 差 1px 不到回来的余量`);
    at = await resize(edge + RESTORE_MARGIN);
    assert.equal(at.left.visible, true, `${label}: 多出 ${RESTORE_MARGIN}px 左栏回来`);
    await resize(1920);
  };
  await page.goto(`http://127.0.0.1:${server.httpServer.address().port}/`, { waitUntil: 'commit' });
  await page.locator('.ace-sidebar-session-title-button').filter({ hasText: 'Resize fixture' }).first().click();
  await page.locator('[data-conversation-find-root]').waitFor();
  await settle();
  const transcript = page.locator('[data-conversation-find-root]');
  const summaryToggle = page.locator('[data-sidebar-toggle="summary"]');
  const summaryPanel = page.locator('.ace-responsive-sidebar-summary');
  const checkSummary = async (open, floating = false) => {
    await summaryPanel.waitFor({ state: open ? 'visible' : 'hidden' });
    assert.equal(await summaryToggle.getAttribute('aria-pressed'), String(open));
    assert.equal(await summaryPanel.getAttribute('data-sidebar-popup'), floating ? 'summary' : null);
  };
  const reloadSession = async () => {
    await page.evaluate(() => history.replaceState(null, '', '/?open=resize-session&workspace=fixture'));
    await page.reload({ waitUntil: 'commit' });
    await transcript.waitFor();
    await settle();
  };

  // ── 摘要面板:默认关着,记住上一次的选择 ──────────────────────────────
  await checkSummary(false); // 夹具一开始是没有摘要偏好的旧记录。
  for (const width of [1920, 600]) {
    await resize(width);
    await summaryToggle.click();
    await checkSummary(true, width === 600);
    await reloadSession();
    await checkSummary(true, width === 600);
    await summaryPanel.getByRole('button', { name: '收起摘要面板' }).click();
    await reloadSession();
    await checkSummary(false);
  }
  await summaryToggle.click();
  await resize(1920);
  await checkSummary(true);
  await resize(600);
  await checkSummary(true, true);
  await left.click();
  await page.locator('[data-sidebar-popup="left"]').waitFor();
  await left.click();
  await checkSummary(true, true);
  await page.keyboard.press('Escape');
  await checkSummary(false);
  await resize(1920);
  await reloadSession();
  await checkSummary(false);
  console.log('[pass] summary defaults closed and restores the last choice in both docked and popup layouts');

  // ── 没有页签就没有右侧 ──────────────────────────────────────────────
  // 触发场景:会话一个页签都没开,「右侧面板」的偏好是展开的。
  // 期望行为:右侧什么都不显示(列表在页签里面,没有页签就没有东西可列),左栏按「右侧不在」判定;
  //           点顶栏的右侧面板按钮开出一个空白的新标签页,它没有列表,只占详情的宽度。
  // 回归表现:右侧留着一栏空列表;或者只开了一个新标签页就多占 280px,左栏提前被挤掉。
  let g = await geometry();
  assert.deepEqual(await tabs(), []);
  assert.equal(g.right.visible, false);
  assert.equal(g.left.visible, true);
  if (full) await checkLeftThreshold('没有页签', 0);
  await right.click(); await settle();
  assert.deepEqual(await tabs(), ['new-tab*']);
  assert.equal(await list(), null);
  g = await geometry();
  assert.equal(g.right.visible, true);
  assert.equal(Math.round(g.right.width), DETAILS_DEFAULT);
  if (full) {
    await checkLeftThreshold('只有不带列表的页签', DETAILS_MIN);
    console.log('[pass] no tabs means no right panel; a tab without a list only reserves the details width');

    // ── 窄对话栏:顶栏和变更浮条保持单行,按钮都够得着 ───────────────────
    const dock = page.locator('.ace-change-glass-dock');
    await dock.locator('.ace-change-glass-action').waitFor();
    const topbar = page.locator('.ace-topbar');
    const topbarHeight = await topbar.evaluate(e => e.offsetHeight);
    // 右侧开着一个页签(最窄 420),窗口 620:对话栏只剩不到 200px。
    g = await resize(620);
    assert.equal(g.rightFits, true);
    assert.equal(Math.round(g.right.width), DETAILS_MIN);
    assert.ok(g.transcript.width < 200, JSON.stringify(g));
    assert.equal(await topbar.evaluate(e => e.offsetHeight), topbarHeight);
    assert.equal(await dock.locator('.ace-change-add').isVisible(), false);
    assert.equal(await dock.locator('.ace-change-glass-steps').isVisible(), false);
    const summary = await dock.locator('.ace-change-glass-summary').boundingBox();
    const review = await dock.locator('.ace-change-glass-action').boundingBox();
    const close = await dock.locator('.ace-change-glass-close').boundingBox();
    assert.ok(summary.x + summary.width <= review.x && review.x + review.width <= close.x);
    const body = page.getByText(messages.at(-1).content, { exact: true }).first();
    assert.ok(await body.evaluate(e => {
      const range = document.createRange();
      range.selectNodeContents(e);
      return new Set([...range.getClientRects()].map(rect => rect.top)).size > 1;
    }));
    await page.evaluate(() => document.documentElement.dataset.theme = 'dark');
    await page.screenshot({ path: path.join(output, '620-narrow-chat.png') });
    // 窗口没变宽,收起右侧后对话栏拿回那块空间,浮条恢复完整。
    await right.click(); await settle();
    assert.equal(await dock.locator('.ace-change-add').isVisible(), true);
    // 窗口缩到桌面版的最小宽度 480:顶栏里的工作区名截断成一行,顶栏不变高。
    await resize(480);
    const badge = page.locator('.ace-topbar .ace-session-workspace');
    assert.ok(await badge.evaluate(e => e.scrollWidth > e.clientWidth && getComputedStyle(e).whiteSpace === 'nowrap'));
    assert.equal(await topbar.evaluate(e => e.offsetHeight), topbarHeight);
    await page.screenshot({ path: path.join(output, '480-narrow-window.png') });
    await resize(1920);
    // 有页签时右侧面板按钮只展开,不再多开一个页签。
    await right.click(); await settle();
    assert.deepEqual(await tabs(), ['new-tab*']);
    // 变更浮条的「查看」:开出变更页签,变更列表在页签右边,是展开的。
    await dock.locator('.ace-change-glass-main').click(); await settle();
    assert.deepEqual(await tabs(), ['new-tab', 'session-changes*']);
    assert.deepEqual(await list(), { mode: 'changes', width: LIST_WIDTH });
    assert.equal(Math.round((await geometry()).right.width), DETAILS_DEFAULT + LIST_WIDTH);
    await dock.locator('.ace-change-glass-close').click();
    await dock.locator('[role="status"] .ace-change-glass-steps').waitFor();
    await page.evaluate(() => document.documentElement.dataset.theme = 'light');
    console.log('[pass] narrow session chrome stays single-line and actions remain reachable while messages wrap');

    // ── 列表那一栏什么时候占宽度 ──────────────────────────────────────
    // 触发场景:开着一个带列表的页签(变更),再切到不带列表的页签、收起列表、关掉带列表的页签。
    // 期望行为:只要开着带列表的页签,列表的 280px 就按「收起列表」偏好算进右侧,不跟着当前页签变
    //           (切页签时对话区不抖);收起列表或关掉那个页签,这 280px 才让回来。
    // 回归表现:切到新标签页时右侧缩 280px、对话区跟着跳;或者收起列表后左栏仍按带列表的宽度被挤掉。
    await checkLeftThreshold('带列表的页签,列表展开', DETAILS_MIN + LIST_WIDTH);
    const withList = await geometry();
    await tab('new-tab').click(); await settle();
    assert.deepEqual(await tabs(), ['new-tab*', 'session-changes']);
    assert.equal(await list(), null);
    g = await geometry();
    assert.equal(g.right.width, withList.right.width);
    assert.equal(g.transcript.width, withList.transcript.width);
    await checkLeftThreshold('当前页签不带列表,但开着带列表的页签', DETAILS_MIN + LIST_WIDTH);
    await tab('session-changes').click(); await settle();
    await page.locator('.ace-preview-details-actions .ace-list-panel-toggle').click(); await settle();
    assert.equal(await list(), null);
    assert.equal((await prefs()).panels.sidePanelListCollapsed, true);
    assert.equal(Math.round((await geometry()).right.width), DETAILS_DEFAULT);
    await checkLeftThreshold('带列表的页签,列表收起', DETAILS_MIN);
    await page.locator('.ace-preview-details-actions .ace-list-panel-toggle').click(); await settle();
    assert.deepEqual(await list(), { mode: 'changes', width: LIST_WIDTH });
    assert.equal((await prefs()).panels.sidePanelListCollapsed, false);
    await closeTab('session-changes');
    assert.deepEqual(await tabs(), ['new-tab*']);
    assert.equal(Math.round((await geometry()).right.width), DETAILS_DEFAULT);
    console.log('[pass] the list column reserves width only while a tab that has a list is open, and never follows the active tab');

    // ── 只有左栏让位;右侧只听用户的 ───────────────────────────────────
    const initial = await snapshot();
    assert.equal((await geometry()).left.visible, true);
    assert.equal((await geometry()).right.visible, true);
    await page.screenshot({ path: path.join(output, '1920-wide.png') });
    await right.click(); await settle();
    await checkLeftThreshold('右侧被用户收起', 0);
    g = await resize(600);
    assert.equal(g.left.visible, false); assert.equal(g.right.visible, false);
    const beforePopup = await geometry();
    await left.click(); await settle(); g = await geometry();
    assert.equal(g.popup, 'left'); assert.equal(g.transcript.width, beforePopup.transcript.width);
    const blank = await blankPointInside('[data-sidebar-popup="left"]');
    assert.ok(blank, '左侧弹出层里找不到空白处');
    await page.mouse.click(blank.x, blank.y); await settle();
    assert.equal((await geometry()).popup, 'left');
    await transcript.click({ position: { x: 450, y: 180 } });
    await settle(); assert.equal((await geometry()).popup, null);
    await left.click(); await settle(); await page.keyboard.press('Escape'); await settle();
    assert.equal((await geometry()).popup, null); assert.equal(await left.evaluate(e => e === document.activeElement), true);
    await left.click(); await settle(); await right.click(); await settle(); g = await geometry();
    assert.equal(g.popup, null); assert.equal(g.right.visible, true); assert.equal(g.left.visible, false);
    assert.equal(g.rightFits, true);
    assert.deepEqual(await snapshot(), initial);
    g = await resize(480); assert.equal(g.right.visible, true); assert.equal(g.popup, null); assert.equal(g.rightFits, true);
    await page.screenshot({ path: path.join(output, '480-right-manual.png') });
    g = await resize(1920); assert.equal(g.left.visible, true); assert.equal(g.right.visible, true);
    console.log('[pass] only left collapses at 350px; right stays docked and narrow-window toggles persist without a popup');

    for (const leftClosed of [false, true]) for (const rightClosed of [false, true]) {
      g = await geometry(); if (g.left.visible === leftClosed) await left.click(); if (g.right.visible === rightClosed) await right.click(); await settle();
      const saved = await snapshot();
      assert.deepEqual(saved.tabs, rightClosed ? [] : ['new-tab*']);
      await resize(600); await left.click(); await settle();
      g = await geometry();
      assert.equal(g.popup, 'left');
      assert.equal(g.right.visible, !rightClosed);
      assert.equal(g.rightFits, true);
      await resize(1920); g = await geometry();
      assert.equal(g.left.visible, !leftClosed); assert.equal(g.right.visible, !rightClosed);
      assert.deepEqual(await snapshot(), saved);
      await resize(600);
      await reloadSession();
      assert.equal((await geometry()).right.visible, !rightClosed);
      await resize(1920); g = await geometry();
      assert.equal(g.left.visible, !leftClosed); assert.equal(g.right.visible, !rightClosed);
      // 页签跟着会话存下来:重新加载后右侧还是那些页签。
      assert.deepEqual(await snapshot(), saved);
    }
    console.log('[pass] all four manual states survive left popup, resize and reload');

    // ── 文件页签(带文件树)停靠着缩放 ─────────────────────────────────
    await left.click(); await right.click(); await settle();
    assert.deepEqual(await tabs(), ['new-tab*']);
    await page.evaluate(() => { window.__ACECODE_DESKTOP_SHELL__ = true; });
    // 对话里的文件链接落到「文件」页签,文件树在页签右边。
    await transcript.getByText('source.js', { exact: true }).first().click();
    const editor = page.locator('.ace-file-text-editor');
    await editor.waitFor(); await settle();
    assert.deepEqual(await tabs(), ['file*', 'new-tab']);
    assert.deepEqual(await list(), { mode: 'files', width: LIST_WIDTH });
    await editor.fill(EDITED_TEXT);
    await editor.evaluate(e => { window.responsiveSavedEditor = e; });
    const beforePreviewResize = await snapshot();
    g = await resize(1300);
    assert.equal(g.left.visible, false); assert.equal(g.right.visible, true); assert.ok(g.transcript.width >= TRANSCRIPT_MIN);
    for (const width of [1100, 800, 480, 1300]) {
      g = await resize(width);
      assert.equal(g.left.visible, false); assert.equal(g.right.visible, true); assert.equal(g.popup, null);
      // 窗口比「详情 420 + 列表 280」还窄时右侧会伸出窗口(现状:两块都不再往下压),
      // 那种宽度下这里只看编辑器没有被重建、草稿还在。
      if (width >= DETAILS_MIN + LIST_WIDTH) assert.equal(g.rightFits, true, `${width}px`);
      assert.equal(await editor.evaluate(e => e === window.responsiveSavedEditor), true);
      assert.equal(await editor.inputValue(), EDITED_TEXT);
    }
    assert.deepEqual(await snapshot(), beforePreviewResize);
    await page.screenshot({ path: path.join(output, '1300-preview-docked.png') });
    await resize(800); await right.click(); await settle();
    const unsavedDialog = page.getByRole('dialog');
    await unsavedDialog.getByRole('button', { name: '取消', exact: true }).click(); await settle();
    assert.equal((await geometry()).right.visible, true);
    assert.equal(await editor.inputValue(), EDITED_TEXT);
    await editor.fill(SOURCE_TEXT); await settle();
    await right.click(); await settle();
    assert.equal((await geometry()).right.visible, false);
    assert.equal((await geometry()).left.visible, true);
    await right.click(); await settle();
    assert.equal((await geometry()).right.visible, true); assert.equal((await geometry()).left.visible, false);
    assert.equal((await geometry()).popup, null); assert.equal(await editor.inputValue(), SOURCE_TEXT);
    assert.deepEqual(await snapshot(), beforePreviewResize);
    console.log('[pass] right details remain docked during resize; manual close releases space for left; editor and draft survive');

    await left.click(); await settle();
    await page.getByRole('button', { name: 'ACECode 快捷菜单', exact: true }).click();
    const menu = page.locator('[data-shortcut-menu="true"]'); await menu.waitFor();
    await menu.dispatchEvent('pointerdown', { bubbles: true, pointerId: 1 });
    assert.equal((await geometry()).popup, 'left');
    await page.keyboard.press('Escape'); await settle(); assert.equal((await geometry()).popup, 'left');
    await page.keyboard.press('Escape'); await settle(); assert.equal((await geometry()).popup, null);
    console.log('[pass] portal menu and nested Escape preserve the left popup');

    for (const theme of ['light', 'dark']) {
      await page.evaluate(theme => document.documentElement.dataset.theme = theme, theme);
      for (const width of [1920, 1100, 800]) {
        g = await resize(width); assert.equal(g.right.visible, true); assert.equal(g.popup, null);
        assert.equal(g.overflow, false, JSON.stringify(g));
        assert.equal(g.rightFits, true, JSON.stringify(g));
        await page.screenshot({ path: path.join(output, `${theme}-${width}.png`) });
      }
    }
    await page.evaluate(() => document.documentElement.dataset.theme = 'light');
    await resize(1920);
    await page.getByRole('button', { name: '最大化预览面板', exact: true }).click(); await settle();
    assert.equal((await geometry()).transcript.visible, false);
    await resize(1200); assert.equal(await editor.isVisible(), true);
    await page.getByRole('button', { name: '还原预览面板', exact: true }).click(); await settle();
    assert.equal((await geometry()).transcript.visible, true);
    console.log('[pass] explicit maximization is unchanged');

    // ── 隐藏详情面板 ──────────────────────────────────────────────────
    // 触发场景:右侧开着页签,点详情面板上的「隐藏详情面板」,再点顶栏的右侧面板按钮。
    // 期望行为:右侧只有详情这一块,隐藏它就是整个右侧不在,宽度全部让出来;按钮把它原样放回来
    //           (页签、当前页签、列表都不变),不多开页签。
    // 回归表现:隐藏之后右侧还留着一栏;或者按钮点了没反应、点出一个多余的空白页签。
    await resize(1920);
    const beforeHide = await snapshot();
    await page.getByRole('button', { name: '隐藏详情面板', exact: true }).click(); await settle();
    g = await geometry();
    assert.equal(g.right.visible, false); assert.equal(g.left.visible, true);
    assert.equal(Math.round(g.transcript.width), 1920 - LEFT_WIDTH - TRANSCRIPT_GUTTER);
    await checkLeftThreshold('详情被隐藏', 0);
    await right.click(); await settle();
    g = await geometry();
    assert.equal(g.right.visible, true); assert.equal(g.left.visible, true);
    assert.deepEqual(await list(), { mode: 'files', width: LIST_WIDTH });
    assert.deepEqual(await snapshot(), beforeHide);
    await editor.waitFor();
    assert.equal(await editor.inputValue(), SOURCE_TEXT);
    console.log('[pass] hiding the details hides the whole right side, and the toolbar button brings it back unchanged');

    await closeTab('file');
    assert.deepEqual(await tabs(), ['new-tab*']);
    const originalOwnerPrefs = await prefs();
    await resize(600); await left.click(); await settle();
    await page.evaluate(() => window.aceDesktop_focusSessionFromBridge('resize-other', 'fixture'));
    await settle(); assert.equal((await geometry()).popup, null);
    assert.deepEqual(await prefs(), originalOwnerPrefs);
    await page.evaluate(() => window.aceDesktop_focusSessionFromBridge('resize-session', 'fixture'));
    await settle(); assert.equal((await geometry()).popup, null);
    assert.equal((await geometry()).right.visible, true);
    assert.deepEqual(await tabs(), ['new-tab*']);
    console.log('[pass] workbench changes clear only temporary popup state');
  }

  // ── 悬浮的左栏:拖动 / 键盘调宽度 ─────────────────────────────────────
  // 走真实的弹出层边缘;悬浮宽度的偏好绝不能影响「能不能停靠」用的几何。
  // 两种运行方式进到这里时右侧都只开着一个新标签页(不带列表,600px 的窗口放得下)。
  assert.deepEqual(await tabs(), ['new-tab*']);
  g = await resize(600);
  assert.equal(g.right.visible, true); assert.equal(g.rightFits, true);
  const resizeBase = await prefs();
  const withoutPopupWidths = value => {
    const widths = JSON.parse(value.widths);
    delete widths.sidebarPopup; delete widths.rightPanelPopup;
    return { ...value, widths };
  };
  const dragPopup = async (side, delta) => {
    const before = await geometry();
    const handle = page.locator(`[data-popup-resize="${side}"]`);
    const box = await handle.boundingBox();
    const x = box.x + box.width / 2, y = box.y + 160;
    await page.mouse.move(x, y); await page.mouse.down();
    await page.mouse.move(x + delta, y, { steps: 8 }); await settle();
    const during = await geometry();
    assert.equal(during.popup, side);
    assert.equal(during.transcript.width, before.transcript.width);
    await page.mouse.up(); await settle();
    assert.equal(await page.evaluate(() => document.body.classList.contains('ace-resizing')), false);
    return geometry();
  };
  await left.click(); await settle();
  const initialLeftWidth = (await geometry()).left.width;
  g = await dragPopup('left', 170); assert.equal(g.left.width, initialLeftWidth + 170);
  await left.click(); await left.click(); await settle();
  assert.equal((await geometry()).left.width, initialLeftWidth + 170);
  g = await dragPopup('left', -700); assert.equal(g.left.width, 160); assert.equal(g.popup, 'left');
  await page.locator('[data-popup-resize="left"]').focus(); await page.keyboard.press('ArrowRight'); await settle();
  assert.equal((await geometry()).left.width, 172);
  await dragPopup('left', 400);
  const wideLeftPrefs = await prefs();
  g = await resize(480); assert.equal(g.left.width, 456);
  assert.deepEqual(await prefs(), wideLeftPrefs);
  g = await dragPopup('left', -20); assert.equal(g.left.width, 436, 'drag starts at the rendered, clamped edge');
  g = await resize(600); assert.equal(g.left.width, 436);
  await page.screenshot({ path: path.join(output, 'left-popup-resized.png') });
  await left.click(); await settle();
  console.log('[pass] left popup supports drag/keyboard, remains floating even at 160px, and starts clamped drags without jumping');

  // 取消一次已捕获的左栏拖动,不能漏掉缩放监听,也不能改动偏好。
  await left.click(); await settle();
  let handle = page.locator('[data-popup-resize="left"]');
  let box = await handle.boundingBox();
  await page.mouse.move(box.x + 4, box.y + 160); await page.mouse.down();
  await page.keyboard.press('Escape'); await settle();
  assert.equal((await geometry()).popup, null);
  assert.equal(await page.evaluate(() => document.body.classList.contains('ace-resizing')), false);
  const afterClose = await prefs(); await page.mouse.move(box.x + 80, box.y + 160); await page.mouse.up(); await settle();
  assert.deepEqual(await prefs(), afterClose);
  await left.click(); await settle();
  handle = page.locator('[data-popup-resize="left"]'); box = await handle.boundingBox();
  await handle.evaluate(e => e.addEventListener('pointerdown', event => { window.popupDragPointer = event.pointerId; }, { once: true }));
  await page.mouse.move(box.x + 4, box.y + 160); await page.mouse.down();
  await handle.dispatchEvent('pointercancel', { bubbles: true, pointerId: await page.evaluate(() => window.popupDragPointer) });
  assert.equal(await page.evaluate(() => document.body.classList.contains('ace-resizing')), false);
  const afterCancel = await prefs(); await page.mouse.move(box.x + 80, box.y + 160); await page.mouse.up(); await settle();
  assert.deepEqual(await prefs(), afterCancel); assert.equal((await geometry()).popup, 'left');
  console.log('[pass] Escape and pointercancel release left-popup capture and listeners');

  const savedPopupPrefs = await prefs();
  await reloadSession();
  assert.equal((await geometry()).right.visible, true);
  await left.click(); await settle(); assert.equal((await geometry()).left.width, 436);
  assert.deepEqual(await prefs(), savedPopupPrefs);
  g = await resize(1920); assert.equal(g.popup, null); assert.equal(g.left.width, LEFT_WIDTH); assert.equal(g.right.visible, true);
  assert.deepEqual(withoutPopupWidths(await prefs()), withoutPopupWidths(resizeBase));
  assert.deepEqual(await tabs(), ['new-tab*']);
  console.log('[pass] left popup width persists without changing docked widths or either manual open/closed preference');

  // ── 触屏窄窗口:右侧是弹出层 ─────────────────────────────────────────
  // 触发场景:触屏设备、窗口 560px(两边都改成弹出层)。点对话里的文件链接,在弹出层里开合列表,
  //           点「隐藏详情面板」,再点顶栏的右侧面板按钮。
  // 期望行为:文件链接把右侧弹出来,落在「文件」页签;弹出层窄,列表先收着,在里面开合只管这一次;
  //           隐藏详情就是收掉弹出层;按钮再把它弹出来,页签原样。弹出层始终不超出窗口。
  // 回归表现:隐藏详情之后顶栏按钮点了没反应,弹出层再也打不开。
  await page.evaluate(() => localStorage.setItem('responsive-fixture-touch', '1'));
  await page.setViewportSize({ width: 560, height: 1080 });
  await reloadSession();
  const touchState = async () => {
    const at = await geometry();
    return { popup: at.popup, right: at.right.visible, left: at.left.visible, fits: at.rightFits && !at.overflow,
      tabs: await tabs(), list: await list() };
  };
  const touchClosed = { popup: null, right: false, left: false, fits: true, tabs: [], list: null };
  const touchOpened = { popup: 'right', right: true, left: false, fits: true, tabs: ['file*', 'new-tab'], list: null };
  assert.deepEqual(await touchState(), touchClosed);
  await transcript.getByText('source.js', { exact: true }).first().click(); await settle();
  assert.deepEqual(await touchState(), touchOpened);
  await page.locator('.ace-preview-details-actions .ace-list-panel-toggle').click(); await settle();
  assert.deepEqual(await touchState(), { ...touchOpened, list: { mode: 'files', width: LIST_WIDTH } });
  await page.locator('.ace-preview-details-actions .ace-list-panel-toggle').click(); await settle();
  assert.deepEqual(await touchState(), touchOpened);
  await page.getByRole('button', { name: '隐藏详情面板', exact: true }).click(); await settle();
  assert.deepEqual(await touchState(), touchClosed);
  await right.click(); await settle();
  assert.deepEqual(await touchState(), touchOpened);
  await right.click(); await settle();
  assert.deepEqual(await touchState(), touchClosed);
  console.log('[pass] on a narrow touch window the right side is a popup: file links open it, hiding the details closes it, the toolbar button reopens it');

  assert.deepEqual(errors, []);
  console.log(JSON.stringify({ output, status: 'passed' }));
} catch (error) {
  if (browser) {
    const page = browser.contexts()[0]?.pages()[0];
    if (page) { await page.screenshot({ path: path.join(output, 'failure.png') });
      await fs.writeFile(path.join(output, 'failure.html'), await page.content()); }
  }
  console.error('Artifacts:', output); throw error;
} finally { await browser?.close(); server.httpServer?.closeAllConnections(); await server.close(); }
