// 文件自带批注和撤销的端到端核对。不在 pnpm test 里,用法同 test-document-preview.mjs。
//   1. Word:列出已有的批注和正文里的标记,点哪边另一边都跟着;
//   2. 选中文字新建,回复、解决、重新打开、删除,正文不重画;Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z 一步步退回和重做;
//   3. 写到一半文件在别处改了:先不换,保存时换成新内容、批注跟到新的段号,确认后存得进去;选中的文字没了要求重新选;
//   4. 别处改过另一处之后撤销只退自己的;改过同一处时说明不能撤销;切走页签回来照样能撤销;
//   5. Excel:格子角上有标记,点批注切到那张表并选中;新建、回复,旧式备注只能修改和删除;
//   6. 没有批注的文件不出现列表;不能编辑时(普通浏览器)批注照样列出,没有修改的入口。
import fs from 'node:fs';
import path from 'node:path';
import { book, check, repo, runDocumentTest, until, word, workspace } from './document-fixture.mjs';

const fixture = (name) => path.join(repo, 'tests/fixtures/documents', name);
fs.copyFileSync(fixture('features.docx'), path.join(workspace, 'plain.docx'));
fs.copyFileSync(fixture('features.docx'), path.join(workspace, 'viewed.docx'));

await runDocumentTest(async ({ page, api, shot, wordView, sheetView, paragraph, popover, open, selectWords, clickCell }) => {
  const list = page.locator('.ace-document-comments');
  const cards = () => list.locator('article');
  const card = (text) => list.locator('article').filter({ hasText: text });
  const newForm = list.locator('[data-document-comment-new]');
  const field = (scope) => scope.locator('textarea');
  const markOf = (text) => card(text).getAttribute('data-document-comment').then((id) => page.locator(`[data-comment-mark="${id}"]`).first());
  const stored = async (file) => (await api('GET', `/api/documents/comments?${new URLSearchParams({ cwd: workspace, path: path.basename(file) })}`))[1].comments;
  // 别的程序改了文件:在副本上改好再盖过去,不进这份文件的撤销历史。
  const changeElsewhere = async (file, edits) => {
    const copy = path.join(workspace, `copy-${Date.now()}${path.extname(file)}`);
    fs.copyFileSync(file, copy);
    const name = path.basename(copy);
    const [, now] = await api('GET', `/api/documents/revision?${new URLSearchParams({ cwd: workspace, path: name })}`);
    const [status, body] = await api('POST', '/api/documents/edit', { cwd: workspace, path: name, revision: now.revision, edits });
    if (status !== 200) throw new Error(JSON.stringify(body));
    fs.copyFileSync(copy, file);
    fs.rmSync(copy);
  };
  const startWord = async (n, words) => {
    await selectWords(n, words);
    await popover.waitFor();
    await popover.getByRole('button', { name: '批注', exact: true }).click();
    await field(newForm).waitFor();
  };
  const press = async (keys) => { await page.keyboard.press(keys); };
  const saved = () => until(async () => await field(list).count() === 0);

  // 1
  await open('report.docx');
  await paragraph(5).waitFor({ timeout: 30000 });
  await list.waitFor();
  const original = await stored(word);
  check('the comments of the file are listed', await cards().count() === original.length && original.length > 1, [await list.innerText(), original]);
  await page.waitForTimeout(500);
  await shot('1-word');
  const last = original.at(-1);
  await card(last.messages[0].text).click();
  await page.waitForTimeout(300);
  const lastMark = await markOf(last.messages[0].text);
  const view = await wordView.locator('.ace-side-docx-preview').boundingBox();
  const at = await lastMark.boundingBox();
  check('clicking a comment scrolls to its text', !!at && at.y > view.y && at.y + at.height < view.y + view.height, [at, view]);
  check('its mark covers the quoted words', at && at.width > 8 && await lastMark.getAttribute('data-active') === 'true', at);
  await paragraph(5).scrollIntoViewIfNeeded();
  const first = original.find((item) => item.place === 'paragraph 5');
  const firstBox = await (await markOf(first.messages[0].text)).boundingBox();
  await page.mouse.click(firstBox.x + firstBox.width / 2, firstBox.y + firstBox.height / 2);
  check('clicking marked text selects its comment', await until(async () => await card(first.messages[0].text).getAttribute('data-active') === 'true'));
  await shot('1-word-marked');

  // 2
  await page.evaluate(() => { document.querySelector('[data-document-preview="word"] section').dataset.probe = 'kept'; });
  const kept = () => page.evaluate(() => !!document.querySelector('[data-probe="kept"]'));
  await selectWords(7, '华东区');
  await popover.waitFor();
  const actions = (await popover.locator('button').allInnerTexts()).map((text) => text.trim()).join('|');
  check('writing into the file and asking the AI are two actions', actions === '引用到聊天|向 AI 提要求|批注|发到侧边对话', actions);
  await shot('2-actions');
  await popover.getByRole('button', { name: '批注', exact: true }).click();
  check('the new comment takes the keyboard', await until(() => field(newForm).evaluate((node) => node === document.activeElement)));
  await page.keyboard.insertText('写清楚增长了多少');
  await shot('2-new');
  await press('Enter');
  await saved();
  const added = (await stored(word)).find((item) => item.messages[0].text === '写清楚增长了多少');
  check('it is saved on the selected words', added?.quote === '华东区' && added.place === 'paragraph 7', await stored(word));
  check('it carries a person\'s name, not the AI\'s', added && added.messages[0].author && added.messages[0].author !== 'ACECode', added);
  check('it shows today\'s time', added && Math.abs(new Date(added.messages[0].date).getTime() - Date.now()) < 120000, added);
  check('the page is not drawn again', await kept());
  const mine = card('写清楚增长了多少');
  await mine.click();
  await mine.getByRole('button', { name: '回复' }).click();
  await field(mine).fill('增长 20%');
  await field(mine).press('Enter');
  await saved();
  await mine.getByRole('button', { name: '标为已解决' }).click();
  check('replied and resolved', await until(async () => {
    const item = (await stored(word)).find((entry) => entry.messages[0].text === '写清楚增长了多少');
    return item.resolved && item.messages[1]?.text === '增长 20%';
  }), await stored(word));
  await until(async () => (await mine.innerText()).includes('已解决'));
  await shot('2-resolved');
  await mine.getByRole('button', { name: '重新打开' }).click();
  await until(async () => !(await mine.innerText()).includes('已解决'));
  await mine.getByRole('button', { name: '删除' }).click();
  check('deleted', await until(async () => await mine.count() === 0));
  await press('Control+z');
  check('undo brings it back with its reply', await until(async () => await mine.count() === 1 && (await mine.innerText()).includes('增长 20%')));
  await press('Control+z');
  await until(async () => (await mine.innerText()).includes('已解决'));
  await press('Control+z');
  await press('Control+z');
  check('undo steps back one change at a time', await until(async () => await mine.count() === 1 && !(await mine.innerText()).includes('增长 20%') && !(await mine.innerText()).includes('已解决')), await list.innerText());
  await press('Control+z');
  check('all the way back is the original file', await until(async () => fs.readFileSync(word).equals(fs.readFileSync(fixture('features.docx')))));
  await until(async () => await mine.count() === 0);
  await press('Control+y');
  await until(async () => await mine.count() === 1);
  await press('Control+Shift+z');
  check('Ctrl+Y and Ctrl+Shift+Z redo', await until(async () => (await mine.innerText()).includes('增长 20%')), await list.innerText());
  check('undo and redo do not draw the page again', await kept());

  // 3
  await startWord(8, '华南区');
  await page.keyboard.insertText('写到一半');
  await changeElsewhere(word, [{ action: 'insert_paragraphs', before: 5, text: '别处插的一段' }]);
  await page.waitForTimeout(2600);
  check('a comment being written holds the update back', await paragraph(5).innerText().then((text) => text.includes('1200')) && await wordView.getByText('文件在别处改过').count() === 1);
  await press('Enter');
  await field(newForm).waitFor();
  check('saving first shows the new content and keeps the words', await until(async () => (await newForm.innerText()).includes('确认位置后再保存一次')
    && (await paragraph(5).innerText()).includes('别处插的一段')) && await field(newForm).inputValue() === '写到一半', await newForm.innerText());
  await shot('3-changed');
  await field(newForm).press('Enter');
  await saved();
  const moved = (await stored(word)).find((item) => item.messages[0].text === '写到一半');
  check('it follows its paragraph to the new number', moved?.place === 'paragraph 9' && moved.quote === '华南区', await stored(word));
  await startWord(5, '别处插的一段');
  await page.keyboard.insertText('这段要删');
  await changeElsewhere(word, [{ action: 'delete_paragraphs', paragraph: 5 }]);
  await press('Enter');
  check('a comment whose text is gone asks for a new selection', await until(async () => (await newForm.innerText()).includes('请重新选择')) && await field(newForm).inputValue() === '这段要删', await newForm.innerText());
  await shot('3-lost');
  await selectWords(7, '增长');
  await popover.getByRole('button', { name: '批注', exact: true }).click();
  check('the words stay when another place is chosen', await field(newForm).inputValue() === '这段要删');
  await press('Enter');
  await saved();
  check('and are saved there', (await stored(word)).some((item) => item.quote === '增长' && item.messages[0].text === '这段要删'), await stored(word));

  // 4
  await changeElsewhere(word, [{ action: 'set_text', paragraph: 4, text: '别处改的标题' }]);
  await until(async () => (await paragraph(4).innerText().catch(() => '')).includes('别处改的标题'));
  await open('book.xlsx');
  await sheetView.locator('[data-sheet-address]').waitFor({ timeout: 30000 });
  await open('report.docx');
  await paragraph(4).waitFor();
  await paragraph(6).click();
  await press('Control+z');
  check('after switching files, undo still works and leaves other changes alone', await until(async () => await card('这段要删').count() === 0)
    && (await paragraph(4).innerText()).includes('别处改的标题'), await list.innerText());
  const half = (await stored(word)).find((item) => item.messages[0].text === '写到一半');
  await changeElsewhere(word, [{ action: 'reply_comment', comment: half.id, text: '别人回的' }]);
  await until(async () => await card('别人回的').count() === 1);
  await paragraph(6).click();
  await press('Control+z');
  check('a comment others answered is not taken away', await until(() => page.getByText('同一处之后又被改过，无法撤销').count()) > 0 && await card('写到一半').count() === 1);
  await shot('4-superseded');

  // 5
  await open('book.xlsx');
  await sheetView.locator('[data-sheet-address]').waitFor();
  await until(async () => await cards().count() === 2);
  await page.waitForTimeout(300);
  check('commented cells carry a mark', await sheetView.locator('.ace-document-comment-corner').count() === 2, await sheetView.locator('.ace-document-comment-corner').count());
  await shot('5-sheet');
  await sheetView.locator('.x-spreadsheet-bottombar li').filter({ hasText: /^汇总 表$/ }).click();
  await until(async () => await sheetView.locator('.ace-document-comment-corner').count() === 0);
  await card('数量对吗').click();
  check('clicking a comment opens its sheet and cell', await until(async () => await sheetView.locator('[data-sheet-address]').innerText() === 'B4')
    && await sheetView.locator('.ace-document-comment-corner').count() === 2 && await card('数量对吗').getAttribute('data-active') === 'true');
  const note = list.locator('[data-document-comment="销售!C3"]');
  await note.hover();
  const noteActions = await note.getByRole('button').evaluateAll((nodes) => nodes.map((node) => node.getAttribute('aria-label')));
  check('an old-style note can only be changed or deleted', noteActions.join() === '修改,删除', noteActions);
  await note.getByRole('button', { name: '修改' }).click();
  await field(note).fill('单价已确认');
  await field(note).press('Enter');
  await saved();
  await clickCell('D5');
  await sheetView.getByRole('button', { name: '批注', exact: true }).click();
  await field(newForm).fill('这里要核对');
  await page.waitForTimeout(400);
  await shot('5-new');
  await field(newForm).press('Enter');
  await saved();
  const cells = await stored(book);
  check('both are saved to their cells', cells.some((item) => item.place === '销售!D5' && item.messages[0].text === '这里要核对' && !item.note)
    && cells.some((item) => item.place === '销售!C3' && item.messages[0].text === '单价已确认' && item.note), cells);
  await clickCell('B4');
  await sheetView.getByRole('button', { name: '批注', exact: true }).click();
  check('a commented cell is answered instead of commented twice', await field(card('数量对吗')).count() === 1 && await newForm.count() === 0);
  await field(card('数量对吗')).press('Escape');
  await clickCell('B4');
  await press('Control+z');
  await press('Control+z');
  check('undo works from the grid', await until(async () => fs.readFileSync(book).equals(fs.readFileSync(fixture('features.xlsx')))), await stored(book));
  await page.setViewportSize({ width: 1000, height: 760 });
  await page.waitForTimeout(500);
  await shot('5-narrow');
  await page.setViewportSize({ width: 2200, height: 900 });
  await page.waitForTimeout(500);
  await shot('5-wide');

  // 6
  await open('plain.docx');
  await until(async () => await cards().count() > 0 && await paragraph(5).count() > 0);
  for (let left = await cards().count(); left > 0; left -= 1) {
    const top = cards().first();
    await top.click();
    await top.getByRole('button', { name: '删除' }).click();
    await until(async () => await cards().count() === left - 1);
  }
  check('a file without comments has no list', await list.count() === 0);
  await shot('6-none');
  await page.route('**/api/documents/document?*', async (route) => {
    const response = await route.fetch();
    await route.fulfill({ response, headers: { ...response.headers(), 'x-document-editable': '0' } });
  });
  await open('viewed.docx');
  await until(async () => await cards().count() === original.length && await paragraph(7).count() > 0);
  await cards().first().click();
  await selectWords(7, '华东区');
  await popover.waitFor();
  check('a read-only preview lists comments without ways to change them', await cards().count() === original.length
    && await list.getByRole('button').count() === 0 && await popover.getByRole('button', { name: '批注', exact: true }).count() === 0
    && await wordView.locator('[data-comment-mark]').count() > 0, await list.innerText());
});
