// 打开着的 PPT。页签切走、切会话、收起面板都会卸载编辑器,但内容和撤销历史要留着,
// 切走后先保存。已保存的文稿最多留最近两份、十分钟；有未存修改的文稿留到保存成功。
import { SlideEditorStore } from './editorStore.js';

const KEEP_IDLE = 2;
const KEEP_MS = 10 * 60 * 1000;

export function createSlideDocuments({ create = (...args) => new SlideEditorStore(...args), keepMs = KEEP_MS } = {}) {
  const entries = new Map();

  const drop = async (key, entry) => {
    clearTimeout(entry.timer);
    await entry.store.save?.();
    if (entry.users > 0 || entries.get(key) !== entry) return; // 存的这会儿又打开了
    clearTimeout(entry.timer);
    if (entry.store.dirty || entry.store.conflict || entry.store.busy || entry.store.saving) {
      entry.timer = setTimeout(() => { void drop(key, entry); }, keepMs);
      return;
    }
    entries.delete(key);
    entry.store.dispose();
  };

  const trim = () => {
    const idle = [...entries].filter(([, entry]) => entry.users === 0).sort((a, b) => b[1].releasedAt - a[1].releasedAt);
    idle.slice(KEEP_IDLE).forEach(([key, entry]) => { void drop(key, entry); });
  };

  return {
    acquire(api, cwd, path) {
      const key = `${cwd}\u0000${path}`;
      let entry = entries.get(key);
      if (!entry) {
        entry = { store: create(api, cwd, path), users: 0, timer: null, releasedAt: 0 };
        entries.set(key, entry);
        void entry.store.load();
      } else {
        clearTimeout(entry.timer);
        entry.store.api = api;
        if (entry.store.status === 'error') void entry.store.load();
        else void entry.store.checkRevision();
      }
      entry.users += 1;
      let released = false;
      return {
        store: entry.store,
        release() {
          if (released) return;
          released = true;
          entry.users -= 1;
          if (entry.users > 0) return;
          entry.releasedAt = Date.now();
          void entry.store.save?.();
          entry.timer = setTimeout(() => { void drop(key, entry); }, keepMs);
          trim();
        },
      };
    },
    size: () => entries.size,
  };
}

export const slideDocuments = createSlideDocuments();
