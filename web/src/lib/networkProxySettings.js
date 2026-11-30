// 设置 > 配置「网络代理」的纯函数(openspec enterprise-system-proxy)。daemon 接口是
// GET/PUT /api/config/network,PUT 为 patch 语义;代理设置全局一份。

export const NETWORK_PROXY_MODES = Object.freeze(['auto', 'manual', 'off']);

const DETECTED_KINDS = new Set(['pac', 'auto_detect', 'proxy', 'none']);

export function networkProxyDraft(snapshot) {
  const mode = NETWORK_PROXY_MODES.includes(snapshot?.mode) ? snapshot.mode : 'auto';
  return {
    mode,
    proxy_url: typeof snapshot?.proxy_url === 'string' ? snapshot.proxy_url : '',
    no_proxy: typeof snapshot?.no_proxy === 'string' ? snapshot.no_proxy : '',
  };
}

// 与已保存值比较,只提交变了的字段。选「手动」但还没填地址时返回 null:服务端会拒绝
// 这样的配置(下次启动会失败),等地址填好再连同 mode 一起提交。
export function networkProxyPatchFor(draft, saved) {
  if (!draft || !saved) return null;
  const current = networkProxyDraft(saved);
  const url = String(draft.proxy_url || '').trim();
  const noProxy = String(draft.no_proxy || '').trim();
  if (draft.mode === 'manual' && !url) return null;
  const patch = {};
  if (draft.mode !== current.mode) patch.mode = draft.mode;
  if (url !== current.proxy_url) patch.proxy_url = url;
  if (noProxy !== current.no_proxy) patch.no_proxy = noProxy;
  return Object.keys(patch).length ? patch : null;
}

// 服务端 400 带 code;其它失败(网络、500)统一当保存失败。
export function networkProxyErrorKind(error) {
  const code = error?.body?.code;
  if (code === 'invalid_proxy_url' || code === 'manual_requires_url') return code;
  return 'save_failed';
}

export function detectedProxyKind(snapshot) {
  const kind = snapshot?.detected?.kind;
  return DETECTED_KINDS.has(kind) ? kind : 'none';
}

// 手动模式下地址为空:不保存,只提示补填。
export function networkProxyNeedsUrl(draft) {
  return draft?.mode === 'manual' && !String(draft.proxy_url || '').trim();
}
