// 引擎排好的一页(画什么、在哪)上的查询:文字框、光标、选区,以及画之前的修正。
import { shapeRect } from './geometry.js';
import { storyText } from './text.js';

export function textBoxesOf(frame) {
  const out = [];
  const walk = (list) => {
    for (const item of list) {
      if (item.kind === 'textBox' && item.storyId) out.push(item);
      if (item.primitives) walk(item.primitives);
    }
  };
  walk(frame.primitives);
  return out;
}

// 只留下某些对象(连同组合里的成员)的一页,没有背景。
export function layerOf(frame, belongs) {
  return { ...frame, background: null, primitives: frame.primitives.filter((item) => belongs(item.shapeId ?? '')) };
}

// 组合的成员编号接「.」,SmartArt、图表画出来的各部分接「:」。
export const isWithin = (shapeId, ownerId) => shapeId === ownerId || shapeId.startsWith(`${ownerId}.`) || shapeId.startsWith(`${ownerId}:`);

const PROMPTS = Object.freeze({ title: '单击添加标题', ctrTitle: '单击添加标题', subTitle: '单击添加副标题', pic: '单击添加图片' });

// 还空着的占位符在画布上给一句提示,放映和存出的文件里没有。返回 { shape, text, x, y, size, anchor }。
export function emptyPlaceholders(slide, frame) {
  return slide.shapes.flatMap((shape) => {
    const type = shape.placeholder?.placeholderType;
    if (!shape.placeholder || shape.kind !== 'shape' || ['dt', 'ftr', 'sldNum'].includes(type)) return [];
    if (shape.textStories.some((story) => storyText(story))) return [];
    const box = frame.primitives.find((item) => item.kind === 'textBox' && item.shapeId === shape.id);
    const line = box?.lines[0];
    const text = PROMPTS[type] ?? '单击添加文字';
    if (type === 'pic') {
      const rect = shapeRect(shape);
      return [{ shape, text, x: rect.x + rect.w / 2, y: rect.y + rect.h / 2, size: 24, anchor: 'middle' }];
    }
    if (!line) return [];
    const at = (line.x - box.x) / Math.max(1, box.w);
    const anchor = at > 0.4 && at < 0.6 ? 'middle' : at > 0.9 ? 'end' : 'start';
    return [{ shape, text, x: line.x, y: line.y + line.height / 2, size: line.height * 0.75, anchor }];
  });
}

// 引擎画线性渐变时按对角线长度铺开,两头的颜色会被冲淡;PowerPoint 按渐变方向上的投影长度铺开。
// 换算色标位置补回来。
export function correctGradients(frame) {
  const correct = (paint, w, h) => {
    if (paint?.kind !== 'gradient' || paint.gradientType !== 'linear' || paint.corrected) return;
    const angle = (paint.angleDeg ?? 0) * Math.PI / 180;
    const projected = Math.abs(w * Math.cos(angle)) + Math.abs(h * Math.sin(angle));
    const ratio = projected / (Math.hypot(w, h) || 1);
    paint.stops = paint.stops.map((stop) => ({ ...stop, position: 0.5 + (stop.position - 0.5) * ratio }));
    paint.corrected = true;
  };
  const walk = (list) => {
    for (const item of list) {
      correct(item.fill, item.w, item.h);
      correct(item.stroke?.paint, item.w, item.h);
      if (item.primitives) walk(item.primitives);
    }
  };
  correct(frame.background, frame.width, frame.height);
  walk(frame.primitives);
  return frame;
}

export function lineForPosition(box, position) {
  const { lines } = box;
  return lines.find((line, i) => position >= line.start
    && (position < line.end || (position === line.end && lines[i + 1]?.start !== position)))
    ?? lines[lines.length - 1] ?? null;
}

export function caretX(line, position) {
  let stop = line.caretStops[0];
  for (const candidate of line.caretStops) if (candidate.position <= position) stop = candidate;
  return stop?.x ?? line.x;
}

// 文字框转过角度时,先把点转回它自己的方向再找。
function unrotate(point, box) {
  const angle = -(box.transform?.rotationDeg ?? 0) * Math.PI / 180;
  if (!angle) return point;
  const cx = box.x + box.w / 2;
  const cy = box.y + box.h / 2;
  const dx = point.x - cx;
  const dy = point.y - cy;
  return { x: cx + dx * Math.cos(angle) - dy * Math.sin(angle), y: cy + dx * Math.sin(angle) + dy * Math.cos(angle) };
}

const nearestStop = (line, x) => line.caretStops.reduce(
  (best, stop) => (best && Math.abs(best.x - x) <= Math.abs(stop.x - x) ? best : stop), null,
);

export function positionAtPoint(box, point) {
  const local = unrotate(point, box);
  const line = box.lines.find((item) => local.y < item.y + item.height) ?? box.lines[box.lines.length - 1];
  if (!line) return 0;
  return nearestStop(line, local.x)?.position ?? line.start;
}

// 上 / 下一行里横向位置最近的光标点;没有那一行返回 null。
export function verticalPosition(box, line, x, direction) {
  const target = box.lines[box.lines.indexOf(line) + direction];
  return target ? nearestStop(target, x)?.position ?? target.start : null;
}

export function selectionRects(box, from, to) {
  const start = Math.min(from, to);
  const end = Math.max(from, to);
  if (start === end) return [];
  return box.lines.flatMap((line) => {
    const a = Math.max(line.start, start);
    const b = Math.min(line.end, end);
    if (b < a || (a === b && line.start !== line.end)) return [];
    const x0 = caretX(line, a);
    const x1 = b === line.end ? Math.max(x0, ...line.caretStops.map((stop) => stop.x)) : caretX(line, b);
    return [{ x: x0, y: line.y, w: Math.max(x1 - x0, 4), h: line.height }]; // 空行也给一小条,看得出选中了
  });
}

// 选中文字现在的样子,给工具栏显示。ranges 是 [storyId, from, to] 列表;不一致的项为 null。
export function describeText(frame, ranges) {
  const runs = [];
  let align = null;
  for (const box of textBoxesOf(frame)) {
    const range = ranges.find(([id]) => id === box.storyId);
    if (!range) continue;
    const [, from, to] = range;
    const probe = Math.max(0, from - 1); // 只有光标时看它前面那个字
    const hits = box.lines.flatMap((line) => line.runs).filter((run) => run.end > run.start
      && (from === to ? run.start <= probe && run.end > probe : run.start < to && run.end > from));
    runs.push(...hits);
    align ??= box.paragraphs[0]?.align ?? null;
    const first = box.paragraphs[0]?.runs[0];
    if (!hits.length && first) runs.push({ ...first, fontSizePx: first.fontSizePt * 4 / 3 });
  }
  const same = (read) => (runs.length && runs.every((run) => read(run) === read(runs[0])) ? read(runs[0]) : null);
  return {
    size: same((run) => Math.round(run.fontSizePx * 7.5) / 10),
    bold: runs.length > 0 && runs.every((run) => run.bold),
    italic: runs.length > 0 && runs.every((run) => run.italic),
    underline: runs.length > 0 && runs.every((run) => run.underline),
    color: same((run) => run.color),
    align: align ?? 'left',
  };
}
