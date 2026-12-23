import assert from 'node:assert/strict';
import fs from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer } from 'vite';

// 详情面板拉出成独立窗口:在真实浏览器里开两个页面(主窗口 + 面板窗口)走一遍。
// 接口全是夹具,不连用户的 daemon,也不复用浏览器配置。两个页面在同一个浏览器上下文里,
// 同源广播通道是真的。运行:node scripts/test-panel-window.mjs
// (本机没有装 playwright 自带浏览器时用 ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE 指过去)
const web = fileURLToPath(new URL('../', import.meta.url));
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const server = await createServer({ root: web, configFile: path.join(web, 'vite.config.js'), logLevel: 'error',
  server: { host: '127.0.0.1', port: 0, open: false, hmr: false } });
const session = { id: 'panel-session', session_id: 'panel-session', title: 'Panel fixture',
  cwd: 'C:/fixture', workspace_hash: 'fixture', active: true, updated_at: '2026-12-04T10:00:00Z' };
const other = { id: 'other-session', session_id: 'other-session', title: 'Other fixture',
  cwd: 'C:/fixture', workspace_hash: 'fixture', active: true, updated_at: '2026-12-04T09:00:00Z' };
const messages = [
  { id: 'user-1', role: 'user', content: '面板窗口测试' },
  { id: 'assistant-1', role: 'assistant', content: '[target.js](src/target.js)\n\n[other.js](other.js)' },
];
// 文件详情里的 Word 和 Excel:Word 是带段落编号书签的最小文件(后台给预览的就是这种副本)。
const wordFile = await (async () => {
  // jszip 是 docx-preview 的依赖,从它那里找。
  const JSZip = createRequire(createRequire(import.meta.url).resolve('docx-preview'))('jszip');
  const zip = new JSZip();
  const xml = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>';
  const type = 'application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml';
  zip.file('[Content_Types].xml', `${xml}<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Override PartName="/word/document.xml" ContentType="${type}"/></Types>`);
  zip.file('_rels/.rels', `${xml}<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="r1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/></Relationships>`);
  const paragraphs = ['第一段', '第二段的内容'].map((text, index) => `<w:p><w:bookmarkStart w:id="${index + 1}" w:name="_ace_p${index + 1}"/><w:bookmarkEnd w:id="${index + 1}"/><w:r><w:t>${text}</w:t></w:r></w:p>`);
  zip.file('word/document.xml', `${xml}<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body>${paragraphs.join('')}<w:sectPr><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1440" w:right="1440" w:bottom="1440" w:left="1440"/></w:sectPr></w:body></w:document>`);
  return zip.generateAsync({ type: 'nodebuffer' });
})();
const documents = { 'report.docx': wordFile, 'book.xlsx': fs.readFileSync(path.join(web, '../tests/fixtures/documents/features.xlsx')) };
const errors = [];
const requests = new Map();
// 假的桌面壳内嵌浏览器(最后一段才打开):两个页面都调它,它按「调用来自哪个窗口」管原生
// 视图挂在哪,规则与 src/apps/desktop/agent_browser_surface_window.hpp 相同。
const native = { owner: 'main', pages: new Map(), layouts: [] };
let browser;
try {
  await server.listen();
  const origin = `http://127.0.0.1:${server.httpServer.address().port}`;
  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const context = await browser.newContext({ viewport: { width: 1600, height: 900 } });
  context.setDefaultTimeout(15000);
  context.on('page', (opened) => opened.on('pageerror', (e) => errors.push(e.message)));
  const nativeState = (page) => ({ ok: true, supported: true, ready: true, content_state: 'live', ...page });
  const runNative = (from, name, args) => {
    const pageId = typeof args[0] === 'string' ? args[0] : String(args[0]?.page_id || '');
    if (name === 'aceDesktop_agentBrowserListPages') return { ok: true, pages: [...native.pages.values()].map(nativeState) };
    if (name === 'aceDesktop_agentBrowserGetState') return nativeState(native.pages.get(pageId) || { page_id: pageId });
    if (name === 'aceDesktop_agentBrowserSetLayout') {
      const layout = args[0] || {};
      native.layouts.push({ from, page: layout.page_id, visible: layout.visible === true });
      if (from !== native.owner && layout.visible === true) native.owner = from;
      return { ok: true, layout_revision: layout.layout_revision || 0, occlusion_rect_count: (layout.occlusion_rects || []).length };
    }
    if (name === 'aceDesktop_agentBrowserGetCookieMode') return { ok: true, mode: 'shared' };
    if (name === 'aceDesktop_agentBrowserAnnotationCommand') return { ok: false, error: 'fixture' };
    return { ok: true, page_id: pageId };
  };
  // 主窗口:桌面壳直接绑的函数;面板窗口:带回复的消息通道(lib/panelAgentBrowserBridge.js 的 macOS 那条)。
  await context.exposeBinding('__aceFakeNative', (_source, from, name, args) => JSON.stringify(runNative(from, name, args)));
  await context.exposeBinding('__aceFakePanelChannel', (_source, raw) => {
    const call = JSON.parse(raw);
    return JSON.stringify({ type: 'acecode:panel-agent-browser:reply:v1', id: call.id, result: runNative('panel', call.name, call.args) });
  });
  await context.addInitScript(() => {
    let enabled = false;
    try { enabled = localStorage.getItem('ace.test.nativeBrowser') === '1'; } catch { /* 空白文档 */ }
    if (!enabled) return;
    window.__ACECODE_OS__ = 'macos';
    // 只为让 hasNativeAgentBrowser 认出内嵌浏览器,不打开桌面壳的整套界面。
    window.__ACECODE_PANEL_AGENT_BROWSER__ = true;
    if (new URLSearchParams(location.search).has('ace_panel') || sessionStorage.getItem('ace.panelWindow')) {
      window.webkit = { messageHandlers: { acecodePanelAgentBrowser: { postMessage: (raw) => window.__aceFakePanelChannel(raw) } } };
      return;
    }
    for (const name of ['GetState', 'CreatePage', 'ListPages', 'SelectPage', 'ClosePage', 'SetLayout', 'Navigate',
      'SetShared', 'GetConsoleLogs', 'GoBack', 'GoForward', 'Reload', 'Focus', 'ToggleElementSelection',
      'ToggleDevTools', 'Hide', 'GetCookieMode', 'SetCookieMode', 'ClearBrowsingData', 'AnnotationCommand',
      'AnnotationScreenshot']) {
      window[`aceDesktop_agentBrowser${name}`] = (...args) => window.__aceFakeNative('main', `aceDesktop_agentBrowser${name}`, args);
    }
  });
  // 假的桌面壳「面板窗口没有系统标题栏」(最后一段才打开):注入标记,把页面发给桌面壳的
  // 窗口命令记下来。
  await context.addInitScript(() => {
    let enabled = false;
    let panel = false;
    try {
      enabled = localStorage.getItem('ace.test.panelChrome') === '1';
      panel = new URLSearchParams(location.search).has('ace_panel') || !!sessionStorage.getItem('ace.panelWindow');
    } catch { /* 空白文档 */ }
    if (!enabled || !panel) return;
    window.__ACECODE_PANEL_WINDOW_CHROME__ = 'windows';
    window.__acePanelNative = [];
    window.chrome = { ...(window.chrome || {}), webview: { postMessage: (message) => window.__acePanelNative.push(message) } };
  });
  await context.addInitScript(() => {
    class FixtureWebSocket extends EventTarget {
      static OPEN = 1; static CLOSED = 3;
      constructor() { super(); this.readyState = 1; setTimeout(() => { this.onopen?.({}); this.dispatchEvent(new Event('open')); }, 0); }
      send() {} close() { this.readyState = 3; }
    }
    window.WebSocket = FixtureWebSocket;
    // 新窗口最初的空白文档读不了 localStorage。
    try {
      if (!localStorage.getItem('acecode.uiPrefs.v1')) {
        localStorage.setItem('acecode.uiPrefs.v1', JSON.stringify({ view: 'single', sidebarCollapsed: false,
          sidePanelCollapsed: false, sidePanelListCollapsed: false, fontSize: 'medium' }));
      }
    } catch { /* 等真正的页面加载 */ }
  });
  await context.route('**/api/**', async (route) => {
    const request = route.request();
    const { pathname, searchParams } = new URL(request.url());
    const from = new URL(request.frame().page().url()).searchParams.has('ace_panel')
      || await request.frame().page().evaluate(() => !!window.__ACECODE_PANEL_WINDOW__).catch(() => false)
      ? 'panel' : 'main';
    if (!requests.has(from)) requests.set(from, new Set());
    requests.get(from).add(`${request.method()} ${pathname}`);
    const which = pathname.includes(other.id) ? other : session;
    let data = {};
    if (pathname === '/api/health') data = { status: 'ok', version: '1.0.0', cwd: session.cwd };
    else if (pathname.includes('onboarding')) data = { dismissed: true };
    else if (pathname === '/api/config/ui-preferences') data = { theme: 'light', color_theme: 'blue', font_size: 'medium' };
    else if (pathname === '/api/workspaces') data = [{ hash: 'fixture', cwd: session.cwd, name: 'Panel project' }];
    else if (pathname.endsWith('/messages')) data = { messages, events: [], busy: false, title: which.title, cwd: which.cwd };
    else if (pathname.endsWith('/sessions') || pathname.endsWith('/session-sidebar')) data = pathname === '/api/session-sidebar' ? [] : [session, other];
    else if (pathname.endsWith('/resume') || /^\/api\/sessions\/[^/]+$/.test(pathname)) data = which;
    else if (pathname.endsWith('/model')) data = { name: 'fixture', provider: 'openai', model: 'test' };
    else if (pathname.includes('models')) data = { models: [], profiles: [] };
    else if (pathname.includes('history')) data = { items: [], history: [] };
    else if (pathname.includes('commands')) data = { commands: [] };
    else if (pathname.includes('skills')) data = { skills: [] };
    else if (pathname.includes('experts')) data = { experts: [] };
    else if (pathname.includes('subagents')) data = { tasks: [] };
    else if (pathname.includes('loops') || pathname.includes('/pty') || pathname.includes('/themes')) data = [];
    else if (pathname === '/api/files') {
      const dir = searchParams.get('path') || '';
      const entry = (name, kind = 'file') => ({ name, path: dir ? `${dir}/${name}` : name, kind });
      data = dir === 'src' ? [entry('target.js')] : [entry('src', 'dir'), entry('other.js'), entry('report.docx'), entry('book.xlsx')];
    } else if (pathname === '/api/documents/document') {
      const name = path.basename(searchParams.get('path'));
      await route.fulfill({ status: 200, contentType: 'application/octet-stream', body: documents[name],
        headers: { 'X-Document-Revision': `${name}-1`.padEnd(64, '0'), 'X-Document-Editable': '1', 'X-Document-Paragraph-Prefix': name.endsWith('.docx') ? '_ace_p' : '' } }); return;
    } else if (pathname === '/api/documents/workbook') { // 后台读不了的工作簿:改用浏览器里的解析,只能看
      await route.fulfill({ status: 422, contentType: 'application/json', body: '{"error":"unreadable document"}' }); return;
    } else if (pathname === '/api/documents/revision') {
      data = { revision: `${path.basename(searchParams.get('path'))}-1`.padEnd(64, '0') };
    } else if (pathname.includes('/files/content')) {
      await route.fulfill({ status: 200, contentType: 'text/plain', body: 'export const answer = 42;\n' }); return;
    } else if (pathname.includes('/files/edit')) data = { text: 'export const answer = 42;\n', read_id: 'fixture-read' };
    await route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(data) });
  });

  const main = await context.newPage();
  main.on('pageerror', (e) => errors.push(e.message));
  const openSession = async (target) => {
    await main.locator('.ace-sidebar-session-title-button').filter({ hasText: target.title }).first().click();
    await main.locator('[data-conversation-find-root]').getByText('target.js', { exact: true }).waitFor();
  };
  const transcript = main.locator('[data-conversation-find-root]');
  const tabPaths = (page) => page.locator('.ace-preview-details-tab').evaluateAll(
    (tabs) => tabs.map((tab) => tab.getAttribute('data-desktop-preview-tab-path') || tab.getAttribute('data-desktop-preview-tab-type')));
  const activePath = (page) => page.locator('.ace-preview-details-tab[aria-selected="true"]').getAttribute('data-desktop-preview-tab-path');
  const hostStatus = () => main.locator('.ace-preview-details-panel').count();
  const popOut = async () => {
    const [panel] = await Promise.all([
      context.waitForEvent('page'),
      main.locator('[data-panel-window-action="pop-out"]:visible').first().click(),
    ]);
    await panel.locator('.ace-preview-details-panel').waitFor();
    return panel;
  };
  // 点一个会让页面自己关掉的按钮。页面在点击动作返回之前就没了时,点击会报「页面已关闭」,
  // 那正是要的结果,不算失败。
  const clickThatCloses = (page, target) => Promise.all([
    page.waitForEvent('close'),
    target.click().catch((error) => { if (!page.isClosed()) throw error; }),
  ]);

  await main.goto(`${origin}/`, { waitUntil: 'commit' });
  await openSession(session);
  await transcript.getByText('target.js', { exact: true }).click();
  await main.locator('[data-desktop-preview-path="src/target.js"]').waitFor();
  // 列表在页签里面:文件页签的右边是文件树,右侧没有独立的列表栏;拉出按钮在页签栏操作区第一个。
  assert.deepEqual(await main.locator('.ace-preview-details-tab-label').allTextContents(), ['target.js']);
  const fileTab = (page, path) => page.locator(`.ace-preview-details-tab[data-desktop-preview-tab-path="${path}"]`);
  const target = fileTab(main, 'src/target.js');
  const tabStyle = (locator) => locator.evaluate(async (tab) => {
    await Promise.all(tab.getAnimations().map((animation) => animation.finished));
    const css = getComputedStyle(tab);
    const rect = tab.getBoundingClientRect();
    return {
      height: rect.height, width: rect.width, background: css.backgroundColor,
      border: css.borderTopColor, radius: parseFloat(css.borderTopLeftRadius), shadow: css.boxShadow,
      close: tab.querySelectorAll('.ace-preview-details-tab-close').length,
    };
  });
  const selected = await tabStyle(target);
  assert.equal(selected.height, 28);
  assert.ok(selected.width < 150 && selected.radius >= 6);
  assert.notEqual(selected.shadow, 'none');
  assert.notEqual(selected.border, 'rgba(0, 0, 0, 0)');
  assert.equal(selected.close, 1);
  await main.locator('.ace-preview-details-list .ace-file-tree [data-desktop-file-path="other.js"]').waitFor();
  const actions = await main.locator('.ace-preview-details-actions').evaluate((row) => [...row.querySelectorAll('button')]
    .map((button) => button.dataset.panelWindowAction || button.getAttribute('aria-label')));
  assert.equal(actions[0], 'pop-out');
  const place = await main.evaluate(() => {
    const button = document.querySelector('[data-panel-window-action="pop-out"]').getBoundingClientRect();
    const row = document.querySelector('.ace-preview-details-actions').getBoundingClientRect();
    const panel = document.querySelector('.ace-preview-details-panel').getBoundingClientRect();
    return { left: Math.round(button.left - row.left), top: Math.round(button.top - panel.top) };
  });
  assert.ok(place.left <= 1 && place.top <= 1, `拉出按钮不在操作区第一个:${JSON.stringify(place)}`);
  console.log('[pass] 文件树在文件页签里,拉出按钮在页签栏操作区第一个');

  // 文件树和对话链接在原位置换文件。显式点「＋ → 文件」才增加文件页签。
  const otherRow = main.locator('.ace-file-tree [data-desktop-file-path="other.js"]');
  await otherRow.click();
  await main.locator('[data-desktop-preview-path="other.js"]').waitFor();
  assert.deepEqual(await tabPaths(main), ['other.js']);
  await transcript.getByText('target.js', { exact: true }).click();
  await target.waitFor();
  assert.deepEqual(await tabPaths(main), ['src/target.js']);
  await main.getByRole('button', { name: '新标签页', exact: true }).click();
  await main.locator('.ace-preview-newtab').getByRole('button', { name: '文件' }).click();
  await main.locator('.ace-preview-files-empty').waitFor();
  assert.deepEqual(await tabPaths(main), ['src/target.js', 'file']);
  await otherRow.click();
  await main.locator('[data-desktop-preview-path="other.js"]').waitFor();
  const both = ['src/target.js', 'other.js'];
  assert.deepEqual(await tabPaths(main), both);
  const inactive = await tabStyle(target);
  assert.equal(inactive.close, 0);
  assert.equal(inactive.background, 'rgba(0, 0, 0, 0)');
  await target.hover();
  const hovered = await tabStyle(target);
  assert.equal(hovered.close, 0);
  assert.notEqual(hovered.background, inactive.background);
  assert.equal(hovered.width, selected.width);
  assert.equal((await tabStyle(fileTab(main, 'other.js'))).close, 1);
  await target.click();
  assert.equal(await activePath(main), 'src/target.js');
  assert.equal((await tabStyle(target)).close, 1);
  await transcript.getByText('other.js', { exact: true }).click();
  assert.deepEqual(await tabPaths(main), both);
  assert.equal(await activePath(main), 'other.js');
  // 触发场景:列表展开时点页签栏的列表按钮收起,再点同一个按钮展开。
  // 期望行为:列表按钮只有页签栏这一个(列表头部没有),收起 / 展开前后位置不变,连点两下回到原状。
  // 回归表现:展开时按钮在文件树头部、收起后跑到页签栏,用户在同一处连点无法来回开合。
  const listToggle = main.locator('.ace-preview-details-actions .ace-list-panel-toggle');
  const toggleBox = async () => {
    const box = await listToggle.boundingBox();
    return box && Object.fromEntries(Object.entries(box).map(([key, value]) => [key, Math.round(value)]));
  };
  assert.equal(await main.locator('.ace-side-tabs .ace-list-panel-toggle').count(), 0);
  assert.equal(await listToggle.getAttribute('aria-pressed'), 'true');
  const expandedBox = await toggleBox();
  await listToggle.click();
  await main.waitForFunction(() => !document.querySelector('.ace-preview-details-list:not([hidden])'));
  assert.equal(await listToggle.getAttribute('aria-pressed'), 'false');
  assert.deepEqual(await toggleBox(), expandedBox);
  await listToggle.click();
  await main.locator('.ace-preview-details-list .ace-file-tree').waitFor();
  assert.equal(await listToggle.getAttribute('aria-pressed'), 'true');
  assert.deepEqual(await toggleBox(), expandedBox);
  // 「文件」卡片开空文件页,从中选回已打开的文件时不留下空页或副本。
  await main.getByRole('button', { name: '新标签页', exact: true }).click();
  assert.equal(await main.locator('.ace-preview-details-list:visible').count(), 0);
  await main.locator('.ace-preview-newtab').getByRole('button', { name: '文件' }).click();
  await main.locator('.ace-preview-files-empty').waitFor();
  assert.deepEqual(await tabPaths(main), [...both, 'file']);
  await main.locator('.ace-file-tree [data-desktop-file-path="other.js"]').click();
  await main.locator('[data-desktop-preview-path="other.js"]').waitFor();
  assert.deepEqual(await tabPaths(main), both);
  await main.getByRole('button', { name: '新标签页', exact: true }).click();
  await main.locator('.ace-preview-newtab').getByRole('button', { name: '变更' }).click();
  await main.locator('.ace-preview-details-list .ace-side-panel[data-list-mode="changes"]').waitFor();
  assert.deepEqual(await tabPaths(main), [...both, 'session-changes']);
  await main.locator('.ace-preview-details-tab[data-desktop-preview-tab-type="session-changes"]').hover();
  await main.locator('.ace-preview-details-tab[data-desktop-preview-tab-type="session-changes"] .ace-preview-details-tab-close').click();
  await transcript.getByText('target.js', { exact: true }).click();
  await main.locator('[data-desktop-preview-path="src/target.js"]').waitFor();
  assert.deepEqual(await tabPaths(main), both);
  console.log('[pass] 多文件并排、重复打开复用、仅选中项显示关闭按钮');

  // ── 拉出 ──────────────────────────────────────────────────────────────
  let panel = await popOut();
  assert.equal(await activePath(panel), 'src/target.js');
  assert.deepEqual(await tabPaths(panel), both);
  // 面板窗口:对话区不显示,文件列表在,按钮是「放回主窗口」,没有最大化 / 隐藏按钮。
  assert.equal(await panel.locator('[data-main-composer="true"]:visible').count(), 0);
  await panel.locator('.ace-file-tree [data-desktop-file-path="other.js"]').waitFor();
  assert.equal(await panel.locator('[data-panel-window-action="dock"]:visible').count(), 1);
  assert.equal(await panel.getByRole('button', { name: '最大化预览面板' }).count(), 0);
  assert.equal(await panel.getByRole('button', { name: '隐藏详情面板' }).count(), 0);
  // 主窗口:右侧面板让出来,对话区还在。
  await main.waitForFunction(() => !document.querySelector('.ace-preview-details-panel'));
  assert.equal(await main.locator('.ace-side-panel:visible').count(), 0);
  assert.equal(await main.locator('[data-main-composer="true"]:visible').count(), 1);
  console.log('[pass] 拉出后面板在新窗口里,主窗口让出右侧');

  // ── 主窗口里点文件链接 → 在面板窗口里打开 ─────────────────────────────
  await transcript.getByText('other.js', { exact: true }).click();
  await panel.waitForFunction(() => document.querySelector('.ace-preview-details-tab[aria-selected="true"]')
    ?.getAttribute('data-desktop-preview-tab-path') === 'other.js');
  assert.deepEqual(await tabPaths(panel), both);
  assert.equal(await hostStatus(), 0, '主窗口这边不该再把面板展开');
  console.log('[pass] 主窗口打开的文件出现在面板窗口');

  // ── 面板窗口里从文件树开文件 → 主窗口的记录跟着变 ──────────────────────
  await panel.locator('.ace-file-tree [data-desktop-file-path="src"]').click();
  await panel.locator('.ace-file-tree [data-desktop-file-path="src/target.js"]').click();
  await panel.locator('[data-desktop-preview-path="src/target.js"]').waitFor();
  const hostActive = () => main.evaluate(async () => {
    const { sessionWorkbench } = await import('/src/lib/sessionWorkbench.js');
    const state = sessionWorkbench.get('session:panel-session', 'previews', () => ({}));
    return Object.values(state.activeTabByView || {})[0] || '';
  });
  await main.waitForFunction(async () => {
    const { sessionWorkbench } = await import('/src/lib/sessionWorkbench.js');
    const state = sessionWorkbench.get('session:panel-session', 'previews', () => ({}));
    return String(Object.values(state.activeTabByView || {})[0] || '').includes('target.js');
  });
  assert.match(await hostActive(), /target\.js/);
  console.log('[pass] 面板窗口里的操作同步回主窗口');

  // ── 面板窗口里引用选中的代码 → 落到主窗口的输入框 ──────────────────────
  const line = panel.locator('.ace-line-code[data-source-line="1"]');
  const bounds = await line.evaluate((cell) => {
    const range = document.createRange();
    range.selectNodeContents(cell);
    return range.getBoundingClientRect().toJSON();
  });
  const y = bounds.top + bounds.height / 2;
  await panel.mouse.move(bounds.left + 1, y);
  await panel.mouse.down();
  await panel.mouse.move(bounds.right - 1, y, { steps: 10 });
  await panel.mouse.up();
  await panel.getByRole('button', { name: '添加批注', exact: true }).click();
  await panel.locator('.ace-selection-action-popover textarea').press('Enter');
  await main.locator('[data-main-composer="true"]').getByText(/^target\.js(?::1)?$/).waitFor();
  await panel.locator('.ace-selection-annotation-bubble-number').waitFor();
  assert.deepEqual(await panel.locator('.ace-selection-annotation-bubble-number').allInnerTexts(), ['1']);
  console.log('[pass] 面板窗口里引用的代码进了主窗口的输入框,预览里有编号');

  // ── 面板窗口里对 Word、Excel 写批注 → 卡片进主窗口的输入框,编号画在面板窗口的预览里 ──
  const panelFile = (name) => panel.locator(`.ace-file-tree [data-desktop-file-path="${name}"]`);
  const ask = async (text) => {
    await panel.locator('.ace-selection-action-popover textarea').fill(text);
    await panel.locator('.ace-selection-action-popover textarea').press('Enter');
  };
  const composerCard = (label) => main.locator('[data-main-composer="true"]').getByText(label, { exact: true });
  const numbers = panel.locator('.ace-document-requests .ace-selection-annotation-bubble-number');
  await panelFile('report.docx').click();
  const wordParagraph = panel.locator('[data-document-paragraph="2"]');
  await wordParagraph.waitFor();
  await panel.waitForTimeout(500); // 第一次打开会按面板大小缩放一次
  const words = await wordParagraph.evaluate((node) => {
    const range = document.createRange();
    range.selectNodeContents(node);
    return range.getBoundingClientRect().toJSON();
  });
  await panel.mouse.move(words.left + 1, words.top + words.height / 2);
  await panel.mouse.down();
  await panel.mouse.move(words.right - 1, words.top + words.height / 2, { steps: 10 });
  await panel.mouse.up();
  await panel.locator('.ace-selection-action-popover').getByRole('button', { name: '添加批注', exact: true }).click();
  await ask('写短一点');
  await composerCard('report.docx 第 2 段').waitFor();
  await numbers.waitFor();
  assert.deepEqual(await numbers.allInnerTexts(), ['1']);
  await panelFile('book.xlsx').click();
  await panel.locator('[data-sheet-address]').waitFor();
  assert.equal(await panel.locator('.ace-document-format, .ace-sheet-field').count(), 0);
  await panel.locator('.ace-sheet-bar').getByRole('button', { name: '添加批注' }).click();
  await ask('改成城市');
  await composerCard('book.xlsx 销售!A1').waitFor();
  await numbers.waitFor();
  assert.deepEqual(await numbers.allInnerTexts(), ['1']);
  // 在主窗口里去掉卡片,面板窗口的编号跟着收起。
  await main.locator('[data-main-composer="true"] [title*="book.xlsx"]').getByRole('button', { name: '移除引用上下文' }).click();
  await numbers.waitFor({ state: 'detached' });
  await panelFile('src/target.js').click();
  await panel.locator('[data-desktop-preview-path="src/target.js"]').waitFor();
  console.log('[pass] 面板窗口里对 Word、Excel 写的批注进了主窗口的输入框,编号两边一致');

  // ── 主窗口切会话 → 面板窗口跟着切 ─────────────────────────────────────
  await openSession(other);
  try {
    await panel.waitForFunction(() => document.querySelectorAll('.ace-preview-details-tab').length === 1
      && document.querySelector('.ace-preview-details-tab')?.getAttribute('data-desktop-preview-tab-type') === 'new-tab');
  } catch (error) {
    console.error('panel state', await panel.evaluate(async () => {
      const { sessionWorkbench } = await import('/src/lib/sessionWorkbench.js');
      return {
        tabs: [...document.querySelectorAll('.ace-preview-details-tab')].map((tab) => tab.getAttribute('data-desktop-preview-tab-type') + ':' + tab.textContent),
        placeholder: document.querySelector('.ace-panel-window-placeholder')?.textContent,
        other: sessionWorkbench.get('session:other-session', 'previews', () => ({})),
        body: document.body.innerText.slice(0, 300),
      };
    }), 'main url', main.url(), 'main title', await main.locator('.ace-session-title, [data-session-title]').first().textContent().catch(() => ''), errors);
    throw error;
  }
  await openSession(session);
  await panel.waitForFunction(() => document.querySelector('.ace-preview-details-tab')
    ?.getAttribute('data-desktop-preview-tab-path') === 'src/target.js');
  assert.deepEqual(await tabPaths(panel), both);
  assert.equal(await activePath(panel), 'src/target.js');
  console.log('[pass] 面板窗口跟随主窗口当前会话,页签各归各的会话');

  // ── 主页面重载 → 面板窗口还在,重新接上 ────────────────────────────────
  await main.reload({ waitUntil: 'commit' });
  await openSession(session);
  await main.waitForTimeout(600);
  assert.equal(panel.isClosed(), false);
  assert.equal(await hostStatus(), 0, '重载后仍然是拉出状态');
  await transcript.getByText('other.js', { exact: true }).click();
  await panel.waitForFunction(() => document.querySelector('.ace-preview-details-tab[aria-selected="true"]')
    ?.getAttribute('data-desktop-preview-tab-path') === 'other.js');
  console.log('[pass] 主页面重载后面板窗口重新接上');

  // ── 主页面卡住十几秒(电脑睡眠唤醒、长时间卡顿)→ 仍然是拉出状态 ──────────
  // 触发场景:面板拉出着,主页面有十几秒什么都没跑(这里用空转模拟),面板窗口一直好好的。
  // 期望行为:醒来后主窗口右侧不长出面板,面板窗口还开着、还接着(主窗口点文件仍开在那边)。
  // 回归表现:主窗口按自己的钟判定面板窗口没了,把面板接回主窗口,而面板窗口其实还开着:
  // 里外各一个;之后面板窗口里一有动静,主窗口又把它接上,面板又跑到外面去。
  await main.evaluate(() => { const end = Date.now() + 10500; while (Date.now() < end) { /* 空转 */ } });
  await main.waitForTimeout(2500);
  assert.equal(panel.isClosed(), false);
  assert.equal(await hostStatus(), 0, '主页面卡顿之后不该把面板接回主窗口');
  await transcript.getByText('target.js', { exact: true }).click();
  await panel.waitForFunction(() => document.querySelector('.ace-preview-details-tab[aria-selected="true"]')
    ?.getAttribute('data-desktop-preview-tab-path') === 'src/target.js');
  await transcript.getByText('other.js', { exact: true }).click();
  await panel.waitForFunction(() => document.querySelector('.ace-preview-details-tab[aria-selected="true"]')
    ?.getAttribute('data-desktop-preview-tab-path') === 'other.js');
  assert.equal(await hostStatus(), 0);
  console.log('[pass] 主页面卡住十几秒后面板仍在面板窗口里');
  await fileTab(panel, 'src/target.js').click({ button: 'middle' });
  await fileTab(panel, 'src/target.js').waitFor({ state: 'detached' });
  assert.equal(await activePath(panel), 'other.js');

  // ── 面板窗口里点「放回主窗口」 ─────────────────────────────────────────
  await clickThatCloses(panel, panel.locator('[data-panel-window-action="dock"]:visible').first());
  await main.locator('.ace-preview-details-panel').waitFor();
  assert.deepEqual(await tabPaths(main), ['other.js']);
  assert.equal(await activePath(main), 'other.js');
  assert.equal(await main.locator('.ace-preview-details-list .ace-side-panel:visible').count(), 1);
  console.log('[pass] 放回主窗口后页签原样回来');

  // ── 再拉出,然后直接关掉窗口(用户点了关闭) ─────────────────────────────
  panel = await popOut();
  await main.waitForFunction(() => !document.querySelector('.ace-preview-details-panel'));
  await panel.close({ runBeforeUnload: true });
  await main.locator('.ace-preview-details-panel').waitFor();
  assert.deepEqual(await tabPaths(main), ['other.js']);
  console.log('[pass] 关掉面板窗口等于放回主窗口');

  // ── 把页签拖到主窗口外松手 = 拉出整个面板 ─────────────────────────────
  // 触发场景:面板在主窗口里,用户按住页签一路拖过窗口右边再松手。
  // 期望行为:和点「在新窗口中打开」一样整个面板拉出去,窗口参数带上松手位置(left / top);
  // 拖出窗口时不显示插入位置,再拖回来松手仍只是排序、不开窗口;面板窗口里把页签拖出去什么都不发生。
  await main.evaluate(() => {
    window.__aceOpenFeatures = [];
    const open = window.open;
    window.open = function recordOpen(...args) {
      window.__aceOpenFeatures.push(String(args[2] || ''));
      return open.apply(this, args);
    };
  });
  const openFeatures = () => main.evaluate(() => window.__aceOpenFeatures);
  const dropMarks = (page) => page.locator('.ace-preview-details-tab.is-drop-before, .ace-preview-details-tab.is-drop-after').count();
  const outsideRight = 1600 + 120;
  const grabTab = async (page, selector) => {
    const box = await page.locator(selector).boundingBox();
    await page.mouse.move(box.x + box.width / 2, box.y + box.height / 2);
    await page.mouse.down();
    await page.mouse.move(box.x + box.width / 2 + 20, box.y + box.height / 2, { steps: 4 });
    return box;
  };
  await main.getByRole('button', { name: '新标签页', exact: true }).click();
  assert.deepEqual(await tabPaths(main), ['other.js', 'new-tab']);
  const newTabBox = await main.locator('.ace-preview-details-tab[data-desktop-preview-tab-type="new-tab"]').boundingBox();
  const otherBox = await grabTab(main, '.ace-preview-details-tab[data-desktop-preview-tab-path="other.js"]');
  await main.mouse.move(outsideRight, otherBox.y + otherBox.height / 2, { steps: 8 });
  assert.equal(await dropMarks(main), 0, '拖到窗口外时不该还显示插入位置');
  await main.mouse.move(newTabBox.x + newTabBox.width - 4, newTabBox.y + newTabBox.height / 2, { steps: 8 });
  assert.equal(await dropMarks(main), 1, '拖回窗口里又显示插入位置');
  await main.mouse.up();
  assert.deepEqual(await tabPaths(main), ['new-tab', 'other.js'], '拖回来松手只是排序');
  assert.deepEqual(await openFeatures(), [], '拖回来松手不该开窗口');
  await main.locator('.ace-preview-details-tab[data-desktop-preview-tab-type="new-tab"]').hover();
  await main.locator('.ace-preview-details-tab[data-desktop-preview-tab-type="new-tab"] .ace-preview-details-tab-close').click();
  assert.deepEqual(await tabPaths(main), ['other.js']);

  // Screen coordinates include browser chrome, and the tab can change width on activation.
  await main.evaluate(() => {
    window.addEventListener('pointerdown', (event) => {
      const box = event.target.closest('.ace-preview-details-tab').getBoundingClientRect();
      window.grabPoint = { x: event.clientX - box.left, y: event.clientY - box.top };
    }, { capture: true, once: true });
    window.addEventListener('pointerup', (event) => {
      window.releasePoint = { x: event.screenX, y: event.screenY };
    }, { capture: true, once: true });
  });
  await grabTab(main, '.ace-preview-details-tab[data-desktop-preview-tab-path="other.js"]');
  await main.mouse.move(outsideRight, 260, { steps: 8 });
  const [detached] = await Promise.all([context.waitForEvent('page'), main.mouse.up()]);
  await detached.locator('.ace-preview-details-panel').waitFor();
  panel = detached;
  await main.waitForFunction(() => !document.querySelector('.ace-preview-details-panel'));
  assert.deepEqual(await tabPaths(panel), ['other.js']);
  const features = await openFeatures();
  assert.equal(features.length, 1);
  const placed = /,left=(-?\d+),top=(-?\d+)$/.exec(features[0]);
  assert.ok(placed, `拖出时窗口参数没带位置:${features[0]}`);
  const [grab, release] = await main.evaluate(() => [window.grabPoint, window.releasePoint]);
  assert.equal(Number(placed[1]), Math.round(release.x - grab.x));
  assert.equal(Number(placed[2]), Math.round(release.y - grab.y));

  // 面板窗口里把页签拖出它的窗口:不放回、不再开窗口。
  const panelViewport = panel.viewportSize();
  await grabTab(panel, '.ace-preview-details-tab[data-desktop-preview-tab-path="other.js"]');
  await panel.mouse.move((panelViewport?.width || 980) + 150, 40, { steps: 8 });
  await panel.mouse.up();
  await panel.waitForTimeout(500);
  assert.equal(panel.isClosed(), false);
  assert.equal(await hostStatus(), 0, '面板窗口里拖出页签不该把面板放回主窗口');
  assert.equal((await openFeatures()).length, 1);
  assert.equal(context.pages().length, 2);
  await clickThatCloses(panel, panel.locator('[data-panel-window-action="dock"]:visible').first());
  await main.locator('.ace-preview-details-panel').waitFor();
  assert.deepEqual(await tabPaths(main), ['other.js']);
  console.log('[pass] 页签拖到主窗口外松手:整个面板拉出到松手的位置');

  // ── 面板窗口自己卡住 → 主窗口接回面板,面板窗口醒来后自己关掉 ────────────
  // 触发场景:面板窗口的页面十几秒不回应(这里用空转模拟),主窗口问了几次都没人应。
  // 期望行为:主窗口把面板接回来并点名让那个窗口关掉;它醒来读到点名就关,不会又把面板要回去。
  // 回归表现:主窗口接回面板时不通知面板窗口,它一直开着;醒来补答一句,主窗口就让它重新接上,
  // 面板又回到外面的窗口。
  panel = await popOut();
  await main.waitForFunction(() => !document.querySelector('.ace-preview-details-panel'));
  const stalledPanelClosed = panel.waitForEvent('close', { timeout: 40000 });
  const stall = panel.evaluate(() => { const end = Date.now() + 15000; while (Date.now() < end) { /* 空转 */ } })
    .catch(() => { /* 页面醒来就关了,结果回不来 */ });
  await main.locator('.ace-preview-details-panel').waitFor({ timeout: 14000 });
  assert.equal(panel.isClosed(), false, '面板窗口还卡着,这时还没关');
  await stalledPanelClosed;
  await stall;
  await main.waitForTimeout(1500);
  assert.equal(await hostStatus(), 1, '面板窗口醒来后不该再把面板要回去');
  assert.deepEqual(await tabPaths(main), ['other.js']);
  console.log('[pass] 面板窗口卡住后被接回主窗口,醒来自己关掉');

  // ── 换不了窗口的页签(这里用侧边聊天)留在主窗口 ────────────────────────
  await main.getByRole('button', { name: '新标签页', exact: true }).click();
  await main.locator('.ace-preview-newtab').getByRole('button', { name: '侧边聊天' }).click();
  await main.locator('.ace-preview-details-tab[data-desktop-preview-tab-type="side-chat"]').waitFor();
  panel = await popOut();
  assert.deepEqual(await tabPaths(panel), ['other.js']);
  assert.equal(await panel.locator('.ace-preview-newtab').count(), 0);
  // 主窗口这边只剩侧边聊天页签:没有列表,操作区里是「放回主窗口」。
  await main.waitForFunction(() => document.querySelectorAll('.ace-preview-details-tab').length === 1);
  assert.deepEqual(await tabPaths(main), ['side-chat']);
  assert.equal(await main.locator('.ace-side-panel:visible').count(), 0);
  assert.equal(await main.locator('.ace-preview-details-actions [data-panel-window-action="dock"]').count(), 1);
  assert.equal(await main.locator('.ace-preview-details-actions .ace-list-panel-toggle').count(), 0);
  // 面板窗口里新开的空白页签上,「侧边聊天」卡片不可用(它只能待在主窗口)。
  await panel.getByRole('button', { name: '新标签页', exact: true }).click();
  assert.equal(await panel.locator('.ace-preview-newtab').getByRole('button', { name: '侧边聊天' }).isDisabled(), true);
  // 面板窗口里「关闭全部」只关它自己的页签,主窗口的侧边聊天页签还在。
  await panel.locator('.ace-preview-details-tab[data-desktop-preview-tab-path="other.js"]').click({ button: 'right' });
  await panel.getByRole('menuitem', { name: /关闭全部|全部关闭/ }).click();
  await panel.waitForFunction(() => document.querySelectorAll('.ace-preview-details-tab').length === 1
    && document.querySelector('.ace-preview-details-tab')?.getAttribute('data-desktop-preview-tab-type') === 'new-tab');
  assert.deepEqual(await tabPaths(main), ['side-chat']);
  // 主窗口点「放回主窗口」:面板窗口被关掉,它的页签回到主窗口。
  await Promise.all([
    panel.waitForEvent('close'),
    main.locator('.ace-preview-details-actions [data-panel-window-action="dock"]').click(),
  ]);
  await main.waitForFunction(() => document.querySelectorAll('.ace-preview-details-tab').length === 2);
  assert.deepEqual((await tabPaths(main)).sort(), ['new-tab', 'side-chat']);
  console.log('[pass] 侧边聊天页签留在主窗口,两边各关各的页签');

  // ── 内嵌浏览器页签跟着面板走 ───────────────────────────────────────────
  // 两个页面都拿得到桌面壳的内嵌浏览器时,浏览器页签去面板窗口,原生视图挂到最后一个报了
  // 「显示」的窗口;Agent 新开的页落在面板窗口里;批注的上报转给主窗口的待发卡片;放回后
  // 视图回到主窗口。
  const owner = { session_id: session.id, workspace_hash: 'fixture' };
  const openNativePage = async (pageId, title, extra = {}) => {
    const page = { page_id: pageId, url: `https://example.test/${pageId}`, title, owner, agent_target: true, ...extra };
    native.pages.set(pageId, page);
    for (const target of context.pages()) {
      await target.evaluate((detail) => window.dispatchEvent(new CustomEvent('acecode:agent-browser-state', { detail })),
        nativeState(page)).catch(() => {});
    }
  };
  const shownFrom = async (from, pageId) => {
    for (let i = 0; i < 100; i += 1) {
      if (native.layouts.some((layout) => layout.from === from && layout.page === pageId && layout.visible)) return;
      await new Promise((resolve) => setTimeout(resolve, 100));
    }
    throw new Error(`${pageId} 没有在 ${from} 显示:${JSON.stringify(native.layouts.slice(-6))}`);
  };
  const browserTab = (page, pageId) => page.locator(`.ace-preview-details-tab[data-desktop-preview-tab-key="browser:${pageId}"]`);
  await main.evaluate(() => localStorage.setItem('ace.test.nativeBrowser', '1'));
  await main.reload({ waitUntil: 'commit' });
  await openSession(session);
  await openNativePage('page-1', 'One');
  await browserTab(main, 'page-1').waitFor();
  await shownFrom('main', 'page-1');
  assert.equal(native.owner, 'main');

  panel = await popOut();
  await browserTab(panel, 'page-1').click();
  await shownFrom('panel', 'page-1');
  assert.equal(native.owner, 'panel', '视图挂到面板窗口');
  await main.waitForFunction(() => !document.querySelector('.ace-preview-details-tab[data-desktop-preview-tab-type="browser"]'));
  await main.waitForTimeout(300);
  assert.equal(native.owner, 'panel', '主窗口收起浏览器页签时发来的「不显示」不会把视图要回去');
  assert.ok(native.layouts.some((layout) => layout.from === 'main' && !layout.visible), '主窗口确实发过「不显示」');
  console.log('[pass] 浏览器页签和原生视图去了面板窗口');

  await openNativePage('page-2', 'Two');
  await browserTab(panel, 'page-2').waitFor();
  await panel.waitForFunction(() => document.querySelector('.ace-preview-details-tab[aria-selected="true"]')
    ?.getAttribute('data-desktop-preview-tab-key') === 'browser:page-2');
  await shownFrom('panel', 'page-2');
  assert.equal(await browserTab(main, 'page-2').count(), 0);
  console.log('[pass] Agent 新开的页落在面板窗口');

  const record = { id: 'r1', number: 1, status: 'pending', valid: true, document_id: 'page-2:document:1',
    description: '这里改一下', targets: [{ id: 't1', tag: 'DIV', locator: 'div#card', text: '卡片' }] };
  await openNativePage('page-2', 'Two', { annotations: { revision: 1, document_id: 'page-2:document:1', active: false, records: [record] } });
  await main.locator('[data-page-annotation-pending="true"]').waitFor();
  console.log('[pass] 面板窗口里的批注出现在主窗口的待发卡片里');

  await clickThatCloses(panel, panel.locator('[data-panel-window-action="dock"]:visible').first());
  // 桌面壳在面板窗口销毁前把视图收回主窗口(隐藏着),主窗口的页签再报位置让它显示。
  if (native.owner === 'panel') native.owner = 'main';
  await browserTab(main, 'page-2').waitFor();
  native.layouts.length = 0;
  await browserTab(main, 'page-1').click();
  await shownFrom('main', 'page-1');
  assert.equal(native.owner, 'main');
  console.log('[pass] 放回主窗口后浏览器页签和视图回到主窗口');

  // ── 面板窗口没有系统标题栏:页签栏兼作标题条 ────────────────────────────
  // 桌面壳把窗口建成无边框后注入标记,页面才画自己的窗口按钮:「放回主窗口」在最小化按钮
  // 左边;页签多了一直压窄,右边留一段页签占不到的空隙拖动窗口。
  await main.evaluate(() => {
    localStorage.removeItem('ace.test.nativeBrowser');
    localStorage.setItem('ace.test.panelChrome', '1');
  });
  native.pages.clear();
  await main.reload({ waitUntil: 'commit' });
  await openSession(session);
  await main.locator('.ace-preview-details-panel').waitFor();
  panel = await popOut();
  const controls = await panel.locator('.ace-panel-window-controls button').evaluateAll((buttons) => buttons
    .map((button) => button.dataset.panelWindowAction || button.getAttribute('aria-label')));
  assert.deepEqual(controls, ['dock', '最小化', '最大化', '关闭']);
  // 窗口按钮就是主窗口顶栏那组:同尺寸、同圆角,「放回主窗口」也一样(不是贴满标题条的直角方块)。
  const controlBoxes = await panel.locator('.ace-panel-window-controls button').evaluateAll((buttons) => buttons
    .map((button) => {
      const box = button.getBoundingClientRect();
      return `${box.width.toFixed(1)}x${box.height.toFixed(1)} r${getComputedStyle(button).borderTopLeftRadius}`;
    }));
  assert.deepEqual(controlBoxes, Array(4).fill('28.8x24.0 r7px'));
  assert.equal(await panel.locator('.ace-preview-details-actions [data-panel-window-action]').count(), 0);
  for (let index = 0; index < 24; index += 1) {
    await panel.getByRole('button', { name: '新标签页', exact: true }).click();
  }
  const strip = await panel.evaluate(() => {
    const rect = (selector) => document.querySelector(selector).getBoundingClientRect();
    const tabs = [...document.querySelectorAll('.ace-preview-details-tab')].map((tab) => tab.getBoundingClientRect());
    const gap = rect('.ace-preview-details-drag-gap');
    return {
      narrowest: Math.round(Math.min(...tabs.map((tab) => tab.width))),
      height: rect('.ace-preview-details-tabs').height,
      controlsHeight: rect('.ace-panel-window-controls').height,
      lastTabRight: Math.round(Math.max(...tabs.map((tab) => tab.right))),
      gapLeft: Math.round(gap.left), gapWidth: Math.round(gap.width), gapRight: Math.round(gap.right),
      gapCenter: [gap.left + gap.width / 2, gap.top + gap.height / 2],
      controlsLeft: Math.round(rect('.ace-panel-window-controls').left),
    };
  });
  assert.equal(strip.narrowest, 40, '页签压窄到只剩图标');
  assert.equal(strip.height, 38);
  assert.equal(strip.controlsHeight, strip.height, '独立窗口按钮与页签栏等高');
  const narrow = panel.locator('.ace-preview-details-tab:not(.is-active)').last();
  await narrow.hover();
  assert.equal((await tabStyle(narrow)).close, 0);
  await narrow.click();
  assert.equal(await panel.locator('.ace-preview-details-tab.is-active .ace-preview-details-tab-close').count(), 1);
  assert.equal(strip.gapWidth, 96);
  assert.ok(strip.lastTabRight <= strip.gapLeft, `页签占到了拖动空隙:${JSON.stringify(strip)}`);
  assert.ok(strip.gapRight <= strip.controlsLeft, `拖动空隙被窗口按钮盖住:${JSON.stringify(strip)}`);
  await panel.evaluate(() => { window.__acePanelNative.length = 0; });
  await panel.mouse.click(strip.gapCenter[0], strip.gapCenter[1]);
  assert.deepEqual(await panel.evaluate(() => window.__acePanelNative), ['acecode:panel-window:drag:v1']);
  await panel.mouse.dblclick(strip.gapCenter[0], strip.gapCenter[1]);
  assert.equal((await panel.evaluate(() => window.__acePanelNative)).at(-1), 'acecode:panel-window:toggle-maximize:v1');
  // 按在页签上不拖动窗口(那是拖动排序)。
  await panel.evaluate(() => { window.__acePanelNative.length = 0; });
  await panel.locator('.ace-preview-details-tab').first().click();
  assert.deepEqual(await panel.evaluate(() => window.__acePanelNative), []);
  // 桌面壳报「已最大化」:按钮变成还原,顶边的缩放把手收起。
  assert.ok(await panel.locator('[data-frameless-resize-corner="top-left"]').count() > 0);
  await panel.evaluate(() => window.dispatchEvent(new CustomEvent('acecode:panel-window-state',
    { detail: { maximized: true, fullscreen: false } })));
  await panel.getByRole('button', { name: '还原', exact: true }).waitFor();
  assert.equal(await panel.locator('[data-frameless-resize-corner="top-left"]').count(), 0);
  await panel.getByRole('button', { name: '最小化', exact: true }).click();
  assert.equal((await panel.evaluate(() => window.__acePanelNative)).at(-1), 'acecode:panel-window:minimize:v1');
  // 自己画的关闭按钮等同放回主窗口。
  await clickThatCloses(panel, panel.getByRole('button', { name: '关闭', exact: true }));
  await main.locator('.ace-preview-details-panel').waitFor();
  console.log('[pass] 无标题栏的面板窗口:页签栏兼作标题条');

  // ── 面板窗口作为第二个页面,不该重复做只该做一次的事 ───────────────────
  const panelRequests = [...(requests.get('panel') || [])].sort();
  assert.equal(panelRequests.some((entry) => /follow-up|notifications|update|onboarding/.test(entry)), false,
    `面板窗口发了不该发的请求:${panelRequests.join(', ')}`);
  console.log('[info] 面板窗口发过的请求:', panelRequests.join(', '));
  assert.deepEqual(errors, []);
  console.log('[pass] 两个页面都没有脚本错误');
} finally {
  await browser?.close();
  await server.close();
}
