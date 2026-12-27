import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import {
  SESSION_SWITCH_HOLD_MS,
  createSessionPrefetch,
  createSessionSwitcher,
  waitForSessionHistory,
} from './sessionSwitch.js';

const srcRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const source = (relativePath) => fs.readFileSync(path.join(srcRoot, relativePath), 'utf8').replace(/\r\n?/g, '\n');
const deferred = () => {
  const out = {};
  out.promise = new Promise((resolve, reject) => { Object.assign(out, { resolve, reject }); });
  return out;
};
const flush = () => new Promise((resolve) => { setImmediate(resolve); });
const session = (sessionId, extra = {}) => ({ sessionId, workspaceHash: 'w', ...extra });

async function run(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

function harness() {
  const waits = [];
  const commits = [];
  const switcher = createSessionSwitcher({
    prefetch: (ref) => ref.sessionId,
    commit: (ref, options) => commits.push([ref.sessionId, ref.resumePending === true, options]),
    wait: (sid) => { const task = deferred(); waits.push({ sid, ...task }); return task.promise; },
  });
  return { waits, commits, switcher };
}

// 触发场景:正显示 a,点开 b。
// 期望:记录取回来之前不切换,取回来才提交一次。
// 回归:点下去立刻切换,正文先被清空,画面上闪一下空白。
await run('记录取回来之前一直停在原来的会话', async () => {
  const { waits, commits, switcher } = harness();
  switcher.open(session('b'), { keep: 1 }, session('a'));
  await flush();
  assert.deepEqual(commits, []);
  assert.equal(switcher.isPending(), true);
  waits[0].resolve();
  await flush();
  assert.deepEqual(commits, [['b', false, { keep: 1 }]]);
  assert.equal(switcher.isPending(), false);
});

// 触发场景:要恢复的会话,恢复(约 30 毫秒)比取记录先完成,侧栏接着给出第二次目标。
// 期望:只取一次记录,两次目标按先后都提交;只留最后一次会让实时订阅不从头补事件。
await run('等待期间同一会话的后续目标按顺序提交', async () => {
  const { waits, commits, switcher } = harness();
  switcher.open(session('b', { resumePending: true }), 1, session('a'));
  switcher.open(session('b'), 2, session('a'));
  assert.equal(waits.length, 1);
  waits[0].resolve();
  await flush();
  assert.deepEqual(commits, [['b', true, 1], ['b', false, 2]]);
});

// 触发场景:很快地连点 b、c;或点了 b 又去了首页(cancel);或又点回正显示的 a。
// 期望:只认最后一次,先点的那次之后不会再把界面拉走。
await run('后来的选择作废先前的等待', async () => {
  const { waits, commits, switcher } = harness();
  switcher.open(session('b'), 1, session('a'));
  switcher.open(session('c'), 2, session('a'));
  waits[1].resolve();
  waits[0].resolve();
  await flush();
  assert.deepEqual(commits.map(([sid]) => sid), ['c']);

  switcher.open(session('b'), 1, session('c'));
  switcher.cancel();
  waits[2].resolve();
  await flush();
  assert.equal(commits.length, 1);

  switcher.open(session('b'), 1, session('c'));
  switcher.open(session('c'), 3, session('c'));
  assert.equal(commits.length, 2, '正显示的会话不用等');
  waits[3].resolve();
  await flush();
  assert.deepEqual(commits.map(([sid]) => sid), ['c', 'c']);
});

// 触发场景:记录迟迟不回来,或请求失败。
// 期望:到上限就放行;失败立即放行。上限小于加载提示的延迟。
await run('等待有上限,失败也放行', async () => {
  const started = Date.now();
  await waitForSessionHistory(new Promise(() => {}), 30);
  assert.ok(Date.now() - started < 1000);
  await waitForSessionHistory(Promise.reject(new Error('x')), 60_000);
  const reveal = Number(/DEFAULT_REVEAL_DELAY_MS = (\d+)/.exec(source('components/SessionContentLoading.jsx'))[1]);
  assert.ok(SESSION_SWITCH_HOLD_MS < reveal);
});

// 期望:预取的请求只被对应会话取走一次(在途的也能接着用,不重复请求);放久了的不用。
await run('预取的记录只给对应会话用一次', async () => {
  let clock = 0;
  const prefetch = createSessionPrefetch({ now: () => clock });
  const pending = deferred();
  prefetch.start(session('b'), () => pending.promise);
  assert.equal(prefetch.peek(session('b')), null, '还没取到');
  assert.equal(prefetch.take(session('a')), null);
  assert.equal(prefetch.take(session('b', { workspaceHash: 'other' })), null);
  assert.equal(prefetch.take(session('b')), pending.promise);
  assert.equal(prefetch.take(session('b')), null);

  prefetch.start(session('b'), () => Promise.resolve({ ok: 1 }));
  await flush();
  assert.deepEqual(prefetch.peek(session('b')), { ok: 1 });
  assert.equal(prefetch.peek(session('a')), null);
  clock = 5000;
  assert.equal(prefetch.peek(session('b')), null);
  assert.equal(prefetch.take(session('b')), null);
});

// 触发场景:等待 b 期间,正显示的会话恰好更新了资料(replaceActiveRef),或首页建会话完成。
// 期望:等待不作废,侧栏的选择也不清。回归:只清了侧栏,「已恢复」那次目标送不到,切过去后一直停在加载中。
await run('等待期间的资料更新不清掉侧栏的选择', () => {
  const app = source('App.jsx');
  assert.match(app, /const switching = sessionSwitcherRef\.current\?\.isPending\(\) === true;/);
  const resets = app.slice(app.indexOf('const commitNavigation ='), app.indexOf('const finishSessionNavigation ='))
    .match(/.*resetSidebarSessionLoading\(\);/g);
  assert.equal(resets.length, 3);
  for (const line of resets) assert.match(line, /if \(.*!switching\)/);
});

// 期望:侧栏和跳转都走「先取记录再切换」;提交必须同步完成(flushSync),否则浏览器会先画出
// 「新标题 + 旧正文」;别的导航会作废等待;首页建会话 / 分叉的切换不受影响。
await run('App 与会话记录接上预取', () => {
  const app = source('App.jsx');
  const transcript = source('lib/sessionTranscript.js');
  const chatView = source('components/ChatView.jsx');
  assert.match(app, /sessionModelPrefetch\.start\(next, \(\) => client\.getSessionModel\(/);
  assert.match(chatView, /sessionModelPrefetch\.take\(ref\) \|\| api\.getSessionModel\(/);
  assert.match(app, /onSelect=\{openSessionRef\}/);
  assert.match(app, /onSessionPromoted=\{promoteSessionRef\}/);
  assert.match(app, /await waitForSessionHistory\(prefetchSessionHistory\(nextRef\)\);\s*if \(!navigationIsPending\(\)\) return false;/);
  assert.match(app, /if \(flush\) flushSync\(\(\) => apply\(switching\)\);/);
  assert.match(transcript, /\(sessionHistoryPrefetch\.take\(sessionRefRef\.current\)\s*\|\| api\.getMessages\(sid, \{ limit: HISTORY_PAGE_SIZE \}\)\)\.then/);
});
