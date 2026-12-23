// 网页预览里「添加批注」的真浏览器验收(真 daemon + 完整页面),不在 pnpm test 里。启动方式和环境变量见 document-fixture.mjs。
//   1. 浏览:选中的字能批注;不写文字也有编号、气泡和高亮,滚动时跟着走;
//   2. 编辑:选中元素、拖出一块选区也一样;自己在页面上改了别的地方,标记还在;
//   3. 去掉输入框里的引用、文件在别处改过,标记收起;切走页签再回来,标记还在。
import fs from 'node:fs';
import path from 'node:path';
import { check, runDocumentTest, until, workspace } from './document-fixture.mjs';

const file = path.join(workspace, 'page.html');
const html = `<!doctype html><html><body style="font:18px sans-serif">
<h1>页面标题</h1><p>第一段的文字。</p><p>第二段的文字。</p><p>第三段的文字。</p>
<div style="height:1600px"></div></body></html>`;
fs.writeFileSync(file, html);
fs.writeFileSync(path.join(workspace, 'other.txt'), '别的文件\n');

await runDocumentTest(async ({ page, popover, composer, open, request, tips, shot }) => {
  const numbers = () => page.locator('.ace-html-page .ace-selection-annotation-bubble-number').allInnerTexts();
  const areas = () => page.locator('.ace-annotation-area').evaluateAll((list) => list.map((node) => node.getBoundingClientRect().toJSON()));
  const frame = page.frameLocator('iframe').first();
  const near = (a, b) => Math.abs(a - b) <= 2;
  // 高亮盖着的正是这个元素(或它里面的字)。
  const covers = async (area, locator) => {
    const box = await locator.boundingBox();
    return !!area && area.left >= box.x - 2 && area.right <= box.x + box.width + 2 && area.top >= box.y - 2 && area.bottom <= box.y + box.height + 2;
  };
  const marked = async (expected) => await until(async () => (await numbers()).join() === expected) && (await tips()).every((away) => away <= 2);
  const wait = (ms) => page.waitForTimeout(ms);
  await open('page.html');
  await frame.locator('h1').waitFor({ timeout: 30000 });
  await wait(500);

  // 1
  const word = { position: { x: 24, y: 10 } };
  await frame.locator('p').first().dblclick(word);
  await frame.locator('p').first().click({ button: 'right', ...word });
  await page.getByRole('menuitem', { name: '添加批注', exact: true }).click();
  await request('');
  check('text quoted without a note is marked', await marked('1'), [await numbers(), await tips()]);
  check('the highlight is on the words', await covers((await areas())[0], frame.locator('p').first()) && (await areas())[0].width < 200, await areas());
  const [before] = await areas();
  await page.mouse.wheel(0, 20);
  check('the mark follows when the page scrolls', await until(async () => near((await areas())[0]?.top, before.top - 20)), await areas());
  await page.mouse.wheel(0, -20);
  await until(async () => near((await areas())[0]?.top, before.top));

  // 2
  await page.getByRole('button', { name: '编辑页面' }).click();
  await wait(500);
  const bar = page.locator('.ace-html-toolbar');
  const view = await page.locator('iframe').first().boundingBox();
  const blank = async () => { await page.mouse.click(view.x + 200, view.y + view.height - 60); await wait(300); };
  const annotate = async (text) => { await bar.getByRole('button', { name: '添加批注' }).click(); await request(text); };
  await frame.locator('h1').click();
  await annotate('');
  check('an element quoted without a note is marked', await marked('1,2') && await covers((await areas())[1], frame.locator('h1')), [await numbers(), await areas()]);
  await blank();
  await frame.locator('p').nth(1).click(word);
  await annotate('写短一点');
  check('an element with a note is marked the same way', await marked('1,2,3') && await covers((await areas())[2], frame.locator('p').nth(1)), [await numbers(), await areas()]);
  await blank();
  await page.mouse.move(view.x + 60, view.y + 260);
  await page.mouse.down();
  await page.mouse.move(view.x + 260, view.y + 340, { steps: 6 });
  await page.mouse.up();
  await annotate('');
  const drawn = await marked('1,2,3,4');
  const region = (await areas())[3];
  check('a drawn region is marked where it was drawn', drawn && near(region?.width, 200) && near(region?.height, 80), region);
  check('the cards carry the same numbers', (await composer.locator('.ace-selection-annotation-badge').allInnerTexts()).join() === '1,2,3,4', await composer.innerText());
  await shot('html');
  await blank();
  await frame.locator('p').nth(2).click({ position: { x: 420, y: 10 } }); // 左半边被工具条盖着
  await page.keyboard.press('Delete');
  await until(async () => await frame.locator('p').count() === 2);
  check('changing something else keeps the marks', await marked('1,2,3,4'), await numbers());
  await page.keyboard.press('Control+z');
  await until(async () => await frame.locator('p').count() === 3);

  // 3
  await open('other.txt');
  await page.locator('iframe').waitFor({ state: 'detached' });
  await open('page.html');
  check('the marks are back after leaving the tab', await marked('1,2,3,4'), await numbers());
  await composer.getByRole('button', { name: '移除引用上下文' }).first().click();
  check('taking a quote out removes its mark', await marked('1,2,3'), await numbers());
  fs.writeFileSync(file, html.replace('页面标题', '新的标题'));
  await frame.locator('h1').click({ button: 'right' });
  await page.getByRole('menuitem', { name: '刷新', exact: true }).click();
  await frame.locator('h1', { hasText: '新的标题' }).waitFor();
  check('the marks go away once the file changed elsewhere', await until(async () => (await numbers()).length === 0), await numbers());
  check('the quotes stay in the composer', await composer.getByRole('button', { name: '移除引用上下文' }).count() === 3 && await popover.count() === 0);
});
