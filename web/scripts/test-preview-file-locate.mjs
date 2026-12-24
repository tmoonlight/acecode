import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer } from 'vite';

// Exercise the production App and its real menu/shortcut/list owners. The API
// fixtures never connect to a user daemon or reuse a browser profile.
const web = fileURLToPath(new URL('../', import.meta.url));
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const output = await fs.mkdtemp(path.join(os.tmpdir(), 'ace-preview-file-locate-'));
const server = await createServer({ root: web, configFile: path.join(web, 'vite.config.js'), logLevel: 'error',
  server: { host: '127.0.0.1', port: 0, open: false, hmr: false } });
const session = { id: 'locate-session', session_id: 'locate-session', title: 'Locate fixture',
  cwd: 'C:/fixture', workspace_hash: 'fixture', active: true, updated_at: '2026-10-22T10:00:00Z' };
const messages = [
  { id: 'user-1', role: 'user', content: '定位测试' },
  { id: 'assistant-1', role: 'assistant', content: '[target.js](src/deep/target.js)\n\n[other.js](other.js)\n\n[outside.js](D:/outside/outside.js)'
    + '\n\n[check.py](.acecode/tmp/run/check.py)\n\n[out.txt](src/build/out.txt)\n\n[created.js](src/later/inner/created.js)'
    + '\n\n[package](out/安装包.ZIP) [raw](D:/outside/data.unknown)' },
];
// 目录夹具按服务端规则过滤:`.` 开头的项要 show_hidden,build 这类目录要 show_noise。
const NOISE_DIRS = new Set(['.git', 'node_modules', 'dist', 'build', '__pycache__', '.venv', 'venv', 'target', '.next', '.cache']);
const fixtureDirs = new Map([
  ['', [['src', 'dir'], ['.acecode', 'dir'], ['.git', 'dir'], ['other.js', 'file'], ['.env', 'file']]],
  ['src', [['deep', 'dir'], ['build', 'dir']]],
  ['src/deep', [...Array.from({ length: 70 }, (_, i) => [`a${String(i).padStart(2, '0')}.js`, 'file']), ['target.js', 'file']]],
  ['src/build', [['out.txt', 'file']]],
  ['.acecode', [['tmp', 'dir'], ['.lock', 'file']]],
  ['.acecode/tmp', [['run', 'dir']]],
  ['.acecode/tmp/run', [['check.py', 'file']]],
]);
const errors = [], directories = [], explorerRequests = [];
const webapp = process.argv.includes('--webapp');
let browser;
try {
  await server.listen();
  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const page = await browser.newPage({ viewport: { width: 1600, height: 900 } });
  page.setDefaultTimeout(15000);
  page.on('pageerror', e => errors.push(e.message));
  await page.addInitScript(() => {
    class FixtureWebSocket extends EventTarget {
      static OPEN = 1; static CLOSED = 3;
      constructor() { super(); this.readyState = 1; setTimeout(() => { this.onopen?.({}); this.dispatchEvent(new Event('open')); }, 0); }
      send() {} close() { this.readyState = 3; }
    }
    window.WebSocket = FixtureWebSocket;
    if (location.search.includes('desktop')) {
      window.__ACECODE_DESKTOP_SHELL__ = true;
      window.revealed = [];
      window.aceDesktop_openInExplorer = async path => {
        window.revealed.push(path);
        return JSON.stringify({ ok: true });
      };
    }
    localStorage.setItem('acecode.uiPrefs.v1', JSON.stringify({ view: 'single', sidebarCollapsed: false,
      sidePanelCollapsed: false, sidePanelListCollapsed: false, fontSize: 'medium' }));
    window.locateAnimations = [];
    document.addEventListener('animationstart', e => {
      if (e.animationName.startsWith('ace-file-locate')) window.locateAnimations.push({ name: e.animationName,
        path: e.target.closest('[data-desktop-file-path]')?.getAttribute('data-desktop-file-path') });
    });
  });
  await page.route('**/api/**', async route => {
    const { pathname, searchParams } = new URL(route.request().url());
    let data = {};
    if (pathname === '/api/open-in-explorer') {
      explorerRequests.push(route.request().postDataJSON().path);
      return route.fulfill({ json: { ok: true } });
    }
    if (searchParams.get('check_only') === '1') {
      if (searchParams.get('path') === 'data.unknown') {
        const error = pathname.endsWith('/editable') ? 'unknown workspace' : 'binary';
        return route.fulfill({ status: error === 'binary' ? 415 : 400, json: { error } });
      }
      return route.fulfill({ status: 204 });
    }
    if (pathname === '/api/health') data = { status: 'ok', version: '1.0.0', cwd: session.cwd };
    else if (pathname.includes('onboarding')) data = { dismissed: true };
    else if (pathname === '/api/config/ui-preferences') data = { theme: 'light', color_theme: 'blue', font_size: 'medium' };
    else if (pathname === '/api/workspaces') data = [{ hash: 'fixture', cwd: session.cwd, name: 'Locate project' }];
    else if (pathname.endsWith('/messages')) data = { messages, events: [], busy: false, title: session.title, cwd: session.cwd };
    else if (pathname.endsWith('/sessions') || pathname.endsWith('/session-sidebar')) data = pathname === '/api/session-sidebar' ? [] : [session];
    else if (pathname.endsWith('/resume') || /^\/api\/sessions\/[^/]+$/.test(pathname)) data = session;
    else if (pathname.endsWith('/model')) data = { name: 'fixture', provider: 'openai', model: 'test' };
    else if (pathname.includes('models')) data = { models: [], profiles: [] };
    else if (pathname.includes('history')) data = { items: [], history: [] };
    else if (pathname.includes('commands')) data = { commands: [] };
    else if (pathname.includes('skills')) data = { skills: [] };
    else if (pathname.includes('experts')) data = { experts: [] };
    else if (pathname.includes('subagents')) data = { tasks: [] };
    else if (pathname.includes('loops') || pathname.includes('/pty') || pathname.includes('/themes')) data = [];
    else if (pathname === '/api/files') {
      const dir = searchParams.get('path') || ''; directories.push(dir);
      if (!fixtureDirs.has(dir)) throw new Error(`Unexpected directory request: ${dir}`);
      if (dir === 'src/deep') await new Promise(resolve => setTimeout(resolve, 150));
      const showHidden = searchParams.get('show_hidden') === '1', showNoise = searchParams.get('show_noise') === '1';
      data = fixtureDirs.get(dir)
        .filter(([name, kind]) => (showNoise || kind !== 'dir' || !NOISE_DIRS.has(name)) && (showHidden || !name.startsWith('.')))
        .map(([name, kind]) => ({ name, kind, path: dir ? `${dir}/${name}` : name }));
    } else if (pathname.includes('/files/content')) {
      await route.fulfill({ status: 200, contentType: 'text/plain', body: 'export const answer = 42;\n' }); return;
    } else if (pathname.includes('/files/edit')) data = { text: 'export const answer = 42;\n', read_id: 'fixture-read' };
    await route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(data) });
  });
  const count = () => page.evaluate(() => window.locateAnimations.filter(a => a.name === 'ace-file-locate-highlight').length);
  const waitPulse = async before => {
    try {
      await page.waitForFunction(n => window.locateAnimations.filter(a => a.name === 'ace-file-locate-highlight').length > n, before);
    } catch (error) {
      console.error('Locate state', await page.evaluate(async () => {
        const { sessionWorkbench } = await import('/src/lib/sessionWorkbench.js');
        return { request: sessionWorkbench.get('session:locate-session', 'fileLocate'),
          animations: window.locateAnimations, dialogs: [...document.querySelectorAll('[role="dialog"], [role="menu"]')].map(e => e.textContent),
          selected: document.querySelector('[data-desktop-file-selected="true"]')?.outerHTML,
          tree: document.querySelector('.ace-file-tree')?.getBoundingClientRect().toJSON() };
      }), errors);
      throw error;
    }
  };
  const row = page.locator('.ace-file-tree [data-desktop-file-path="src/deep/target.js"]');
  const activePath = () => page.locator('.ace-preview-details-tab[aria-selected="true"]').getAttribute('data-desktop-preview-tab-path');
  const assertVisibleSelected = async () => {
    assert.equal(await row.getAttribute('data-desktop-file-selected'), 'true');
    assert.equal(await row.evaluate(e => {
      const r = e.getBoundingClientRect(), p = e.closest('.ace-file-tree').getBoundingClientRect();
      return r.top >= p.top && r.bottom <= p.bottom && p.width > 0;
    }), true);
  };
  const menuLocate = async target => {
    await target.click({ button: 'right' });
    await page.getByRole('menuitem', { name: /在文件列表展示/ }).click();
  };
  const query = webapp ? '?ace_webapp=1' : process.argv.includes('--desktop') ? '?desktop' : '';
  await page.goto(`http://127.0.0.1:${server.httpServer.address().port}/${query}`, { waitUntil: 'commit' });
  await page.locator('.ace-sidebar-session-title-button').filter({ hasText: session.title }).first().click();
  const transcript = page.locator('[data-conversation-find-root]');
  if (webapp) {
    const revealed = page.waitForResponse(response => response.url().endsWith('/api/open-in-explorer'));
    await transcript.locator('a[data-file-path$=".unknown"]').press('Space');
    await revealed;
    assert.deepEqual(explorerRequests, ['D:\\outside\\data.unknown']);
    assert.equal(await page.locator('.ace-preview-details-tab').count(), 0);
    console.log('[pass] compatibility mode reveals through the daemon without opening Details');
  }
  await transcript.getByText('target.js', { exact: true }).click();
  await page.locator('[data-desktop-preview-path="src/deep/target.js"]').waitFor();
  const quote = page.getByRole('button', { name: '添加批注', exact: true });
  const composer = page.locator('[data-main-composer="true"]');
  const referenceTag = composer.getByText(/^target\.js(?::1)?$/);
  const confirmQuote = async action => {
    await action.waitFor();
    assert.equal(await referenceTag.count(), 0, 'the menu alone does not add a reference');
    await action.click();
    await page.locator('.ace-selection-action-popover textarea').press('Enter');
    await referenceTag.waitFor();
    await composer.getByRole('button', { name: '移除引用上下文', exact: true }).click();
    await referenceTag.waitFor({ state: 'detached' });
  };
  if (process.argv.includes('--desktop')) {
    const editor = page.locator('[data-ace-editable-preview-text]');
    await editor.fill('export const draft = 99;\n');
    await transcript.locator('a[data-file-path$=".ZIP"]').click();
    await page.waitForFunction(() => window.revealed.length >= 1);
    await transcript.locator('a[data-file-path$=".unknown"]').press('Enter');
    await page.waitForFunction(() => window.revealed.length >= 2);
    assert.deepEqual(await page.evaluate(() => window.revealed),
      ['C:\\fixture\\out\\安装包.ZIP', 'D:\\outside\\data.unknown']);
    assert.deepEqual(explorerRequests, []);
    assert.equal(await activePath(), 'src/deep/target.js');
    assert.equal(await page.locator('.ace-preview-details-tab').count(), 1);
    assert.equal(await page.getByRole('dialog').filter({ hasText: '有未保存的修改' }).count(), 0);
    assert.equal(await editor.inputValue(), 'export const draft = 99;\n');
    console.log('[pass] transcript click and Enter reveal each binary once without displacing the draft');
    // 原位置不在、退到上级文件夹时要说明;打不开时说清原因,并能把路径复制走。
    const binaryLink = transcript.locator('a[data-file-path$=".ZIP"]');
    await page.evaluate(() => {
      window.aceDesktop_openInExplorer = async () => ({ ok: true, path: 'C:/fixture', fallback: 'missing' });
      window.aceDesktop_writeClipboardText = async text => { window.copiedText = text; return { ok: true }; };
    });
    await binaryLink.click();
    await page.getByRole('status').filter({ hasText: '原位置已不存在，已打开最近的上级文件夹' }).waitFor();
    await page.evaluate(() => {
      window.aceDesktop_openInExplorer = async () => JSON.stringify({ ok: false, code: 'not_found', error: 'english detail' });
    });
    await binaryLink.click();
    const failure = page.getByRole('status').filter({ hasText: '无法打开：原位置和它的上级文件夹都已不存在' });
    await failure.getByRole('button', { name: '复制路径', exact: true }).click();
    await page.waitForFunction(() => window.copiedText === 'C:\\fixture\\out\\安装包.ZIP');
    await failure.waitFor({ state: 'detached' });
    assert.deepEqual(explorerRequests, []);
    console.log('[pass] fallback and failure messages explain what happened and offer the path');
    await editor.press('Control+Home');
    await editor.press('Shift+ArrowRight');
    await confirmQuote(quote);
    await page.keyboard.press('Control+BracketLeft');
    await waitPulse(0);
    assert.equal(await editor.inputValue(), 'export const draft = 99;\n');
    // 点右侧另一行会替换当前文件。取消后原草稿、页签和文件树选中行保持不变。
    const dialog = page.getByRole('dialog').filter({ hasText: '有未保存的修改' });
    const otherRow = page.locator('.ace-file-tree [data-desktop-file-path="other.js"]');
    await otherRow.click();
    await dialog.getByRole('button', { name: '取消', exact: true }).click();
    assert.equal(await activePath(), 'src/deep/target.js');
    assert.equal(await page.locator('.ace-preview-details-tab').count(), 1);
    assert.equal(await editor.inputValue(), 'export const draft = 99;\n');
    assert.equal(await row.getAttribute('data-desktop-file-selected'), 'true');
    assert.equal(await otherRow.getAttribute('data-file-multi-selected'), null);

    // 显式新增文件页签后,两份草稿可以同时存在。
    const first = page.locator('[data-desktop-preview-tab-path="src/deep/target.js"]');
    const second = page.locator('[data-desktop-preview-tab-path="other.js"]');
    await page.getByRole('button', { name: '新标签页', exact: true }).click();
    await page.locator('.ace-preview-newtab').getByRole('button', { name: '文件' }).click();
    await page.locator('.ace-preview-files-empty').waitFor();
    await otherRow.click();
    await second.waitFor();
    assert.equal(await page.locator('.ace-preview-details-tab').count(), 2);
    await editor.fill('export const other = 7;\n');
    await first.hover();
    assert.equal(await first.locator('.ace-preview-details-tab-close').count(), 0);
    assert.equal(await first.locator('.ace-preview-details-tab-dirty-dot').count(), 1);
    await first.click();
    assert.equal(await editor.inputValue(), 'export const draft = 99;\n');
    await second.click();
    assert.equal(await editor.inputValue(), 'export const other = 7;\n');
    const close = second.locator('.ace-preview-details-tab-close');
    await close.click();
    await dialog.getByRole('button', { name: '取消', exact: true }).click();
    assert.equal(await editor.inputValue(), 'export const other = 7;\n');
    // 在第二个页签换文件,只处理它的草稿。
    await page.locator('.ace-file-tree [data-desktop-file-path="src/deep/a00.js"]').click();
    await dialog.getByRole('button', { name: '不保存', exact: true }).click();
    await second.waitFor({ state: 'detached' });
    assert.equal(await activePath(), 'src/deep/a00.js');
    assert.equal(await page.locator('.ace-preview-details-tab').count(), 2);
    await page.locator('[data-desktop-preview-tab-path="src/deep/a00.js"] .ace-preview-details-tab-close').click();
    await first.waitFor();
    assert.equal(await editor.inputValue(), 'export const draft = 99;\n');
    await editor.fill('export const answer = 42;\n');
    console.log('[pass] right-hand file navigation replaces only the current tab; new file cards preserve other drafts');
  } else {
    const line = page.locator('.ace-line-code[data-source-line="1"]');
    const bounds = await line.evaluate(cell => {
      const range = document.createRange();
      range.selectNodeContents(cell);
      return range.getBoundingClientRect().toJSON();
    });
    const y = bounds.top + bounds.height / 2;
    const dragLine = async () => {
      await page.mouse.move(bounds.left + 1, y);
      await page.mouse.down();
      await page.mouse.move(bounds.right - 1, y, { steps: 10 });
    };
    await dragLine();
    await page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
    assert.ok(await page.evaluate(() => !!window.getSelection().toString().trim()));
    assert.equal(await referenceTag.count(), 0, 'dragging leaves the composer empty');
    await page.mouse.up();
    await confirmQuote(quote);
    await dragLine();
    await page.mouse.up();
    await quote.waitFor();
    await page.mouse.click(bounds.left + bounds.width / 2, y, { button: 'right' });
    await confirmQuote(page.getByRole('menuitem', { name: '添加批注', exact: true }));
  }
  // Start from a collapsed list (the file tree lives inside the file tab), with no loaded parents.
  await page.locator('.ace-preview-details-actions').getByRole('button', { name: '收起列表', exact: true }).click();
  await page.waitForFunction(() => !document.querySelector('.ace-preview-details-list:not([hidden])'));
  const initialPulseCount = await count();
  await page.keyboard.press('Control+BracketLeft');
  await waitPulse(initialPulseCount);
  await assertVisibleSelected();
  assert.equal(await activePath(), 'src/deep/target.js');
  assert.ok(directories.includes('src') && directories.includes('src/deep'));
  assert.equal(directories.includes('src/deep/target.js'), false);
  const motion = await row.locator('.ace-file-leaf-content').evaluate(e => {
    const animation = e.getAnimations()[0]; animation.pause(); animation.currentTime = 210;
    return getComputedStyle(e).transform;
  });
  assert.notEqual(motion, 'none'); assert.notEqual(motion, 'matrix(1, 0, 0, 1, 0, 0)');
  await page.screenshot({ path: path.join(output, 'locate-highlight.png') });
  let before = await count();
  await page.keyboard.press('Control+BracketLeft'); await waitPulse(before); await assertVisibleSelected();
  console.log('[pass] shortcut opens list, lazily expands parents, scrolls/selects and restarts visible scale highlight');

  // Right-click the file tab while another tab is in front: the tree lives in the file tab,
  // so locating brings that tab forward with its file still open.
  const targetTab = page.locator('.ace-preview-details-tab[data-desktop-preview-tab-path="src/deep/target.js"]');
  await page.getByRole('button', { name: '新标签页', exact: true }).click();
  await page.locator('.ace-preview-newtab').waitFor();
  assert.equal(await page.locator('.ace-preview-details-list:visible').count(), 0);
  before = await count(); await menuLocate(targetTab); await waitPulse(before);
  await assertVisibleSelected(); assert.equal(await activePath(), 'src/deep/target.js');
  console.log('[pass] file tab context menu locates its file and brings the tab with its tree forward');

  // Content menu, repeated requests, and reduced-motion feedback.
  await targetTab.click();
  before = await count();
  await menuLocate(page.locator('[data-desktop-preview-path="src/deep/target.js"]').first());
  await waitPulse(before); await assertVisibleSelected();
  await page.emulateMedia({ reducedMotion: 'reduce' });
  before = await count(); await page.keyboard.press('Control+BracketLeft'); await waitPulse(before);
  assert.equal(await row.locator('.ace-file-leaf-content').evaluate(e => getComputedStyle(e).animationName), 'none');
  await page.waitForFunction(() => !document.querySelector('.ace-file-locate-highlight'));
  assert.equal(await row.getAttribute('data-desktop-file-selected'), 'true');
  // Ordinary selection changes must not replay a consumed explicit reveal.
  before = await count();
  await page.locator('.ace-file-tree [data-desktop-file-path="other.js"]').click();
  await row.click();
  await page.waitForTimeout(100);
  assert.equal(await count(), before);
  console.log('[pass] content menu and reduced motion retain feedback and final selection');

  // 目标在默认不列的目录里(`.` 开头、build 这类):只露出通往它的那一条,同级的隐藏项不出来,
  // 刷新文件列表后也还在。
  const treeRow = p => page.locator(`.ace-file-tree [data-desktop-file-path="${p}"]`);
  const waitRevealed = p => page.waitForFunction(path => {
    const tree = document.querySelector('.ace-file-tree');
    const found = tree && [...tree.querySelectorAll('[data-desktop-file-path]')]
      .find(e => e.getAttribute('data-desktop-file-path') === path);
    if (!found || found.getAttribute('data-desktop-file-selected') !== 'true') return false;
    const r = found.getBoundingClientRect(), t = tree.getBoundingClientRect();
    return r.top >= t.top && r.bottom <= t.bottom && t.width > 0;
  }, p);
  const locateFromLink = async (name, p) => {
    await transcript.getByText(name, { exact: true }).click();
    await page.locator(`[data-desktop-preview-path="${p}"]`).first().waitFor();
    await page.keyboard.press('Control+BracketLeft');
    await waitRevealed(p);
  };
  await locateFromLink('check.py', '.acecode/tmp/run/check.py');
  await locateFromLink('out.txt', 'src/build/out.txt');
  const hiddenSiblings = async () => ({
    git: await treeRow('.git').count(), env: await treeRow('.env').count(), lock: await treeRow('.acecode/.lock').count(),
  });
  assert.deepEqual(await hiddenSiblings(), { git: 0, env: 0, lock: 0 });
  const requestsBeforeRefresh = directories.length;
  await page.getByRole('button', { name: '刷新文件列表', exact: true }).click();
  for (let i = 0; i < 60 && !directories.slice(requestsBeforeRefresh).includes(''); i += 1) {
    await new Promise(resolve => setTimeout(resolve, 50));
  }
  await new Promise(resolve => setTimeout(resolve, 300));
  assert.ok(directories.slice(requestsBeforeRefresh).includes(''), 'refresh reloads the root');
  assert.equal(await treeRow('.acecode/tmp/run/check.py').count(), 1);
  assert.equal(await treeRow('src/build/out.txt').count(), 1);
  assert.deepEqual(await hiddenSiblings(), { git: 0, env: 0, lock: 0 });
  console.log('[pass] hidden and build-output ancestors open only along the located path and survive a refresh');

  // 父目录列出之后才新建的目录:全部折叠后再定位,父目录要重新列出,否则停在缓存里那一层。
  await page.getByRole('button', { name: '全部折叠文件树', exact: true }).click();
  fixtureDirs.get('src').push(['later', 'dir']);
  fixtureDirs.set('src/later', [['inner', 'dir']]);
  fixtureDirs.set('src/later/inner', [['created.js', 'file']]);
  await locateFromLink('created.js', 'src/later/inner/created.js');
  console.log('[pass] folders created after their parent was listed are found when locating');

  // External files must not change the collapsed list, selection, or scroll.
  await transcript.getByText('outside.js', { exact: true }).click();
  await page.locator('.ace-preview-details-actions').getByRole('button', { name: '收起列表', exact: true }).click();
  await page.waitForFunction(() => !document.querySelector('.ace-preview-details-list:not([hidden])'));
  const state = () => page.evaluate(() => ({ collapsed: document.querySelector('.ace-preview-details-list')?.hidden,
    selected: document.querySelector('.ace-file-tree [data-desktop-file-selected="true"]')?.dataset.desktopFilePath,
    scroll: document.querySelector('.ace-file-tree')?.scrollTop, animations: window.locateAnimations.length }));
  const prior = await state();
  await page.keyboard.press('Control+BracketLeft');
  await menuLocate(page.locator('.ace-preview-details-tab[aria-selected="true"]'));
  await page.waitForTimeout(150);
  assert.deepEqual(await state(), prior);
  assert.equal(await page.getByText('操作不可用', { exact: true }).count(), 0);
  console.log('[pass] outside-workspace shortcut and menu have no side effects');

  // Narrow layout uses the existing right popup and can reveal its list.
  await page.setViewportSize({ width: 600, height: 900 });
  await page.waitForTimeout(350);
  const rightToggle = page.locator('[data-sidebar-toggle="right"]');
  if (await rightToggle.getAttribute('aria-expanded') !== 'true') await rightToggle.click();
  await transcript.getByText('target.js', { exact: true }).click();
  await page.locator('[data-desktop-preview-path="src/deep/target.js"]').waitFor();
  before = await count(); await page.keyboard.press('Control+BracketLeft'); await waitPulse(before);
  await assertVisibleSelected();
  assert.equal(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth), true);
  await page.screenshot({ path: path.join(output, 'locate-narrow.png') });
  console.log('[pass] narrow layout reveals the selected row without page overflow');
  assert.deepEqual(errors, []);
  console.log(`Screenshots: ${output}`);
} finally {
  await browser?.close();
  await server.close();
}
