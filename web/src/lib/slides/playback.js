// 解释 PPT 里的动画:给定播到第几步、这一步过了多久,算出每个会动的对象现在的样子。纯函数,不碰画布和时钟。
//
// PowerPoint 的每种效果在文件里都写成几条「某个属性怎么变」(后台 deck_playback.cpp 原样交过来),
// 这里照着算,不按效果名字一个个做;认不出的遮罩按淡入淡出,认不出的变化忽略,对象最后一定在该在的地方。

// ---- 文件里的算式,如 "#ppt_y-sin(pi*$)/3" ----

const FUNCTIONS = Object.freeze({
  sin: Math.sin, cos: Math.cos, tan: Math.tan, asin: Math.asin, acos: Math.acos, atan: Math.atan, abs: Math.abs, sqrt: Math.sqrt,
  min: Math.min, max: Math.max, ceil: Math.ceil, floor: Math.floor, exp: Math.exp, ln: Math.log, log: Math.log10,
});

function evaluate(source, values) {
  const tokens = String(source).match(/\d*\.?\d+(?:e[-+]?\d+)?|[#$]?[a-z_]\w*|\$|[-+*/%^(),]/gi) ?? [];
  let at = 0;
  const take = (token) => (tokens[at] === token ? (at += 1, true) : false);
  const atom = () => {
    const token = tokens[at];
    at += 1;
    if (token === undefined) return NaN;
    if (token === '-') return -power();
    if (token === '+') return power();
    if (token === '(') { const value = sum(); take(')'); return value; }
    if (/^[\d.]/.test(token)) return Number(token);
    const name = token.toLowerCase();
    if (FUNCTIONS[name] && take('(')) {
      const args = [sum()];
      while (take(',')) args.push(sum());
      take(')');
      return FUNCTIONS[name](...args);
    }
    if (name === 'pi') return Math.PI;
    if (name === 'e') return Math.E;
    return values[name.replace('#', '')] ?? NaN;
  };
  function power() { const base = atom(); return take('^') ? base ** power() : base; }
  const product = () => {
    let value = power();
    for (;;) {
      if (take('*')) value *= power();
      else if (take('/')) value /= power();
      else if (take('%')) value %= power();
      else return value;
    }
  };
  function sum() {
    let value = product();
    for (;;) {
      if (take('+')) value += product();
      else if (take('-')) value -= product();
      else return value;
    }
  }
  return sum();
}

// ---- 节奏 ----

function ease(progress, accelerate = 0, decelerate = 0) {
  if (!accelerate && !decelerate) return progress;
  const rate = 1 / (1 - accelerate / 2 - decelerate / 2);
  if (progress < accelerate) return rate * progress * progress / (2 * accelerate);
  if (progress > 1 - decelerate) return 1 - rate * (1 - progress) ** 2 / (2 * decelerate);
  return rate * (progress - accelerate / 2);
}

// "0,0; 0.14,0.36; 1,1":横轴时间、纵轴进度的折线。
function paced(progress, pace) {
  if (!pace) return progress;
  const points = pace.split(';').map((pair) => pair.split(',').map(Number)).filter((pair) => pair.length === 2 && pair.every(Number.isFinite));
  const next = points.findIndex(([x]) => x >= progress);
  if (next <= 0) return next === 0 ? points[0][1] : progress;
  const [[x0, y0], [x1, y1]] = [points[next - 1], points[next]];
  return x1 === x0 ? y1 : y0 + (y1 - y0) * (progress - x0) / (x1 - x0);
}

// 走了 time 毫秒时在一个来回里的位置。item 是一条变化或整个动画;length 是单程时长。
function position(item, length, time) {
  const cycle = length * (item.reverse ? 2 : 1);
  const total = item.repeat === null ? Infinity : cycle * (item.repeat ?? 1);
  if (time >= total) return { progress: item.reverse ? 0 : 1, done: true };
  const within = length ? (time % cycle) / length : 1;
  const raw = within > 1 ? 2 - within : within;
  return { progress: paced(ease(raw, item.accelerate, item.decelerate), item.pace), done: false };
}

const behaviorLength = (item) => (item.duration ?? 0) * (item.reverse ? 2 : 1) * (item.repeat ?? 1);
const effectLength = (effect) => Math.max(effect.duration ?? 0, ...effect.behaviors.map((item) => (item.start ?? 0) + behaviorLength(item)));
// 一步从单击到播完。一直重复的只算一遍,不然永远等不到下一步。
export const stepLength = (step) => Math.max(0, ...step.effects.map((effect) => (
  effect.start + effectLength(effect) * (effect.reverse ? 2 : 1) * (effect.repeat ?? 1))));
export const stepRepeats = (step) => step.effects.some((effect) => effect.repeat === null || effect.behaviors.some((item) => item.repeat === null));

// ---- 动作路径:"M 0 0 L 0.25 0 C … E",单位是页面宽高 ----

function pathPoints(path) {
  const points = [];
  const tokens = path.match(/[a-z]|-?\d*\.?\d+(?:e[-+]?\d+)?/gi) ?? [];
  let command = 'M';
  let at = [0, 0];
  let first = [0, 0];
  for (let i = 0; i < tokens.length;) {
    if (/[a-z]/i.test(tokens[i]) && !/^\d/.test(tokens[i])) { command = tokens[i]; i += 1; if (!/z/i.test(command)) continue; }
    const relative = command !== command.toUpperCase();
    const read = () => { const x = Number(tokens[i]); const y = Number(tokens[i + 1]); i += 2; return relative ? [at[0] + x, at[1] + y] : [x, y]; };
    const kind = command.toUpperCase();
    if (kind === 'E') break;
    if (kind === 'Z') { points.push(first); at = first; continue; }
    if (kind === 'C') {
      const [a, b, c] = [read(), read(), read()];
      for (let n = 1; n <= 24; n += 1) {
        const t = n / 24;
        const mix = (k) => (1 - t) ** 3 * at[k] + 3 * (1 - t) ** 2 * t * a[k] + 3 * (1 - t) * t * t * b[k] + t ** 3 * c[k];
        points.push([mix(0), mix(1)]);
      }
      at = c;
    } else {
      at = read();
      if (kind === 'M') first = at;
      points.push(at);
    }
    if (at.some(Number.isNaN)) return [];
  }
  return points;
}

export function pointOnPath(path, progress) {
  const points = pathPoints(path);
  if (!points.length) return [0, 0];
  const lengths = points.slice(1).map((point, i) => Math.hypot(point[0] - points[i][0], point[1] - points[i][1]));
  let left = lengths.reduce((sum, value) => sum + value, 0) * progress;
  for (let i = 0; i < lengths.length; i += 1) {
    if (left <= lengths[i] && lengths[i] > 0) {
      const t = left / lengths[i];
      return [0, 1].map((k) => points[i][k] + (points[i + 1][k] - points[i][k]) * t);
    }
    left -= lengths[i];
  }
  return points.at(-1);
}

// ---- 一个动画在某一刻 ----

const lerp = (a, b, t) => a + (b - a) * t;

function valueAt(behavior, progress, values, natural) {
  const read = (text) => { const value = evaluate(text, values); return Number.isFinite(value) ? value : natural; };
  const { points } = behavior;
  if (points) {
    const next = Math.max(1, points.findIndex((point) => point.at >= progress));
    const a = points[Math.min(next, points.length) - 1];
    const b = points[next] ?? a;
    const t = b.at === a.at ? 0 : (progress - a.at) / (b.at - a.at);
    const value = behavior.discrete ? read(t >= 1 ? b.value : a.value) : lerp(read(a.value), read(b.value), t);
    if (!a.formula) return value;
    const result = evaluate(a.formula, { ...values, $: value });
    return Number.isFinite(result) ? result : natural;
  }
  const from = behavior.from === undefined ? natural : read(behavior.from);
  const to = behavior.to !== undefined ? read(behavior.to) : behavior.by !== undefined ? from + read(behavior.by) : from;
  return lerp(from, to, progress);
}

const ATTRIBUTES = Object.freeze({ ppt_x: 'x', ppt_y: 'y', ppt_w: 'w', ppt_h: 'h' });

function applyBehavior(state, behavior, time, box) {
  const local = time - (behavior.start ?? 0);
  if (local < 0) return;
  const { progress, done } = position(behavior, behavior.duration ?? 0, local);
  if (done && !behavior.hold && behavior.type !== 'set') return;
  if (behavior.type === 'set') {
    if (behavior.attribute === 'style.visibility') state.visible = behavior.to === 'visible';
    else if (behavior.attribute === 'style.opacity') state.opacity = Number(behavior.to) || 0;
  } else if (behavior.type === 'value') {
    const values = { ppt_x: box.x, ppt_y: box.y, ppt_w: box.w, ppt_h: box.h };
    const side = ATTRIBUTES[behavior.attribute];
    if (side) state[side] = valueAt(behavior, progress, values, box[side]);
    else if (/^(r|ppt_r|style\.rotation)$/.test(behavior.attribute)) state.rotation += valueAt(behavior, progress, values, 0);
    else if (behavior.attribute === 'style.opacity') state.opacity = valueAt(behavior, progress, values, 1);
  } else if (behavior.type === 'filter') {
    const shown = behavior.out ? 1 - progress : progress;
    const [, name, argument = ''] = /^(\w+)(?:\(([^)]*)\))?/.exec(behavior.filter) ?? [];
    if (name === 'image') state.opacity *= Number(/opacity:\s*([\d.]+)/.exec(behavior.settings ?? '')?.[1] ?? 1);
    else if (MASKS[name]) state.masks.push({ name, argument, shown });
    else state.opacity *= shown;
  } else if (behavior.type === 'scale') {
    const from = behavior.from ?? [1, 1];
    const to = behavior.to ?? behavior.by ?? from;
    state.scale = state.scale.map((value, k) => value * lerp(from[k], to[k], progress));
  } else if (behavior.type === 'rotate') {
    const from = behavior.from ?? 0;
    state.rotation += lerp(from, behavior.to ?? from + (behavior.by ?? 0), progress);
  } else if (behavior.type === 'motion') {
    const [dx, dy] = pointOnPath(behavior.path, progress);
    state.dx += dx;
    state.dy += dy;
  }
}

function applyEffect(state, effect, elapsed, box) {
  const time = elapsed - effect.start;
  if (time < 0) return;
  const length = effectLength(effect);
  const { progress, done } = position(effect, length, time);
  if (effect.kind === 'entr') state.visible = true;
  if (done && effect.kind === 'entr') return; // 进入播完就是它本来的样子
  if (done && effect.kind === 'exit') { state.visible = false; return; }
  const within = done ? Infinity : effect.accelerate || effect.decelerate || effect.reverse || effect.repeat !== undefined ? progress * length : time;
  effect.behaviors.forEach((behavior) => applyBehavior(state, done ? { ...behavior, hold: behavior.hold ?? effect.hold } : behavior,
    within, box));
}

// 会动的对象:整个对象的键是它在文件里的编号,单独一段文字是「编号:第几段」。
export function animatedKeys(steps) {
  const keys = new Set();
  for (const step of steps) {
    for (const { shape, paragraphs } of step.effects) {
      if (!paragraphs) keys.add(String(shape));
      else for (let i = paragraphs[0]; i <= paragraphs[1]; i += 1) keys.add(`${shape}:${i}`);
    }
  }
  return [...keys];
}

// boxes:键 → { x, y, w, h },中心和大小,单位是页面宽高。started 是已经开始的步数,elapsed 是最后一步过了多久。
// 返回 键 → { visible, x, y, w, h, dx, dy, scale, rotation, opacity, masks }。
export function slideStates(steps, started, elapsed, boxes) {
  const states = new Map();
  for (const key of animatedKeys(steps)) {
    const [shape, paragraph] = key.split(':').map(Number);
    const box = boxes.get(key) ?? { x: 0.5, y: 0.5, w: 0, h: 0 };
    const mine = [];
    let built = false;
    steps.forEach((step, index) => step.effects.forEach((effect) => {
      if (effect.shape !== shape) return;
      if (effect.paragraphs && (paragraph === undefined || paragraph < effect.paragraphs[0] || paragraph > effect.paragraphs[1])) return;
      // 图表一个系列一个系列地出来:整张图在第一次就出来,后面几次不再重播。
      if (effect.part && effect.kind === 'entr') { if (built) return; built = true; }
      mine.push({ effect, index });
    }));
    const state = {
      visible: mine[0]?.effect.kind !== 'entr', ...box, dx: 0, dy: 0, scale: [1, 1], rotation: 0, opacity: 1, masks: [],
    };
    for (const { effect, index } of mine) if (index < started) applyEffect(state, effect, index === started - 1 ? elapsed : Infinity, box);
    states.set(key, state);
  }
  return states;
}

// ---- 遮罩:露出来的部分,用单位方框里的图形表示 ----

const spread = (n) => { const x = Math.sin(n * 127.1 + 311.7) * 43758.5453; return x - Math.floor(x); }; // 固定的「随机」
const strips = (count, make) => Array.from({ length: count }, (_, i) => make(i / count, 1 / count, i));
const pie = (from, to) => {
  const steps = Math.max(2, Math.ceil((to - from) / 0.1));
  return [[0.5, 0.5], ...Array.from({ length: steps + 1 }, (_, i) => {
    const angle = from + (to - from) * i / steps - Math.PI / 2;
    return [0.5 + Math.cos(angle), 0.5 + Math.sin(angle)];
  })];
};
const WHOLE = Object.freeze({ rect: [0, 0, 1, 1] });
// 「向内」是从外圈往中间露,等于挖掉中间一块;hole 为真时按奇偶规则裁。
const inward = (make) => (direction, shown) => (direction === 'in'
  ? { shapes: [WHOLE, ...make(1 - shown)], hole: true } : { shapes: make(shown) });

export const MASKS = Object.freeze({
  wipe: (side, p) => ({ shapes: [{ rect: { up: [0, 0, 1, p], down: [0, 1 - p, 1, p], left: [0, 0, p, 1], right: [1 - p, 0, p, 1] }[side] ?? [0, 0, p, 1] }] }),
  barn: (kind, p) => ({ shapes: {
    inVertical: [{ rect: [0, 0, p / 2, 1] }, { rect: [1 - p / 2, 0, p / 2, 1] }],
    inHorizontal: [{ rect: [0, 0, 1, p / 2] }, { rect: [0, 1 - p / 2, 1, p / 2] }],
    outHorizontal: [{ rect: [0, 0.5 - p / 2, 1, p] }],
  }[kind] ?? [{ rect: [0.5 - p / 2, 0, p, 1] }] }),
  box: inward((p) => [{ rect: [0.5 - p / 2, 0.5 - p / 2, p, p] }]),
  circle: inward((p) => [{ ellipse: p * Math.SQRT1_2 }]),
  diamond: inward((p) => [{ polygon: [[0.5, 0.5 - p], [0.5 + p, 0.5], [0.5, 0.5 + p], [0.5 - p, 0.5]] }]),
  plus: (direction, p) => ({ shapes: direction === 'in'
    ? [[0, 0], [1, 0], [0, 1], [1, 1]].map(([x, y]) => ({ rect: [x ? 1 - p / 2 : 0, y ? 1 - p / 2 : 0, p / 2, p / 2] }))
    : [{ rect: [0, 0.5 - p / 2, 1, p] }, { rect: [0.5 - p / 2, 0, p, 1] }] }),
  wheel: (spokes, p) => ({ shapes: strips(Math.max(1, Number(spokes) || 1), (from, size) => (
    { polygon: pie(from * 2 * Math.PI, (from + size * p) * 2 * Math.PI) })) }),
  wedge: (_, p) => ({ shapes: [{ polygon: pie(-p * Math.PI, p * Math.PI) }] }),
  blinds: (kind, p) => ({ shapes: strips(6, (from, size) => ({ rect: kind === 'vertical' ? [from, 0, size * p, 1] : [0, from, 1, size * p] })) }),
  checkerboard: (kind, p) => ({ shapes: strips(6, (from, size, row) => Array.from({ length: 7 }, (_, i) => {
    const start = (i - (row % 2) / 2) / 6; // 隔行错开半格
    return { rect: kind === 'down' ? [from, start, size, p / 6] : [start, from, p / 6, size] };
  })).flat() }),
  randombar: (kind, p) => ({ shapes: strips(48, (from, size, i) => (spread(i) < p
    ? { rect: kind === 'vertical' ? [from, 0, size, 1] : [0, from, 1, size] } : null)).filter(Boolean) }),
  strips: (kind, p) => ({ shapes: strips(16, (from, size) => {
    const down = kind.startsWith('down');
    const length = Math.min(1, Math.max(0, 2 * p - (down ? from : 1 - from - size)));
    return { rect: [/left/i.test(kind) ? 1 - length : 0, from, length, size] };
  }) }),
  dissolve: (_, p) => ({ shapes: Array.from({ length: 64 * 36 }, (_2, i) => (spread(i) < p
    ? { rect: [(i % 64) / 64, Math.floor(i / 64) / 36, 1 / 64, 1 / 36] } : null)).filter(Boolean) }),
});

const COMB_TEETH = 12;
export function clipToComb(context, { odd, vertical }, w, h) {
  context.beginPath();
  for (let i = odd; i < COMB_TEETH; i += 2) {
    if (vertical) context.rect(i * w / COMB_TEETH, 0, w / COMB_TEETH, h);
    else context.rect(0, i * h / COMB_TEETH, w, h / COMB_TEETH);
  }
  context.clip();
}

// 把遮罩加到画布的裁剪区。box 是它在画布上的 { x, y, w, h }。
export function clipTo(context, { name, argument, shown }, box) {
  const { shapes, hole } = MASKS[name](argument, Math.min(1, Math.max(0, shown)));
  context.beginPath();
  for (const { rect, polygon, ellipse } of shapes) {
    if (rect) context.rect(box.x + rect[0] * box.w, box.y + rect[1] * box.h, rect[2] * box.w, rect[3] * box.h);
    else if (polygon) {
      polygon.forEach(([x, y], i) => context[i ? 'lineTo' : 'moveTo'](box.x + x * box.w, box.y + y * box.h));
      context.closePath();
    } else {
      const center = [box.x + box.w / 2, box.y + box.h / 2];
      context.moveTo(center[0] + ellipse * box.w, center[1]);
      context.ellipse(center[0], center[1], ellipse * box.w, ellipse * box.h, 0, 0, 2 * Math.PI);
    }
  }
  context.clip(hole ? 'evenodd' : 'nonzero');
}

// ---- 页面切换 ----

// 文件里写的是「往哪个方向动」。
const MOVES = Object.freeze({ l: [-1, 0], r: [1, 0], u: [0, -1], d: [0, 1], lu: [-1, -1], ru: [1, -1], ld: [-1, 1], rd: [1, 1] });
const SIDES = Object.freeze({ l: 'right', r: 'left', u: 'down', d: 'up' });
const DIAGONALS = Object.freeze({ lu: 'upLeft', ru: 'upRight', ld: 'downLeft', rd: 'downRight' });

// 返回从下到上要画的几层:{ page: 'old' | 'new', dx, dy, opacity, mask, comb }。遮罩不动,页面在它后面移动。
export function transitionLayers(transition, progress) {
  const { kind, attributes: { dir, orient, spokes, thruBlk } = {} } = transition;
  const p = Math.min(1, Math.max(0, progress));
  const through = thruBlk === '1' || thruBlk === 'true';
  const [mx, my] = MOVES[dir ?? 'l'] ?? MOVES.l;
  const q = p < 0.5 ? 4 * p ** 3 : 1 - (2 - 2 * p) ** 3 / 2; // 整页移动的先慢后快再慢
  const masked = (name, argument = '') => [{ page: 'old' }, { page: 'new', mask: { name, argument, shown: p } }];
  switch (kind) {
    case 'none': return [{ page: 'new' }];
    case 'cut': return through && p < 1 ? [] : [{ page: 'new' }];
    case 'push': return [{ page: 'old', dx: mx * q, dy: my * q }, { page: 'new', dx: mx * (q - 1), dy: my * (q - 1) }];
    case 'cover': return [{ page: 'old' }, { page: 'new', dx: mx * (q - 1), dy: my * (q - 1) }];
    case 'pull': return [{ page: 'new' }, { page: 'old', dx: mx * q, dy: my * q }];
    case 'wipe': return masked('wipe', SIDES[dir ?? 'l']);
    case 'split': return masked('barn', `${dir ?? 'out'}${orient === 'vert' ? 'Vertical' : 'Horizontal'}`);
    case 'zoom': return masked('box', dir ?? 'out');
    case 'circle': case 'diamond': case 'plus': return masked(kind, 'out');
    case 'wedge': case 'dissolve': return masked(kind);
    case 'comb': return [{ page: 'old' }, ...[0, 1].map((odd) => ({ // 一条隔一条从两头插进来
      page: 'new', comb: { odd, vertical: dir === 'vert' }, ...(dir === 'vert' ? { dy: (odd ? -1 : 1) * (1 - q) } : { dx: (odd ? -1 : 1) * (1 - q) }),
    }))];
    case 'wheel': return masked('wheel', spokes ?? '4');
    case 'blinds': return masked('blinds', dir === 'vert' ? 'vertical' : 'horizontal');
    case 'checker': return masked('checkerboard', dir === 'vert' ? 'down' : 'across');
    case 'randomBar': return masked('randombar', dir === 'vert' ? 'vertical' : 'horizontal');
    case 'strips': return masked('strips', DIAGONALS[dir ?? 'lu']);
    default: // 淡出,以及不认识的
      if (through) return p < 0.5 ? [{ page: 'old', opacity: 1 - 2 * p }] : [{ page: 'new', opacity: 2 * p - 1 }];
      return [{ page: 'old' }, { page: 'new', opacity: p }];
  }
}
