import assert from 'node:assert/strict';
import { isMissingFileError, missingResourceMessage, missingResourceName } from './previewResourceMissing.js';

// 触发场景:重新打开一个关掉的文件页签,文件在这期间被删掉了;读文件接口回 404 + { error: 'not found' }。
// 期望行为:认成「资源失效」,预览显示失效页,文案里带文件名。
assert.equal(isMissingFileError({ status: 404, body: { error: 'not found' } }), true);
assert.equal(missingResourceMessage('src/lib/a.js'), '「a.js」已经失效,可能已经被移动或移除');
assert.equal(missingResourceName('C:\\repo\\b.md'), 'b.md');

// 触发场景:其它读文件失败(文件过大、二进制、旧 daemon 没有这条路由的裸 404、网络错误)。
// 期望行为:不算失效,仍走原来的错误提示,免得把「打不开」说成「文件没了」。
for (const error of [
  { status: 415, body: { error: 'file too large' } },
  { status: 404, body: 'Not Found' },
  { status: 404 },
  new Error('Failed to fetch'),
  null,
]) {
  assert.equal(isMissingFileError(error), false);
}
assert.equal(missingResourceMessage(''), '资源已经失效,可能已经被移动或移除');

console.log('[pass] preview resource missing: only not-found answers count, message names the file');
