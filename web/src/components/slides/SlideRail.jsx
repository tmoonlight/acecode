// 缩略图:切页、多选、两页之间放插入点、拖动排序(按住 Ctrl 是复制),右键菜单在 SlideEditor。平时竖排在左侧,面板窄时由样式改成横排在画布下方。
import { useEffect, useRef, useState } from 'react';
import { deleteSlides, duplicateSlides, moveSlides, pickAllSlides, pickSlide, placeInsertion, shiftSlides } from '../../lib/slides/pages.js';
import { gapAt, isRow } from '../../lib/slides/railGaps.js';
import { isMacShortcutHost } from '../../lib/shortcutBindings.js';
import { VsIcon } from '../Icon.jsx';
import { SlidePopover } from './SlideControls.jsx';
import { SlideLayoutGrid } from './SlideLayoutGrid.jsx';

const THUMB_WIDTH = 132;
const REPAINT_DELAY_MS = 160; // 正在拖动或打字时缩略图晚一点跟上,不和画布抢时间
const SCROLL_EDGE_PX = 28; // 拖到列表边上时自动滚动
const SCROLL_STEP_PX = 12;

function Thumbnail({ store, slideId, version }) {
  const canvasRef = useRef(null);
  const paintedRef = useRef('');
  useEffect(() => {
    let timer = 0;
    let visible = false;
    const paint = () => {
      const index = store.snapshot.slides.findIndex((slide) => slide.id === slideId);
      if (index < 0 || paintedRef.current === version || !canvasRef.current) return;
      paintedRef.current = version;
      const frame = store.frame(index);
      void store.deck.paint(canvasRef.current, frame, THUMB_WIDTH / frame.width);
    };
    const schedule = () => {
      clearTimeout(timer);
      if (visible) timer = setTimeout(paint, paintedRef.current ? REPAINT_DELAY_MS : 0);
    };
    const observer = new IntersectionObserver((entries) => {
      visible = entries.some((entry) => entry.isIntersecting);
      schedule();
    }, { rootMargin: '300px' });
    observer.observe(canvasRef.current);
    return () => { clearTimeout(timer); observer.disconnect(); };
  }, [store, slideId, version]);
  return <canvas ref={canvasRef} width={1} height={1} aria-hidden="true" />;
}

export function SlideRail({ store }) {
  const listRef = useRef(null);
  const dragRef = useRef(null);
  const [dropAt, setDropAt] = useState(null);
  const { slides, widthEmu, heightEmu } = store.snapshot;
  const picked = new Set(store.insertAt === null ? store.pickedSlides : []);
  const lineAt = dropAt ?? store.insertAt; // 要放到哪条缝里,画一条线
  const height = Math.round(THUMB_WIDTH * heightEmu / widthEmu);

  useEffect(() => {
    listRef.current?.children[store.slideIndex]?.scrollIntoView({ block: 'nearest', inline: 'nearest' });
  }, [store.slideIndex]);

  const dropIndexAt = (event) => {
    const rows = [...listRef.current.children];
    const row = isRow(listRef.current);
    const index = rows.findIndex((item) => {
      const rect = item.getBoundingClientRect();
      return row ? event.clientX < rect.left + rect.width / 2 : event.clientY < rect.top + rect.height / 2;
    });
    return index < 0 ? rows.length : index;
  };
  const onKeyDown = (event) => {
    const command = event.ctrlKey || event.metaKey;
    const step = { ArrowDown: 1, ArrowRight: 1, ArrowUp: -1, ArrowLeft: -1 }[event.key];
    const last = slides.length - 1;
    const go = (index) => pickSlide(store, Math.max(0, Math.min(last, index)), { extend: event.shiftKey });
    if (event.key === 'Escape' && dragRef.current) cancelDrag();
    else if (event.key === 'Escape' && store.insertAt !== null) store.goTo(store.slideIndex);
    else if (step && !command && store.insertAt !== null) pickSlide(store, Math.max(0, Math.min(last, step < 0 ? store.insertAt - 1 : store.insertAt)));
    else if (step && command) { if (store.editable) shiftSlides(store, step, event.shiftKey); }
    else if (step) go(store.slideIndex + step);
    else if (event.key === 'Home') go(0);
    else if (event.key === 'End') go(last);
    else if (command && !event.shiftKey && !event.altKey && event.code === 'KeyA') pickAllSlides(store);
    else if (store.editable && (event.key === 'Delete' || event.key === 'Backspace')) deleteSlides(store);
    else if (store.editable && event.key === 'Enter') void store.newSlide();
    else if (store.editable && command && event.code === 'KeyD') duplicateSlides(store);
    else return;
    event.preventDefault();
    event.stopPropagation();
  };
  const cancelDrag = () => {
    clearInterval(dragRef.current?.scrolling);
    dragRef.current = null;
    setDropAt(null);
  };
  useEffect(() => () => clearInterval(dragRef.current?.scrolling), []);
  const dragOver = (drag, event) => {
    const list = listRef.current;
    const rect = list.getBoundingClientRect();
    const row = isRow(list);
    const [at, from, to] = row ? [event.clientX, rect.left, rect.right] : [event.clientY, rect.top, rect.bottom];
    const direction = at < from + SCROLL_EDGE_PX ? -1 : at > to - SCROLL_EDGE_PX ? 1 : 0;
    setDropAt(dropIndexAt(event));
    clearInterval(drag.scrolling);
    if (!direction) return;
    const { clientX, clientY } = event;
    drag.scrolling = setInterval(() => {
      list.scrollBy(row ? { left: direction * SCROLL_STEP_PX } : { top: direction * SCROLL_STEP_PX });
      setDropAt(dropIndexAt({ clientX, clientY }));
    }, 30);
  };
  const copying = (event) => (isMacShortcutHost() ? event.altKey : event.ctrlKey);
  // 按下已经选中的页时先不收成一页,松手还没拖动才算点了它。
  const finishDrag = (event) => {
    const drag = dragRef.current;
    cancelDrag();
    if (!drag) return;
    if (!drag.moved) {
      if (drag.waiting) pickSlide(store, drag.index, { toggle: drag.toggle });
    } else if (copying(event)) duplicateSlides(store, dropIndexAt(event));
    else moveSlides(store, dropIndexAt(event));
  };
  // 点在两页之间或最后一页下面的空白:放插入点,不当成点了哪一页。
  const onGapPointerDown = (event) => {
    if (event.button !== 0 || !store.editable || event.shiftKey || event.ctrlKey || event.metaKey) return;
    const list = listRef.current;
    const rect = list.getBoundingClientRect();
    if (event.clientX - rect.left >= list.clientWidth || event.clientY - rect.top >= list.clientHeight) return; // 滚动条
    const gap = gapAt(list, { x: event.clientX, y: event.clientY });
    if (gap === null) return;
    event.stopPropagation();
    list.focus({ preventScroll: true });
    placeInsertion(store, gap);
  };
  return (
    <nav className="ace-slide-rail" aria-label="页面">
      <div ref={listRef} className="ace-slide-rail-list" role="listbox" aria-multiselectable="true" aria-label="页面" tabIndex={0} onKeyDown={onKeyDown}
        onPointerDownCapture={onGapPointerDown}>
        {slides.map((slide, index) => (
          <div key={slide.id} role="option" className="ace-slide-thumb" aria-selected={picked.has(index)}
            data-current={index === store.slideIndex ? 'true' : undefined} data-dragging={dropAt !== null && picked.has(index) ? 'true' : undefined}
            aria-label={store.hiddenSlides.has(slide.id) ? `第 ${index + 1} 页，已隐藏` : `第 ${index + 1} 页`} data-hidden={store.hiddenSlides.has(slide.id) ? 'true' : undefined}
            data-drop={lineAt === index ? 'before' : lineAt === slides.length && index === slides.length - 1 ? 'after' : undefined}
            data-slide-index={index}
            onPointerDown={(event) => {
              if (event.button !== 0) return;
              listRef.current.focus({ preventScroll: true });
              if (event.shiftKey) {
                pickSlide(store, index, { extend: true });
                return;
              }
              const toggle = isMacShortcutHost() ? event.metaKey : event.ctrlKey;
              const waiting = toggle || (picked.has(index) && picked.size > 1);
              if (!waiting) pickSlide(store, index);
              dragRef.current = { index, x: event.clientX, y: event.clientY, moved: false, waiting, toggle };
              event.currentTarget.setPointerCapture(event.pointerId);
            }}
            onPointerMove={(event) => {
              const drag = dragRef.current;
              if (!drag || !store.editable || (!drag.moved && Math.hypot(event.clientX - drag.x, event.clientY - drag.y) < 5)) return;
              if (!drag.moved && !picked.has(drag.index)) pickSlide(store, drag.index);
              drag.moved = true;
              dragOver(drag, event);
            }}
            onPointerUp={finishDrag}
            onPointerCancel={cancelDrag}>
            <span><i>{index + 1}</i></span>
            <div className="ace-slide-thumb-page" style={{ width: THUMB_WIDTH, height }}>
              <Thumbnail store={store} slideId={slide.id} version={store.slideVersion(slide.id)} />
            </div>
          </div>
        ))}
      </div>
      {store.editable && (
        <div className="ace-slide-rail-foot">
          <button type="button" className="ace-slide-rail-add" aria-label="新建页面" onClick={() => { void store.newSlide(); }}>
            <VsIcon name="Add" size={14} />新建页面
          </button>
          <SlidePopover label="选择版式" width={344} trigger={<VsIcon name="expandDown" size={14} />}>
            {(close) => <SlideLayoutGrid store={store} onPick={(layout) => { close(); void store.newSlide(layout.name); }} />}
          </SlidePopover>
        </div>
      )}
    </nav>
  );
}
