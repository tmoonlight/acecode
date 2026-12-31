// 本文件覆盖「菜单 / 对话框关掉后,输入框的光标停在第一格、打字反着出来」的修复
// (用户反馈:打「你好」,光标一直不动,变成「好你」)。
//
// 根因:权限菜单、模型菜单、设置窗口在布局副作用的清理里把焦点还给输入框,React 那时正在改
// DOM、自己的事件系统关着,onFocus 不触发。Slate 以为自己没有焦点,就不再把光标写回页面。
// 修复:在 React 提交结束后的微任务里核对一次,漏了就补发 focusin;浏览器把光标放到最开头的,
// 再还原到原来的位置。
//
// 场景:
//   1. 回归:焦点回来了、Slate 没收到 → 补发一次 focusin,然后还原光标
//   2. Slate 正常收到 → 不重复通知,只还原光标
//   3. 用户用鼠标点进来 → 不还原,光标以点击的位置为准;之后的焦点恢复不受这次点击影响
//   4. 焦点马上又去了别处 → 不通知、不还原,只把浏览器留在开头的光标挪走;输入框已卸载 → 什么都不做
//   5. 焦点落在输入框里面的按钮(附件标签的叉)→ 不处理
//   6. 按键 / 输入法开始前的兜底核对:没有焦点或 Slate 已知道时不发事件
import assert from 'node:assert/strict';
import { bindComposerFocusReturn, syncComposerFocus } from './composerFocusReturn.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

// 假 DOM:微任务和定时器都排队,由用例决定何时执行,模拟「React 提交结束之后」。
function fixture({ slateFocused = false } = {}) {
  const listeners = new Map();
  const microtasks = [];
  const timers = new Map();
  const state = { slateFocused, notified: 0, restored: 0, movedTo: null };
  const selection = { isCollapsed: true, anchorNode: null, collapse: (node) => { state.movedTo = node; } };
  class FocusEvent { constructor(type, options) { this.type = type; Object.assign(this, options); } }
  const documentRef = { activeElement: null, getSelection: () => selection, defaultView: {
    FocusEvent,
    queueMicrotask: (task) => microtasks.push(task),
    setTimeout: (task) => { const id = timers.size + 1; timers.set(id, task); return id; },
    clearTimeout: (id) => timers.delete(id),
  } };
  const editable = {
    isConnected: true,
    ownerDocument: documentRef,
    contains: (node) => node === 'draft',
    addEventListener: (type, listener) => listeners.set(type, listener),
    removeEventListener: (type) => listeners.delete(type),
    dispatchEvent(event) {
      assert.deepEqual([event.type, event.bubbles], ['focusin', true], 'React 在根节点上监听冒泡的 focusin');
      state.notified += 1;
      state.slateFocused = true;
      listeners.get(event.type)?.({ type: event.type, target: editable });
    },
  };
  const isFocused = () => state.slateFocused;
  const dispose = bindComposerFocusReturn({ editable, isFocused, restoreCaret: () => { state.restored += 1; } });
  return {
    state, editable, documentRef, selection, dispose, isFocused, listeners,
    focus(target = editable) {
      documentRef.activeElement = target;
      listeners.get('focusin')?.({ type: 'focusin', target });
    },
    press: () => listeners.get('mousedown')({ type: 'mousedown' }),
    flushMicrotasks() { while (microtasks.length) microtasks.shift()(); },
    flushTimers() { const due = [...timers.values()]; timers.clear(); due.forEach((task) => task()); },
  };
}

// 场景 1(回归):选完权限,菜单在 React 提交里把焦点还给输入框,Slate 没收到。
// 期望:提交结束后补发一次 focusin 并还原光标;提交还没结束时不能动。
// 修复前:没有任何补救,接着打的字全部插在开头。
run('a focus React missed is reported once the commit has finished', () => {
  const test = fixture();
  test.focus();
  assert.equal(test.state.notified, 0, 'React 的事件系统还关着,这时补发同样会丢');
  test.flushMicrotasks();
  assert.equal(test.state.notified, 1);
  assert.equal(test.state.slateFocused, true);
  assert.ok(test.state.restored >= 1);
});

// 场景 2:平时的聚焦,Slate 已经知道。期望:不补发(父组件的 onFocus 不会跑两遍),只还原光标。
run('a focus Slate already knows about is not reported again', () => {
  const test = fixture({ slateFocused: true });
  test.focus();
  test.flushMicrotasks();
  assert.equal(test.state.notified, 0);
  assert.equal(test.state.restored, 1);
});

// 场景 3:点进草稿中间。期望:光标留在点击处。随后(定时器跑过)菜单归还焦点,照常还原。
run('clicking into the input keeps the caret at the clicked position', () => {
  const test = fixture({ slateFocused: true });
  test.press();
  test.focus();
  test.flushMicrotasks();
  assert.equal(test.state.restored, 0);
  test.flushTimers();
  test.focus();
  test.flushMicrotasks();
  assert.equal(test.state.restored, 1, '鼠标没有松开事件也不能一直挡着后面的还原');
});

// 场景 4:从全局搜索里选一条设置,搜索关掉时焦点先回输入框,同一次提交里设置窗口又拿走。
// 期望:不补发、不还原(还原会把焦点抢回来);浏览器放在草稿开头的光标要挪到设置窗口上。
// 回归:Slate 把那个光标当成用户移动的,关掉设置后接着打字,字插到草稿最前面。
// 选区已经在别处或是选中了一段文字时不动它。输入框卸载后也不动。
run('a focus that has already moved on leaves no stray caret behind', () => {
  const pass = (anchorNode, isCollapsed = true) => {
    const moved = fixture();
    Object.assign(moved.selection, { anchorNode, isCollapsed });
    moved.focus();
    moved.documentRef.activeElement = 'settings';
    moved.flushMicrotasks();
    assert.deepEqual([moved.state.notified, moved.state.restored], [0, 0]);
    return moved.state.movedTo;
  };
  assert.equal(pass('draft'), 'settings');
  assert.equal(pass('elsewhere'), null);
  assert.equal(pass('draft', false), null);

  const removed = fixture();
  removed.focus();
  removed.dispose();
  removed.flushMicrotasks();
  assert.deepEqual([removed.state.notified, removed.state.restored], [0, 0]);
  assert.equal(removed.listeners.size, 0, '卸载后不留监听');
});

// 场景 5:Tab 到附件标签上的「移除附件」按钮。期望:不当成输入框获得焦点。
run('focus on a control inside the input is ignored', () => {
  const test = fixture();
  test.focus({ tagName: 'BUTTON' });
  test.flushMicrotasks();
  assert.deepEqual([test.state.notified, test.state.restored], [0, 0]);
});

// 场景 6:RichComposer 在按键和输入法开始前直接调用的核对。
run('the check before typing only reports a real mismatch', () => {
  const test = fixture();
  assert.equal(syncComposerFocus(test.editable, test.isFocused), false, '焦点不在输入框');
  test.documentRef.activeElement = test.editable;
  assert.equal(syncComposerFocus(test.editable, test.isFocused), true);
  assert.equal(syncComposerFocus(test.editable, test.isFocused), false, '已经知道,不再通知');
  test.state.slateFocused = false;
  test.editable.isConnected = false;
  assert.equal(syncComposerFocus(test.editable, test.isFocused), false, '已卸载');
  assert.equal(syncComposerFocus(null, test.isFocused), false);
});
