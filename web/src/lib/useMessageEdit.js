// 「编辑并重发」的状态:哪条消息可编辑、哪条正在编辑、确认框、提交。
// ChatView 调用它,把返回的 context 给对话区,把 dialog 交给 MessageEditDialog。

import { useMemo, useState } from 'react';
import { toast } from '../components/Toast.jsx';
import { inputRouteForPayload } from './builtinCommandRouting.js';
import {
  editableMessageDraft,
  lastEditableMessageId,
  lastUserItem,
  messageEditErrorText,
  messageEditPayload,
  restorableFileCount,
} from './messageEdit.js';
import { useStableCallback } from './useStableCallback.js';

export function useMessageEdit({
  api,
  sessionId,
  getState,          // () => 转录 store 的最新状态
  items,
  loadState,
  busy,
  status,
  streamingId,
  abortPending,
  disabled = false,
  confirm = true,    // 保存前确认(「不再显示」关掉)
  onConfirmChange,
  onSent,            // 已受理:(payload) => void
  onClosed,          // 退出编辑,焦点还给输入框
  decoratePayload = (sessionId, payload) => payload, // 发出前补充请求体(详情面板快照)
}) {
  const [editing, setEditing] = useState(null);   // { sessionId, messageId, draft }
  const [pending, setPending] = useState(null);   // 确认框:{ payload, fileCount }
  const [saving, setSaving] = useState(false);
  // 切换会话后上一个会话的编辑不再显示,也不再响应它的回执。
  const active = editing?.sessionId === sessionId ? editing : null;

  const editableId = useMemo(() => lastEditableMessageId({
    sessionId, items, loadState, busy, status, streamingId, abortPending, disabled,
  }), [sessionId, items, loadState, busy, status, streamingId, abortPending, disabled]);

  const start = useStableCallback((messageId) => {
    if (saving || !messageId || messageId !== editableId) return;
    const draft = editableMessageDraft(lastUserItem(items));
    if (draft) setEditing({ sessionId, messageId, draft });
  });

  const cancel = useStableCallback(() => {
    if (saving) return;
    setEditing(null);
    setPending(null);
    onClosed?.();
  });

  const submit = useStableCallback((payload, restoreFiles) => {
    if (!active || saving) return;
    const request = active;
    setSaving(true);
    api.editLastUserMessage(request.sessionId, decoratePayload(request.sessionId, {
      ...payload,
      expected_user_message_id: request.messageId,
      ...(restoreFiles ? { restore_files: true } : {}),
    })).then(() => {
      setEditing((current) => (current === request ? null : current));
      setPending(null);
      onSent?.(payload);
    }).catch((error) => {
      setPending(null);
      toast({ kind: 'err', text: messageEditErrorText(error) });
    }).finally(() => setSaving(false));
  });

  const save = useStableCallback((content) => {
    if (!active || saving) return;
    const latest = getState();
    if (lastEditableMessageId({ ...latest, sessionId, disabled }) !== active.messageId) {
      toast({ kind: 'err', text: messageEditErrorText({ code: latest.busy ? 'SESSION_BUSY' : 'MESSAGE_NOT_LATEST' }) });
      return;
    }
    const payload = messageEditPayload(active.draft, content);
    if (inputRouteForPayload(payload).kind !== 'message') {
      toast({ kind: 'err', text: '命令不能通过编辑消息发送，请在输入框里输入' });
      return;
    }
    // 这一轮改过文件时要选还原与否,即使关掉了确认也得问。
    const fileCount = restorableFileCount(lastUserItem(latest.items));
    if (confirm || fileCount > 0) setPending({ payload, fileCount });
    else submit(payload, false);
  });

  const editingId = active?.messageId || '';
  const draft = active?.draft || null;
  const context = useMemo(() => ({
    editableId, editingId, draft, saving, start, cancel, save,
  }), [editableId, editingId, draft, saving, start, cancel, save]);

  return {
    context,
    dialog: active && pending ? {
      fileCount: pending.fileCount,
      saving,
      onCancel: () => { if (!saving) setPending(null); },
      onConfirm: ({ dontShowAgain, restoreFiles }) => {
        if (dontShowAgain) onConfirmChange?.(false);
        submit(pending.payload, restoreFiles);
      },
    } : null,
  };
}
