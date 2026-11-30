import assert from 'node:assert/strict';
import { busySendAction, getInputBarActionState, normalizeBusySendMode } from './inputBarState.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('idle 输入使用发送模式', () => {
  const state = getInputBarActionState({ value: 'hello', busy: false });
  assert.equal(state.mode, 'send');
  assert.equal(state.submitLabel, '发送');
  assert.equal(state.submitTitle, '发送 (Enter)');
  assert.equal(state.helperText, 'Enter 发送 · Shift+Enter 换行 · 上下键切换历史消息');
  assert.equal(state.canSubmit, true);
  assert.equal(state.canAbort, false);
});

// 场景:模型正在回复时输入框有内容。
// 期望:按钮 / Enter 是插话发送(mode=steer,插进当前回合,模型下一步读到),
// 排到回合结束改用 Ctrl+Enter;停止仍可用。
// 回归:曾经回复中 Enter 一律排队,要等回合结束才发出去。
run('busy 输入使用插话模式并保留中断能力', () => {
  const state = getInputBarActionState({ value: 'next step', busy: true });
  assert.equal(state.mode, 'steer');
  assert.equal(state.submitLabel, '发送');
  assert.equal(state.submitTitle, '发送 (Enter)');
  assert.equal(state.helperText, 'Enter 发送 · Ctrl+Enter 排到回合结束 · Shift+Enter 换行');
  assert.equal(state.canSubmit, true);
  assert.equal(state.canAbort, true);
});

// 场景:侧边对话(没有插话)的回答还在生成,输入框里写了下一句。
// 期望:按钮是排队(mode=queue、文案「排队」),附件草稿同样排队;空草稿仍是停止,
// 空闲时仍是发送。主输入框不传 canSteer,行为不变。
// 回归:回复中按钮沿用插话模式,显示「发送」、响发送音,实际却排到回答结束才发。
run('不能插话时回复中的提交显示排队', () => {
  const state = getInputBarActionState({ value: 'next step', busy: true, canSteer: false });
  assert.equal(state.mode, 'queue');
  assert.equal(state.submitLabel, '排队');
  assert.equal(state.submitTitle, '排队下一条 (Enter)');
  assert.equal(state.helperText, 'Enter 排队 · Shift+Enter 换行 · 上下键切换历史消息');
  assert.equal(state.canSubmit, true);
  assert.equal(state.canAbort, true);
  assert.equal(getInputBarActionState({ value: '', busy: true, hasExtras: true, canSteer: false }).mode, 'queue');
  assert.equal(getInputBarActionState({ value: '', busy: true, canSteer: false }).mode, 'stop');
  assert.equal(getInputBarActionState({ value: 'hello', canSteer: false }).mode, 'send');
  assert.equal(getInputBarActionState({ value: '', queuePaused: true, canSteer: false }).mode, 'resume');
});

run('busy 空草稿显示停止,空回车不提交', () => {
  for (const value of ['', '   ', '\n\t', '\u3000']) {
    const state = getInputBarActionState({ value, busy: true });
    assert.equal(state.mode, 'stop');
    assert.equal(state.submitLabel, '停止');
    assert.equal(state.submitTitle, '停止当前任务');
    assert.equal(state.canSubmit, false);
    assert.equal(state.canAbort, true);
  }
});

run('busy 附件或上下文草稿显示发送,移除后回到停止', () => {
  const queued = getInputBarActionState({ value: '', busy: true, hasExtras: true });
  assert.equal(queued.mode, 'steer');
  assert.equal(queued.canSubmit, true);
  assert.equal(getInputBarActionState({ value: '', busy: true, hasExtras: false }).mode, 'stop');
});

run('busy 停止模式不被 disabled 或 submitting 变成发送动作', () => {
  for (const blocker of [{ disabled: true }, { submitting: true }]) {
    const state = getInputBarActionState({ value: '', busy: true, ...blocker });
    assert.equal(state.mode, 'stop');
    assert.equal(state.canSubmit, false);
    assert.equal(state.canAbort, true);
  }
});

run('仅空闲且末尾用户消息可重试时允许空输入发送', () => {
  assert.equal(getInputBarActionState({ value: '  ' }).canSubmit, false);
  assert.equal(getInputBarActionState({ value: '  ', canRetryLastUserMessage: true }).canSubmit, true);
  for (const blocker of [{ busy: true }, { disabled: true }, { submitting: true }]) {
    assert.equal(getInputBarActionState({ value: '', canRetryLastUserMessage: true, ...blocker }).canSubmit, false);
  }
  assert.equal(getInputBarActionState({ value: 'next', busy: true, canRetryLastUserMessage: true }).mode, 'steer');
});

run('附件可在空文本时提交', () => {
  const state = getInputBarActionState({ value: '   ', hasExtras: true });
  assert.equal(state.canSubmit, true);
  assert.equal(state.hasExtras, true);
});

run('待发批注可在空文本时提交,不被停止或继续语义覆盖', () => {
  const idle = getInputBarActionState({ value: '', hasPendingAnnotations: true });
  assert.equal(idle.mode, 'send');
  assert.equal(idle.canSubmit, true);

  const busy = getInputBarActionState({ value: '', busy: true, hasPendingAnnotations: true });
  assert.equal(busy.mode, 'steer', '回复中发送批注仍是插话/排队,不是停止');
  assert.equal(busy.canSubmit, true);

  const paused = getInputBarActionState({ value: '', queuePaused: true, hasPendingAnnotations: true });
  assert.equal(paused.mode, 'send', '有待发批注时按钮发送批注,不是继续队列');
  assert.equal(paused.canSubmit, true);

  assert.equal(getInputBarActionState({
    value: '', hasPendingAnnotations: true, disabled: true,
  }).canSubmit, false);
  assert.equal(getInputBarActionState({
    value: '', hasPendingAnnotations: true, submitting: true,
  }).canSubmit, false);
});

run('blocking disabled 状态禁止发送和排队', () => {
  assert.equal(getInputBarActionState({ value: 'hello', busy: false, disabled: true }).canSubmit, false);
  assert.equal(getInputBarActionState({ value: 'hello', busy: true, disabled: true }).canSubmit, false);
});

// 回归:发送请求在途时曾把整个编辑区一起禁用(ChatView 的
// disabled={!!questionForView || composerSubmitting} 一路传到 Slate 的
// readOnly),表现为「输入框突然打不了字、光标进不去,切一下会话又好了」。
// submitting 从此只压提交动作,不参与 disabled。
run('submitting 只压住提交动作,不构成 disabled', () => {
  const state = getInputBarActionState({ value: 'hello', submitting: true });
  assert.equal(state.canSubmit, false, '在途提交期间不允许再发一次');
  assert.equal(state.submitting, true);
  assert.equal(state.mode, 'send', '提交中不改变发送/排队语义');
  assert.equal(state.hasText, true, '文本仍被视为可编辑内容');
});

run('submitting 结束后立即恢复可提交', () => {
  const state = getInputBarActionState({ value: 'hello', submitting: false });
  assert.equal(state.canSubmit, true);
  assert.equal(state.submitting, false);
});

run('busy 插话模式同样受 submitting 约束', () => {
  const state = getInputBarActionState({ value: 'next', busy: true, submitting: true });
  assert.equal(state.mode, 'steer');
  assert.equal(state.canSubmit, false, '入队请求在途时不重复入队');
  assert.equal(state.canAbort, true, '停止按钮永远不被提交状态挡住');
});

// ---- 队列暂停(用户中断回合)下的「继续」模式 ----------------------------
// 触发场景:用户点停止后队列暂停(queuePaused=true),会话 idle,输入框为空。
// 期望行为:发送按钮变成「继续」(mode=resume),可点击;标题 / 帮助文案跟着换,
// 与卡片栈横幅的「继续」同义。中断后末尾用户消息往往同时可重试,但用户此刻
// 看到的是「队列已暂停」横幅,按钮语义必须压过重试。
run('队列暂停 + 空输入 → 发送按钮变「继续」,压过重试', () => {
  const state = getInputBarActionState({ value: '', queuePaused: true, canRetryLastUserMessage: true });
  assert.equal(state.mode, 'resume');
  assert.equal(state.canSubmit, true, '空输入也允许点击,因为这一下是继续而不是发送');
  assert.equal(state.submitLabel, '继续');
  assert.equal(state.submitTitle, '继续发送排队的消息 (Enter)');
  assert.equal(state.helperText, 'Enter 继续发送排队的消息 · Shift+Enter 换行 · 上下键切换历史消息');
  assert.equal(state.canAbort, false);
  assert.equal(getInputBarActionState({ value: '   ', queuePaused: true }).mode, 'resume', '纯空白同样视为空输入');
});

// 触发场景:队列暂停但用户已经在输入框里打了字 / 挂了附件 / 回合又在跑 / 编辑区被禁用。
// 期望行为:有内容就回到普通发送(新消息先走,ChatView 提交时顺带解除暂停);
// busy 时是排队模式;disabled / submitting 仍然压住按钮。
run('队列暂停时只有空输入才是「继续」,其它情况沿用原语义', () => {
  assert.equal(getInputBarActionState({ value: 'hello', queuePaused: true }).mode, 'send');
  assert.equal(getInputBarActionState({ value: 'hello', queuePaused: true }).submitLabel, '发送');
  assert.equal(getInputBarActionState({ value: '', hasExtras: true, queuePaused: true }).mode, 'send', '附件是可发送内容');
  assert.equal(getInputBarActionState({ value: '', busy: true, queuePaused: true }).mode, 'stop', '回合运行中空草稿仍然是停止');
  assert.equal(getInputBarActionState({ value: '', queuePaused: true, disabled: true }).canSubmit, false);
  assert.equal(getInputBarActionState({ value: '', queuePaused: true, submitting: true }).canSubmit, false);
  assert.equal(getInputBarActionState({ value: '', queuePaused: false }).mode, 'send', '未暂停时空输入仍是普通发送(不可点)');
  assert.equal(getInputBarActionState({ value: '', queuePaused: false }).canSubmit, false);
});

// 场景:设置 > 常规 > 输入框「后续消息处理方式」。默认(steer)回复中 Enter / 发送按钮插话、
// Ctrl+Enter 排到回合结束;选排队(queue)后两者对调:Enter 排到回合结束、Ctrl+Enter 插话。
// 期望:busySendAction 把(按键来源, 设置)解析成 steer / queue;不认识的设置值按默认 steer,
// 保证旧配置和旧 daemon 下行为与加设置之前一致;提示文案跟着对调。
run('回复中的发送按设置在插话与排队之间对调,Ctrl+Enter 总是另一种', () => {
  assert.equal(normalizeBusySendMode(undefined), 'steer');
  assert.equal(normalizeBusySendMode('later'), 'steer');
  assert.equal(normalizeBusySendMode('queue'), 'queue');
  assert.equal(busySendAction('send', 'steer'), 'steer');
  assert.equal(busySendAction('queue', 'steer'), 'queue');
  assert.equal(busySendAction('send', 'queue'), 'queue');
  assert.equal(busySendAction('queue', 'queue'), 'steer');
  assert.equal(busySendAction('send', undefined), 'steer');
  assert.equal(busySendAction('queue', 'bogus'), 'queue');

  const queued = getInputBarActionState({ value: 'next step', busy: true, busySendMode: 'queue' });
  assert.equal(queued.mode, 'steer');
  assert.equal(queued.helperText, 'Enter 排到回合结束 · Ctrl+Enter 插话 · Shift+Enter 换行');
  const idle = getInputBarActionState({ value: 'next step', busy: false, busySendMode: 'queue' });
  assert.equal(idle.helperText, 'Enter 发送 · Shift+Enter 换行 · 上下键切换历史消息');
});
