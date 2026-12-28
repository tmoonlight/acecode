#pragma once

namespace acecode::desktop {

// 批注工具条、标记、丢弃确认框与批注卡片画在被批注的网页里(批注层自己的 closed
// shadow root),而不是画在主界面再从原生网页窗口上挖洞露出来。网页区域以外的
// 菜单和提示仍归主界面。
//
// 只有带 chrome 配置的 start / set_chrome 才会创建它;文案、颜色、图标和计数都由主界面
// 算好传来,这里不出现面向用户的文字。样子沿用主界面的批注和浮动条,见 page_annotation_shared.hpp。
inline constexpr const char kPageAnnotationChromeRuntime[] = R"ACECHROME(
((css, createCard, createMarks) => env => {
  const {host, shadow, rootDocument} = env;
  const config = {};
  const handlers = new WeakMap();
  let intent = null;
  let intentSequence = 0;
  let intentTimer = 0;
  let holdTimer = 0;
  let bar = null;
  let barPosition = null;
  let dialog = null;
  let drag = null;
  let holding = null;
  let pressed = null;
  let previousFocus = null;
  let tipOwner = null;
  let relocations = 0;
  // 卡片里最后一个有焦点的元素:网页弹出模态对话框会把焦点抢走,搬进对话框后还回来。
  let lastFocus = null;
  // 只在页内发生的失败(应用没有回执、丢弃没成功);下一次操作时清掉。
  let localError = '';
  const labels = () => config.labels || {};
  const accepted = new WeakMap();
  const put = (node, name, value) => {
    if (node[name] !== value) node[name] = value;
    if (name === 'value') accepted.set(node, node.value);
  };
  const attribute = (node, name, value) => {
    const next = String(value);
    if (node.getAttribute(name) !== next) node.setAttribute(name, next);
  };
  // on 里的处理函数不走 DOM 监听:网页在 window / document 上能看到一切冒泡事件,
  // 所以事件在 window 捕获阶段就截下,再按坐标 / 焦点自己找到目标元素。
  const h = (tag, props = {}, ...children) => {
    const node = rootDocument.createElement(tag);
    for (const [name, value] of Object.entries(props)) {
      if (value === undefined || value === null || value === false) continue;
      if (name === 'on') handlers.set(node, value);
      else if (name === 'text') node.textContent = value;
      else node.setAttribute(name, value === true ? '' : String(value));
    }
    node.append(...children.flat().filter(Boolean));
    return node;
  };
  const svg = (viewBox, attributes, shapes) => {
    const make = (tag, values) => {
      const node = rootDocument.createElementNS('http://www.w3.org/2000/svg', tag);
      for (const [name, value] of Object.entries(values)) node.setAttribute(name, String(value));
      return node;
    };
    const root = make('svg', {viewBox, 'aria-hidden':'true', ...attributes});
    root.append(...shapes.map(([tag, values]) => make(tag, values)));
    return root;
  };
  // 图标由主界面从它自己的图标表里取好传来(web/src/lib/pageAnnotationChrome.js)。
  const icon = name => {
    const {size = 16, stroke = 1.25, shapes = []} = config.icons?.[name] || {};
    return svg('0 0 20 20', {width:size, height:size, fill:'none', stroke:'currentColor', 'stroke-width':stroke,
      'stroke-linecap':'round', 'stroke-linejoin':'round'}, shapes);
  };
  // 颜色显示成 #rrggbb;半透明的和颜色名照原样。hex 给取色面板用。
  const colour = value => {
    const source = String(value ?? '').trim();
    const short = /^#([0-9a-f]{3}|[0-9a-f]{6})$/i.exec(source)?.[1];
    if (short) {
      const hex = `#${short.length === 3 ? short.replace(/./g, digit => digit + digit) : short}`.toLowerCase();
      return {text:hex, hex, none:false};
    }
    const [, list = ''] = /^rgba?\(([^)]+)\)$/i.exec(source) || [];
    const parts = list.split(/[\s,/]+/).filter(Boolean).map(Number);
    if (parts.length < 3 || parts.some(Number.isNaN)) return {text:source, hex:'#000000', none:source === 'transparent'};
    const hex = `#${parts.slice(0, 3).map(part => Math.round(clamp(part, 0, 255)).toString(16).padStart(2, '0')).join('')}`;
    const alpha = parts[3] ?? 1;
    return {text:alpha === 0 ? 'transparent' : alpha === 1 ? hex : source, hex, none:alpha === 0};
  };
  const sheet = new CSSStyleSheet();
  sheet.replaceSync(css);
  shadow.adoptedStyleSheets = [...shadow.adoptedStyleSheets, sheet];
  const layer = h('div', {class:'ace-annotation-layer'});
  const tip = h('div', {class:'ace-annotation-tooltip', role:'tooltip', hidden:true});
  layer.append(tip);
  shadow.append(layer);
  // 网页和应用界面的缩放可能不同;按比例放缩整层,工具条大小就与应用界面一致。
  // 层内坐标 = 视口坐标 / scale。
  let scale = 1;
  const frame = () => ({width:layer.offsetWidth, height:layer.offsetHeight});
  const box = node => {
    const value = node.getBoundingClientRect();
    return {left:value.left / scale, top:value.top / scale, right:value.right / scale,
      bottom:value.bottom / scale, width:value.width / scale, height:value.height / scale};
  };
  const clamp = (value, low, high) => Math.max(low, Math.min(value, high));
  // 视口坐标的方框换成层内坐标。
  const fit = bounds => ({left:bounds.x / scale, top:bounds.y / scale, width:bounds.width / scale, height:bounds.height / scale});
  const owner = (node, name) => {
    for (let current = node; current && current !== shadow; current = current.parentNode) {
      if (handlers.get(current)?.[name]) return current;
    }
    return null;
  };
  const hideTip = () => { tipOwner = null; put(tip, 'hidden', true); };
  const showTip = node => {
    const {label, keys, below} = handlers.get(node).tip();
    if (!label) { hideTip(); return; }
    tipOwner = node;
    tip.replaceChildren(h('span', {text:label}), ...(keys ? [h('kbd', {text:keys})] : []));
    put(tip, 'hidden', false);
    const bounds = box(node);
    const half = Math.max(56, tip.offsetWidth / 2 + 8);
    tip.style.left = `${clamp(bounds.left + bounds.width / 2, half, Math.max(half, frame().width - half))}px`;
    tip.style.top = `${below ? bounds.bottom + 8 : Math.max(8, bounds.top - 38)}px`;
  };
  const settle = () => {
    clearTimeout(intentTimer);
    intent = null;
  };
  const fail = error => {
    const text = labels().errors?.[error] || error || labels().failed || '';
    if (card.open()) card.fail(text);
    else localError = text;
  };
  // 需要应用侧完成的动作(保存 / 发送 / 丢弃)放进快照,由应用界面读走后回执。
  // 应用一直没回执(界面重载、崩溃)时恢复可操作,不把用户锁在半途。
  const emit = fields => {
    if (intent) return;
    localError = '';
    intent = {seq:++intentSequence, client:config.client || '', ...fields};
    clearTimeout(intentTimer);
    intentTimer = setTimeout(() => { settle(); fail(''); env.layout(); }, 15000);
    hideTip();
    env.layout();
  };
  // 批注层借走焦点前记住网页原来的焦点,用完先还回去再撤元素:焦点从批注层
  // 直接回到原元素,网页看不到自己失过焦。
  const borrowFocus = () => {
    const focused = rootDocument.activeElement;
    if (!previousFocus && focused && focused !== host && focused !== rootDocument.body) previousFocus = focused;
  };
  const returnFocus = () => {
    const back = previousFocus;
    previousFocus = null;
    if (rootDocument.activeElement !== host) return;
    if (back?.isConnected) back.focus({preventScroll:true});
    else shadow.activeElement?.blur();
  };
  const closeDialog = () => {
    if (!dialog) return;
    returnFocus();
    dialog.remove();
    dialog = null;
  };
  const openDialog = () => {
    const text = labels().discard || {};
    hideTip();
    env.dropHover();
    borrowFocus();
    const cancel = h('button', {type:'button', text:text.cancel, on:{click:closeDialog}});
    dialog = h('div', {class:'ace-annotation-dialog-layer'},
      h('div', {class:'ace-annotation-dialog', role:'alertdialog', 'aria-modal':'true', 'aria-label':text.title, tabindex:-1},
        h('h2', {text:text.title}),
        (text.lines || []).map(line => h('p', {text:line})),
        h('div', {class:'ace-annotation-dialog-actions'}, cancel,
          h('button', {type:'button', class:'is-danger', text:text.confirm, on:{click() {
            closeDialog();
            emit({type:'discard'});
          }}}))));
    layer.append(dialog);
    cancel.focus({preventScroll:true});
  };
  const buildBar = () => {
    const text = labels();
    bar?.root.remove();
    const tool = (label, name, on) => h('button', {type:'button', class:'ace-slide-btn', 'aria-label':label,
      on:{tip:() => ({label}), ...on}}, icon(name));
    const line = () => h('i', {class:'ace-slide-sep'});
    const count = h('span', {class:'ace-annotation-count', 'aria-live':'polite'});
    const grip = h('span', {class:'ace-annotation-grip', role:'button', 'aria-label':text.move, title:text.move,
      on:{drag:{
        start:() => { const at = box(bar.root); return {left:at.left, top:at.top}; },
        move:(from, x, y) => { barPosition = {left:from.left + x, top:from.top + y}; placeBar(); },
      }}}, icon('grip'));
    const hide = tool(text.hide, 'hide', {click:() => env.hideMarkers(!env.state().markersHidden)});
    const original = tool(text.original, 'original', {hold:enabled => env.setOriginal(enabled)});
    const discard = tool(text.discard?.action, 'discard', {click:openDialog});
    const note = h('span', {class:'ace-annotation-toolbar-note', text:text.note});
    const error = h('span', {class:'ace-annotation-toolbar-error', role:'alert'});
    const send = h('button', {type:'button', class:'ace-slide-btn ace-annotation-send',
      on:{tip:() => ({label:config.send_tip}), click:() => emit({type:'send'})}});
    const exit = tool(text.exit, 'exit', {click:() => env.exit()});
    bar = {root:h('div', {class:'ace-slide-float ace-annotation-toolbar', role:'toolbar', 'aria-label':text.toolbar, hidden:true},
      grip, count, line(), hide, original, discard, line(), note, error, send, exit),
    count, hide, original, discard, note, error, send, exit};
    layer.append(bar.root);
  };
  const placeBar = () => {
    if (!barPosition || !bar || bar.root.hidden) return;
    const size = frame();
    barPosition = {left:clamp(barPosition.left, 0, Math.max(0, size.width - bar.root.offsetWidth)),
      top:clamp(barPosition.top, 0, Math.max(0, size.height - bar.root.offsetHeight))};
    Object.assign(bar.root.style, {left:`${barPosition.left}px`, top:`${barPosition.top}px`, bottom:'auto', transform:'none'});
  };
  const syncBar = state => {
    if (!bar) return;
    const visible = state.active && !state.open && !state.selectionMode && !holdTimer;
    put(bar.root, 'hidden', !visible);
    if (!visible) {
      closeDialog();
      if (tipOwner && bar.root.contains(tipOwner)) hideTip();
      return;
    }
    const busy = !!intent;
    put(bar.count, 'textContent', config.count_label || '');
    attribute(bar.hide, 'aria-pressed', state.markersHidden);
    attribute(bar.original, 'aria-pressed', state.original);
    put(bar.hide, 'disabled', busy);
    put(bar.original, 'disabled', busy);
    put(bar.discard, 'disabled', busy || !config.can_discard);
    put(bar.exit, 'disabled', busy);
    const error = localError || config.send_error || '';
    // 出错原因说的是同一件事,有它就不用再提示一遍。
    put(bar.note, 'hidden', config.has_session !== false || !!error);
    put(bar.error, 'hidden', !error);
    put(bar.error, 'textContent', error);
    put(bar.error, 'title', error);
    put(bar.send, 'disabled', busy || !!config.sending || !config.can_send);
    put(bar.send, 'textContent', config.sending ? labels().sending || '' : config.send_label || '');
    attribute(bar.send, 'aria-label', config.send_tip || '');
    placeBar();
  };
)ACECHROME" R"ACECHROME(
  const card = createCard({env, h, svg, icon, colour, layer, shadow, frame, box, clamp, put, attribute, emit, hideTip,
    labels, busy:() => !!intent});
  const marks = createMarks({h, svg, colour, layer, frame, fit, put});
  const sync = () => {
    const state = env.state();
    if (!host.isConnected) raise();
    if (state.open && !card.open()) {
      hideTip();
      borrowFocus();
    }
    if (!state.open && card.open()) returnFocus();
    card.sync(state);
    marks.paint(env.view(), card.adjusting());
    syncBar(state);
    if (tipOwner && !layer.contains(tipOwner)) hideTip();
  };
  // ---- 置顶:网页自己的模态对话框 / popover 在浏览器顶层,普通 z-index 盖不过去 ----
  const raise = event => {
    const lost = !host.isConnected;
    if (event?.target === host || (!lost && !env.state().active) || typeof host.showPopover !== 'function') return;
    let modal = null;
    try { modal = [...rootDocument.querySelectorAll('dialog:modal')].pop() || null; } catch { /* 旧引擎不认 :modal */ }
    const parent = modal || rootDocument.documentElement;
    const moving = host.parentNode !== parent;
    let showing = false;
    try { showing = host.matches(':popover-open'); } catch { return; }
    if (!moving && showing && !event) return;
    if (moving && ++relocations > 200) return;
    const focused = shadow.activeElement || (moving && card.open() && layer.contains(lastFocus) ? lastFocus : null);
    const selection = focused && 'selectionStart' in focused ? [focused.selectionStart, focused.selectionEnd] : null;
    try {
      if (moving) parent.append(host);
      else if (showing) host.hidePopover();
      attribute(host, 'popover', 'manual');
      host.showPopover();
    } catch { /* 置顶失败时仍按 z-index 显示 */ }
    if (focused && shadow.activeElement !== focused) {
      focused.focus({preventScroll:true});
      if (selection?.[0] !== null) try { focused.setSelectionRange(...selection); } catch { /* 数字框没有选区 */ }
    }
    env.layout();
  };
  const opened = event => { if (event.target.localName !== 'details' && event.newState !== 'closed') raise(event); };
  const dialogs = new MutationObserver(records => {
    const changed = records.find(record => record.target.localName === 'dialog');
    if (changed) raise(changed);
  });
  dialogs.observe(rootDocument, {subtree:true, attributes:true, attributeFilter:['open']});
  // ---- 事件:批注层内的指针 / 键盘 / 焦点事件不外传给网页 ----
  const own = event => event.isTrusted && !env.dragging() && event.composedPath().includes(host);
  const point = event => shadow.elementFromPoint(event.clientX, event.clientY);
  const editable = node => !!node?.closest?.('input, textarea');
  const finishPointer = event => {
    if (drag?.pointerId === event.pointerId) drag = null;
    if (holding) {
      const node = holding;
      holding = null;
      if (node.hasPointerCapture?.(event.pointerId)) node.releasePointerCapture(event.pointerId);
      handlers.get(node).hold(false);
    }
  };
  const remember = () => { const node = shadow.activeElement; if (editable(node)) accepted.set(node, node.value); };
  const focusMoved = () => {
    const focused = shadow.activeElement;
    if (focused) lastFocus = focused;
    card.refresh();
    const node = owner(focused, 'tip');
    if (node && focused.matches(':focus-visible')) showTip(node);
    else if (tipOwner && !tipOwner.matches(':hover')) hideTip();
  };
  const listeners = {
    pointerdown(event) {
      const node = point(event);
      layer.classList.remove('is-keyboard');
      hideTip();
      card.pressed(node);
      pressed = owner(node, 'click');
      if (event.button !== 0) return;
      const grip = owner(node, 'drag');
      const hold = owner(node, 'hold');
      if (grip && !intent) {
        drag = {pointerId:event.pointerId, x:event.clientX, y:event.clientY, move:handlers.get(grip).drag.move,
          from:handlers.get(grip).drag.start()};
        grip.setPointerCapture?.(event.pointerId);
      } else if (hold && !hold.disabled) {
        holding = hold;
        // 捕获指针:移出按钮后还能收到移动事件,才能当场恢复。
        hold.setPointerCapture?.(event.pointerId);
        handlers.get(hold).hold(true);
      }
    },
    mousedown(event) {
      const node = point(event);
      // 点在工具条、下拉和空白处不挪焦点,光标留在正在输入的框里。
      if (!editable(node) && !(node?.closest('button') && node.closest('.ace-annotation-card, .ace-annotation-dialog'))) event.preventDefault();
    },
    pointermove(event) {
      if (drag?.pointerId === event.pointerId) {
        drag.move(drag.from, (event.clientX - drag.x) / scale, (event.clientY - drag.y) / scale);
        return;
      }
      env.dropHover();
      const node = point(event);
      if (holding && !holding.contains(node)) finishPointer(event);
      const target = owner(node, 'tip');
      if (target === tipOwner) return;
      if (target) showTip(target);
      else hideTip();
    },
    pointerup:finishPointer,
    pointercancel:finishPointer,
    click(event) {
      const node = owner(event.detail ? point(event) : shadow.activeElement, 'click');
      if (!node || node.disabled || node.closest('fieldset:disabled') || (event.detail && node !== pressed)) return;
      handlers.get(node).click(node);
    },
    contextmenu(event) { if (!editable(point(event))) event.preventDefault(); },
    wheel(event) {
      for (let node = point(event); node && node !== layer; node = node.parentElement) {
        if (node.scrollHeight > node.clientHeight && /auto|scroll/.test(getComputedStyle(node).overflowY)) return;
      }
      event.preventDefault();
    },
    keydown(event) {
      if (event.isComposing || event.keyCode === 229) return;
      layer.classList.add('is-keyboard');
      if (event.key === 'Escape') {
        event.preventDefault();
        env.escape();
        return;
      }
      const scope = dialog || (card.open() ? card.root() : null);
      if (event.key === 'Tab' && scope) {
        const focusable = [...scope.querySelectorAll('button, input, textarea')].filter(node =>
          !node.disabled && node.tabIndex >= 0 && !node.closest('fieldset:disabled') && node.getClientRects().length);
        const index = focusable.indexOf(shadow.activeElement);
        const edge = event.shiftKey ? index <= 0 : index === focusable.length - 1;
        if (!edge && index >= 0) return;
        event.preventDefault();
        focusable[event.shiftKey ? focusable.length - 1 : 0]?.focus();
        return;
      }
      if (dialog) { if (event.key === 'Enter' && event.repeat) event.preventDefault(); return; }
      if (card.open()) card.key(event);
      else if (event.key === 'Enter' && owner(shadow.activeElement, 'hold')) event.preventDefault();
    },
    focusin() { remember(); queueMicrotask(focusMoved); },
    focusout:() => queueMicrotask(focusMoved),
  };
  for (const type of ['mouseup', 'mousemove', 'mouseover', 'mouseout', 'pointerover', 'pointerout', 'dblclick', 'auxclick',
    'touchstart', 'touchmove', 'touchend', 'touchcancel', 'keyup', 'keypress', 'copy', 'cut', 'paste', 'dragstart',
    'selectstart', 'focus', 'blur']) listeners[type] = null;
  const focusTypes = new Set(['focus', 'blur', 'focusin', 'focusout']);
  let pressInside = false;
  let releaseInside = false;
  const intercept = event => {
    const inside = own(event);
    if (event.isTrusted && event.type === 'pointerdown') pressInside = inside;
    if (event.isTrusted && event.type === 'pointerup') releaseInside = inside;
    // 在批注层里按下、在网页上松开(拖选描述文字时常见),浏览器把 click 派给两者的
    // 公共祖先,也就是整个网页;那不是在选网页元素,不能因此取消草稿或另选目标。
    if (!inside && event.isTrusted && event.type === 'click' && event.detail && (pressInside || releaseInside)) {
      event.preventDefault();
      event.stopImmediatePropagation();
      return;
    }
    // 焦点在网页元素和批注层之间来回时,网页那一侧的 blur / focusout 也要拦下,
    // 否则网页的焦点陷阱会立刻把光标抢回去,下拉和对话框会当成点到了外面而关闭。
    if (!inside && !(event.isTrusted && focusTypes.has(event.type) && event.relatedTarget === host)) {
      if (event.type === 'pointermove' && event.isTrusted) {
        if (tipOwner && !drag) hideTip();
        marks.point(event.clientX, event.clientY);
      }
      return;
    }
    event.stopImmediatePropagation();
    listeners[event.type]?.(event);
  };
  for (const type of Object.keys(listeners)) globalThis.addEventListener(type, intercept, {capture:true, passive:false});
  globalThis.addEventListener('toggle', opened, true);
  // 输入类事件要先到输入框自己,到批注层边界为止。
  const contain = event => event.stopPropagation();
  const contained = ['beforeinput', 'input', 'change', 'compositionstart', 'compositionupdate', 'compositionend', 'select'];
  for (const type of contained) shadow.addEventListener(type, contain);
  shadow.addEventListener('focusin', () => { remember(); focusMoved(); });
  // 光标在批注层里时,网页脚本仍能用 document.execCommand 往光标处写字,而描述会被当成用户的
  // 原话交给模型。用户打字、输入法、粘贴、拖放、撤销都先有 beforeinput,execCommand 没有:
  // 对不上的改动当场还原。取色面板除外,它不走文字编辑。
  let typing = null;
  let typingTimer = 0;
  const typed = event => {
    clearTimeout(typingTimer);
    typing = event.isTrusted ? {node:event.target, type:event.inputType, data:event.data} : null;
    // 有的按键不产生改动(空框里按退格),这次许可不能留给后面的脚本。
    typingTimer = setTimeout(() => { typing = null; });
  };
  const edited = event => {
    const node = event.target;
    if (!editable(node) || node.type === 'color') return;
    const allowed = event.isTrusted && typing?.node === node && typing.type === event.inputType
      && (typing.data === null || event.data === null || typing.data === event.data);
    typing = null;
    if (allowed) { accepted.set(node, node.value); return; }
    event.stopImmediatePropagation();
    if (accepted.has(node) && node.value !== accepted.get(node)) node.value = accepted.get(node);
  };
  shadow.addEventListener('beforeinput', typed, true);
  shadow.addEventListener('input', edited, true);
  const sizes = new ResizeObserver(() => { hideTip(); card.closeMenu(); placeBar(); card.place(); });
  sizes.observe(layer);
  const configure = next => {
    const {result, captured, ...rest} = next || {};
    if (rest.client !== undefined && rest.client !== config.client) settle();
    Object.assign(config, rest);
    for (const [name, value] of Object.entries(rest.theme || {})) {
      if (/^--ace-[a-z0-9-]+$/.test(name)) layer.style.setProperty(name, String(value));
    }
    if (rest.font !== undefined) {
      layer.style.fontFamily = rest.font;
      layer.style.setProperty('--font-sans', rest.font);
    }
    if (rest.font_size !== undefined) layer.style.fontSize = rest.font_size;
    // 汉字字形按语言选字体;不标的话会跟着被批注网页的语言走。
    if (rest.lang !== undefined) attribute(layer, 'lang', rest.lang);
    if (rest.color_scheme !== undefined) layer.style.colorScheme = rest.color_scheme;
    if (rest.pixel_ratio !== undefined) resize();
    if (rest.labels || rest.icons) buildBar();
    if (rest.notes) marks.setNotes(rest.notes);
    if (captured) release();
    if (result && intent?.seq === result.seq) {
      settle();
      if (result.ok === false) fail(result.error);
    }
    raise();
  };
  const resize = () => {
    const ratio = Number(config.pixel_ratio) / globalThis.devicePixelRatio;
    const next = ratio > 0.25 && ratio < 4 && Math.abs(ratio - 1) > 0.02 ? ratio : 1;
    if (next === scale) return;
    scale = next;
    Object.assign(layer.style, scale === 1 ? {transform:'', width:'', height:''}
      : {transform:`scale(${scale})`, width:`${100 / scale}%`, height:`${100 / scale}%`});
  };
  const release = () => { clearTimeout(holdTimer); holdTimer = 0; };
  globalThis.addEventListener('resize', resize);
  return Object.freeze({
    configure, sync, settle,
    intent:() => intent,
    busy:() => !!intent,
    refresh:() => card.refresh(),
    pointed:() => marks.pointed(),
    leave:() => marks.leave(),
    // 保存后应用要截一张图:截完之前不露出工具条,免得它出现在图里。
    hold() { release(); holdTimer = setTimeout(() => { holdTimer = 0; env.layout(); }, 2500); },
    escape() {
      if (card.closeMenu()) return true;
      if (dialog) { closeDialog(); return true; }
      return !!intent;
    },
    dispose() {
      settle();
      release();
      sizes.disconnect();
      dialogs.disconnect();
      for (const type of Object.keys(listeners)) globalThis.removeEventListener(type, intercept, true);
      globalThis.removeEventListener('toggle', opened, true);
      globalThis.removeEventListener('resize', resize);
      card.dispose();
    },
  });
})
)ACECHROME";

} // namespace acecode::desktop
