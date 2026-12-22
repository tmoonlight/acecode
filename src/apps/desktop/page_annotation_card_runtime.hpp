#pragma once

namespace acecode::desktop {

// 批注卡片:描述、样式调整、可见文本、字体 / 字重下拉。预览在页内立即生效,
// 保存交给主界面(见 page_annotation_chrome_runtime.hpp 的 emit)。
inline constexpr const char kPageAnnotationCardRuntime[] = R"ACECARD(
(ui => {
  const {env, h, svg, layer, shadow, frame, box, clamp, put, attribute} = ui;
  const rows = [['color', 'color'], ['background-color', 'color'], ['font-family', 'font'], ['font-size', 'px'],
    ['font-weight', 'weight'], ['border-radius', 'px'], ['border-color', 'color'], ['border-width', 'px'],
    ['opacity', 'opacity'], ['letter-spacing', 'px'], ['word-spacing', 'px']];
  const fonts = [['Inter', '"Inter Variable", Arial, sans-serif'], ['System', 'system-ui, sans-serif'],
    ['Arial', 'Arial, sans-serif'], ['Serif', 'Georgia, "Times New Roman", serif'],
    ['Mono', 'ui-monospace, SFMono-Regular, "SF Mono", Menlo, Consolas, monospace']];
  const weights = ['100', '200', '300', '400', '500', '600', '700', '800', '900'];
  const spacing = ['padding', 'margin'];
  const pairs = field => [['vertical', `${field}-top`, `${field}-bottom`], ['horizontal', `${field}-left`, `${field}-right`]];
  const icons = {
    reset:() => svg('0 0 16 16', 13, ['M3.2 8a4.8 4.8 0 1 0 1.5-3.5M3.1 2.9v2.9h2.9']),
    chevron:() => svg('0 0 16 16', 12, ['M4.5 6.2 8 9.7l3.5-3.5']),
    check:() => svg('0 0 16 16', 13, ['M3.4 8.6 6.3 11.5l6.3-7', 1.5]),
    expand:() => svg('0 0 16 16', 12, ['M6 4.2 9.8 8 6 11.8', 1.5]),
    link:locked => locked
      ? svg('0 0 24 24', 12, ['M9 17H7A5 5 0 0 1 5.9 7', 1.8], ['M15 7h2a5 5 0 0 1 4.1 7.9', 1.8], ['M8 12h8', 1.8],
        ['M3 3l18 18', 1.8])
      : svg('0 0 24 24', 12, ['M9 17H7A5 5 0 0 1 7 7h2', 1.8], ['M15 7h2a5 5 0 1 1 0 10h-2', 1.8], ['M8 12h8', 1.8]),
  };
  let root = null;
  let parts = null;
  let controls = new Map();
  let menu = null;
  let draftId = 0;
  let targetId = '';
  let preview = null;
  let description = '';
  let adjusting = false;
  let manual = null;
  let inputs = {};
  let locks = {};
  let expanded = {};
  let invalid = new Set();
  const text = () => ui.labels().card || {};
  const field = name => ui.labels().fields?.[name] || {};
  const pixels = value => /^(-?\d+(?:\.\d+)?)px$/i.exec(String(value ?? '').trim())?.[1] ?? '';
  const percent = value => {
    const number = Number(String(value ?? '').trim() || NaN);
    return Number.isFinite(number) ? String(Math.round(clamp(number, 0, 1) * 100)) : '';
  };
  const hex = value => {
    const source = String(value || '').trim();
    const short = /^#([0-9a-f]{3}|[0-9a-f]{6})$/i.exec(source)?.[1];
    if (short) return `#${short.length === 3 ? short.replace(/./g, digit => digit + digit) : short}`;
    const channels = /^rgba?\(\s*(\d{1,3})\s*,\s*(\d{1,3})\s*,\s*(\d{1,3})/i.exec(source);
    return channels ? `#${channels.slice(1, 4).map(part => Math.min(255, Number(part)).toString(16).padStart(2, '0')).join('')}` : '#000000';
  };
  const same = (first, second) => {
    const a = String(first ?? '').trim();
    const b = String(second ?? '').trim();
    const length = /^-?\d+(?:\.\d+)?(?:px|em|rem|%)?$/i;
    return a === b || length.test(a) && length.test(b) && parseFloat(a) === parseFloat(b);
  };
  // 控件里显示的写法(去掉 px、不透明度按百分比)与 CSS 写法互转。
  const shown = (kind, value) => kind === 'px' ? pixels(value) : kind === 'opacity' ? percent(value) : String(value ?? '');
  const hint = (kind, value) => shown(kind, value) || (kind === 'px' && String(value ?? '').trim() === 'normal' ? '0' : '');
  const written = (kind, raw) => {
    const value = String(raw ?? '').trim();
    if (!value) return '';
    if (kind === 'px') return /^-?(?:\d+\.?\d*|\.\d+)$/.test(value) ? `${value}px` : value;
    if (kind !== 'opacity') return String(raw);
    return Number.isFinite(Number(value)) ? String(clamp(Number(value), 0, 100) / 100) : '';
  };
  const current = name => inputs[name] ?? preview?.values?.[name] ?? '';
  const before = name => preview?.previous_values?.[name] ?? preview?.values?.[name] ?? '';
  const edited = name => !same(current(name), before(name));
  const dirty = () => description.trim().length > 0 || env.differences().length > 0;
  const message = value => {
    if (!parts) return;
    put(parts.error, 'textContent', value || '');
    put(parts.error, 'hidden', !value);
    place();
  };
  const refresh = () => {
    if (!root) return;
    const state = env.state();
    const busy = ui.busy();
    preview = targetId ? env.style() : null;
    const focused = shadow.activeElement;
    for (const [name, control] of controls) {
      const value = current(name);
      const changed = edited(name);
      control.cell.classList.toggle('has-reset', changed);
      put(control.reset, 'tabIndex', changed ? 0 : -1);
      control.box.classList.toggle('is-invalid', invalid.has(name));
      attribute(control.input, 'aria-invalid', invalid.has(name));
      put(control.input, 'placeholder', hint(control.kind, before(name)));
      if (control.input !== focused) put(control.input, 'value', shown(control.kind, value));
      if (control.swatch) put(control.swatch, 'value', hex(value));
    }
    if (parts.ratio) lockButton(parts.ratio, !!preview?.ratio_locked, text().ratio);
    if (parts.fieldset) put(parts.fieldset, 'disabled', busy || state.original);
    if (parts.text) {
      const value = env.text();
      if (parts.text.input !== focused) put(parts.text.input, 'value', value.value);
      put(parts.text.input, 'disabled', busy || state.original || !value.editable);
      put(parts.text.error, 'textContent', value.error ? ui.labels().errors?.[value.error] || value.error : '');
      put(parts.text.error, 'hidden', !value.error);
    }
    put(parts.comment, 'readOnly', busy);
    put(parts.cancel, 'disabled', busy);
    put(parts.adjust, 'disabled', busy);
    put(parts.submit, 'disabled', busy || state.original || !dirty());
  };
  const lockButton = (button, locked, label) => {
    if (button.getAttribute('aria-pressed') === String(locked)) return;
    const name = label?.[locked ? 1 : 0] || '';
    for (const key of ['title', 'aria-label']) button.setAttribute(key, name);
    button.setAttribute('aria-pressed', String(locked));
    button.replaceChildren(icons.link(locked));
  };
  // 每次输入立即预览;无效值只标红、不写进网页,保存时再拦。
  const write = (values, ratio) => {
    const valid = {};
    for (const [name, value] of Object.entries(values)) {
      inputs[name] = value;
      if (value && !CSS.supports(name, value)) invalid.add(name);
      else {
        invalid.delete(name);
        valid[name] = value;
      }
    }
    if (preview?.ratio_locked && ('width' in values) !== ('height' in values)) delete inputs['width' in values ? 'height' : 'width'];
    const error = Object.keys(valid).length || ratio !== undefined ? env.previewStyle(valid, ratio) : '';
    if (error === 'invalid_style_value') for (const name of Object.keys(valid)) if (valid[name]) invalid.add(name);
    message(error ? ui.labels().errors?.[error] || error : '');
    refresh();
  };
  const reset = names => {
    write(Object.fromEntries(names.map(name => [name, ''])));
    for (const name of names) inputs[name] = before(name);
    refresh();
  };
  const closeMenu = () => {
    if (!menu) return false;
    menu.root.remove();
    menu.box.querySelectorAll('[aria-expanded]').forEach(node => node.setAttribute('aria-expanded', 'false'));
    menu = null;
    return true;
  };
  const openMenu = (name, kind, anchor) => {
    const holder = controls.get(name).box;
    const toggled = menu?.box === holder;
    closeMenu();
    if (toggled) return;
    const value = current(name);
    let options = weights.map(weight => [weight, weight]);
    if (kind === 'font') {
      const known = new Set(fonts.map(([, family]) => family));
      const custom = new Set([value, before(name)].map(item => String(item).trim()).filter(item => item && !known.has(item)));
      options = [...[...custom].map(item => [item, item]), ...fonts];
    }
    const at = box(anchor);
    const size = frame();
    const list = h('div', {class:'ace-annotation-select-menu', role:'listbox', 'aria-label':field(name).options},
      options.map(([label, option]) => h('button', {type:'button', role:'option', class:'ace-annotation-select-option',
        'aria-selected':String(option === value), tabindex:-1, on:{click() {
          closeMenu();
          const input = controls.get(name)?.input;
          write({[name]:option});
          if (input) put(input, 'value', option);
        }}}, h('span', {text:label}), option === value && icons.check())));
    Object.assign(list.style, {width:'220px', left:`${Math.max(8, Math.min(at.right - 220, size.width - 228))}px`,
      top:`${Math.max(8, Math.min(at.bottom + 4, size.height - 228))}px`});
    menu = {root:list, box:holder};
    holder.querySelectorAll('[aria-expanded]').forEach(node => node.setAttribute('aria-expanded', 'true'));
    layer.append(list);
  };
  const cell = (name, kind, options = {}) => {
    const label = field(name);
    const names = options.pair || (() => [name]);
    const change = raw => {
      const value = written(kind, raw);
      write(Object.fromEntries(names().map(item => [item, value])));
      for (const item of names()) if (item !== name && controls.has(item)) put(controls.get(item).input, 'value', shown(kind, value));
    };
    const numeric = kind === 'px' || kind === 'opacity';
    const select = kind === 'font' || kind === 'weight';
    const toggle = node => openMenu(name, kind, node);
    const input = h('input', {'aria-label':label.name, dir:options.compact ? null : 'ltr', type:numeric ? 'number' : 'text',
      step:numeric ? kind === 'opacity' ? 1 : 'any' : null, min:kind === 'opacity' ? '0' : null, max:kind === 'opacity' ? 100 : null,
      inputmode:numeric ? 'decimal' : null, spellcheck:'false', autocomplete:'off',
      ...(select ? {'aria-haspopup':'listbox', 'aria-expanded':'false', on:{click:toggle}} : {})});
    input.addEventListener('input', () => {
      if (kind === 'opacity' && (Number(input.value) > 100 || Number(input.value) < 0)) put(input, 'value', shown(kind, written(kind, input.value)));
      change(input.value);
    });
    const holder = h('span', {class:`ace-annotation-value-box${select ? ' has-select' : ''}${options.compact ? ' is-compact' : ''}`}, input,
      select && h('button', {type:'button', class:'ace-annotation-select-trigger', 'aria-label':label.options, title:label.options,
        'aria-haspopup':'listbox', 'aria-expanded':'false', on:{click:toggle}}, icons.chevron()),
      numeric && h('span', {class:`ace-annotation-value-unit${options.compact ? ' is-compact' : ''}`, text:kind === 'opacity' ? '%' : 'px'}));
    const swatch = kind === 'color' && h('input', {type:'color', class:'ace-annotation-color-swatch', 'aria-label':label.swatch});
    if (swatch) swatch.addEventListener('input', () => { put(input, 'value', swatch.value); change(swatch.value); });
    const back = h('button', {type:'button', class:'ace-annotation-reset', 'aria-label':label.reset, title:label.reset, tabindex:-1,
      on:{click:() => reset(names())}}, icons.reset());
    const holderCell = h('span', {class:['ace-annotation-value-cell', kind === 'color' && 'has-swatch', options.compact && 'is-compact',
      options.kind].filter(Boolean).join(' ')}, back, swatch, holder);
    controls.set(name, {input, swatch, box:holder, cell:holderCell, reset:back, kind});
    return holderCell;
  };
)ACECARD" R"ACECARD(
  const row = (label, ...content) => h('div', {class:'ace-annotation-row'}, h('span', {text:label}), ...content);
  const bracket = click => {
    const button = h('button', {type:'button', class:'ace-annotation-pair-lock-button', on:{click}});
    const mark = svg('0 0 26 62', [26, 62], ['M4 3H23V21M23 41V59H4', 1.6]);
    mark.setAttribute('class', 'ace-annotation-pair-bracket');
    return {button, node:h('span', {class:'ace-annotation-pair-lock'}, mark, button)};
  };
  const spacingBlock = name => {
    const label = text().spacing?.[name] || {};
    const open = !!expanded[name];
    const icon = icons.expand();
    if (open) icon.setAttribute('class', 'is-open');
    const toggle = h('button', {type:'button', class:'ace-annotation-expand', 'aria-label':open ? label.collapse : label.expand,
      'aria-expanded':String(open), 'data-spacing':name, on:{click() {
        expanded[name] = !open;
        renderDesign();
        parts.editor.querySelector(`[data-spacing="${name}"]`)?.focus({preventScroll:true});
      }}}, h('span', {text:label.name}), icon);
    const sides = ['top', 'right', 'bottom', 'left'].map(side => `${name}-${side}`);
    return h('div', {class:'ace-annotation-spacing'},
      h('div', {class:'ace-annotation-row'}, toggle,
        !open && h('span', {class:'ace-annotation-spacing-values'}, sides.map(side => cell(side, 'px', {compact:true})))),
      open && pairs(name).map(([axis, first, second]) => {
        const key = `${name}-${axis}`;
        const linked = own => () => locks[key] ? [own, own === first ? second : first] : [own];
        const lock = bracket(() => {
          locks[key] = !locks[key];
          lockButton(lock.button, locks[key], label[axis]);
          if (locks[key]) write({[first]:current(first), [second]:current(first)});
        });
        lockButton(lock.button, !!locks[key], label[axis]);
        return h('div', {class:'ace-annotation-pair'},
          row(field(first).side, cell(first, 'px', {pair:linked(first)})),
          row(field(second).side, cell(second, 'px', {pair:linked(second)})), lock.node);
      }));
  };
  const renderDesign = () => {
    const scroll = parts.editor.scrollTop;
    closeMenu();
    controls = new Map();
    parts.fieldset = parts.ratio = parts.text = null;
    const content = [];
    if (preview) {
      const ratio = bracket(() => write({}, !preview.ratio_locked));
      parts.ratio = ratio.button;
      parts.fieldset = h('fieldset', {}, h('div', {class:'ace-annotation-design'},
        rows.map(([name, kind]) => row(field(name).name, cell(name, kind))),
        h('div', {class:'ace-annotation-dimensions'}, row(field('width').name, cell('width', 'px', {kind:'is-width'})),
          row(field('height').name, cell('height', 'px', {kind:'is-height'})), ratio.node),
        row(text().gap, h('span', {class:'ace-annotation-value-pair'}, cell('row-gap', 'px'), cell('column-gap', 'px'))),
        spacing.map(spacingBlock)));
      const input = h('textarea', {class:'ace-annotation-text-input', 'aria-label':text().text, maxlength:4096, rows:3});
      const error = h('span', {class:'ace-annotation-text-error', role:'alert', hidden:true});
      input.addEventListener('input', () => {
        const failed = env.previewText(input.value);
        message(failed ? ui.labels().errors?.[failed] || failed : '');
        refresh();
      });
      parts.text = {input, error};
      content.push(parts.fieldset, h('label', {class:'ace-annotation-text-field'}, h('span', {text:text().text}), input, error));
    }
    parts.editor.replaceChildren(...content);
    refresh();
    parts.editor.scrollTop = scroll;
  };
  const adjust = () => {
    ui.hideTip();
    adjusting = !adjusting;
    if (adjusting) {
      // 展开后左上角不动,尺寸按剩余空间收,免得卡片自己跳走。
      const at = box(root);
      const size = frame();
      const width = Math.min(300, Math.round(size.width - 16));
      const height = Math.min(260, Math.round(size.height - 16));
      manual = {left:Math.round(clamp(at.left, 8, Math.max(8, size.width - width - 8))),
        top:Math.round(clamp(at.top, 8, Math.max(8, size.height - height - 8)))};
      root.style.setProperty('--ace-annotation-adjust-width', `${Math.max(width, Math.min(380, Math.round(size.width - manual.left - 8)))}px`);
      root.style.setProperty('--ace-annotation-adjust-height', `${Math.max(height, Math.min(460, Math.round(size.height - manual.top - 8)))}px`);
    }
    root.classList.toggle('is-adjusting', adjusting);
    parts.adjust.setAttribute('aria-expanded', String(adjusting));
    parts.comment.placeholder = adjusting ? text().placeholder_adjust || '' : text().placeholder || '';
    for (const node of [parts.handle, parts.editor, parts.cancel]) node.hidden = !adjusting;
    if (adjusting) renderDesign();
    else { closeMenu(); refresh(); }
    place();
  };
  const submit = send => {
    if (ui.busy() || env.state().original || !dirty()) return;
    if (invalid.size) {
      message(ui.labels().errors?.invalid_style_value);
      if (!adjusting) adjust();
      controls.get([...invalid][0])?.input.focus();
      return;
    }
    message('');
    ui.emit({type:'save', description, send});
  };
  const place = () => {
    if (!root || root.hidden) return;
    const size = frame();
    const width = root.offsetWidth;
    const height = root.offsetHeight;
    let at = manual;
    if (!at) {
      const target = env.anchor();
      if (!target) return;
      const scale = root.getBoundingClientRect().width / width || 1;
      const bottom = (target.y + target.height) / scale;
      at = {left:target.x / scale, top:bottom + 8 + height <= size.height ? bottom + 8 : target.y / scale - height - 8};
    }
    root.style.left = `${Math.round(Math.max(8, Math.min(at.left, size.width - width - 8)))}px`;
    root.style.top = `${Math.round(Math.max(8, Math.min(at.top, size.height - height - 8)))}px`;
  };
  const build = state => {
    const label = text();
    description = state.description;
    adjusting = false;
    manual = null;
    const tip = (name, keys) => () => ({label:name, keys, below:true});
    parts = {};
    parts.adjust = h('button', {type:'button', class:'ace-annotation-adjust', 'aria-label':label.adjust, 'aria-expanded':'false',
      on:{tip:tip(label.adjust), click:adjust}}, svg('0 0 16 16', 14, ['M2 4.5h12M2 8h12M2 11.5h12'], [5.5, 4.5, 1.5], [10.5, 8, 1.5], [7, 11.5, 1.5]));
    parts.comment = h('textarea', {class:'ace-annotation-comment', 'aria-label':label.description, placeholder:label.placeholder,
      maxlength:4096, rows:1});
    put(parts.comment, 'value', description);
    parts.comment.addEventListener('input', () => { description = parts.comment.value; refresh(); });
    parts.tag = h('div', {class:'ace-annotation-target-tag', title:label.tag});
    parts.handle = h('div', {class:'ace-annotation-design-handle', hidden:true}, parts.tag,
      h('button', {type:'button', class:'ace-annotation-design-grip', 'aria-label':label.drag, title:label.drag, on:{drag:{
        start:() => { const at = box(root); return {left:at.left, top:at.top}; },
        move:(from, x, y) => {
          const size = frame();
          manual = {left:clamp(from.left + x, 8, Math.max(8, size.width - root.offsetWidth - 8)),
            top:clamp(from.top + y, 8, Math.max(8, size.height - root.offsetHeight - 8))};
          closeMenu();
          place();
        }}}}, svg('0 0 16 16', 16, ...[4.5, 8, 11.5].flatMap(y => [5.25, 10.75].map(x => [x, y, 1.15])))));
    parts.editor = h('div', {class:'ace-annotation-editor', hidden:true});
    parts.editor.addEventListener('scroll', closeMenu);
    parts.error = h('div', {class:'ace-annotation-card-error', role:'alert', hidden:true});
    parts.cancel = h('button', {type:'button', class:'ace-annotation-cancel', text:label.cancel, hidden:true, on:{click:() => env.cancel()}});
    parts.submit = h('button', {type:'button', class:'ace-annotation-submit', 'aria-label':label.save, disabled:true,
      on:{tip:tip(label.add, label.keys), click:() => submit(false)}}, svg('0 0 16 16', 16, ['M8 12.5V3.5M4.5 7 8 3.5 11.5 7', 1.6]));
    root = h('div', {class:'ace-annotation-card', role:'dialog', 'aria-label':label.title, tabindex:-1},
      h('div', {class:'ace-annotation-card-header'}, parts.adjust, parts.comment), parts.handle, parts.editor, parts.error,
      h('div', {class:'ace-annotation-actions'}, parts.cancel, parts.submit));
    layer.append(root);
    sizes.observe(root);
  };
  // 换了目标元素:样式草稿和锁定状态按新目标重来,描述保留。
  const retarget = state => {
    targetId = state.selectedId;
    preview = targetId ? env.style() : null;
    inputs = {...preview?.styles};
    expanded = {};
    invalid = new Set();
    const values = preview?.values || {};
    const equal = (first, second) => parseFloat(values[first]) !== 0 && same(values[first], values[second]);
    locks = Object.fromEntries(spacing.flatMap(name => pairs(name).map(([axis, first, second]) => [`${name}-${axis}`, equal(first, second)])));
    parts.tag.textContent = env.tag() || text().region || '';
    if (adjusting) renderDesign();
    refresh();
  };
  const close = () => {
    if (!root) return;
    closeMenu();
    sizes.unobserve(root);
    root.remove();
    root = parts = preview = null;
    controls = new Map();
    targetId = '';
    draftId = 0;
  };
  const sizes = new ResizeObserver(() => place());
  return {
    open:() => !!root,
    root:() => root,
    place, refresh, closeMenu,
    fail(value) { message(value); refresh(); parts.comment.focus({preventScroll:true}); },
    pressed(node) { if (menu && !menu.root.contains(node) && !menu.box.contains(node)) closeMenu(); },
    key(event) {
      const focused = shadow.activeElement;
      if (event.key !== 'Enter' || event.altKey) return;
      if (event.ctrlKey || event.metaKey) {
        event.preventDefault();
        if (!event.repeat) submit(true);
      } else if (focused === parts.comment) {
        if (event.shiftKey) return;
        event.preventDefault();
        if (!event.repeat) submit(false);
      } else if (focused?.localName === 'input') {
        event.preventDefault();
        if (!event.repeat) { closeMenu(); root.focus({preventScroll:true}); }
      } else if (focused === root || !focused) {
        event.preventDefault();
        if (!event.repeat) submit(false);
      } else if (event.repeat && focused.localName === 'button') event.preventDefault();
    },
    sync(state) {
      if (!state.open) { close(); return; }
      if (root && draftId !== state.draftId) close();
      const fresh = !root;
      if (fresh) build(state);
      draftId = state.draftId;
      if (fresh || targetId !== state.selectedId) retarget(state);
      const visible = !state.selectionMode;
      const appeared = fresh || root.hidden;
      put(root, 'hidden', !visible);
      if (!visible) { closeMenu(); return; }
      place();
      if (appeared) {
        parts.comment.focus({preventScroll:true});
        parts.comment.setSelectionRange(description.length, description.length);
      }
    },
    dispose() { close(); sizes.disconnect(); },
  };
})
)ACECARD";

} // namespace acecode::desktop
