// 幻灯片编辑器缩略图栏的真浏览器验收:多选、整块拖动、剪贴板、跨文件粘贴整页。
// 启动方式和环境变量见 test-slide-editor.mjs 开头;不在 pnpm test 里。
import fs from 'node:fs';
import path from 'node:path';
import { deck, keep, runSlideChecks, sample, workspace } from './slide-fixture.mjs';

fs.copyFileSync(sample, path.join(workspace, '来源.pptx'));

await runSlideChecks(async ({ page, check, open, daemonPort, TOKEN }) => {
  page.on('response', async (response) => { // 后台没做成时把原因留在输出里
    if (response.status() >= 400 && response.url().includes('/api/slides/')) console.log('refused', response.status(), response.url().slice(0, 160), await response.text().catch(() => ''));
  });
  page.on('requestfailed', (request) => { if (request.url().includes('/api/slides/')) console.log('request failed', request.url().slice(0, 160), request.failure()?.errorText); });
  const made = await (await fetch(`http://127.0.0.1:${daemonPort}/api/slides/new`, {
    method: 'POST', headers: { 'X-ACECode-Token': TOKEN, 'Content-Type': 'application/json' },
    body: JSON.stringify({ cwd: workspace, name: '另一份', theme: 'business' }),
  })).json();
  await open('演示.pptx');
  const store = (fn, arg) => page.evaluate(`(${fn})(window.store, ${JSON.stringify(arg ?? null)})`);
  const thumb = (number) => page.locator('.ace-slide-thumb').nth(number - 1);
  const picked = () => page.locator('.ace-slide-thumb[aria-selected="true"]').evaluateAll((items) => items.map((item) => Number(item.dataset.slideIndex) + 1));
  const ids = () => store('s=>s.snapshot.slides.map(x=>x.id)');
  const count = (n) => page.waitForFunction((wanted) => !window.store.busy && window.store.snapshot.slides.length === wanted, n);
  const idle = () => page.waitForFunction(() => !window.store.busy && !window.store.dirty && !window.store.saving && window.store.saveState === 'saved');
  const keepFile = async (name, file = deck) => { await idle(); if (keep) fs.copyFileSync(file, path.join(keep, `${name}.pptx`)); };
  const shot = async (name) => { if (keep) await page.screenshot({ path: path.join(keep, `${name}.png`) }); };
  const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);
  const menu = (name) => page.getByRole('menuitem', { name, exact: true });
  // 从第 from 页的中间拖到第 to 页的上半截(before)或下半截。
  const drag = async (from, to, { before = false, copy = false, heldFirst = false } = {}) => {
    await thumb(from).scrollIntoViewIfNeeded();
    const a = await thumb(from).boundingBox();
    await page.mouse.move(a.x + 80, a.y + a.height / 2);
    if (heldFirst) await page.keyboard.down('Control');
    await page.mouse.down();
    await page.mouse.move(a.x + 84, a.y + a.height / 2 + 10, { steps: 3 });
    const b = await thumb(to).boundingBox();
    await page.mouse.move(b.x + 80, b.y + (before ? 8 : b.height - 8), { steps: 6 });
    if (copy) await page.keyboard.down('Control');
    await shot(copy ? 'pages-drag-copy' : 'pages-drag');
    await page.mouse.up();
    if (copy || heldFirst) await page.keyboard.up('Control');
  };

  // ---- 多选 ----
  await thumb(2).click();
  await thumb(4).click({ modifiers: ['Shift'] });
  check('Shift+click picks a range', same(await picked(), [2, 3, 4]), await picked());
  await thumb(3).click({ modifiers: ['Control'] });
  check('Ctrl+click takes one out', same(await picked(), [2, 4]), await picked());
  await thumb(6).click({ modifiers: ['Control'] });
  check('Ctrl+click adds one and shows it', same(await picked(), [2, 4, 6]) && await store('s=>s.slideIndex') === 5, await picked());
  await shot('pages-picked');
  await thumb(4).click();
  check('a plain click on a picked slide leaves only that one', same(await picked(), [4]), await picked());
  await page.keyboard.press('Shift+ArrowDown');
  await page.keyboard.press('Shift+ArrowDown');
  await page.keyboard.press('Shift+ArrowUp');
  check('Shift+arrows grow and shrink the range', same(await picked(), [4, 5]), await picked());
  await page.keyboard.press('Control+a');
  check('Ctrl+A picks every slide, not the shapes', (await picked()).length === 6 && await store('s=>s.selection.length') === 0, await picked());
  await page.keyboard.press('Delete');
  check('the last slide cannot be deleted', await store('s=>s.snapshot.slides.length') === 6 && await page.getByText('至少要留一页').isVisible());

  // ---- 移动、复制一份、删除 ----
  const start = await ids();
  await thumb(1).click();
  await thumb(3).click({ modifiers: ['Control'] });
  await drag(3, 5);
  check('dragging one of them moves them all as a block', same(await ids(), [1, 3, 4, 0, 2, 5].map((i) => start[i])) && same(await picked(), [4, 5]), await picked());
  await page.keyboard.press('Control+z');
  check('one undo puts them all back', same(await ids(), start));
  await thumb(1).click();
  await page.keyboard.press('Control+ArrowDown');
  check('Ctrl+arrow moves a slide by one', same(await ids(), [1, 0, 2, 3, 4, 5].map((i) => start[i])));
  await page.keyboard.press('Control+Shift+ArrowDown');
  check('Ctrl+Shift+arrow moves it to the end', same(await ids(), [1, 2, 3, 4, 5, 0].map((i) => start[i])));
  await page.keyboard.press('Control+z');
  await page.keyboard.press('Control+z');
  await thumb(5).click();
  await thumb(6).click({ modifiers: ['Shift'] });
  await drag(5, 2, { before: true, copy: true });
  check('dropping with Ctrl held copies', await store('s=>s.snapshot.slides.length') === 8 && same(await picked(), [2, 3]), await picked());
  await keepFile('pages-drag-copy');
  await page.keyboard.press('Delete');
  check('Delete removes every picked slide', same(await ids(), start), await ids());
  await thumb(1).click();
  await drag(4, 6, { heldFirst: true });
  check('holding Ctrl from the start copies the slide under the pointer', await store('s=>s.snapshot.slides.length') === 7 && same(await picked(), [7]), await picked());
  await page.keyboard.press('Control+z');
  await thumb(3).click();
  await page.mouse.move(400, 400);
  await thumb(3).hover();
  await page.mouse.down();
  await page.mouse.move(80, 300, { steps: 5 });
  await page.keyboard.press('Escape');
  await page.mouse.up();
  check('Escape cancels a drag', same(await ids(), start));

  // ---- 同一份里的剪贴板 ----
  await thumb(1).click();
  await thumb(6).click({ modifiers: ['Control'] });
  await page.keyboard.press('Control+c');
  await thumb(3).click();
  await page.keyboard.press('Control+v');
  await count(8);
  await page.waitForFunction(() => window.store.pickedSlides.length === 2);
  check('copied slides are pasted after the current one and picked', same(await picked(), [4, 5]), await picked());
  check('the notes come along', await store('s=>s.snapshot.slides[3].notes===s.snapshot.slides[0].notes&&!!s.snapshot.slides[3].notes'));
  await keepFile('pages-paste');
  await page.keyboard.press('Control+x');
  check('cutting removes them', await store('s=>s.snapshot.slides.length') === 6);
  await page.keyboard.press('Control+v');
  await count(8);
  await page.keyboard.press('Control+z');
  await count(6);
  check('undo takes the pasted slides away', await store('s=>s.snapshot.slides.length') === 6);
  await page.keyboard.press('Control+y');
  await count(8);

  // ---- 右键菜单 ----
  await thumb(1).click();
  await thumb(2).click({ modifiers: ['Shift'] });
  await thumb(2).click({ button: 'right' });
  check('the menu keeps the picked slides', same(await picked(), [1, 2]), await picked());
  await shot('pages-menu');
  await menu('复制').click();
  check('the menu copy reaches the system clipboard', (await page.evaluate(() => navigator.clipboard.readText())).startsWith('acecode-slides:'));

  // ---- 换到另一份 ----
  await page.evaluate((file) => window.fixture.setPath(file), made.path);
  await page.waitForFunction((file) => window.store.path === file && window.store.status === 'ready', made.path);
  const other = path.join(workspace, made.path);
  await thumb(1).click();
  await page.keyboard.press('Control+v');
  await count(3);
  await page.waitForFunction(() => window.store.pickedSlides.length === 2);
  check('slides are pasted into another deck', same(await picked(), [2, 3]), await picked());
  const masters = () => store("s=>new Set(s.deck.handle.layouts().map(x=>x.masterPartPath??x.masterId??'')).size");
  const layouts = () => store('s=>s.deck.handle.layouts().length');
  check('they take the theme of that deck', await layouts() === 10, await layouts());
  await page.waitForTimeout(400);
  await shot('pages-other-theme');
  await keepFile('pages-other-theme', other);
  await thumb(3).click({ button: 'right' });
  await menu('粘贴并保留源格式').waitFor();
  check('both ways to paste are offered', await menu('粘贴并使用目标主题').isVisible() && await menu('粘贴并保留源格式').isVisible());
  await shot('pages-other-menu');
  await menu('粘贴并保留源格式').click();
  await count(5);
  check('keeping the source formatting brings its layouts', await layouts() === 12, [await layouts(), await masters()]);
  await page.waitForTimeout(400);
  await shot('pages-other-keep');
  await keepFile('pages-other-keep', other);
  await page.keyboard.press('Control+v');
  await count(7);
  check('the keyboard still works after the menu', await store('s=>s.snapshot.slides.length') === 7);

  // ---- 换回来 ----
  await page.keyboard.press('Control+a');
  await page.keyboard.press('Control+c');
  await page.evaluate(() => window.fixture.setPath('来源.pptx'));
  await page.waitForFunction(() => window.store.path === '来源.pptx' && window.store.status === 'ready');
  await thumb(6).click();
  await page.keyboard.press('Control+v');
  await count(13);
  await keepFile('pages-back', path.join(workspace, '来源.pptx'));

  // ---- 只读也能复制;失效的记号 ----
  await store('s=>{s.editable=false;s.emit()}');
  await thumb(2).click({ button: 'right' });
  await menu('复制').waitFor();
  check('a read-only deck offers copy but not cut or paste', await menu('复制').isVisible() && !await menu('剪切').isVisible() && !await menu('粘贴').isVisible());
  await page.keyboard.press('Escape');
  await store('s=>{s.editable=true;s.emit()}');
  await page.evaluate(() => navigator.clipboard.writeText('acecode-slides:gone'));
  await thumb(2).click();
  await page.keyboard.press('Control+v');
  check('a clipboard from before a reload is not pasted as text', await store('s=>s.snapshot.slides.length') === 13 && await store('s=>s.selection.length') === 0);
});
