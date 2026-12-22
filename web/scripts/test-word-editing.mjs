// 在预览里改 Word 段落的端到端核对。不在 pnpm test 里,用法同 test-document-preview.mjs。
//   1. 点进一段改字:存进文件、只动正文部件、没动的字格式不变;连续改三段,滚动位置和页面都不跳;
//   2. 中文输入法、Esc 放弃、方向键换段、脚注删不掉;
//   3. 回车分段(标题后面接正文)、段内换行、段首退格和段尾删除合并、粘贴几行、表格里 Tab 换格子;
//   4. 不能改的段落点了说明原因;
//   5. 格式:选中几个字、整段、字号框、段落样式,选区留着;
//   6. 选中几段删除;打字时的撤销和文件的撤销,Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z;切走页签再回来也能撤销;
//   7. 别处改了:没打字时自动换上、光标留着;打着字时先不换,改的不是同一段两边都留下,同一段就问;
//   8. 文件被别的程序占着时等着,放开后自动存上;9. 不能编辑时点了也不能打字。
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { changedParts, check, repo, runDocumentTest, sleep, until, word, workspace, zipParts } from './document-fixture.mjs';

const original = path.join(repo, 'tests/fixtures/documents/features.docx');

await runDocumentTest(async ({ page, api, shot, changeElsewhere, wordView, sheetView, paragraph, float, open, selectWords }) => {
  const query = (name) => new URLSearchParams({ cwd: workspace, path: name });
  const outline = async () => (await api('GET', `/api/documents/outline?${query('report.docx')}`))[1].paragraphs;
  const text = async (n) => (await outline())[n - 1]?.text;
  const stored = (n, want) => until(async () => await text(n) === want);
  const shown = (n) => paragraph(n).evaluate((node) => node.textContent);
  const press = (keys) => page.keyboard.press(keys);
  const type = (value) => page.keyboard.insertText(value);
  const opened = () => wordView.locator('[data-document-paragraph][contenteditable="true"]');
  const openNumber = async () => (await opened().count() ? Number(await opened().first().getAttribute('data-document-paragraph')) : 0);
  const button = (name) => wordView.locator('.ace-document-format').getByRole('button', { name, exact: true });
  const notice = wordView.locator('.ace-document-outdated');
  const hint = wordView.locator('.ace-document-hint');
  const scroll = () => wordView.locator('.ace-side-docx-preview').evaluate((node) => node.scrollTop);
  const outside = (edits) => changeElsewhere(word, edits);
  const settled = () => page.waitForTimeout(700);
  // 文字在屏幕上的位置,点它就把光标放在那里。after 是点在末尾。
  const at = async (n, words, after = false) => {
    await settled(); // 别处的修改、关掉输入框之后页面会重画一次
    return paragraph(n).evaluate((node, [wanted, end]) => {
      node.scrollIntoViewIfNeeded();
      const walker = document.createTreeWalker(node, NodeFilter.SHOW_TEXT);
      const chars = [];
      for (let current = walker.nextNode(); current; current = walker.nextNode()) {
        for (let offset = 0; offset < current.data.length; offset += 1) chars.push([current, offset]);
      }
      const from = wanted ? node.textContent.indexOf(wanted) : -1;
      const char = chars[end ? from + wanted.length - 1 : from];
      if (from < 0 || !char) {
        const rect = node.getBoundingClientRect();
        return [rect.left + 2, rect.top + rect.height / 2];
      }
      const range = document.createRange();
      range.setStart(...char);
      range.setEnd(char[0], char[1] + 1);
      const rect = range.getBoundingClientRect();
      return [end ? rect.right - 1 : rect.left + 1, rect.top + rect.height / 2];
    }, [words, after]);
  };
  const clickText = async (n, words, after) => {
    await page.mouse.click(...await at(n, words, after));
    return until(async () => await openNumber() === n, 3000);
  };
  const caret = () => page.evaluate(() => {
    const { anchorNode, anchorOffset } = window.getSelection();
    const node = anchorNode?.nodeType === 3 ? anchorNode : null;
    return node ? `${node.data.slice(0, anchorOffset)}|${node.data.slice(anchorOffset)}` : '|';
  });
  const leave = async () => { await press('Escape'); await until(async () => await openNumber() === 0, 3000); };

  // 1
  await open('report.docx');
  await paragraph(5).waitFor({ timeout: 30000 });
  await settled();
  await shot('word-0');
  const before = zipParts(word);
  check('clicking a paragraph opens it', await clickText(5, '本季度'), await openNumber());
  await clickText(5, '本季度', true);
  await type('实际');
  await shot('word-1-typing');
  await clickText(7, '最快', true);
  check('clicking another paragraph stores the first', await stored(5, '本季度实际收入 1200 万元,同比增长 15%,详见 完整报告 一文。'), await text(5));
  const parts = changedParts(before, zipParts(word));
  check('only the text of the document changed', parts.length === 1 && parts[0] === 'word/document.xml', parts);
  const top = await scroll();
  await type('，超过华南');
  await clickText(14, '500', true);
  await type('.5');
  await clickText(17, '300', true);
  await type('.5');
  await clickText(22, '一句', true);
  await type('话');
  await press('Escape').catch(() => {});
  await settled();
  check('three more paragraphs in a row are stored', await stored(7, '华东区增长最快，超过华南') && await stored(14, '500.5') && await stored(17, '300.5'), [await text(7), await text(14), await text(17)]);
  check('escape gives the paragraph back', await text(22) === '带脚注的一句[[footnote]]。' && (await shown(22)).startsWith('带脚注的一句1') === (await shown(22)).includes('句1'), [await text(22), await shown(22)]);
  await clickText(7, '最快');
  const now = await scroll();
  await settled();
  check('the page stays where it was while saving', Math.abs(await scroll() - now) < 2, [top, now, await scroll()]);
  const bold = await paragraph(5).evaluate((node) => [...node.querySelectorAll('span')].map((span) => [span.textContent, getComputedStyle(span).fontWeight]));
  check('untouched words keep their format', bold.some(([, weight]) => Number(weight) >= 600), bold);

  // 2
  const session = await page.context().newCDPSession(page);
  await clickText(23, '修订。', true);
  await session.send('Input.imeSetComposition', { text: 'wan', selectionStart: 3, selectionEnd: 3 });
  check('composing shows in the paragraph', (await shown(23)).includes('wan'), await shown(23));
  await session.send('Input.insertText', { text: '完' });
  check('the paragraph stays open after choosing a word', await openNumber() === 23, await openNumber());
  await press('ArrowDown');
  check('the arrow key moves on and stores', await openNumber() === 24 && await stored(23, '这句话有批注和修订。完'), [await openNumber(), await text(23)]);
  await press('ArrowUp');
  await press('End');
  await press('Backspace');
  await press('ArrowRight');
  await press('ArrowRight');
  check('moving right past the end goes to the next paragraph', await openNumber() === 24 && await stored(23, '这句话有批注和修订。'), [await openNumber(), await text(23)]);
  await clickText(22, '。', true);
  await press('Backspace');
  await press('Backspace');
  check('a footnote cannot be deleted by accident', await hint.innerText() === '图片和脚注不能在这里删除' && await until(async () => (await paragraph(22).locator('[data-document-token]').count()) === 1), await shown(22));
  await shot('word-2-footnote');
  await page.context().grantPermissions(['clipboard-read', 'clipboard-write']);
  await press('Control+a');
  await page.mouse.click(...await at(22, '脚注'), { button: 'right' });
  await hint.waitFor({ state: 'detached' });
  await page.getByRole('menuitem', { name: '剪切' }).click();
  check('nor by cutting the whole paragraph', await hint.innerText() === '图片和脚注不能在这里删除' && await paragraph(22).locator('[data-document-token]').count() === 1 && (await shown(22)).startsWith('带脚注的一句'), await shown(22));
  await leave();
  await settled();

  // 3
  await clickText(4, '经营情况', true);
  await press('Enter');
  check('enter opens a new paragraph below', await openNumber() === 5, await openNumber());
  await type('标题下面的正文');
  await shot('word-3-split');
  await press('Enter');
  await type('第一行');
  await press('Shift+Enter');
  await type('第二行');
  await leave().catch(() => {});
  await clickText(5, '标题', false);
  await settled();
  let lines = await outline();
  check('the heading ends and text follows', lines[3].style === '1' && lines[4].text === '标题下面的正文' && lines[4].style === 'a', lines.slice(3, 7));
  check('the paragraphs below moved down', lines[6].text.startsWith('本季度实际') && (await shown(7)).startsWith('本季度实际'), lines.slice(3, 8));
  await clickText(6, '');
  await type('第一行');
  await press('Shift+Enter');
  await type('第二行');
  await press('ArrowDown');
  check('shift+enter breaks the line inside a paragraph', await stored(6, '第一行\v第二行') && await until(async () => await paragraph(6).locator('br').count() === 1), [await text(6), await paragraph(6).innerHTML()]);
  await clickText(6, '第一行');
  await press('Home');
  await press('Backspace');
  check('backspace at the start joins the paragraph above', await stored(5, '标题下面的正文第一行\v第二行') && await openNumber() === 5 && await caret() === '标题下面的正文|' || (await caret()).startsWith('标题下面的正文|') || (await caret()).startsWith('|第一行'), [await text(5), await openNumber(), await caret()]);
  check('the numbers below follow', (await outline())[5].text.startsWith('本季度实际') && (await shown(6)).startsWith('本季度实际'));
  await press('Control+End');
  await press('Delete');
  check('delete at the end takes up the next paragraph', await until(async () => (await text(5)).startsWith('标题下面的正文第一行\v第二行本季度实际')), await text(5));
  await leave();
  await settled();
  await press('Control+z');
  check('undo takes them apart again', await until(async () => (await text(6))?.startsWith('本季度实际')) && await until(async () => (await shown(6)).startsWith('本季度实际')), [await text(5), await text(6)]);
  await clickText(8, '超过华南', true);
  await page.evaluate(() => navigator.clipboard.writeText('。\r\n粘贴的第二段\r\n第三段\r\n'));
  await press('Control+v');
  check('pasted lines become paragraphs', await stored(8, '华东区增长最快，超过华南。') && await stored(9, '粘贴的第二段') && await stored(10, '第三段'), (await outline()).slice(7, 11));
  check('the caret is after the pasted text', await openNumber() === 10 && await caret() === '第三段|', [await openNumber(), await caret()]);
  await clickText(10, '第三段', true);
  await page.evaluate(() => navigator.clipboard.writeText('菜单贴的\n下一段'));
  await page.mouse.click(...await at(10, '第三段', true), { button: 'right' });
  await page.getByRole('menuitem', { name: '粘贴' }).click();
  check('so do lines pasted from the menu', await stored(10, '第三段菜单贴的') && await stored(11, '下一段'), (await outline()).slice(8, 12));
  await leave();
  await press('Control+z');
  await stored(10, '第三段');
  await clickText(15, '华东');
  await press('Tab');
  await type('520');
  await press('Tab');
  check('tab goes through the table', await stored(16, '520') && await openNumber() === 17, [await text(16), await openNumber()]);
  await leave();
  await shot('word-3-done');

  // 4
  lines = await outline();
  const numberOf = (words) => lines.findIndex((item) => item.text.startsWith(words)) + 1;
  const reasonAt = async (n, words) => {
    await clickText(n, words).catch(() => {});
    return until(async () => await hint.count() && hint.innerText(), 3000);
  };
  const reasons = [await reasonAt(2, '经营情况'), await reasonAt(numberOf('华南区持平'), '华南区'), await reasonAt(numberOf('公式'), '公式')];
  check('what cannot be edited says why', reasons.join('|') === '这一段有 Word 自动填写或锁定的内容|这一段有修订，请先在 Word 里接受或拒绝|这一段有公式，请在 Word 里修改' && await openNumber() === 0, reasons);
  await shot('word-4-locked');

  // 5
  const second = numberOf('粘贴的第二段');
  await selectWords(second, '第二');
  await float.waitFor();
  await press('Control+b');
  const weights = () => paragraph(second).evaluate((node) => {
    const walker = document.createTreeWalker(node, NodeFilter.SHOW_TEXT);
    const found = [];
    for (let current = walker.nextNode(); current; current = walker.nextNode()) found.push([current.data, Number(getComputedStyle(current.parentElement).fontWeight) >= 600]);
    return JSON.stringify(found);
  });
  check('ctrl+b makes only the selected words bold', await until(async () => await weights() === '[["粘贴的",false],["第二",true],["段",false]]'), await weights());
  check('the words stay selected', await page.evaluate(() => window.getSelection().toString()) === '第二' && await until(async () => await button('粗体').getAttribute('aria-pressed') === 'true'), await page.evaluate(() => window.getSelection().toString()));
  const size = wordView.getByRole('toolbar', { name: '格式' }).getByRole('textbox', { name: '字号' });
  await size.fill('20');
  await size.press('Enter');
  const sizes = () => paragraph(second).evaluate((node) => [...node.querySelectorAll('span')].filter((span) => !span.firstElementChild).map((span) => `${span.textContent}:${Math.round(Number.parseFloat(getComputedStyle(span).fontSize) * 0.75)}`).join(' '));
  check('the size field changes the same words', await until(async () => (await sizes()).includes('第二:20') && !(await sizes()).includes('段:20')), await sizes());
  check('they are selected again', await until(async () => await page.evaluate(() => window.getSelection().toString()) === '第二'), await page.evaluate(() => window.getSelection().toString()));
  await shot('word-5-format');
  await clickText(second, '粘贴的', true);
  await type('这');
  await button('居中').click();
  check('typed words are stored before the format', await stored(second, '粘贴的这第二段') && await until(async () => await paragraph(second).evaluate((node) => getComputedStyle(node).textAlign) === 'center'), await text(second));
  check('the caret stays in the paragraph', await until(async () => await openNumber() === second && await caret() === '粘贴的这|'), [await openNumber(), await caret()]);
  await type('里');
  await button('段落样式').click();
  await page.locator('.ace-slide-popover').getByRole('button', { name: '标题 2', exact: true }).click();
  check('a style applies to the whole paragraph', await until(async () => (await outline())[second - 1].style === '2') && await text(second) === '粘贴的这里第二段', (await outline())[second - 1]);
  check('the bar shows the style', await until(async () => await button('段落样式').innerText() === '标题 2'), await button('段落样式').innerText());
  await shot('word-5-style');
  await leave();

  // 6
  const count = (await outline()).length;
  const [fromX, fromY] = await at(second, '粘贴的这里', true);
  const [toX, toY] = await at(second + 1, '第三', true);
  await page.mouse.move(fromX, fromY);
  await page.mouse.down();
  await page.mouse.move((fromX + toX) / 2, (fromY + toY) / 2, { steps: 5 });
  await page.mouse.move(toX, toY, { steps: 5 });
  await page.mouse.up();
  await page.waitForTimeout(150);
  await press('Delete');
  check('a selection across two paragraphs is removed', await stored(second, '粘贴的这里段') && (await outline()).length === count - 1, [await text(second), (await outline()).length, count]);
  await leave();
  await press('Control+z');
  check('one undo brings it back', await until(async () => (await outline()).length === count) && await text(second) === '粘贴的这里第二段');
  await press('Control+y');
  check('ctrl+y removes it again', await until(async () => (await outline()).length === count - 1));
  await press('Control+z');
  await until(async () => (await outline()).length === count);
  await press('Control+Shift+z');
  check('so does ctrl+shift+z', await until(async () => (await outline()).length === count - 1));
  await settled();
  await clickText(second, '里', true);
  await type('甲');
  await page.waitForTimeout(700);
  await type('乙');
  await press('Control+z');
  check('undo while typing takes back what was typed', (await shown(second)).includes('里甲段') && await text(second) === '粘贴的这里段', await shown(second));
  await press('Control+y');
  check('and redo types it again', (await shown(second)).includes('里甲乙段'), await shown(second));
  await press('Control+z');
  await press('Control+z');
  await press('Control+z');
  check('with nothing typed left, undo goes on in the file', await until(async () => (await outline()).length === count), [(await outline()).length, count]);
  await leave();
  await open('book.xlsx');
  await sheetView.waitFor();
  await open('report.docx');
  await paragraph(second).waitFor();
  await wordView.focus();
  await press('Control+Shift+z');
  check('undo and redo work after switching tabs', await until(async () => (await outline()).length === count - 1));

  // 7
  await settled();
  await clickText(second, '里', true);
  await outside([{ action: 'insert_paragraphs', after: 1, text: '别处加的一段' }]);
  check('without typing the change simply appears', await until(async () => await shown(2) === '别处加的一段'), await shown(2));
  check('and the caret goes along', await until(async () => await openNumber() === second + 1) && await caret() === '粘贴的这里|', [await openNumber(), await caret()]);
  await type('又');
  await outside([{ action: 'set_text', paragraph: 2, text: '别处改的一段' }]);
  await sleep(2600);
  check('typing holds the next change back', (await shown(2)) === '别处加的一段' && await notice.innerText() === '文件在别处改过', [await shown(2)]);
  await shot('word-7-outdated');
  await press('ArrowDown');
  check('changes to different paragraphs are both kept', await stored(second + 1, '粘贴的这里又段') && await text(2) === '别处改的一段' && await until(async () => await shown(2) === '别处改的一段'), [await text(second + 1), await text(2)]);
  check('the notice is gone afterwards', await until(async () => await notice.count() === 0));
  await leave();
  await clickText(second + 1, '又', true);
  await type('我');
  await outside([{ action: 'insert_paragraphs', after: 1, text: '再加一段' }, { action: 'set_text', paragraph: second + 1, text: '他改的' }]);
  await press('ArrowDown');
  await notice.waitFor();
  check('the same paragraph asks first', (await notice.innerText()).startsWith(`第 ${second + 2} 段 在别处改成了「他改的」`) && await text(second + 2) === '他改的', await notice.innerText());
  await shot('word-7-conflict');
  await notice.getByRole('button', { name: '保留我的' }).click();
  check('keeping mine stores it in the right place', await stored(second + 2, '粘贴的这里又我段') && await text(2) === '再加一段', (await outline()).slice(0, second + 3));
  await leave();
  await clickText(second + 2, '又我', true);
  await type('们');
  await outside([{ action: 'delete_paragraphs', paragraph: second + 2 }]);
  await press('ArrowDown');
  await notice.waitFor();
  await notice.getByRole('button', { name: '保留我的' }).click();
  check('a paragraph deleted elsewhere comes back', await until(async () => (await outline()).some((item) => item.text === '粘贴的这里又我们段')), (await outline()).slice(second - 1, second + 4));
  await leave();

  // 8
  if (process.platform === 'win32') {
    const hold = spawn('powershell', ['-NoProfile', '-Command',
      `$f=[IO.File]::Open('${word}','Open','Read','Read'); Write-Output held; Start-Sleep 5; $f.Close()`], { stdio: ['ignore', 'pipe', 'ignore'] });
    await new Promise((resolve) => { hold.stdout.once('data', resolve); });
    await clickText(1, '季度总结', true);
    await type('报告');
    await press('ArrowDown');
    await notice.waitFor();
    check('a file held by another program is waited for', (await notice.innerText()).startsWith('文件正被其他程序占用，关闭后自动保存') && await text(1) === '季度总结', await notice.innerText());
    await shot('word-8-busy');
    check('it is stored once the file is free', !!await until(async () => await text(1) === '季度总结报告', 15000) && await until(async () => await notice.count() === 0), await text(1));
    await leave();
  }
  await settled();
  await shot('word-8-end');

  // 9
  fs.copyFileSync(original, path.join(workspace, 'plain.docx'));
  await page.route('**/api/documents/document?*', async (route) => {
    const response = await route.fetch();
    await route.fulfill({ response, headers: { ...response.headers(), 'x-document-editable': '0' } });
  });
  await page.getByRole('button', { name: '刷新' }).first().click().catch(() => {});
  await page.locator('button[data-desktop-file-preview][data-desktop-file-path$="plain.docx"]').waitFor();
  await open('plain.docx');
  await until(async () => await shown(1).catch(() => '') === '季度总结');
  await page.mouse.click(...await at(5, '本季度'));
  await page.waitForTimeout(300);
  check('a read-only preview cannot be typed into', await openNumber() === 0 && await wordView.locator('.ace-document-format').count() === 0);
});
