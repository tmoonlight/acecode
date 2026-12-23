// 选中文字或几个单元格之后,旁边的浮动条。与幻灯片的是同一套(slides/SlideFloat.jsx)。
import { useRef } from 'react';
import { SlideButton } from '../slides/SlideControls.jsx';
import { FloatFill, FloatTextFormat, useFloatPlace } from '../slides/SlideFloat.jsx';

// anchor 是选中内容在 frameRef 里的 { center, top, bottom }。onFill 不给时没有底色。
export function DocumentFloatBar({ anchor, frameRef, look, justify, onFormat, onFill, onAnnotate }) {
  const barRef = useRef(null);
  const style = useFloatPlace(barRef, anchor, frameRef);
  return (
    <div ref={barRef} className="ace-slide-float" style={style} role="toolbar" aria-label="所选内容">
      <SlideButton icon="CommentAdd" label="添加批注" onClick={onAnnotate}><span>添加批注</span></SlideButton>
      {onFill && <FloatFill value={look?.fill} onPick={onFill} />}
      <FloatTextFormat format={look ?? {}} maxSize={409} defaultSize={11} justify={justify} onChange={onFormat} />
    </div>
  );
}
