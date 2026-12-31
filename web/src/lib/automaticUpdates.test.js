import assert from 'node:assert/strict';
import { createUpdateController, randomUpdateCheckDelay, automaticUpdateFailed,
  MIN_UPDATE_CHECK_DELAY_MS, MAX_UPDATE_CHECK_DELAY_MS,
  UPDATE_BUTTON_CHECK_TIMEOUT_MS } from './automaticUpdates.js';
import { updateVersionIsNewer } from './updateJob.js';

const available = { status: 'available', update_available: true, latest_version: '2.0.0' };
const flush = async () => { for (let i = 0; i < 20; i += 1) await Promise.resolve(); };
const deferred = () => { let resolve; const promise = new Promise((r) => { resolve = r; }); return { promise, resolve }; };
function fixture(overrides = {}, options = {}) {
  let clock = 0;
  let seq = 0;
  const timers = new Map();
  const notices = [];
  const calls = { check: 0, start: 0, poll: 0 };
  const api = {
    getUpdateStatus: async () => { calls.check += 1; return available; },
    getLatestUpdateJob: async () => { throw Object.assign(new Error('missing'), { status: 404 }); },
    getUpgradeConfig: async () => ({ auto_update: false }),
    startUpdate: async ({ automatic }) => {
      calls.start += 1;
      return { job_id: `job-${calls.start}`, state: 'running', target_version: '2.0.0', automatic };
    },
    getUpdateJob: async (id) => { calls.poll += 1; return { job_id: id, state: 'running', automatic: true }; },
    ...overrides,
  };
  const controller = createUpdateController({ api, notify: (item) => notices.push(item), random: () => 0,
    setTimer: (fn, delay) => { const id = ++seq; timers.set(id, { fn, at: clock + delay, delay }); return id; },
    clearTimer: (id) => timers.delete(id),
    ...options,
  });
  return { api, controller, calls, notices, timers,
    async advance(ms) {
      const end = clock + ms;
      for (;;) {
        const next = [...timers].sort((a, b) => a[1].at - b[1].at)[0];
        if (!next || next[1].at > end) break;
        clock = next[1].at; timers.delete(next[0]); next[1].fn(); await flush();
      }
      clock = end; await flush();
    },
  };
}
async function test(name, fn) { await fn(); console.log(`[pass] ${name}`); }

await test('automatic update interval samples both inclusive boundaries each cycle', async () => {
  assert.equal(randomUpdateCheckDelay(() => 0), 600000);
  assert.equal(randomUpdateCheckDelay(() => 1), 7200000);
  assert.equal(randomUpdateCheckDelay(() => 0.5), 3900000);
  assert.equal(randomUpdateCheckDelay(() => NaN), MIN_UPDATE_CHECK_DELAY_MS);
  assert.equal(randomUpdateCheckDelay(() => 2), MAX_UPDATE_CHECK_DELAY_MS);
  const f = fixture(); await f.controller.start();
  assert.equal(f.calls.check, 1);
  await f.advance(MIN_UPDATE_CHECK_DELAY_MS - 1); assert.equal(f.calls.check, 1);
  await f.advance(1); assert.equal(f.calls.check, 2);
  await f.advance(MIN_UPDATE_CHECK_DELAY_MS); assert.equal(f.calls.check, 3);
  assert.equal(f.calls.start, 0); assert.deepEqual(f.notices, []);
  assert.equal(f.controller.getSnapshot().dialogOpen, false);
  f.controller.stop(); assert.equal(f.timers.size, 0);
});

await test('failed automatic checks preserve the last offer and never expose errors', async () => {
  const f = fixture(); await f.controller.start();
  f.api.getUpdateStatus = async () => { throw new Error('offline'); };
  await f.advance(MIN_UPDATE_CHECK_DELAY_MS);
  assert.equal(f.controller.getSnapshot().status, available);
  assert.equal(f.controller.getSnapshot().dialogOpen, false);
  assert.equal(f.controller.getSnapshot().checking, false);
  f.api.getUpdateStatus = async () => ({ status: 'manifest_invalid', error: 'bad json' });
  await f.advance(MIN_UPDATE_CHECK_DELAY_MS);
  assert.equal(f.controller.getSnapshot().status, available);
  assert.equal(automaticUpdateFailed(available, f.controller.getSnapshot().job), false);
  assert.deepEqual(f.notices, []); f.controller.stop();
});

await test('automatic success uses the requested toast, stays closed and waits for restart', async () => {
  const f = fixture({ getUpgradeConfig: async () => ({ auto_update: true }),
    getUpdateJob: async (id) => ({ job_id: id, state: 'succeeded', automatic: true,
      target_version: '2.0.0', restart_required: true, automatic_failures: 0 }),
  });
  await f.controller.start(); await flush();
  assert.equal(f.calls.start, 1);
  assert.deepEqual(f.notices, [{ kind: 'ok', text: '更新已完成，重启后生效' }]);
  assert.equal(f.controller.getSnapshot().dialogOpen, false);
  await f.advance(MIN_UPDATE_CHECK_DELAY_MS * 3);
  assert.equal(f.calls.start, 1); assert.equal(f.notices.length, 1);
  f.controller.stop();
});

await test('three distinct automatic failures show a retryable failure without a toast', async () => {
  let attempts = 0;
  const f = fixture({ getUpgradeConfig: async () => ({ auto_update: true }),
    getUpdateJob: async (id) => ({ job_id: id, state: 'failed', automatic: true,
      target_version: '2.0.0', automatic_failures: ++attempts, error: 'download failed' }),
  });
  await f.controller.start(); await flush();
  assert.equal(automaticUpdateFailed(available, f.controller.getSnapshot().job), false);
  await f.advance(MIN_UPDATE_CHECK_DELAY_MS);
  assert.equal(automaticUpdateFailed(available, f.controller.getSnapshot().job), false);
  await f.advance(MIN_UPDATE_CHECK_DELAY_MS);
  assert.equal(automaticUpdateFailed(available, f.controller.getSnapshot().job), true);
  assert.equal(f.controller.getSnapshot().dialogOpen, false);
  assert.deepEqual(f.notices, []);
  f.controller.openDialog(); assert.equal(f.controller.getSnapshot().dialogOpen, true);
  await f.controller.startUpdate(); assert.equal(f.calls.start, 4);
  assert.equal(automaticUpdateFailed({ ...available, latest_version: '3.0.0' }, f.controller.getSnapshot().job), false);
  f.controller.stop();
});

await test('progress failures keep the actual job running and recover silently with bounded backoff', async () => {
  const job = { job_id: 'recover', state: 'running', automatic: true, target_version: '2.0.0', automatic_failures: 2 };
  const f = fixture({ getLatestUpdateJob: async () => job,
    getUpdateJob: async () => { throw new Error('network'); }, getUpgradeConfig: async () => ({ auto_update: true }),
  });
  await f.controller.start(); await flush();
  await f.advance(5 * 60 * 1000);
  assert.equal(f.controller.getSnapshot().job.state, 'running');
  assert.equal(f.controller.getSnapshot().job.automatic_failures, 2);
  assert.equal(f.controller.getSnapshot().dialogOpen, false);
  assert.equal(f.calls.start, 0); assert.deepEqual(f.notices, []);
  f.api.getUpdateJob = async () => ({ ...job, state: 'succeeded', restart_required: true, automatic_failures: 0 });
  await f.advance(60000); assert.equal(f.notices.length, 1);
  f.controller.stop();
});

await test('reopening failed automatic jobs does not count them again or open the dialog', async () => {
  const job = { job_id: 'failed', state: 'failed', automatic: true, target_version: '2.0.0', automatic_failures: 3 };
  const f = fixture({ getLatestUpdateJob: async () => job });
  await f.controller.start(); await f.advance(MIN_UPDATE_CHECK_DELAY_MS);
  assert.equal(automaticUpdateFailed(available, f.controller.getSnapshot().job), true);
  assert.equal(f.controller.getSnapshot().dialogOpen, false); assert.deepEqual(f.notices, []);
  f.controller.stop();
});

await test('manual check joining a failed background check gets one error and no empty dialog', async () => {
  const response = deferred(); const f = fixture({ getUpdateStatus: () => response.promise });
  const startup = f.controller.start(); await flush();
  const manual = f.controller.check({ manual: true });
  response.resolve({ status: 'manifest_unavailable', error: 'offline' });
  await Promise.all([startup, manual]);
  assert.equal(f.notices.length, 1); assert.equal(f.notices[0].kind, 'err');
  assert.equal(f.controller.getSnapshot().dialogOpen, false); f.controller.stop();
});

await test('late checks after unmount cannot start installation or reschedule', async () => {
  const response = deferred(); const f = fixture({ getUpdateStatus: () => response.promise,
    getUpgradeConfig: async () => ({ auto_update: true }) });
  const work = f.controller.start(); await flush(); f.controller.stop();
  response.resolve(available); await work;
  assert.equal(f.calls.start, 0); assert.equal(f.timers.size, 0); assert.deepEqual(f.notices, []);
});

await test('double manual clicks start once and automatic conflicts retain silent task origin', async () => {
  const f = fixture(); await f.controller.start();
  const response = deferred(); let starts = 0;
  f.api.startUpdate = () => { starts += 1; return response.promise; };
  const first = f.controller.startUpdate(); const second = f.controller.startUpdate();
  await flush(); assert.equal(starts, 1);
  response.resolve({ job_id: 'one', state: 'running', automatic: true });
  await Promise.all([first, second]);
  f.api.getUpdateJob = async () => ({ job_id: 'one', state: 'failed', automatic: true, automatic_failures: 1 });
  await f.advance(350); assert.deepEqual(f.notices, []); f.controller.stop();
});

await test('disabled or store-managed automatic updates never start', async () => {
  const f = fixture({ getUpdateStatus: async () => ({ status: 'store_managed', update_available: false }),
    getUpgradeConfig: async () => ({ auto_update: true }) });
  await f.controller.start(); await f.advance(MIN_UPDATE_CHECK_DELAY_MS);
  assert.equal(f.calls.start, 0); assert.deepEqual(f.notices, []); f.controller.stop();
});

await test('manual cancellation is terminal and a late progress response cannot restore running', async () => {
  const f = fixture(); await f.controller.start();
  const progress = deferred(); f.api.getUpdateJob = () => progress.promise;
  await f.controller.startUpdate();
  f.controller.setJob({ job_id: 'job-1', state: 'cancelled', automatic: false });
  progress.resolve({ job_id: 'job-1', state: 'running' }); await flush();
  assert.equal(f.controller.getSnapshot().job.state, 'cancelled');
  assert.equal(f.notices.length, 1); assert.equal(f.notices[0].kind, 'info');
  assert.equal([...f.timers.values()].filter((t) => t.delay < MIN_UPDATE_CHECK_DELAY_MS).length, 0);
  f.controller.stop();
});

await test('configuration changes during a check recheck the saved preference after it settles', async () => {
  const config = deferred(); let reads = 0;
  const f = fixture({ getUpgradeConfig: () => ++reads === 1 ? config.promise : Promise.resolve({ auto_update: true }) });
  const startup = f.controller.start(); await flush();
  f.controller.refreshConfiguration(); config.resolve({ auto_update: false });
  await startup; await flush();
  assert.equal(f.calls.check, 2); assert.equal(f.calls.start, 1); f.controller.stop();
});

await test('changing daemon connection invalidates pending automatic work', async () => {
  let sameConnection = true; const config = deferred();
  const f = fixture({ getUpgradeConfig: () => config.promise }, { isCurrentConnection: () => sameConnection });
  const startup = f.controller.start(); await flush();
  sameConnection = false; config.resolve({ auto_update: true }); await startup;
  assert.equal(f.calls.start, 0); assert.equal(f.timers.size, 0); assert.deepEqual(f.notices, []);
  f.controller.stop();
});

// 场景:已是最新版本(没有可用更新)时,用户在版本更新记录里点「回滚到此版本」并确认。
// 期望:不受「没有可用更新」限制,带 rollback_version 发一次请求(不带 automatic),
//      启动期间 startingRollback 是目标版本、旧的失败任务不再显示;任务失败时报「回滚失败」;
//      之后重试仍是回滚;有任务在跑时再点不会重复发请求。
await test('rollback starts without an available update and reports rollback outcomes', async () => {
  const requests = [];
  const pending = deferred();
  const f = fixture({
    getUpdateStatus: async () => ({ status: 'up_to_date', update_available: false, latest_version: '2.0.0' }),
    startUpdate: async (body) => {
      requests.push(body);
      await pending.promise;
      return { job_id: `rb-${requests.length}`, state: 'running', rollback: true, target_version: '1.9.0' };
    },
    getUpdateJob: async (id) => ({ job_id: id, state: 'failed', rollback: true,
      target_version: '1.9.0', error: 'checksum mismatch' }),
  });
  await f.controller.start();
  f.controller.setJob({ job_id: 'old', state: 'failed', target_version: '2.0.0' });
  const work = f.controller.startRollback(' 1.9.0 ');
  await flush();
  assert.equal(f.controller.getSnapshot().starting, true);
  assert.equal(f.controller.getSnapshot().startingRollback, '1.9.0');
  assert.equal(f.controller.getSnapshot().job, null);
  assert.equal(f.controller.startRollback('1.9.0'), work);
  pending.resolve(); await work;
  assert.deepEqual(requests, [{ rollback_version: '1.9.0' }]);
  assert.equal(f.controller.getSnapshot().startingRollback, '');
  assert.equal(f.controller.getSnapshot().dialogOpen, true);
  await f.advance(350);
  assert.equal(f.controller.getSnapshot().job.state, 'failed');
  assert.equal(f.notices.at(-1).kind, 'err');
  assert.equal(f.notices.at(-1).text, '回滚失败:checksum mismatch');
  await f.controller.startRollback('1.9.0');
  assert.deepEqual(requests.at(-1), { rollback_version: '1.9.0' });
  assert.equal(f.calls.start, 0);
  f.controller.stop();
});

// 场景:daemon 拒绝回滚(例如版本不在可回滚范围,409 ROLLBACK_UNAVAILABLE,没有 job)。
// 期望:提示「启动回滚失败」并带上服务端原因,starting 复位;空版本号不发请求。
await test('rejected rollback requests surface the daemon reason and reset starting', async () => {
  let requests = 0;
  const f = fixture({
    startUpdate: async () => {
      requests += 1;
      throw Object.assign(new Error('version 1.0.17 is not available for rollback'), { status: 409 });
    },
  });
  await f.controller.start();
  await f.controller.startRollback('   ');
  assert.equal(requests, 0);
  await f.controller.startRollback('1.0.17');
  assert.equal(requests, 1);
  assert.equal(f.controller.getSnapshot().starting, false);
  assert.equal(f.notices.at(-1).text, '启动回滚失败:version 1.0.17 is not available for rollback');
  f.controller.stop();
});

const installedJob = { job_id: 'done', state: 'succeeded', restart_required: true, target_version: '2.0.0' };

// 场景:有可用更新时点侧栏蓝色按钮。
// 期望:和「检查更新」一样先查一次,查完开弹窗;不自动开始安装。
await test('update button checks before opening the dialog', async () => {
  const f = fixture(); await f.controller.start();
  f.api.getUpdateStatus = async () => { f.calls.check += 1; return { ...available, latest_version: '2.1.0' }; };
  await f.controller.openFromButton();
  assert.equal(f.calls.check, 2); assert.equal(f.calls.start, 0);
  assert.equal(f.controller.getSnapshot().dialogOpen, true);
  assert.equal(f.controller.getSnapshot().status.latest_version, '2.1.0');
  assert.equal(f.controller.getSnapshot().checking, false);
  f.controller.stop();
});

// 场景:2.0.0 已装好等重启,服务端又发布了 2.1.0,之后某次点按钮时网络断了。
// 期望:联网正常时弹窗给出 2.1.0(可继续安装);检测失败时回到已装好的 2.0.0,且不弹错误提示。
await test('a newer release supersedes the installed package, which returns when checks fail', async () => {
  const f = fixture({ getLatestUpdateJob: async () => installedJob });
  await f.controller.start();
  assert.equal(f.controller.getSnapshot().job.job_id, 'done');
  f.api.getUpdateStatus = async () => ({ ...available, latest_version: '2.1.0' });
  await f.controller.openFromButton();
  assert.equal(f.controller.getSnapshot().job, null);
  f.api.getUpdateStatus = async () => { throw new Error('offline'); };
  f.controller.setDialogOpen(false);
  await f.controller.openFromButton();
  assert.equal(f.controller.getSnapshot().job.job_id, 'done');
  assert.equal(f.controller.getSnapshot().dialogOpen, true);
  assert.deepEqual(f.notices, []);
  f.controller.stop();
});

// 场景:清单请求迟迟不返回(接口本身不设超时),用户点按钮后又关掉了弹窗。
// 期望:等到上限就用已装好的包开弹窗;结果晚到只更新状态,不把弹窗重新弹出来。
await test('a hanging check shows the installed package after the button timeout', async () => {
  const f = fixture({ getLatestUpdateJob: async () => installedJob });
  await f.controller.start();
  f.api.getUpdateStatus = async () => ({ ...available, latest_version: '2.1.0' });
  await f.controller.openFromButton();
  f.controller.setDialogOpen(false);
  const response = deferred(); f.api.getUpdateStatus = () => response.promise;
  const click = f.controller.openFromButton(); await flush();
  assert.equal(f.controller.getSnapshot().dialogOpen, false);
  await f.advance(UPDATE_BUTTON_CHECK_TIMEOUT_MS);
  assert.equal(f.controller.getSnapshot().dialogOpen, true);
  assert.equal(f.controller.getSnapshot().job.job_id, 'done');
  assert.equal(f.controller.getSnapshot().checking, false);
  f.controller.setDialogOpen(false);
  response.resolve({ ...available, latest_version: '2.1.0' }); await click;
  assert.equal(f.controller.getSnapshot().dialogOpen, false);
  f.controller.stop();
});

// 场景:后台检查还没返回时点按钮,随后这次检查失败。
// 期望:不另发请求,开弹窗展示已有内容,不弹错误提示。
await test('update button joins a failing background check quietly', async () => {
  const response = deferred(); let reads = 0;
  const f = fixture({ getLatestUpdateJob: async () => installedJob,
    getUpdateStatus: () => { reads += 1; return response.promise; } });
  const startup = f.controller.start(); await flush();
  const click = f.controller.openFromButton();
  response.resolve({ status: 'manifest_unavailable', error: 'offline' });
  await Promise.all([startup, click]);
  assert.equal(reads, 1); assert.deepEqual(f.notices, []);
  assert.equal(f.controller.getSnapshot().dialogOpen, true);
  assert.equal(f.controller.getSnapshot().job.job_id, 'done');
  f.controller.stop();
});

// 场景:安装任务正在跑时点按钮。
// 期望:直接开进度弹窗,不等检测。
await test('update button opens a running job immediately', async () => {
  const f = fixture(); await f.controller.start(); await f.controller.startUpdate();
  await f.controller.openFromButton();
  assert.equal(f.calls.check, 1);
  assert.equal(f.controller.getSnapshot().dialogOpen, true);
  f.controller.stop(); assert.equal(f.timers.size, 0);
});

// 场景:比较版本号决定已装的包是否过时。
// 期望:只有严格更新才算;回滚、撤下的版本和解析不出的版本号不算。
await test('only strictly newer releases count', async () => {
  assert.equal(updateVersionIsNewer('1.10.0', '1.9.9'), true);
  assert.equal(updateVersionIsNewer('2.0.0', '2.0.0-pre.2'), true);
  assert.equal(updateVersionIsNewer('2.0.0-pre.10', '2.0.0-pre.9'), true);
  assert.equal(updateVersionIsNewer('2.0.0-pre.1', '2.0.0'), false);
  assert.equal(updateVersionIsNewer('1.9.0', '2.0.0'), false);
  assert.equal(updateVersionIsNewer('', '2.0.0'), false);
});
