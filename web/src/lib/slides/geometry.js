// 幻灯片编辑器的坐标换算。界面一律用幻灯片像素(96 DPI),引擎用 EMU,1 像素 = 9525 EMU。
export const EMU_PER_PX = 9525;

// 占位符没写自己的位置时,用从版式继承来的那份。
export function shapeRect(shape) {
  const source = shape.inherited ?? shape;
  return {
    x: source.x / EMU_PER_PX,
    y: source.y / EMU_PER_PX,
    w: source.width / EMU_PER_PX,
    h: source.height / EMU_PER_PX,
    rot: source.rotationDeg || 0,
  };
}

export function toEmuRect(rect) {
  return {
    x: Math.round(rect.x * EMU_PER_PX),
    y: Math.round(rect.y * EMU_PER_PX),
    width: Math.max(1, Math.round(rect.w * EMU_PER_PX)),
    height: Math.max(1, Math.round(rect.h * EMU_PER_PX)),
  };
}

// 旋转后的外接框。
export function rectBounds(rect) {
  if (!rect.rot) return { x: rect.x, y: rect.y, w: rect.w, h: rect.h };
  const angle = rect.rot * Math.PI / 180;
  const cos = Math.abs(Math.cos(angle));
  const sin = Math.abs(Math.sin(angle));
  const w = rect.w * cos + rect.h * sin;
  const h = rect.w * sin + rect.h * cos;
  return { x: rect.x + (rect.w - w) / 2, y: rect.y + (rect.h - h) / 2, w, h };
}

export function unionRects(rects) {
  const x = Math.min(...rects.map((r) => r.x));
  const y = Math.min(...rects.map((r) => r.y));
  return {
    x,
    y,
    w: Math.max(...rects.map((r) => r.x + r.w)) - x,
    h: Math.max(...rects.map((r) => r.y + r.h)) - y,
  };
}

export function rectContains(outer, inner) {
  return inner.x >= outer.x && inner.y >= outer.y
    && inner.x + inner.w <= outer.x + outer.w && inner.y + inner.h <= outer.y + outer.h;
}

const MIN_SIZE = 4;

// 拖控制点缩放:在形状自己的(可能转过的)坐标系里改宽高,对侧的点保持不动。
export function resizeRect(rect, handle, dx, dy, { keepRatio = false, fromCenter = false } = {}) {
  const angle = (rect.rot || 0) * Math.PI / 180;
  const cos = Math.cos(angle);
  const sin = Math.sin(angle);
  const localX = dx * cos + dy * sin;
  const localY = -dx * sin + dy * cos;
  const sx = handle.includes('e') ? 1 : handle.includes('w') ? -1 : 0;
  const sy = handle.includes('s') ? 1 : handle.includes('n') ? -1 : 0;
  const factor = fromCenter ? 2 : 1;
  let w = Math.max(MIN_SIZE, rect.w + sx * localX * factor);
  let h = Math.max(MIN_SIZE, rect.h + sy * localY * factor);
  if (keepRatio && sx && sy) {
    const scale = Math.abs(w / rect.w - 1) > Math.abs(h / rect.h - 1) ? w / rect.w : h / rect.h;
    w = Math.max(MIN_SIZE, rect.w * scale);
    h = Math.max(MIN_SIZE, rect.h * scale);
  }
  const ox = fromCenter ? 0 : sx * (w - rect.w) / 2;
  const oy = fromCenter ? 0 : sy * (h - rect.h) / 2;
  const cx = rect.x + rect.w / 2 + ox * cos - oy * sin;
  const cy = rect.y + rect.h / 2 + ox * sin + oy * cos;
  return { ...rect, x: cx - w / 2, y: cy - h / 2, w, h };
}

// 多选时整体缩放:每个形状按外框的比例换位置和大小。
export function scaleRectInBox(rect, from, to) {
  return {
    ...rect,
    x: to.x + (rect.x - from.x) * to.w / from.w,
    y: to.y + (rect.y - from.y) * to.h / from.h,
    w: rect.w * to.w / from.w,
    h: rect.h * to.h / from.h,
  };
}

// 对齐 / 等间距。只选一个时对齐页面,多个时互相对齐。items 是 [id, rect] 列表。
export function alignRects(items, kind, page) {
  const many = items.length > 1;
  const box = many ? unionRects(items.map(([, r]) => r)) : page;
  if (kind === 'distributeX' || kind === 'distributeY') {
    if (items.length < 3) return [];
    const axis = kind === 'distributeX' ? 'x' : 'y';
    const size = kind === 'distributeX' ? 'w' : 'h';
    const sorted = [...items].sort((a, b) => a[1][axis] - b[1][axis]);
    const gap = (box[size] - sorted.reduce((sum, [, r]) => sum + r[size], 0)) / (sorted.length - 1);
    let at = box[axis];
    return sorted.map(([id, rect]) => {
      const next = [id, { ...rect, [axis]: at }];
      at += rect[size] + gap;
      return next;
    });
  }
  const place = {
    left: () => ({ x: box.x }),
    center: (r) => ({ x: box.x + (box.w - r.w) / 2 }),
    right: (r) => ({ x: box.x + box.w - r.w }),
    top: () => ({ y: box.y }),
    middle: (r) => ({ y: box.y + (box.h - r.h) / 2 }),
    bottom: (r) => ({ y: box.y + box.h - r.h }),
  }[kind];
  return place ? items.map(([id, rect]) => [id, { ...rect, ...place(rect) }]) : [];
}
