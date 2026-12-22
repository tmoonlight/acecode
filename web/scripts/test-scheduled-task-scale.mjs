import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createServer } from 'vite';

// 定时任务页有很多任务时的表现(真浏览器,不在 pnpm test 里)。
// 量的是主线程耗时:打开页面、定时刷新(没变化 / 一个任务变了)。
// ACE_SCALE_REPORT_ONLY=1 时只打印数字、不断言,用来量旧版页面。
const web = fileURLToPath(new URL('../', import.meta.url));
const modulePath = process.env.ACE_PLAYWRIGHT_MODULE;
const { chromium } = await import(modulePath ? pathToFileURL(path.resolve(modulePath)).href : 'playwright');
const COUNT = Number(process.env.ACE_SCALE_TASKS || 1000);
const reportOnly = process.env.ACE_SCALE_REPORT_ONLY === '1';
const output = await fs.mkdtemp(path.join(os.tmpdir(), 'ace-schedule-scale-'));

const fixture = String.raw`
import React from 'react';
import {createRoot} from 'react-dom/client';
import {LoopPage} from '/src/components/LoopPage.jsx';
import {Toaster} from '/src/components/Toast.jsx';
import {api} from '/src/lib/api.js';
import '/src/styles/globals.css';
const COUNT=${COUNT};
const now=Date.now();
const tasks=Array.from({length:COUNT},(_,index)=>({
 id:'task-'+index,name:'Task '+String(index).padStart(4,'0'),prompt:'Full prompt '+index+' '+'x'.repeat(1500),
 workspace_hash:index%3?'w'+(index%5):'',workspace_cwd:index%3?'N:/work/'+(index%5):'',use_worktree:false,
 model_name:'test-model',permission_mode:'yolo',enabled:index%4!==0,keep_recent_sessions:3,catch_up_missed:true,
 schedule:{kind:'period',period:'daily',hour:index%24,minute:index%60,weekdays:[]},
 next_run_at_ms:now+index*60000,created_at_ms:now-index,updated_at_ms:now-index,
 latest_run:{id:'run-'+index,loop_id:'task-'+index,status:'completed',scheduled_at_ms:now-index*1000,started_at_ms:now-index*1000,attention:''},
}));
let revision=1;
window.reads=[];window.promptReads=0;window.saved=[];
const copy=value=>JSON.parse(JSON.stringify(value));
window.changeTask=(index,patch)=>{Object.assign(tasks[index],patch);revision+=1;};
Object.assign(api,{
 listLoops:async(options={})=>{
  window.reads.push({...options});
  const limit=options.limit||tasks.length;
  const tag='r'+revision+'/'+limit;
  if(options.ifRevision&&options.ifRevision===tag)return {unchanged:true,revision:tag};
  return {revision:tag,total:tasks.length,loops:copy(tasks.slice(0,limit)).map(task=>{if(options.summary){delete task.prompt;}return task;})};
 },
 getLoop:async id=>{if(window.failRead)throw new Error('offline');window.promptReads+=1;return copy(tasks.find(task=>task.id===id));},
 updateLoop:async(id,body)=>{window.saved.push(body);const task=tasks.find(item=>item.id===id);Object.assign(task,body);revision+=1;return copy(task);},
 setLoopEnabled:async(id,enabled)=>{const task=tasks.find(item=>item.id===id);task.enabled=enabled;revision+=1;return copy(task);},
 deleteLoop:async id=>{tasks.splice(tasks.findIndex(task=>task.id===id),1);revision+=1;return {};},
 runLoopNow:async()=>({}),listLoopRuns:async()=>({runs:[]}),
 listWorkspaces:async()=>Array.from({length:5},(_,index)=>({hash:'w'+index,cwd:'N:/work/'+index,name:'Project '+index})),
 listModels:async()=>({models:[{name:'test-model'}]}),getDefaultModel:async()=>({name:'test-model'}),
});
window.mount=()=>{
 createRoot(document.getElementById('root')).render(<main className="h-screen flex flex-col text-fg bg-bg"><LoopPage onSmartAdd={()=>{}} onOpenSession={()=>{}}/><Toaster/></main>);
};
window.ready=true;
`;
const virtual = path.join(web, '__schedule-scale.jsx').replaceAll('\\', '/');
const server = await createServer({
  cacheDir: path.join(output, 'vite-cache'), root: web, mode: 'production', logLevel: 'error',
  define: { 'process.env.NODE_ENV': '"production"' },
  esbuild: { jsxDev: false },
  server: { host: '127.0.0.1', port: 0, open: false, hmr: false },
  plugins: [{
    name: 'schedule-scale-fixture', enforce: 'pre',
    resolveId(id) { return id === '/__schedule-scale.jsx' ? virtual : undefined; },
    load(id) { return id.replaceAll('\\', '/') === virtual ? fixture : undefined; },
    configureServer(vite) {
      vite.middlewares.use(async (request, response, next) => {
        if (request.url?.split('?')[0] !== '/schedule-scale') return next();
        response.setHeader('Content-Type', 'text/html');
        response.end(await vite.transformIndexHtml('/schedule-scale', '<!doctype html><html lang="zh-CN" data-theme="light"><body><div id="root"></div><script type="module" src="/__schedule-scale.jsx"></script></body></html>'));
      });
    },
  }],
});

let browser;
const errors = [];
try {
  await server.listen();
  browser = await chromium.launch({ headless: true, ...(process.env.ACE_CHROMIUM_EXECUTABLE ? { executablePath: process.env.ACE_CHROMIUM_EXECUTABLE } : {}) });
  const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });
  page.on('pageerror', (error) => errors.push(error.message));
  await page.goto(`http://127.0.0.1:${server.httpServer.address().port}/schedule-scale`);
  await page.waitForFunction(() => window.ready === true, null, { timeout: 60000 });
  const cdp = await page.context().newCDPSession(page);
  await cdp.send('Performance.enable');
  const busy = async () => {
    const { metrics } = await cdp.send('Performance.getMetrics');
    const value = (name) => metrics.find((item) => item.name === name)?.value || 0;
    return { task: value('TaskDuration') * 1000, nodes: value('Nodes') };
  };
  const measure = async (label, action, settle = 700) => {
    const before = await busy();
    await action();
    await page.waitForTimeout(settle);
    const after = await busy();
    const spent = after.task - before.task;
    console.log(`${label.padEnd(34)} ${spent.toFixed(0).padStart(6)} ms main thread, ${await page.evaluate(() => document.querySelectorAll('*').length)} elements`);
    return spent;
  };
  const readsAfter = async (count) => page.waitForFunction((value) => window.reads.length > value, count, { timeout: 10000 });
  const nextRefresh = async () => readsAfter(await page.evaluate(() => window.reads.length));

  const open = await measure(`open with ${COUNT} tasks`, async () => {
    await page.evaluate(() => window.mount());
    await page.getByRole('heading', { name: 'Task 0000' }).waitFor();
  });
  await nextRefresh();
  await page.waitForTimeout(700);
  const quiet = await measure('refresh, nothing changed', nextRefresh);
  await page.evaluate(() => window.changeTask(1, { latest_run: { id: 'run-new', loop_id: 'task-1', status: 'running', scheduled_at_ms: Date.now(), attention: '' } }));
  const changed = await measure('refresh, one task changed', nextRefresh);
  await page.locator('article').nth(1).getByText('执行中', { exact: true }).waitFor();

  if (!reportOnly) {
    // 毫秒数随机器变,只打印;断言的是「画了多少」「重画了哪些」「要了什么」。
    const rows = page.locator('article');
    const elements = () => page.evaluate(() => document.querySelectorAll('*').length);
    assert.equal(await rows.count(), 50, '打开时只画一批,不随任务总数变多');
    assert.ok(await elements() < 3000);
    const reads = await page.evaluate(() => window.reads);
    assert.ok(reads.every((read) => read.summary === true && read.limit === 50), '只取正在显示的这一批,不带提示词');
    assert.ok(reads.at(-1).ifRevision, '定时刷新带着手里那份的指纹');

    // 每一行记一个标记;变了一个任务之后,看哪些行的文字节点被动过。
    await page.evaluate(() => {
      window.touched = new Set();
      new MutationObserver((records) => {
        for (const record of records) {
          const node = record.target.nodeType === 1 ? record.target : record.target.parentElement;
          const row = node?.closest?.('article');
          if (row) window.touched.add(row.querySelector('h3').textContent);
        }
      }).observe(document.querySelector('main'), { subtree: true, childList: true, characterData: true, attributes: true });
    });
    await nextRefresh();
    await page.waitForTimeout(100);
    assert.deepEqual(await page.evaluate(() => [...window.touched]), [], '内容没变时页面一处都不动');
    await page.evaluate(() => window.changeTask(3, { name: 'Task 0003 renamed' }));
    await page.getByRole('heading', { name: 'Task 0003 renamed' }).waitFor();
    assert.deepEqual(await page.evaluate(() => [...window.touched]), ['Task 0003 renamed'], '只重画变了的那一行');

    // 滚到末尾才加下一批,一次一批,直到全部显示。
    const scrollToEnd = () => page.evaluate(() => {
      const list = document.querySelector('main > div');
      list.scrollTop = list.scrollHeight;
    });
    await scrollToEnd();
    await page.waitForFunction(() => document.querySelectorAll('article').length === 100);
    await page.waitForTimeout(300);
    assert.equal(await rows.count(), 100, '停在第一次滚到的位置时不会一口气加到底');
    for (let count = 150; count <= COUNT; count += 50) {
      await scrollToEnd();
      await page.waitForFunction((expected) => document.querySelectorAll('article').length === expected, count);
    }
    await page.getByRole('heading', { name: `Task ${String(COUNT - 1).padStart(4, '0')}` }).waitFor();
    await nextRefresh();
    await page.waitForTimeout(700);
    await measure('all shown, nothing changed', nextRefresh);
    await page.evaluate(() => window.changeTask(1, { name: 'Task 0001 renamed' }));
    await measure('all shown, one task changed', nextRefresh);

    // 编辑前先取完整任务:列表里没有提示词,直接拿列表那份去编辑,一保存提示词就丢了。
    await page.evaluate(() => { document.querySelector('main > div').scrollTop = 0; });
    await rows.nth(2).getByTitle('编辑').click();
    const dialog = page.getByRole('dialog');
    await dialog.waitFor();
    assert.equal(await page.evaluate(() => window.promptReads), 1);
    assert.match(await dialog.locator('textarea').inputValue(), /^Full prompt 2 x{100}/);
    await dialog.locator('input').first().fill('Task 0002 edited');
    await dialog.locator('[data-ace-dialog-primary]').click();
    await page.getByRole('heading', { name: 'Task 0002 edited' }).waitFor();
    assert.match(await page.evaluate(() => window.saved[0].prompt), /^Full prompt 2 x{1500}$/);

    // 取不到完整任务时不打开对话框,只提示。
    await page.evaluate(() => { window.failRead = true; });
    await rows.nth(4).getByTitle('编辑').click();
    await page.getByText(/读取定时任务失败/).waitFor();
    assert.equal(await page.getByRole('dialog').count(), 0);
    await page.evaluate(() => { window.failRead = false; });

    // 停用、删除照旧当场生效,后面的任务补上来。
    await rows.nth(5).getByRole('button', { name: '停用', exact: true }).click();
    await rows.nth(5).getByRole('button', { name: '启用', exact: true }).waitFor();
    await rows.nth(0).getByTitle('删除').click();
    await page.getByRole('dialog').getByRole('button', { name: '删除', exact: true }).click();
    await page.waitForFunction((expected) => document.querySelectorAll('article').length === expected, COUNT - 1);
    assert.equal(await rows.first().locator('h3').innerText(), 'Task 0001 renamed');
  }
  assert.deepEqual(errors, []);
} finally {
  await browser?.close();
  await server.close();
  await fs.rm(output, { recursive: true, force: true });
}
