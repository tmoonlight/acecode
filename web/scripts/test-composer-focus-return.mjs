// 菜单、对话框、全局搜索关掉后接着打字:字要接在原来的光标处、顺序不能反(「你好」不能变成「好你」)。
// 真浏览器 + 真实的输入框、弹出菜单和对话框组件,不需要 daemon。
// Run from web:  node scripts/test-composer-focus-return.mjs
// --baseline 用 HEAD 里的输入框组件跑,核对脚本确实抓得到问题。
// ACE_PLAYWRIGHT_MODULE / ACE_CHROMIUM_EXECUTABLE select optional browser tools.
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer, transformWithEsbuild } from 'vite';

const web = fileURLToPath(new URL('../', import.meta.url));
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const baseline = process.argv.includes('--baseline')
  ? execFileSync('git', ['show', 'HEAD:web/src/components/RichComposer.jsx'], { cwd: web, encoding: 'utf8' }) : '';
const entry = `
import React, {useRef, useState} from 'react';
import {createRoot} from 'react-dom/client';
import {RichComposer} from '/src/components/RichComposer.jsx';
import {AnchoredMenu} from '/src/components/AnchoredMenu.jsx';
import {Modal} from '/src/components/Modal.jsx';
import {SearchPalette} from '/src/components/SearchPalette.jsx';
import {clearPreviewSelection} from '/src/lib/inactiveSelection.js';
import '/src/styles/globals.css';
function App() {
  const composer = useRef(null);
  const anchor = useRef(null);
  const [value, setValue] = useState('');
  const [open, setOpen] = useState('');
  const [disabled, setDisabled] = useState(false);
  const [focused, setFocused] = useState(false);
  window.fixture = {composer, clearPreviewSelection, setValue, setDisabled, setOpen, focused};
  const close = () => setOpen('');
  // 与输入栏一致:点按钮不让输入框失去选区。
  const keep = (event) => event.preventDefault();
  return <main style={{padding:200}}>
    <div data-main-composer="true" onFocus={() => setFocused(true)} onBlur={() => setFocused(false)}>
      <RichComposer ref={composer} value={value} onChange={setValue} disabled={disabled}
        className="ace-rich-composer-input" style={{minHeight:80}} aria-label="Chat"/>
    </div>
    <button id="menu" ref={anchor} onMouseDown={keep} onClick={() => setOpen('menu')}>Menu</button>
    <button id="search" onMouseDown={keep} onClick={() => setOpen('search')}>Search menu</button>
    <button id="dialog" onMouseDown={keep} onClick={() => setOpen('dialog')}>Dialog</button>
    {(open === 'menu' || open === 'search') && <AnchoredMenu anchorRef={anchor} onClose={close} width={200}>
      {open === 'search' && <input data-menu-initial-focus aria-label="Search"/>}
      <button id="item" onClick={close}>Item</button></AnchoredMenu>}
    <button id="palette" onClick={() => setOpen('palette')}>Palette</button><textarea id="terminal"/>
    <SearchPalette open={open === 'palette'} onClose={close} onSelectSession={() => {}}/>
    {open === 'dialog' && <Modal onClose={close}><input aria-label="Field"/><button id="ok" onClick={close}>OK</button></Modal>}
  </main>;
}
createRoot(document.getElementById('root')).render(<App/>);
`;
const html = '<html><head><meta charset="UTF-8"/></head><body><div id="root"></div><script type="module" src="/@id/virtual:focus-return"></script></body></html>';
const server = await createServer({ root: web, logLevel: 'error', server: { host: '127.0.0.1', port: 0, hmr: false },
  plugins: [{ name: 'focus-return-fixture', enforce: 'pre',
    resolveId(id) { if (id === 'virtual:focus-return') return '\0virtual:focus-return'; },
    async load(id) {
      if (id === '\0virtual:focus-return') return (await transformWithEsbuild(entry, 'fixture.jsx', { loader: 'jsx' })).code;
      if (baseline && id.replaceAll('\\', '/').endsWith('/components/RichComposer.jsx')) return baseline;
    },
    configureServer(vite) { vite.middlewares.use('/focus-return', async (_req, res) => {
      res.setHeader('Content-Type', 'text/html'); res.end(await vite.transformIndexHtml('/focus-return', html));
    }); },
  }],
});
let browser;
let failed = 0;
try {
  await server.listen();
  browser = await chromium.launch({ headless: true, executablePath: process.env.ACE_CHROMIUM_EXECUTABLE || undefined });
  const page = await browser.newPage();
  page.setDefaultTimeout(10000);
  await page.route('**/api/**', (route) => route.fulfill({ json: { sessions: [], errors: [], progress: { scanned_projects: 0, total_projects: 0, complete: true } } }));
  const errors = [];
  page.on('pageerror', (error) => errors.push(String(error)));
  const cdp = await page.context().newCDPSession(page);
  const editor = page.locator('[data-ace-rich-composer]');
  const settle = () => page.waitForTimeout(150);
  const text = () => page.evaluate(() => fixture.composer.current.value);
  const ime = async (committed, pinyin) => {
    for (let end = 1; end <= pinyin.length; end += 1) {
      await cdp.send('Input.imeSetComposition', { text: pinyin.slice(0, end), selectionStart: end, selectionEnd: end });
    }
    await cdp.send('Input.insertText', { text: committed });
    await page.waitForTimeout(40);
  };
  const check = async (name, act) => {
    try { await act(); console.log(`[pass] ${name}`); } catch (error) {
      failed += 1;
      console.error(`[FAIL] ${name}: ${error.message.split('\n').slice(0, 6).join(' ')}`);
    }
  };
  const reset = async (draft) => {
    await page.goto(`http://127.0.0.1:${server.httpServer.address().port}/focus-return`);
    await editor.click();
    for (const [index, line] of draft.split('\n').entries()) {
      if (index) await page.keyboard.press('Shift+Enter');
      if (line) await page.keyboard.insertText(line);
    }
    await settle();
  };
  const typeAfter = async () => {
    await ime('你', 'ni');
    await ime('好', 'hao');
    for (const key of 'ab1') { await page.keyboard.type(key); await page.waitForTimeout(20); }
    await settle();
  };

  const closings = {
    '菜单选一项': async () => { await page.click('#menu'); await page.click('#item'); },
    '菜单按 Esc': async () => { await page.click('#menu'); await page.keyboard.press('Escape'); },
    '带搜索框的菜单按 Esc': async () => { await page.click('#search'); await page.keyboard.type('q'); await page.keyboard.press('Escape'); },
    '对话框用过输入框再确定': async () => { await page.click('#dialog'); await page.getByLabel('Field').click(); await page.keyboard.type('q'); await page.click('#ok'); },
  };
  for (const [name, close] of Object.entries(closings)) {
    for (const draft of ['', '草稿', '第一行\n第二行']) {
      await check(`${name},草稿 ${JSON.stringify(draft)}`, async () => {
        await reset(draft);
        await close();
        await settle();
        assert.equal(await page.evaluate(() => fixture.focused), true, '父组件也要知道焦点回来了');
        await typeAfter();
        assert.equal(await text(), `${draft}你好ab1`);
      });
    }
  }
  // 从按钮打开时焦点在按钮上,关掉后也回主输入框。
  const palette = page.locator('[data-search-palette]');
  const openPalette = async (from) => {
    if (from === 'button') await page.click('#palette');
    else await page.evaluate(() => fixture.setOpen('palette'));
    await settle();
    await page.keyboard.type('q');
  };
  const paletteClosings = {
    'Esc': () => page.keyboard.press('Escape'),
    '叉': () => palette.getByRole('button', { name: '关闭 (Esc)' }).click(),
    '点空白处': () => palette.click({ position: { x: 5, y: 5 } }),
    '再按一次快捷键': () => page.evaluate(() => fixture.setOpen('')),
  };
  for (const [name, close] of Object.entries(paletteClosings)) {
    for (const from of ['shortcut', 'button']) {
      await check(`全局搜索用${name}关掉(${from === 'button' ? '从按钮打开' : '快捷键打开'})`, async () => {
        await reset('草稿');
        await openPalette(from);
        await close();
        await settle();
        assert.equal(await palette.count(), 0);
        await typeAfter();
        assert.equal(await text(), '草稿你好ab1');
      });
    }
  }
  await check('关掉搜索的同时打开对话框,最后光标仍在原处', async () => {
    await reset('草稿');
    await openPalette('shortcut');
    await page.evaluate(() => fixture.setOpen('dialog'));
    await settle();
    assert.equal(await page.evaluate(() => !!document.activeElement.closest('[role="dialog"]')), true, '焦点在新开的对话框里');
    await page.keyboard.press('Escape');
    await settle();
    await typeAfter();
    assert.equal(await text(), '草稿你好ab1');
  });
  await check('打开搜索前在终端里,关掉后回终端', async () => {
    await reset('草稿');
    await page.click('#terminal');
    await openPalette('shortcut');
    await page.keyboard.press('Escape');
    await settle();
    await page.keyboard.type('ls');
    assert.equal(await page.locator('#terminal').inputValue(), 'ls');
    assert.equal(await text(), '草稿');
  });
  await check('光标在草稿中间时回到中间', async () => {
    await reset('前后');
    await page.keyboard.press('ArrowLeft');
    await settle();
    await closings['带搜索框的菜单按 Esc']();
    await settle();
    await typeAfter();
    assert.equal(await text(), '前你好ab1后');
  });
  await check('选中的文字关掉菜单后仍选中', async () => {
    await reset('旧内容');
    await page.keyboard.press('Control+a');
    await settle();
    await closings['带搜索框的菜单按 Esc']();
    await settle();
    await page.keyboard.type('1');
    await settle();
    assert.equal(await text(), '1');
  });
  await check('从别处点进草稿,光标在点击的位置', async () => {
    await reset('草稿文字');
    await page.click('#menu');
    await page.keyboard.press('Escape');
    await settle();
    await page.evaluate(() => document.activeElement.blur());
    await settle();
    const box = await editor.boundingBox();
    await page.mouse.click(box.x + 1, box.y + 10);
    await settle();
    await typeAfter();
    assert.equal(await text(), '你好ab1草稿文字');
  });
  await check('禁用期间丢了焦点,恢复后仍能聚焦', async () => {
    await reset('草稿');
    await page.evaluate(() => fixture.setDisabled(true));
    await settle();
    await page.evaluate(() => fixture.setDisabled(false));
    await settle();
    await page.evaluate(() => fixture.composer.current.focus());
    await settle();
    assert.equal(await editor.evaluate((node) => document.activeElement === node), true);
    await typeAfter();
    assert.equal(await text(), '草稿你好ab1');
  });
  await check('拼音还没选字就点发送,页面不报错', async () => {
    await reset('草稿');
    await cdp.send('Input.imeSetComposition', { text: 'n', selectionStart: 1, selectionEnd: 1 });
    await settle();
    // 与发送后的处理一致:清空草稿,再清掉文件预览里的选区。
    await page.evaluate(() => { fixture.setValue(''); fixture.clearPreviewSelection(); });
    await settle();
    assert.equal(await editor.count(), 1);
  });
  await check('没有页面错误', async () => assert.deepEqual(errors, []));
} finally { await browser?.close(); await server.close(); }
if (failed) process.exitCode = 1;
console.log(failed ? `${failed} failed` : 'passed');
