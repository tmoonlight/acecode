// 菜单、对话框、设置窗口在 useLayoutEffect 的清理里把焦点还给输入框,那一刻 React 正在改 DOM,
// 自己的事件系统是关着的:浏览器的焦点已经回来,onFocus 却没有触发。Slate 于是一直以为自己
// 没有焦点,不再把光标写回页面,后面的字全落在停住的光标处(「你好」打成「好你」)。
// 浏览器还会把重新获得焦点的 contenteditable 的光标放到最开头,已有草稿时字会插到草稿前面。

function ownsFocus(editable) {
  return !!editable?.isConnected && editable.ownerDocument?.activeElement === editable;
}

// 焦点在输入框里、Slate 却不知道时补发一次 focusin,Slate 和父组件的 onFocus 都照常处理。
export function syncComposerFocus(editable, isFocused) {
  if (!ownsFocus(editable) || isFocused()) return false;
  const { FocusEvent } = editable.ownerDocument.defaultView;
  editable.dispatchEvent(new FocusEvent('focusin', { bubbles: true }));
  return true;
}

export function bindComposerFocusReturn({ editable, isFocused, restoreCaret }) {
  const view = editable.ownerDocument.defaultView;
  let disposed = false;
  let pressTimer = 0;
  // 点进输入框时光标以点击的位置为准。焦点在 mousedown 的默认动作里到来,早于任何定时器。
  const onMouseDown = () => {
    view.clearTimeout(pressTimer);
    pressTimer = view.setTimeout(() => { pressTimer = 0; }, 0);
  };
  const onFocusIn = (event) => {
    if (event.target !== editable) return;
    const pressed = pressTimer !== 0;
    // 微任务在这次 React 提交结束之后才执行。
    view.queueMicrotask(() => {
      if (disposed) return;
      syncComposerFocus(editable, isFocused);
      if (!pressed && ownsFocus(editable)) restoreCaret();
    });
  };
  editable.addEventListener('mousedown', onMouseDown, true);
  editable.addEventListener('focusin', onFocusIn);
  return () => {
    disposed = true;
    view.clearTimeout(pressTimer);
    editable.removeEventListener('mousedown', onMouseDown, true);
    editable.removeEventListener('focusin', onFocusIn);
  };
}
