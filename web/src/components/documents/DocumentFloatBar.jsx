// 选中文字或几个单元格之后,旁边的浮动条。与幻灯片的是同一套(slides/SlideFloat.jsx)。
import { useRef } from 'react';
import { askDocumentAi } from '../../lib/documents/documentAi.js';
import { SlideButton } from '../slides/SlideControls.jsx';
import { FloatAsk, FloatFill, FloatTextFormat, useFloatPlace } from '../slides/SlideFloat.jsx';
import { toast } from '../Toast.jsx';

// anchor 是选中内容在 frameRef 里的 { center, top, bottom }。request() 给出要交给模型的内容(documentAi.js)。
// send(action) 是引用('quote')和批注('annotation')。onFill 不给时没有底色。
export function DocumentFloatBar({ store, sessionId, anchor, frameRef, look, justify, asking, onAskingChange, request, onFormat, onFill, send }) {
  const barRef = useRef(null);
  const style = useFloatPlace(barRef, anchor, frameRef);
  const busy = !!store.ai;
  const ask = (text) => {
    const selected = request();
    onAskingChange(false);
    if (selected) askDocumentAi(store, selected, text, sessionId).catch((error) => toast({ kind: 'err', text: error.message }));
  };
  if (asking) return <FloatAsk barRef={barRef} style={style} busy={busy} onSubmit={ask} onClose={() => onAskingChange(false)} />;
  return (
    <div ref={barRef} className="ace-slide-float" style={style} role="toolbar" aria-label="所选内容">
      <SlideButton icon="AiEdit" label="让 AI 改" disabled={busy} onClick={() => onAskingChange(true)}>
        <span>让 AI 改</span>
      </SlideButton>
      <SlideButton icon="pin" label="引用" onClick={() => send('quote')} />
      <SlideButton icon="edit" label="批注" onClick={() => send('annotation')} />
      {onFill && <FloatFill value={look?.fill} onPick={onFill} />}
      <FloatTextFormat format={look ?? {}} maxSize={409} defaultSize={11} justify={justify} onChange={onFormat} />
    </div>
  );
}
