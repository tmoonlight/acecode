// 选中内容旁边的浮动工具栏:让 AI 改、引用、批注、填充、文字格式,以及图片、表格、图表各自的操作。
// 点「让 AI 改」或「批注」后整条变成输入框。
import { useRef } from 'react';
import { currentCell, editTable, isChart, isTable } from '../../lib/slides/actions.js';
import { VsIcon } from '../Icon.jsx';
import { SlideButton, SlidePopover } from './SlideControls.jsx';
import { FloatAsk, FloatFill, FloatTextFormat, useFloatPlace } from './SlideFloat.jsx';

const ALIGN_CODES = Object.freeze({ left: 'l', center: 'ctr', right: 'r', justify: 'just' });
const TABLE_ACTIONS = Object.freeze([
  ['rowAbove', '在上方插入行'], ['rowBelow', '在下方插入行'], ['columnLeft', '在左侧插入列'], ['columnRight', '在右侧插入列'],
  ['deleteRow', '删除行'], ['deleteColumn', '删除列'],
]);

// asking:'' 平时,'ai' 在写给 AI 的要求,'note' 在写批注。
export function SlideToolbar({ store, anchor, hostRef, pageRef, asking, onAskingChange, onAsk, onQuote, onCrop, onReplacePicture, onEditChart }) {
  const barRef = useRef(null);
  const shapes = store.selectedShapes;
  const format = store.textFormat();
  const canFill = !store.editing && shapes.every((shape) => shape.kind === 'shape' && !isTable(shape));
  const busy = !!store.aiJob;
  const one = shapes.length === 1 ? shapes[0] : null;
  const style = useFloatPlace(barRef, anchor, hostRef, pageRef);

  if (asking) {
    const words = asking === 'note' ? { icon: 'edit', label: '写批注', sendLabel: '添加批注' } : { busy };
    return <FloatAsk {...words} barRef={barRef} style={style} onClose={() => onAskingChange('')} onSubmit={(text) => { onAskingChange(''); onAsk(text, asking); }} />;
  }
  const onFormat = ({ size, align, underline, ...rest }) => {
    if (align) store.alignText(ALIGN_CODES[align]);
    else store.formatText({ ...rest, ...(size && { fontSizePt: size }), ...(underline !== undefined && { underline: underline ? 'sng' : 'none' }) });
  };
  return (
    <div ref={barRef} className="ace-slide-float" style={style} role="toolbar" aria-label="所选内容"
      onPointerDown={(event) => event.stopPropagation()}>
      <SlideButton icon="AiEdit" label="让 AI 改" disabled={busy} onClick={() => onAskingChange('ai')}>
        <span>让 AI 改</span>
      </SlideButton>
      <SlideButton icon="pin" label="引用" onClick={onQuote} />
      <SlideButton icon="edit" label="批注" onClick={() => onAskingChange('note')} />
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
