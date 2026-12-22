// 选中 Word 文字或单元格后,右键菜单里的操作。顺序与选中后弹出的操作条相同。
// 写成函数:文案按当前界面语言取,常量会停在模块加载那一刻的语言。
export const requestLabel = () => '向 AI 提要求';

// onComment 不给时没有「批注」(只读、选中的地方没有编号)。
export function documentSelectionMenu(run, { sessionId = '', onComment = null } = {}) {
  const item = (id, label, action) => ({ id: `document_${id}`, label, group: 'document-selection', onSelect: () => run(action) });
  return [
    item('quote', '引用到聊天', 'quote'),
    item('request', requestLabel(), 'annotation'),
    ...(onComment ? [{ ...item('comment', '批注'), onSelect: onComment }] : []),
    ...(sessionId ? [item('side', '发到侧边对话', 'side')] : []),
  ];
}
