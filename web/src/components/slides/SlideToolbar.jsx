// 选中内容旁边的浮动工具栏:添加批注、填充、文字格式,以及图片、表格、图表各自的操作。点「添加批注」后整条变成输入框。
import { useRef, useState } from 'react';
import { currentCell, editTable, isChart, isTable } from '../../lib/slides/actions.js';
import { isDismissShortcut } from '../../lib/shortcutBindings.js';
import { VsIcon } from '../Icon.jsx';
import { SlideButton, SlidePopover } from './SlideControls.jsx';
import { FloatFill, FloatTextFormat, useFloatPlace } from './SlideFloat.jsx';

const ALIGN_CODES = Object.freeze({ left: 'l', center: 'ctr', right: 'r', justify: 'just' });
const TABLE_ACTIONS = Object.freeze([
  ['rowAbove', '在上方插入行'], ['rowBelow', '在下方插入行'], ['columnLeft', '在左侧插入列'], ['columnRight', '在右侧插入列'],
  ['deleteRow', '删除行'], ['deleteColumn', '删除列'],
]);

// 文字可以不写,不写就是单纯引用。
function NoteField({ barRef, style, onSubmit, onClose }) {
  const [text, setText] = useState('');
  return (
    <form ref={barRef} className="ace-slide-float ace-slide-ask" style={style} onPointerDown={(event) => event.stopPropagation()}
      onPaste={(event) => event.stopPropagation()}
      onSubmit={(event) => { event.preventDefault(); onSubmit(text.trim()); }}>
      <VsIcon name="CommentAdd" size={16} />
      <input autoFocus aria-label="批注" placeholder="批注（选填）" value={text} onChange={(event) => setText(event.target.value)}
        onKeyDown={(event) => {
          event.stopPropagation();
          if (isDismissShortcut(event)) { event.preventDefault(); onClose(); }
        }} />
      <button type="submit" className="ace-slide-primary">添加</button>
    </form>
  );
}

// noting:正在写批注。
export function SlideToolbar({ store, anchor, hostRef, pageRef, noting, onNotingChange, onAnnotate, onCrop, onReplacePicture, onEditChart }) {
  const barRef = useRef(null);
  const shapes = store.selectedShapes;
  const format = store.textFormat();
  const canFill = !store.editing && shapes.every((shape) => shape.kind === 'shape' && !isTable(shape));
  const one = shapes.length === 1 ? shapes[0] : null;
  const style = useFloatPlace(barRef, anchor, hostRef, pageRef);

  if (noting) {
    return <NoteField barRef={barRef} style={style} onClose={() => onNotingChange(false)} onSubmit={(text) => { onNotingChange(false); onAnnotate(text); }} />;
  }
  const onFormat = ({ size, align, underline, ...rest }) => {
    if (align) store.alignText(ALIGN_CODES[align]);
    else store.formatText({ ...rest, ...(size && { fontSizePt: size }), ...(underline !== undefined && { underline: underline ? 'sng' : 'none' }) });
  };
  return (
    <div ref={barRef} className="ace-slide-float" style={style} role="toolbar" aria-label="所选内容"
      onPointerDown={(event) => event.stopPropagation()}>
      <SlideButton icon="CommentAdd" label="添加批注" onClick={() => onNotingChange(true)}><span>添加批注</span></SlideButton>
      {one?.kind === 'picture' && (
        <>
          <i className="ace-slide-sep" />
          <SlideButton icon="Crop" label="裁剪" onClick={onCrop} />
          <SlideButton icon="Image" label="替换图片" onClick={onReplacePicture} />
        </>
      )}
      {isChart(one) && (
        <>
          <i className="ace-slide-sep" />
          <SlideButton icon="Table" label="编辑数据" onClick={() => onEditChart(one)}><span>编辑数据</span></SlideButton>
        </>
      )}
      {currentCell(store) && (
        <>
          <i className="ace-slide-sep" />
          <SlidePopover label="行和列" width={168} trigger={<VsIcon name="Table" size={16} />}>
            {(close) => (
              <div className="ace-slide-menu">
                {TABLE_ACTIONS.map(([kind, label]) => (
                  <button key={kind} type="button" onClick={() => { close(); editTable(store, kind); }}>{label}</button>
                ))}
              </div>
            )}
          </SlidePopover>
        </>
      )}
      {canFill && <FloatFill value={shapes[0]?.resolvedFillColor} onPick={(color) => store.setFill(color)} />}
      {format && <FloatTextFormat format={format} onChange={onFormat} />}
    </div>
  );
}
