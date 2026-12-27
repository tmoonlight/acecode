import assert from 'node:assert/strict';
import { visionSubagentSettingsStore } from './visionSubagentSettings.js';

for (const initial of [true, false]) {
  let stored = initial;
  let release;
  const writes = [];
  const client = {
    getVisionSubagent: async () => ({ enabled: stored }),
    async setVisionSubagent({ enabled }) {
      writes.push(enabled);
      if (writes.length === 1) await new Promise((resolve) => { release = resolve; });
      stored = enabled;
      return { enabled };
    },
  };
  const store = visionSubagentSettingsStore(client);
  assert.equal(store.getSnapshot().enabled, null);
  await store.load();
  assert.equal(store.getSnapshot().enabled, initial);
  const saving = store.set(!initial);
  await Promise.resolve();
  const reopened = visionSubagentSettingsStore(client);
  const loading = reopened.load();
  const latest = reopened.set(initial);
  assert.deepEqual(writes, [!initial]);
  release();
  await Promise.all([saving, loading, latest]);
  assert.deepEqual(writes, [!initial, initial]);
  assert.equal(stored, initial);
  assert.equal(reopened.getSnapshot().enabled, initial);
}

{
  let loads = 0;
  let attempts = 0;
  const client = {
    getVisionSubagent: async () => (++loads === 1 ? {} : { enabled: true }),
    setVisionSubagent: async () => ({ enabled: ++attempts === 1 }),
  };
  const store = visionSubagentSettingsStore(client);
  assert.equal(await store.load(), false);
  assert.equal(store.getSnapshot().error, 'load');
  await store.retry();
  assert.equal(await store.set(false), false);
  await visionSubagentSettingsStore(client).load();
  assert.equal(store.getSnapshot().error, 'save');
  assert.equal(store.getSnapshot().enabled, false);
  assert.equal(loads, 2);
  assert.equal(await store.retry(), true);
  assert.equal(store.getSnapshot().error, null);
  assert.equal(attempts, 2);
}
console.log('vision subagent settings passed');
