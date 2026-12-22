// 文件自带批注在界面上的写法:位置、时间、存不了的原因。
import { formatDateTime } from '../format.js';
import { cellName } from './sheetAddress.js';

export const MAX_COMMENT_CHARS = 4000;

// 批注的时间。结尾有 Z 的是世界时间,没有的照写的算(comments.hpp),两种 Date 都认得。
export function commentTime(date, now = new Date()) {
  const time = new Date(date);
  if (!date || Number.isNaN(time.getTime())) return '';
  return formatDateTime(time, {
    ...(time.getFullYear() === now.getFullYear() ? {} : { year: 'numeric' }), month: 'numeric', day: 'numeric', hour: '2-digit', minute: '2-digit',
  });
}

// 修改指令里指明是哪条批注:Word 按编号,Excel 按格子。
export function commentTarget(comment) {
  const at = comment.place.lastIndexOf('!');
  return comment.id === comment.place && at > 0 ? { sheet: comment.place.slice(0, at), cell: comment.place.slice(at + 1) } : { comment: comment.id };
}

export const sheetCommentDraft = (sheet, { sri, sci }) => ({ edit: { action: 'add_comment', sheet: sheet.name, cell: cellName(sri, sci) } });

export const replyDraft = (comment) => ({ edit: { action: 'reply_comment', ...commentTarget(comment) } });
export const noteDraft = (comment) => ({ edit: { action: 'set_note', ...commentTarget(comment) }, text: comment.messages[0].text });

// 单元格存不了的原因(sheet_edit.cpp 里的英文说明)。
const cellProblems = () => [
  [/there is no sheet/, '公式里的工作表不存在'],
  [/refers to its own cell/, '公式引用了自己所在的单元格'],
  [/links to other workbooks/, '引用其他工作簿的公式请在 Excel 里输入'],
  [/fills several cells/, '结果占好几格的公式请在 Excel 里输入'],
  [/array formula/, '这里属于数组公式，请在 Excel 里修改'],
  [/pivot table/, '这里属于数据透视表，请在 Excel 里修改'],
  [/totals row/, '这里是表格的汇总行，请在 Excel 里修改'],
  [/merged cells/, '这一格在合并区域里，请改左上角那一格'],
  [/is already used by another column/, '表格里已经有同名的列'],
  [/refer to by name/, '有公式用到这个列名，请在 Excel 里修改'],
  [/column heading/, '表格的标题不能是空的'],
  [/at most 32767/, '一格最多 32767 个字'],
  [/too many cells|too large|do not fit/, '一次修改的单元格太多'],
  [/formula|there is no table|has no column|argument/, '公式有误'],
];

// 段落存不了的原因(word_edit.cpp、word_text.cpp、document_check.cpp 里的英文说明)。
const wordProblems = () => [
  [/Restrict Editing/, '这个文件限制了编辑，请先在 Word 里停止保护'],
  [/tracked changes|revision/, '这一段有修订，请先在 Word 里接受或拒绝'],
  [/ends a section/, '这一段后面是分节符，请在 Word 里修改'],
  [/is the last one in its table cell|nothing else follows/, '这里至少要留一段'],
  [/Word generates|fills in automatically|end of a field|content control or field/, '这一段有 Word 自动填写或锁定的内容'],
];

export function editProblemMessage({ code, detail = '' }) {
  if (code === 'changed') return '文件在别处改过，确认位置后再保存一次';
  if (code === 'lost') return '原来选中的内容已经变了，请重新选择';
  if (code === 'gone') return '这条批注已经不在文件里';
  if (code === 'superseded') return '同一处之后又被改过，无法撤销';
  for (const [reason, message] of wordProblems()) if (reason.test(detail)) return message;
  if (detail.includes('is protected') || detail.includes('is locked because')) return '工作表受保护，请先在 Excel 里取消保护';
  for (const [reason, message] of cellProblems()) if (reason.test(detail)) return message;
  if (/was not found in|appears more than once/.test(detail)) return '在文件里找不到选中的文字，请换一处选择';
  return '保存失败';
}
