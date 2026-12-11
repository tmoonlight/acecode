// 编辑最后一条用户消息并重发(POST /api/sessions/:id/messages/edit):这条消息连同它
// 之后的内容移出对话,再以新内容开一个回合。这里只有判定与整形,界面在
// components/MessageEditor.jsx,状态在 lib/useMessageEdit.js。

import { inputRouteForPayload } from './builtinCommandRouting.js';
import {
  composerContentAttachments,
  composerContentFromMessage,
  composerContentFromText,
  composerContentSignature,
  composerContentText,
} from './composerContent.js';
import { withComposerImageAttachments } from './composerImagePresentation.js';
import { normalizeComposerPayload } from './composerSubmission.js';
import { attachmentsFromContentParts, contextsFromContentParts } from './messageAttachments.js';
import { userMessageTextPreview } from './userMessagePreview.js';

function messageText(item) {
  const displayText = item?.metadata?.display_text;
  return typeof displayText === 'string' && displayText ? displayText : String(item?.content || '');
}

// 一条用户消息还原成可编辑的草稿;还原不出原样的消息返回 null(不给编辑入口),
// 不能让用户改一个字就丢掉附带的内容。
export function editableMessageDraft(item) {
  if (item?.kind !== 'msg' || item.role !== 'user' || item.streaming || item.queued) return null;
  const metadata = item.metadata && typeof item.metadata === 'object' ? item.metadata : {};
  // 工具代发的消息不是用户写的。
  if (metadata.source_tool || metadata.hidden_goal_context || metadata.optimistic_queued_input) return null;
  const attachments = attachmentsFromContentParts(item.contentParts);
  const contexts = contextsFromContentParts(item.contentParts);
  // 选区落盘时只留截断过的定位文字,原文只在展开给模型的正文里;网页批注的正文由发送时的
  // 截图与批注组装而成。两种都没法原样重发。
  if (contexts.some((context) => context.type === 'selection' || context.type === 'page_annotations')) return null;
  const stored = composerContentFromMessage(item);
  // 没有 composer_content 的旧消息只剩显示文本,会话引用的标记已经还原不出来。
  if (!stored && Array.isArray(metadata.session_references) && metadata.session_references.length > 0) return null;
  // 排成编辑器合并内容时的次序(图片、正文、粘贴块),改了又改回去才算没有变化。
  const source = stored || composerContentFromText(messageText(item), attachments);
  const content = withComposerImageAttachments(source, source);
  // 超长正文在气泡里都只渲染预览,整段放进编辑器会卡死页面。
  if (userMessageTextPreview(composerContentText(content)).truncated) return null;
  const draft = { content, attachments, contexts };
  // /init 这类内置命令不经过消息接口。
  return inputRouteForPayload(messageEditPayload(draft, content)).kind === 'message' ? draft : null;
}

// 可以编辑的那条消息的 id;没有返回 ''。只看最后一条用户消息,而且会话要空闲。
// items 用完整的转录(折叠、窗口化、乐观消息之前)。
export function lastEditableMessageId({
  sessionId = '', items = [], loadState = 'idle', busy = false,
  status = 'idle', streamingId = null, abortPending = false, disabled = false,
} = {}) {
  if (!sessionId || loadState !== 'loaded' || disabled || busy || abortPending
      || status === 'running' || streamingId != null) return '';
  const item = lastUserItem(items);
  return editableMessageDraft(item) ? String(item.messageId || '').trim() : '';
}

export function lastUserItem(items) {
  const list = Array.isArray(items) ? items : [];
  for (let index = list.length - 1; index >= 0; index -= 1) {
    if (list[index]?.kind === 'msg' && list[index].role === 'user') return list[index];
  }
  return null;
}

// 这一轮改动过、可以还原的文件数。
export function restorableFileCount(item) {
  const files = item?.turnNetDiff?.files;
  return Array.isArray(files) ? files.length : 0;
}

// 内容没变,或者什么都不剩时不能保存。
export function messageEditCanSave(draft, content) {
  if (!draft || composerContentSignature(content) === composerContentSignature(draft.content)) return false;
  return !!composerContentText(content).trim()
    || (content?.parts || []).some((part) => part.type === 'attachment' || part.type === 'pasted_text');
}

export function messageEditPayload(draft, content) {
  return normalizeComposerPayload(
    composerContentText(content),
    composerContentAttachments(content, draft.attachments),
    draft.contexts,
    null,
    content,
  );
}

// 失败提示。对话在这些情况下都没有改动,编辑框保留用户改的内容。
export function messageEditErrorText(error) {
  const detail = String(error?.body?.message || error?.message || '');
  if (error?.code === 'MESSAGE_NOT_LATEST') return '这条消息已不是最后一条，无法编辑';
  if (error?.code === 'SESSION_BUSY') return '会话正在处理其它内容，请稍后再保存';
  if (error?.code === 'FILES_NOT_RESTORED') return '文件没有全部还原，对话未改动:' + detail;
  return '编辑失败:' + detail;
}
