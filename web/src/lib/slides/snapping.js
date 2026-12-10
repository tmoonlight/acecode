// 拖动时的吸附:对齐其它形状的边和中线、页面的边和中线,以及左右 / 上下等间距。
// 返回修正量(dx / dy)和要画的参考线。坐标是幻灯片像素,tolerance 由调用方按缩放换算。

const edges = (rect, axis) => (axis === 'x'
  ? [rect.x, rect.x + rect.w / 2, rect.x + rect.w]
  : [rect.y, rect.y + rect.h / 2, rect.y + rect.h]);

const AXES = Object.freeze({
  x: { size: 'w', cross: 'y', crossSize: 'h', delta: 'dx' },
  y: { size: 'h', cross: 'x', crossSize: 'w', delta: 'dy' },
});

// 页面的中线只和形状的中线对齐、页面的边只和形状的边对齐;形状之间则任意组合。
const comparable = (target, page, targetEdge, ownEdge) => target !== page || (targetEdge === 1) === (ownEdge === 1);

function nearestEdge(box, targets, page, axis, tolerance) {
  let best = null;
  const own = edges(box, axis);
  for (const target of targets) {
    edges(target, axis).forEach((value, ti) => own.forEach((mine, mi) => {
      if (!comparable(target, page, ti, mi)) return;
      const delta = value - mine;
      if (Math.abs(delta) > tolerance) return;
      if (!best || Math.abs(delta) < Math.abs(best.delta) - 0.01) best = { delta };
    }));
  }
  return best;
}

function nearestGap(box, others, axis, tolerance) {
  const { size, cross, crossSize } = AXES[axis];
  const row = others
    .filter((o) => o[cross] < box[cross] + box[crossSize] && o[cross] + o[crossSize] > box[cross])
    .sort((a, b) => a[axis] - b[axis]);
  let best = null;
  const consider = (position, segments) => {
    const delta = position - box[axis];
    if (Math.abs(delta) > tolerance) return;
    if (!best || Math.abs(delta) < Math.abs(best.delta)) best = { delta, segments };
  };
  for (let i = 0; i < row.length; i += 1) {
    for (let j = i + 1; j < row.length; j += 1) {
      const first = row[i];
      const second = row[j];
      const firstEnd = first[axis] + first[size];
      const secondEnd = second[axis] + second[size];
      const gap = second[axis] - firstEnd;
      if (gap <= 0) continue;
      if (gap > box[size]) {
        const half = (gap - box[size]) / 2;
        consider(firstEnd + half, [[firstEnd, firstEnd + half], [second[axis] - half, second[axis]]]);
      }
      consider(secondEnd + gap, [[firstEnd, second[axis]], [secondEnd, secondEnd + gap]]);
      consider(first[axis] - gap - box[size], [[first[axis] - gap, first[axis]], [firstEnd, second[axis]]]);
    }
  }
  return best;
}

function alignmentLines(moved, others, page, axis) {
  const { cross, crossSize } = AXES[axis];
  const found = new Map();
  for (const target of [...others, page]) {
    edges(target, axis).forEach((value, ti) => edges(moved, axis).forEach((mine, mi) => {
      if (Math.abs(value - mine) > 0.05 || !comparable(target, page, ti, mi)) return;
      const key = value.toFixed(1);
      const line = found.get(key)
        ?? { axis, at: value, from: moved[cross], to: moved[cross] + moved[crossSize] };
      line.from = Math.min(line.from, target[cross]);
      line.to = Math.max(line.to, target[cross] + target[crossSize]);
      found.set(key, line);
    }));
  }
  const lines = [...found.values()].sort((a, b) => a.at - b.at);
  // 边已经对上时不再画中线,几条线挤在一起看不清。
  const middle = edges(moved, axis)[1];
  return lines.length > 1 ? lines.filter((line) => Math.abs(line.at - middle) > 0.1) : lines;
}

export function snapMove(box, others, page, tolerance) {
  const result = { dx: 0, dy: 0, lines: [], gaps: [] };
  const gaps = [];
  for (const axis of ['x', 'y']) {
    const edge = nearestEdge(box, [...others, page], page, axis, tolerance);
    const gap = nearestGap(box, others, axis, tolerance);
    const useGap = gap && (!edge || Math.abs(gap.delta) < Math.abs(edge.delta) - 0.5);
    const chosen = useGap ? gap : edge;
    if (!chosen) continue;
    result[AXES[axis].delta] = chosen.delta;
    if (useGap) gaps.push({ axis, segments: gap.segments });
  }
  const moved = { ...box, x: box.x + result.dx, y: box.y + result.dy };
  result.gaps = gaps.map((gap) => ({
    ...gap, at: gap.axis === 'x' ? moved.y + moved.h / 2 : moved.x + moved.w / 2,
  }));
  result.lines = [...alignmentLines(moved, others, page, 'x'), ...alignmentLines(moved, others, page, 'y')];
  return result;
}

// 缩放时只有被拖的那条边吸附。
export function snapEdge(value, axis, others, page, tolerance) {
  let best = null;
  for (const target of [...others, page]) {
    for (const at of edges(target, axis)) {
      const delta = at - value;
      if (Math.abs(delta) <= tolerance && (!best || Math.abs(delta) < Math.abs(best.delta))) {
        best = { delta, target, at };
      }
    }
  }
  return best;
}

export function snapResize(box, handle, dx, dy, others, page, tolerance) {
  const result = { dx, dy, lines: [] };
  for (const axis of ['x', 'y']) {
    const { size, cross, crossSize, delta } = AXES[axis];
    const [start, end] = axis === 'x' ? ['w', 'e'] : ['n', 's'];
    const forward = handle.includes(end);
    if (!forward && !handle.includes(start)) continue;
    const edge = forward ? box[axis] + box[size] : box[axis];
    const hit = snapEdge(edge + (axis === 'x' ? dx : dy), axis, others, page, tolerance);
    if (!hit) continue;
    result[delta] += hit.delta;
    result.lines.push({
      axis,
      at: hit.at,
      from: Math.min(box[cross], hit.target[cross]),
      to: Math.max(box[cross] + box[crossSize], hit.target[cross] + hit.target[crossSize]),
    });
  }
  return result;
}
