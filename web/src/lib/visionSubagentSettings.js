import { apiConnectionScope } from './api.js';

// The daemon owns the build default. Never assume the value during startup or
// on a failed GET. Keep pending writes and failed drafts across settings visits.
const stores = new WeakMap();

export function visionSubagentSettingsStore(client) {
  const scope = apiConnectionScope(client);
  if (stores.has(scope)) return stores.get(scope);
  let state = { enabled: null, loading: false, saving: false, error: null };
  const listeners = new Set();
  const publish = (patch) => {
    state = { ...state, ...patch };
    for (const fn of listeners) fn();
  };
  const checkScope = () => {
    if (apiConnectionScope(client) !== scope) throw new Error('Connection changed');
  };
  let reading;
  let writing;
  const load = () => {
    if (writing || reading) return writing || reading;
    if (state.error === 'save') return Promise.resolve(false);
    publish({ loading: true, error: null });
    reading = Promise.resolve().then(async () => {
      try {
        checkScope();
        const response = await client.getVisionSubagent();
        checkScope();
        if (typeof response?.enabled !== 'boolean') throw new Error('Missing vision setting');
        publish({ enabled: response.enabled });
        return true;
      } catch {
        publish({ enabled: null, error: 'load' });
        return false;
      } finally {
        reading = null;
        publish({ loading: false });
      }
    });
    return reading;
  };
  const set = (enabled) => {
    if (state.loading || state.enabled === null || typeof enabled !== 'boolean') return Promise.resolve(false);
    publish({ enabled, saving: true, error: null });
    if (writing) return writing;
    writing = Promise.resolve().then(async () => {
      try {
        let submitted;
        do {
          checkScope();
          submitted = state.enabled;
          const result = await client.setVisionSubagent({ enabled: submitted });
          checkScope();
          if (result?.enabled !== submitted) throw new Error('Unconfirmed vision setting');
        } while (state.enabled !== submitted);
        return true;
      } catch {
        publish({ error: 'save' });
        return false;
      } finally {
        writing = null;
        publish({ saving: false });
      }
    });
    return writing;
  };
  const store = {
    getSnapshot: () => state,
    subscribe(fn) { listeners.add(fn); return () => listeners.delete(fn); },
    load, set,
    retry: () => state.error === 'save' ? set(state.enabled) : load(),
  };
  stores.set(scope, store);
  return store;
}
