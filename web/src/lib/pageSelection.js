// 清掉页面上选中的文字。选区就是输入框自己的光标时不清:换会话、发送消息时都会走到这里,
// 那时拼音可能还没选字,Slate 找不到选区会抛错,整个页面变成报错页。
export function clearPageSelection(view = globalThis.window) {
  const selection = view?.getSelection?.();
  const node = selection?.anchorNode;
  const element = node?.nodeType === 1 ? node : node?.parentElement;
  if (element?.closest?.('[data-ace-rich-composer]')) return;
  selection?.removeAllRanges?.();
}
