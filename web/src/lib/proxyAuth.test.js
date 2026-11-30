import assert from 'node:assert/strict';
import {
  nextProxyAuthPending, normalizeProxyAuthPending, proxyAuthPendingFromMessage, proxyAuthSubmitError,
} from './proxyAuth.js';

function test(name, fn) { fn(); console.log(`[pass] ${name}`); }

// 场景:daemon 推来的 proxy_auth_required 或 GET 返回的 pending。
// 期望:只认带代理地址的对象;用户名缺省为空;rejected 只有明确 true 才算。
test('proxy auth pending normalization', () => {
  assert.equal(normalizeProxyAuthPending(null), null);
  assert.equal(normalizeProxyAuthPending({ proxy: '  ' }), null);
  assert.deepEqual(normalizeProxyAuthPending({ proxy: 'proxy.corp:8080' }),
    { proxy: 'proxy.corp:8080', username: '', rejected: false });
  assert.deepEqual(normalizeProxyAuthPending({ proxy: 'proxy.corp:8080', username: 'alice', rejected: 'yes' }),
    { proxy: 'proxy.corp:8080', username: 'alice', rejected: false });
  assert.deepEqual(proxyAuthPendingFromMessage({ type: 'proxy_auth_required', payload: { proxy: 'p:1', rejected: true } }),
    { proxy: 'p:1', username: '', rejected: true });
  assert.equal(proxyAuthPendingFromMessage({ type: 'channels_request', payload: { proxy: 'p:1' } }), null);
});

// 场景:同一次搜索里多个请求都撞到 407,daemon 只推一次,但页面也可能先 GET 再收到推送。
// 期望:同一个代理不替换正在填写的弹窗(不清掉已输入的内容);换代理才替换。
test('same proxy does not interrupt an open dialog', () => {
  const open = { proxy: 'p:1', username: 'alice', rejected: false };
  assert.equal(nextProxyAuthPending(open, { proxy: 'p:1', username: '', rejected: true }), open);
  assert.deepEqual(nextProxyAuthPending(open, { proxy: 'q:2', username: '', rejected: false }),
    { proxy: 'q:2', username: '', rejected: false });
  assert.equal(nextProxyAuthPending(open, null), open);
});

// 场景:提交账号后的几种结果。
// 期望:验证通过 → null;代理仍回 407 → rejected;409(别处已保存,不再等待)→ expired;其它 → failed。
test('proxy auth submit outcome', () => {
  assert.equal(proxyAuthSubmitError({ result: { ok: true } }), null);
  assert.equal(proxyAuthSubmitError({ result: { ok: false, code: 'rejected' } }), 'rejected');
  assert.equal(proxyAuthSubmitError({ error: { status: 409 } }), 'expired');
  assert.equal(proxyAuthSubmitError({ error: { status: 500 } }), 'failed');
  assert.equal(proxyAuthSubmitError({ result: null }), 'failed');
});
