// 代理登录弹窗的纯函数(openspec enterprise-system-proxy)。daemon 在网络请求遇到
// 代理 407 时推 proxy_auth_required;页面打开时也可经 GET /api/network/proxy-auth
// 拿到仍在等待的代理。

export function normalizeProxyAuthPending(value) {
  if (!value || typeof value !== 'object') return null;
  const proxy = typeof value.proxy === 'string' ? value.proxy.trim() : '';
  if (!proxy) return null;
  return {
    proxy,
    username: typeof value.username === 'string' ? value.username : '',
    rejected: value.rejected === true,
  };
}

export function proxyAuthPendingFromMessage(message) {
  if (!message || message.type !== 'proxy_auth_required') return null;
  return normalizeProxyAuthPending(message.payload);
}

// 提交结果 → 页面要显示的错误类别;null = 已保存并验证通过。
// expired = 这个代理已经不在等待(别的窗口里保存过),直接关弹窗。
export function proxyAuthSubmitError({ result, error } = {}) {
  if (error) return error?.status === 409 ? 'expired' : 'failed';
  if (result?.ok === true) return null;
  if (result?.code === 'rejected') return 'rejected';
  return 'failed';
}

// 同一个代理的新推送不打断正在填写的弹窗;换了代理才替换。
export function nextProxyAuthPending(current, incoming) {
  if (!incoming) return current;
  if (current && current.proxy === incoming.proxy) return current;
  return incoming;
}
