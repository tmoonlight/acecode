import { parseAgentBrowserBridgeResult } from './agentBrowser.js';

export async function runPageAnnotationCommand(pageId, command, win = globalThis.window) {
  if (typeof win?.aceDesktop_agentBrowserAnnotationCommand !== 'function') {
    return { ok: false, error: '当前桌面版本不支持网页批注' };
  }
  return parseAgentBrowserBridgeResult(
    await win.aceDesktop_agentBrowserAnnotationCommand({ page_id: pageId, command }),
  );
}

export async function capturePageAnnotationScreenshot(pageId, win = globalThis.window) {
  if (typeof win?.aceDesktop_agentBrowserAnnotationScreenshot !== 'function') {
    return { ok: false, error: '当前桌面版本不支持网页批注截图' };
  }
  const result = parseAgentBrowserBridgeResult(
    await win.aceDesktop_agentBrowserAnnotationScreenshot({ page_id: pageId }),
  );
  const data = result?.result?.data;
  if (result?.ok !== true || result?.page_id !== pageId || typeof data !== 'string' || !data) {
    return { ok: false, error: result?.error || '网页截图失败' };
  }
  return { ok: true, data, mimeType: 'image/png' };
}

export function createPageAnnotationController({ pageId, invoke = runPageAnnotationCommand, onChange }) {
  let snapshot = { document_id: '', active: false, popup: false, pending_count: 0, revision: -1 };
  let tail = Promise.resolve();
  let disposed = false;
  const observe = (next) => {
    if (disposed || !next || !Number.isSafeInteger(next.revision)
        || next.revision <= snapshot.revision) return;
    snapshot = next;
    onChange?.(snapshot);
  };
  return {
    observe,
    getSnapshot: () => snapshot,
    command(action, fields = {}) {
      const command = {
        action, document_id: snapshot.document_id,
        ...(['preview_style', 'preview_text'].includes(action) ? { target_id: snapshot.target?.id } : {}),
        ...(action === 'save' ? {
          target_id: snapshot.target?.id ?? null,
          target_ids: (snapshot.targets || []).map(target => target.id),
          region: snapshot.region ? { ...snapshot.region } : null,
        } : {}),
        ...fields,
      };
      const run = async () => {
        if (disposed) return { ok: false, cancelled: true };
        try {
          const result = await invoke(pageId, command);
          if (result?.ok === true && result.page_id === pageId) observe(result.annotations);
          return result;
        } catch (error) {
          return { ok: false, error: String(error?.message || error) };
        }
      };
      const result = tail.then(run);
      tail = result.then(() => undefined);
      return result;
    },
    dispose() { disposed = true; },
  };
}
