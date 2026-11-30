import assert from 'node:assert/strict';
import {
  detectedProxyKind, networkProxyDraft, networkProxyErrorKind, networkProxyNeedsUrl, networkProxyPatchFor,
} from './networkProxySettings.js';

function test(name, fn) { fn(); console.log(`[pass] ${name}`); }

// 场景:daemon 返回的快照缺字段或模式不认识(旧 daemon / 手改 config.json)。
// 期望:草稿回到「跟随系统」与空字符串,页面不崩。
test('network proxy draft normalizes missing fields', () => {
  assert.deepEqual(networkProxyDraft(null), { mode: 'auto', proxy_url: '', no_proxy: '' });
  assert.deepEqual(networkProxyDraft({ mode: 'system', proxy_url: 5 }), { mode: 'auto', proxy_url: '', no_proxy: '' });
  assert.deepEqual(networkProxyDraft({ mode: 'manual', proxy_url: 'http://p:1', no_proxy: '.corp' }),
    { mode: 'manual', proxy_url: 'http://p:1', no_proxy: '.corp' });
});

// 场景:只改了某一项后失焦保存。
// 期望:只提交变了的字段(去掉两端空白);什么都没变时不发请求。
test('network proxy patch only carries changed fields', () => {
  const saved = { mode: 'auto', proxy_url: 'http://p:1', no_proxy: '' };
  assert.equal(networkProxyPatchFor({ mode: 'auto', proxy_url: 'http://p:1', no_proxy: '' }, saved), null);
  assert.deepEqual(networkProxyPatchFor({ mode: 'off', proxy_url: 'http://p:1', no_proxy: '' }, saved), { mode: 'off' });
  assert.deepEqual(networkProxyPatchFor({ mode: 'auto', proxy_url: 'http://p:1', no_proxy: ' .corp ' }, saved), { no_proxy: '.corp' });
});

// 场景:从「跟随系统」切到「手动」但还没填地址。
// 期望:不保存(服务端会拒绝,写进去下次启动也会失败),界面提示补填;填好后连同
// mode 一起提交。之前填过地址时直接切换即可保存。
test('manual mode waits for an address before saving', () => {
  const saved = { mode: 'auto', proxy_url: '', no_proxy: '' };
  const pending = { mode: 'manual', proxy_url: '  ', no_proxy: '' };
  assert.equal(networkProxyNeedsUrl(pending), true);
  assert.equal(networkProxyPatchFor(pending, saved), null);
  assert.deepEqual(networkProxyPatchFor({ ...pending, proxy_url: 'socks5://10.0.0.2:1080' }, saved),
    { mode: 'manual', proxy_url: 'socks5://10.0.0.2:1080' });
  assert.deepEqual(networkProxyPatchFor({ mode: 'manual', proxy_url: 'http://p:1', no_proxy: '' },
    { mode: 'off', proxy_url: 'http://p:1', no_proxy: '' }), { mode: 'manual' });
  assert.equal(networkProxyNeedsUrl({ mode: 'auto', proxy_url: '' }), false);
});

// 场景:保存失败。
// 期望:服务端给出的地址类错误码原样映射,其它一律算「保存失败」。
test('network proxy error kinds', () => {
  assert.equal(networkProxyErrorKind({ body: { code: 'invalid_proxy_url' } }), 'invalid_proxy_url');
  assert.equal(networkProxyErrorKind({ body: { code: 'manual_requires_url' } }), 'manual_requires_url');
  assert.equal(networkProxyErrorKind({ body: { error: 'CONFIG_FAILED' } }), 'save_failed');
  assert.equal(networkProxyErrorKind(new Error('offline')), 'save_failed');
});

// 场景:「跟随系统」那一行显示系统里检测到什么。
// 期望:认识的类别原样返回,缺失或未知时当作 none。
test('detected proxy kind', () => {
  assert.equal(detectedProxyKind({ detected: { kind: 'pac' } }), 'pac');
  assert.equal(detectedProxyKind({ detected: { kind: 'auto_detect' } }), 'auto_detect');
  assert.equal(detectedProxyKind({ detected: { kind: 'weird' } }), 'none');
  assert.equal(detectedProxyKind(null), 'none');
});
