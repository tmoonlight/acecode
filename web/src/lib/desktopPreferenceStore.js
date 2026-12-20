import { readWithFallback, writeSafely } from './usePreference.js';

// 桌面版 daemon 每次可能换端口,localStorage 按来源隔离会丢;这类侧栏偏好以 daemon 的
// state.json 为准,localStorage 只作缓存和旧值导入。普通浏览器不传 read / write,各存各的。
export function createDesktopPreferenceStore({ key, storage, validate, normalize, read, write }) {
  const cached = readWithFallback(key, null, validate, storage);
  let prefs = normalize(cached);
  let restoration = null;
  let pending = null;
  let saving = null;
  const listeners = new Set();

  function publish(next) {
    prefs = next;
    writeSafely(key, prefs, storage);
    for (const listener of listeners) listener();
  }

  function checked(saved) {
    if (!validate(saved)) throw new Error(`Invalid saved preference: ${key}`);
    return saved;
  }

  async function restoreDesktop() {
    let saved = await read();
    if (saved === null && cached) saved = await write(prefs, { ifAbsent: true });
    // 读取期间用户已经改过,以用户的为准。
    if (saved === null || pending) return;
    publish(normalize(checked(saved)));
  }

  function restore() {
    if (!read) return Promise.resolve();
    if (!restoration) {
      restoration = restoreDesktop().catch((error) => {
        restoration = null;
        throw error;
      });
    }
    return restoration;
  }

  async function savePending() {
    while (pending) {
      const target = pending;
      checked(await write(target));
      if (pending === target) pending = null;
    }
  }

  function flush() {
    if (!saving && pending) {
      saving = savePending().finally(() => { saving = null; });
    }
    return saving || Promise.resolve();
  }

  return {
    getSnapshot: () => prefs,
    subscribe(listener) {
      listeners.add(listener);
      return () => listeners.delete(listener);
    },
    restore,
    change(next) {
      publish(next);
      if (write) {
        pending = next;
        // 调用方随后的 flush 会等待队列并重试尚未成功的快照。
        void flush().catch(() => {});
      }
    },
    flush,
  };
}
