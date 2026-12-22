// 在预览里就地改 Word 的段落(docs/documents.md)。
//
// 点进一段,那一段变成可输入的;离开、回车、换到别的段落就存。文字以 store.input 为准,页面上的那一段跟着它:
// 内容整份换过之后(格式变了、AI 改了别处)在新画出来的段落上接着打开,光标和选区照旧。
import { useCallback, useEffect, useLayoutEffect, useRef, useState } from 'react';
import { editingHistoryAction } from '../../lib/editingHistoryShortcuts.js';
import { isWindowsRedoKey } from '../../lib/htmlPageFrame.js';
import { isDismissShortcut, isMacShortcutHost } from '../../lib/shortcutBindings.js';
import { editProblemMessage } from '../../lib/documents/editProblems.js';
import { formatText, inputFor, joinParagraph, lockedReason, removeText } from '../../lib/documents/wordEdits.js';
import { numberOf, paragraphAt, paragraphElement, wordSelection, wordTarget } from '../../lib/documents/wordParagraphs.js';
import { matchedParagraph, objectCount, offsetAt, paragraphLength, pointAt, readParagraph, replaceText, writeParagraph } from '../../lib/documents/wordText.js';
import { documentWriting } from '../../lib/documents/useOpenedDocument.js';

const SAME_WORD_MS = 600;
const MAX_STEPS = 200;
const FORMAT_KEYS = { b: 'bold', i: 'italic', u: 'underline' };
const TOOLBAR = '.ace-document-format, .ace-slide-popover, .ace-slide-float';
const PICKED = 'ace-document-picked'; // 选中的文字自己标着时用的名字(::highlight)
const BUSY_FIELD = `input, textarea, ${TOOLBAR}`;
const EDGE = 4; // 光标离段落上下边多近算第一行、最后一行

const hex = (color) => {
  const parts = /^rgba?\((\d+), ?(\d+), ?(\d+)/.exec(color);
  return parts ? `#${parts.slice(1).map((part) => Number(part).toString(16).padStart(2, '0')).join('')}`.toUpperCase() : '#000000';
};

// 选中的文字现在的样子,给格式按钮用。
function lookOf(node, content) {
  const element = node.nodeType === 1 ? node : node.parentElement;
  const paragraph = paragraphAt(element);
  if (!paragraph) return null;
  const css = getComputedStyle(element);
  const align = getComputedStyle(paragraph).textAlign;
  let underline = false;
  for (let at = element; at && at !== paragraph.parentElement; at = at.parentElement) underline ||= getComputedStyle(at).textDecorationLine.includes('underline');
  return {
    bold: Number(css.fontWeight) >= 600, italic: css.fontStyle === 'italic', underline, color: hex(css.color),
    size: Math.round(Number.parseFloat(css.fontSize) * 1.5) / 2, // 像素换成磅,到半磅
    align: align === 'center' || align === 'right' || align === 'justify' ? align : 'left',
    style: content.paragraphs?.[numberOf(paragraph) - 1]?.style ?? content.styles?.find((style) => style.default)?.id ?? '',
  };
}

function caretFromPoint(x, y) {
  const spot = document.caretPositionFromPoint?.(x, y);
  if (spot) return [spot.offsetNode, spot.offset];
  const range = document.caretRangeFromPoint?.(x, y);
  return range ? [range.startContainer, range.startOffset] : null;
}

export function useWordEditing({ store, hostRef, frameRef, shellRef, editable, run, layout, onLayout, onUnplaced }) {
  // 只有事件里用得到的状态:可输入的那一段、它的撤销步骤、最近的选区。
  const live = useRef({ element: null, steps: [], step: 0, target: null, spots: null }).current;
  const [hint, setHint] = useState(null);
  const [look, setLook] = useState(null);
  const [picked, setPicked] = useState(null); // 选中的文字在 frame 里的 { center, top, bottom }
  const latest = useRef(null);
  latest.current = { store, editable, onLayout, onUnplaced };

  // 紧挨在一段下面的位置,出了可见范围就贴着边。
  const below = useCallback((element) => {
    const frame = frameRef.current.getBoundingClientRect();
    const box = element.getBoundingClientRect();
    return { left: Math.max(8, box.left - frame.left), top: Math.min(Math.max(8, box.bottom - frame.top + 4), frame.height - 40) };
  }, [frameRef]);
  const showHint = useCallback((text, element) => setHint({ text, ...below(element) }), [below]);
  useEffect(() => {
    if (!hint) return undefined;
    const timer = setTimeout(setHint, 4000, null);
    return () => clearTimeout(timer);
  }, [hint]);

  // ---- 可输入的那一段 --------------------------------------------------------------

  const caretOf = useCallback(() => {
    const selection = window.getSelection();
    const { element } = live;
    if (!element || !selection.rangeCount) return null;
    const range = selection.getRangeAt(0);
    if (!element.contains(range.startContainer) || !element.contains(range.endContainer)) return null;
    return [offsetAt(element, range.startContainer, range.startOffset), offsetAt(element, range.endContainer, range.endOffset)];
  }, [live]);

  const select = useCallback(([from, to]) => {
    const { element } = live;
    const length = paragraphLength(element);
    window.getSelection().setBaseAndExtent(...pointAt(element, Math.min(from, length)), ...pointAt(element, Math.min(to, length)));
  }, [live]);

  const snapshot = useCallback((caret) => ({
    nodes: [...live.element.childNodes].map((node) => node.cloneNode(true)), text: readParagraph(live.element), objects: objectCount(live.element), caret,
  }), [live]);

  // 让页面与 store.input 一致:该打开的打开,该关的关。
  const sync = useCallback(() => {
    const { store: { input, content, typing } } = latest.current;
    const next = input && content?.host ? matchedParagraph(content, input.paragraph) : null;
    const old = live.element;
    if (old !== next) {
      const focused = old && document.activeElement === old;
      live.element = next;
      for (const name of ['contenteditable', 'spellcheck', 'data-document-idle']) old?.removeAttribute(name);
      if (next) {
        const text = input.text.replaceAll('\n', '\v');
        writeParagraph(next, text);
        next.setAttribute('contenteditable', 'true');
        next.setAttribute('spellcheck', 'false');
        const active = document.activeElement; // 焦点在别的地方(字号框、对话框)时不抢
        if (!active || active === document.body || (shellRef.current.contains(active) && !active.closest(BUSY_FIELD))) {
          next.focus({ preventScroll: true });
          select(input.caret);
        }
      } else if (focused) shellRef.current?.focus({ preventScroll: true });
    }
    // 打开时、存过一次之后,撤销从现在的样子数起。
    if (live.element && (old !== next || live.original !== input.original)) {
      Object.assign(live, { steps: [snapshot(input.caret)], step: 0, original: input.original });
    }
    live.element?.toggleAttribute('data-document-idle', !typing);
  }, [live, select, shellRef, snapshot]);

  // 打开第 number 段。on 是用户点的地方,不能改时在它旁边说明原因。
  const open = useCallback((number, caret, on = null) => {
    const reason = lockedReason(store.content, number);
    if (reason) {
      if (on) showHint(reason, on);
      return;
    }
    setHint(null);
    store.openInput(inputFor(store.content, number, caret));
    sync();
  }, [showHint, store, sync]);

  const finish = useCallback(() => { if (store?.input) void run(() => store.save()); }, [run, store]);

  const restore = useCallback((step) => {
    if (step < 0 || step >= live.steps.length) return;
    const { nodes, text, caret } = live.steps[step];
    live.element.replaceChildren(...nodes.map((node) => node.cloneNode(true)));
    Object.assign(live, { step, kind: '' });
    select(caret);
    store.type(text, { caret });
    sync();
    latest.current.onLayout();
  }, [live, select, store, sync]);

  // 改过一下:记到 store 里,并留一步可以撤销。图片和脚注删掉就找不回来了,少了就退回去,返回 false。
  const changed = useCallback((kind = '') => {
    const { element } = live;
    if (objectCount(element) < live.steps[live.step].objects) {
      restore(live.step);
      showHint('图片和脚注不能在这里删除', element);
      return false;
    }
    const caret = caretOf() ?? [0, 0];
    const now = Date.now();
    const joins = kind && kind === live.kind && now - live.changedAt < SAME_WORD_MS && live.step > 0;
    live.steps.length = live.step + 1;
    if (joins) live.steps[live.step] = snapshot(caret);
    else {
      live.steps.push(snapshot(caret));
      if (live.steps.length > MAX_STEPS) live.steps.splice(1, 1); // 第一步是打开时的样子,留着
      live.step = live.steps.length - 1;
    }
    Object.assign(live, { kind, changedAt: now });
    store.type(readParagraph(element), { caret });
    sync();
    latest.current.onLayout();
    return true;
  }, [caretOf, live, restore, showHint, snapshot, store, sync]);

  // 在光标处写入 text,选中的文字换掉。有换行(\n)的把段落分开。
  const insert = useCallback((text) => {
    const caret = caretOf();
    if (!caret) return;
    const [from, to] = caret;
    const lines = text.split('\n');
    if (lines.length === 1 || to > from) {
      const first = lines.length === 1 ? text : '';
      replaceText(live.element, from, to, first);
      select([from + first.length, from + first.length]);
      if (!changed() || lines.length === 1) return;
    }
    const { paragraph } = store.input;
    const whole = readParagraph(live.element);
    store.type(whole.slice(0, from) + text + whole.slice(from));
    void run(() => store.save());
    const end = lines.at(-1).length;
    open(paragraph + lines.length - 1, [end, end]);
  }, [caretOf, changed, live, open, run, select, store]);

  // 把第 number 段接到前一段后面,光标停在接缝上。
  const join = useCallback((number) => {
    const { content, input } = store;
    const above = content.paragraphs[number - 2];
    const below = content.paragraphs[number - 1];
    if (!above || !below || String(above.cell) !== String(below.cell)) return;
    const other = input.paragraph === number ? number - 1 : number;
    const reason = lockedReason(content, other);
    if (reason) {
      showHint(reason, paragraphElement(content.host, other) ?? live.element);
      return;
    }
    if (above.text.length > paragraphLength(paragraphElement(content.host, number - 1)) && input.paragraph === number) {
      showHint('中间有分页符，请在 Word 里修改', live.element);
      return;
    }
    const seam = input.paragraph === number ? above.text.length : paragraphLength(live.element);
    const op = joinParagraph(content, number, store.typing ? input : null);
    store.input = null;
    void run(() => store.apply(op));
    open(number - 1, [seam, seam]);
  }, [live, open, run, showHint, store]);

  // 从第 number 段起往 step 的方向找一段能改的。
  const move = useCallback((step, caretIn) => {
    const { content, input } = store;
    let number = input.paragraph + step;
    while (content.paragraphs[number - 1] && lockedReason(content, number)) number += step;
    if (!content.paragraphs[number - 1]) return;
    finish();
    open(number, [0, 0]);
    if (!live.element) return;
    const caret = caretIn(live.element);
    select([caret, caret]);
    live.element.scrollIntoView({ block: 'nearest' });
  }, [finish, live, open, select, store]);

  // ---- 格式 ----------------------------------------------------------------------

  // 选中的地方:{ paragraph, to, match, start }。只有光标时是整段。
  const target = useCallback(() => {
    const selection = window.getSelection();
    const range = selection.rangeCount ? selection.getRangeAt(0) : null;
    if (!range || !hostRef.current?.contains(range.commonAncestorContainer)) return live.target;
    if (!range.collapsed && !/\S/.test(range.toString())) return null;
    if (range.collapsed) {
      const number = numberOf(paragraphAt(range.startContainer));
      return number ? { paragraph: number } : null;
    }
    return wordTarget(range);
  }, [hostRef, live]);

  const change = useCallback((edit) => {
    const place = target();
    if (!place) return;
    const { content, input } = store;
    for (let number = place.paragraph; number <= (place.to ?? place.paragraph); number += 1) {
      const reason = content.restricted || content.paragraphs[number - 1]?.locked === 'revision' ? lockedReason(content, number) : '';
      if (reason) {
        showHint(reason, paragraphElement(content.host, number) ?? shellRef.current);
        return;
      }
    }
    if (store.typing) { // 先存打的字,输入框留着
      const { paragraph } = input;
      const caret = caretOf() ?? input.caret;
      void run(() => store.save());
      open(paragraph, caret);
    }
    void run(() => store.apply(formatText(store.content, place, edit)));
  }, [caretOf, open, run, shellRef, showHint, store, target]);
  const format = useCallback((edit) => change({ action: 'format', ...edit }), [change]);
  const setStyle = useCallback((style) => change({ action: 'set_style', style }), [change]);

  // ---- 选中的文字 ------------------------------------------------------------------

  // 选区按段落和字数记着(live.spots),点到别处的输入框里、内容重画之后都还找得到。
  const pickedRange = useCallback(() => {
    const ends = live.spots?.map(({ number, offset }) => {
      const paragraph = paragraphElement(latest.current.store.content.host, number);
      return paragraph ? pointAt(paragraph, offset) : null;
    });
    if (!ends?.every(Boolean)) return null;
    const range = document.createRange();
    range.setStart(...ends[0]);
    range.setEnd(...ends[1]);
    return range;
  }, [live]);

  const reselect = useCallback(() => {
    const range = pickedRange();
    if (!range) return;
    (live.element ?? shellRef.current)?.focus({ preventScroll: true });
    window.getSelection().setBaseAndExtent(range.startContainer, range.startOffset, range.endContainer, range.endOffset);
  }, [live, pickedRange, shellRef]);

  useLayoutEffect(() => {
    const range = editable && look && !live.pressed ? pickedRange() : null;
    const frame = frameRef.current?.getBoundingClientRect();
    const rects = range && !range.collapsed
      ? [...range.getClientRects()].filter(({ width, height, top, bottom }) => width && height && bottom > frame.top && top < frame.bottom) : [];
    if (!rects.length) {
      setPicked(null);
      return;
    }
    setPicked({
      center: (Math.min(...rects.map(({ left }) => left)) + Math.max(...rects.map(({ right }) => right))) / 2 - frame.left,
      top: Math.max(0, Math.min(...rects.map(({ top }) => top)) - frame.top),
      bottom: Math.min(frame.height, Math.max(...rects.map(({ bottom }) => bottom)) - frame.top),
    });
  }, [editable, frameRef, layout, live, look, pickedRange, store?.generation, store?.patches]);

  // 光标去了别的输入框之后,选中的文字自己标着。返回取消的办法。
  const markPicked = useCallback(() => {
    const range = pickedRange();
    if (!range || !window.CSS?.highlights) return undefined;
    CSS.highlights.set(PICKED, new Highlight(range));
    return () => CSS.highlights.delete(PICKED);
  }, [pickedRange]);

  // 选中的地方,交给 documentAi.js。不能改时在旁边说明原因,返回 null。
  const pickedPlace = useCallback(() => {
    const place = target();
    if (!place || !live.spots) return null;
    const { content } = store;
    const { paragraph: first, to: last = first } = place;
    for (let number = first; number <= last; number += 1) {
      const reason = lockedReason(content, number);
      if (reason) {
        showHint(reason, paragraphElement(content.host, number) ?? shellRef.current);
        return null;
      }
    }
    const [from, to] = live.spots;
    const part = place.match && from.number === first && to.number === first && to.offset > from.offset;
    return { first, last, target: place, selected: part ? [from.offset, to.offset] : null };
  }, [live, shellRef, showHint, store, target]);

  // ---- 换内容前后 ------------------------------------------------------------------

  // replace 把新画好的内容放上去。选区按段落和字数记住,换完放回原处。
  const swap = useCallback((replace) => {
    const selection = window.getSelection();
    const { store: { input } } = latest.current;
    const caret = caretOf();
    if (caret && input) input.caret = caret;
    // 去点字号框时选区就不在正文里了,用记着的那个。
    const mine = selection.rangeCount > 0 && hostRef.current.contains(selection.getRangeAt(0).commonAncestorContainer);
    const kept = !input && (mine || selection.isCollapsed);
    live.element = null;
    replace();
    sync();
    const range = kept && !document.activeElement?.closest(BUSY_FIELD) ? pickedRange() : null;
    if (range) selection.setBaseAndExtent(range.startContainer, range.startOffset, range.endContainer, range.endOffset);
  }, [caretOf, hostRef, live, pickedRange, sync]);

  useLayoutEffect(() => { if (store?.status === 'ready' && hostRef.current.firstChild === store.content.host) sync(); });

  // 上次没存上的原因,跟着那一段走。
  const failure = store?.input?.problem;
  const [problem, setProblem] = useState(null);
  useLayoutEffect(() => {
    setProblem(failure && live.element ? { text: editProblemMessage(failure), ...below(live.element) } : null);
  }, [below, failure, layout, live, store?.generation]);

  // ---- 事件 ----------------------------------------------------------------------

  useEffect(() => {
    const host = hostRef.current;
    if (!editable || !host) return undefined;
    const inside = (event) => !!live.element && live.element.contains(event.target);

    // 按下时先不让输入:从正在改的段落拖出去,才选得到别的段落。松开以后再看选了什么。
    const onDown = (event) => {
      if (event.button !== 0) return;
      setHint(null);
      Object.assign(live, { pressed: true, pressedOn: event.target });
      live.element?.removeAttribute('contenteditable');
      setPicked(null);
      const selection = window.getSelection();
      if (event.detail === 1 && !event.shiftKey && !selection.isCollapsed) selection.removeAllRanges(); // 从选中的文字里起拖是重新选,不是拖走这段文字
    };
    const settle = (event) => {
      if (!live.pressed) return;
      const { clientX, clientY } = event;
      const on = live.pressedOn;
      Object.assign(live, { pressed: false, pressedOn: null });
      if (!host.isConnected) return;
      const selection = window.getSelection();
      if (!selection.rangeCount) { // 点在选中的文字上,浏览器只取消了选区
        const spot = caretFromPoint(clientX, clientY);
        if (spot) selection.collapse(...spot);
      }
      const range = selection.rangeCount ? selection.getRangeAt(0) : null;
      const page = on.closest?.('section') && !on.closest('a[href]:not([href=""])');
      const picked = range && host.contains(range.commonAncestorContainer) && (page || !range.collapsed) ? range : null;
      // 空段落里没有字,浏览器把光标放到旁边的段落去了,以点的地方为准。
      const place = !picked ? null
        : picked.collapsed ? { first: numberOf(paragraphAt(on) ?? paragraphAt(picked.startContainer)) } : wordSelection(picked);
      const single = place && (picked.collapsed || place.first === place.last);
      const paragraph = single ? paragraphElement(host, place.first) : null;
      if (paragraph && paragraph === live.element) {
        const caret = caretOf();
        paragraph.setAttribute('contenteditable', 'true');
        paragraph.focus({ preventScroll: true });
        if (caret) select(caret);
        return;
      }
      live.element?.setAttribute('contenteditable', 'true');
      finish();
      if (picked && !place) latest.current.onUnplaced(event); // 页眉、文本框里的文字没有编号
      if (!single) return;
      const ready = paragraph && !lockedReason(store.content, place.first);
      const ends = ready && [[picked.startContainer, picked.startOffset], [picked.endContainer, picked.endOffset]]
        .map(([node, offset]) => (paragraph.contains(node) ? offsetAt(paragraph, node, offset) : paragraphLength(paragraph)));
      open(place.first, ends || [0, 0], picked.collapsed ? on.closest('p') : null);
    };
    const release = (event) => {
      settle(event);
      live.read?.(); // 拖的时候没有放浮动条,松开以后再看
    };
    const onUp = (event) => { if (live.pressed) setTimeout(release, 0, event); }; // 点在选中的文字上,松开之后选区才收起来
    const onMove = (event) => { if (live.pressed && !(event.buttons & 1)) release(event); }; // 在窗口外面松开的
    const noDrag = (event) => event.preventDefault();

    const onBeforeInput = (event) => {
      if (!inside(event)) return;
      const { inputType: type } = event;
      if (type === 'insertParagraph') insert('\n');
      else if (type === 'insertLineBreak') insert('\v');
      else if (type === 'historyUndo') restore(live.step - 1);
      else if (type === 'historyRedo') restore(live.step + 1);
      else if (!/^format|FromDrop$|FromPaste|ByDrag$/.test(type)) return;
      event.preventDefault();
    };
    const onInput = (event) => { if (inside(event) && !live.composing) changed(event.inputType); };
    const onCompose = (event) => {
      if (!inside(event)) return;
      live.composing = event.type === 'compositionstart';
      if (!live.composing) changed();
    };
    const onPaste = (event) => {
      if (!inside(event)) return;
      event.preventDefault();
      event.stopPropagation();
      const text = event.clipboardData.getData('text/plain').replace(/\r\n?/g, '\n').replace(/\n$/, '');
      if (text) insert(text);
    };
    const onBlur = (event) => {
      if (event.target !== live.element || live.pressed || document.activeElement === live.element) return; // 切到别的程序时焦点没变
      if (!event.relatedTarget?.closest?.(TOOLBAR)) finish();
      else if (store.typing) { // 去点字号这类输入框:先存,输入框和选区留着
        const { paragraph, caret } = store.input;
        void run(() => store.save());
        open(paragraph, caret);
      }
    };

    host.addEventListener('mousedown', onDown, true);
    window.addEventListener('mouseup', onUp);
    window.addEventListener('mousemove', onMove);
    host.addEventListener('dragstart', noDrag);
    host.addEventListener('beforeinput', onBeforeInput);
    host.addEventListener('input', onInput);
    host.addEventListener('compositionstart', onCompose);
    host.addEventListener('compositionend', onCompose);
    host.addEventListener('paste', onPaste);
    host.addEventListener('focusout', onBlur);
    store.held = (own) => live.pressed || live.composing || (!own && documentWriting());
    return () => {
      host.removeEventListener('mousedown', onDown, true);
      window.removeEventListener('mouseup', onUp);
      window.removeEventListener('mousemove', onMove);
      host.removeEventListener('dragstart', noDrag);
      host.removeEventListener('beforeinput', onBeforeInput);
      host.removeEventListener('input', onInput);
      host.removeEventListener('compositionstart', onCompose);
      host.removeEventListener('compositionend', onCompose);
      host.removeEventListener('paste', onPaste);
      host.removeEventListener('focusout', onBlur);
      Object.assign(live, { pressed: false, composing: false });
      store.held = null;
    };
  }, [caretOf, changed, editable, finish, hostRef, insert, live, open, restore, run, select, store]);

  useEffect(() => {
    if (!editable) return undefined;
    let frame = 0;
    const read = () => {
      frame = 0;
      const selection = window.getSelection();
      const range = selection.rangeCount ? selection.getRangeAt(0) : null;
      if (!range || !hostRef.current) return;
      const within = range.commonAncestorContainer;
      if (!hostRef.current.contains(within)) {
        if ((within.nodeType === 1 ? within : within.parentElement)?.closest(TOOLBAR)) return;
        Object.assign(live, { target: null, spots: null });
        setLook(null);
        return;
      }
      live.target = target();
      live.spots = range.collapsed ? null : [[range.startContainer, range.startOffset], [range.endContainer, range.endOffset]].map(([node, offset]) => {
        const paragraph = paragraphAt(node);
        return { number: numberOf(paragraph), offset: paragraph ? offsetAt(paragraph, node, offset) : 0 };
      });
      const caret = caretOf();
      if (store.input && caret) store.input.caret = caret;
      let { startContainer: node } = range;
      if (!range.collapsed && node.nodeType === 3 && range.startOffset === node.data.length) { // 从前一截文字末尾起选的,看后一截
        const walker = document.createTreeWalker(paragraphAt(node) ?? node, NodeFilter.SHOW_TEXT);
        walker.currentNode = node;
        node = walker.nextNode() ?? node;
      }
      setLook(live.target ? lookOf(node, store.content) : null);
    };
    const schedule = () => { frame ||= requestAnimationFrame(read); };
    live.read = schedule;
    schedule();
    document.addEventListener('selectionchange', schedule);
    return () => {
      cancelAnimationFrame(frame);
      document.removeEventListener('selectionchange', schedule);
    };
  }, [caretOf, editable, hostRef, live, store, store?.generation, store?.patches, target]);

  // 光标碰到段落的边时换到旁边那一段。返回 true 表示已经处理。
  const onArrow = ({ key }) => {
    const { element } = live;
    const [from, to] = caretOf() ?? [];
    if (from !== to || from == null) return false;
    const length = paragraphLength(element);
    if (key === 'ArrowLeft' && from === 0) move(-1, (next) => (next ? paragraphLength(next) : 0));
    else if (key === 'ArrowRight' && from === length) move(1, () => 0);
    else if (key === 'ArrowUp' || key === 'ArrowDown') {
      const box = element.getBoundingClientRect();
      const spot = window.getSelection().getRangeAt(0).getClientRects()[0] ?? box;
      const up = key === 'ArrowUp';
      if (length && (up ? spot.top - box.top > spot.height / 2 + EDGE : box.bottom - spot.bottom > spot.height / 2 + EDGE)) return false;
      move(up ? -1 : 1, (next) => {
        const area = next?.getBoundingClientRect();
        const point = area && caretFromPoint(spot.left, up ? area.bottom - EDGE : area.top + EDGE);
        return point && next.contains(point[0]) ? offsetAt(next, ...point) : up && next ? paragraphLength(next) : 0;
      });
    } else return false;
    return true;
  };

  // 选中了几段,按删除键。
  const removeSelected = () => {
    const range = window.getSelection().getRangeAt(0);
    const place = wordSelection(range);
    if (!place || place.first === place.last) return false;
    const { content } = store;
    for (let number = place.first; number <= place.last; number += 1) {
      const reason = lockedReason(content, number);
      if (reason) {
        showHint(reason, paragraphElement(content.host, number) ?? shellRef.current);
        return true;
      }
    }
    const [first, last] = [paragraphElement(content.host, place.first), paragraphElement(content.host, place.last)];
    const start = first.contains(range.startContainer) ? offsetAt(first, range.startContainer, range.startOffset) : 0;
    const ends = last.contains(range.endContainer);
    const end = ends ? offsetAt(last, range.endContainer, range.endOffset) : paragraphLength(last);
    void run(async () => {
      const problem = await store.apply(removeText(content, { first: place.first, last: place.last, start, end, whole: !ends }));
      if (!problem) open(place.first, [start, start]);
      return problem;
    });
    return true;
  };

  const onKeyDown = (event) => {
    if (!editable || event.defaultPrevented) return;
    if (event.nativeEvent.isComposing || event.keyCode === 229) return;
    const { key } = event;
    const command = event.ctrlKey || event.metaKey;
    const typing = inputHas(live.element, event.target);
    const name = command && !event.altKey && !event.shiftKey && FORMAT_KEYS[key.toLowerCase()];
    let handled = true;
    if (name && (typing || event.target === shellRef.current)) format({ [name]: !look?.[name] });
    else if (!typing) {
      handled = event.target === shellRef.current && window.getSelection().rangeCount > 0
        && (key === 'Delete' || key === 'Backspace' ? removeSelected() : isDismissShortcut(event) && !!live.spots);
      if (handled && isDismissShortcut(event)) unpick();
    } else if (isDismissShortcut(event)) {
      if (live.steps[0].text === store.input.original) restore(0);
      else store.content.stale = true; // 上次没存上的字,重画一遍才去得掉
      store.dropInput();
      sync();
      unpick();
    } else if (store.typing && editingHistoryAction(event.nativeEvent) === 'undo') restore(live.step - 1);
    else if (store.typing && (editingHistoryAction(event.nativeEvent) || isWindowsRedoKey(event.nativeEvent, isMacShortcutHost()))) restore(live.step + 1);
    else if (command || event.altKey) handled = false;
    else if (key === 'Tab') {
      const cell = String(store.content.paragraphs[store.input.paragraph - 1].cell);
      if (cell === 'undefined') insert('\t');
      else {
        const step = event.shiftKey ? -1 : 1; // 表格里换到旁边的格子
        let at = store.input.paragraph;
        while (String(store.content.paragraphs[at - 1]?.cell) === cell) at += step;
        if (store.content.paragraphs[at - 1]?.cell && !lockedReason(store.content, at)) {
          finish();
          open(at, [0, store.content.paragraphs[at - 1].text.length]);
        }
      }
    } else if (key === 'Backspace' || key === 'Delete') {
      const [from, to] = caretOf() ?? [];
      const edge = key === 'Backspace' ? 0 : paragraphLength(live.element);
      handled = from === to && from === edge;
      if (handled) join(store.input.paragraph + (key === 'Delete' ? 1 : 0));
    } else handled = !event.shiftKey && onArrow(event);
    if (!handled) return;
    event.preventDefault();
    event.stopPropagation();
  };

  return { hint, problem, look, picked, format, setStyle, swap, onKeyDown, reselect, markPicked, pickedPlace };
}

const inputHas = (element, target) => !!element && element.contains(target);

function unpick() {
  const selection = window.getSelection();
  if (selection.rangeCount) selection.collapseToStart();
}
