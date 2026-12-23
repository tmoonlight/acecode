// 幻灯片编辑器的小控件:图标按钮、贴着按钮的弹层、颜色、字号。
import { useEffect, useRef, useState } from 'react';
import '../../styles/slide-controls.css';
import { isDismissShortcut } from '../../lib/shortcutBindings.js';
import { AnchoredMenu } from '../AnchoredMenu.jsx';
import { VsIcon } from '../Icon.jsx';

const SWATCHES = Object.freeze([
  '#000000', '#FFFFFF', '#6B7280', '#DC2626', '#EA580C', '#F59E0B', '#16A34A',
  '#0D9488', '#2563EB', '#7C3AED', '#DB2777', '#1E3A5F',
]);

// 按下时不抢焦点:改字时点工具栏,光标还留在文字里。
const keepFocus = (event) => event.preventDefault();

export function SlideButton({ icon, label, pressed, children, className = '', ...rest }) {
  return (
    <button type="button" className={`ace-slide-btn ${className}`} aria-label={label} title={label}
      aria-pressed={pressed} onMouseDown={keepFocus} {...rest}>
      {icon && <VsIcon name={icon} size={16} />}
      {children}
    </button>
  );
}

export function SlidePopover({ label, trigger, width, disabled = false, children }) {
  const anchorRef = useRef(null);
  const [open, setOpen] = useState(false);
  return (
    <>
      <button ref={anchorRef} type="button" className="ace-slide-btn" aria-label={label} title={label}
        aria-haspopup="dialog" aria-expanded={open} disabled={disabled} onMouseDown={keepFocus} onClick={() => setOpen((value) => !value)}>
        {trigger}
      </button>
      {open && (
        <AnchoredMenu anchorRef={anchorRef} width={width} onClose={() => setOpen(false)} className="ace-slide-popover"
          role="dialog" aria-label={label} onMouseDown={(event) => {
            if (!event.target.closest('input')) event.preventDefault();
          }}>
          {children(() => setOpen(false))}
        </AnchoredMenu>
      )}
    </>
  );
}

export function SlideColors({ value, allowNone = false, onPick }) {
  const current = String(value || '').toUpperCase();
  const custom = /^#[0-9A-F]{6}$/.test(current) ? current.toLowerCase() : '#2563eb';
  return (
    <div className="ace-slide-colors">
      {SWATCHES.map((color) => (
        <button key={color} type="button" className="ace-slide-swatch" aria-label={color} title={color}
          aria-pressed={color === current} style={{ background: color }} onClick={() => onPick(color)} />
      ))}
      {allowNone && (
        <button type="button" className="ace-slide-swatch is-none" aria-label="无颜色" title="无颜色" onClick={() => onPick(null)} />
      )}
      <label className="ace-slide-swatch is-custom" title="自选颜色">
        <input type="color" aria-label="自选颜色" value={custom} onChange={(event) => onPick(event.target.value.toUpperCase())} />
      </label>
    </div>
  );
}

// 输入时先记草稿,回车或离开才生效;Esc 放弃。给了 unit 时框的宽度跟着数字走,单位紧跟在后面。
export function SlideNumber({ label, value, min = -100000, max = 100000, onChange, unit, children }) {
  const [draft, setDraft] = useState(null);
  const draftRef = useRef(null);
  const write = (text) => { draftRef.current = text; setDraft(text); };
  const commit = () => {
    const text = draftRef.current;
    write(null);
    const number = Number(text);
    if (text === null || text.trim() === '' || !Number.isFinite(number)) return;
    onChange(Math.min(max, Math.max(min, number)));
  };
  const shown = draft ?? value ?? '';
  return (
    <label className="ace-slide-number" data-unit={unit}>
      {children && <span>{children}</span>}
      <input aria-label={label} inputMode="decimal" value={shown} placeholder="—" style={unit && { width: `${Math.max(2, String(shown).length)}ch` }}
        onFocus={(event) => event.target.select()} onChange={(event) => write(event.target.value)} onBlur={commit}
        onKeyDown={(event) => {
          event.stopPropagation();
          if (event.key === 'Enter') event.currentTarget.blur();
          else if (isDismissShortcut(event)) { write(null); event.currentTarget.blur(); }
        }} />
      {unit && <span>{unit}</span>}
    </label>
  );
}

export function useLatest(value) {
  const ref = useRef(value);
  useEffect(() => { ref.current = value; });
  return ref;
}
