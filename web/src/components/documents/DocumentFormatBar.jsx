// 预览上方的格式按钮,Word 和 Excel 共用。look 是选中内容现在的样子,onChange 给要改的几样。
import { SlideButton, SlideColors, SlideNumber, SlidePopover } from '../slides/SlideControls.jsx';
import { VsIcon } from '../Icon.jsx';

const ALIGNMENTS = [
  { value: 'left', label: '左对齐', icon: 'AlignLeft' },
  { value: 'center', label: '居中', icon: 'AlignCenter' },
  { value: 'right', label: '右对齐', icon: 'AlignRight' },
];

export function DocumentFormatBar({ look, disabled = false, withFill = false, onChange, children }) {
  const toggle = (key) => ({ pressed: !!look[key], disabled, onClick: () => onChange({ [key]: !look[key] }) });
  return (
    <div className="ace-document-format" role="toolbar" aria-label="格式">
      {children}
      <SlideNumber label="字号" className="is-compact" value={look.size} min={1} max={409} onChange={(size) => onChange({ size })} />
      <SlideButton icon="TextBold" label="粗体" {...toggle('bold')} />
      <SlideButton icon="TextItalic" label="斜体" {...toggle('italic')} />
      <SlideButton icon="TextUnderline" label="下划线" {...toggle('underline')} />
      <SlidePopover label="文字颜色" width={212} disabled={disabled} trigger={(
        <span className="ace-slide-text-color" style={{ '--ace-slide-text-color': look.color || '#000000' }}><VsIcon name="TextColor" size={16} /></span>
      )}>
        {(close) => <SlideColors value={look.color || '#000000'} onPick={(color) => { onChange({ color }); close(); }} />}
      </SlidePopover>
      {withFill && (
        <SlidePopover label="底色" width={212} disabled={disabled} trigger={(
          <span className="ace-document-fill-icon" style={{ background: look.fill || 'transparent' }} data-empty={look.fill ? undefined : 'true'} />
        )}>
          {(close) => <SlideColors value={look.fill} allowNone onPick={(fill) => { onChange({ fill: fill || 'none' }); close(); }} />}
        </SlidePopover>
      )}
      <span className="ace-document-format-gap" />
      {ALIGNMENTS.map(({ value, label, icon }) => (
        <SlideButton key={value} icon={icon} label={label} pressed={look.align === value} disabled={disabled} onClick={() => onChange({ align: value })} />
      ))}
    </div>
  );
}
