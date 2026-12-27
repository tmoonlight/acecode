import assert from 'node:assert/strict';
import { mkdir, mkdtemp } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer } from 'vite';

const web = fileURLToPath(new URL('../', import.meta.url));
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const output = process.env.ACE_VISION_ARTIFACTS || await mkdtemp(path.join(os.tmpdir(), 'ace-vision-settings-'));
await mkdir(output, { recursive: true });
const entry = `
import React, { useState } from 'react';
import { createRoot } from 'react-dom/client';
import { SettingsPage } from '/src/components/SettingsPage.jsx';
import { ThemeProvider } from '/src/theme.jsx';
import { i18n } from '/src/i18n/index.js';
import '/src/styles/globals.css';
function App() {
  const [open, setOpen] = useState(true);
  window.fixture = { open: () => setOpen(true), locale: (lang) => i18n.changeLanguage(lang) };
  return open && <SettingsPage initialNavKey="general" onClose={() => setOpen(false)} health={{}} office={{}}/>;
}
createRoot(document.getElementById('root')).render(<ThemeProvider><App/></ThemeProvider>);
`;
const fixture = '/__vision-settings.jsx';
const virtual = path.join(web, fixture).replaceAll('\\', '/');
const server = await createServer({
  root: web, server: { host: '127.0.0.1', port: 0, open: false, hmr: false },
  plugins: [{
    name: 'vision-settings-fixture', enforce: 'pre',
    resolveId: (id) => id === fixture ? virtual : undefined,
    load: (id) => id.replaceAll('\\', '/') === virtual ? entry : undefined,
    configureServer(vite) {
      vite.middlewares.use('/vision-settings', async (_req, res) => {
        res.setHeader('Content-Type', 'text/html');
        res.end(await vite.transformIndexHtml('/vision-settings', `<!doctype html>
          <html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width">
          <body><div id="root"></div><script type="module" src="${fixture}"></script></body></html>`));
      });
    },
  }],
});
let browser;
try {
  await server.listen();
  const origin = server.resolvedUrls.local[0];
  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE });
  for (const initial of [true, false]) {
    const page = await browser.newPage({ locale: 'zh-CN', viewport: { width: 1280, height: 900 } });
    const errors = [];
    page.on('pageerror', (error) => errors.push(error.message));
    let enabled = initial;
    let fail = false;
    const writes = [];
    await page.route('**/*', async (route) => {
      const request = route.request();
      if (!request.url().startsWith(origin)) return route.abort();
      const url = new URL(request.url());
      if (!url.pathname.startsWith('/api/')) return route.continue();
      if (url.pathname !== '/api/config/vision-subagent') return route.fulfill({ json: {} });
      if (request.method() === 'PUT') {
        const next = request.postDataJSON().enabled;
        writes.push(next);
        if (fail) return route.fulfill({ status: 500, json: { error: 'CONFIG_FAILED' } });
        enabled = next;
      }
      return route.fulfill({ json: { enabled } });
    });
    await page.goto(origin + 'vision-settings');
    const panel = page.locator('.ace-settings-content');
    const toggle = panel.getByRole('switch', { name: '子代理识图', exact: true });
    const help = panel.locator('[aria-label="子代理识图帮助"]');
    const tip = help.getByRole('tooltip');
    const ready = () => panel.locator('[role=switch][aria-label="子代理识图"]:enabled').waitFor();
    await ready();
    assert.equal(await toggle.isChecked(), initial);
    await toggle.evaluate((node) => node.scrollIntoView({ block: 'center' }));
    await help.hover();
    await tip.waitFor();
    assert.equal(await tip.innerText(), '当当前模型不支持视觉时询问其他支持视觉的模型。');
    const title = await panel.getByText('子代理识图', { exact: true }).boundingBox();
    const previous = await panel.getByText('压缩图片', { exact: true }).boundingBox();
    assert.equal(title.x, previous.x);
    assert.ok((await help.boundingBox()).x > title.x + title.width);
    await page.screenshot({ path: path.join(output, initial ? 'enabled.png' : 'disabled.png'), animations: 'disabled' });
    await toggle.click();
    await page.getByRole('button', { name: '关闭', exact: true }).click();
    await panel.waitFor({ state: 'detached' });
    await page.evaluate(() => window.fixture.open());
    await ready();
    assert.equal(await toggle.isChecked(), !initial);
    fail = true;
    await toggle.press('Space');
    const alert = panel.getByRole('alert').filter({ hasText: '保存子代理识图设置失败' });
    await alert.waitFor();
    assert.equal(await toggle.isChecked(), initial);
    fail = false;
    await alert.getByRole('button', { name: '重试' }).click();
    await alert.waitFor({ state: 'detached' });
    await panel.locator('[aria-busy=false]').filter({ has: page.locator('[aria-label="子代理识图"]') }).first().waitFor();
    assert.deepEqual(writes, [!initial, initial, initial]);
    assert.equal(enabled, initial);
    await page.setViewportSize({ width: 390, height: 780 });
    await page.locator('.ace-settings-narrow-bar').or(page.locator('.ace-settings-nav:visible')).first()
      .waitFor({ state: 'attached' });
    const general = page.getByRole('button', { name: '常规', exact: true });
    if (await general.isVisible()) await general.click();
    await toggle.focus();
    await page.keyboard.press('Shift+Tab');
    await tip.waitFor();
    const box = await tip.boundingBox();
    assert.ok(box.x >= 0 && box.x + box.width <= 390);
    await page.evaluate(() => window.fixture.locale('en-US'));
    await panel.getByRole('switch', { name: 'Vision subagent', exact: true }).waitFor();
    assert.deepEqual(errors, []);
    await page.close();
  }
  console.log('Vision subagent settings passed', output);
} finally {
  await browser?.close();
  await server.close();
}
