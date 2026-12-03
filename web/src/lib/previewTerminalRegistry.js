// 右侧详情面板「终端」页签的实例登记:终端 id → 实例(xterm + 连接 + 承载元素)。
//
// 详情面板在隐藏、切页签、切会话时都会卸载页签内容,终端实例不能跟着销毁
// (屏幕内容与正在运行的程序都在里面),所以存在组件之外;页签再次显示时把
// 承载元素接回去。只有关掉页签才销毁。
//
// 本模块不引用 xterm:实例由按需加载的 PreviewTerminal 创建后登记进来,
// ChatView 关页签时直接调 disposePreviewTerminal,不会把 xterm 拉进主包。

const terminals = new Map();

export function previewTerminal(ptyId) {
  return terminals.get(ptyId) || null;
}

export function registerPreviewTerminal(ptyId, terminal) {
  if (ptyId && terminal) terminals.set(ptyId, terminal);
}

// 页签已关:销毁实例并摘掉承载元素。实例还没创建过(页签从未显示)时返回 false。
export function disposePreviewTerminal(ptyId) {
  const terminal = terminals.get(ptyId);
  if (!terminal) return false;
  terminals.delete(ptyId);
  try { terminal.dispose(); } catch { /* 销毁失败不影响关页签 */ }
  terminal.host?.remove?.();
  return true;
}
