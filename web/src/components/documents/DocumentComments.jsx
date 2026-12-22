// 文件自带的批注:预览右侧的列表,正文里的标记,以及新建、回复、解决、删除。没有批注也没在写时不出现。
import { useEffect, useLayoutEffect, useRef, useState } from 'react';
import { isDismissShortcut } from '../../lib/shortcutBindings.js';
import {
  MAX_COMMENT_CHARS, commentTarget, commentTime, editProblemMessage, noteDraft, replyDraft,
} from '../../lib/documents/documentComments.js';
import { NEW_COMMENT } from '../../lib/documents/documentStore.js';
import { VsIcon } from '../Icon.jsx';

function CommentForm({ store, id, label, lost = false }) {
  const draft = store.drafts.get(id);
  const fieldRef = useRef(null);
  useEffect(() => { fieldRef.current?.focus(); }, [draft.focus]);
  const problem = lost ? { code: 'gone' } : draft.problem;
  const blocked = lost || draft.lost || store.saving || !draft.text.trim();
  return (
    <div className="ace-document-comment-form" onClick={(event) => event.stopPropagation()}>
      <textarea ref={fieldRef} rows={3} value={draft.text} maxLength={MAX_COMMENT_CHARS} readOnly={store.saving}
        placeholder={`${label}...`} aria-label={label} aria-invalid={problem ? 'true' : 'false'}
        onChange={(event) => store.typeDraft(id, event.target.value)}
        onKeyDown={(event) => {
          if (isDismissShortcut(event)) {
            event.preventDefault();
            event.stopPropagation();
            store.dropDraft(id);
          } else if (event.key === 'Enter' && !event.shiftKey && !event.nativeEvent.isComposing) {
            event.preventDefault();
            if (!blocked) void store.submitDraft(id);
          }
        }} />
      <div className="ace-selection-annotation-footer">
        {problem && <span className="is-error" role="alert">{editProblemMessage(problem)}</span>}
        <div className="ace-selection-annotation-actions">
          <button type="button" onClick={() => store.dropDraft(id)}>取消</button>
          <button type="button" className="is-primary" disabled={blocked} onClick={() => { void store.submitDraft(id); }}>保存</button>
        </div>
      </div>
    </div>
  );
}

function Byline({ message, children }) {
  return (
    <div className="ace-document-comment-by">
      <span className="ace-document-comment-author">{message.author}</span>
      <time dateTime={message.date}>{commentTime(message.date)}</time>
      {children}
    </div>
  );
}

function CommentCard({ store, comment, place, active, editable, onSelect, run }) {
  const rootRef = useRef(null);
  useEffect(() => { if (active) rootRef.current.scrollIntoView({ block: 'nearest' }); }, [active]);
  const writing = store.drafts.has(comment.id);
  const target = commentTarget(comment);
  const [first, ...replies] = comment.messages;
  const action = (name, label, onClick) => (
    <button type="button" title={label} aria-label={label} disabled={store.saving}
      onClick={(event) => { event.stopPropagation(); onClick(); }}>
      <VsIcon name={name} size={14} />
    </button>
  );
  return (
    <article ref={rootRef} className="ace-document-comment" tabIndex={0} data-document-comment={comment.id}
      data-active={active ? 'true' : undefined} data-resolved={comment.resolved ? 'true' : undefined}
      onClick={() => onSelect(comment)}
      onKeyDown={(event) => { if (event.key === 'Enter' && event.target === event.currentTarget) onSelect(comment); }}>
      {place && <div className="ace-document-comment-place">{place}</div>}
      <Byline message={first}>
        {comment.resolved && <span className="ace-document-comment-state">已解决</span>}
        {editable && (
          <span className="ace-document-comment-actions">
            {!comment.note && action('Comment', '回复', () => { onSelect(comment); store.startDraft(comment.id, replyDraft(comment)); })}
            {comment.note && action('edit', '修改', () => { onSelect(comment); store.startDraft(comment.id, noteDraft(comment)); })}
            {!comment.note && action(comment.resolved ? 'refresh' : 'check', comment.resolved ? '重新打开' : '标为已解决',
              () => run(() => store.edit([{ action: 'resolve_comment', ...target, resolved: !comment.resolved }])))}
            {action('delete', '删除', () => run(() => store.edit([{ action: 'delete_comment', ...target }])))}
          </span>
        )}
      </Byline>
      {!(writing && comment.note) && <p>{first.text}</p>}
      {replies.map((reply, index) => (
        <div key={index} className="ace-document-comment-reply"><Byline message={reply} /><p>{reply.text}</p></div>
      ))}
      {writing && <CommentForm store={store} id={comment.id} label={comment.note ? '修改' : '回复'} />}
    </article>
  );
}

export function DocumentComments({ store, editable, activeId, placeOf, onSelect, run }) {
  const listRef = useRef(null);
  const draft = store.drafts.get(NEW_COMMENT);
  const starting = draft?.focus;
  useLayoutEffect(() => { if (starting) listRef.current?.scrollTo(0, 0); }, [starting]);
  // 正在回复的那条在别处被删了:写了的字还给用户看着。
  const orphans = [...store.drafts.keys()].filter((key) => key !== NEW_COMMENT && !store.comments.some((comment) => comment.id === key));
  if (store.commentsHidden || (!store.comments.length && !store.drafts.size)) return null;
  return (
    <aside ref={listRef} className="ace-document-comments" aria-label="批注">
      {draft && (
        <div className="ace-document-comment" data-active="true" data-document-comment-new>
          {draft.edit.cell && <div className="ace-document-comment-place">{placeOf({ place: `${draft.edit.sheet}!${draft.edit.cell}` })}</div>}
          <CommentForm store={store} id={NEW_COMMENT} label="批注" />
        </div>
      )}
      {orphans.map((key) => <div key={key} className="ace-document-comment"><CommentForm store={store} id={key} label="回复" lost /></div>)}
      {store.comments.map((comment) => (
        <CommentCard key={comment.id} store={store} comment={comment} place={placeOf(comment)} active={comment.id === activeId}
          editable={editable} onSelect={onSelect} run={run} />
      ))}
    </aside>
  );
}

// 正文里的标记。locate(comment) 给出它在 frameRef 里的位置;layout 变了就重算。
export function DocumentCommentMarks({ comments, activeId, frameRef, locate, layout, corner = false }) {
  const [marks, setMarks] = useState([]);
  useLayoutEffect(() => {
    const height = frameRef.current?.clientHeight ?? 0;
    const next = comments.flatMap((comment) => {
      const areas = locate(comment).filter((area) => area.top < height && area.top + area.height > 0);
      return areas.length ? [{ comment, areas }] : [];
    });
    setMarks((current) => (current.length || next.length ? next : current));
  }, [comments, frameRef, layout, locate]);
  if (!marks.length) return null;
  return (
    <div className="ace-document-comment-marks" aria-hidden="true">
      {marks.map(({ comment, areas }) => areas.map((area, index) => (
        <i key={`${comment.id}-${index}`} className={corner ? 'ace-document-comment-corner' : 'ace-document-comment-area'}
          data-comment-mark={comment.id} data-active={comment.id === activeId ? 'true' : undefined}
          data-resolved={comment.resolved ? 'true' : undefined}
          style={corner ? { left: area.left + area.width, top: area.top } : area} />
      )))}
    </div>
  );
}
