// 共享会话页里「向此会话提问」的两块:底部的提问框,和记录下方的问答。
//
// 提问在分享者的机器上回答,独立于对方的会话记录(不写进去、不占用对方的回合),
// 所以问答画在记录之后、带一行「我的提问」与正文分开。这里只发纯文本问题:
// 没有附件、@ 引用、斜杠命令、模型与权限选择 —— 那些都作用于本机会话,对端用不上。

import { useEffect, useState } from 'react';
import { COMPOSER_ACTION_BUTTON_CLASS, COMPOSER_ACTION_ICON_SIZE } from '../lib/composerActionAppearance.js';
import { VsIcon } from './Icon.jsx';
import { Message } from './Message.jsx';

export function GuestQuestionComposer({ disabled, asking, restored, onAsk, onStop }) {
  const [draft, setDraft] = useState('');
  // 没发出去的问题(断线、对方拒绝)退回输入框;已经在打的新内容优先。
  useEffect(() => {
    if (restored?.text) setDraft((current) => current || restored.text);
  }, [restored?.sequence, restored?.text]);
  const submit = () => {
    if (disabled || asking || !draft.trim()) return;
    if (onAsk(draft)) setDraft('');
  };
  return (
    <form
      className="ace-inputbar-layer px-2.5"
      data-guest-question="true"
      onSubmit={(event) => { event.preventDefault(); submit(); }}
    >
      <div className="ace-composer-card relative flex items-end gap-2 rounded-xl bg-surface px-3 py-2 transition">
        <textarea
          aria-label="向此会话提问"
          placeholder="向此会话提问"
          value={draft}
          rows={2}
          maxLength={16000}
          disabled={disabled}
          onChange={(event) => setDraft(event.target.value)}
          onKeyDown={(event) => {
            if (event.key !== 'Enter' || event.shiftKey || event.nativeEvent.isComposing || event.keyCode === 229) return;
            event.preventDefault();
            submit();
          }}
          className="min-w-0 flex-1 resize-none bg-transparent py-1 text-[13px] leading-[1.5] text-fg outline-none placeholder:text-fg-mute disabled:opacity-60"
        />
        {asking ? (
          <button type="button" className={COMPOSER_ACTION_BUTTON_CLASS} onClick={onStop} title="停止" aria-label="停止">
            <VsIcon name="stopFilled" size={COMPOSER_ACTION_ICON_SIZE} mono={false} className="ace-icon-on-accent" />
          </button>
        ) : (
          <button
            type="submit"
            className={`${COMPOSER_ACTION_BUTTON_CLASS} disabled:cursor-default`}
            disabled={disabled || !draft.trim()}
            title="提问"
            aria-label="提问"
          >
            <VsIcon name="send" size={COMPOSER_ACTION_ICON_SIZE} mono={false} className="ace-icon-on-accent" />
          </button>
        )}
      </div>
    </form>
  );
}

export function GuestDiscussion({ discussion = [], activeQuestion = '', answer = '', asking = false }) {
  if (discussion.length === 0 && !activeQuestion) return null;
  return (
    <div className="flex flex-col gap-3 border-t border-border pt-3" data-guest-discussion="true">
      <div className="text-[12px] text-fg-mute">我的提问</div>
      {discussion.map((turn, index) => (
        <div key={`guest-turn-${index}`} className="ace-chat-row flex flex-col gap-3">
          <Message role="user" content={turn.question} showFooter={false} />
          <Message role="assistant" content={turn.answer} showFooter={false} />
        </div>
      ))}
      {activeQuestion && (
        <div className="ace-chat-row flex flex-col gap-3">
          <Message role="user" content={activeQuestion} showFooter={false} />
          {answer && <Message role="assistant" content={answer} streaming={asking} showFooter={false} />}
        </div>
      )}
    </div>
  );
}
