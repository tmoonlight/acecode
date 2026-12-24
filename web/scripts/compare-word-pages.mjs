// Word 预览的分页与真 Word 对照(docs/documents.md)。不在 pnpm test 里,改行高、断页或升级 docx-preview 后跑。
//   python ../tests/scripts/word_pages.py <放 .docx 的文件夹> <输出文件夹>
//   ACE_PLAYWRIGHT_MODULE=<playwright/index.mjs> node scripts/compare-word-pages.mjs <输出文件夹> [文件名开头...]
// 只列出不一样的:页数,以及开头落在同一页的段落有多少。ACE_SHOTS=<文件夹> 把画出来的样子存下来。
// 直接把绘制代码打包进空白页,不起后台,几十份几秒钟。
import fs from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const web = fileURLToPath(new URL('../', import.meta.url));
const [folder, ...only] = process.argv.slice(2);
const word = JSON.parse(fs.readFileSync(path.join(folder, 'word-pages.json'), 'utf8'));
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const { build } = createRequire(createRequire(import.meta.url).resolve('vite'))('esbuild');
const { outputFiles: [{ text: script }] } = await build({
  stdin: { contents: "export { prepareWord } from './src/lib/documents/openedDocuments.js'; export { placeWord } from './src/lib/documents/wordFlow.js';", resolveDir: web },
  bundle: true, write: false, format: 'iife', globalName: 'app', loader: { '.css': 'empty', '.less': 'empty' }, external: ['../../../wasm/*'], logLevel: 'error', define: { 'import.meta.env': '{}' },
});
const styles = fs.readFileSync(path.join(web, 'src/styles/document-preview.css'), 'utf8');
const browser = await chromium.launch({ channel: 'msedge' });
const names = Object.keys(word).filter((name) => !only.length || only.some((start) => name.startsWith(start)));
const queue = [...names];
const totals = { files: names.length, samePages: 0, paragraphs: 0, samePage: 0, withinOne: 0 };

// 在页面里跑:画出来、断页,看每一段开头在第几张纸。
const layout = async ([data, rows]) => {
  const started = performance.now();
  const content = await app.prepareWord({ blob: new Blob([Uint8Array.from(atob(data), (char) => char.charCodeAt(0))]), prefix: '_ace_p' });
  await new Promise((done) => { // 长的分几次接上,与预览里打开时一样
    app.placeWord(document.body, content, null, done);
    if (!content.rest) done();
  });
  const papers = [...content.host.querySelectorAll('section.ace-docx-preview-doc')].flatMap((page) => {
    const sheets = [...page.querySelectorAll(':scope > .ace-word-sheet')];
    return (sheets.length ? sheets : [page]).map((sheet) => sheet.getBoundingClientRect().bottom);
  });
  const key = (text) => text.replace(/\s/g, '').slice(0, 8);
  const paragraphs = [...content.host.querySelectorAll('article p')].map((node) => [key(node.textContent), node.getBoundingClientRect().top + 2]);
  const off = [];
  let at = 0;
  for (const [text, page] of rows) {
    if (key(text).length < 4) continue;
    const index = paragraphs.findIndex(([own], step) => step >= at && own === key(text));
    if (index < 0) continue;
    at = index + 1;
    off.push(papers.findIndex((bottom) => paragraphs[index][1] < bottom) + 1 - page);
  }
  return { pages: papers.length, off, ms: Math.round(performance.now() - started) };
};

await Promise.all(Array.from({ length: 6 }, async () => {
  const page = await browser.newPage({ viewport: { width: 1300, height: 1200 } });
  await page.setContent('<body style="margin:0"></body>');
  await page.addScriptTag({ content: script });
  await page.addStyleTag({ content: styles });
  for (let name = queue.shift(); name; name = queue.shift()) {
    const { pages, rows } = word[name];
    const got = await page.evaluate(layout, [fs.readFileSync(path.join(folder, name)).toString('base64'), rows]).catch((error) => ({ pages: error.message, off: [] }));
    const same = got.off.filter((step) => !step).length;
    totals.samePages += got.pages === pages;
    totals.paragraphs += got.off.length;
    totals.samePage += same;
    totals.withinOne += got.off.filter((step) => Math.abs(step) <= 1).length;
    if (got.pages !== pages || same !== got.off.length) console.log(`${name}: Word ${pages} 页,预览 ${got.pages} 页;同页的段落 ${same}/${got.off.length};${got.ms} 毫秒`);
    if (process.env.ACE_SHOTS) await page.screenshot({ path: path.join(process.env.ACE_SHOTS, `${name}.png`), fullPage: true });
  }
}));
await browser.close();
console.log(JSON.stringify(totals));
