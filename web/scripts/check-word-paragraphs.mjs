// 批量核对 Word 预览里的段落编号:把一个文件夹里的 .docx 逐个画出来,看每个编号落在哪一段上,
// 与后台给对话工具用的那份清单(/api/documents/outline)比文字。不在 pnpm test 里,改段落编号或升级 docx-preview 后跑。
//   ACE_DAEMON_BINARY=<acecode(.exe)> ACE_PLAYWRIGHT_MODULE=<playwright/index.mjs> node scripts/check-word-paragraphs.mjs <文件夹> [显示几处]
// 编号落错段一定要修;「画不出来」和「文字不同」的段落在预览里只能看,不能就地改,数目用来判断影响有多大。
// editable / closed 是没有锁住、有文字的段落里,逐字对得上(能就地改)和对不上的数目。
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer } from 'vite';
import { sameParagraphText } from '../src/lib/documents/wordParagraphs.js';

const web = fileURLToPath(new URL('../', import.meta.url));
const binary = process.env.ACE_DAEMON_BINARY;
const folder = path.resolve(process.argv[2] || '');
const shown = Number(process.argv[3] || 6);
if (!binary || !process.argv[2]) throw new Error('ACE_DAEMON_BINARY and a folder are required');
const { chromium } = await import(process.env.ACE_PLAYWRIGHT_MODULE
  ? pathToFileURL(path.resolve(process.env.ACE_PLAYWRIGHT_MODULE)).href : 'playwright');
const freePort = () => new Promise((resolve) => {
  const server = net.createServer();
  server.listen(0, '127.0.0.1', () => { const { port } = server.address(); server.close(() => resolve(port)); });
});
const root = fs.mkdtempSync(path.join(path.parse(path.resolve(binary)).root, 'ace-paragraphs-'));
const profile = path.join(root, 'profile');
fs.mkdirSync(path.join(profile, '.acecode'), { recursive: true });
fs.mkdirSync(path.join(profile, 'AppData'));
fs.writeFileSync(path.join(profile, '.acecode/config.json'), JSON.stringify({
  saved_models: [{ name: 'main', provider: 'openai', base_url: 'http://127.0.0.1:9/v1', api_key: 'fixture', model: 'none' }],
  default_model_name: 'main', network: { proxy_mode: 'off' }, web_ui: { home_intent_prompts: false } }));
const port = await freePort();
const url = `http://127.0.0.1:${port}/api`;
const daemon = spawn(binary, ['daemon', '--foreground', `--port=${port}`, '--token=paragraphs', `--cwd=${folder}`, `--run-dir=${path.join(root, 'run')}`], {
  stdio: 'ignore', env: { ...process.env, HOME: profile, USERPROFILE: profile, APPDATA: path.join(profile, 'AppData'), LOCALAPPDATA: path.join(profile, 'AppData'),
    ACECODE_MODELS_DEV_DIR: path.resolve(web, '../assets/models_dev') } });
const vite = await createServer({ root: web, configFile: path.join(web, 'vite.config.js'), logLevel: 'error', server: { host: '127.0.0.1', port: 0, open: false, hmr: false } });
let browser;
const totals = { files: 0, paragraphs: 0, wrong: 0, missing: 0, different: 0, locked: 0, unreadable: 0, editable: 0, closed: 0 };
try {
  await vite.listen();
  for (let wait = 0; wait < 200 && !await fetch(`${url}/health`).then((r) => r.ok, () => false); wait += 1) await new Promise((resolve) => { setTimeout(resolve, 100); });
  browser = await chromium.launch({ headless: true, channel: 'msedge' });
  const origin = `http://127.0.0.1:${vite.httpServer.address().port}`;
  const names = fs.readdirSync(folder).filter((name) => name.endsWith('.docx'));
  const queue = [...names];
  const work = async () => {
    const page = await browser.newPage();
    await page.route(`${origin}/blank`, (route) => route.fulfill({ contentType: 'text/html', body: '<!doctype html><body>' }));
    await page.goto(`${origin}/blank`);
    for (let name = queue.shift(); name; name = queue.shift()) {
      const query = `?cwd=${encodeURIComponent(folder)}&path=${encodeURIComponent(name)}`;
      const file = await fetch(`${url}/documents/document${query}`);
      const prefix = file.headers.get('x-document-paragraph-prefix');
      if (!file.ok || !prefix) { totals.unreadable += 1; console.log(`${name}: not numbered (${file.status})`); continue; }
      const outline = await (await fetch(`${url}/documents/outline${query}`)).json();
      const drawn = await page.evaluate(async ([base64, mark, texts]) => {
        const { prepareWord } = await import('/src/lib/documents/openedDocuments.js');
        const { paragraphText } = await import('/src/lib/documents/wordParagraphs.js');
        const { matchParagraph, readParagraph } = await import('/src/lib/documents/wordText.js');
        const bytes = Uint8Array.from(atob(base64), (char) => char.charCodeAt(0));
        try {
          const { host } = await prepareWord({ blob: new Blob([bytes]), prefix: mark });
          return [...host.querySelectorAll('[data-document-paragraph]')].map((node) => {
            const number = Number(node.dataset.documentParagraph);
            const shown = paragraphText(node);
            const text = texts[number - 1];
            return [number, shown, matchParagraph(node, text) && readParagraph(node) === text];
          });
        } catch (error) { return String(error); }
      }, [Buffer.from(await file.arrayBuffer()).toString('base64'), prefix, outline.paragraphs.map((item) => item.text)]);
      if (!Array.isArray(drawn)) { totals.unreadable += 1; console.log(`${name}: ${drawn}`); continue; }
      totals.files += 1;
      const texts = new Map();
      const matched = new Set();
      for (const [number, text, same] of drawn) {
        texts.set(number, [...(texts.get(number) || []), text]);
        if (same) matched.add(number);
      }
      const report = [];
      for (const { n, text, locked } of outline.paragraphs) {
        totals.paragraphs += 1;
        if (locked) totals.locked += 1;
        const rendered = texts.get(n);
        if (!locked && text) {
          totals[matched.has(n) ? 'editable' : 'closed'] += 1;
          if (!matched.has(n)) report.push(`  ${n} cannot be edited: ${JSON.stringify(text.slice(0, 90))} / ${JSON.stringify((rendered || []).map((item) => item.slice(0, 90)))}`);
        }
        if (rendered?.length === 1 && sameParagraphText(rendered[0], text)) continue;
        if (!rendered) totals.missing += 1; else totals.different += 1;
        // 文字与别的段落一致,说明编号落错了地方。
        const other = rendered && outline.paragraphs.find((item) => item.n !== n && item.text.trim().length > 3 && sameParagraphText(rendered[0], item.text));
        if (other) totals.wrong += 1;
        report.push(`  ${n}${other ? ` WRONG (is ${other.n})` : rendered ? ` x${rendered.length}` : ' missing'}${locked ? ` [${locked}]` : ''}: ${JSON.stringify(text.slice(0, 70))} / ${JSON.stringify((rendered || []).map((item) => item.slice(0, 70)))}`);
      }
      if (report.length) console.log(`${name}: ${report.length} of ${outline.paragraphs.length}\n${report.slice(0, shown).join('\n')}`);
    }
    await page.close();
  };
  await Promise.all(Array.from({ length: 4 }, work));
  console.log(JSON.stringify(totals));
} finally {
  await browser?.close();
  await vite.close();
  daemon.kill();
  await new Promise((resolve) => { setTimeout(resolve, 600); });
  fs.rmSync(root, { recursive: true, force: true, maxRetries: 8, retryDelay: 300 });
}
process.exitCode = totals.wrong ? 1 : 0;
