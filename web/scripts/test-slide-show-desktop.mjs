// 在正式的桌面窗口宿主(真 WebView2)里放映,核对主窗口和观众窗口真的盖住整块屏幕、退出后恢复。只在 Windows 上跑。
//   ACE_DESKTOP_SMOKE=<window_fullscreen_smoke.exe>,其余环境变量见 test-slide-editor.mjs 开头。
//   ACE_DESKTOP_LAUNCHER=<程序>(可选):用它来启动,例如放到看不见的桌面上跑;不设就直接开在眼前。
// 目标 window_fullscreen_smoke 默认不编:cmake --build <目录> --target window_fullscreen_smoke(要 ACECODE_BUILD_DESKTOP=ON)。
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import { chromium, deck, runSlideChecks, temporary, web } from './slide-fixture.mjs';

fs.copyFileSync(path.join(web, '../tests/fixtures/slides/playback.pptx'), deck);
const port = await new Promise((resolve) => {
  const server = net.createServer();
  server.listen(0, '127.0.0.1', () => { const { port: free } = server.address(); server.close(() => resolve(free)); });
});

await runSlideChecks(async ({ check, urlOf }) => {
  const command = [process.env.ACE_DESKTOP_SMOKE, urlOf('演示.pptx')];
  if (process.env.ACE_DESKTOP_LAUNCHER) command.unshift(...process.env.ACE_DESKTOP_LAUNCHER.split('|'));
  const host = spawn(command[0], command.slice(1), {
    stdio: 'inherit',
    env: {
      ...process.env, WEBVIEW2_USER_DATA_FOLDER: path.join(temporary, 'webview'),
      WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS: `--remote-debugging-port=${port}`,
    },
  });
  const until = async (read, timeout = 15000) => {
    const deadline = Date.now() + timeout;
    for (;;) {
      const value = await read();
      if (value || Date.now() > deadline) return value;
      await new Promise((resolve) => { setTimeout(resolve, 150); });
    }
  };
  let browser;
  try {
    browser = await until(() => chromium.connectOverCDP(`http://127.0.0.1:${port}`).catch(() => null), 40000);
    const context = browser.contexts()[0];
    const page = await until(() => context.pages().find((item) => item.url().includes('__slide-editor')));
    await page.locator('.ace-slide-overlay').waitFor({ timeout: 60000 });
    const windows = () => page.evaluate(() => window.aceWindowRects());
    const covers = ({ window: rect, client, screen }) => rect.every((value, i) => value === screen[i])
      && client[0] === screen[2] - screen[0] && client[1] === screen[3] - screen[1];
    const [before] = await windows();
    check('the window starts as a normal window', !covers(before), before);
    await page.getByRole('button', { name: '从当前页放映' }).click();
    const show = page.getByRole('dialog', { name: '放映' });
    await show.waitFor();
    check('the show covers the whole screen', await until(async () => covers((await windows())[0])), await windows());
    const [view, full] = await Promise.all([page.evaluate(() => [innerWidth * devicePixelRatio, innerHeight * devicePixelRatio].map(Math.round)), windows()]);
    check('the page fills the window', Math.abs(view[0] - full[0].client[0]) <= 2 && Math.abs(view[1] - full[0].client[1]) <= 2, [view, full]);

    // 4K 全屏下最重的一页(16 个会动的对象)第一次画出来要多久。
    const heavy = await page.evaluate(async () => {
      const [{ ShowPainter }, { showSource }] = await Promise.all([import('/src/lib/slides/showPainter.js'), import('/src/lib/slides/showSource.js')]);
      const s = window.store;
      const source = await showSource(s.api, s.cwd, s.path, { deck: s.deck, slides: s.snapshot.slides, saved: s.inFile().slides });
      const painter = new ShowPainter(source);
      painter.setScale(screen.width * devicePixelRatio / s.deck.frame(0).width / devicePixelRatio);
      const started = performance.now();
      await painter.prepare(3);
      const canvas = document.createElement('canvas');
      painter.draw(canvas, { slide: 3, started: 8, elapsed: 500, transition: null });
      return { ms: Math.round(performance.now() - started), layers: painter.pages.get(3).layers.length, width: canvas.width };
    });
    console.log(`[measure] busiest slide at ${heavy.width}px: ${heavy.ms} ms for ${heavy.layers} layers`);
    check('the busiest slide is ready quickly enough', heavy.ms < 1500, heavy);
    await page.mouse.move(400, 300);
    await page.mouse.move(420, 320);
    await show.getByRole('button', { name: '演讲者视图' }).click();
    await show.getByRole('button', { name: '打开观众窗口' }).click();
    check('the audience gets a window of its own', await until(async () => (await windows()).length === 2), await windows());
    const audience = await until(() => context.pages().find((item) => item.url().includes('ace_show=1')));
    await audience.locator('.ace-show-canvas canvas').waitFor({ timeout: 30000 });
    await until(async () => (await show.getByText('观众窗口已打开').count()) === 1);
    await audience.mouse.click(200, 200);
    check('one click makes it cover its screen', await until(async () => (await windows()).some((item) => covers(item))), await windows());
    await audience.keyboard.press('ArrowRight');
    await page.waitForTimeout(500);
    await show.getByRole('button', { name: '结束放映' }).click();
    await show.waitFor({ state: 'detached' });
    check('the audience window goes away', await until(async () => (await windows()).length === 1), await windows());
    const same = async () => { const [now] = await windows(); return JSON.stringify(now) === JSON.stringify(before); };
    check('the window is exactly as it was', await until(same), [before, await windows()]);
    await page.evaluate(() => { void window.aceTestDone(); });
  } finally {
    await browser?.close().catch(() => {});
    if (!await until(() => host.exitCode !== null, 5000)) host.kill();
  }
});
