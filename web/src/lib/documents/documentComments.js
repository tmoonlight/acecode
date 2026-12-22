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

export function editProblemMessage({ code, detail = '' }) {
  if (code === 'changed') return '文件在别处改过，确认位置后再保存一次';
  if (code === 'lost') return '原来选中的内容已经变了，请重新选择';
  if (code === 'gone') return '这条批注已经不在文件里';
  if (code === 'superseded') return '同一处之后又被改过，无法撤销';
  if (code === 'busy') return '文件正被其他程序占用，请关闭后再试';
  if (detail.includes('is protected')) return '工作表受保护，请先在 Excel 里取消保护';
  if (/was not found in|appears more than once/.test(detail)) return '在文件里找不到选中的文字，请换一处选择';
  return '保存失败';
}
