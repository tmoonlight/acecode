// 选中内容旁边的浮动条里共用的部分:摆在哪里、写给 AI 的输入框、文字格式。幻灯片、Word 和 Excel 都用它。
import { useLayoutEffect, useState } from 'react';
import { isDismissShortcut } from '../../lib/shortcutBindings.js';
import { VsIcon } from '../Icon.jsx';
import { SlideButton, SlideColors, SlideNumber, SlidePopover } from './SlideControls.jsx';

const GAP = 12;
const EDGE = 8;

// anchor 是选中内容的 { center, top, bottom },相对 originRef。上方放不下就放到下面,都放不下就贴着可见范围的上边;
// 左右超出可见范围(hostRef)就往回挪。返回浮动条的 style。
export function useFloatPlace(barRef, anchor, hostRef, originRef = hostRef) {
  const [place, setPlace] = useState({ left: anchor.center, top: anchor.top - 40 - GAP });
  useLayoutEffect(() => {
    const host = hostRef.current?.getBoundingClientRect();
    const origin = originRef.current?.getBoundingClientRect();
    const { offsetWidth: width, offsetHeight: height } = barRef.current ?? {};
    if (!host || !origin || !width) return;
    const start = origin.left + anchor.center - width / 2;
    const over = start + width - (host.right - EDGE);
    const shift = start < host.left + EDGE ? host.left + EDGE - start : over > 0 ? -Math.min(over, start - host.left - EDGE) : 0;
    const above = anchor.top - height - GAP;
    const below = anchor.bottom + GAP;
    const top = origin.top + above >= host.top + 4 ? above
      : origin.top + below + height <= host.bottom - 4 ? below : host.top + EDGE - origin.top;
    const left = anchor.center + shift;
    setPlace((old) => (Math.abs(old.left - left) < 0.5 && Math.abs(old.top - top) < 0.5 ? old : { left, top }));
  });
  return place;
}

// 点「让 AI 改」之后整条变成输入框。
export function FloatAsk({ barRef, style, icon = 'AiEdit', label = '描述要怎么改', sendLabel = '发送', busy = false, onSubmit, onClose }) {
  const [text, setText] = useState('');
  const ready = !!text.trim() && !busy;
  return (
    <form ref={barRef} className="ace-slide-float ace-slide-ask" style={style} onPointerDown={(event) => event.stopPropagation()}
      onPaste={(event) => event.stopPropagation()}
      onSubmit={(event) => {
        event.preventDefault();
        if (ready) onSubmit(text.trim());
      }}>
      <VsIcon name={icon} size={16} />
      <input autoFocus aria-label={label} placeholder={label} value={text} onChange={(event) => setText(event.target.value)}
        onKeyDown={(event) => {
          event.stopPropagation();
          if (isDismissShortcut(event)) { event.preventDefault(); onClose(); }
        }} />
      <button type="submit" className="ace-slide-send" aria-label={sendLabel} disabled={!ready}>
        <VsIcon name="send" size={16} />
      </button>
    </form>
  );
}

const alignments = () => [
  ['left', 'AlignLeft', '左对齐'], ['center', 'AlignCenter', '居中'], ['right', 'AlignRight', '右对齐'], ['justify', 'AlignJustify', '两端对齐'],
];

// format 是选中文字现在的样子,onChange 给要改的一样。
export function FloatTextFormat({ format, maxSize = 400, defaultSize = 18, justify = true, onChange }) {
  const choices = justify ? alignments() : alignments().slice(0, 3);
  const align = choices.find(([value]) => value === format.align) ?? choices[0];
  const resize = (by) => onChange({ size: Math.min(maxSize, Math.max(1, Math.round((format.size ?? defaultSize) + by))) });
  return (
    <>
      <i className="ace-slide-sep" />
      <SlideButton icon="Minus" label="减小字号" onClick={() => resize(-2)} />
      <SlideNumber label="字号" className="is-compact" value={format.size} min={1} max={maxSize} onChange={(size) => onChange({ size })} />
      <SlideButton icon="Add" label="增大字号" onClick={() => resize(2)} />
      <SlideButton icon="TextBold" label="粗体" pressed={!!format.bold} onClick={() => onChange({ bold: !format.bold })} />
      <SlideButton icon="TextItalic" label="斜体" pressed={!!format.italic} onClick={() => onChange({ italic: !format.italic })} />
      <SlideButton icon="TextUnderline" label="下划线" pressed={!!format.underline} onClick={() => onChange({ underline: !format.underline })} />
      <SlidePopover label="文字颜色" width={212} trigger={(
        <span className="ace-slide-text-color" style={{ '--ace-slide-text-color': format.color ?? 'var(--ace-fg-mute)' }}>
          <VsIcon name="TextColor" size={16} />
        </span>
      )}>
        {(close) => <SlideColors value={format.color} onPick={(color) => { onChange({ color }); close(); }} />}
      </SlidePopover>
      <SlidePopover label="对齐" trigger={<VsIcon name={align[1]} size={16} />}>
        {(close) => (
          <div className="ace-slide-row">
            {choices.map(([value, icon, label]) => (
              <SlideButton key={value} icon={icon} label={label} pressed={value === align[0]} onClick={() => { onChange({ align: value }); close(); }} />
            ))}
          </div>
        )}
      </SlidePopover>
    </>
  );
}

export function FloatFill({ value, onPick }) {
  return (
    <>
      <i className="ace-slide-sep" />
      <SlidePopover label="填充颜色" width={212}
        trigger={<span className={`ace-slide-dot${value ? '' : ' is-none'}`} style={value ? { background: value } : undefined} />}>
        {(close) => <SlideColors allowNone value={value} onPick={(color) => { onPick(color); close(); }} />}
      </SlidePopover>
    </>
  );
}
