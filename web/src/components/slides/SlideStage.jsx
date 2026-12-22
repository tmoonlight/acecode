// 画布:画当前页,负责选中、拖动、缩放、框选和改字。
//
// 页面内容由引擎画在 canvas 上,选框、参考线、光标画在上面一层 svg 里。改字时字也由引擎画,
// 一个看不见的输入框跟着光标走,只负责接键盘和输入法;这样换行和存盘后的样子一致。
import { useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import { isDismissShortcut } from '../../lib/shortcutBindings.js';
import { rectBounds, rectContains, resizeRect, scaleRectInBox, shapeRect, unionRects } from '../../lib/slides/geometry.js';
import {
  caretX, emptyPlaceholders, isWithin, layerOf, lineForPosition, positionAtPoint, selectionRects, textBoxesOf, verticalPosition,
} from '../../lib/slides/frame.js';
import { canRotate, rotate, selectedMember } from '../../lib/slides/actions.js';
import { snapMove, snapResize } from '../../lib/slides/snapping.js';
import { stepCharacter, stepWord, wordAt } from '../../lib/slides/text.js';
import { useLatest } from './SlideControls.jsx';
import { SlideCrop } from './SlideCrop.jsx';
import { SlideToolbar } from './SlideToolbar.jsx';

const HANDLES = Object.freeze([
  ['nw', 0, 0], ['n', 0.5, 0], ['ne', 1, 0], ['e', 1, 0.5], ['se', 1, 1], ['s', 0.5, 1], ['sw', 0, 1], ['w', 0, 0.5],
]);
const HANDLE_ANGLE = Object.freeze({ n: 0, ne: 45, e: 90, se: 135, s: 180, sw: 225, w: 270, nw: 315 });
const RESIZE_CURSORS = ['ns-resize', 'nesw-resize', 'ew-resize', 'nwse-resize'];
const HANDLE_SIZE = 8;
const ROTATE_DISTANCE = 24;
const ROTATE_SNAP_DEG = 15;
const DRAG_THRESHOLD_PX = 3;
const SNAP_PX = 6;
export const MIN_ZOOM = 0.25;
export const MAX_ZOOM = 5;

const resizeCursor = (handle, rotation) => RESIZE_CURSORS[Math.round(((HANDLE_ANGLE[handle] + rotation) % 180) / 45) % 4];
const isLine = (shape) => shape.geometry === 'line' || /connector/i.test(shape.geometry || '');

// 拖动引擎改不了的东西(旋转、组合成员)时,把它单独画成一层跟着走,松手才真正去改。
function DragGhost({ store, frame, shapeId, rect, from, scale }) {
  const ref = useRef(null);
  const layer = useMemo(() => layerOf(frame, (id) => isWithin(id, shapeId)), [frame, shapeId]);
  useLayoutEffect(() => { void store.deck.paint(ref.current, layer, scale, { transparent: true }); }, [layer, scale, store]);
  const transform = [
    `translate(${(rect.x + rect.w / 2 - from.x - from.w / 2) * scale}px, ${(rect.y + rect.h / 2 - from.y - from.h / 2) * scale}px)`,
    `rotate(${rect.rot - from.rot}deg)`,
    `scale(${rect.w / Math.max(1, from.w)}, ${rect.h / Math.max(1, from.h)})`,
  ].join(' ');
  const origin = `${(from.x + from.w / 2) * scale}px ${(from.y + from.h / 2) * scale}px`;
  return <canvas ref={ref} width={1} height={1} aria-hidden="true" className="ace-slide-ghost" style={{ transform, transformOrigin: origin }} />;
}

export function SlideStage({ store, zoom, onZoomChange, asking, onAskingChange, onAsk, onQuote, cropping, onCroppingChange, onEditChart, onReplacePicture, pins = [] }) {
  const hostRef = useRef(null);
  const pageRef = useRef(null);
  const canvasRef = useRef(null);
  const inputRef = useRef(null);
  const dragRef = useRef(null);
  const composingRef = useRef(null); // 输入法正在组的那段 { at, length }
  const goalXRef = useRef(null); // 连续按上下键时保持的横向位置
  const [size, setSize] = useState({ w: 0, h: 0 });
  const [live, setLive] = useState(null); // 拖动中的参考线、框选框、尺寸
  const [hoverId, setHoverId] = useState('');

  const review = store.review?.slideId === store.slide.id ? store.review : null;
  // 看「修改前」时画的是换内容之前的那一份,只能看不能改;那时还没有这一页就是空白。
  const view = store.view();
  const viewingOld = view.deck !== store.deck;
  const frame = view.frame ?? store.frame();
  const locked = !!review || viewingOld || !!cropping;
  const fit = size.w ? Math.max(0.05, Math.min((size.w - 48) / frame.width, (size.h - 96) / frame.height)) : 0;
  const scale = fit * zoom;
  const { editing } = store;
  const box = editing ? textBoxesOf(frame).find((item) => item.storyId === editing.storyId) : null;
  const line = box ? lineForPosition(box, editing.focus) : null;
  const caret = line
    ? { x: caretX(line, editing.focus), y: line.y, h: line.height }
    : { x: (box?.x ?? 0) + 8, y: (box?.y ?? 0) + 4, h: 24 };
  const px = (value) => value * scale;
  const single = store.selectedShapes.length === 1 ? store.selectedShapes[0] : null;

  // 正在拖或正在裁剪的那个对象单独画在上面,底下这层先不画它。内容换过之后底下已经是改好的样子,照常全画。
  const ghost = live?.ghost ? { rect: live.ghost, ...(live.settling ?? dragRef.current?.ghost) } : null;
  const cropRef = useRef(null);
  if (!cropping) cropRef.current = null;
  else if (single) cropRef.current ??= { id: single.id, frame, shape: single };
  const lifted = cropRef.current ?? ghost;
  const liftedId = lifted?.frame === frame ? lifted.id : '';
  const paintedRef = useRef(null);
  // 等改好并画出来再撤掉上面那层,不会闪回原来的样子。
  const settle = (done, close) => {
    Promise.resolve(done).finally(() => setTimeout(() => Promise.resolve(paintedRef.current).finally(close), 0));
  };

  useLayoutEffect(() => {
    const observer = new ResizeObserver(([entry]) => setSize({ w: entry.contentRect.width, h: entry.contentRect.height }));
    observer.observe(hostRef.current);
    return () => observer.disconnect();
  }, []);

  useLayoutEffect(() => {
    if (!scale) return;
    const shown = view.frame ?? { ...frame, background: null, primitives: [] };
    paintedRef.current = view.deck.paint(canvasRef.current, liftedId
      ? { ...shown, primitives: shown.primitives.filter((item) => !isWithin(item.shapeId ?? '', liftedId)) } : shown, scale);
  }, [frame, liftedId, scale, view.deck, view.frame]);

  const latestZoom = useLatest(onZoomChange);
  useEffect(() => {
    const host = hostRef.current;
    const onWheel = (event) => {
      if (!event.ctrlKey && !event.metaKey) return;
      event.preventDefault();
      event.stopPropagation();
      latestZoom.current((value) => Math.min(MAX_ZOOM, Math.max(MIN_ZOOM, value * Math.exp(-event.deltaY / 400))));
    };
    host.addEventListener('wheel', onWheel, { passive: false });
    return () => host.removeEventListener('wheel', onWheel);
  }, [latestZoom]);

  const editingStory = editing?.storyId ?? '';
  useEffect(() => {
    if (editingStory) inputRef.current?.focus({ preventScroll: true });
    else if (hostRef.current?.contains(document.activeElement)) hostRef.current.focus({ preventScroll: true });
  }, [editingStory]);

  const pointOf = (event) => {
    const rect = canvasRef.current.getBoundingClientRect();
    return { x: (event.clientX - rect.left) / scale, y: (event.clientY - rect.top) / scale };
  };

  // 点中了什么:{ shapeId, storyId?, position? }。表格要细分到单元格;细线按外框放宽几个像素。
  const hitAt = (point) => {
    const hit = store.deck.hitTest(store.slideIndex, point.x, point.y);
    if (hit?.kind === 'text') return hit;
    if (hit) {
      const cell = textBoxesOf(frame).find((item) => item.shapeId === hit.shapeId && item.storyId.includes(':table:')
        && point.x >= item.x && point.x <= item.x + item.w && point.y >= item.y && point.y <= item.y + item.h);
      return cell ? { shapeId: hit.shapeId, storyId: cell.storyId, position: positionAtPoint(cell, point) } : hit;
    }
    const slack = 4 / scale;
    const near = [...store.slide.shapes].reverse().find((shape) => {
      if (shape.kind === 'shape' && !isLine(shape)) return false;
      const b = rectBounds(shapeRect(shape));
      return point.x >= b.x - slack && point.x <= b.x + b.w + slack && point.y >= b.y - slack && point.y <= b.y + b.h + slack;
    });
    return near ? { shapeId: near.id } : null;
  };
  const prompts = store.editable && !review && !viewingOld && !cropping ? emptyPlaceholders(store.slide, frame) : [];
  const otherBounds = (ids) => store.slide.shapes.filter((shape) => !ids.includes(shape.id)).map((shape) => rectBounds(shapeRect(shape)));

  const onPointerDown = (event) => {
    if (event.button !== 0 || locked || store.busy) return;
    const point = pointOf(event);
    const handle = event.target.dataset?.handle;
    const hit = handle ? null : hitAt(point);
    event.preventDefault();
    event.currentTarget.setPointerCapture(event.pointerId);
    if (asking) onAskingChange('');
    if (box && hit?.storyId === editing.storyId) {
      goalXRef.current = null;
      store.moveCaret(positionAtPoint(box, point), event.shiftKey);
      dragRef.current = { kind: 'text' };
      inputRef.current?.focus({ preventScroll: true });
      return;
    }
    const member = selectedMember(store);
    if (handle === 'rotate') {
      const [[id, rect]] = store.selectedRects();
      dragRef.current = { kind: 'rotate', point, ghost: { id, from: rect, frame } };
    } else if (handle) {
      const items = store.selectedRects();
      dragRef.current = {
        kind: 'resize', handle, point, items, ghost: member && { id: member.id, from: items[0][1], frame },
        box: items.length > 1 ? { ...unionRects(items.map(([, rect]) => rectBounds(rect))), rot: 0 } : items[0][1],
      };
    } else if (hit) {
      const top = store.topShapeId(hit.shapeId);
      const onMember = member && isWithin(hit.shapeId, member.id);
      // 组合已经选中时再点一下(没有拖动),选中点到的那个成员。
      const inner = top !== hit.shapeId && !onMember && (store.selection.includes(top) || (member && isWithin(member.id, top)))
        ? hit.shapeId : '';
      const id = onMember ? member.id : top;
      if (event.shiftKey || event.ctrlKey || event.metaKey) {
        store.select(store.selection.includes(id) ? store.selection.filter((item) => item !== id) : [...store.selection, id]);
      } else if (!store.selection.includes(id) || editing) {
        store.select([id]);
      }
      const items = store.selectedRects();
      const prompt = !event.shiftKey && !event.ctrlKey && !event.metaKey && prompts.find((item) => item.shape.id === id)?.shape;
      dragRef.current = store.editable ? { kind: 'move', point, items, inner, prompt, ghost: onMember && { id, from: items[0][1], frame } } : null;
    } else {
      dragRef.current = { kind: 'marquee', point, base: event.shiftKey ? store.selection : [] };
      if (!event.shiftKey) store.select([]);
    }
    hostRef.current.focus({ preventScroll: true });
  };

  const onPointerMove = (event) => {
    const drag = dragRef.current;
    const point = pointOf(event);
    if (!drag) {
      const hit = locked || event.target.dataset?.handle ? null : hitAt(point);
      const id = hit ? store.topShapeId(hit.shapeId) : '';
      if (id !== hoverId) setHoverId(id);
      return;
    }
    if (drag.kind === 'text') {
      if (box) store.moveCaret(positionAtPoint(box, point), true);
      return;
    }
    let dx = point.x - drag.point.x;
    let dy = point.y - drag.point.y;
    if (!drag.started) {
      if (Math.hypot(dx, dy) * scale < DRAG_THRESHOLD_PX) return;
      drag.started = true;
      store.hold = true;
      if (drag.items && !drag.ghost) store.deck.handle.addUndoBoundary();
    }
    if (drag.kind === 'rotate') {
      const { from } = drag.ghost;
      const center = { x: from.x + from.w / 2, y: from.y + from.h / 2 };
      const angle = Math.atan2(point.y - center.y, point.x - center.x) * 180 / Math.PI - 90; // 手柄在下方
      const step = event.shiftKey ? ROTATE_SNAP_DEG : 1;
      const turned = (Math.round(angle / step) * step + 360) % 360;
      // 接近水平、竖直时贴上去。
      const square = Math.round(turned / 90) * 90;
      setLive({ ghost: { ...from, rot: Math.abs(turned - square) <= 2 && !event.altKey ? square % 360 : turned } });
      return;
    }
    if (drag.kind === 'marquee') {
      const area = { x: Math.min(point.x, drag.point.x), y: Math.min(point.y, drag.point.y), w: Math.abs(dx), h: Math.abs(dy) };
      const inside = store.slide.shapes.filter((shape) => rectContains(area, rectBounds(shapeRect(shape)))).map((shape) => shape.id);
      setLive({ marquee: area });
      store.select([...new Set([...drag.base, ...inside])]);
      return;
    }
    const page = store.pageRect();
    const tolerance = event.altKey ? -1 : SNAP_PX / scale; // 按住 Alt 不吸附
    const others = otherBounds(drag.items.map(([id]) => id));
    if (drag.kind === 'move') {
      if (event.shiftKey) { // 只沿一个方向移动
        if (Math.abs(dx) > Math.abs(dy)) dy = 0;
        else dx = 0;
      }
      const start = unionRects(drag.items.map(([, rect]) => rectBounds(rect)));
      const snap = snapMove({ ...start, x: start.x + dx, y: start.y + dy }, others, page, tolerance);
      const mx = dx + (event.shiftKey && !dx ? 0 : snap.dx);
      const my = dy + (event.shiftKey && !dy ? 0 : snap.dy);
      if (drag.ghost) {
        const { from } = drag.ghost;
        setLive({ lines: snap.lines, gaps: snap.gaps, ghost: { ...from, x: from.x + mx, y: from.y + my } });
        return;
      }
      store.setRects(drag.items.map(([id, rect]) => [id, { ...rect, x: rect.x + mx, y: rect.y + my }]), { boundary: false });
      setLive({ lines: snap.lines, gaps: snap.gaps });
      return;
    }
    const snap = drag.box.rot ? { dx, dy, lines: [] } : snapResize(drag.box, drag.handle, dx, dy, others, page, tolerance);
    const keepRatioByDefault = store.selectedShapes.some((shape) => shape.kind === 'picture' || shape.aspectRatioLocked);
    const next = resizeRect(drag.box, drag.handle, snap.dx, snap.dy, {
      keepRatio: event.shiftKey !== keepRatioByDefault, fromCenter: event.ctrlKey || event.metaKey,
    });
    if (drag.ghost) {
      setLive({ lines: snap.lines, size: next, ghost: next });
      return;
    }
    store.setRects(drag.items.length === 1
      ? [[drag.items[0][0], next]]
      : drag.items.map(([id, rect]) => [id, scaleRectInBox(rect, drag.box, next)]), { boundary: false });
    setLive({ lines: snap.lines, size: next });
  };

  const finishDrag = () => {
    const drag = dragRef.current;
    dragRef.current = null;
    store.hold = false;
    if (drag?.ghost && drag.started && live?.ghost) {
      const done = drag.kind === 'rotate' ? rotate(store, live.ghost.rot) : store.setRects([[drag.ghost.id, live.ghost]]);
      setLive({ ghost: live.ghost, settling: drag.ghost });
      settle(done, () => setLive(null));
      return;
    }
    setLive(null);
    if (drag?.started && drag.items) store.deck.handle.addUndoBoundary();
    else if (drag && !drag.started && drag.inner) store.select([drag.inner]);
    else if (drag && !drag.started && drag.prompt) {
      if (drag.prompt.placeholder.placeholderType === 'pic') onReplacePicture();
      else store.startTextEdit(drag.prompt.id);
    }
  };
  const cancelDrag = () => {
    const drag = dragRef.current;
    if (!drag) return false;
    if (drag.ghost) {
      dragRef.current = null;
      store.hold = false;
      setLive(null);
      return true;
    }
    if (drag.started && drag.items) store.setRects(drag.items, { boundary: false });
    finishDrag();
    return true;
  };

  const onDoubleClick = (event) => {
    if (locked || store.busy) return;
    const point = pointOf(event);
    const hit = hitAt(point);
    if (!hit) return;
    if (box && hit.storyId === editing.storyId) {
      const [from, to] = wordAt(store.textOf(editing.storyId), positionAtPoint(box, point));
      store.selectText(from, to);
      return;
    }
    if (!hit.storyId && store.slide.shapes.find((shape) => shape.id === hit.shapeId)?.kind === 'picture') {
      onCroppingChange(true);
      return;
    }
    const storyId = hit.storyId ?? textBoxesOf(frame).find((item) => item.shapeId === hit.shapeId)?.storyId;
    if (storyId) store.startTextEdit(hit.shapeId, { storyId, position: hit.position ?? store.textOf(storyId).length });
  };

  // ---- 改字 ----------------------------------------------------------------------

  const onTextKeyDown = (event) => {
    if (event.nativeEvent.isComposing || event.keyCode === 229 || !box) return;
    const command = event.ctrlKey || event.metaKey;
    const text = store.textOf(editing.storyId);
    const { anchor, focus } = editing;
    const go = (position) => store.moveCaret(position, event.shiftKey);
    const vertical = event.key === 'ArrowUp' || event.key === 'ArrowDown';
    if (!vertical) goalXRef.current = null;
    if (isDismissShortcut(event)) store.endTextEdit();
    else if (event.key === 'ArrowLeft' || event.key === 'ArrowRight') {
      const direction = event.key === 'ArrowLeft' ? -1 : 1;
      if (!event.shiftKey && anchor !== focus) go(direction < 0 ? Math.min(anchor, focus) : Math.max(anchor, focus));
      else go(command || event.altKey ? stepWord(text, focus, direction) : stepCharacter(text, focus, direction));
    } else if (vertical) {
      const direction = event.key === 'ArrowUp' ? -1 : 1;
      goalXRef.current ??= caret.x;
      go(verticalPosition(box, line, goalXRef.current, direction) ?? (direction < 0 ? 0 : text.length));
    } else if (event.key === 'Home') go(command ? 0 : line?.start ?? 0);
    else if (event.key === 'End') go(command ? text.length : line?.end ?? text.length);
    else if (event.key === 'Enter' && !command) store.typeText('\n');
    else if (event.key === 'Backspace') store.eraseText(-1, { word: command || event.altKey });
    else if (event.key === 'Delete') store.eraseText(1, { word: command || event.altKey });
    else if (command && event.code === 'KeyA') store.selectText(0, text.length);
    else if (!command) {
      event.stopPropagation(); // 普通字符交给输入框,不让外层当成快捷键
      return;
    } else return; // Ctrl+B / Z 这类由编辑器外层处理
    event.preventDefault();
    event.stopPropagation();
  };

  // 组字过程中把拼音 / 候选字实时换进文字里,上屏时就是最后一次替换。
  const updateComposition = (text, done) => {
    const composing = composingRef.current;
    if (!composing || !store.editing) return;
    store.editing = { ...store.editing, anchor: composing.at, focus: composing.at + composing.length };
    store.typeText(text, { composing: true });
    composing.length = text.length;
    if (done) composingRef.current = null;
    store.selectText(composing.at + text.length, composing.at + text.length);
  };
  const onClipboard = (cut) => (event) => {
    const from = Math.min(editing.anchor, editing.focus);
    const to = Math.max(editing.anchor, editing.focus);
    event.preventDefault();
    if (from === to) return;
    event.clipboardData.setData('text/plain', store.textOf(editing.storyId).slice(from, to));
    if (cut) store.typeText('');
  };

  // ---- 叠在页面上的图形 --------------------------------------------------------------

  const rotation = (rect) => (rect.rot ? `rotate(${rect.rot} ${px(rect.x + rect.w / 2)} ${px(rect.y + rect.h / 2)})` : undefined);
  const outline = (rect, className, key) => (
    <rect key={key} className={className} x={px(rect.x)} y={px(rect.y)} width={px(rect.w)} height={px(rect.h)} transform={rotation(rect)} />
  );
  const selected = review || viewingOld ? [] : store.selectedRects().map(([, rect]) => rect);
  const selectionBox = selected.length > 1 ? { ...unionRects(selected.map(rectBounds)), rot: 0 } : selected[0] ?? null;
  const hovered = !live && !locked && hoverId && !store.selection.includes(hoverId)
    ? store.slide.shapes.find((shape) => shape.id === hoverId) : null;
  const working = store.aiJob?.slideId === store.slide.id
    ? store.slide.shapes.filter((shape) => store.aiJob.shapeIds.includes(shape.id)).map(shapeRect) : [];
  const changed = review?.showAfter
    ? (review.diff.shapeChanges ?? []).map((change) => review.diff.snapshot.slides
      .find((slide) => slide.id === review.slideId)?.shapes.find((shape) => shape.id === change.shapeId))
      .filter(Boolean).map(shapeRect)
    : [];
  const composingLine = composingRef.current && box ? lineForPosition(box, composingRef.current.at) : null;
  const anchorBounds = selectionBox && rectBounds(selectionBox);
  const visibleHandles = selectionBox ? HANDLES.filter(([name]) => name.length === 2
    || (/[ns]/.test(name) ? px(selectionBox.w) > 26 : px(selectionBox.h) > 26)) : [];

  return (
    <div ref={hostRef} className="ace-slide-stage" tabIndex={-1} data-slide-stage="true"
      onKeyDown={(event) => {
        if (isDismissShortcut(event) && cancelDrag()) { event.preventDefault(); event.stopPropagation(); }
      }}>
      <div className="ace-slide-stage-inner">
        <div ref={pageRef} className="ace-slide-page" style={{ width: px(frame.width), height: px(frame.height) }}>
          <canvas ref={canvasRef} width={1} height={1} role="img" aria-label={`第 ${store.slideIndex + 1} 页`} />
          <svg className="ace-slide-overlay" width={px(frame.width)} height={px(frame.height)}
            data-cursor={!store.editable ? undefined : editing && hoverId === store.selection[0] ? 'text' : hoverId ? 'move' : undefined}
            onPointerDown={store.editable ? onPointerDown : undefined} onPointerMove={store.editable ? onPointerMove : undefined}
            onPointerUp={finishDrag} onPointerCancel={cancelDrag} onPointerLeave={() => setHoverId('')}
            onDoubleClick={store.editable ? onDoubleClick : undefined}>
            <rect width="100%" height="100%" fill="transparent" />
            {prompts.map((item) => outline(shapeRect(item.shape), 'is-empty', item.shape.id))}
            {prompts.filter((item) => !editing || !store.selection.includes(item.shape.id)).map((item) => (
              <text key={item.shape.id} className="is-prompt" x={px(item.x)} y={px(item.y)} fontSize={px(item.size)} textAnchor={item.anchor}>{item.text}</text>
            ))}
            {hovered && outline(shapeRect(hovered), 'is-hover')}
            {working.map((rect, i) => outline(rect, 'is-working', i))}
            {changed.map((rect, i) => outline(rect, 'is-changed', i))}
            {selected.length > 1 && selected.map((rect, i) => outline(rect, 'is-member', i))}
            {selectionBox && !cropping && outline(ghost?.rect ?? selectionBox, editing ? 'is-selected is-editing' : 'is-selected')}
            {selectionBox && single && canRotate(single) && !selectedMember(store) && !live && !editing && !cropping && (
              <g transform={rotation(selectionBox)}>
                <line className="is-stem" x1={px(selectionBox.x + selectionBox.w / 2)} x2={px(selectionBox.x + selectionBox.w / 2)}
                  y1={px(selectionBox.y + selectionBox.h)} y2={px(selectionBox.y + selectionBox.h) + ROTATE_DISTANCE} />
                <circle data-handle="rotate" className="is-handle is-rotate" r={5.5}
                  cx={px(selectionBox.x + selectionBox.w / 2)} cy={px(selectionBox.y + selectionBox.h) + ROTATE_DISTANCE} />
              </g>
            )}
            {selectionBox && !live && !cropping && (
              <g transform={rotation(selectionBox)}>
                {visibleHandles.map(([name, fx, fy]) => (
                  <rect key={name} data-handle={name} className="is-handle" rx={2} width={HANDLE_SIZE} height={HANDLE_SIZE}
                    x={px(selectionBox.x + selectionBox.w * fx) - HANDLE_SIZE / 2} y={px(selectionBox.y + selectionBox.h * fy) - HANDLE_SIZE / 2}
                    style={{ cursor: resizeCursor(name, selectionBox.rot) }} />
                ))}
              </g>
            )}
            {box && (
              <g pointerEvents="none" transform={rotation({ ...box, rot: box.transform?.rotationDeg ?? 0 })}>
                {selectionRects(box, editing.anchor, editing.focus).map((rect, i) => outline(rect, 'is-text-selection', i))}
                {editing.anchor === editing.focus && (
                  <line key={store.version} className="is-caret" x1={px(caret.x)} x2={px(caret.x)} y1={px(caret.y)} y2={px(caret.y + caret.h)} />
                )}
                {composingLine && (
                  <line className="is-composing" x1={px(caretX(composingLine, composingRef.current.at))}
                    x2={px(caretX(composingLine, composingRef.current.at + composingRef.current.length))}
                    y1={px(composingLine.y + composingLine.height)} y2={px(composingLine.y + composingLine.height)} />
                )}
              </g>
            )}
            {live?.lines?.map((guide, i) => (guide.axis === 'x'
              ? <line key={i} className="is-guide" x1={px(guide.at)} x2={px(guide.at)} y1={px(guide.from)} y2={px(guide.to)} />
              : <line key={i} className="is-guide" y1={px(guide.at)} y2={px(guide.at)} x1={px(guide.from)} x2={px(guide.to)} />))}
            {live?.gaps?.flatMap((gap, i) => gap.segments.map(([from, to], j) => (
              <path key={`${i}.${j}`} className="is-guide" d={gap.axis === 'x'
                ? `M${px(from)} ${px(gap.at) - 4}v8M${px(from)} ${px(gap.at)}H${px(to)}M${px(to)} ${px(gap.at) - 4}v8`
                : `M${px(gap.at) - 4} ${px(from)}h8M${px(gap.at)} ${px(from)}V${px(to)}M${px(gap.at) - 4} ${px(to)}h8`} />
            )))}
            {live?.marquee && outline(live.marquee, 'is-marquee')}
          </svg>
          {ghost?.id && <DragGhost store={store} frame={ghost.frame} shapeId={ghost.id} rect={ghost.rect} from={ghost.from} scale={scale} />}
          {ghost && dragRef.current?.kind === 'rotate' && (
            <div className="ace-slide-size" style={{ left: px(ghost.rect.x + ghost.rect.w / 2), top: px(ghost.rect.y + ghost.rect.h) + 8 }}>
              {Math.round(ghost.rect.rot)}°
            </div>
          )}
          {cropRef.current && (
            <SlideCrop store={store} {...cropRef.current} scale={scale} onClose={(done) => settle(done, () => onCroppingChange(false))} />
          )}
          {pins.map((pin) => (
            <span key={pin.number} className="ace-slide-pin" title={pin.note} style={{ left: px(pin.rect.x + pin.rect.w), top: px(pin.rect.y) }}>{pin.number}</span>
          ))}
          {live?.size && (
            <div className="ace-slide-size" style={{ left: px(live.size.x + live.size.w / 2), top: px(live.size.y + live.size.h) + 8 }}>
              {Math.round(live.size.w)} × {Math.round(live.size.h)}
            </div>
          )}
          {editing && (
            <textarea ref={inputRef} className="ace-slide-ime" aria-label="编辑文字" spellCheck={false} autoComplete="off" defaultValue=""
              data-slide-text-input="true"
              style={{ left: px(caret.x), top: px(caret.y), height: Math.max(12, px(caret.h)), fontSize: Math.max(10, px(caret.h * 0.8)) }}
              onKeyDown={onTextKeyDown}
              onCompositionStart={() => {
                if (editing.anchor !== editing.focus) store.typeText('');
                composingRef.current = { at: store.editing.focus, length: 0 };
                store.hold = true; // 组字时换内容会打断输入法
              }}
              onCompositionUpdate={(event) => updateComposition(event.data, false)}
              onCompositionEnd={(event) => {
                store.hold = false;
                updateComposition(event.data, true);
                event.currentTarget.value = '';
              }}
              onInput={(event) => {
                if (event.nativeEvent.isComposing || composingRef.current) return;
                const { value } = event.currentTarget;
                event.currentTarget.value = '';
                if (value) store.typeText(value);
              }}
              onCopy={onClipboard(false)} onCut={onClipboard(true)}
              onPaste={(event) => {
                event.preventDefault();
                const text = event.clipboardData.getData('text/plain');
                if (text) store.typeText(text);
              }} />
          )}
          {anchorBounds && !live && !cropping && store.editable && (
            <SlideToolbar store={store} onCrop={() => onCroppingChange(true)} onEditChart={onEditChart} onReplacePicture={onReplacePicture} hostRef={hostRef} pageRef={pageRef} asking={asking} onAskingChange={onAskingChange} onAsk={onAsk} onQuote={onQuote}
              anchor={{ center: px(anchorBounds.x + anchorBounds.w / 2), top: px(anchorBounds.y), bottom: px(anchorBounds.y + anchorBounds.h) }} />
          )}
        </div>
      </div>
    </div>
  );
}
