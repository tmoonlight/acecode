// 拿一批真实的 .docx 核对 Word 预览的重画(docs/documents.md),不在 pnpm test 里,改 wordPatch.js、wordFill.js、wordFlow.js 后跑。
//   python ../tests/scripts/word_pages.py <放 .docx 的文件夹> <输出文件夹>   (段落开头要有编号书签,用它的输出)
//   ACE_PLAYWRIGHT_MODULE=<playwright/index.mjs> node scripts/compare-word-redraw.mjs <输出文件夹> [文件名开头...]
// 每份文件改几处(改字、插入、删除、改表格、一次改两处),接着上一次的重画,与从头画的逐字比,位置也要相同;
// 另外核对长文档分几次接上的结果与一口气画完的一样,再断一次页结果不变。不起后台,几十份一分钟以内。
import fs from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const web = fileURLToPath(new URL('../', import.meta.url));
const [folder, ...only] = process.argv.slice(2);
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const { build } = createRequire(createRequire(import.meta.url).resolve('vite'))('esbuild');
const { outputFiles: [{ text: script }] } = await build({
  stdin: { contents: "export { prepareWord } from './src/lib/documents/openedDocuments.js'; export { layoutWord, placeWord } from './src/lib/documents/wordFlow.js';", resolveDir: web },
  bundle: true, write: false, format: 'iife', globalName: 'app', loader: { '.css': 'empty', '.less': 'empty' }, external: ['../../../wasm/*'], logLevel: 'error', define: { 'import.meta.env': '{}' },
});
const jszip = fs.readFileSync(createRequire(createRequire(import.meta.url).resolve('docx-preview')).resolve('jszip/dist/jszip.min.js'), 'utf8');
const styles = fs.readFileSync(path.join(web, 'src/styles/document-preview.css'), 'utf8');

// 在页面里跑。返回 { kept: 每次改完留在原处的段落占几成, wrong: 不一样的地方 }。
async function compare(data) {
  const wrong = [];
  // 画出来的全部内容。图片地址每次都不同,属性和样式写上去的先后不算。
  const drawn = (host) => [...host.querySelectorAll('section')].map((page) => {
    const copy = page.cloneNode(true);
    for (const node of [copy, ...copy.querySelectorAll('*')]) {
      const attributes = [...node.attributes].map(({ name, value }) => [name, name === 'style' ? value.split('; ').map((item) => item.replace(/;$/, '')).sort().join('; ') : value]).filter(([, value]) => value);
      for (const { name } of [...node.attributes]) node.removeAttribute(name);
      for (const [name, value] of attributes.sort(([a], [b]) => (a < b ? -1 : 1))) node.setAttribute(name, value);
    }
    return copy.outerHTML.replace(/(blob:|data:image\/gif)[^"&)]*/g, 'x');
  }).join('\n');
  const spots = (host) => [...host.querySelectorAll('p')].map((node) => Math.round(node.getBoundingClientRect().top * 10)).join();
  const check = (label, got, want) => {
    const [a, b] = [drawn(got), drawn(want.host)];
    if (a === b && spots(got) === want.spots) return;
    let at = 0;
    while (at < a.length && a[at] === b[at]) at += 1;
    wrong.push({ label, got: a.slice(Math.max(0, at - 90), at + 150), want: b.slice(Math.max(0, at - 90), at + 150) });
  };
  const stage = (name) => document.querySelector(name);
  // 从头画、一口气画完的样子。
  const whole = async (blob) => {
    const content = await app.prepareWord({ blob, prefix: '_ace_p' });
    stage('#want').replaceChildren(content.host);
    app.layoutWord(content);
    return { host: content.host, spots: spots(content.host), content };
  };
  const place = (content, shown) => new Promise((done) => {
    app.placeWord(stage('#got'), content, shown, done);
    if (!content.rest) done();
  });
  for (const name of ['#got', '#want']) stage(name).replaceChildren(); // 上一份文件的样式表不能留着

  const bytes = Uint8Array.from(atob(data), (char) => char.charCodeAt(0));
  const first = await whole(new Blob([bytes]));
  app.layoutWord(first.content);
  check('laid out twice', first.host, { host: first.host, spots: first.spots });
  const again = drawn(first.host);
  let shown = await app.prepareWord({ blob: new Blob([bytes]), prefix: '_ace_p' });
  await place(shown, null);
  check('drawn in slices', shown.host, first);
  if (drawn(shown.host) !== again) wrong.push({ label: 'laid out twice' });

  // 每次在上一次的基础上改文件,再重画。
  const zip = await JSZip.loadAsync(bytes);
  const xml = new DOMParser().parseFromString(await zip.file('word/document.xml').async('string'), 'text/xml');
  const [body] = xml.getElementsByTagNameNS('*', 'body');
  const texts = (inTable) => [...xml.getElementsByTagNameNS('*', 't')].filter((node) => {
    let [table, box] = [false, false];
    for (let up = node; up; up = up.parentElement) [table, box] = [table || up.localName === 'tbl', box || /txbx|AlternateContent|pict/.test(up.localName)];
    return table === inTable && !box && node.textContent.trim();
  });
  const pick = (list, share) => list[Math.min(list.length - 1, Math.floor(list.length * share))];
  const paragraphs = () => [...body.children].filter((node) => node.localName === 'p' && !node.getElementsByTagNameNS('*', 'sectPr').length);
  const number = () => { // 后面的编号跟着变
    [...xml.getElementsByTagNameNS('*', 'bookmarkStart')].filter((mark) => /^_ace_p\d+$/.test(mark.getAttribute('w:name'))).forEach((mark, index) => mark.setAttribute('w:name', `_ace_p${index + 1}`));
  };
  const rewrite = (node, text) => node && (node.textContent = text);
  const changes = {
    'one paragraph is rewritten': () => rewrite(pick(texts(false), 0.3), '改过的几个字,比原来长了一点'),
    'a paragraph is inserted': () => { const at = pick(paragraphs(), 0.2); return at && at.after(at.cloneNode(true)) === undefined; },
    'a paragraph is removed': () => { const list = paragraphs(); return list.length > 4 && pick(list, 0.6).remove() === undefined; },
    'a cell is rewritten': () => rewrite(pick(texts(true), 0.5), '改过的单元格,长到要换行。'.repeat(5)),
    'two places far apart change at once': () => texts(false).length > 6 && rewrite(pick(texts(false), 0.1), '前面') && rewrite(pick(texts(false), 0.9), '后面也改得长一些'.repeat(8)),
  };
  const kept = {};
  for (const [label, change] of Object.entries(changes)) {
    if (!change()) continue;
    number();
    zip.file('word/document.xml', new XMLSerializer().serializeToString(xml));
    const blob = await zip.generateAsync({ type: 'blob' });
    const want = await whole(blob);
    const before = [...shown.host.querySelectorAll('article p')];
    const next = await app.prepareWord({ blob, prefix: '_ace_p' }, shown);
    await place(next, shown);
    shown = next;
    kept[label] = before.filter((node) => node.isConnected).length / Math.max(1, before.length);
    check(label, shown.host, want);
  }
  return { kept, wrong };
}

const browser = await chromium.launch({ channel: 'msedge' });
const names = fs.readdirSync(folder).filter((name) => name.endsWith('.docx') && (!only.length || only.some((start) => name.startsWith(start))));
const queue = [...names];
const totals = { files: names.length, same: 0, redraws: 0, patched: 0 };
await Promise.all(Array.from({ length: 6 }, async () => {
  const page = await browser.newPage({ viewport: { width: 1300, height: 1000 } });
  await page.setContent('<body style="margin:0"><div id="got" style="position:absolute;top:0;left:0"></div><div id="want" style="position:absolute;top:0;left:0"></div></body>');
  await page.addScriptTag({ content: jszip });
  await page.addScriptTag({ content: script });
  await page.addStyleTag({ content: styles });
  for (let name = queue.shift(); name; name = queue.shift()) {
    const { kept = {}, wrong } = await page.evaluate(compare, fs.readFileSync(path.join(folder, name)).toString('base64')).catch((error) => ({ wrong: [{ label: error.message }] }));
    totals.same += !wrong.length;
    totals.redraws += Object.keys(kept).length;
    totals.patched += Object.values(kept).filter((share) => share > 0).length;
    for (const { label, got, want } of wrong) console.log(`${name}: ${label}\n  现在 ${got}\n  应为 ${want}`);
  }
}));
await browser.close();
console.log(JSON.stringify(totals));
process.exitCode = totals.same === totals.files ? 0 : 1;
