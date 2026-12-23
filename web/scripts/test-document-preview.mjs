// Word 和 Excel 预览的端到端核对:真实 daemon(桌面版托管、隔离的用户目录)+ 假模型服务 + 完整的 ACECode 页面。
// 不在 pnpm test 里。先 `pnpm build`,再在 web 目录运行:
//   ACE_DAEMON_BINARY=<acecode(.exe)> ACE_PLAYWRIGHT_MODULE=<playwright/index.mjs> [ACE_CHROMIUM_EXECUTABLE=…] \
//     node scripts/test-document-preview.mjs [--keep=<目录>]
// --keep 留下截图。
//   1. Word:选中文字能写批注,引用标着段落编号,预览里显示编号;同一段里两处批注分开;
//   2. Excel:点格子看到地址和公式,拖选几格、点按钮、右键都能批注;
//   3. 一起发送后模型拿到位置和版本号,按它直接改得动;改完两个预览自己换成新内容,编号收起,看到的位置不变;
//   4. 别的程序改了文件:预览跟着变;写到一半的文件不会把预览弄坏;正在写批注时先不换;
//   5. 切到别的文件再回来,停在原来的工作表和滚动位置;删掉的文件、设了密码的文件说明原因;
//   6. 代码和 Markdown 的批注也有编号气泡,指着选中的字;
//   7. 各种写法的分页都换页,换页后的段落照样能改。
import fs from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';
import { book, check, contentText, readBytes, repo, requests, shortHash, until, word, workspace, runDocumentTest } from './document-fixture.mjs';

fs.writeFileSync(path.join(workspace, 'locked.docx'), Buffer.concat([Buffer.from('d0cf11e0a1b11ae1', 'hex'), Buffer.alloc(600)]));
fs.writeFileSync(path.join(workspace, 'demo.js'), 'const total = 12;\n\nfunction add(left, right) {\n  return left + right;\n}\n');
fs.writeFileSync(path.join(workspace, 'notes.md'), '# 说明\n\n这一段写着为什么要改。\n\n- 第一条\n- 第二条\n');

// 样例的正文换成几种分页写法:Ctrl+Enter、句子前面的分页符、段前分页、一段里两个、连续分节。
const JSZip = createRequire(createRequire(import.meta.url).resolve('docx-preview'))('jszip');
const zip = await JSZip.loadAsync(readBytes(word));
const paged = (await zip.file('word/document.xml').async('string')).replace(/(<w:body>)[^]*(<\/w:body>)/, (_, open, close) => {
  const p = (body, properties = '') => `<w:p>${properties && `<w:pPr>${properties}</w:pPr>`}<w:r>${body}</w:r></w:p>`;
  const t = (text) => `<w:t>${text}</w:t>`;
  const page = '<w:br w:type="page"/>';
  const size = '<w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1440" w:right="1440" w:bottom="1440" w:left="1440"/>';
  return `${open}${p(t('第一页'))}${p(page)}${p(t('第二页'))}${p(page + t('第三页'))}${p(t('第四页'), '<w:pageBreakBefore/>')}`
    + `${p(t('四') + page + t('五') + page + t('六'))}${p(t('同一页'), `<w:sectPr>${size}</w:sectPr>`)}${p(t('还是这页'))}<w:sectPr><w:type w:val="continuous"/>${size}</w:sectPr>${close}`;
});
fs.writeFileSync(path.join(workspace, 'pages.docx'), await zip.file('word/document.xml', paged).generateAsync({ type: 'nodebuffer', compression: 'DEFLATE' }));

await runDocumentTest(async ({
  page, idle, shot, composer, wordView, sheetView, paragraph, popover, float, annotate, marks, tips, open, request, selectWords, selectIn, clickCell, formula,
}) => {
  // 1
  await open('report.docx');
  await paragraph(5).waitFor({ timeout: 30000 });
  await page.waitForTimeout(500);
  check('every paragraph is numbered as docx_read numbers it',
    (await paragraph(5).innerText()).includes('1200') && (await paragraph(4).innerText()).includes('一、经营情况'));
  await shot('1-word');
  await selectWords(5, '1200 万元');
  await float.waitFor();
  const buttons = await float.locator('button').evaluateAll((list) => list.map((node) => node.getAttribute('aria-label')));
  check('selected text can be annotated', buttons.join('|').startsWith('添加批注|减小字号'), buttons);
  await shot('1-actions');
  await annotate();
  await request('改成 1300 万元');
  await selectWords(5, '本季度');
  await annotate();
  await request('写明是第四季度');
  check('two requests in one paragraph are numbered separately', (await marks()).join() === '1,2', await marks());
  check('every bubble points at its words', (await tips()).every((away) => away <= 2), await tips());
  check('the quote names the paragraph', await composer.getByText('report.docx 第 5 段').count() === 2, await composer.innerText());
  await shot('1-requests');

  // 右键菜单
  await selectWords(7, '华东区');
  await float.waitFor();
  const at = await page.evaluate(() => { const r = getSelection().getRangeAt(0).getBoundingClientRect(); return [r.left + r.width / 2, r.top + r.height / 2]; });
  await page.mouse.click(...at, { button: 'right' });
  await page.getByRole('menuitem', { name: '添加批注', exact: true }).click();
  await popover.locator('textarea').press('Escape');
  await popover.waitFor({ state: 'detached' });

  // 2
  await open('book.xlsx');
  await sheetView.locator('.x-spreadsheet-overlayer').waitFor({ timeout: 30000 });
  await sheetView.locator('[data-sheet-address]').waitFor();
  await clickCell('D2');
  check('the bar shows the formula of the selected cell', (await formula()).startsWith('='), await formula());
  check('one selected cell does not cover its neighbours with buttons', await float.count() === 0);
  await sheetView.locator('.ace-sheet-bar').getByRole('button', { name: '添加批注' }).click();
  await request('金额保留两位小数');
  const from = await clickCell('A2');
  const to = await clickCell('B3');
  await page.mouse.move(...from);
  await page.mouse.down();
  await page.mouse.move(...to, { steps: 6 });
  await page.mouse.up();
  await float.waitFor();
  await shot('2-range');
  await annotate();
  await request('数量改成 99');
  check('cells carry their own numbers', (await marks()).join() === '1,2', await marks());
  check('every bubble points at its cells', (await tips()).length === 2 && (await tips()).every((away) => away <= 2), await tips());
  check('the quote names sheet and cells', await composer.getByText('book.xlsx 销售!A2:B3').count() === 1, await composer.innerText());
  await shot('2-sheet');
  const right = await clickCell('B4');
  await page.mouse.click(...right, { button: 'right' });
  await page.getByRole('menuitem', { name: '添加批注', exact: true }).waitFor();
  check('the cell menu offers the same action', await sheetView.locator('[data-sheet-address]').innerText() === 'B4');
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
    return await formula() === '99';
  }), await formula());
  await clickCell('B8');
  check('a formula waiting to be recalculated is still there', await formula() === '=SUM(B2:B5)', await formula());
  check('numbers are put away once the file has changed', await until(async () => (await marks()).length === 0), await marks());
  await shot('3-sheet-after');
  await open('report.docx');
  check('the document shows the new text', await until(async () => (await paragraph(5).innerText().catch(() => '')).includes('1300')), await paragraph(5).innerText());
  check('old numbers do not come back on the changed document', (await marks()).length === 0, await marks());
  await shot('3-word-after');

  // 4
  const scroller = wordView.locator('.ace-side-docx-preview');
  const top = await scroller.evaluate((node) => { node.scrollTo(0, 240); return new Promise((done) => { requestAnimationFrame(() => requestAnimationFrame(() => done(node.scrollTop))); }); });
  const edited = readBytes(word);
  fs.writeFileSync(word, edited.subarray(0, 4000));
  await page.waitForTimeout(2600);
  check('a half-written file leaves the preview as it was', await paragraph(5).innerText().then((text) => text.includes('1300'), () => false));
  fs.copyFileSync(path.join(repo, 'tests/fixtures/documents/features.docx'), word);
  check('a file changed by another program is shown', await until(async () => (await paragraph(5).innerText().catch(() => '')).includes('1200')));
  check('the scroll position stays', top > 0 && Math.abs(await scroller.evaluate((node) => node.scrollTop) - top) < 2, top);
  await selectWords(7, '华东区');
  await annotate();
  await popover.locator('textarea').fill('写到一半');
  fs.writeFileSync(word, edited);
  await page.waitForTimeout(2600);
  check('writing an annotation is not interrupted by an update', await popover.locator('textarea').inputValue() === '写到一半' && (await paragraph(5).innerText()).includes('1200'));
  await popover.locator('textarea').press('Escape');
  check('the update follows afterwards', await until(async () => (await paragraph(5).innerText().catch(() => '')).includes('1300')));

  // 5
  const kept = await scroller.evaluate((node) => { node.scrollTo(0, 300); return new Promise((done) => { requestAnimationFrame(() => requestAnimationFrame(() => done(node.scrollTop))); }); });
  await open('book.xlsx');
  await sheetView.locator('[data-sheet-address]').waitFor();
  await sheetView.locator('.x-spreadsheet-bottombar li').filter({ hasText: /^汇总 表$/ }).click();
  await clickCell('B2');
  check('the bar follows the sheet', await formula() === '=总数+1', await formula());
  await open('report.docx');
  await paragraph(5).waitFor();
  check('a reopened document stays where it was', Math.abs(await scroller.evaluate((node) => node.scrollTop) - kept) < 2, [kept, await scroller.evaluate((node) => node.scrollTop)]);
  await open('book.xlsx');
  await sheetView.locator('[data-sheet-address]').waitFor();
  check('a reopened workbook keeps its sheet and cell', await sheetView.locator('[data-sheet-address]').innerText() === 'B2'
    && await formula() === '=总数+1', await sheetView.innerText());
  await shot('5-reopened');
  await open('locked.docx');
  await page.getByText('这个文件设了密码，无法打开').waitFor();
  check('a protected file says why it cannot be shown', true);
  await shot('5-locked');

  // 6
  const mark = '.ace-selection-reference-mark';
  for (const [file, scope, texts] of [['demo.js', '.ace-line-table', ['total', 'left + right']], ['notes.md', '.ace-side-markdown-preview', ['说明', '为什么要改']]]) {
    await open(file);
    for (const text of texts) {
      await selectIn(page.locator(scope), text);
      await popover.getByRole('button', { name: '添加批注', exact: true }).click();
      await request(`改 ${text}`);
    }
    const numbers = () => page.locator('.ace-selection-annotation-bubble-number').allInnerTexts();
    check(`annotations on ${file} are numbered`, await until(async () => (await numbers()).join() === '1,2'), await numbers());
    check(`every bubble points at its words in ${file}`, (await tips(mark)).every((away) => away <= 2), await tips(mark));
    await shot(`6-${file}`);
    // 不写文字的引用也有编号、气泡和高亮。
    const before = await composer.getByRole('button', { name: '移除引用上下文' }).count();
    await selectIn(page.locator(scope), file === 'demo.js' ? 'return' : '一段');
    await popover.getByRole('button', { name: '添加批注', exact: true }).click();
    await request('');
    check(`a quote without a note is marked the same way in ${file}`, await until(async () => await composer.getByRole('button', { name: '移除引用上下文' }).count() === before + 1
      && (await numbers()).join() === '1,2,3') && (await tips(mark)).every((away) => away <= 2), [before, await numbers(), await tips(mark)]);
    await shot(`6-${file}-quote`);
  }

  // 7
  await open('pages.docx');
  await paragraph(1).waitFor();
  const shown = () => wordView.locator('section.ace-docx-preview-doc').evaluateAll((list) => list.map((node) => [...node.querySelectorAll('article p')].map((item) => item.textContent).filter(Boolean).join()));
  const pagesWanted = ['第一页', '第二页', '第三页', '第四页,四', '五', '六,同一页,还是这页'];
  check('every kind of page break starts a new page', await until(async () => (await shown()).join('|') === pagesWanted.join('|')), await shown());
  await shot('7-pages');
  await page.waitForTimeout(700); // 第一次打开会按面板大小缩放一次
  await paragraph(5).click();
  await wordView.locator('[contenteditable="true"]').first().waitFor();
  await page.keyboard.press('End');
  await page.keyboard.insertText('改过');
  await paragraph(1).click(); // 点到别的段落就存上
  check('a paragraph set to start a page can still be edited', await until(async () => (await shown())[3] === '第四页改过,四') && (await shown()).length === 6, await shown());
});
