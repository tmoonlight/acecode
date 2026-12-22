// 选中 Word 文字或单元格后,右键菜单里的操作。与别的预览一样只有「引用」和「批注」两种。
export function documentSelectionMenu(run) {
  const item = (id, label, action) => ({ id: `document_${id}`, label, group: 'document-selection', onSelect: () => run(action) });
  return [item('quote', '引用', 'quote'), item('annotate', '批注', 'annotation')];
}
