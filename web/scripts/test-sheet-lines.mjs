// Excel 预览里的撤销和拖边线。不在 pnpm test 里,用法同 test-document-preview.mjs。
//   1. 正在输入时 Ctrl+Z 一次丢掉打的字,格子还是原来的内容,Ctrl+Y 找得回来;打开了没改时退的是上一步;公式栏一样;
//   2. 撤销和重做跳到变了的格子,在别的工作表里也一样;
//   3. 任意一格的右边线、下边线都能拖:列宽行高存进文件,一次撤销退回,选中的整列一起变;合并的格子里面没有边线;
//   4. 在边线上点一下、双击照样是选中和打开格子,拖到一半按 Esc 不改;缩放以后照样准;
//   5. 不能改的文件也能拖,只是看着方便,不存。
import fs from 'node:fs';
import path from 'node:path';
import { book, changedParts, check, readBytes, repo, runDocumentTest, sleep, until, workspace, zipParts } from './document-fixture.mjs';

await runDocumentTest(async ({ page, api, shot, sheetView, formula, open, clickCell }) => {
  const field = sheetView.locator('.ace-sheet-field');
  const address = () => sheetView.locator('[data-sheet-address]').innerText();
  const press = (keys) => page.keyboard.press(keys);
  const workbook = async (name = 'book.xlsx') => (await api('GET', `/api/documents/workbook?${new URLSearchParams({ cwd: workspace, path: name })}`))[1];
  const sheetOf = async (name) => (await workbook(name)).sheets.find((sheet) => sheet.name === '销售');
  const inFile = async (cell) => (await sheetOf()).cells.find((item) => item[0] === Number(cell.slice(1)) && item[1] === cell.charCodeAt(0) - 64)?.[4] ?? null;
  const widthOf = async (letter) => {
    const at = letter.charCodeAt(0) - 64;
    return (await sheetOf()).columns.find(([first, last]) => first <= at && at <= last)?.[2] ?? null;
  };
  const heightOf = async (row) => (await sheetOf()).rows.find(([at]) => at === row)?.[1] ?? null;
  const stored = (cell, want) => until(async () => await inFile(cell) === want);
  const closed = () => until(async () => await field.getAttribute('data-open') === null);
  // 这一格在屏幕上的位置。选中框画得比格子小 3 像素。
  const box = async (cell, scale = 1) => {
    await clickCell(cell);
    const { x, y, width, height } = await sheetView.locator('.x-spreadsheet-selector-area:visible').first().boundingBox();
    return { x, y, width: width + 3 * scale, height: height + 3 * scale };
  };
  const drag = async (x, y, dx, dy) => {
    await page.mouse.move(x, y);
    await page.mouse.down();
    await page.mouse.move(x + dx / 2, y + dy / 2, { steps: 4 });
    await page.mouse.move(x + dx, y + dy, { steps: 4 });
  };
  const cursorAt = async (x, y) => {
    await page.mouse.move(x, y);
    return sheetView.locator('.x-spreadsheet-overlayer').evaluate((node) => getComputedStyle(node).cursor);
  };
  const near = (a, b, by = 2) => Math.abs(a - b) <= by;

  await open('book.xlsx');
  await sheetView.locator('.x-spreadsheet-overlayer').waitFor({ timeout: 30000 });
  await page.waitForTimeout(400);

  // 1
  await clickCell('B2');
  await page.keyboard.type('31');
  await press('Enter');
  await stored('B2', 31);
  await clickCell('B3');
  const three = await formula();
  await page.keyboard.type('456');
  await press('Control+z');
  check('undo while typing drops what was typed at once', await closed() && await formula() === three && await inFile('B2') === 31, [await formula(), await inFile('B2')]);
  await press('Enter');
  check('the cell keeps its content after that', String(await inFile('B3')) === three, await inFile('B3'));
  await clickCell('B3');
  await page.keyboard.type('457');
  await press('Control+z');
  await press('Control+y');
  check('redo brings the typing back', await until(async () => await field.inputValue() === '457' && await field.getAttribute('data-open') === 'true'), await field.inputValue());
  await press('Escape');
  await page.mouse.dblclick(...await clickCell('B3'));
  await until(async () => await field.getAttribute('data-open') === 'true');
  await press('Control+z');
  check('with nothing typed, undo takes back the last change', await closed() && await stored('B2', 12), await inFile('B2'));
  check('and goes to the cell that changed', await until(async () => await address() === 'B2'), await address());
  await press('Control+y');
  await stored('B2', 31);
  await until(async () => await address() === 'B2'); // 存好以后选区才跳过去,等它跳完再点别处
  await clickCell('B3');
  await sheetView.locator('[data-sheet-content]').click();
  await press('End');
  await page.keyboard.type('9');
  await press('Control+z');
  check('the formula bar does the same', await closed() && await formula() === three && await inFile('B2') === 31, await formula());
  await shot('lines-1');

  // 2
  await sheetView.locator('.x-spreadsheet-bottombar li').filter({ hasText: /^汇总 表$/ }).click();
  await press('Control+z');
  check('undo shows the sheet it changed', await stored('B2', 12) && await until(async () => await sheetView.locator('.x-spreadsheet-bottombar li.active').innerText() === '销售' && await address() === 'B2'), await address());

  // 3
  const start = await box('C4');
  const [right, middle] = [start.x + start.width, start.y + start.height / 2];
  check('the pointer shows that the border can be dragged', await cursorAt(right, middle) === 'col-resize' && await cursorAt(start.x + start.width / 2, start.y + start.height) === 'row-resize'
    && !/resize/.test(await cursorAt(start.x + start.width / 2, middle)));
  const parts = zipParts(book);
  await drag(right, middle, 45, 0);
  await shot('lines-3-dragging');
  await page.mouse.up();
  check('dragging the border of any cell makes the column wider', await until(async () => near((await box('C4')).width, start.width + 45)), [start.width, (await box('C4')).width]);
  const wide = await until(() => widthOf('C'));
  check('the width is stored', wide && near(wide, (start.width + 45) / 8, 0.3), wide);
  check('only the worksheet changed', changedParts(parts, zipParts(book)).join() === 'xl/worksheets/sheet1.xml', changedParts(parts, zipParts(book)));
  await press('Control+z');
  check('one undo gives the old width back', await until(async () => near((await box('C4')).width, start.width)) && await widthOf('C') !== wide, (await box('C4')).width);
  const row = await box('C4');
  await drag(row.x + row.width / 2, row.y + row.height, 0, 21);
  await page.mouse.up();
  check('the lower border makes the row higher', await until(async () => near((await box('C4')).height, row.height + 21)) && near(await heightOf(4), (row.height + 21) * 0.75, 1.5), [row.height, await heightOf(4)]);
  const narrow = await box('B5');
  await drag(narrow.x + narrow.width, narrow.y + 10, -400, 0);
  await page.mouse.up();
  check('a column cannot be dragged away', await until(async () => (await box('B5')).width < 24) && await widthOf('B') > 0, await widthOf('B'));
  await press('Control+z');
  await until(async () => near((await box('B5')).width, narrow.width));
  // 整列选中后拖其中一列的边线。
  const [first, second] = [await box('C3'), await box('D3')];
  const top = (await sheetView.locator('.x-spreadsheet-overlayer').boundingBox()).y + 10;
  await page.mouse.move(first.x + first.width / 2, top);
  await page.mouse.down();
  await page.mouse.move(second.x + second.width / 2, top, { steps: 5 });
  await page.mouse.up();
  check('the header selects whole columns', await address() === 'C1:D100' || /^C1:D\d+$/.test(await address()), await address());
  await drag(second.x + second.width, second.y + 8, 20, 0);
  await page.mouse.up();
  check('selected columns change together', await until(async () => await widthOf('C') === await widthOf('D') && near(await widthOf('D'), (second.width + 20) / 8, 0.3)), [await widthOf('C'), await widthOf('D')]);
  await shot('lines-3-done');
  await press('Control+z');
  await until(async () => await widthOf('D') === null);
  await page.mouse.click(first.x + 20, first.y + 10);
  await until(async () => near((await box('C4').catch(() => first)).width, first.width) && await address() === 'C4'); // 画面也换回原来的宽度,下面才量得准

  // 4
  const cell = await box('C5');
  await page.mouse.click(cell.x + cell.width - 1, cell.y + cell.height / 2);
  check('a click on a border still selects the cell', await address() === 'C5', await address());
  await clickCell('A1');
  await page.mouse.dblclick(cell.x + cell.width - 1, cell.y + cell.height / 2);
  check('a double click there opens it', await until(async () => await field.getAttribute('data-open') === 'true') && await address() === 'C5', await address());
  await press('Escape');
  const bytes = readBytes(book);
  await drag(cell.x + cell.width, cell.y + cell.height / 2, 60, 0);
  await press('Escape');
  await page.mouse.up();
  await sleep(400);
  check('escape gives a drag up', readBytes(book).equals(bytes) && near((await box('C5')).width, cell.width), (await box('C5')).width);
  await sheetView.hover();
  await page.keyboard.down('Control');
  await page.mouse.wheel(0, -120);
  await page.keyboard.up('Control');
  const zoomed = await until(async () => { const now = await box('C5'); return now.width > cell.width + 2 && now; });
  await drag(zoomed.x + zoomed.width, zoomed.y + zoomed.height / 2, 50, 0);
  await page.mouse.up();
  check('it stays under the pointer when zoomed', await until(async () => near((await box('C5')).width, zoomed.width + 50, 3)), [zoomed.width, (await box('C5')).width]);

  // 5
  const plain = path.join(workspace, 'plain.xlsx');
  fs.copyFileSync(path.join(repo, 'tests/fixtures/documents/features.xlsx'), plain);
  await page.route('**/api/documents/workbook?*', async (route) => {
    const response = await route.fetch();
    await route.fulfill({ response, body: JSON.stringify({ ...await response.json(), editable: false }) });
  });
  await page.getByRole('button', { name: '刷新' }).first().click().catch(() => {});
  await page.locator('button[data-desktop-file-preview][data-desktop-file-path$="plain.xlsx"]').waitFor();
  const saved = readBytes(plain);
  await open('plain.xlsx');
  await until(async () => await sheetView.locator('[data-sheet-address]').count() > 0 && await field.count() === 0);
  const shown = await box('C4');
  await drag(shown.x + shown.width, shown.y + shown.height / 2, 40, 0);
  await page.mouse.up();
  check('a read-only file is only shown wider', await until(async () => near((await box('C4')).width, shown.width + 40, 3)) && readBytes(plain).equals(saved), [shown.width, (await box('C4')).width]);
});
