import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { normalizeCustomInstructions } from './customInstructions.js';

const srcRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
function test(name, fn) { fn(); console.log(`[pass] ${name}`); }
function between(text, start, end) {
  const from = text.indexOf(start);
  assert.notEqual(from, -1, start);
  const to = text.indexOf(end, from);
  assert.notEqual(to, -1, end);
  return text.slice(from, to);
}

// 触发场景:个性化页读取 / 保存自定义指令,daemon 可能是不返回 enabled 的旧版本。
// 期望行为:缺 enabled 按开启处理(旧版本一直注入);保存开关的返回缺字段时沿用刚点的值。
test('自定义指令开关:旧版 daemon 不返回 enabled 时按开启处理', () => {
  assert.deepEqual(normalizeCustomInstructions({ text: 'a' }), { text: 'a', enabled: true });
  assert.deepEqual(normalizeCustomInstructions({ text: 'a', enabled: false }), { text: 'a', enabled: false });
  assert.deepEqual(normalizeCustomInstructions(null), { text: '', enabled: true });
  assert.equal(normalizeCustomInstructions({ text: 'a' }, false).enabled, false);
});

// 触发场景:在文本框里改了字,不点别处直接去点开关(文本失焦保存先发出)。
// 期望行为:开关有自己的忙碌状态、只发 {enabled},不被文本保存的 saving 吞掉;
//          文本保存仍是失焦触发、只发 {text}。
test('个性化页的自定义指令开关独立保存', () => {
  const settings = fs.readFileSync(path.join(srcRoot, 'components/SettingsPage.jsx'), 'utf8');
  const personalization = between(settings, 'function SectionPersonalization(', '// ─── 技能');
  const toggle = between(personalization, 'const toggleEnabled = async', 'return (');
  assert.match(toggle, /api\.setCustomInstructions\(\{ enabled: next \}\)/);
  assert.doesNotMatch(toggle, /\bsaving\b/);
  assert.match(personalization, /<Toggle[\s\S]*?ariaLabel="自定义指令"/);
  assert.match(personalization, /api\.setCustomInstructions\(\{ text: candidate \}\)/);
});
