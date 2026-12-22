// Word 和 Excel 预览的端到端核对:真实 daemon(桌面版托管、隔离的用户目录)+ 假模型服务 + 完整的 ACECode 页面。
// 不在 pnpm test 里。先 `pnpm build`,再在 web 目录运行:
//   ACE_DAEMON_BINARY=<acecode(.exe)> ACE_PLAYWRIGHT_MODULE=<playwright/index.mjs> [ACE_CHROMIUM_EXECUTABLE=…] \
//     node scripts/test-document-preview.mjs [--keep=<目录>]
// --keep 留下截图。
//   1. Word:选中文字能向 AI 提要求,引用标着段落编号,预览里显示编号;同一段里两处要求分开;
//   2. Excel:点格子看到地址和公式,拖选几格、点按钮、右键都能提要求;
//   3. 一起发送后模型拿到位置和版本号,按它直接改得动;改完两个预览自己换成新内容,编号收起,看到的位置不变;
//   4. 别的程序改了文件:预览跟着变;写到一半的文件不会把预览弄坏;正在写要求时先不换;
//   5. 切到别的文件再回来,停在原来的工作表和滚动位置;删掉的文件、设了密码的文件说明原因。
import fs from 'node:fs';
import path from 'node:path';
import { book, check, contentText, repo, requests, shortHash, until, word, workspace, runDocumentTest } from './document-fixture.mjs';

fs.writeFileSync(path.join(workspace, 'locked.docx'), Buffer.concat([Buffer.from('d0cf11e0a1b11ae1', 'hex'), Buffer.alloc(600)]));

await runDocumentTest(async ({
  page, idle, shot, composer, wordView, sheetView, paragraph, popover, marks, open, request, selectWords, clickCell,
}) => {
  // 1
  await open('report.docx');
  await paragraph(5).waitFor({ timeout: 30000 });
  await page.waitForTimeout(500);
  check('every paragraph is numbered as docx_read numbers it',
    (await paragraph(5).innerText()).includes('1200') && (await paragraph(4).innerText()).includes('一、经营情况'));
  await shot('1-word');
  await selectWords(5, '1200 万元');
  await popover.waitFor();
  const buttons = await popover.locator('button').allInnerTexts();
  check('selected text offers a request to the AI', buttons.map((text) => text.trim()).join('|').startsWith('引用到聊天|向 AI 提要求'), buttons);
  await shot('1-actions');
  await popover.getByText('向 AI 提要求').click();
  await request('改成 1300 万元');
  await selectWords(5, '本季度');
  await popover.getByText('向 AI 提要求').click();
  await request('写明是第四季度');
  check('two requests in one paragraph are numbered separately', (await marks()).join() === '1,2', await marks());
  check('the quote names the paragraph', await composer.getByText('report.docx 第 5 段').count() === 2, await composer.innerText());
  await shot('1-requests');

  // 右键菜单
  await selectWords(7, '华东区');
  await popover.waitFor();
  const at = await page.evaluate(() => { const r = getSelection().getRangeAt(0).getBoundingClientRect(); return [r.left + r.width / 2, r.top + r.height / 2]; });
  await page.mouse.click(...at, { button: 'right' });
  await page.getByRole('menuitem', { name: '向 AI 提要求' }).click();
  await popover.locator('textarea').press('Escape');
  await popover.waitFor({ state: 'detached' });

  // 2
  await open('book.xlsx');
  await sheetView.locator('.x-spreadsheet-overlayer').waitFor({ timeout: 30000 });
  await sheetView.locator('[data-sheet-address]').waitFor();
  await clickCell('D2');
  check('the bar shows the formula of the selected cell', (await sheetView.locator('[data-sheet-content]').innerText()).startsWith('='), await sheetView.locator('[data-sheet-content]').innerText());
  check('one selected cell does not cover its neighbours with buttons', await popover.count() === 0);
  await sheetView.getByRole('button', { name: '向 AI 提要求' }).click();
  await request('金额保留两位小数');
  const from = await clickCell('A2');
  const to = await clickCell('B3');
  await page.mouse.move(...from);
  await page.mouse.down();
  await page.mouse.move(...to, { steps: 6 });
  await page.mouse.up();
  await popover.waitFor();
  await shot('2-range');
  await popover.getByText('向 AI 提要求').click();
  await request('数量改成 99');
  check('cells carry their own numbers', (await marks()).join() === '1,2', await marks());
  check('the quote names sheet and cells', await composer.getByText('book.xlsx 销售!A2:B3').count() === 1, await composer.innerText());
  await shot('2-sheet');
  const right = await clickCell('B4');
  await page.mouse.click(...right, { button: 'right' });
  await page.getByRole('menuitem', { name: '向 AI 提要求' }).waitFor();
  check('the cell menu offers the same actions', await sheetView.locator('[data-sheet-address]').innerText() === 'B4'
    && await page.getByRole('menuitem', { name: '引用到聊天' }).count() === 1);
  await page.keyboard.press('Escape');

  // 3
  const revisions = [shortHash(word), shortHash(book)];
  const plan = [
    ['docx_edit', { file_path: 'report.docx', revision: 'REVISION(report.docx)', edits: [
      { action: 'replace_text', paragraph: 5, find: '1200', replace: '1300' }, { action: 'replace_text', paragraph: 5, find: '本季度', replace: '第四季度' }] }],
    ['xlsx_edit', { file_path: 'book.xlsx', revision: 'REVISION(book.xlsx)', edits: [{ action: 'set_cells', sheet: '销售', cell: 'B2', values: [[99]] }] }],
  ];
  await composer.locator('[data-slate-editor="true"]').click();
  await page.keyboard.insertText(`按批注改 CALL ${JSON.stringify(plan)}`);
  await page.keyboard.press('Enter');
  await until(() => requests.length > 0);
  await idle();
  const prompt = contentText(requests[0].messages.filter((message) => message.role === 'user').at(-1).content);
  check('the model gets places and versions', prompt.includes(`report.docx (paragraph 5, revision ${revisions[0]})`)
    && prompt.includes(`book.xlsx (销售!A2:B3, revision ${revisions[1]})`), prompt);
  check('the model gets what was selected and what was asked', ['1200 万元', '改成 1300 万元', '写明是第四季度', 'D2: =', 'A2: 华东 | B2: 12', '数量改成 99'].every((text) => prompt.includes(text)), prompt);
  const results = requests.at(-1).messages.filter((message) => message.role === 'tool').map((message) => contentText(message.content));
  check('both files are changed without reading them first', shortHash(word) !== revisions[0] && shortHash(book) !== revisions[1], results);
  check('the open sheet shows the new value', await until(async () => {
    await clickCell('B2');
    return await sheetView.locator('[data-sheet-content]').innerText() === '99';
  }), await sheetView.locator('[data-sheet-content]').innerText());
  await clickCell('B8');
  check('a formula waiting to be recalculated is still there', await sheetView.locator('[data-sheet-content]').innerText() === '=SUM(B2:B5)',
    await sheetView.locator('[data-sheet-content]').innerText());
  check('numbers are put away once the file has changed', await until(async () => (await marks()).length === 0), await marks());
  await shot('3-sheet-after');
  await open('report.docx');
  check('the document shows the new text', await until(async () => (await paragraph(5).innerText().catch(() => '')).includes('1300')), await paragraph(5).innerText());
  check('old numbers do not come back on the changed document', (await marks()).length === 0, await marks());
  await shot('3-word-after');

  // 4
  const scroller = wordView.locator('.ace-side-docx-preview');
  const top = await scroller.evaluate((node) => { node.scrollTo(0, 240); return new Promise((done) => { requestAnimationFrame(() => requestAnimationFrame(() => done(node.scrollTop))); }); });
  const edited = fs.readFileSync(word);
  fs.writeFileSync(word, edited.subarray(0, 4000));
  await page.waitForTimeout(2600);
  check('a half-written file leaves the preview as it was', await paragraph(5).innerText().then((text) => text.includes('1300'), () => false));
  fs.copyFileSync(path.join(repo, 'tests/fixtures/documents/features.docx'), word);
  check('a file changed by another program is shown', await until(async () => (await paragraph(5).innerText().catch(() => '')).includes('1200')));
  check('the scroll position stays', top > 0 && Math.abs(await scroller.evaluate((node) => node.scrollTop) - top) < 2, top);
  await selectWords(7, '华东区');
  await popover.getByText('向 AI 提要求').click();
  await popover.locator('textarea').fill('写到一半');
  fs.writeFileSync(word, edited);
  await page.waitForTimeout(2600);
  check('writing a request is not interrupted by an update', await popover.locator('textarea').inputValue() === '写到一半' && (await paragraph(5).innerText()).includes('1200'));
  await popover.locator('textarea').press('Escape');
  check('the update follows afterwards', await until(async () => (await paragraph(5).innerText().catch(() => '')).includes('1300')));

  // 5
  const kept = await scroller.evaluate((node) => { node.scrollTo(0, 300); return new Promise((done) => { requestAnimationFrame(() => requestAnimationFrame(() => done(node.scrollTop))); }); });
  await open('book.xlsx');
  await sheetView.locator('[data-sheet-address]').waitFor();
  await sheetView.locator('.x-spreadsheet-bottombar li').filter({ hasText: /^汇总 表$/ }).click();
  await clickCell('B2');
  check('the bar follows the sheet', await sheetView.locator('[data-sheet-content]').innerText() === '=总数+1', await sheetView.locator('[data-sheet-content]').innerText());
  await open('report.docx');
  await paragraph(5).waitFor();
  check('a reopened document stays where it was', Math.abs(await scroller.evaluate((node) => node.scrollTop) - kept) < 2, [kept, await scroller.evaluate((node) => node.scrollTop)]);
  await open('book.xlsx');
  await sheetView.locator('[data-sheet-address]').waitFor();
  check('a reopened workbook keeps its sheet and cell', await sheetView.locator('[data-sheet-address]').innerText() === 'B2'
    && await sheetView.locator('[data-sheet-content]').innerText() === '=总数+1', await sheetView.innerText());
  await shot('5-reopened');
  await open('locked.docx');
  await page.getByText('这个文件设了密码，无法打开').waitFor();
  check('a protected file says why it cannot be shown', true);
  await shot('5-locked');
});
