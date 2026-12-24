// Word 预览改过以后只换变了的段落(docs/documents.md)的真浏览器核对,不在 pnpm test 里。用法同 test-document-preview.mjs。
// 一个页面一直开着,文件连着改很多次;每改一次,与另一个页面从头打开的逐字比:正文、行高、断页、页眉页脚、页码都要相同。
// 最后是很长的文档:先显示前几页,其余的还没接上就开始打字,也不会丢。拿一批真实的 .docx 比用 compare-word-redraw.mjs。
import fs from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';
import { check, readBytes, repo, runDocumentTest, shortHash, until, word, workspace } from './document-fixture.mjs';
import { withoutAccount } from './no-account.mjs';

// 一份长的:标题、长短段落、「相同样式间不加间距」的列表、空段落、大小两张表、分页符。
const JSZip = createRequire(createRequire(import.meta.url).resolve('docx-preview'))('jszip');
const zip = await JSZip.loadAsync(readBytes(word));
const paragraph = (text, properties = '', size = '') => `<w:p><w:pPr>${properties}${size && `<w:rPr><w:sz w:val="${size}"/></w:rPr>`}</w:pPr>${text && `<w:r><w:t xml:space="preserve">${text}</w:t></w:r>`}</w:p>`;
const table = (rows) => `<w:tbl><w:tblPr><w:tblW w:w="8000" w:type="dxa"/></w:tblPr><w:tblGrid><w:gridCol w:w="4000"/><w:gridCol w:w="4000"/></w:tblGrid>${Array.from({ length: rows }, (_, row) => `<w:tr>${row ? '' : '<w:trPr><w:tblHeader/></w:trPr>'}${['左', '右'].map((side) => `<w:tc><w:tcPr><w:tcW w:w="4000" w:type="dxa"/></w:tcPr>${paragraph(`${side}${row}`)}</w:tc>`).join('')}</w:tr>`).join('')}</w:tbl>`;
const body = Array.from({ length: 6 }, (_, chapter) => [
  paragraph(`第${chapter + 1}章`, '<w:keepNext/><w:spacing w:before="240" w:after="120"/>'),
  ...Array.from({ length: 5 }, (_, index) => paragraph(`${chapter}-${index}。${'用来排满页面的一段文字,'.repeat(4 + index * 3)}`, '<w:spacing w:after="120"/>')),
  ...Array.from({ length: 4 }, (_, index) => paragraph(`条目${chapter}-${index}`, '<w:spacing w:before="100" w:after="100"/><w:contextualSpacing/>')),
  paragraph('', '', chapter % 2 ? '48' : ''),
  table(chapter === 2 ? 60 : 4),
  chapter === 3 ? '<w:p><w:r><w:br w:type="page"/></w:r></w:p>' : '',
].join('')).join('');
const save = async (name, content) => {
  zip.file('word/document.xml', (await zip.file('word/document.xml').async('string')).replace(/(<w:body>)[^]*(<w:sectPr[^]*<\/w:body>)/, (_, open, close) => `${open}${content}${close.slice(close.lastIndexOf('<w:sectPr'))}`));
  fs.writeFileSync(path.join(workspace, name), await zip.generateAsync({ type: 'nodebuffer', compression: 'DEFLATE' }));
};
await save('long.docx', body);
const LONG = 3000;
await save('huge.docx', Array.from({ length: LONG }, (_, index) => paragraph(`第${index + 1}段。${'很长的文档里的一段,'.repeat(index % 7)}`)).join(''));

// 画出来的全部内容。只去掉就地编辑时加的记号,图片地址每个页面都不同。
const drawn = (view) => view.evaluate((root) => {
  const host = root.querySelector('.ace-side-docx-renderer').cloneNode(true);
  host.querySelectorAll('style').forEach((style) => style.remove());
  for (const name of ['contenteditable', 'spellcheck', 'data-document-idle', 'data-document-token']) host.querySelectorAll(`[${name}]`).forEach((node) => node.removeAttribute(name));
  // 属性写上去的先后不算。
  for (const node of host.querySelectorAll('[data-word-space], [data-word-span], [data-word-line]')) {
    const attributes = [...node.attributes].map(({ name, value }) => [name, value]).sort(([a], [b]) => (a < b ? -1 : 1));
    for (const [name] of attributes) node.removeAttribute(name);
    for (const [name, value] of attributes) node.setAttribute(name, value);
  }
  return host.innerHTML.replace(/blob:[^"&)]*/g, 'blob:').replace(/ style=""/g, '').split(/(?=<(?:p|tr|section|header|footer|i)\b)/);
});

await runDocumentTest(async ({ page, address, api, wordView, paragraph, open }) => {
  const other = await page.context().browser().newPage({ viewport: page.viewportSize(), locale: 'zh-CN' });
  other.setDefaultTimeout(12000);
  await withoutAccount(other);
  await other.addInitScript(() => { window.__ACECODE_DESKTOP_SHELL__ = true; });
  const fresh = async (name) => {
    await other.goto(address);
    await other.locator('[data-main-composer="true"]').waitFor();
    const file = other.locator(`button[data-desktop-file-preview][data-desktop-file-path$="${name}"]`);
    const view = other.locator('[data-document-preview="word"]');
    const expand = other.locator('button[aria-label^="展开整个右侧面板"]').first();
    const files = other.getByRole('button', { name: /^文件/ }).first();
    await until(async () => { // 右侧面板是不是展开着,看上次停在哪里
      if (await file.isVisible()) return true;
      const next = await files.isVisible() ? files : expand;
      await next.click({ timeout: 1000 }).catch(() => {});
      return false;
    });
    await file.click();
    return view;
  };
  const shows = (view, name) => until(async () => await view.getAttribute('data-document-revision').catch(() => '') === shortHash(path.join(workspace, name)));
  const compare = async (name, label, kept) => {
    const ok = await shows(wordView, name);
    const view = await fresh(name);
    await shows(view, name);
    await page.waitForTimeout(400);
    const [now, want] = [await drawn(wordView), await drawn(view)];
    const at = now.findIndex((piece, index) => piece !== want[index]);
    const same = ok && at < 0 && now.length === want.length;
    const around = (pieces) => { // 从头一个不同的字前面一点开始
      const [left, right] = [now, want].map((list) => list.slice(at, at + 3).join(''));
      const start = Math.max(0, [...left].findIndex((char, index) => char !== right[index]) - 120);
      return (pieces === now ? left : right).slice(start, start + 260);
    };
    check(`${name}: ${label}`, same && (kept === undefined || kept > 0.5), same ? { kept } : { at, pieces: [now.length, want.length], now: around(now), want: around(want) });
    return same;
  };
  const query = (name) => new URLSearchParams({ cwd: workspace, path: name });
  // 后台改文件,相当于 AI 或别的程序改的。返回改完以后还留在原处的段落占几成。
  const edit = async (name, build) => {
    const [, { paragraphs, revision }] = await api('GET', `/api/documents/outline?${query(name)}`);
    const free = paragraphs.map((item, index) => ({ ...item, number: index + 1 })).filter((item) => !item.locked);
    const edits = build({ free, body: free.filter((item) => !item.cell && item.text.trim()), cells: free.filter((item) => item.cell) });
    if (!edits) return null;
    await wordView.evaluate((root) => { window.aceBefore = [...root.querySelectorAll('article p')]; });
    const [status, answer] = await api('POST', '/api/documents/edit', { cwd: workspace, path: name, revision, edits });
    if (status !== 200) return null;
    await until(async () => await wordView.getAttribute('data-document-revision') === answer.revision.slice(0, 12));
    await page.waitForTimeout(150);
    return wordView.evaluate(() => window.aceBefore.filter((node) => node.isConnected).length / Math.max(1, window.aceBefore.length));
  };
  const pick = (list, share) => list[Math.min(list.length - 1, Math.floor(list.length * share))];
  const changes = [
    ['one paragraph is rewritten', ({ body }) => body.length && [{ action: 'set_text', paragraph: pick(body, 0.3).number, text: `${pick(body, 0.3).text.replace(/\[\[[^\]]*\]\]/g, '')}改过的几个字` }]],
    ['paragraphs are inserted', ({ body }) => body.length && [{ action: 'insert_paragraphs', after: pick(body, 0.2).number, text: '插入的第一段\n插入的第二段' }]],
    ['a paragraph is deleted', ({ body }) => body.length > 3 && [{ action: 'delete_paragraphs', paragraph: pick(body, 0.6).number }]],
    ['two far apart places change at once', ({ body }) => body.length > 6 && [{ action: 'format', paragraph: pick(body, 0.1).number, bold: true, size: 20 }, { action: 'format', paragraph: pick(body, 0.9).number, align: 'center' }]],
    ['a cell is rewritten', ({ cells }) => cells.length && [{ action: 'set_text', paragraph: pick(cells, 0.5).number, text: '改过的单元格,长到要换行'.repeat(4) }]],
    ['a style is applied', ({ body }) => body.length && [{ action: 'set_style', paragraph: pick(body, 0.5).number, style: 'heading 1' }]],
  ];
  for (const name of ['long.docx', 'report.docx']) {
    await open(name);
    await shows(wordView, name);
    await page.waitForTimeout(500);
    for (const [label, build] of changes) {
      const kept = await edit(name, build);
      if (kept === null) continue;
      await compare(name, label, name === 'long.docx' ? kept : undefined);
    }
  }

  // 就地打字、分段、合并、撤销:页面先自己改成新的样子,重画时动过的段落要换成照文件画的。
  await open('long.docx');
  await paragraph(3).click();
  await page.keyboard.press('End');
  await page.keyboard.insertText('打的字');
  await page.keyboard.press('Enter');
  await page.keyboard.insertText('新的一段');
  await paragraph(7).click();
  await page.waitForTimeout(900);
  await page.keyboard.press('Escape');
  await compare('long.docx', 'typing and splitting a paragraph');
  await paragraph(4).click();
  await page.keyboard.press('Home');
  await page.keyboard.press('Backspace');
  await page.keyboard.press('Escape');
  await page.waitForTimeout(900);
  await compare('long.docx', 'joining it again');
  const number = await paragraph(30).evaluate((node) => { window.aceKept = node; return node.textContent; });
  await wordView.focus();
  await page.keyboard.press('Control+z');
  await page.waitForTimeout(900);
  await compare('long.docx', 'undo');
  check('the paragraphs further down were left alone all along', await page.evaluate(() => window.aceKept.isConnected), number);
  fs.copyFileSync(path.join(repo, 'tests/fixtures/documents/features.docx'), path.join(workspace, 'long.docx'));
  await compare('long.docx', 'a different document under the same name');

  // 很长的文档:点开以后先有前几页,这时就开始打字;其余的接上以后字还在,页数也对。
  await page.evaluate(() => {
    window.aceCounts = [];
    new MutationObserver(() => {
      const count = document.querySelectorAll('article [data-document-paragraph]').length;
      if (count && count !== window.aceCounts.at(-1)) window.aceCounts.push(count);
    }).observe(document.body, { childList: true, subtree: true });
  });
  await open('huge.docx');
  await until(() => wordView.evaluate((root) => root.querySelector('[data-document-paragraph="4"]')?.textContent.startsWith('第4段')));
  await paragraph(4).click();
  await page.keyboard.press('End');
  await page.keyboard.insertText('打的字');
  const early = await wordView.locator('article [data-document-paragraph]').count();
  await page.keyboard.press('Enter'); // 分段以后,后面还没接上的段落编号也要跟着变
  await page.keyboard.insertText('新的一段');
  const numbers = await wordView.evaluate((root) => [...root.querySelectorAll('article [data-document-paragraph]')].map((node) => Number(node.dataset.documentParagraph)));
  check('splitting a paragraph before the rest is there renumbers all of it', early < LONG && numbers.length === LONG + 1 && numbers.every((number, index) => number === index + 1), [early, numbers.length, numbers.findIndex((number, index) => number !== index + 1)]);
  check('all paragraphs are there in the end', await until(async () => await wordView.locator('article [data-document-paragraph]').count() === LONG + 1), await wordView.locator('article [data-document-paragraph]').count());
  const counts = await page.evaluate(() => window.aceCounts);
  check('the first pages are shown before the rest', counts.some((count) => count < 400) && counts.length > 3, counts.slice(0, 8));
  check('what was typed meanwhile is kept', (await paragraph(4).textContent()).endsWith('打的字'), await paragraph(4).textContent());
  await page.keyboard.press('Escape');
  await page.waitForTimeout(400);
  await compare('huge.docx', 'drawn in slices, then left alone');
});
