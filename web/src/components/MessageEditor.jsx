// 用户消息的就地编辑:气泡换成同样大小的编辑框,下面是说明图标、取消、保存。
// 图片仍由气泡上方的缩略图条显示;路径 / 技能 / 会话引用和内联附件在编辑器里保持标签。
// 编辑状态经 MessageEditContext 传进来,只有主对话区提供,只读的对话视图没有编辑入口。

import { createContext, useContext, useEffect, useMemo, useRef, useState } from 'react';
import { useTranslation } from 'react-i18next';
import { composerContentAttachments, composerContentText, isPasteBlockPart } from '../lib/composerContent.js';
import { composerContentWithoutImages, withComposerImageAttachments } from '../lib/composerImagePresentation.js';
import { messageEditCanSave } from '../lib/messageEdit.js';
import {
  editorAttachmentResources,
  pasteBlockTextSource,
  pasteBlocksOf,
  pastedTextTitle,
} from '../lib/pastedText.js';
import { isDismissShortcut } from '../lib/shortcutBindings.js';
import { AttachmentTextLoaderContext } from './AttachmentTextLoaderContext.jsx';
import { VsIcon } from './Icon.jsx';
import { Modal } from './Modal.jsx';
import { PastedTextCard } from './PastedTextCard.jsx';
import { PastedTextDialog } from './PastedTextDialog.jsx';
import { RichComposer } from './RichComposer.jsx';
import { useSlashCommands } from './SlashCommandsContext.jsx';

export const MessageEditContext = createContext(null);

export function MessageEditor({ draft, saving = false, available = true, onSave, onCancel }) {
  useTranslation();
  const { commands } = useSlashCommands();
  const composerRef = useRef(null);
  const rootRef = useRef(null);
  const [content, setContent] = useState(draft.content);
  const editorContent = useMemo(() => composerContentWithoutImages(content), [content]);
  const editorAttachments = useMemo(
    () => editorAttachmentResources(draft.attachments, draft.content),
    [draft],
  );
  const loadAttachmentText = useContext(AttachmentTextLoaderContext);
  const [openPaste, setOpenPaste] = useState(null);
  const pasteCards = useMemo(() => {
    const resources = composerContentAttachments(content, draft.attachments);
    return pasteBlocksOf(content).map(({ id, kind, part }) => {
      if (kind === 'inline') return { id, title: pastedTextTitle(part.text), source: { text: part.text } };
      const resource = resources.find((item) => (part.id && item.id === part.id) || item.local_id === part.key) || null;
      return {
        id,
        title: part.paste?.title || part.name,
        sizeBytes: resource?.size_bytes,
        source: pasteBlockTextSource({ part, resource }),
      };
    });
  }, [content, draft]);
  const canSave = available && !saving && messageEditCanSave(draft, content);

  useEffect(() => {
    composerRef.current?.focus();
    rootRef.current?.scrollIntoView?.({ block: 'nearest' });
  }, []);

  const save = () => { if (canSave) onSave(content); };
  const removePaste = (position) => {
    setContent((current) => {
      let seen = -1;
      return {
        ...current,
        parts: current.parts.filter((part) => {
          if (!isPasteBlockPart(part)) return true;
          seen += 1;
          return seen !== position;
        }),
      };
    });
    composerRef.current?.focus();
  };

  return (
    <div
      ref={rootRef}
      className="flex min-w-0 max-w-full flex-col items-end gap-1.5"
      data-message-editor="true"
      data-ace-focus-return="message-edit"
    >
      <div className="ace-user-message-editor ace-chat-message-content min-w-0 max-w-full px-3.5 py-2 text-fg text-[13px] leading-[1.5]">
        {pasteCards.length > 0 ? (
          <div className="mb-1.5 flex flex-wrap gap-1.5">
            {pasteCards.map((card, index) => (
              <PastedTextCard
                key={card.id}
                title={card.title}
                sizeBytes={card.sizeBytes}
                removable={!saving}
                onOpen={() => setOpenPaste(card)}
                onRemove={() => removePaste(index)}
              />
            ))}
          </div>
        ) : null}
        <RichComposer
          ref={composerRef}
          aria-label="编辑消息"
          value={composerContentText(content)}
          composerContent={editorContent}
          commands={commands}
          attachments={editorAttachments}
          disabled={saving}
          onChange={(next, nextContent) => setContent((current) => (
            withComposerImageAttachments(nextContent, current)
          ))}
          onKeyDown={(event) => {
            if (!isDismissShortcut(event)) return false;
            event.preventDefault();
            event.stopPropagation();
            onCancel();
            return true;
          }}
          onSubmit={save}
          className="ace-rich-composer-input relative w-full bg-transparent border-0 outline-none font-sans text-fg whitespace-pre-wrap break-words"
          style={{ maxHeight: '50vh', overflowY: 'auto' }}
        />
      </div>
      <div className="flex items-center gap-1.5">
        <span
          role="img"
          aria-label="保存后作为最新一条消息发送，并从这里重新开始"
          title="保存后作为最新一条消息发送，并从这里重新开始"
          className="flex h-7 w-7 items-center justify-center text-fg-mute"
        >
          <VsIcon name="info" size={15} />
        </span>
        <button
          type="button"
          disabled={saving}
          onClick={onCancel}
          className="h-7 px-2.5 text-[12.5px] rounded-lg text-fg hover:bg-surface-hi transition-colors disabled:opacity-60"
        >
          取消
        </button>
        <button
          type="button"
          disabled={!canSave}
          aria-busy={saving ? 'true' : undefined}
          onClick={save}
          className="h-7 px-3 text-[12.5px] rounded-lg bg-accent text-white hover:opacity-90 transition-opacity disabled:cursor-not-allowed disabled:opacity-50"
        >
          保存
        </button>
      </div>
      {openPaste ? (
        <PastedTextDialog
          title={openPaste.title}
          source={openPaste.source}
          loader={loadAttachmentText}
          readOnly
          onClose={() => setOpenPaste(null)}
        />
      ) : null}
    </div>
  );
}

// 保存前的确认。这一轮改过文件时,勾选框用来决定要不要一起还原;没改过时是「不再显示」。
export function MessageEditDialog({ fileCount = 0, saving = false, onCancel, onConfirm }) {
  useTranslation();
  const [checked, setChecked] = useState(false);
  const hasFiles = fileCount > 0;
  return (
    <Modal onClose={onCancel} width={440} dismissOnBackdrop={!saving} dismissOnEscape={!saving} labelledBy="message-edit-dialog-title">
      <div className="p-4" data-message-edit-dialog="true">
        <div id="message-edit-dialog-title" className="text-[14px] font-semibold mb-2">回退并发送这次修改？</div>
        <div className="text-[12.5px] text-fg-mute leading-relaxed mb-4">
          修改后的内容会替换原消息，它之后的内容都会移出对话。此操作无法撤销。
          {hasFiles && checked ? <span className="block">还原会丢弃这些文件此后的全部改动，包括你自己的修改。</span> : null}
        </div>
        <div className="flex flex-wrap items-center justify-between gap-x-4 gap-y-3">
          <label className="inline-flex cursor-pointer items-center gap-2 text-[12.5px] text-fg-2">
            <input
              type="checkbox"
              checked={checked}
              disabled={saving}
              onChange={(event) => setChecked(event.target.checked)}
              className="h-3.5 w-3.5 shrink-0 accent-accent disabled:opacity-60"
            />
            {hasFiles ? <span>{`同时还原这轮改动的 ${fileCount} 个文件`}</span> : <span>不再显示</span>}
          </label>
          <div className="ml-auto flex gap-2">
            <button
              type="button"
              disabled={saving}
              onClick={onCancel}
              className="px-3 py-1.5 text-[12.5px] rounded-lg border border-border hover:bg-surface-hi transition-colors disabled:opacity-60"
            >
              取消
            </button>
            <button
              type="button"
              data-ace-dialog-primary="true"
              disabled={saving}
              onClick={() => onConfirm({ dontShowAgain: !hasFiles && checked, restoreFiles: hasFiles && checked })}
              className="px-3 py-1.5 text-[12.5px] rounded-lg bg-accent text-white hover:opacity-90 transition-opacity disabled:cursor-wait disabled:opacity-60"
            >
              {saving ? '正在回退…' : '回退并发送'}
            </button>
          </div>
        </div>
      </div>
    </Modal>
  );
}
