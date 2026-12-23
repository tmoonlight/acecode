// Word 预览自然排满的内容按页断开(docs/documents.md)的真浏览器验收(真 daemon + 完整页面),不在 pnpm test 里。
// 启动方式和环境变量见 document-fixture.mjs。
//   1. 长文断成几张纸,内容不落在两张纸之间;每张都有页眉和自己的页码;跨页的段落还是一段,标题行在下一页重复;
//   2. 跨页的段落照样能改:页边上按退格删的是前一个字,改完重新断页,文件里没有多出东西;
//   3. 批注跨页的段落,高亮不盖住两张纸之间;
//   4. 改窗口大小:拖动过程中不动,停下来调整一次,还停在原来那一段;自己放大过的保持比例。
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
    return { x: rect.left + 1, y: rect.top + rect.height / 2, last: previous.data.at(-1), at: [...node.textContent].length && node.textContent.indexOf(next.data) };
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
  const zoom = () => wordView.locator('.ace-side-docx-renderer').first().evaluate((node) => Number(node.style.zoom));
  const seen = () => wordView.evaluate((root) => { const { top } = root.querySelector('.ace-side-docx-preview').getBoundingClientRect(); return Number([...root.querySelectorAll('article [data-document-paragraph]')].find((node) => node.getBoundingClientRect().bottom > top + 40)?.dataset.documentParagraph); });
  const [wide, place] = [await zoom(), await seen()];
  const seenZooms = new Set();
  for (const height of [820, 760, 700, 640]) {
    await page.setViewportSize({ width: 1600, height });
    await page.waitForTimeout(80);
    seenZooms.add(await zoom());
  }
  check('nothing changes while the window is being resized', [...seenZooms].join() === String(wide), [...seenZooms]);
  check('it adapts once afterwards', await until(async () => await zoom() < wide), [wide, await zoom()]);
  await page.waitForTimeout(400);
  check('the same place is still in view', Math.abs(await seen() - place) <= 1, [place, await seen()]);
  check('the pages fit the new size', (await outside()).length === 0 && (await sheets()).length === count);
  const small = await zoom();
  await wordView.locator('.ace-side-docx-preview').hover();
  await page.keyboard.down('Control');
  await page.mouse.wheel(0, -120);
  await page.mouse.wheel(0, -120);
  await page.keyboard.up('Control');
  await until(async () => await zoom() > small);
  const chosen = await zoom();
  await page.setViewportSize({ width: 1600, height: 900 });
  check('a zoom of one\'s own keeps its proportion', await until(async () => Math.abs(await zoom() - chosen * wide / small) < 0.03), [chosen, await zoom(), wide, small]);
  check('nothing is left open', await popover.count() === 0);
});
