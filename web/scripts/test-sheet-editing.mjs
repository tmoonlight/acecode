// 在预览里改 Excel 单元格的端到端核对。不在 pnpm test 里,用法同 test-document-preview.mjs。
//   1. 双击改值、直接打字、中文输入法、公式栏:存进文件,只动该动的部件,工作表、选区、滚动位置不变;
//   2. 受影响的公式不再显示和保存旧结果;
//   3. 公式写错时输入框重新打开并说明原因;
//   4. 从 Excel 复制来的一块贴进去,撤销一次全部退回;清空;
//   5. 格式:按钮、快捷键、数字格式、整列;
//   6. Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z,切走页签再回来也能撤销;
//   7. 正在输入时文件在别处改了:先不换;改的不是同一格就两边都留下,是同一格就问;
//   8. 文件被别的程序占着时等着,放开后自动存上;
//   9. 不能编辑时没有输入框和格式按钮。
import { spawn } from 'node:child_process';
import { book, changedParts, check, readBytes, repo, runDocumentTest, sleep, until, workspace, zipParts } from './document-fixture.mjs';
import fs from 'node:fs';
import path from 'node:path';

const original = path.join(repo, 'tests/fixtures/documents/features.xlsx');

await runDocumentTest(async ({ page, api, shot, changeElsewhere, sheetView, formula, open, clickCell }) => {
  const field = sheetView.locator('.ace-sheet-field');
  const address = () => sheetView.locator('[data-sheet-address]').innerText();
  const press = async (keys) => { await page.keyboard.press(keys); };
  const button = (name) => sheetView.locator('.ace-document-format').getByRole('button', { name, exact: true });
  const workbook = async (name = 'book.xlsx') => (await api('GET', `/api/documents/workbook?${new URLSearchParams({ cwd: workspace, path: name })}`))[1];
  // 文件里这一格:{ kind, value, formula, look }
  const inFile = async (cell, sheet = '销售') => {
    const [, letter, row] = cell.match(/^([A-Z])(\d+)$/);
    const book = await workbook();
    const found = book.sheets.find((item) => item.name === sheet).cells.find((item) => item[0] === Number(row) && item[1] === letter.charCodeAt(0) - 64);
    return found ? { kind: found[3], value: found[4], formula: found[5], look: book.styles[found[2]] } : null;
  };
  const stored = (cell, want) => until(async () => { const now = await inFile(cell); return (now?.value ?? null) === want && now; });
  const paste = (text) => page.evaluate((value) => {
    const data = new DataTransfer();
    data.setData('text/plain', value);
    document.activeElement.dispatchEvent(new ClipboardEvent('paste', { clipboardData: data, bubbles: true, cancelable: true }));
  }, text);
  const outside = (letters, index) => changeElsewhere(book, [{ action: 'set_cells', sheet: '销售', cell: letters, values: index }]);
  const notice = sheetView.locator('.ace-document-outdated');

  // 1
  await open('book.xlsx');
  await sheetView.locator('.x-spreadsheet-overlayer').waitFor({ timeout: 30000 });
  await page.waitForTimeout(400);
  await shot('sheet-0');
  const before = zipParts(book);
  const [x, y] = await clickCell('B2');
  await page.mouse.dblclick(x, y);
  check('double click opens the cell with its value', await field.inputValue() === '12' && await field.getAttribute('data-open') === 'true', await field.inputValue());
  await field.press('Control+a');
  await page.keyboard.type('13.5');
  await shot('sheet-1-typing');
  await press('Enter');
  check('the value is stored and the next cell selected', !!await stored('B2', 13.5) && await address() === 'B3', [await inFile('B2'), await address()]);
  const parts = changedParts(before, zipParts(book));
  check('only the worksheet and what recalculation needs changed', parts.every((name) => /^(\[Content_Types\]\.xml|xl\/(workbook\.xml|_rels\/workbook\.xml\.rels|calcChain\.xml|worksheets\/sheet\d\.xml))$/.test(name)), parts);
  // 2
  const results = [await inFile('D2'), await inFile('B8'), await inFile('D3')];
  check('formulas that used it have their new results', results.map((cell) => cell.value).join() === '47.25,46.5,34', results);
  await clickCell('B8');
  check('the preview keeps the formula of a recalculated cell', await formula() === '=SUM(B2:B5)', await formula());
  await shot('sheet-2-recalculated');

  // 直接打字替换;Tab 往右。
  await clickCell('B3');
  await page.keyboard.type('9');
  await press('Tab');
  check('typing replaces the value and Tab moves right', !!await stored('B3', 9) && await address() === 'C3', [await inFile('B3'), await address()]);
  // 中文输入法:组字时的回车是选字,不是存盘。
  await clickCell('A3');
  const session = await page.context().newCDPSession(page);
  await session.send('Input.imeSetComposition', { text: 'huanan', selectionStart: 6, selectionEnd: 6 });
  check('composing shows in the cell', await field.inputValue() === 'huanan' && await field.getAttribute('data-open') === 'true', await field.inputValue());
  await session.send('Input.dispatchKeyEvent', { type: 'rawKeyDown', windowsVirtualKeyCode: 229, key: 'Process', code: 'Enter' });
  await session.send('Input.insertText', { text: '华南大区' });
  check('choosing a word does not store the cell', await address() === 'A3' && await field.inputValue() === '华南大区', [await address(), await field.inputValue()]);
  await press('Enter');
  check('the composed text is stored', !!await stored('A3', '华南大区'), await inFile('A3'));
  // Esc 放弃。
  await clickCell('A4');
  await page.keyboard.type('不要');
  await press('Escape');
  check('escape gives the cell back', await formula() === '华北' && await field.getAttribute('data-open') === null, await formula());
  // 公式栏;Alt+Enter 换行。
  await clickCell('G3');
  check('text that looks like a number is shown as text', await formula() === "'00123", await formula());
  await sheetView.locator('[data-sheet-content]').click();
  await page.keyboard.press('End');
  await page.keyboard.type('4');
  await press('Enter');
  check('the formula bar edits the cell and keeps it text', (await stored('G3', '001234'))?.kind === 's', await inFile('G3'));
  await clickCell('A6');
  await page.keyboard.type('一');
  await press('Alt+Enter');
  await page.keyboard.type('二');
  await press('Enter');
  check('alt+enter starts a new line', !!await stored('A6', '一\n二'), await inFile('A6'));
  // 点别的格子就是改完了;日期照常认。
  await clickCell('E3');
  check('a date is edited as a date', await formula() === '2026-12-22', await formula());
  await page.keyboard.type('2027/1/5');
  await clickCell('E4');
  check('clicking another cell stores the date', !!await stored('E3', 46392), await inFile('E3'));

  // 3
  await clickCell('B9');
  const share = await formula();
  await press('F2');
  await press('End');
  await page.keyboard.type('+(');
  await press('Enter');
  await sheetView.locator('.ace-sheet-problem').waitFor();
  check('a broken formula stays open with the reason', await field.inputValue() === `${share}+(` && await sheetView.locator('.ace-sheet-problem').innerText() === '公式有误'
    && (await inFile('B9')).formula === share.slice(1), [await field.inputValue(), await sheetView.locator('.ace-sheet-problem').innerText()]);
  await shot('sheet-3-problem');
  await press('Backspace');
  await press('Backspace');
  await press('Enter');
  check('an unchanged formula closes without saving', await until(async () => await field.getAttribute('data-open') === null) && (await inFile('B9')).formula === share.slice(1));

  // 4
  await clickCell('F2');
  await paste('甲\t1\r\n"乙\n丙"\t2.5%\r\n=B2*2\t2026-12-24\r\n');
  check('a block of 3 rows and 2 columns lands in 6 cells', !!await stored('F2', '甲') && (await inFile('F3')).value === '乙\n丙' && (await inFile('F4')).formula === 'B2*2'
    && (await inFile('G2')).value === 1 && (await inFile('G3')).value === 0.025 && (await inFile('G4')).value === 46380, [await inFile('F3'), await inFile('G3'), await inFile('G4')]);
  await shot('sheet-4-pasted');
  await press('Control+z');
  check('one undo takes the whole block back', await until(async () => await inFile('F2') === null) && (await inFile('G3')).value === '001234' && await inFile('F4') === null, [await inFile('F2'), await inFile('G3')]);
  await clickCell('A6');
  await press('Delete');
  check('delete empties the cell', await until(async () => !(await inFile('A6'))?.kind), await inFile('A6'));

  // 5
  await clickCell('A4');
  await press('Control+b');
  check('ctrl+b makes the cell bold', await until(async () => (await inFile('A4')).look.bold === true) && await until(async () => await button('粗体').getAttribute('aria-pressed') === 'true'), await inFile('A4'));
  await button('底色').click();
  await page.getByRole('button', { name: '#F59E0B' }).click();
  await button('居中').click();
  check('fill and alignment are stored', await until(async () => { const { look } = await inFile('A4'); return look.fill === '#F59E0B' && look.align === 'center' && look.bold; }), await inFile('A4'));
  await clickCell('C3');
  const typeName = async () => (await button('数字格式').innerText()).trim();
  check('the bar names the type of the cell and the unit of the font size', await typeName() === '常规' && /^\s*磅\s*$/.test(await sheetView.locator('.ace-slide-number').innerText()), [await typeName(), await sheetView.locator('.ace-slide-number').innerText()]);
  await button('数字格式').click();
  await shot('sheet-5-types');
  await page.getByRole('button', { name: /^百分比/ }).click();
  check('a number format changes the look, not the value', await until(async () => { const now = await inFile('C3'); return now.look.format === '0.00%' && now.value === 4.25; }), await inFile('C3'));
  check('the new type is shown', await until(async () => await typeName() === '百分比'), await typeName());
  check('a percentage is edited as a percentage', await until(async () => await formula() === '425%'), await formula());
  await shot('sheet-5-formats');

  // 6
  await press('Control+z');
  check('ctrl+z undoes the format', await until(async () => (await inFile('C3')).look.format !== '0.00%'));
  await press('Control+y');
  check('ctrl+y brings it back', await until(async () => (await inFile('C3')).look.format === '0.00%'));
  await press('Control+z');
  await until(async () => (await inFile('C3')).look.format !== '0.00%');
  await press('Control+Shift+z');
  check('ctrl+shift+z brings it back too', await until(async () => (await inFile('C3')).look.format === '0.00%'));
  await sheetView.locator('.x-spreadsheet-bottombar li').filter({ hasText: /^汇总 表$/ }).click();
  await clickCell('B2');
  const kept = await address();
  await open('report.docx');
  await page.locator('[data-document-preview="word"]').waitFor();
  await open('book.xlsx');
  await until(async () => await address().catch(() => '') === kept);
  check('sheet and cell survive a switch', await address() === kept && await sheetView.locator('.x-spreadsheet-bottombar li.active').innerText() === '汇总 表');
  await sheetView.locator('.x-spreadsheet-area, .x-spreadsheet-overlayer').first().click({ position: { x: 200, y: 200 } });
  await press('Control+z');
  check('undo still works after the switch', await until(async () => (await inFile('C3')).look.format !== '0.00%'));
  await sheetView.locator('.x-spreadsheet-bottombar li').filter({ hasText: /^销售$/ }).click();

  // 7
  await clickCell('B4');
  await page.keyboard.type('77');
  await outside('D11', [['别处']]);
  await sleep(2600);
  check('typing holds the update back', await field.inputValue() === '77' && await notice.innerText() === '文件在别处改过', await field.inputValue());
  await press('Enter');
  check('changes to different cells are both kept', !!await stored('B4', 77) && (await inFile('D11')).value === '别处', [await inFile('B4'), await inFile('D11')]);
  check('the notice is gone afterwards', await until(async () => await notice.count() === 0));
  await clickCell('B4');
  await page.keyboard.type('78');
  await outside('B4', [[500]]);
  await press('Enter');
  await notice.waitFor();
  check('the same cell asks first', (await notice.innerText()).startsWith('B4 在别处改成了「500」') && (await inFile('B4')).value === 500, await notice.innerText());
  await shot('sheet-7-conflict');
  await notice.getByRole('button', { name: '用新内容' }).click();
  await until(async () => await notice.count() === 0);
  await clickCell('B4');
  check('taking the new content drops mine', await until(async () => await formula() === '500') && (await inFile('B4')).value === 500, await formula());
  await page.keyboard.type('79');
  await outside('B4', [[600]]);
  await press('Enter');
  await notice.getByRole('button', { name: '保留我的' }).click();
  check('keeping mine stores it', !!await stored('B4', 79), await inFile('B4'));
  // 没在输入时,别处的修改自动出现。
  await clickCell('D11');
  await outside('D11', [['又改了']]);
  check('without input the change simply appears', await until(async () => await formula() === '又改了'), await formula());

  // 8
  if (process.platform === 'win32') {
    const hold = spawn('powershell', ['-NoProfile', '-Command',
      `$f=[IO.File]::Open('${book}','Open','Read','Read'); Write-Output held; Start-Sleep 5; $f.Close()`], { stdio: ['ignore', 'pipe', 'ignore'] });
    await new Promise((resolve) => { hold.stdout.once('data', resolve); });
    await clickCell('A5');
    await page.keyboard.type('西部大区');
    await press('Enter');
    await notice.waitFor();
    check('a file held by another program is waited for', (await notice.innerText()).startsWith('文件正被其他程序占用，关闭后自动保存') && (await inFile('A5')).value === '西部', await notice.innerText());
    await shot('sheet-8-busy');
    check('it is stored once the file is free', !!await until(async () => (await inFile('A5')).value === '西部大区', 15000) && await until(async () => await notice.count() === 0), await inFile('A5'));
  }

  // 全部撤销回到最初的字节(别处的修改在里面,所以只看内容)。
  fs.copyFileSync(original, path.join(workspace, 'plain.xlsx'));
  await page.route('**/api/documents/workbook?*', async (route) => {
    const response = await route.fetch();
    await route.fulfill({ response, body: JSON.stringify({ ...await response.json(), editable: false }) });
  });
  // 9
  await page.getByRole('button', { name: '刷新' }).first().click().catch(() => {});
  await page.locator('button[data-desktop-file-preview][data-desktop-file-path$="plain.xlsx"]').waitFor();
  await open('plain.xlsx');
  await until(async () => await sheetView.locator('[data-sheet-address]').count() > 0 && await field.count() === 0);
  await clickCell('B2');
  await page.keyboard.type('5');
  check('a read-only preview has nothing to edit with', await field.count() === 0 && await sheetView.locator('.ace-document-format').count() === 0
    && await sheetView.locator('[data-sheet-content]').innerText() === '12' && readBytes(path.join(workspace, 'plain.xlsx')).equals(fs.readFileSync(original)));
});
