// 选中内容旁边的浮动工具栏:让 AI 改、批注、填充、文字格式,以及图片、表格、图表各自的操作。
// 点「让 AI 改」或「批注」后整条变成输入框。
import { useEffect, useLayoutEffect, useRef, useState } from 'react';
import { isDismissShortcut } from '../../lib/shortcutBindings.js';
import { currentCell, editTable, isChart, isTable } from '../../lib/slides/actions.js';
import { VsIcon } from '../Icon.jsx';
import { SlideButton, SlideColors, SlideNumber, SlidePopover } from './SlideControls.jsx';

const ALIGN_OPTIONS = Object.freeze([
  ['l', 'AlignLeft', '左对齐', 'left'],
  ['ctr', 'AlignCenter', '居中', 'center'],
  ['r', 'AlignRight', '右对齐', 'right'],
  ['just', 'AlignJustify', '两端对齐', 'justify'],
]);
const BAR_OFFSET = 52;
const TABLE_ACTIONS = Object.freeze([
  ['rowAbove', '在上方插入行'], ['rowBelow', '在下方插入行'], ['columnLeft', '在左侧插入列'], ['columnRight', '在右侧插入列'],
  ['deleteRow', '删除行'], ['deleteColumn', '删除列'],
]);

// asking:'' 平时,'ai' 在写给 AI 的要求,'note' 在写批注。
export function SlideToolbar({ store, anchor, hostRef, pageRef, asking, onAskingChange, onAsk, onCrop, onReplacePicture, onEditChart }) {
  const [request, setRequest] = useState('');
  const [place, setPlace] = useState({ shift: 0, below: false });
  const barRef = useRef(null);
  const shapes = store.selectedShapes;
  const format = store.textFormat();
  const canFill = !store.editing && shapes.every((shape) => shape.kind === 'shape' && !isTable(shape));
  const fill = shapes[0]?.resolvedFillColor;
  const busy = !!store.aiJob;
  const one = shapes.length === 1 ? shapes[0] : null;

  useEffect(() => { if (!asking) setRequest(''); }, [asking]);

  // 上方放不下就放到下面;左右超出可见范围就往回挪。
  useLayoutEffect(() => {
    const host = hostRef.current?.getBoundingClientRect();
    const page = pageRef.current?.getBoundingClientRect();
    const width = barRef.current?.offsetWidth;
    if (!host || !page || !width) return;
    const left = page.left + anchor.center - width / 2;
    const overflowLeft = host.left + 8 - left;
    const overflowRight = left + width - (host.right - 8);
    const shift = overflowLeft > 0 ? overflowLeft : overflowRight > 0 ? -Math.min(overflowRight, left - host.left - 8) : 0;
    const below = page.top + anchor.top - BAR_OFFSET < host.top + 4;
    setPlace((old) => (Math.abs(old.shift - shift) < 0.5 && old.below === below ? old : { shift, below }));
  });

  const submit = (event) => {
    event.preventDefault();
    const text = request.trim();
    if (!text || (asking === 'ai' && busy)) return;
    onAskingChange('');
    onAsk(text, asking);
  };
  const style = { left: anchor.center + place.shift, top: place.below ? anchor.bottom + 12 : anchor.top - BAR_OFFSET };
  if (asking) {
    return (
      <form ref={barRef} className="ace-slide-float ace-slide-ask" style={style} onSubmit={submit}
        onPointerDown={(event) => event.stopPropagation()}>
        <VsIcon name={asking === 'note' ? 'chat' : 'AiEdit'} size={16} />
        <input autoFocus aria-label={asking === 'note' ? '写批注' : '描述要怎么改'} placeholder={asking === 'note' ? '写批注' : '描述要怎么改'} value={request}
          onChange={(event) => setRequest(event.target.value)}
          onKeyDown={(event) => {
            event.stopPropagation();
            if (isDismissShortcut(event)) { event.preventDefault(); onAskingChange(''); }
          }} />
        <button type="submit" className="ace-slide-send" aria-label={asking === 'note' ? '添加批注' : '发送'} disabled={!request.trim() || (asking === 'ai' && busy)}>
          <VsIcon name="send" size={16} />
        </button>
      </form>
    );
  }
  const align = ALIGN_OPTIONS.find(([, , , name]) => name === format?.align) ?? ALIGN_OPTIONS[0];
  return (
    <div ref={barRef} className="ace-slide-float" style={style} role="toolbar" aria-label="所选内容"
      onPointerDown={(event) => event.stopPropagation()}>
      <SlideButton icon="AiEdit" label="让 AI 改" disabled={busy} onClick={() => onAskingChange('ai')}>
        <span>让 AI 改</span>
      </SlideButton>
      <SlideButton icon="chat" label="批注" onClick={() => onAskingChange('note')} />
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
      {canFill && (
        <>
          <i className="ace-slide-sep" />
          <SlidePopover label="填充颜色" width={212}
            trigger={<span className={`ace-slide-dot${fill ? '' : ' is-none'}`} style={fill ? { background: fill } : undefined} />}>
            {(close) => <SlideColors allowNone value={fill} onPick={(color) => { store.setFill(color); close(); }} />}
          </SlidePopover>
        </>
      )}
      {format && (
        <>
          <i className="ace-slide-sep" />
          <SlideButton icon="Minus" label="减小字号"
            onClick={() => store.formatText({ fontSizePt: Math.max(1, Math.round((format.size ?? 18) - 2)) })} />
          <SlideNumber label="字号" className="is-compact" value={format.size} min={1} max={400}
            onChange={(size) => store.formatText({ fontSizePt: size })} />
          <SlideButton icon="Add" label="增大字号"
            onClick={() => store.formatText({ fontSizePt: Math.min(400, Math.round((format.size ?? 18) + 2)) })} />
          <SlideButton icon="TextBold" label="粗体" pressed={format.bold} onClick={() => store.formatText({ bold: !format.bold })} />
          <SlideButton icon="TextItalic" label="斜体" pressed={format.italic}
            onClick={() => store.formatText({ italic: !format.italic })} />
          <SlideButton icon="TextUnderline" label="下划线" pressed={format.underline}
            onClick={() => store.formatText({ underline: format.underline ? 'none' : 'sng' })} />
          <SlidePopover label="文字颜色" width={212} trigger={(
            <span className="ace-slide-text-color" style={{ '--ace-slide-text-color': format.color ?? 'var(--ace-fg-mute)' }}>
              <VsIcon name="TextColor" size={16} />
            </span>
          )}>
            {(close) => <SlideColors value={format.color} onPick={(color) => { store.formatText({ color }); close(); }} />}
          </SlidePopover>
          <SlidePopover label="对齐" trigger={<VsIcon name={align[1]} size={16} />}>
            {(close) => (
              <div className="ace-slide-row">
                {ALIGN_OPTIONS.map(([value, icon, label]) => (
                  <SlideButton key={value} icon={icon} label={label} pressed={value === align[0]}
                    onClick={() => { store.alignText(value); close(); }} />
                ))}
              </div>
            )}
          </SlidePopover>
        </>
      )}
    </div>
  );
}
