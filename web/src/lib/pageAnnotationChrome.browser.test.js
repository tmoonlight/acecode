// 网页内批注界面(工具条 / 卡片 / 下拉 / 丢弃确认)的真浏览器行为测试。
// 被测页面故意写得难缠:全局 CSS 想把一切藏掉、焦点陷阱、点空白就关的浮层、模态对话框。
//
// 各场景互不依赖:直接运行时分成几份、每份一个浏览器同时跑,输出按份打印。
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { annotationChromeSource, extractRuntime, openAnnotationBrowser } from './pageAnnotationBrowserHarness.js';
import { pageAnnotationChromeConfig } from './pageAnnotationChrome.js';

const PARTS = 4;
const part = process.argv[2] === undefined ? null : Number(process.argv[2]);
if (part === null) {
  const codes = await Promise.all(Array.from({ length: PARTS }, (_, index) => new Promise((resolve) => {
    const child = spawn(process.execPath, [fileURLToPath(import.meta.url), String(index)], { windowsHide: true });
    let output = '';
    for (const stream of [child.stdout, child.stderr]) stream.on('data', (chunk) => { output += chunk; });
    child.on('exit', (code) => { process.stdout.write(output); resolve(code); });
  })));
  process.exit(codes.every(code => code === 0) ? 0 : 1);
}
let scenarios = 0;
const scenario = async (body) => {
  if (scenarios++ % PARTS === part) await body();
};

const runtime = extractRuntime('page_annotation_runtime.hpp', 'ACEANNOTATION');
const text = extractRuntime('page_annotation_text_runtime.hpp', 'ACETEXT');
const styles = extractRuntime('page_annotation_style_runtime.hpp', 'ACESTYLES');
const chrome = annotationChromeSource();
const theme = { theme: { '--ace-surface': '#ffffff', '--ace-fg': '#1a1a1a', '--ace-accent': '#2563eb', '--ace-accent-rgb': '37, 99, 235' }, font: 'sans-serif', color_scheme: 'light', pixel_ratio: 1 };
const config = (count = 0, extra = {}) => ({
  client: 'client-1', ...pageAnnotationChromeConfig({ snapshot: { pending_count: count }, sessionId: 'session-1', theme }), ...extra,
});
const browser = await openAnnotationBrowser();
const { request, click, move, mouse, press, type } = browser;
const CTRL = 2;
const SHIFT = 8;
let documentId = '';
let world;
let revision = 0;
const page = expression => browser.evaluate(expression);
const inside = expression => browser.evaluate(`(() => { const root = globalThis.__root; const $ = value => root.querySelector(value); return ${expression}; })()`, world);
const run = async (action, fields = {}) => {
  const current = action === 'save' ? await run('read') : null;
  return browser.evaluate(`(${runtime})(${JSON.stringify({
    action, document_id: documentId,
    ...(current ? { target_id: current.target?.id ?? null, target_ids: current.targets.map(target => target.id), region: current.region } : {}),
    ...fields,
  })},${text},${styles}${fields.chrome ? `,${chrome}` : ''})`, world);
};
const settle = () => new Promise(resolve => setTimeout(resolve, 60));
const visible = selector => inside(`(() => { const node = $(${JSON.stringify(selector)}); return !!node && !node.hidden && node.getClientRects().length > 0; })()`);
const center = async selector => {
  const at = await inside(`(() => { const r = $(${JSON.stringify(selector)}).getBoundingClientRect(); return [r.left + r.width / 2, r.top + r.height / 2, r.left, r.top, r.right, r.bottom]; })()`);
  return at;
};
const tap = async selector => { const [x, y] = await center(selector); await click(x, y); await settle(); };
const labelled = label => `[aria-label="${label}"]`;
const focused = () => inside('root.activeElement?.getAttribute("aria-label") || root.activeElement?.className || ""');
const comment = labelled('批注描述');
const value = selector => inside(`$(${JSON.stringify(selector)}).value`);
const target = property => page(`getComputedStyle(document.getElementById('target')).getPropertyValue('${property}')`);
const pageHtml = `<!doctype html><meta charset="utf-8"><title>难缠的网页</title><style>
  body { margin: 0; font: 16px Arial; color: #222; background: #fff; height: 1600px; }
  div { display: none !important; opacity: 0 !important; pointer-events: none !important; }
  * { letter-spacing: 3px; text-transform: uppercase; }
  section { position: absolute; left: 20px; width: 200px; height: 40px; }
  #target { top: 20px; color: rgb(255, 0, 0); padding: 4px; }
  #other { top: 420px; }
  #field { position: absolute; left: 560px; top: 20px; }
</style><section id="target">目标文字</section><section id="other">另一个</section><input id="field">
<dialog id="modal"><section id="inner">对话框内容</section></dialog>
<script>
  window.seen = [];
  for (const type of ['pointerdown', 'mousedown', 'mouseup', 'click', 'keydown', 'keyup', 'keypress', 'input', 'beforeinput', 'change',
    'wheel', 'contextmenu', 'compositionstart', 'focusin', 'focusout']) {
    document.addEventListener(type, event => seen.push(type + ':' + (event.target.id || event.target.localName)));
  }
  // 常见的焦点陷阱:焦点一离开对话框就抢回来。
  document.addEventListener('focusin', event => { if (window.trap && event.target.id !== 'field') field.focus(); });
  document.addEventListener('focusout', event => { if (window.trap) setTimeout(() => field.focus()); });
</script>`;
// 每个场景从全新的网页开始;attachShadow 在隔离世界里记下批注层的 closed shadow root。
const open = async ({ chromeConfig = config(), html = pageHtml, setup = '' } = {}) => {
  documentId = `doc-${++revision}`;
  await request('Page.navigate', { url: 'about:blank' });
  await settle();
  const { frameTree } = await request('Page.getFrameTree');
  await request('Page.setDocumentContent', { frameId: frameTree.frame.id, html });
  if (setup) await page(setup);
  world = await browser.isolatedWorld('acecode-page-annotations-v1');
  await browser.evaluate(`(() => {
    const attach = Element.prototype.attachShadow;
    Element.prototype.attachShadow = function (init) { const root = attach.call(this, init); globalThis.__root = root; return root; };
  })()`, world);
  const result = await run('start', { chrome: chromeConfig });
  assert.equal(result.error, undefined, JSON.stringify(result));
  await settle();
  return result;
};
const reply = (seq, extra = { ok: true }) => run('set_chrome', { chrome: { result: { seq, ...extra } } });

try {
  await request('Emulation.setDeviceMetricsOverride', { width: 800, height: 600, deviceScaleFactor: 1, mobile: false });

  // 触发场景:网页 CSS 用 !important 藏掉所有 div、给所有元素加字距。
  // 期望行为:工具条照常显示在底部居中,字距不受影响,外框以外没有任何多余的底。
  // 回归表现:网页规则穿进批注层,工具条消失或变形。
  await scenario(async () => {
    await open({ chromeConfig: config(3) });
    assert.equal(await visible('.ace-annotation-toolbar'), true);
    const [, , left, top, right, bottom] = await center('.ace-annotation-toolbar');
    assert.ok(Math.abs((left + right) / 2 - await page('document.documentElement.clientWidth') / 2) < 1 && Math.abs(bottom - 584) < 1, JSON.stringify([left, top, right, bottom]));
    assert.equal(await inside("$('.ace-annotation-count').textContent"), '正在批注 · 3');
    assert.equal(await inside("getComputedStyle($('.ace-annotation-tooltip')).letterSpacing"), 'normal');
    assert.equal(await inside("getComputedStyle($('.ace-annotation-toolbar')).textTransform"), 'none');
    // 工具条四周的网页仍归网页:点在工具条左侧空白处命中的是网页,不是批注层的整层。
    assert.equal(await page(`document.elementFromPoint(${left - 20}, ${top + 20}).localName`), 'body');
    console.log('[pass] 工具条画在网页里,不受网页样式影响,也不挡住四周的网页');
  });

  // 触发场景:用户拖工具条、隐藏标记、按住看原图、退出。
  // 期望行为:拖动不出网页边界;按住才看原图、松开恢复;退出后批注模式关闭。
  await scenario(async () => {
    await open({ chromeConfig: config(1) });
    const [x, y] = await center(labelled('移动工具栏'));
    await move(x, y); await mouse('mousePressed', x, y, { buttons: 1 });
    await move(x - 900, y - 900, 1); await mouse('mouseReleased', x - 900, y - 900); await settle();
    const [, , left, top] = await center('.ace-annotation-toolbar');
    assert.deepEqual([left, top], [0, 0], '拖到网页外时停在边上');
    await tap(labelled('隐藏标记'));
    assert.equal((await run('read')).markers_hidden, true);
    assert.equal(await inside(`$('${labelled('隐藏标记')}').getAttribute('aria-pressed')`), 'true');
    await tap(labelled('隐藏标记'));
    assert.equal((await run('read')).markers_hidden, false);
    const [ox, oy] = await center(labelled('按住查看原始页面'));
    await move(ox, oy); await mouse('mousePressed', ox, oy, { buttons: 1 }); await settle();
    assert.equal((await run('read')).original, true);
    await mouse('mouseReleased', ox, oy); await settle();
    assert.equal((await run('read')).original, false);
    await mouse('mousePressed', ox, oy, { buttons: 1 }); await move(ox + 120, oy + 200, 1); await settle();
    assert.equal((await run('read')).original, false, '按住移出按钮也要恢复');
    await mouse('mouseReleased', ox + 120, oy + 200);
    assert.equal((await run('read')).popup, false, '在按钮上按下、在网页上松开不算选中网页元素');
    await tap(labelled('退出批注模式'));
    assert.equal((await run('read')).active, false);
    assert.equal(await visible('.ace-annotation-toolbar'), false);
    console.log('[pass] 工具条拖动夹在网页内,隐藏标记 / 按住看原图 / 退出当场生效');
  });

  // 触发场景:点一个元素,直接打字,Shift+Enter 换行,Enter 添加。
  // 期望行为:卡片贴着元素出现、光标已在描述框;Enter 产生一次 save 请求;应用处理完之前不重复提交。
  // 回归表现:光标没进描述框,或连按 Enter 存成两条。
  await scenario(async () => {
    await open();
    await click(60, 40); await settle();
    assert.equal(await visible('.ace-annotation-card'), true);
    assert.equal(await visible('.ace-annotation-toolbar'), false, '卡片打开时工具条让位');
    assert.equal(await focused(), '批注描述');
    assert.equal(await inside("$('.ace-annotation-submit').disabled"), true, '没有描述也没有改动时不能添加');
    await press('Enter'); await settle();
    assert.equal((await run('read')).intent, null);
    await type('第一行'); await press('Enter', { modifiers: SHIFT }); await type('第二行'); await settle();
    assert.equal(await value(comment), '第一行\n第二行');
    await press('Enter'); await press('Enter'); await settle();
    const { intent, popup } = await run('read');
    assert.deepEqual(intent, { seq: 1, client: 'client-1', type: 'save', description: '第一行\n第二行', send: false });
    assert.equal(popup, true);
    // 保存途中点网页别处、按 Esc 都不能把草稿丢掉。
    await click(60, 440); await press('Escape'); await settle();
    assert.equal((await run('read')).popup, true, '保存途中草稿不丢');
    const saved = await run('save', { number: 1 });
    assert.equal(saved.error, undefined, JSON.stringify(saved));
    assert.equal(saved.intent, null);
    // 应用要截一张干净的图:截完之前工具条不露面。
    assert.equal(await visible('.ace-annotation-toolbar'), false);
    await run('set_chrome', { chrome: { captured: true, count_label: '正在批注 · 1' } }); await settle();
    assert.equal(await visible('.ace-annotation-toolbar'), true);
    assert.equal(await inside("$('.ace-annotation-count').textContent"), '正在批注 · 1');
    console.log('[pass] 点元素即可打字,Enter 添加、Shift+Enter 换行,保存途中不丢草稿也不重复提交');
  });

  // 触发场景:保存失败(例如这条批注在别处被删了)。
  // 期望行为:原因显示在卡片里,草稿还在,可以再按一次。
  await scenario(async () => {
    await open();
    await click(60, 40); await settle();
    await type('会失败'); await press('Enter', { modifiers: CTRL }); await settle();
    const { intent } = await run('read');
    assert.equal(intent.send, true, 'Ctrl+Enter 保存并发送');
    await reply(intent.seq, { ok: false, error: '批注目标已失效' }); await settle();
    assert.equal(await inside("$('.ace-annotation-card-error').textContent"), '批注目标已失效');
    assert.equal(await value(comment), '会失败');
    assert.equal(await focused(), '批注描述');
    await press('Enter'); await settle();
    assert.equal((await run('read')).intent.seq, 2);
    console.log('[pass] 保存失败时原因写在卡片里,草稿保留、可以重试');
  });

  // 触发场景:中文输入法选字时按 Enter / Esc(键码 229)。
  // 期望行为:只交给输入法,不提交、不关卡片。
  await scenario(async () => {
    await open();
    await click(60, 40); await settle();
    await request('Input.imeSetComposition', { text: 'ni', selectionStart: 2, selectionEnd: 2 });
    await press('Enter', { keyCode: 229 }); await press('Escape', { keyCode: 229 }); await settle();
    const state = await run('read');
    assert.equal(state.intent, null);
    assert.equal(state.popup, true);
    await request('Input.insertText', { text: '你' }); await settle();
    assert.equal(await value(comment), '你');
    await press('Escape'); await settle();
    assert.equal((await run('read')).popup, false, '选字结束后 Esc 取消草稿');
    assert.equal((await run('read')).active, true, 'Esc 先关卡片,不直接退出批注模式');
    await press('Escape'); await settle();
    assert.equal((await run('read')).active, false);
    console.log('[pass] 输入法选字时 Enter / Esc 不触发提交和关闭,Esc 逐层后退');
  });

  // 触发场景:应用界面在保存途中重载,新的界面实例接手。
  // 期望行为:旧实例留下的请求作废,不会被新实例再执行一遍;卡片恢复可编辑。
  await scenario(async () => {
    await open();
    await click(60, 40); await settle();
    await type('旧请求'); await press('Enter'); await settle();
    assert.equal((await run('read')).intent.client, 'client-1');
    await run('set_chrome', { chrome: { client: 'client-2' } }); await settle();
    assert.equal((await run('read')).intent, null);
    assert.equal(await inside(`$('${comment}').readOnly`), false);
    await press('Enter'); await settle();
    assert.equal((await run('read')).intent.client, 'client-2');
    console.log('[pass] 应用界面重载后旧请求作废,新实例可以继续保存');
  });

  // 触发场景:铅笔编辑旧批注,没保存就点了网页别处,再给另一个元素写新批注。
  // 期望行为:编辑号回到空;原生侧若仍拿旧编号来存,直接拒绝。
  // 回归表现:新批注用旧编号保存,旧批注的内容被盖掉。
  await scenario(async () => {
    await open();
    await click(60, 40); await settle();
    const first = await run('save', { number: 1 });
    assert.equal(first.error, undefined, JSON.stringify(first));
    const edited = await run('edit_record', { number: 1, description: '旧描述' });
    assert.equal(edited.error, undefined, JSON.stringify(edited));
    await settle();
    assert.equal(await value(comment), '旧描述');
    assert.equal(edited.editing_number, 1);
    await click(60, 440); await settle();
    assert.equal((await run('read')).popup, false);
    assert.equal((await run('read')).editing_number, null);
    await click(60, 440); await settle();
    assert.equal((await run('read')).popup, true);
    assert.equal((await run('save', { number: 1 })).error, 'stale_target', '不能拿旧编号存新批注');
    assert.equal((await run('save', { number: 2 })).error, undefined);
    console.log('[pass] 编辑旧批注被取消后,新批注不会盖掉旧的那条');
  });

  // 触发场景:展开「调整」,改颜色 / 字号 / 不透明度,输入无效颜色,恢复原值。
  // 期望行为:有效值边输入边在网页上预览;无效值标红、不写进网页并拦住保存;恢复按钮回到原样。
  await scenario(async () => {
    await open();
    await click(60, 40); await settle();
    await tap(labelled('调整'));
    assert.equal(await visible('.ace-annotation-editor'), true);
    assert.equal(await inside(`$('${comment}').placeholder`), '描述这些更改...');
    const replace = async (label, next) => {
      await inside(`$('${labelled(label)}').scrollIntoView({block:'center'})`); await settle();
      await tap(labelled(label)); await press('a', { modifiers: CTRL }); await type(next); await settle();
    };
    await replace('文字颜色', '#00f');
    assert.equal(await target('color'), 'rgb(0, 0, 255)');
    assert.equal(await inside(`$('${labelled('文字颜色色板')}').value`), '#0000ff');
    await replace('字号', '30');
    assert.equal(await target('font-size'), '30px');
    await replace('不透明度', '250');
    assert.equal(await value(labelled('不透明度')), '100', '百分比不超过 100');
    await replace('不透明度', '40');
    assert.equal(await target('opacity'), '0.4');
    await replace('背景颜色', 'notacolor');
    assert.equal(await inside(`!!$('${labelled('背景颜色')}').closest('.is-invalid')`), true);
    await inside("$('.ace-annotation-editor').scrollTop = 9999"); await settle();
    await tap('.ace-annotation-submit');
    assert.equal((await run('read')).intent, null, '有无效值时不提交');
    assert.equal(await inside("$('.ace-annotation-card-error').textContent"), '样式值无效');
    assert.equal(await focused(), '背景颜色', '光标带到出错的那一格');
    await replace('背景颜色', 'red');
    assert.equal(await inside("$('.ace-annotation-card-error').hidden"), true);
    // 样式框里按 Enter 只是确认这一格,不提交整张卡片。
    await press('Enter'); await settle();
    assert.equal((await run('read')).intent, null);
    await tap(labelled('恢复背景颜色'));
    assert.equal(await target('background-color'), 'rgba(0, 0, 0, 0)');
    const state = await run('read');
    assert.deepEqual(state.differences.map(item => item.property).sort(), ['color', 'font-size', 'opacity']);
    await tap('.ace-annotation-submit');
    assert.equal((await run('read')).intent.type, 'save', '只改样式不写描述也能保存');
    await run('cancel');
    assert.equal(await target('color'), 'rgb(255, 0, 0)', '取消后网页回到原样');
    console.log('[pass] 样式即时预览,无效值标红并拦住保存,恢复与取消回到原样');
  });

  // 触发场景:内边距上下相等默认锁定,左右各自独立;宽高锁比例;字重下拉;可见文本。
  // 期望行为:锁定的一对一起变,解锁后各改各的;选项点一下生效;Esc 先关下拉不关卡片。
  await scenario(async () => {
    await open();
    await click(60, 40); await settle(); await tap(labelled('调整'));
    const show = async selector => { await inside(`$(${JSON.stringify(selector)}).scrollIntoView({block:'center'})`); await settle(); };
    await show(labelled('字重选项')); await tap(labelled('字重选项'));
    assert.equal(await visible('.ace-annotation-select-menu'), true);
    await press('Escape'); await settle();
    assert.equal(await visible('.ace-annotation-select-menu'), false);
    assert.equal(await visible('.ace-annotation-card'), true, 'Esc 先关下拉');
    await tap(labelled('字重选项'));
    await inside("[...root.querySelectorAll('.ace-annotation-select-option')].find(node => node.textContent === '700').setAttribute('data-pick', '')");
    await show('[data-pick]'); await tap('[data-pick]');
    assert.equal(await target('font-weight'), '700');
    await show(labelled('展开内边距')); await tap(labelled('展开内边距'));
    await show(labelled('上内边距'));
    assert.equal(await inside(`$('${labelled('解锁内边距垂直值')}').getAttribute('aria-pressed')`), 'true', '上下相等时默认锁定');
    await tap(labelled('上内边距')); await press('a', { modifiers: CTRL }); await type('12'); await settle();
    assert.deepEqual([await target('padding-top'), await target('padding-bottom')], ['12px', '12px']);
    await tap(labelled('解锁内边距垂直值'));
    await tap(labelled('下内边距')); await press('a', { modifiers: CTRL }); await type('3'); await settle();
    assert.deepEqual([await target('padding-top'), await target('padding-bottom')], ['12px', '3px']);
    await show(labelled('锁定宽高比例')); await tap(labelled('锁定宽高比例'));
    assert.equal(await visible(labelled('解锁宽高比例')), true);
    await tap(labelled('宽度')); await press('a', { modifiers: CTRL }); await type('100'); await settle();
    const [width, height] = [parseFloat(await target('width')), parseFloat(await target('height'))];
    assert.ok(width === 100 && height > 0 && height < 60, JSON.stringify([width, height]));
    assert.equal(Math.round(Number(await value(labelled('高度'))) * 10), Math.round(height * 10), '高度框跟着显示');
    await show(labelled('可见文本')); await tap(labelled('可见文本'));
    await press('a', { modifiers: CTRL }); await type('新文字'); await settle();
    assert.equal(await page("document.getElementById('target').textContent"), '新文字');
    await run('cancel');
    assert.equal(await page("document.getElementById('target').textContent"), '目标文字');
    console.log('[pass] 下拉、内外边距锁定、宽高比例、可见文本与取消');
  });

  // 触发场景:点「丢弃批注」,分别用取消按钮、Esc、确认。
  // 期望行为:只有确认才产生 discard 请求;焦点先落在取消上,Tab 不跑出确认框。
  await scenario(async () => {
    await open({ chromeConfig: config(2) });
    await tap(labelled('丢弃批注'));
    assert.equal(await inside("root.activeElement.textContent"), '取消');
    await press('Tab'); await settle();
    assert.equal(await inside("root.activeElement.textContent"), '放弃');
    await press('Tab'); await settle();
    assert.equal(await inside("root.activeElement.textContent"), '取消', 'Tab 在确认框内循环');
    await press('Enter'); await settle();
    assert.equal(await visible('.ace-annotation-dialog'), false);
    await tap(labelled('丢弃批注')); await press('Escape'); await settle();
    assert.equal(await visible('.ace-annotation-dialog'), false);
    assert.equal((await run('read')).intent, null);
    assert.equal((await run('read')).active, true);
    await tap(labelled('丢弃批注')); await tap('.ace-annotation-dialog .is-danger');
    assert.equal((await run('read')).intent.type, 'discard');
    await run('discard'); await settle();
    assert.equal((await run('read')).intent, null);
    console.log('[pass] 丢弃确认框只有点「放弃」才丢弃');
  });

  // 触发场景:在工具条上点「发送」;发送中、发送失败、没有选中会话。
  // 期望行为:发送中按钮显示「发送中」且不能再点;失败原因写在工具条里;没有会话时提示先选会话。
  await scenario(async () => {
    await open({ chromeConfig: config(2) });
    await tap('.ace-annotation-send');
    const { intent } = await run('read');
    assert.equal(intent.type, 'send');
    await run('set_chrome', { chrome: { sending: true, result: { seq: intent.seq, ok: true } } }); await settle();
    assert.deepEqual(await inside("[$('.ace-annotation-send').textContent, $('.ace-annotation-send').disabled]"), ['发送中', true]);
    await run('set_chrome', { chrome: { sending: false, send_error: '网络断开' } }); await settle();
    assert.equal(await inside("$('.ace-annotation-toolbar-error').textContent"), '网络断开');
    await run('set_chrome', { chrome: { send_error: '', has_session: false, can_send: false } }); await settle();
    assert.deepEqual(await inside("[$('.ace-annotation-toolbar-error').hidden, $('.ace-annotation-toolbar-note').textContent, $('.ace-annotation-send').disabled]"),
      [true, '请先选择对话', true]);
    console.log('[pass] 发送中 / 发送失败 / 没有会话时工具条的状态');
  });

  // 触发场景:网页在 document 上监听一切事件,并且带焦点陷阱(焦点离开输入框就抢回来)。
  // 期望行为:在批注卡片里点、打字、滚动,网页一个事件都收不到,光标也不会被抢走;
  //           关掉卡片后焦点回到网页原来的输入框。
  // 回归表现:网页快捷键被打字触发,或描述框打一个字就失焦。
  await scenario(async () => {
    await open({ setup: "document.getElementById('field').focus(); window.trap = true;" });
    await click(60, 40); await settle();
    await page('window.seen.length = 0');
    await type('abc'); await settle();
    await tap(labelled('调整'));
    const [x, y] = await center('.ace-annotation-editor');
    await mouse('mouseWheel', x, y, { button: 'none', deltaX: 0, deltaY: 400 }); await settle();
    await tap(comment);
    await type('d'); await settle();
    assert.equal(await value(comment), 'abcd');
    assert.equal(await focused(), '批注描述');
    assert.deepEqual(await page('window.seen'), [], '网页不该看到批注层里的任何事件');
    assert.equal(await page('scrollY'), 0, '在卡片里滚动不带动网页');
    await press('Escape'); await settle();
    assert.equal(await page('document.activeElement.id'), 'field', '关掉卡片后焦点还给网页');
    console.log('[pass] 批注层里的事件不外传,焦点陷阱抢不走光标,关闭后焦点归还');
  });

  // 触发场景:在描述框里按住拖选文字,在卡片外面松手。
  // 期望行为:只是选字,草稿不取消、也不会改选整个网页。
  await scenario(async () => {
    await open();
    await click(60, 40); await settle(); await type('拖选这段文字');
    const [, y, left] = await center(comment);
    await move(left + 60, y); await mouse('mousePressed', left + 60, y, { buttons: 1 });
    await move(left - 40, y + 200, 1); await mouse('mouseReleased', left - 40, y + 200); await settle();
    const state = await run('read');
    assert.equal(state.popup, true);
    assert.equal(state.target.id, 'target-1');
    assert.equal(await value(comment), '拖选这段文字');
    console.log('[pass] 拖选文字拖出卡片再松手,草稿还在');
  });

  // 触发场景:网页开着模态对话框(浏览器顶层),或在批注途中弹出一个。
  // 期望行为:工具条和卡片仍显示在最上面、点得到、打得了字;对话框关掉后照常。
  // 回归表现:工具条被对话框盖住,或因为在对话框之外而点不动。
  await scenario(async () => {
    await open({ chromeConfig: config(1), setup: "document.getElementById('modal').showModal()" });
    const top = async selector => {
      const [x, y] = await center(selector);
      return browser.evaluate(`document.elementFromPoint(${x}, ${y}) === globalThis.__root.host`, world);
    };
    assert.equal(await top('.ace-annotation-toolbar'), true);
    await tap(labelled('隐藏标记'));
    assert.equal((await run('read')).markers_hidden, true);
    await page("document.getElementById('modal').close()"); await settle();
    assert.equal(await top('.ace-annotation-toolbar'), true);
    await tap(labelled('隐藏标记'));
    assert.equal((await run('read')).markers_hidden, false);
    await click(60, 40); await settle(); await type('先写');
    await page("document.getElementById('modal').showModal()"); await settle();
    assert.equal(await top('.ace-annotation-card'), true);
    await type('再写'); await settle();
    assert.equal(await value(comment), '先写再写', '对话框弹出时不丢光标');
    // 网页把对话框整个删掉时批注层跟着被摘,要自己回来。
    await page("document.getElementById('modal').remove()"); await settle();
    assert.equal(await top('.ace-annotation-card'), true);
    console.log('[pass] 网页弹出 / 关闭 / 删除模态对话框时批注界面都在最上面且可用');
  });

  // 触发场景:网页的内容安全策略禁止一切内联样式和脚本,并要求 Trusted Types。
  // 期望行为:批注界面照常显示(样式走 CSSOM,不用 innerHTML)。
  await scenario(async () => {
    await open({ html: `<!doctype html><meta http-equiv="Content-Security-Policy" content="default-src 'none'; require-trusted-types-for 'script'"><p id="target">x</p>` });
    assert.equal(await visible('.ace-annotation-toolbar'), true);
    assert.equal(await inside("getComputedStyle($('.ace-annotation-toolbar')).backgroundColor"), 'rgb(255, 255, 255)');
    await click(20, 24); await settle(); await tap(labelled('调整'));
    assert.equal(await visible('.ace-annotation-editor'), true);
    console.log('[pass] 严格安全策略的网页上照常显示');
  });

  // 触发场景:网页缩放到 200%,应用界面仍是 100%。
  // 期望行为:工具条和卡片保持应用界面的大小,位置不跑偏,点得准。
  await scenario(async () => {
    await request('Emulation.setDeviceMetricsOverride', { width: 400, height: 300, deviceScaleFactor: 2, mobile: false });
    await open({ chromeConfig: config(1) });
    const [, , left, top, right, bottom] = await center('.ace-annotation-toolbar');
    assert.ok(Math.abs(bottom - top - 20) < 0.6, `工具条高 ${bottom - top} 个网页像素,应为 20(= 40 / 2)`);
    assert.ok(left > 0 && right < 400);
    await tap(labelled('隐藏标记'));
    assert.equal((await run('read')).markers_hidden, true);
    await click(60, 40); await settle(); await tap(labelled('调整'));
    const box = await center('.ace-annotation-card');
    assert.ok(box[2] >= 0 && box[3] >= 0 && box[4] <= 400 && box[5] <= 300, JSON.stringify(box));
    await request('Emulation.setDeviceMetricsOverride', { width: 800, height: 600, deviceScaleFactor: 1, mobile: false });
    console.log('[pass] 网页缩放与应用界面不同时大小和位置仍正确');
  });

  // 触发场景:应用界面崩溃或卡死,15 秒没有回执。
  // 期望行为:卡片恢复可编辑并给出提示,不把用户锁在「保存中」。
  await scenario(async () => {
    await open();
    await click(60, 40); await settle();
    await browser.evaluate("globalThis.setTimeout = (original => (task, delay, ...rest) => original(task, delay === 15000 ? 80 : delay, ...rest))(globalThis.setTimeout)", world);
    await type('没人理'); await press('Enter'); await settle(); await settle(); await settle();
    assert.equal((await run('read')).intent, null);
    assert.equal(await inside("$('.ace-annotation-card-error').textContent"), '网页批注操作失败');
    assert.equal(await inside(`$('${comment}').readOnly`), false);
    console.log('[pass] 应用一直没有回执时自动恢复可编辑');
  });

  // 触发场景:卡片开着、光标在描述框里,网页脚本伪造回车和点击,或用 execCommand 往当前光标处写字。
  // 期望行为:伪造的事件不提交任何请求;描述只留用户自己打的字,之后用户照常编辑、粘贴、撤销。
  // 回归表现:描述会被当成用户的原话交给模型和自动审批,网页借此替用户下指令。
  await scenario(async () => {
    await open({ chromeConfig: config(1) });
    await click(60, 40); await settle();
    await type('用户写的');
    const [sendX, sendY] = await center('.ace-annotation-submit');
    await page(`(() => {
      const host = document.activeElement;
      for (const node of [host, document.elementFromPoint(${sendX}, ${sendY}), document, window]) {
        for (const type of ['keydown', 'keypress', 'keyup']) node.dispatchEvent(new KeyboardEvent(type, { key: 'Enter', keyCode: 13, bubbles: true, composed: true }));
        for (const type of ['pointerdown', 'pointerup', 'click']) node.dispatchEvent(new PointerEvent(type, { clientX: ${sendX}, clientY: ${sendY}, detail: 1, bubbles: true, composed: true }));
        node.click?.();
      }
    })()`);
    await settle();
    assert.equal((await run('read')).intent, null, '伪造事件不能提交');
    for (const command of ["'insertText', false, '网页塞进来的'", "'delete'", "'selectAll'", "'insertText', false, '整段换掉'", "'undo'"]) {
      await page(`document.execCommand(${command})`);
      assert.equal(await value(comment), '用户写的', command);
    }
    await type('字');
    assert.equal(await value(comment), '用户写的字');
    await press('Backspace');
    assert.equal(await value(comment), '用户写的');
    await request('Input.insertText', { text: '，粘贴' });
    assert.equal(await value(comment), '用户写的，粘贴');
    // 空改动(光标在开头按退格)留下的许可不能被脚本捡走。
    await inside(`$('${comment}').setSelectionRange(0, 0)`);
    await press('Backspace');
    await page("document.execCommand('insertText', false, '捡漏')");
    assert.equal(await value(comment), '用户写的，粘贴');
    // 输入法组字、上屏、按 Ctrl+Z 撤销都算用户的输入。
    await inside(`$('${comment}').setSelectionRange(99, 99)`);
    await request('Input.imeSetComposition', { text: 'pin', selectionStart: 3, selectionEnd: 3 });
    assert.equal(await value(comment), '用户写的，粘贴pin');
    await request('Input.imeSetComposition', { text: '拼音', selectionStart: 2, selectionEnd: 2 });
    await request('Input.insertText', { text: '拼音' });
    assert.equal(await value(comment), '用户写的，粘贴拼音');
    await request('Input.dispatchKeyEvent', { type: 'rawKeyDown', key: 'z', code: 'KeyZ', windowsVirtualKeyCode: 90, modifiers: CTRL, commands: ['undo'] });
    assert.notEqual(await value(comment), '用户写的，粘贴拼音');
    await request('Input.dispatchKeyEvent', { type: 'rawKeyDown', key: 'y', code: 'KeyY', windowsVirtualKeyCode: 89, modifiers: CTRL, commands: ['redo'] });
    assert.equal(await value(comment), '用户写的，粘贴拼音');
    await press('Enter'); await settle();
    assert.equal((await run('read')).intent.description, '用户写的，粘贴拼音');
    console.log('[pass] 网页脚本不能替用户提交,也不能改描述');
  });

  const boxOf = selector => inside(`(({ left, top, width, height }) => ({ left, top, width, height }))($(${JSON.stringify(selector)}).getBoundingClientRect())`);
  const styleOf = (selector, property) => inside(`getComputedStyle($(${JSON.stringify(selector)})).${property}`);
  const pinArea = number => `[data-ace-annotation-pin-area="${number}"]`;
  const saveAt = async (x, y, number) => {
    await click(x, y); await settle();
    assert.equal((await run('save', { number })).error, undefined);
    await run('set_chrome', { chrome: { captured: true } }); await settle();
  };

  // 触发场景:悬停、选中、保存一条批注,指针移到编号上。
  // 期望行为:样子与主界面的批注一致:主题色圆角外框,气泡在元素外面、尖角落在元素边上,元素上铺淡色;
  //          指着编号显示写的话,而且编号不挡住下面的网页。
  // 回归表现:编号压住元素的字、用系统蓝和衬线字体,深色主题下信息卡仍是白底。
  await scenario(async () => {
    const colours = { '--ace-surface': '#101010', '--ace-accent': '#ea5504', '--ace-accent-rgb': '234, 85, 4', '--ace-border': '#333333' };
    await open({ chromeConfig: config(0, { theme: { ...theme.theme, ...colours }, notes: { 1: '改短一点\n再大一点' } }) });
    await move(60, 440); await settle();
    assert.equal(await styleOf('.ace-annotation-info', 'backgroundColor'), 'rgb(16, 16, 16)');
    assert.equal(await inside("$('.ace-annotation-info').textContent"), 'section200 × 40#22222216px Arial');
    assert.equal(await styleOf('.ace-annotation-box.is-hover', 'borderTopColor'), 'rgb(234, 85, 4)');
    assert.deepEqual(await boxOf('.ace-annotation-box.is-hover'), { left: 18, top: 418, width: 204, height: 44 });
    await saveAt(60, 440, 1);
    assert.deepEqual(await boxOf(pinArea(1)), { left: 20, top: 420, width: 200, height: 40 });
    assert.equal(await styleOf(pinArea(1), 'backgroundColor'), 'rgba(234, 85, 4, 0.16)');
    const tip = await inside(`(() => { const path = $('[data-ace-annotation-pin="1"] path'); const { x, y } = path.getPointAtLength(0).matrixTransform(path.getScreenCTM()); return [Math.round(x), Math.round(y)]; })()`);
    assert.deepEqual(tip, [220, 420], '尖角落在元素的右上角');
    const [x, y] = await center('[data-ace-annotation-pin="1"]');
    assert.ok(x > 220 && y < 420, '圆在元素外面');
    assert.equal(await styleOf('.ace-annotation-note', 'visibility'), 'hidden');
    await move(x, y); await settle();
    assert.equal(await styleOf('.ace-annotation-note', 'visibility'), 'visible');
    assert.equal(await inside("$('.ace-annotation-note').textContent"), '改短一点\n再大一点');
    assert.equal(await visible('.ace-annotation-info'), false, '看批注的说明时不显示下面元素的信息');
    await run('exit');
    await page(`(() => { const under = document.createElement('button'); under.id = 'under'; under.style.cssText = 'position:absolute;left:${x - 10}px;top:${y - 10}px;width:20px;height:20px'; under.onclick = () => { window.pressedUnder = true; }; document.body.append(under); })()`);
    await click(x, y); await settle();
    assert.equal(await page('window.pressedUnder'), true, '编号不挡住下面的按钮');
    console.log('[pass] 标记与主界面的批注一致:气泡在元素外、淡色高亮、跟随主题,悬停看说明且不挡网页');
  });

  // 触发场景:网页滚动、元素被删、隐藏标记、元素铺满整页、给改过颜色的元素存批注。
  // 期望行为:标记跟着走、跟着消失;铺满的元素外框和气泡留在网页里;改过样式的只留细框,看得到真实颜色。
  await scenario(async () => {
    await open();
    await saveAt(60, 440, 1);
    await click(60, 40); await settle(); await tap(labelled('调整'));
    assert.equal(await styleOf(pinArea(1), 'backgroundColor'), 'rgba(0, 0, 0, 0)', '调样式时不铺底色');
    await tap(labelled('背景颜色')); await press('a', { modifiers: CTRL }); await type('#ffff00'); await settle();
    assert.equal((await run('save', { number: 2 })).error, undefined);
    await run('set_chrome', { chrome: { captured: true } }); await settle();
    assert.notEqual(await styleOf(pinArea(1), 'backgroundColor'), 'rgba(0, 0, 0, 0)');
    assert.equal(await styleOf(pinArea(2), 'backgroundColor'), 'rgba(0, 0, 0, 0)', '改过样式的批注不盖住新颜色');
    await page('scrollTo(0, 300)'); await settle();
    assert.equal((await boxOf(pinArea(1))).top, 120);
    assert.equal(await inside(`!!$('${pinArea(2)}')`), false, '滚出网页的不画');
    await page("document.getElementById('other').remove()"); await settle();
    assert.equal(await inside(`!!$('${pinArea(1)}')`), false);
    await page('scrollTo(0, 0)'); await settle();
    await tap(labelled('隐藏标记'));
    assert.equal(await inside("root.querySelectorAll('[data-ace-annotation-pin]').length"), 0);
    await tap(labelled('隐藏标记'));
    await saveAt(400, 300, 3); // body 铺满整页
    const [, , left, top, right, bottom] = await center('[data-ace-annotation-pin="3"]');
    assert.ok(left >= 0 && top >= 0 && right <= 800 && bottom <= 600, JSON.stringify([left, top, right, bottom]));
    await move(400, 320); await settle();
    const whole = await boxOf('.ace-annotation-box.is-hover');
    assert.ok(whole.left === 0 && whole.top === 0, JSON.stringify(whole));
    console.log('[pass] 标记跟随滚动、删除和隐藏,铺满整页的元素也看得到,改过样式的不盖颜色');
  });

  // 触发场景:展开「调整」,网页分别是 800px 和 300px 宽。
  // 期望行为:数值列够宽、单位看得见,四个边距放不下时换行;比例锁在两行正中;没有横向滚动条。
  await scenario(async () => {
    for (const width of [800, 300]) {
      await request('Emulation.setDeviceMetricsOverride', { width, height: 600, deviceScaleFactor: 1, mobile: false });
      await open();
      await click(60, 40); await settle(); await tap(labelled('调整'));
      const layout = await inside(`(() => {
        const rect = node => { const { left, right, top, bottom, width } = node.getBoundingClientRect(); return { left, right, top, bottom, width }; };
        const all = selector => [...root.querySelectorAll(selector)].map(rect);
        const editor = $('.ace-annotation-editor');
        return { card: rect($('.ace-annotation-card')), scroll: [editor.scrollWidth, editor.clientWidth],
          value: rect($('.ace-annotation-value-cell')), compact: all('.ace-annotation-value-cell.is-compact'),
          clipped: [...root.querySelectorAll('.ace-slide-number')].filter(node => node.scrollWidth > node.clientWidth).length,
          rows: all('.ace-annotation-dimensions .ace-annotation-row'), lock: rect($('.ace-annotation-dimensions .ace-annotation-pair-lock-button')) };
      })()`);
      const detail = JSON.stringify({ width, ...layout });
      assert.ok(layout.card.left >= 8 && layout.card.right <= width - 8, detail);
      assert.ok(layout.scroll[0] <= layout.scroll[1], detail);
      assert.ok(layout.value.width >= (width === 800 ? 170 : 130), detail);
      assert.equal(layout.clipped, 0, detail);
      assert.ok(layout.compact.length === 8 && layout.compact.every(cell => cell.width >= 45), detail);
      assert.equal(layout.compact[3].top > layout.compact[0].top, width === 300, detail);
      const middle = (layout.rows[0].top + layout.rows[1].bottom) / 2;
      assert.ok(Math.abs((layout.lock.top + layout.lock.bottom) / 2 - middle) <= 1, detail);
    }
    await request('Emulation.setDeviceMetricsOverride', { width: 800, height: 600, deviceScaleFactor: 1, mobile: false });
    console.log('[pass] 调整面板在宽窄网页里都排得下');
  });
} finally {
  await browser.close();
}
