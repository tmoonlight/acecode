// Word 和 Excel 里选中内容后的浮动条。不在 pnpm test 里,用法同 test-document-preview.mjs。
//   1. Word:条上有哪些按钮;改字号和颜色只动选中的字,选区和浮动条留着;引用进输入框;
//   2. 「让 AI 改」:模型拿到选中的内容和要求,只改选中的几个字,一次撤销退回;等的时候能取消,回得不对时说明原因;
//   3. Excel:拖选几格出现同一条,填底色、让 AI 填数和公式;不碰选区外面已有的内容;点一格不出现;
//   4. 别处也在改同一个文件:撤销只退自己的那一处,同一处被改过时说明原因;
//   5. 对话里和右键菜单里也只有「引用」和「批注」。
import { answer, asked, check, runDocumentTest, until, word, workspace } from './document-fixture.mjs';

await runDocumentTest(async ({ page, api, shot, changeElsewhere, composer, wordView, sheetView, paragraph, popover, float, open, selectWords, clickCell }) => {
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
  const status = (view) => view.locator('.ace-document-outdated');
  const ask = async (request, reply) => {
    answer.text = typeof reply === 'string' ? reply : JSON.stringify(reply);
    await button('让 AI 改').click();
    await page.locator('.ace-slide-ask input').fill(request);
    await page.keyboard.press('Enter');
  };

  // 1
  await open('report.docx');
  await paragraph(7).waitFor({ timeout: 30000 });
  await page.waitForTimeout(500);
  await selectWords(7, '华东区');
  await float.waitFor();
  check('the bar offers the same actions as on a slide', await names() === '让 AI 改|引用|批注|减小字号|字号|增大字号|粗体|斜体|下划线|文字颜色|对齐', await names());
  await shot('float-1-word');
  const size = () => paragraph(7).evaluate((node) => [...node.querySelectorAll('span')].filter((span) => !span.firstElementChild).map((span) => `${span.textContent}:${Math.round(Number.parseFloat(getComputedStyle(span).fontSize) * 0.75)}`).join(' '));
  const before = await size();
  await button('增大字号').click();
  check('only the selected words grow', await until(async () => { const now = await size(); return now !== before && /华东区:(1[1-9]|2\d)/.test(now); }), [before, await size()]);
  check('the words and the bar stay', await until(async () => await selected() === '华东区') && await float.count() === 1, await selected());
  await wordView.focus();
  await page.keyboard.press('Control+z');
  check('undo keeps them too', await until(async () => await size() === before) && await until(async () => await selected() === '华东区'), await size());
  await button('引用').click();
  check('quoting puts the words into the composer', await until(async () => (await composer.innerText()).includes('report.docx 第 7 段')), await composer.innerText());

  // 2
  const original = await text(7);
  await selectWords(7, '华东区');
  await ask('写全名', { note: '已写成全名', edits: [{ action: 'replace_selection', text: '华东大区' }] });
  check('the model sees the paragraph, the words and the request', await until(() => asked.length === 1) && ['写全名', '华东区', original].every((part) => asked[0].includes(part)), asked);
  check('only the selected words change', await until(async () => await text(7) === original.replace('华东区', '华东大区')), await text(7));
  check('it says what was done', await until(async () => (await status(wordView).innerText()).includes('已写成全名')), await status(wordView).innerText());
  await shot('float-2-done');
  await status(wordView).getByRole('button', { name: '撤销' }).click();
  check('one undo takes it back', await until(async () => await text(7) === original) && await until(async () => await status(wordView).count() === 0 && await paragraph(7).innerText() === original), await text(7));
  let release;
  answer.wait = new Promise((resolve) => { release = resolve; });
  await selectWords(7, '华东区');
  await ask('写全名', { note: '已写成全名', edits: [{ action: 'replace_selection', text: '不要的' }] });
  await status(wordView).waitFor();
  await shot('float-2-waiting');
  await status(wordView).getByRole('button', { name: '取消' }).click();
  release();
  answer.wait = null;
  await page.waitForTimeout(700);
  check('a cancelled request changes nothing', await text(7) === original && await status(wordView).count() === 0, await text(7));
  await selectWords(7, '华东区');
  await ask('写全名', '我不会');
  await page.getByText('AI 的回复格式不对，请再试一次').waitFor();
  check('an answer that cannot be read says so', await text(7) === original);
  await selectWords(7, '华东区');
  await button('让 AI 改').click();
  await shot('float-2-ask');
  await page.keyboard.press('Escape');
  check('escape goes back to the buttons', await until(async () => await page.locator('.ace-slide-ask').count() === 0) && await button('引用').count() === 1);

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
  check('cells also get a fill colour', await names() === '让 AI 改|引用|批注|填充颜色|减小字号|字号|增大字号|粗体|斜体|下划线|文字颜色|对齐', await names());
  await shot('float-3-sheet');
  await button('填充颜色').click();
  await page.locator('.ace-slide-popover').getByRole('button', { name: '#F59E0B' }).click();
  check('the fill lands on every selected cell', await until(async () => (await Promise.all(['B2', 'C2', 'B3', 'C3'].map(inFile))).every((cell) => cell.fill === '#F59E0B')), await inFile('C3'));
  await drag('B2', 'C3');
  await ask('都翻倍', { note: '已翻倍', edits: [{ action: 'set_cells', cell: 'B2', values: [[24, '=B2*2']] }] });
  check('the model sees the cells and the first row', await until(() => asked.length === 4) && ['都翻倍', 'B2:C3', 'A2'].slice(0, 2).every((part) => asked[3].includes(part)), asked[3]);
  check('values and formulas are written', await until(async () => (await inFile('B2')).value === 24 && (await inFile('C2')).formula === 'B2*2' && (await inFile('C2')).value === 48), [await inFile('B2'), await inFile('C2')]);
  await shot('float-3-done');
  const outside = await inFile('A2');
  await drag('B2', 'C3');
  await ask('改地区', { note: '', edits: [{ action: 'set_cells', cell: 'A2', values: [['别处']] }] });
  await page.getByText('AI 想改选区外面已有的内容，没有执行').waitFor();
  check('filled cells outside the selection are left alone', (await inFile('A2')).value === outside.value);

  // 4
  await changeElsewhere(word, [{ action: 'set_text', paragraph: 4, text: '别处改的标题' }]);
  await open('report.docx');
  await until(async () => (await paragraph(4).innerText().catch(() => '')).includes('别处改的标题'));
  await selectWords(7, '华东区');
  await ask('写全名', { note: '已写成全名', edits: [{ action: 'replace_selection', text: '华东大区' }] });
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
  check('the menu has the same two actions', menu.slice(0, 2).join('|') === '引用|批注' && !menu.some((item) => /侧边/.test(item)), menu);
  await page.keyboard.press('Escape');
  check('no request is left open', await popover.count() === 0);
});
