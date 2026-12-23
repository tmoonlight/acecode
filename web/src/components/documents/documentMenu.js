// 选中 Word 文字或单元格后,右键菜单里的操作。
export const documentSelectionMenu = (annotate) => [
  { id: 'document_annotate', label: '添加批注', group: 'document-selection', onSelect: annotate },
];
