// 网页内批注界面在主界面这一侧的逻辑:文案和计数怎么送过去,页内提出的保存 / 发送怎么办。
// 页内界面本身的行为由 pageAnnotationChrome.browser.test.js 在真浏览器里测。
import assert from 'node:assert/strict';
import {
  createPageAnnotationChrome, pageAnnotationChromeConfig, pageAnnotationChromeLabels,
  pageAnnotationCommandError, pageAnnotationSaveError, readPageAnnotationTheme,
} from './pageAnnotationChrome.js';

const tick = () => new Promise(resolve => setTimeout(resolve, 0));
function setup({ results = {}, submit = async () => ({ ok: true }) } = {}) {
  let snapshot = { active: true, document_id: 'doc-1', pending_count: 1, intent: null };
  const commands = [];
  const observed = [];
  let sessionId = 'session-1';
  const controller = {
    getSnapshot: () => snapshot,
    command: async (action, fields) => {
      commands.push([action, fields]);
      const result = results[action];
      return typeof result === 'function' ? result(fields) : result || { ok: true, annotations: snapshot };
    },
  };
  const chrome = createPageAnnotationChrome({
    controller, client: 'me', submit, onSaved: value => { observed.push(value); commands.push(['observed']); },
    readConfig: (current, state) => pageAnnotationChromeConfig({ snapshot: current, sessionId, labels: { card: {} }, ...state }),
  });
  return {
    chrome, commands, observed,
    set: next => { snapshot = { ...snapshot, ...next }; },
    session: next => { sessionId = next; },
    chromeUpdates: () => commands.filter(([action]) => action === 'set_chrome').map(([, fields]) => fields.chrome),
  };
}

{
  // 触发场景:页面上有 0 / 3 条待发批注,有没有选中会话。
  // 期望行为:计数、发送按钮文案和可用状态由主界面算好;没有会话时不能发送。
  const empty = pageAnnotationChromeConfig({ snapshot: { pending_count: 0 }, sessionId: 's' });
  assert.equal(empty.count_label, '正在批注 · 0');
  assert.deepEqual([empty.send_label, empty.can_send, empty.can_discard], ['发送', false, false]);
  const three = pageAnnotationChromeConfig({ snapshot: { pending_count: 3 }, sessionId: 's' });
  assert.deepEqual([three.count_label, three.send_label, three.send_tip, three.can_send, three.can_discard],
    ['正在批注 · 3', '发送 3', '发送 3 条批注', true, true]);
  const none = pageAnnotationChromeConfig({ snapshot: { pending_count: 3 }, sessionId: '' });
  assert.deepEqual([none.has_session, none.can_send], [false, false]);
  console.log('[pass] 工具条的计数与可用状态由主界面算好');
}

{
  // 触发场景:轮询每 200 毫秒一次,大多数时候什么都没变。
  // 期望行为:没变就不发命令;变了只发变的那几项;换了文档(页内界面是新的)整份重发。
  // 回归表现:每次轮询都把全部文案重发一遍,页面一直在重建工具条。
  const { chrome, set, session, chromeUpdates } = setup();
  const started = chrome.startFields();
  assert.equal(started.chrome.client, 'me');
  assert.ok(started.chrome.labels);
  chrome.started({ ok: true });
  await chrome.tick(); await chrome.tick();
  assert.equal(chromeUpdates().length, 0);
  set({ pending_count: 2 });
  await chrome.tick();
  assert.deepEqual(Object.keys(chromeUpdates()[0]).sort(), ['count_label', 'send_label', 'send_tip']);
  session('');
  await chrome.tick();
  assert.deepEqual(chromeUpdates()[1], { has_session: false, can_send: false });
  set({ document_id: 'doc-2' });
  await chrome.tick();
  assert.ok(chromeUpdates()[2].labels, '新文档要整份重发');
  set({ active: false, pending_count: 9 });
  await chrome.tick();
  assert.equal(chromeUpdates().length, 3, '退出批注模式后不再发');
  console.log('[pass] 只发变化的项,换文档时整份重发');
}

{
  // 触发场景:页内按 Enter 保存;轮询在处理期间又读到同一条请求。
  // 期望行为:只保存一次;保存后把新状态报给待发箱,不触发发送。
  let submits = 0;
  const { chrome, commands, set, observed } = setup({ submit: async () => { submits += 1; return { ok: true }; } });
  chrome.startFields(); chrome.started({ ok: true });
  set({ intent: { seq: 1, client: 'me', type: 'save', description: '改大一点', send: false } });
  await Promise.all([chrome.tick(), chrome.tick(), chrome.tick()]);
  const saves = commands.filter(([action]) => action === 'save');
  assert.deepEqual(saves, [['save', { description: '改大一点' }]]);
  assert.equal(observed.length, 1);
  assert.equal(submits, 0);
  // 另一个界面实例(重载前的自己、面板窗口)留下的请求不能执行。
  set({ intent: { seq: 2, client: 'someone-else', type: 'save', description: '不该存', send: false } });
  await chrome.tick();
  assert.equal(commands.filter(([action]) => action === 'save').length, 1);
  console.log('[pass] 同一条保存请求只执行一次,不执行别的实例的请求');
}

{
  // 触发场景:Ctrl+Enter 保存并发送。
  // 期望行为:先保存、再把记录报给待发箱、最后发送;发送期间工具条显示发送中,结束后恢复。
  // 回归表现:发送时待发箱里还没有刚存的那条,结果少发一条。
  let release;
  const gate = new Promise(resolve => { release = resolve; });
  const { chrome, commands, set, chromeUpdates } = setup({
    submit: () => { commands.push(['submit']); return gate; },
  });
  chrome.startFields(); chrome.started({ ok: true });
  set({ intent: { seq: 1, client: 'me', type: 'save', description: 'x', send: true } });
  const working = chrome.tick();
  await tick(); await tick();
  assert.deepEqual(commands.map(([action]) => action).filter(action => action !== 'set_chrome'), ['save', 'observed', 'submit']);
  assert.equal(chromeUpdates().some(update => update.sending === true), true);
  release({ ok: true });
  await working;
  assert.equal(chromeUpdates().at(-1).sending, false);
  console.log('[pass] Ctrl+Enter 先保存、再入待发箱、再发送');
}

{
  // 触发场景:点发送后网络失败;随后再发一次成功。
  // 期望行为:立刻回执(按钮不会卡住),失败原因送到工具条,成功后清掉。
  let attempt = 0;
  const { chrome, set, chromeUpdates } = setup({ submit: async () => { attempt += 1; if (attempt === 1) throw new Error('boom'); return { ok: true }; } });
  chrome.startFields(); chrome.started({ ok: true });
  set({ intent: { seq: 5, client: 'me', type: 'send' } });
  await chrome.tick();
  assert.equal(chromeUpdates().some(update => update.result?.seq === 5 && update.result.ok === true), true);
  assert.ok(chromeUpdates().at(-1).send_error, '失败原因要送到工具条');
  set({ intent: { seq: 6, client: 'me', type: 'send' } });
  await chrome.tick();
  assert.equal(attempt, 2);
  assert.equal(chromeUpdates().filter(update => 'send_error' in update).at(-1).send_error, '');
  console.log('[pass] 发送失败的原因显示在工具条里,再次发送时清掉');
}

{
  // 触发场景:保存被原生侧拒绝。
  // 期望行为:回执带中文原因、不进待发箱也不发送;认不出的英文原因给一句通用的话。
  const { chrome, set, chromeUpdates, observed } = setup({
    results: { save: { ok: false, error: 'Annotation was removed while editing' } },
    submit: async () => assert.fail('保存失败不能发送'),
  });
  chrome.startFields(); chrome.started({ ok: true });
  set({ intent: { seq: 3, client: 'me', type: 'save', description: 'x', send: true } });
  await chrome.tick();
  assert.deepEqual(chromeUpdates().at(-1).result, { seq: 3, ok: false, error: '这条批注已被删除' });
  assert.equal(observed.length, 0);
  assert.equal(pageAnnotationSaveError('stale_target'), '网页批注操作失败');
  assert.equal(pageAnnotationCommandError('Unsupported annotation field'), '当前桌面版本不支持网页批注');
  assert.equal(pageAnnotationCommandError(''), '网页批注操作失败');
  console.log('[pass] 保存失败回执中文原因,旧桌面壳给出不支持的提示');
}

{
  // 触发场景:截图完成、丢弃、界面卸载。
  const { chrome, commands, set, chromeUpdates } = setup();
  chrome.startFields(); chrome.started({ ok: true });
  await chrome.captured();
  assert.deepEqual(chromeUpdates().at(-1), { captured: true }, '没有别的变化时也要把截图完成告诉页内');
  set({ intent: { seq: 9, client: 'me', type: 'discard' } });
  await chrome.tick();
  assert.equal(commands.filter(([action]) => action === 'discard').length, 1);
  chrome.dispose();
  const count = commands.length;
  set({ pending_count: 7, intent: null });
  await chrome.tick();
  assert.equal(commands.length, count, '卸载后不再发命令');
  console.log('[pass] 截图完成、丢弃与卸载');
}

{
  // 触发场景:页内运行时按字段名取文案。
  // 期望行为:运行时画的每一个样式字段都有名称和恢复文案,四个方向有短标签。
  const { fields, errors, card } = pageAnnotationChromeLabels();
  const { extractRuntime } = await import('./pageAnnotationBrowserHarness.js');
  const source = extractRuntime('page_annotation_card_runtime.hpp', 'ACECARD');
  const rows = [...source.slice(source.indexOf('const rows'), source.indexOf('const fonts')).matchAll(/\['([a-z-]+)', '/g)].map(match => match[1]);
  assert.ok(rows.length >= 11, JSON.stringify(rows));
  const sides = ['padding', 'margin'].flatMap(name => ['top', 'right', 'bottom', 'left'].map(side => `${name}-${side}`));
  for (const field of [...rows, 'width', 'height', 'row-gap', 'column-gap', ...sides]) {
    assert.ok(fields[field]?.name && fields[field]?.reset, `${field} 缺文案`);
  }
  for (const field of sides) assert.ok(fields[field].side, `${field} 缺方向短标签`);
  assert.ok(errors.invalid_style_value && card.keys.startsWith('Enter 添加 · '));
  // 运行时里不出现面向用户的中文字面量(注释除外),换语言时才不会漏。
  const code = ['page_annotation_chrome_runtime.hpp:ACECHROME', 'page_annotation_card_runtime.hpp:ACECARD'].map((item) => {
    const [name, delimiter] = item.split(':');
    return extractRuntime(name, delimiter).replace(/\/\*[\s\S]*?\*\//g, '').replace(/^\s*\/\/.*$/gm, '');
  }).join('\n');
  assert.doesNotMatch(code, /[\u4e00-\u9fff]/);
  assert.deepEqual(readPageAnnotationTheme({}), {}, '没有页面时不报错');
  console.log('[pass] 页内用到的字段都有文案,运行时里没有写死的中文');
}
