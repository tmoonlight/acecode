// 幻灯片编辑器的真浏览器验收:真 daemon(隔离的用户目录、桌面版托管模式)+ 假模型服务 + 真实的文件详情面板。
// 不在 pnpm test 里。用法:
//   ACE_DAEMON_BINARY=<acecode(.exe)> ACE_PLAYWRIGHT_MODULE=<playwright/index.mjs> [ACE_CHROMIUM_EXECUTABLE=…] \
//     node scripts/test-slide-editor.mjs [--keep=<目录>]
// --keep 把每一步存出的 pptx 和截图留在目录里,拿去用真 PowerPoint 打开(自己渲染看不出文件损坏)。
// --measure=<pptx> 另外打开这份文件,打印打开耗时、拖动一步的耗时和页面内存。
import fs from 'node:fs';
import path from 'node:path';
import { deck, keep, runProperties, runSlideChecks, sample, slideParts, temporary, web, workspace } from './slide-fixture.mjs';

const measure = process.argv.find((arg) => arg.startsWith('--measure='))?.slice(10) || '';

await runSlideChecks(async ({ page, browser, check, errors, outside, open, urlOf, daemonPort, TOKEN }) => {
  await open('演示.pptx');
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
  const pages = await store('s=>s.snapshot.slides.length');
  await page.locator('.ace-slide-rail-add').click();
  await page.waitForFunction((n) => !window.store.busy && window.store.snapshot.slides.length > n, pages);
  check('a new slide has placeholders to fill in', await page.locator('.is-prompt').count() === 2);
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
  await page.locator('input[type=file]').first().setInputFiles(path.join(web, 'public/acecode-logo.png')).catch(async () => {
    await page.locator('input[type=file]').first().setInputFiles({ name: 'dot.png', mimeType: 'image/png', buffer: Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAoAAAAKCAIAAAACUFjqAAAAEklEQVR4nGP8z4APMOGVHbHSAEEsAROxCnMTAAAAAElFTkSuQmCC', 'base64') });
  });
  await page.waitForFunction(() => window.store.selectedShapes[0]?.kind === 'picture');
  check('a picture is inserted', true);
  await page.getByRole('button', { name: '备注', exact: true }).click();
  await page.getByRole('textbox', { name: '备注' }).fill('讲三分钟');
  await shot('inspector');
  await saved();
  snapshot('everything');
  check('notes are stored', (await store('s=>s.slide.notes')) === '讲三分钟');

  // ---- 添加批注:不写文字也有编号、气泡和高亮,去掉引用就一起收起 ----
  await thumb(0).click();
  await page.mouse.click(...await at(640, 300));
  await page.mouse.click(...await at(640, 300), { button: 'right' });
  await page.getByRole('menuitem', { name: '添加批注', exact: true }).click();
  await page.locator('.ace-slide-ask input').press('Enter');
  const added = await page.evaluate(() => window.chatContexts.map((item) => item.text));
  check('a selection can be added to the chat without a note', added.length === 1 && /^Slide 1\n- shape id \d+/.test(added[0]), added);
  const bubbles = page.locator('.ace-selection-annotation-bubble-number');
  check('it is numbered and highlighted like one with a note', (await bubbles.allInnerTexts()).join() === '1' && await page.locator('.ace-slide-overlay .is-annotated').count() === 1);
  await shot('quoted');
  await page.evaluate(() => { window.chatContexts.length = 0; window.fixture.setContexts([]); });
  check('taking the quote out removes the number', await bubbles.count() === 0 && await page.locator('.ace-slide-overlay .is-annotated').count() === 0);
  await page.mouse.click(...await at(640, 300));
  await page.locator('.ace-slide-float').getByRole('button', { name: '添加批注' }).click();
  await shot('note');
  await page.keyboard.press('Escape');
  const first = 's=>s.textOf(s.snapshot.slides[0].shapes[0].textStories[0].id)';
  await store("s=>s.select([s.slide.shapes[0].id])");
  await page.locator('[data-slide-stage]').focus();
  await page.keyboard.press('F2');
  await page.keyboard.insertText('四季度回顾');
  await page.keyboard.press('Escape');
  check('typing replaces the selected title', (await store(first)) === '四季度回顾', await store(first));
  await saved();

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
  // 没存的时候别处(对话里的 AI)也改了:改的不是同一处就合在一起,改了同一个标题才停下来问。
  const elsewhereEdit = async (edits) => {
    const revision = (await (await fetch(`http://127.0.0.1:${daemonPort}/api/slides/revision?${new URLSearchParams({ cwd: workspace, path: '演示.pptx' })}`, { headers: { 'X-ACECode-Token': TOKEN } })).json()).revision;
    const response = await fetch(`http://127.0.0.1:${daemonPort}/api/slides/edit`, {
      method: 'POST', headers: { 'X-ACECode-Token': TOKEN, 'Content-Type': 'application/json' },
      body: JSON.stringify({ cwd: workspace, path: '演示.pptx', revision, edits }),
    });
    if (!response.ok) throw new Error(await response.text());
  };
  await elsewhereEdit([{ action: 'set_text', slide: 2, shape: 3, text: 'AI 写的正文' }, { action: 'set_notes', slide: 5, text: 'AI 写的备注' }]);
  await page.waitForFunction(() => window.store.snapshot.slides[4].notes === 'AI 写的备注', null, { timeout: 8000 });
  check('a change made elsewhere is merged with unsaved typing', await store("s=>s.textOf(s.editing.storyId).includes('我')&&JSON.stringify(s.slide).includes('AI 写的正文')"));
  await page.keyboard.insertText('接着打');
  check('typing goes on at the same place', await store("s=>/我接着打/.test(s.textOf(s.editing.storyId))"));
  await saved();
  await page.keyboard.insertText('！');
  await elsewhereEdit([{ action: 'set_text', slide: 2, shape: 2, text: 'AI 也改了标题' }]);
  await page.getByRole('button', { name: '保留我的' }).waitFor({ timeout: 8000 });
  await shot('conflict');
  const asked = fs.readFileSync(deck);
  await page.waitForTimeout(900);
  check('a conflict asks instead of overwriting', fs.readFileSync(deck).equals(asked));
  await page.getByRole('button', { name: '保留我的' }).click();
  await page.keyboard.press('Escape');
  await saved();
  check('keeping mine saves', !fs.readFileSync(deck).equals(asked) && await store("s=>JSON.stringify(s.slide).includes('接着打')"));

  // 引擎新建的文本框里打的中文不带语言:存盘时补上,PowerPoint 才不把逗号排到行首;
  // 补上的标记不能让后面的合并把「接着在同一个框里打字」误报成冲突。
  await page.getByRole('button', { name: '插入文本框' }).click();
  await page.keyboard.insertText('先打的字，');
  await saved();
  const typed = () => slideParts(fs.readFileSync(deck)).map((xml) => runProperties(xml, '先打的字')).find((found) => found !== null);
  check('text typed in a new box is saved with a language', /lang="zh-CN"/.test(typed() || ''), typed());
  await page.keyboard.insertText('后打的字');
  await elsewhereEdit([{ action: 'set_text', slide: 2, shape: 3, text: 'AI 第二次改的正文' }]);
  let together = false;
  for (const deadline = Date.now() + 12000; !together && Date.now() < deadline;) {
    await page.waitForTimeout(250);
    try {
      const xml = slideParts(fs.readFileSync(deck)).join('');
      together = xml.includes('先打的字，后打的字') && xml.includes('AI 第二次改的正文');
    } catch {
      // 正在换文件,下一轮再读
    }
  }
  check('typing on in that box after a change elsewhere merges without asking',
    together && await page.getByRole('button', { name: '保留我的' }).count() === 0 && /lang="zh-CN"/.test(typed() || ''), typed());
  snapshot('language');
  await page.keyboard.press('Escape');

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
    await narrow.goto(urlOf('narrow.pptx')); // 地址栏里的令牌打开后就会被去掉,不能照抄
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
    await other2.goto(urlOf('measure.pptx'));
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
});
