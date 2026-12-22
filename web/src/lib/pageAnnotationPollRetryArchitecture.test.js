// #220 轮询容错：结构守卫。
//
// 只能从组件源码断言，因为触发点在 PageAnnotations 的 effect 里：
// 轮询的 read 失败一次就必须重新排下一次 timer；早先版本失败即 return，
// 结果断网一次之后页面点击再也开不出浮窗。
// 浮窗快捷键（Enter 只添加、Ctrl+Enter 才发送）在 pageAnnotationChrome.browser.test.js 里真按。
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const sourceRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const component = fs.readFileSync(path.join(sourceRoot, 'components/PageAnnotations.jsx'), 'utf8')
  .replace(/\r\n/g, '\n');

const pollStart = component.indexOf('const poll = async () => {');
assert.ok(pollStart > 0, 'PageAnnotations 必须有轮询函数');
const pollBody = component.slice(pollStart, component.indexOf('timer = setTimeout(poll, controller.getSnapshot().popup ? 100 : 200);\n    };\n', pollStart) + 80);

const failure = pollBody.slice(pollBody.indexOf('ok === false'), pollBody.indexOf('return;', pollBody.indexOf('ok === false')));
assert.match(
  failure,
  /setTimeout\(poll,\s*1000\)/,
  'read 失败后必须退避重排下一次轮询，否则一次断网就让页面点击永久失效',
);
assert.match(failure, /setError\(/, 'read 失败要给出可见提示');
assert.match(
  pollBody,
  /setError\(current => \(current \? '' : current\)\);/,
  '读取恢复后要清掉上一次的失败提示',
);
assert.doesNotMatch(
  pollBody.replace(failure, ''),
  /if \(result\?\.ok === false\) \{\s*setError\([^)]*\);\s*return;/,
  '失败分支不能只 setError 就 return',
);

// 页内的保存 / 发送请求跟着每次读取回来，读完必须马上处理，否则按下 Enter 没有反应。
assert.match(pollBody, /chromeRef\.current\?\.tick\(\)/);

console.log('[pass] 批注轮询在读取失败后继续重试，读到页内请求立即处理');
