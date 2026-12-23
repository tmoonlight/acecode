// Word 和 Excel 里选中内容后的浮动条。不在 pnpm test 里,用法同 test-document-preview.mjs。
//   1. Word:条上有哪些按钮;改字号只动选中的字,选区和浮动条留着;
//   2. 添加批注:写不写文字都进输入框,都有编号和高亮;写的时候选中的字还标着;Esc 退出;
//   3. Excel:拖选几格出现同一条,填底色;点一格不出现;
//   4. 别处也在改同一个文件:撤销只退自己的那一处,同一处被改过时说明原因;
//   5. 右键菜单里也只有「添加批注」。
import { check, runDocumentTest, until, word, workspace } from './document-fixture.mjs';

await runDocumentTest(async ({ page, api, shot, changeElsewhere, composer, wordView, sheetView, paragraph, popover, float, marks, tips, open, request, selectWords, clickCell }) => {
  const query = (name) => new URLSearchParams({ cwd: workspace, path: name });
  const text = async (n) => (await api('GET', `/api/documents/outline?${query('report.docx')}`))[1].paragraphs[n - 1].text;
  const inFile = async (cell) => {
    const [, letter, row] = cell.match(/^([A-Z])(\d+)$/);
    const { sheets, styles } = (await api('GET', `/api/documents/workbook?${query('book.xlsx')}`))[1];
    const found = sheets.find(({ name }) => name === '销售').cells.find((item) => item[0] === Number(row) && item[1] === letter.charCodeAt(0) - 64);
    return found && { value: found[4], formula: found[5], fill: styles[found[2]]?.fill };
  };
  const names = () => float.locator('button, input').evaluateAll((list) => list.map((node) => node.getAttribute('aria-label')).join('|'));
  const button = (name) => float.getByRole('button', { name, exact: true });
  const selected = () => page.evaluate(() => window.getSelection().toString());
  const cards = (name) => composer.getByText(name).count();
  // 1
  await open('report.docx');
  await paragraph(7).waitFor({ timeout: 30000 });
  await page.waitForTimeout(500);
  await selectWords(7, '华东区');
  await float.waitFor();
  check('the bar offers the same actions as on a slide', await names() === '添加批注|减小字号|字号|增大字号|粗体|斜体|下划线|文字颜色|对齐', await names());
  await shot('float-1-word');
  const size = () => paragraph(7).evaluate((node) => [...node.querySelectorAll('span')].filter((span) => !span.firstElementChild).map((span) => `${span.textContent}:${Math.round(Number.parseFloat(getComputedStyle(span).fontSize) * 0.75)}`).join(' '));
  const before = await size();
  await button('增大字号').click();
  check('only the selected words grow', await until(async () => { const now = await size(); return now !== before && /华东区:(1[1-9]|2\d)/.test(now); }), [before, await size()]);
  check('the words and the bar stay', await until(async () => await selected() === '华东区') && await float.count() === 1, await selected());
  await wordView.focus();
  await page.keyboard.press('Control+z');
  check('undo keeps them too', await until(async () => await size() === before) && await until(async () => await selected() === '华东区'), await size());

  // 2
  const original = await text(7);
  await selectWords(7, '华东区');
  await button('添加批注').click();
  const marked = () => page.evaluate(() => [...CSS.highlights.get('ace-annotating') ?? []].join());
  check('the words stay marked while the note is written', await until(async () => await popover.locator('textarea').evaluate((node) => node === document.activeElement)) && await marked() === '华东区', await marked());
  await shot('float-2-note');
  await request('');
  check('a quote without a note is numbered and highlighted', await until(async () => await cards('report.docx 第 7 段') === 1 && (await marks()).join() === '1')
    && await page.locator('.ace-annotation-area').count() === 1 && (await tips()).every((away) => away <= 2) && await marked() === '', [await composer.innerText(), await marks()]);
  await shot('float-2-quote');
  await selectWords(7, '增长最快');
  await button('添加批注').click();
  await request('写全名');
  check('a written note gets the next number', await until(async () => (await marks()).join() === '1,2'), await marks());
  await shot('float-2-done');
  await selectWords(7, '华东区');
  await button('添加批注').click();
  await popover.locator('textarea').press('Escape');
  check('escape adds nothing', await until(async () => await popover.count() === 0) && (await marks()).join() === '1,2');
  check('annotating does not change the file', await text(7) === original, await text(7));

  // 3
  await open('book.xlsx');
  await sheetView.locator('[data-sheet-address]').waitFor({ timeout: 30000 });
  await page.waitForTimeout(400);
  const drag = async (from, to) => {
    const start = await clickCell(from);
    const end = await clickCell(to);
    await page.mouse.move(...start);
    await page.mouse.down();
    await page.mouse.move(...end, { steps: 6 });
    await page.mouse.up();
  };
  await clickCell('B2');
  check('one cell does not open the bar', await float.count() === 0);
  await drag('B2', 'C3');
  await float.waitFor();
  check('cells also get a fill colour', await names() === '添加批注|填充颜色|减小字号|字号|增大字号|粗体|斜体|下划线|文字颜色|对齐', await names());
  await shot('float-3-sheet');
  await button('填充颜色').click();
  await page.locator('.ace-slide-popover').getByRole('button', { name: '#F59E0B' }).click();
  check('the fill lands on every selected cell', await until(async () => (await Promise.all(['B2', 'C2', 'B3', 'C3'].map(inFile))).every((cell) => cell.fill === '#F59E0B')), await inFile('C3'));
  await drag('B2', 'C3');
  await button('添加批注').click();
  await shot('float-3-note');
  await request('都翻倍');
  check('cells are quoted with their note', await until(async () => await cards('book.xlsx 销售!B2:C3') === 1) && (await marks()).join() === '1', await marks());

  // 4
  await changeElsewhere(word, [{ action: 'set_text', paragraph: 4, text: '别处改的标题' }]);
  await open('report.docx');
  await until(async () => (await paragraph(4).innerText().catch(() => '')).includes('别处改的标题'));
  await selectWords(7, '华东区');
  await page.keyboard.insertText('华东大区');
  await until(async () => (await text(7)).startsWith('华东大区'));
  await changeElsewhere(word, [{ action: 'set_text', paragraph: 4, text: '别处又改了标题' }]);
  await until(async () => (await paragraph(4).innerText()).includes('别处又改了标题'));
  await wordView.focus();
  await page.keyboard.press('Control+z');
  check('undo leaves changes made elsewhere alone', await until(async () => await text(7) === original) && await text(4) === '别处又改了标题', [await text(7), await text(4)]);
  await page.keyboard.press('Control+y');
  await until(async () => (await text(7)).startsWith('华东大区'));
  await changeElsewhere(word, [{ action: 'set_text', paragraph: 7, text: '别处把这一段也改了' }]);
  await until(async () => (await paragraph(7).innerText()).includes('别处把这一段也改了'));
  await wordView.focus();
  await page.keyboard.press('Control+z');
  check('and says so when the same place was changed', await until(() => page.getByText('同一处之后又被改过，无法撤销').count()) > 0 && await text(7) === '别处把这一段也改了', await text(7));
  await open('book.xlsx');
  await sheetView.locator('[data-sheet-address]').waitFor();
  await page.waitForTimeout(300);

  // 5
  const right = await clickCell('B4');
  await page.mouse.click(...right, { button: 'right' });
  await page.getByRole('menu').waitFor();
  const menu = (await page.getByRole('menuitem').allInnerTexts()).map((item) => item.trim().split('\n')[0]);
  check('the menu has the same action', menu[0] === '添加批注' && !menu.some((item) => /引用|侧边|AI/.test(item)), menu);
  await page.keyboard.press('Escape');
  check('no request is left open', await popover.count() === 0);
});
