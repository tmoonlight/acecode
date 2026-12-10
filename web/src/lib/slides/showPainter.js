// 把放映的某一刻画到画布上。一页拆成几层:不动的合在一起,会动的对象(或其中一段文字)各占一层,
// 每层先画好存着,播放时只是按算出来的位置、大小、透明度、遮罩拼起来。
import { isWithin } from './frame.js';
import { rectBounds, shapeRect } from './geometry.js';
import { animatedKeys, clipTo, clipToComb, slideStates, transitionLayers } from './playback.js';
import { allShapes } from './versions.js';

const MARGIN = 48; // 阴影、发光、粗边框会超出对象的框
const KEPT_PAGES = 4;

// 第 n 段文字占哪几行。行上的位置是整个文本框里的字符位置,段落之间隔一个换行。
export function paragraphLines(box, index) {
  let start = 0;
  for (let i = 0; i < index; i += 1) start += box.paragraphs[i].runs.reduce((sum, run) => sum + run.text.length, 0) + 1;
  const end = start + (box.paragraphs[index]?.runs.reduce((sum, run) => sum + run.text.length, 0) ?? -1);
  return box.lines.filter((line) => line.start >= start && line.start <= end && line.end <= end);
}

// 按层叠顺序拆开:[{ key, primitives }],key 为空是不动的。ids:文件里的编号 → 页面上的 id。
export function splitLayers(frame, keys, ids) {
  const whole = keys.filter((key) => !key.includes(':'));
  const layers = [];
  const add = (key, primitive) => {
    if (layers.at(-1)?.key === key) layers.at(-1).primitives.push(primitive);
    else layers.push({ key, primitives: [primitive] });
  };
  for (const primitive of frame.primitives) {
    const owner = whole.find((key) => ids.has(Number(key)) && isWithin(primitive.shapeId ?? '', ids.get(Number(key)))) ?? '';
    const parts = primitive.kind === 'textBox'
      ? keys.filter((key) => key.includes(':') && ids.get(Number(key.split(':')[0])) === primitive.shapeId) : [];
    if (!parts.length) { add(owner, primitive); continue; }
    const lines = new Map(parts.map((key) => [key, paragraphLines(primitive, Number(key.split(':')[1]))]));
    const moving = new Set([...lines.values()].flat());
    add(owner, { ...primitive, lines: primitive.lines.filter((line) => !moving.has(line)) });
    for (const [key, own] of lines) if (own.length) add(key, { ...primitive, lines: own });
  }
  return layers;
}

const union = (rects) => {
  const x = Math.min(...rects.map((r) => r.x));
  const y = Math.min(...rects.map((r) => r.y));
  return { x, y, w: Math.max(...rects.map((r) => r.x + r.w)) - x, h: Math.max(...rects.map((r) => r.y + r.h)) - y };
};

export class ShowPainter {
  // source:{ deck, slides, saved, playback }。slides 是页面上的内容,saved 是它存成文件后的样子(编号以它为准)。
  constructor(source) {
    this.source = source;
    this.scale = 0;
    this.pages = new Map(); // 页码 → { layers, boxes };正在准备的是 Promise
    this.stills = new Map();
  }

  // 每个像素对应的放大倍数变了就全部重画。
  setScale(scale) {
    if (scale === this.scale) return;
    this.scale = scale;
    this.pages.clear();
    this.stills.clear();
  }

  ready(view) {
    const needed = [view.slide, view.transition?.from.slide ?? -1].filter((index) => index >= 0);
    return needed.every((index) => this.pages.get(index)?.layers);
  }

  prepare(index) {
    const known = this.pages.get(index);
    if (known) return known instanceof Promise ? known : Promise.resolve();
    const { scale } = this;
    const work = this.build(index, scale).then((page) => {
      if (this.scale !== scale) return;
      this.pages.set(index, page);
      for (const old of [...this.pages.keys()].sort((a, b) => Math.abs(b - index) - Math.abs(a - index))) {
        if (this.pages.size <= KEPT_PAGES || old === index) break;
        this.pages.delete(old);
        for (const key of [...this.stills.keys()]) if (key.startsWith(`${old}/`)) this.stills.delete(key);
      }
    });
    this.pages.set(index, work);
    return work;
  }

  async build(index, scale) {
    const { deck, slides, saved, playback } = this.source;
    const frame = deck.frame(index);
    const shapes = allShapes(slides[index]);
    const ids = new Map(allShapes(saved[index]).map((shape, at) => [shape.sourceId, shapes[at]?.id]));
    const layers = [];
    const boxes = new Map();
    for (const { key, primitives } of [{ key: '', primitives: [] }, ...splitLayers(frame, animatedKeys(playback[index].steps), ids)]) {
      const canvas = document.createElement('canvas');
      const bottom = !layers.length;
      await deck.paint(canvas, { ...frame, background: bottom ? frame.background : null, primitives }, scale, { transparent: !bottom });
      if (!key) { layers.push({ key, canvas, x: 0, y: 0 }); continue; }
      const shape = shapes.find((item) => item.id === ids.get(Number(key.split(':')[0])));
      const rect = key.includes(':')
        ? union(primitives.flatMap((item) => item.lines.map((line) => ({ x: line.x, y: line.y, w: line.width, h: line.height })))) : shapeRect(shape);
      const bounds = key.includes(':') ? rect : rectBounds(rect);
      boxes.set(key, { x: (rect.x + rect.w / 2) / frame.width, y: (rect.y + rect.h / 2) / frame.height, w: rect.w / frame.width, h: rect.h / frame.height });
      layers.push({ key, bounds, ...this.crop(canvas, bounds, scale) });
    }
    return { layers, boxes, width: frame.width, height: frame.height };
  }

  // 只留对象周围那一块,不给每个对象存一整页。
  crop(full, bounds, scale) {
    const dpr = globalThis.devicePixelRatio || 1;
    const left = Math.max(0, Math.floor((bounds.x - MARGIN) * scale * dpr));
    const top = Math.max(0, Math.floor((bounds.y - MARGIN) * scale * dpr));
    const right = Math.min(full.width, Math.ceil((bounds.x + bounds.w + MARGIN) * scale * dpr));
    const bottom = Math.min(full.height, Math.ceil((bounds.y + bounds.h + MARGIN) * scale * dpr));
    const canvas = document.createElement('canvas');
    canvas.width = Math.max(1, right - left);
    canvas.height = Math.max(1, bottom - top);
    canvas.getContext('2d').drawImage(full, -left, -top);
    return { canvas, x: left, y: top };
  }

  drawPage(context, index, started, elapsed) {
    const { layers, boxes } = this.pages.get(index);
    const { width: W, height: H } = context.canvas;
    const states = slideStates(this.source.playback[index].steps, started, elapsed, boxes);
    for (const layer of layers) {
      if (!layer.key) { context.drawImage(layer.canvas, 0, 0); continue; }
      const box = boxes.get(layer.key);
      const state = states.get(layer.key);
      const sx = state.scale[0] * (box.w ? state.w / box.w : 1);
      const sy = state.scale[1] * (box.h ? state.h / box.h : 1);
      if (!state.visible || state.opacity <= 0 || !sx || !sy) continue;
      const unit = W / this.pages.get(index).width;
      context.save();
      context.globalAlpha = Math.min(1, state.opacity);
      context.translate((state.x + state.dx) * W, (state.y + state.dy) * H);
      context.rotate(state.rotation * Math.PI / 180);
      context.scale(sx, sy);
      context.translate(-box.x * W, -box.y * H);
      const area = { x: layer.bounds.x * unit, y: layer.bounds.y * unit, w: layer.bounds.w * unit, h: layer.bounds.h * unit };
      for (const mask of state.masks) if (mask.shown < 1) clipTo(context, mask, area);
      context.drawImage(layer.canvas, layer.x, layer.y);
      context.restore();
    }
  }

  // 切换期间两页都是静止的,各画一次存着。
  still(context, { slide, started }) {
    const key = `${slide}/${started}`;
    let canvas = this.stills.get(key);
    if (!canvas) {
      canvas = document.createElement('canvas');
      canvas.width = context.canvas.width;
      canvas.height = context.canvas.height;
      this.drawPage(canvas.getContext('2d'), slide, started, Infinity);
      this.stills.set(key, canvas);
    }
    return canvas;
  }

  // 画不了(那一页还没准备好)返回 false,画布保持原样。
  draw(canvas, view) {
    if (view.ended || view.screen) {
      const context = canvas.getContext('2d');
      context.fillStyle = view.screen === 'white' ? '#fff' : '#000';
      context.fillRect(0, 0, canvas.width, canvas.height);
      return true;
    }
    if (!this.ready(view)) return false;
    const dpr = globalThis.devicePixelRatio || 1;
    const page = this.pages.get(view.slide);
    const width = Math.max(1, Math.round(page.width * this.scale * dpr));
    const height = Math.max(1, Math.round(page.height * this.scale * dpr));
    if (canvas.width !== width || canvas.height !== height) { canvas.width = width; canvas.height = height; }
    const context = canvas.getContext('2d');
    if (!view.transition) {
      this.drawPage(context, view.slide, view.started, view.elapsed);
      return true;
    }
    context.fillStyle = '#000';
    context.fillRect(0, 0, width, height);
    const { from, progress } = view.transition;
    for (const layer of transitionLayers(view.transition, progress)) {
      if (layer.page === 'old' && from.slide < 0) continue;
      context.save();
      context.globalAlpha = layer.opacity ?? 1;
      if (layer.mask) clipTo(context, layer.mask, { x: 0, y: 0, w: width, h: height });
      if (layer.comb) clipToComb(context, layer.comb, width, height);
      context.drawImage(this.still(context, layer.page === 'old' ? from : { slide: view.slide, started: 0 }), (layer.dx ?? 0) * width, (layer.dy ?? 0) * height);
      context.restore();
    }
    return true;
  }
}
