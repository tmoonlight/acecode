// 选中内容旁边的浮动工具栏:让 AI 改、填充、文字格式。点「让 AI 改」后整条变成输入框。
import { useEffect, useLayoutEffect, useRef, useState } from 'react';
import { isDismissShortcut } from '../../lib/shortcutBindings.js';
import { VsIcon } from '../Icon.jsx';
import { SlideButton, SlideColors, SlideNumber, SlidePopover } from './SlideControls.jsx';

const ALIGN_OPTIONS = Object.freeze([
  ['l', 'AlignLeft', '左对齐', 'left'],
  ['ctr', 'AlignCenter', '居中', 'center'],
  ['r', 'AlignRight', '右对齐', 'right'],
  ['just', 'AlignJustify', '两端对齐', 'justify'],
]);
const BAR_OFFSET = 52;

export function SlideToolbar({ store, anchor, hostRef, pageRef, asking, onAskingChange, onAsk }) {
  const [request, setRequest] = useState('');
  const [place, setPlace] = useState({ shift: 0, below: false });
  const barRef = useRef(null);
  const shapes = store.selectedShapes;
  const format = store.textFormat();
  const canFill = !store.editing && shapes.every((shape) => shape.kind === 'shape');
  const fill = shapes[0]?.resolvedFillColor;
  const busy = !!store.aiJob;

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
    if (!text || busy) return;
    onAskingChange(false);
    onAsk(text);
  };
  const style = { left: anchor.center + place.shift, top: place.below ? anchor.bottom + 12 : anchor.top - BAR_OFFSET };
  if (asking) {
    return (
      <form ref={barRef} className="ace-slide-float ace-slide-ask" style={style} onSubmit={submit}
        onPointerDown={(event) => event.stopPropagation()}>
        <VsIcon name="AiEdit" size={16} />
        <input autoFocus aria-label="描述要怎么改" placeholder="描述要怎么改" value={request}
          onChange={(event) => setRequest(event.target.value)}
          onKeyDown={(event) => {
            event.stopPropagation();
            if (isDismissShortcut(event)) { event.preventDefault(); onAskingChange(false); }
          }} />
        <button type="submit" className="ace-slide-send" aria-label="发送" disabled={!request.trim() || busy}>
          <VsIcon name="send" size={16} />
        </button>
      </form>
    );
  }
  const align = ALIGN_OPTIONS.find(([, , , name]) => name === format?.align) ?? ALIGN_OPTIONS[0];
  return (
    <div ref={barRef} className="ace-slide-float" style={style} role="toolbar" aria-label="所选内容"
      onPointerDown={(event) => event.stopPropagation()}>
      <SlideButton icon="AiEdit" label="让 AI 改" disabled={busy} onClick={() => onAskingChange(true)}>
        <span>让 AI 改</span>
      </SlideButton>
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
