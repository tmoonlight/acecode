// 幻灯片编辑器里表格、图表、裁剪、旋转、组合、复制、外观、批注、逐条取舍的真浏览器验收。
// 启动方式和环境变量见 test-slide-editor.mjs 开头;不在 pnpm test 里。
import fs from 'node:fs';
import path from 'node:path';
import { deck, keep, modelReplies, runSlideChecks, web, workspace } from './slide-fixture.mjs';

await runSlideChecks(async ({ page, check, open, daemonPort, TOKEN }) => {
  await open('演示.pptx');
  const store = (fn, arg) => page.evaluate(`(${fn})(window.store, ${JSON.stringify(arg ?? null)})`);
  const shot = async (name) => { if (keep) await page.screenshot({ path: path.join(keep, `${name}.png`) }); };
  const idle = () => page.waitForFunction(() => !window.store.busy && !window.store.dirty && !window.store.saving && window.store.saveState === 'saved');
  const keepFile = async (name) => { await idle(); if (keep) fs.copyFileSync(deck, path.join(keep, `${name}.pptx`)); };
  const at = async (x, y) => {
    const box = await page.locator('.ace-slide-page').boundingBox();
    return [box.x + x * box.width / 1280, box.y + y * box.height / 720];
  };
  const button = (name) => page.getByRole('button', { name, exact: true });
  const drag = async (from, to) => {
    await page.mouse.move(...from);
    await page.mouse.down();
    await page.mouse.move((from[0] + to[0]) / 2, (from[1] + to[1]) / 2, { steps: 4 });
    await page.mouse.move(...to, { steps: 4 });
    await page.mouse.up();
  };
  const center = async (locator) => { const box = await locator.boundingBox(); return [box.x + box.width / 2, box.y + box.height / 2]; };
  const thumb = (number) => page.locator('.ace-slide-thumb').nth(number - 1);
  const one = 's=>{const x=s.selectedShapes[0];return x&&{id:x.sourceId,name:x.name,kind:x.kind,type:x.graphic?.type,x:x.x/9525,y:x.y/9525,w:x.width/9525,h:x.height/9525,rot:x.rotationDeg}}';
  const call = async (route, body) => (await fetch(`http://127.0.0.1:${daemonPort}${route}`, {
    method: body ? 'POST' : 'GET', headers: { 'X-ACECode-Token': TOKEN, 'Content-Type': 'application/json' }, body: body && JSON.stringify(body),
  })).json();
  const place = new URLSearchParams({ cwd: workspace, path: '演示.pptx' });

  // ---- 从一页空白开始 ----
  await thumb(6).click();
  await button('新建页面').click();
  await page.waitForFunction(() => window.store.snapshot.slides.length === 7);
  await button('属性').click();
  const layoutPanel = page.locator('.ace-slide-inspector .ace-slide-layouts');
  await layoutPanel.locator('.ace-slide-layout-page i').first().waitFor();
  check('the panel shows the layouts as pictures with the current one marked',
    await layoutPanel.locator('button[aria-pressed="true"]').count() === 1
      && await layoutPanel.locator('button').count() === await store('s=>s.deck.handle.layouts().length'));
  await shot('layouts');
  await layoutPanel.getByRole('button', { name: '空白', exact: true }).click();
  await idle();
  check('a new slide can be given another layout', await store("s=>s.slide.shapes.length===0&&s.slideIndex===6"));
  check('the picture of the new layout is marked', await layoutPanel.getByRole('button', { name: '空白', exact: true }).getAttribute('aria-pressed') === 'true');

  // ---- 表格 ----
  await button('插入表格').click();
  await page.getByRole('button', { name: '3 行 4 列', exact: true }).click();
  await page.waitForFunction(() => window.store.selectedShapes[0]?.graphic?.type === 'table');
  check('the picked table size is inserted and selected', await store('s=>{const g=s.selectedShapes[0].graphic;return g.rows.length===3&&g.grid.length===4}'));
  const table = await store(one);
  await page.mouse.dblclick(...await at(table.x + 20, table.y + 60));
  await page.keyboard.insertText('第二行');
  await button('行和列').click();
  await shot('table');
  await button('在下方插入行').click();
  await page.waitForFunction(() => window.store.selectedShapes[0].graphic.rows.length === 4);
  check('a row is added below the caret', await store("s=>{const t=s.selectedShapes[0].textStories.map(x=>x.paragraphs[0].runs.map(r=>r.text).join(''));return t[4]==='第二行'&&t[8]===''}"));
  await keepFile('design-table');

  // ---- 图表 ----
  await button('插入图表').click();
  await button('柱形图').click();
  await page.waitForFunction(() => window.store.selectedShapes[0]?.graphic?.type === 'chart');
  await button('编辑数据').click();
  const dialog = page.getByRole('dialog').last();
  await dialog.getByLabel('第 1 行第 1 列').waitFor();
  await dialog.getByLabel('第 1 行第 1 列').fill('１２.5');
  await button('加一列').click();
  await dialog.getByLabel('系列 3').fill('新系列');
  await dialog.getByLabel('第 2 行第 3 列').fill('abc');
  await shot('chart-dialog');
  await button('确定').click();
  check('a cell that is not a number is pointed out', await dialog.getByLabel('第 2 行第 3 列').getAttribute('aria-invalid') === 'true');
  await dialog.getByLabel('第 2 行第 3 列').fill('7');
  await button('确定').click();
  await idle();
  const part = await store('s=>s.selectedShapes[0].graphic.partPath');
  const data = await call(`/api/slides/chart?${place}&part=${encodeURIComponent(part)}`);
  check('the chart has the typed data', data.series.length === 3 && data.series[0].values[0] === 12.5 && data.series[2].name === '新系列' && data.series[2].values[1] === 7, data);
  await page.waitForTimeout(300);
  await shot('chart');
  await keepFile('design-chart');

  // ---- 图片:裁剪、旋转 ----
  await button('选择版式').click();
  await page.locator('.ace-slide-popover').getByRole('button', { name: '空白', exact: true }).click();
  await page.waitForFunction(() => window.store.snapshot.slides.length === 8);
  await page.locator('input[type=file]').first().setInputFiles(path.join(web, 'public/ace-icon.png').replace('ace-icon.png', fs.readdirSync(path.join(web, 'public')).find((name) => name.endsWith('.png'))));
  await page.waitForFunction(() => window.store.selectedShapes[0]?.kind === 'picture');
  const picture = await store(one);
  await page.mouse.dblclick(...await at(picture.x + picture.w / 2, picture.y + picture.h / 2));
  const edge = page.locator('.ace-slide-crop-box [data-edge="w"]');
  await edge.waitFor();
  const west = await center(edge);
  const quarter = (await at(picture.w / 4, 0))[0] - (await at(0, 0))[0];
  await drag(west, [west[0] + quarter, west[1]]);
  await shot('crop');
  await page.keyboard.press('Enter');
  await idle();
  const cropped = await store(one);
  check('cropping keeps the rest of the picture in place', Math.abs(cropped.x - picture.x - picture.w / 4) < 2 && Math.abs(cropped.w - picture.w * 0.75) < 2 && cropped.h === picture.h, { picture, cropped });
  const knob = await center(page.locator('[data-handle="rotate"]'));
  const middle = await at(cropped.x + cropped.w / 2, cropped.y + cropped.h / 2);
  const reach = knob[1] - middle[1];
  await page.mouse.move(...knob);
  await page.mouse.down();
  await page.mouse.move(middle[0] - reach * 0.3, middle[1] + reach, { steps: 4 });
  await page.mouse.move(middle[0] - reach * Math.SQRT1_2, middle[1] + reach * Math.SQRT1_2, { steps: 4 });
  await shot('rotating');
  await page.mouse.up();
  await idle();
  check('dragging the knob turns the picture', Math.abs((await store(one)).rot - 45) <= 1, await store(one));
  await page.getByLabel('旋转角度').fill('30');
  await page.keyboard.press('Enter');
  await idle();
  check('the angle can be typed', (await store(one)).rot === 30);
  await keepFile('design-picture');

  // ---- 组合、复制 ----
  await button('新建页面').click();
  await page.waitForFunction(() => window.store.snapshot.slides.length === 9);
  await page.keyboard.press('Control+a');
  if (await store('s=>s.selection.length')) await page.keyboard.press('Delete');
  for (const name of ['矩形', '椭圆']) {
    await button('插入形状').click();
    await button(name).click();
  }
  await store("s=>s.setRects([[s.slide.shapes.at(-1).id,{x:800,y:300,w:180,h:140}]])");
  await page.locator('[data-slide-stage]').focus();
  await page.keyboard.press('Control+a');
  await page.keyboard.press('Control+g');
  await page.waitForFunction(() => !window.store.busy && window.store.selectedShapes[0]?.kind === 'group');
  const grouped = await store(one);
  await page.mouse.click(...await at(890, 370));
  check('a second click reaches into the group', await store("s=>s.selectedShapes[0].kind==='shape'&&s.slide.shapes.length===1"));
  await drag(await at(890, 370), await at(990, 470));
  await idle();
  const member = await store(one);
  check('a member moves on its own and the group follows', Math.abs(member.x - 900) < 14 && Math.abs(member.y - 400) < 14 /* 会吸附到参考线 */
    && await store("(s,w)=>s.slide.shapes[0].width/9525>w+50", grouped.w), { member, grouped });
  await shot('group');
  await page.mouse.click(...await at(60, 60));
  await page.keyboard.press('Control+a');
  await page.keyboard.press('Control+c');
  await thumb(7).click();
  await page.locator('[data-slide-stage]').focus();
  await page.keyboard.press('Control+v');
  await page.waitForFunction(() => !window.store.busy && window.store.slideIndex === 6 && window.store.selectedShapes[0]?.kind === 'group');
  await page.keyboard.press('Control+d');
  await page.waitForFunction(() => window.store.slide.shapes.filter((shape) => shape.kind === 'group').length === 2);
  await idle();
  await page.keyboard.press('Control+Shift+g');
  await page.waitForFunction(() => window.store.slide.shapes.filter((shape) => shape.kind === 'group').length === 1);
  check('shapes are copied to another slide, duplicated and ungrouped', await store('s=>s.selection.length===2'));
  await page.evaluate(() => navigator.clipboard.writeText('贴进来的一段话'));
  await page.mouse.click(...await at(40, 680));
  await page.keyboard.press('Control+v');
  check('pasted text becomes a text box', await store("s=>s.slide.shapes.some(x=>JSON.stringify(x.textStories).includes('贴进来的一段话'))"));
  await page.keyboard.press('Escape');
  await page.keyboard.press('Escape');
  await keepFile('design-copy');

  // ---- 外观 ----
  await thumb(2).click();
  await button('商务').click();
  await idle();
  await page.getByRole('button', { name: '#F59E0B', exact: true }).first().click();
  await idle();
  check('theme and background apply', await store("s=>s.frame().background?.color==='#F59E0B'&&JSON.stringify(s.frame(5)).includes('#1F6FB2')"));
  await page.waitForTimeout(500);
  await shot('design');
  await keepFile('design-theme');

  // ---- 批注、别处改动的前后对比 ----
  const note = async (x, y, text) => {
    await page.mouse.click(...await at(x, y));
    await button('批注').click();
    await page.getByLabel('写批注').fill(text);
    await page.keyboard.press('Enter');
  };
  await note(300, 100, '标题再短一点');
  await note(300, 300, '只留三条');
  const contexts = await page.evaluate(() => window.chatContexts.map((item) => JSON.stringify(item)));
  check('each comment reaches the chat with what it points at', contexts.length === 2 && contexts[0].includes('Slide 2') && contexts[0].includes('标题再短一点') && contexts[1].includes('只留三条'), contexts);
  check('commented objects are marked', await page.locator('.ace-slide-pin').count() === 2);
  await shot('comments');
  await idle();
  const { revision } = await call(`/api/slides/revision?${place}`);
  await call('/api/slides/edit', { cwd: workspace, path: '演示.pptx', revision, edits: [{ action: 'set_text', slide: 2, shape: 2, text: '三件事' }, { action: 'add_slide', slide: 2, texts: ['AI 加的一页'] }] });
  await page.getByRole('region', { name: '刚被修改' }).waitFor({ timeout: 8000 });
  check('the marks go away once the file was answered', await page.locator('.ace-slide-pin').count() === 0);
  check('the changed slides are named', (await page.getByRole('region', { name: '刚被修改' }).innerText()).includes('第 2、3 页刚被修改'));
  await button('修改前').click();
  await page.waitForTimeout(300);
  await shot('before');
  const title = () => store("s=>JSON.stringify(s.view().frame?.primitives?.filter(p=>p.kind==='textBox')[0]?.paragraphs)");
  const old = await title();
  await button('修改后').click();
  check('before and after can be compared', !old.includes('"三件事"') && (await title()).includes('"三件事"'), old);
  await button('退回').click();
  await idle();
  check('the outside change can be taken back', await store("s=>s.snapshot.slides.length===9&&!JSON.stringify(s.snapshot.slides[1].shapes[0]).includes('\"三件事\"')"));

  // ---- AI 的修改逐条取舍 ----
  modelReplies.text = JSON.stringify({ note: '改好了', edits: [
    { op: 'text', story: 's1.t1', paragraphs: ['AI 标题'] }, { op: 'text', story: 's2.t1', paragraphs: ['AI 正文'] }] });
  await page.mouse.click(...await at(300, 100));
  await page.keyboard.press('Control+k');
  await page.getByLabel('描述要怎么改').fill('改短');
  await page.keyboard.press('Enter');
  await button('逐条取舍').click();
  await page.getByRole('checkbox').nth(1).uncheck();
  await shot('review-items');
  await page.keyboard.press('Escape');
  await button('保留').click();
  check('only the chosen edits are kept', await store("s=>{const t=JSON.stringify(s.slide.shapes);return t.includes('AI 标题')&&!t.includes('AI 正文')}"));
  await keepFile('design-final');

  // ---- 一路撤销 ----
  const steps = await (async () => {
    let count = 0;
    while (count < 120 && await store('s=>s.canUndo')) {
      await store('s=>s.undo()');
      await page.waitForFunction(() => !window.store.busy);
      count += 1;
    }
    return count;
  })();
  check('undo walks back through engine and daemon edits', steps > 8 && await store('s=>s.snapshot.slides.length<9'), steps);
});
