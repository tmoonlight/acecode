// 放映、演讲者视图、观众窗口的真浏览器验收。样例 playback.pptx 由 PowerPoint 生成,带各种动画和切换。
// 启动方式和环境变量见 test-slide-editor.mjs 开头;不在 pnpm test 里。
import fs from 'node:fs';
import path from 'node:path';
import { deck, keep, runSlideChecks, web, workspace } from './slide-fixture.mjs';

fs.copyFileSync(path.join(web, '../tests/fixtures/slides/playback.pptx'), deck);

await runSlideChecks(async ({ page, context, check, open, daemonPort, TOKEN, errors }) => {
  await page.addInitScript(() => { window.__ACECODE_PANEL_WINDOW_HOST__ = true; }); // 新版桌面壳会承接独立窗口
  await open('演示.pptx');
  const original = fs.readFileSync(deck);
  const store = (fn, arg) => page.evaluate(`(${fn})(window.store, ${JSON.stringify(arg ?? null)})`);
  const shot = async (name, target = page) => { if (keep) await target.screenshot({ path: path.join(keep, `show-${name}.png`) }); };
  const show = page.getByRole('dialog', { name: '放映' });
  const button = (name) => show.getByRole('button', { name, exact: true });
  const number = async () => (await show.locator('.ace-show-controls > span').innerText()).trim();
  const until = async (read, timeout = 8000) => {
    const deadline = Date.now() + timeout;
    for (;;) {
      const value = await read();
      if (value || Date.now() > deadline) return value;
      await page.waitForTimeout(60);
    }
  };
  // 画面上某一点(页面坐标,1280×720)的颜色。
  const pixel = (x, y, target = page, selector = '.ace-show-canvas canvas') => target.evaluate(([px, py, query]) => {
    const canvas = document.querySelector(query);
    return [...canvas.getContext('2d').getImageData(Math.round(px * canvas.width / 1280), Math.round(py * canvas.height / 720), 1, 1).data].slice(0, 3);
  }, [x, y, selector]);
  const white = (color) => color.every((value) => value > 245);
  const black = (color) => color.every((value) => value < 10);

  // ---- 动画、切换、按键 ----
  await page.evaluate(() => { window.leaked = []; const input = document.createElement('input'); input.id = 'outside'; document.body.append(input); input.addEventListener('keydown', (event) => window.leaked.push(event.key)); });
  // 存盘要很久(文件被占用后重试、很大的文件):全屏照样要得到。
  await page.route('**/api/slides/playback**', async (route) => { await new Promise((resolve) => { setTimeout(resolve, 6000); }); await route.continue(); });
  await page.getByRole('button', { name: '从当前页放映' }).click();
  await show.waitFor();
  await page.waitForFunction(() => document.querySelector('.ace-show-canvas canvas'), null, { timeout: 15000 });
  await page.unroute('**/api/slides/playback**');
  await page.waitForTimeout(400);
  check('the show asks for the whole screen', await page.evaluate(() => document.fullscreenElement?.className.includes('ace-show') === true));
  check('objects that enter later are hidden at first', white(await pixel(120, 600)) && white(await pixel(960, 600)));
  await page.keyboard.press('ArrowRight');
  await page.waitForTimeout(2700);
  check('one press plays the whole first step', !white(await pixel(120, 600)) && white(await pixel(960, 600)));
  await shot('step');
  await page.keyboard.press(' ');
  await page.waitForTimeout(700);
  check('the next press plays the second step', !white(await pixel(960, 600)));
  await page.locator('#outside').evaluate((element) => element.focus());
  await page.keyboard.press('b');
  check('B blacks the screen', black(await pixel(960, 600)) && black(await pixel(640, 100)));
  await page.keyboard.press('b');
  check('keys do not reach what is underneath', (await page.evaluate(() => window.leaked.length)) === 0 && await page.locator('#outside').inputValue() === '');
  await page.keyboard.press('ArrowRight');
  await until(async () => await number() === '2 / 7');
  await page.waitForTimeout(1300);
  const firstLine = () => page.evaluate(() => {
    const canvas = document.querySelector('.ace-show-canvas canvas');
    const { data } = canvas.getContext('2d').getImageData(0, Math.round(canvas.height * 0.26), canvas.width, Math.round(canvas.height * 0.5));
    let dark = 0;
    for (let i = 0; i < data.length; i += 4) if (data[i] < 120) dark += 1;
    return dark;
  });
  const lines = [await firstLine()];
  for (let i = 0; i < 2; i += 1) {
    await page.keyboard.press('PageDown');
    await page.waitForTimeout(650);
    lines.push(await firstLine());
  }
  check('paragraphs come in one at a time', lines[0] === 0 && lines[1] > 0 && lines[2] > lines[1], lines);
  await page.keyboard.press('ArrowLeft');
  check('going back takes the last paragraph away', Math.abs(await firstLine() - lines[1]) < 3, [await firstLine(), lines]);
  await page.keyboard.type('5');
  await page.keyboard.press('Enter');
  check('a number and Enter jump to a slide', await until(async () => await number() === '5 / 7'));
  check('a timed slide moves on by itself and skips the hidden one', await until(async () => await number() === '7 / 7', 9000), await number());
  await page.waitForTimeout(2300);
  check('objects shown by clicking another object stay visible', !white(await pixel(600, 160)));
  await page.keyboard.press('ArrowRight');
  await page.waitForTimeout(700);
  await page.keyboard.press('ArrowRight');
  await page.getByText('放映结束，单击退出').waitFor();
  await page.mouse.click(600, 300);
  await show.waitFor({ state: 'detached' });
  check('the editor is back on the slide shown last', await store('s=>s.slideIndex===6&&!s.presenting') && await page.evaluate(() => !document.fullscreenElement));

  // ---- 演讲者视图 ----
  await page.locator('.ace-slide-thumb').nth(1).click();
  await store("s=>s.setNotes('先讲结论\\n再讲过程')");
  await page.waitForFunction(() => window.store.saveState === 'saved' && !window.store.dirty);
  const saved = fs.readFileSync(deck);
  check('showing did not change the file', !saved.equals(original)); // 只有刚写的备注
  await page.keyboard.press('F5');
  await show.waitFor();
  check('F5 starts from the beginning', await number() === '1 / 7');
  await page.mouse.move(500, 300);
  await page.mouse.move(520, 320);
  await button('演讲者视图').click();
  await page.keyboard.type('2');
  await page.keyboard.press('Enter');
  await until(async () => await number() === '2 / 7');
  await page.waitForTimeout(600);
  check('the notes of the slide are shown', (await show.locator('.ace-show-notes p').innerText()).includes('再讲过程'));
  const preview = () => page.evaluate(() => {
    const canvas = document.querySelectorAll('.ace-show-canvas canvas')[1];
    const { data } = canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height);
    let dark = 0;
    for (let i = 0; i < data.length; i += 4) if (data[i] < 120) dark += 1;
    return [canvas.width, dark];
  });
  const before = await preview();
  await page.keyboard.press('ArrowRight');
  await page.waitForTimeout(400);
  const after = await preview();
  check('the preview is one press ahead', before[0] > 100 && after[1] > before[1], [before, after]);
  await shot('presenter');

  // ---- 观众窗口 ----
  const [popup] = await Promise.all([context.waitForEvent('page'), button('打开观众窗口').click()]);
  popup.on('pageerror', (error) => errors.push(error.stack || error.message));
  await popup.locator('.ace-show-canvas canvas').waitFor({ timeout: 30000 });
  await popup.waitForFunction(() => document.querySelector('.ace-show-canvas canvas').width > 100);
  check('the audience window is connected', await until(async () => (await show.getByText('观众窗口已打开').count()) === 1, 30000)); // 开发服务器第一次加载整个应用要好一会儿
  const same = async () => {
    const points = [[200, 200], [160, 260], [640, 100], [300, 600], [960, 600]];
    const [mine, theirs] = [await Promise.all(points.map(([x, y]) => pixel(x, y))), await Promise.all(points.map(([x, y]) => pixel(x, y, popup)))];
    return mine.every((color, i) => color.every((value, k) => Math.abs(value - theirs[i][k]) < 40));
  };
  await page.keyboard.type('1');
  await page.keyboard.press('Enter');
  await page.keyboard.press('ArrowRight');
  await page.waitForTimeout(2800);
  check('both windows show the same', !white(await pixel(120, 600)) && !white(await pixel(120, 600, popup)) && await same());
  await shot('audience', popup);
  await popup.keyboard.press('ArrowRight');
  await page.waitForTimeout(900);
  check('a key in the audience window moves both', !white(await pixel(960, 600)) && !white(await pixel(960, 600, popup)));
  await popup.mouse.click(300, 200);
  check('the first click there fills that screen', await until(() => popup.evaluate(() => !!document.fullscreenElement)));
  await popup.close();
  check('closing it is noticed', await until(async () => (await show.getByText('观众窗口已打开').count()) === 0));
  const [second] = await Promise.all([context.waitForEvent('page'), button('打开观众窗口').click()]);
  await second.locator('.ace-show-canvas canvas').waitFor({ timeout: 30000 });
  await until(async () => (await show.getByText('观众窗口已打开').count()) === 1);

  // ---- 放映时别处改了文件 ----
  const headers = { 'X-ACECode-Token': TOKEN, 'Content-Type': 'application/json' };
  const query = new URLSearchParams({ cwd: workspace, path: '演示.pptx' });
  const { revision } = await (await fetch(`http://127.0.0.1:${daemonPort}/api/slides/revision?${query}`, { headers })).json();
  await fetch(`http://127.0.0.1:${daemonPort}/api/slides/edit`, {
    method: 'POST', headers, body: JSON.stringify({ cwd: workspace, path: '演示.pptx', revision, edits: [{ action: 'set_notes', slide: 1, text: '别处改的' }] }),
  });
  await page.waitForTimeout(2600);
  check('the deck is not swapped during a show', await store("s=>s.snapshot.slides[0].notes!=='别处改的'"));
  await button('结束放映').click();
  await show.waitFor({ state: 'detached' });
  check('the audience window closes with the show', await until(() => second.isClosed()));
  check('the change is picked up afterwards', await until(() => store("s=>s.snapshot.slides[0].notes==='别处改的'")));
  check('nothing was marked as changed by the show', await store('s=>!s.dirty'));
});
