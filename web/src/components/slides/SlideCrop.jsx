// 裁剪图片:整张原图淡淡地垫在下面,拖裁剪框的边和角;拖框里面是移动原图。回车或点框外完成,Esc 放弃。
// shape 和 frame 是开始裁剪时的;onClose 收到的是还没做完的修改。
import { useEffect, useLayoutEffect, useRef, useState } from 'react';
import { crop as cropPicture } from '../../lib/slides/actions.js';
import { shapeRect } from '../../lib/slides/geometry.js';
import { isDismissShortcut } from '../../lib/shortcutBindings.js';
import { dragCrop } from './cropMath.js';
import { useLatest } from './SlideControls.jsx';

const EDGES = Object.freeze(['nw', 'n', 'ne', 'e', 'se', 's', 'sw', 'w']);

export function SlideCrop({ store, shape, frame, scale, onClose }) {
  const picture = frame.primitives.find((item) => item.kind === 'image' && item.shapeId === shape.id);
  const start = { left: 0, top: 0, right: 0, bottom: 0, ...picture?.crop };
  const [crop, setCrop] = useState(start);
  const dragRef = useRef(null);
  const rootRef = useRef(null);
  const closeRef = useLatest(onClose);
  const backRef = useRef(null);
  const frontRef = useRef(null);
  const rect = shapeRect(shape);
  // 原图在页面上铺开是多大(没转之前)。
  const full = { w: rect.w / (1 - start.left - start.right), h: rect.h / (1 - start.top - start.bottom) };
  full.x = rect.x - start.left * full.w;
  full.y = rect.y - start.top * full.h;

  useEffect(() => {
    if (!picture) { closeRef.current(); return undefined; }
    let alive = true;
    store.deck.image(picture.assetId).then((image) => {
      if (!alive || !image) return;
      for (const canvas of [backRef.current, frontRef.current]) {
        canvas.width = image.naturalWidth || image.width;
        canvas.height = image.naturalHeight || image.height;
        canvas.getContext('2d').drawImage(image, 0, 0, canvas.width, canvas.height);
      }
    });
    return () => { alive = false; };
  }, [picture, store]);
  useLayoutEffect(() => { rootRef.current?.focus({ preventScroll: true }); }, []);

  const doneRef = useRef(false);
  const finish = () => {
    if (doneRef.current) return;
    doneRef.current = true;
    const changed = ['left', 'top', 'right', 'bottom'].some((side) => Math.abs(crop[side] - start[side]) > 0.001);
    onClose(changed ? cropPicture(store, shape, crop) : null);
  };
  const onPointerDown = (event) => {
    if (event.button !== 0) return;
    event.preventDefault();
    event.stopPropagation();
    rootRef.current.focus({ preventScroll: true });
    const mode = event.target.dataset.edge;
    if (mode === undefined) { finish(); return; }
    event.currentTarget.setPointerCapture(event.pointerId);
    dragRef.current = { mode, x: event.clientX, y: event.clientY, from: crop };
  };
  const onPointerMove = (event) => {
    const drag = dragRef.current;
    if (!drag || doneRef.current) return;
    // 图片转过的话,鼠标的移动要转回图片自己的方向。
    const angle = -rect.rot * Math.PI / 180;
    const dx = event.clientX - drag.x;
    const dy = event.clientY - drag.y;
    setCrop(dragCrop(drag.from, drag.mode, (dx * Math.cos(angle) - dy * Math.sin(angle)) / (full.w * scale),
      (dx * Math.sin(angle) + dy * Math.cos(angle)) / (full.h * scale)));
  };
  const percent = (value) => `${value * 100}%`;
  const box = { left: percent(crop.left), top: percent(crop.top), right: percent(crop.right), bottom: percent(crop.bottom) };
  const origin = `${(rect.x + rect.w / 2 - full.x) * scale}px ${(rect.y + rect.h / 2 - full.y) * scale}px`;
  return (
    <div ref={rootRef} className="ace-slide-crop" tabIndex={-1} role="group" aria-label="裁剪图片"
      onPointerDown={onPointerDown} onPointerMove={onPointerMove}
      onPointerUp={() => { dragRef.current = null; }} onPointerCancel={() => { dragRef.current = null; }}
      onKeyDown={(event) => {
        event.stopPropagation();
        if (event.key === 'Enter') { event.preventDefault(); finish(); } else if (isDismissShortcut(event)) { event.preventDefault(); onClose(); }
      }}>
      <div className="ace-slide-crop-picture" style={{
        left: full.x * scale, top: full.y * scale, width: full.w * scale, height: full.h * scale,
        transform: rect.rot ? `rotate(${rect.rot}deg)` : undefined, transformOrigin: origin,
      }}>
        <canvas ref={backRef} aria-hidden="true" />
        <canvas ref={frontRef} aria-hidden="true" style={{ clipPath: `inset(${box.top} ${box.right} ${box.bottom} ${box.left})` }} />
        <div className="ace-slide-crop-box" data-edge="" style={box}>
          {EDGES.map((edge) => <i key={edge} data-edge={edge} />)}
        </div>
      </div>
    </div>
  );
}
