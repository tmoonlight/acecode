// 缩略图:切页、拖动排序、右键新建 / 复制 / 删除。平时竖排在左侧,面板窄时由样式改成横排在画布下方。
import { useEffect, useRef, useState } from 'react';
import { layoutsOf } from '../../lib/slides/actions.js';
import { VsIcon } from '../Icon.jsx';
import { SlidePopover } from './SlideControls.jsx';

const THUMB_WIDTH = 132;
const REPAINT_DELAY_MS = 160; // 正在拖动或打字时缩略图晚一点跟上,不和画布抢时间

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
  const height = Math.round(THUMB_WIDTH * heightEmu / widthEmu);

  useEffect(() => {
    listRef.current?.children[store.slideIndex]?.scrollIntoView({ block: 'nearest', inline: 'nearest' });
  }, [store.slideIndex]);

  const isRow = () => getComputedStyle(listRef.current).display === 'flex';
  const dropIndexAt = (event) => {
    const rows = [...listRef.current.children];
    const row = isRow();
    const index = rows.findIndex((item) => {
      const rect = item.getBoundingClientRect();
      return row ? event.clientX < rect.left + rect.width / 2 : event.clientY < rect.top + rect.height / 2;
    });
    return index < 0 ? rows.length : index;
  };
  const onKeyDown = (event) => {
    const command = event.ctrlKey || event.metaKey;
    if (event.key === 'ArrowDown' || event.key === 'ArrowRight') store.goTo(store.slideIndex + 1);
    else if (event.key === 'ArrowUp' || event.key === 'ArrowLeft') store.goTo(store.slideIndex - 1);
    else if (event.key === 'Home') store.goTo(0);
    else if (event.key === 'End') store.goTo(slides.length - 1);
    else if (store.editable && (event.key === 'Delete' || event.key === 'Backspace')) store.deleteSlide();
    else if (store.editable && event.key === 'Enter') void store.newSlide();
    else if (store.editable && command && event.code === 'KeyD') store.duplicateSlide();
    else return;
    event.preventDefault();
    event.stopPropagation();
  };
  const finishDrag = () => {
    const drag = dragRef.current;
    dragRef.current = null;
    if (drag?.moved && dropAt !== null) store.moveSlide(drag.index, dropAt > drag.index ? dropAt - 1 : dropAt);
    setDropAt(null);
  };
  return (
    <nav className="ace-slide-rail" aria-label="页面">
      <div ref={listRef} className="ace-slide-rail-list" role="listbox" aria-label="页面" tabIndex={0} onKeyDown={onKeyDown}>
        {slides.map((slide, index) => (
          <div key={slide.id} role="option" className="ace-slide-thumb" aria-selected={index === store.slideIndex}
            aria-label={`第 ${index + 1} 页`} data-drop={dropAt === index ? 'before' : dropAt === slides.length && index === slides.length - 1 ? 'after' : undefined}
            data-slide-index={index}
            onPointerDown={(event) => {
              if (event.button !== 0) return;
              store.goTo(index);
              listRef.current.focus({ preventScroll: true });
              if (!store.editable) return;
              dragRef.current = { index, x: event.clientX, y: event.clientY, moved: false };
              event.currentTarget.setPointerCapture(event.pointerId);
            }}
            onPointerMove={(event) => {
              const drag = dragRef.current;
              if (!drag || (!drag.moved && Math.hypot(event.clientX - drag.x, event.clientY - drag.y) < 5)) return;
              drag.moved = true;
              setDropAt(dropIndexAt(event));
            }}
            onPointerUp={finishDrag}
            onPointerCancel={() => { dragRef.current = null; setDropAt(null); }}>
            <span>{index + 1}</span>
            <div className="ace-slide-thumb-page" style={{ width: THUMB_WIDTH, height }}>
              <Thumbnail store={store} slideId={slide.id} version={store.slideVersion(slide.id)} />
              {store.aiJob?.slideId === slide.id && <em><VsIcon name="AiEdit" size={12} /></em>}
            </div>
          </div>
        ))}
      </div>
      {store.editable && (
        <div className="ace-slide-rail-foot">
          <button type="button" className="ace-slide-rail-add" aria-label="新建页面" onClick={() => { void store.newSlide(); }}>
            <VsIcon name="Add" size={14} />新建页面
          </button>
          <SlidePopover label="选择版式" width={184} trigger={<VsIcon name="expandDown" size={14} />}>
            {(close) => (
              <div className="ace-slide-menu">
                {layoutsOf(store).map((layout) => (
                  <button key={layout.id} type="button" onClick={() => { close(); void store.newSlide(layout.name); }}>{layout.name}</button>
                ))}
              </div>
            )}
          </SlidePopover>
        </div>
      )}
    </nav>
  );
}
