// Word 预览自然排满的内容按页断开(docs/documents.md)的真浏览器验收(真 daemon + 完整页面),不在 pnpm test 里。
// 启动方式和环境变量见 document-fixture.mjs。
//   1. 长文断成几张纸,内容不落在两张纸之间;每张都有页眉和自己的页码;跨页的段落还是一段,标题行在下一页重复;点击左右灰区能用键盘翻页;
//   2. 跨页的段落照样能改:页边上按退格删的是前一个字,改完重新断页,文件里没有多出东西;
//   3. 批注跨页的段落,高亮不盖住两张纸之间;
//   4. 改窗口大小:拖动过程中不动,停下来调整一次,还停在原来那一段;自己放大过的跟着宽度变,看得见的那一截不变;
//   5. Ctrl+滚轮以指针为中心:指针下的字留在原处,断页不变;触控板的小幅度滚动不会一下跳很多;
//   6. 放大到比窗口宽时左右都滚动得到;横竖页混排、没写纸张大小的文件也都在窗口里面。
import fs from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';
import { check, readBytes, runDocumentTest, until, word, workspace } from './document-fixture.mjs';

const JSZip = createRequire(createRequire(import.meta.url).resolve('docx-preview'))('jszip');
const file = path.join(workspace, 'long.docx');
const zip = await JSZip.loadAsync(readBytes(word));
const W = 'xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"';
const run = (text) => `<w:r><w:t xml:space="preserve">${text}</w:t></w:r>`;
const field = (name) => `<w:r><w:fldChar w:fldCharType="begin"/></w:r><w:r><w:instrText xml:space="preserve"> ${name} </w:instrText></w:r><w:r><w:fldChar w:fldCharType="separate"/></w:r>${run('9')}<w:r><w:fldChar w:fldCharType="end"/></w:r>`;
const paragraph = (text, properties = '') => `<w:p><w:pPr>${properties}<w:spacing w:after="120"/></w:pPr>${run(text)}</w:p>`;
const body = [
  ...Array.from({ length: 14 }, (_, index) => paragraph(`第${index + 1}段。${'这是一段用来把页面排满的文字,'.repeat(6)}`)),
  paragraph(`长段开始。${'一整段很长的文字要跨过页面的边界,'.repeat(130)}长段结束。`),
  `<w:tbl><w:tblPr><w:tblW w:w="8000" w:type="dxa"/></w:tblPr><w:tblGrid><w:gridCol w:w="8000"/></w:tblGrid>${Array.from({ length: 50 }, (_, index) => `<w:tr>${index ? '' : '<w:trPr><w:tblHeader/></w:trPr>'}<w:tc><w:tcPr><w:tcW w:w="8000" w:type="dxa"/></w:tcPr><w:p>${run(index ? `行${index}` : '标题行')}</w:p></w:tc></w:tr>`).join('')}</w:tbl>`,
  paragraph('最后一段。'),
].join('');
zip.file('word/document.xml', (await zip.file('word/document.xml').async('string')).replace(/(<w:body>)[^]*(<\/w:body>)/, (_, open, close) => `${open}${body}<w:sectPr><w:headerReference ${W} r:id="rIdAceH" w:type="default"/><w:footerReference ${W} r:id="rIdAceF" w:type="default"/><w:pgSz w:w="11906" w:h="16838"/><w:pgMar w:top="1440" w:right="1440" w:bottom="1440" w:left="1440" w:header="720" w:footer="720"/></w:sectPr>${close}`));
const xml = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>';
zip.file('word/headerAce.xml', `${xml}<w:hdr ${W}><w:p>${run('公司文件')}</w:p></w:hdr>`);
zip.file('word/footerAce.xml', `${xml}<w:ftr ${W}><w:p>${run('第')}${field('PAGE')}${run('页,共')}${field('NUMPAGES')}${run('页')}</w:p></w:ftr>`);
const part = async (name, change) => zip.file(name, change(await zip.file(name).async('string')));
await part('word/_rels/document.xml.rels', (text) => text.replace('</Relationships>', ['header', 'footer'].map((kind) => `<Relationship Id="rIdAce${kind[0].toUpperCase()}" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/${kind}" Target="${kind}Ace.xml"/>`).join('') + '</Relationships>'));
await part('[Content_Types].xml', (text) => text.replace('</Types>', ['header', 'footer'].map((kind) => `<Override PartName="/word/${kind}Ace.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.${kind}+xml"/>`).join('') + '</Types>'));
fs.writeFileSync(file, await zip.generateAsync({ type: 'nodebuffer', compression: 'DEFLATE' }));
// 横竖页混排的一份,和没写纸张大小的一份。
const section = (width, height, orientation) => `<w:sectPr><w:pgSz w:w="${width}" w:h="${height}"${orientation}/><w:pgMar w:top="1440" w:right="1440" w:bottom="1440" w:left="1440" w:header="720" w:footer="720"/></w:sectPr>`;
const variant = async (name, content) => {
  zip.file('word/document.xml', (await zip.file('word/document.xml').async('string')).replace(/(<w:body>)[^]*(<\/w:body>)/, (_, open, close) => `${open}${content}${close}`));
  fs.writeFileSync(path.join(workspace, name), await zip.generateAsync({ type: 'nodebuffer', compression: 'DEFLATE' }));
};
await variant('mixed.docx', `${paragraph('竖页')}<w:p><w:pPr>${section(11906, 16838, '')}</w:pPr></w:p>${paragraph('横页')}${section(16838, 11906, ' w:orient="landscape"')}`);
await variant('nosize.docx', body);
const textInFile = async (number) => {
  const document = await (await JSZip.loadAsync(readBytes(file))).file('word/document.xml').async('string');
  return [...document.matchAll(/<w:p[ >][^]*?<\/w:p>/g)][number - 1][0].replace(/<[^>]*>/g, '');
};

await runDocumentTest(async ({ page, wordView, paragraph: numbered, popover, float, open, request, tips, shot, selectWords }) => {
  const press = (keys) => page.keyboard.press(keys);
  const sheets = () => wordView.locator('.ace-word-sheet').evaluateAll((list) => list.map((node) => { const { top, bottom } = node.getBoundingClientRect(); return { top, bottom }; }));
  const rendered = (selector) => wordView.locator(selector).evaluateAll((list) => list.map((node) => node.textContent));
  // 正文每一行字都在某一张纸里。
  const outside = () => wordView.evaluate((root) => {
    const papers = [...root.querySelectorAll('.ace-word-sheet')].map((node) => node.getBoundingClientRect());
    const range = document.createRange();
    return [...root.querySelectorAll('article p')].flatMap((node) => {
      const walker = document.createTreeWalker(node, NodeFilter.SHOW_TEXT);
      const rects = [];
      for (let text = walker.nextNode(); text; text = walker.nextNode()) { range.selectNodeContents(text); rects.push(...range.getClientRects()); }
      return rects.filter((rect) => rect.height && !papers.some((paper) => rect.top >= paper.top && rect.bottom <= paper.bottom)).map(() => node.textContent.slice(0, 8));
    });
  });
  // 1
  await open('long.docx');
  await numbered(1).waitFor({ timeout: 30000 });
  await page.waitForTimeout(700);
  const count = (await sheets()).length;
  check('a long document is split into sheets of paper', count >= 3 && await wordView.locator('section.ace-docx-preview-doc').count() === 1, await sheets());
  check('no line lies between two sheets', (await outside()).length === 0, await outside());
  // 每张纸上边、下边各有什么。
  const running = () => wordView.evaluate((root) => [...root.querySelectorAll('.ace-word-sheet')].map((sheet) => {
    const paper = sheet.getBoundingClientRect();
    return ['header', 'footer'].map((kind) => [...root.querySelectorAll(kind)].filter((node) => {
      const line = node.querySelector('p').getBoundingClientRect();
      return kind === 'header' ? line.top > paper.top && line.bottom < paper.top + paper.height * 0.12 : line.top > paper.bottom - paper.height * 0.12 && line.bottom < paper.bottom;
    }).map((node) => node.textContent).join('+')).join();
  }));
  check('every sheet has the header and its own page number', (await running()).join('|') === Array.from({ length: count }, (_, index) => `公司文件,第${index + 1}页,共${count}页`).join('|'), await running());
  const crossing = await wordView.evaluate((root) => Number(root.querySelector('.ace-word-gap').closest('p').dataset.documentParagraph));
  check('a paragraph over two sheets is still one paragraph', await numbered(crossing).count() === 1 && (await numbered(crossing).textContent()).length > 80, crossing);
  check('the heading row is repeated on the next sheet', (await rendered('td')).filter((text) => text === '标题行').length >= 2);
  await shot('word-pages');

  // 从正文点到纸张两侧的灰区，按键应滚动文档，不能留在编辑段落或落到外层面板。
  const viewport = wordView.locator('.ace-side-docx-preview');
  const margins = await viewport.evaluate((view) => {
    const { left, top } = view.getBoundingClientRect();
    const paper = view.querySelector('.ace-word-sheet').getBoundingClientRect();
    return { left: (left + paper.left) / 2, right: (paper.right + left + view.clientWidth) / 2, y: top + view.clientHeight / 2 };
  });
  for (const side of ['left', 'right']) {
    await numbered(1).click();
    await wordView.locator('[data-document-paragraph="1"][contenteditable="true"]').waitFor();
    await page.mouse.click(margins[side], margins.y);
    await press('PageDown');
    const down = await until(() => viewport.evaluate((view) => view.scrollTop > view.clientHeight / 2), 2000);
    await press('PageUp');
    const back = await until(() => viewport.evaluate((view) => view.scrollTop === 0), 2000);
    check(`page keys scroll the document after clicking the ${side} margin`, down && back && await viewport.evaluate((view) => document.activeElement === view));
  }

  // 2
  const before = await textInFile(crossing);
  const beside = (after) => numbered(crossing).evaluate((node, late) => { // 页边上的那个字:换页前最后一个,或换页后第一个
    const gap = node.querySelector('.ace-word-gap');
    gap.scrollIntoView({ block: 'center' });
    const walker = document.createTreeWalker(node, NodeFilter.SHOW_TEXT);
    let [previous, next] = [null, null];
    for (let text = walker.nextNode(); text && !next; text = walker.nextNode()) if (gap.compareDocumentPosition(text) & 4) next = text; else previous = text;
    const range = document.createRange();
    const [text, offset] = late ? [next, 0] : [previous, previous.length - 1];
    range.setStart(text, offset);
    range.setEnd(text, offset + 1);
    const rect = range.getBoundingClientRect();
    // 样例重复了同一句话，按分页符前的实际字数定位，不能查找下一行第一次出现的位置。
    range.selectNodeContents(node);
    range.setEndBefore(gap);
    return { x: rect.left + 1, y: rect.top + rect.height / 2, last: previous.data.at(-1), at: range.toString().length };
  }, after);
  const edge = await beside(true);
  await page.mouse.click(edge.x, edge.y);
  await wordView.locator('[contenteditable="true"]').first().waitFor();
  await press('Backspace');
  const shorter = before.slice(0, edge.at - 1) + before.slice(edge.at);
  check('backspace at the top of a sheet removes the character before it', await until(async () => await numbered(crossing).textContent() === shorter), [(await numbered(crossing).textContent()).slice(edge.at - 4, edge.at + 4), shorter.slice(edge.at - 4, edge.at + 4)]);
  await page.keyboard.insertText('页边');
  await numbered(crossing - 1).click(); // 点到别的段落就存上
  const typed = before.slice(0, edge.at - 1) + '页边' + before.slice(edge.at);
  check('typing there is stored without anything else', await until(async () => await textInFile(crossing) === typed), [(await textInFile(crossing)).slice(edge.at - 8, edge.at + 8), typed.slice(edge.at - 8, edge.at + 8), (await numbered(crossing).textContent()).slice(edge.at - 8, edge.at + 8)]);
  check('the pages are laid out again after typing', await until(async () => (await outside()).length === 0) && (await sheets()).length === count && (await running()).length === count, await outside());
  await press('Escape');
  await page.waitForTimeout(700);

  // 3
  await numbered(crossing).evaluate((node) => {
    const selection = window.getSelection();
    selection.selectAllChildren(node);
    document.dispatchEvent(new Event('selectionchange'));
  });
  await page.mouse.move(0, 0);
  await numbered(crossing).evaluate((node) => { node.querySelector('.ace-word-gap').scrollIntoView({ block: 'center' }); });
  await float.waitFor();
  await float.getByRole('button', { name: '添加批注' }).click();
  await request('');
  const covered = async () => {
    const areas = await page.locator('.ace-annotation-area').evaluateAll((list) => list.map((node) => node.getBoundingClientRect().toJSON()));
    const papers = await sheets();
    return areas.length > 1 && areas.every((area) => papers.some((paper) => area.top >= paper.top - 1 && area.bottom <= paper.bottom + 1));
  };
  check('the highlight stays on the paper', await until(covered) && (await tips()).every((away) => away <= 2), await page.locator('.ace-annotation-area').count());
  await shot('word-pages-annotated');

  // 4
  const zoom = () => wordView.locator('section.ace-docx-preview-doc').first().evaluate((node) => node.getBoundingClientRect().width / (parseFloat(node.style.width) * 96 / 72));
  const seen = () => wordView.evaluate((root) => { const { top } = root.querySelector('.ace-side-docx-preview').getBoundingClientRect(); return Number([...root.querySelectorAll('article [data-document-paragraph]')].find((node) => node.getBoundingClientRect().bottom > top + 40)?.dataset.documentParagraph); });
  // 最宽的一页离窗口左右两边多远(负数是伸到外面),横着能滚多少。
  const reach = () => viewport.evaluate((view) => {
    const frame = view.getBoundingClientRect();
    const pages = [...view.querySelectorAll('section.ace-docx-preview-doc')].map((node) => node.getBoundingClientRect());
    return { left: Math.min(...pages.map(({ left }) => left)) - frame.left, right: frame.left + view.clientWidth - Math.max(...pages.map(({ right }) => right)), scroll: view.scrollWidth - view.clientWidth };
  });
  const [tall, place] = [await zoom(), await seen()];
  const seenZooms = new Set();
  for (const height of [820, 760, 700, 640]) {
    await page.setViewportSize({ width: 1600, height });
    await page.waitForTimeout(80);
    seenZooms.add((await zoom()).toFixed(3));
  }
  check('nothing changes while the window is being resized', [...seenZooms].join() === tall.toFixed(3), [...seenZooms]);
  check('it adapts once afterwards', await until(async () => await zoom() < tall * 0.9), [tall, await zoom()]);
  await page.waitForTimeout(400);
  check('the same place is still in view', Math.abs(await seen() - place) <= 1, [place, await seen()]);
  check('the pages are the same', (await outside()).length === 0 && (await sheets()).length === count);
  await page.setViewportSize({ width: 1600, height: 900 });
  await until(async () => Math.abs(await zoom() - tall) < 0.01);

  // 5
  const wheel = async (delta) => {
    await page.mouse.wheel(0, delta);
    await page.evaluate(() => new Promise((done) => { requestAnimationFrame(() => requestAnimationFrame(done)); }));
  };
  await numbered(crossing).evaluate((node) => { node.querySelector('.ace-word-gap').scrollIntoView({ block: 'end' }); });
  const box = await viewport.boundingBox();
  const pointer = await page.evaluate(([x, y]) => { // 靠近中间的一个字
    for (let step = 0; step < 300; step += 3) {
      const range = document.caretRangeFromPoint(x, y + step);
      if (range?.startContainer.nodeType !== 3 || range.startOffset >= range.startContainer.length) continue;
      range.setEnd(range.startContainer, range.startOffset + 1);
      const rect = range.getBoundingClientRect();
      if (!rect.width || rect.top > y + step || rect.bottom < y + step) continue;
      window.aceWord = range;
      return [rect.left + 1, rect.top + 2];
    }
    return null;
  }, [box.x + box.width * 0.4, box.y + box.height * 0.3]);
  const word = () => page.evaluate(() => { const { left, top } = window.aceWord.getBoundingClientRect(); return [left + 1, top + 2]; });
  await page.mouse.move(...pointer);
  await page.keyboard.down('Control');
  const before5 = await zoom();
  let moved = 0;
  for (const delta of [-120, -120, -120, -120, -120, -120, 120, 120, 120]) {
    await wheel(delta);
    const [x, y] = await word();
    // 整页放得下时页面居中,左右会跟着让一点;上下始终不动。
    moved = Math.max(moved, Math.abs(y - pointer[1]), (await reach()).scroll > 0 ? 0 : Math.abs(x - pointer[0]) - box.width * 0.1);
  }
  check('the word under the pointer stays while zooming', moved < 4, moved);
  check('three notches in are left', Math.abs(await zoom() / before5 - 1.1 ** 3) < 0.02, [before5, await zoom()]);
  const steady = await word();
  for (let index = 0; index < 8; index += 1) await wheel(-1);
  check('small steps from a touchpad zoom a little', await zoom() / before5 > 1.36 && await zoom() / before5 < 1.5 && Math.abs((await word())[1] - steady[1]) < 4, await zoom() / before5);
  check('zooming does not move the page breaks', (await sheets()).length === count && (await outside()).length === 0);

  // 6
  for (let index = 0; index < 6; index += 1) await wheel(-120);
  await page.keyboard.up('Control');
  await viewport.evaluate((view) => { view.scrollLeft = 0; });
  const atLeft = await reach();
  await viewport.evaluate((view) => { view.scrollLeft = view.scrollWidth; });
  const atRight = await reach();
  check('both sides of a page wider than the window can be reached', atLeft.scroll > 100 && atLeft.left >= 0 && atRight.right >= 0, [atLeft, atRight]);
  check('scrolling ends below the last page', await viewport.evaluate((view) => { view.scrollTop = view.scrollHeight; const last = [...view.querySelectorAll('.ace-word-sheet')].at(-1).getBoundingClientRect(); const away = view.getBoundingClientRect().bottom - last.bottom; return away > 0 && away < 120; }));
  await numbered(crossing).evaluate((node) => { node.querySelector('.ace-word-gap').scrollIntoView({ block: 'center' }); });
  check('the highlight follows the zoom', await until(covered), await page.locator('.ace-annotation-area').count());
  await shot('word-zoomed');
  const share = async () => await zoom() / await viewport.evaluate((view) => view.clientWidth);
  const own = await share();
  await page.setViewportSize({ width: 1200, height: 900 });
  await page.waitForTimeout(900);
  check('a zoom of one\'s own follows the width', Math.abs(await share() / own - 1) < 0.01, [own, await share()]);
  await page.setViewportSize({ width: 1600, height: 900 });
  await page.waitForTimeout(900);
  for (const name of ['mixed.docx', 'nosize.docx']) {
    await open(name);
    await numbered(1).waitFor();
    await page.waitForTimeout(500);
    const now = await reach();
    check(`${name} fits in the window`, now.left >= 0 && now.right >= 0 && now.scroll === 0, now);
  }
  check('a document without a page size gets A4 pages', await wordView.locator('section.ace-docx-preview-doc').first().evaluate((node) => node.offsetWidth === 794 && node.querySelectorAll('.ace-word-sheet').length > 1));
  check('nothing is left open', await popover.count() === 0);
});
