import assert from 'node:assert/strict';
import os from 'node:os';
import path from 'node:path';
import { mkdtemp } from 'node:fs/promises';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer } from 'vite';

const web = fileURLToPath(new URL('../', import.meta.url));
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const output = await mkdtemp(path.join(os.tmpdir(), 'ace-plugin-management-'));
const server = await createServer({ root: web, cacheDir: path.join(output, 'vite-cache'),
  logLevel: 'error', server: { host: '127.0.0.1', port: 0, hmr: false } });
const workspace = { name: 'Demo', hash: 'demo', cwd: 'C:/demo' };
const local = { name: 'local', displayName: 'Local plugin', version: '1', enabled: true, icon: 'v1' };
const official = { name: 'official', displayName: 'Official plugin', key: 'official-key', hasIcon: true, components: { hooks: ['Stop'], mcp: ['demo'] } };
// 图标文件坏了:接口照常返回,内容不是图片。页面要退回插头。
const imported = { name: 'imported', displayName: 'Imported plugin', icon: 'v1' };
const PNG = Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==', 'base64');
let iconReads = 0;
const catalogIconReads = [];
let openIconGate;
const iconGate = new Promise((resolve) => { openIconGate = resolve; });
const installed = new Map();
const errors = [];
let browser;
try {
  await server.listen();
  browser = await chromium.launch({ executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const page = await browser.newPage({ viewport: { width: 1440, height: 900 } });
  page.on('pageerror', (err) => errors.push(err.message));
  await page.addInitScript(() => localStorage.setItem('ace.locale', 'zh-CN'));
  await page.routeWebSocket('**/*', () => {});
  await page.route('**/api/**', async (route) => {
    const url = new URL(route.request().url());
    if (url.pathname.startsWith('/api/plugins/catalog/') && url.pathname.endsWith('/icon')) {
      catalogIconReads.push(url.pathname);
      await iconGate;
      await route.fulfill({ contentType: 'image/png', body: PNG });
      return;
    }
    if (url.pathname === '/api/plugins/official/icon') {
      await route.fulfill({ contentType: 'image/png', body: PNG });
      return;
    }
    if (url.pathname === '/api/plugins/local/icon') {
      assert.equal(url.searchParams.get('v'), local.icon);
      iconReads += 1;
      await route.fulfill({ contentType: 'image/png', body: PNG });
      return;
    }
    if (url.pathname === '/api/plugins/imported/icon') {
      await route.fulfill({ contentType: 'image/png', body: 'not an image' });
      return;
    }
    let data = {};
    switch (url.pathname) {
      case '/api/health': data = { status: 'ok', version: 'fixture', cwd: workspace.cwd }; break;
      case '/api/workspaces': data = [workspace]; break;
      case '/api/plugins': {
        const scoped = url.searchParams.get('workspace') === workspace.hash;
        data = {
          plugins: Array.from(installed.values(), (p) => scoped && p.name === local.name
            ? { ...p, userEnabled: true, enabled: false, projectEnabled: false, enabledSource: 'project' } : p),
          workspace: scoped ? { missing: installed.has(local.name) ? [] : [local.name] } : null,
        };
        break;
      }
      case '/api/plugins/catalog': data = { plugins: [
        { ...official, installed: installed.has(official.name) },
        { name: local.name, key: 'same-name', displayName: 'Another plugin', installed: installed.has(local.name) },
      ] }; break;
      case '/api/plugins/catalog/official-key/install':
        installed.set(official.name, { ...official, source: { type: 'official' }, icon: 'local-version' });
        data = { plugin: installed.get(official.name) };
        break;
      case '/api/fs/roots': data = { home: workspace.cwd, quick: [], roots: [], workspaces: [] }; break;
      case '/api/fs/list':
        data = { path: workspace.cwd, entries: [{ name: 'plugin.zip', path: workspace.cwd + '/plugin.zip', kind: 'file' }] };
        break;
      case '/api/plugins/inspect':
      case '/api/plugins/install':
        assert.equal(route.request().postDataJSON().path, workspace.cwd + '/plugin.zip');
        if (url.pathname.endsWith('/install')) installed.set(local.name, local);
        data = { plugin: local };
        break;
      case '/api/plugins/claude': data = { plugins: [{ id: 'demo@fixture', exists: true }] }; break;
      case '/api/plugins/claude/import':
        assert.deepEqual(route.request().postDataJSON().ids, ['demo@fixture']);
        installed.set(imported.name, imported);
        data = { results: [{ ok: true, plugin: imported }] };
        break;
      case '/api/config/connectors': data = { connectors: [{ id: 'legacy', name: 'Legacy', enabled: true }] }; break;
      default:
        if (url.pathname.includes('onboarding')) data = { dismissed: true, completed: true };
        else if (url.pathname.endsWith('/sessions')) data = { sessions: [] };
    }
    await route.fulfill({ json: data });
  });
  await page.goto(`http://127.0.0.1:${server.httpServer.address().port}/`);
  const button = (root, name) => root.getByRole('button', { name, exact: true });
  const main = page.locator('[data-plugins-page]');
  const settings = page.locator('[data-settings-window]');
  const content = settings.locator('.ace-settings-content');
  const addMenu = page.getByRole('menu', { name: '添加插件' });
  const openAdd = async (root) => {
    await button(root, '添加').click();
    assert.deepEqual(await addMenu.getByRole('menuitem').allTextContents(), ['上传插件', '用对话创建', '从 Claude Code 导入']);
  };
  const row = (root, name) => root.locator(`[data-plugin-row="${name}"]`);
  const card = (root, name) => root.locator(`[data-catalog-card="${name}"]`);
  const iconUrl = async (root) => root.locator('img[data-plugin-icon]').evaluate(async (img) => {
    await img.decode();
    return img.naturalWidth === 1 ? img.src : '';
  });

  await button(page, '插件').click();
  // 图标还没取到时只有底块,不画插头;没有图标的画插头。列表里的图标边长 42px。
  const iconBox = (root) => root.locator('> span').first();
  const sizeOf = (locator) => locator.evaluate((node) => [node.offsetWidth, node.offsetHeight]);
  await iconBox(card(main, local.name)).locator('svg, img, i, span').first().waitFor();
  assert.equal(await iconBox(card(main, official.name)).locator('> *').count(), 0);
  assert.deepEqual(await sizeOf(iconBox(card(main, official.name))), [42, 42]);
  assert.deepEqual(await sizeOf(iconBox(card(main, local.name))), [42, 42]);
  openIconGate();
  await card(main, official.name).locator('img[data-plugin-icon]').waitFor();
  assert.deepEqual(await sizeOf(card(main, official.name).locator('img[data-plugin-icon]')), [42, 42]);
  const beforeInstall = await iconUrl(card(main, official.name));
  assert.match(beforeInstall, /^blob:/);
  await openAdd(main);
  await page.keyboard.press('Escape');
  await page.keyboard.press('ControlOrMeta+,');
  await button(settings, '插件').click();
  await content.getByText('还没有安装插件').waitFor();
  assert.equal(await iconUrl(card(content, official.name)), beforeInstall);
  await openAdd(content);
  await addMenu.getByText('上传插件').click();
  const upload = page.getByRole('dialog', { name: '上传插件' });
  await button(upload, '取消').click();

  const scope = content.getByRole('combobox', { name: '插件配置范围' });
  await scope.selectOption(workspace.hash);
  await content.getByText(/这个工作区启用了未安装的插件/).waitFor();
  await openAdd(content);
  await addMenu.getByText('上传插件').click();
  await button(upload, '浏览').click();
  await page.getByRole('menuitem', { name: '.zip 文件' }).click();
  const picker = page.getByRole('dialog', { name: '打开文件' });
  await picker.getByRole('option', { name: /plugin.zip/ }).dblclick();
  await upload.getByText(local.displayName).waitFor();
  await button(upload, '安装').click();
  await button(row(content, local.name), '启用').waitFor();
  assert.equal(await scope.inputValue(), workspace.hash);
  assert.equal(await content.getByText(/这个工作区启用了未安装的插件/).count(), 0);
  await content.getByRole('switch', { name: 'Legacy' }).waitFor();
  await openAdd(content);
  await addMenu.getByText('从 Claude Code 导入').click();
  const importer = page.getByRole('dialog', { name: '从 Claude Code 导入' });
  await importer.getByRole('checkbox').check();
  await button(importer, '导入').click();
  await row(content, imported.name).waitFor();

  await button(content, '查看 Official plugin').click();
  const detail = content.locator('[data-plugin-detail="official"]');
  assert.equal(await iconUrl(detail), beforeInstall);
  assert.deepEqual(await sizeOf(detail.locator('img[data-plugin-icon]')), [66, 66]);
  assert.deepEqual(catalogIconReads, ['/api/plugins/catalog/official-key/icon']);
  await button(content, '添加').click();
  const confirm = page.getByRole('dialog', { name: /安装 Official plugin/ });
  assert.equal(installed.has(official.name), false);
  await button(confirm, '安装').click();
  await content.getByRole('switch', { name: '启用 Official plugin' }).waitFor();
  const installedIcon = await iconUrl(detail);
  assert.match(installedIcon, /^blob:/);
  assert.notEqual(installedIcon, beforeInstall);
  await button(settings, '关闭').click();
  await settings.waitFor({ state: 'detached' });
  await row(main, local.name).waitFor();
  assert.equal(await row(main, local.name).getByText('已停用').count(), 0);
  await row(main, imported.name).waitFor();
  // 自带图标:设置页里取过一次,主页面直接用同一张;坏图和没有图标的都画插头。
  const own = row(main, local.name).locator('img[data-plugin-icon="local"]');
  await own.waitFor();
  assert.ok(await own.evaluate((img) => img.complete && img.naturalWidth === 1));
  assert.equal(iconReads, 1);
  await row(main, imported.name).locator('img[data-plugin-icon]').waitFor({ state: 'detached' });
  assert.equal(await iconUrl(row(main, official.name)), installedIcon);
  assert.equal(await card(main, local.name).locator('img[data-plugin-icon]').count(), 0);
  await main.getByRole('img', { name: '已添加 Official plugin' }).waitFor();

  // 旧工坊复用官方安装包的图标。换包时重新请求目录图，已安装行仍用原图。
  official.hasIcon = false;
  await button(main, '刷新').click();
  await card(main, official.name).locator(`img[src="${installedIcon}"]`).waitFor();
  assert.equal(catalogIconReads.length, 1);
  official.hasIcon = true;
  official.key = 'updated-key';
  await button(main, '刷新').click();
  await card(main, official.name).locator(`img:not([src="${installedIcon}"])`).waitFor();
  assert.notEqual(await iconUrl(card(main, official.name)), beforeInstall);
  assert.equal(await iconUrl(row(main, official.name)), installedIcon);
  assert.deepEqual(catalogIconReads, ['/api/plugins/catalog/official-key/icon', '/api/plugins/catalog/updated-key/icon']);

  await page.keyboard.press('ControlOrMeta+,');
  await button(settings, '插件').click();
  await openAdd(content);
  await addMenu.getByText('用对话创建').click();
  await settings.waitFor({ state: 'detached' });
  await page.locator('[data-main-composer] [contenteditable="true"]').filter({ hasText: '帮我创建一个新插件' }).waitFor();
  assert.deepEqual(errors, []);
  console.log('Plugin management passed: both menus, ZIP picker, scoped install, import, catalog confirmation, synchronized views, plugin icons and chat draft.');
} finally {
  await browser?.close();
  await server.close();
}
