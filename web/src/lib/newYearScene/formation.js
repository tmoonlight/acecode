// 无人机编队:2026 → 2027。每个数字是两排灯点沿笔画等距排开。
// 只有最后一位换队形:6 的灯飞去组成 7,多出来的几架熄灯返航。

const GLYPHS = {
  2: 'M8 46 C8 20 26 5 50 5 C76 5 93 21 93 45 C93 67 77 81 56 98 L13 134 C6 140 9 146 17 146 L94 146',
  0: 'M50 5 C80 5 94 31 94 75.5 C94 120 80 146 50 146 C20 146 6 120 6 75.5 C6 31 20 5 50 5 Z',
  6: 'M88 24 C79 11 66 5 53 5 C22 5 6 34 6 82 C6 123 22 146 50 146 C78 146 94 126 94 101 C94 76 77 59 52 59 C31 59 14 71 7 91',
  7: 'M7 5 L88 5 C94 5 95 10 92 16 C74 54 53 96 42 146',
};
const ADVANCE = 128;
export const FORMATION_ASPECT = (ADVANCE * 3 + 100) / 150;
const SPACING = 9.4;
const ROW = 5.2;

// 笔画只用到 M / C / L / Z(绝对坐标)。先展开成折线再按弧长取点,不依赖浏览器的 SVG 接口。
function flatten(path) {
  const tokens = path.match(/[MCLZ]|-?\d+(?:\.\d+)?/g);
  const line = [];
  let start = null;
  let at = null;
  let command = '';
  let index = 0;
  const number = () => Number(tokens[index++]);
  while (index < tokens.length) {
    if (/[MCLZ]/.test(tokens[index])) command = tokens[index++];
    if (command === 'Z') { line.push(start); continue; }
    if (command === 'C') {
      const [x1, y1, x2, y2, x, y] = [number(), number(), number(), number(), number(), number()];
      for (let step = 1; step <= 40; step += 1) {
        const t = step / 40;
        const u = 1 - t;
        line.push([
          u * u * u * at[0] + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * x,
          u * u * u * at[1] + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * y,
        ]);
      }
      at = [x, y];
    } else {
      at = [number(), number()];
      if (command === 'M') start = at;
      line.push(at);
    }
  }
  const lengths = [0];
  for (let i = 1; i < line.length; i += 1) lengths.push(lengths[i - 1] + Math.hypot(line[i][0] - line[i - 1][0], line[i][1] - line[i - 1][1]));
  const total = lengths[lengths.length - 1];
  return {
    total,
    at(distance) {
      const target = Math.min(total, Math.max(0, distance));
      let i = 1;
      while (i < lengths.length - 1 && lengths[i] < target) i += 1;
      const span = lengths[i] - lengths[i - 1] || 1;
      const k = (target - lengths[i - 1]) / span;
      return [line[i - 1][0] + (line[i][0] - line[i - 1][0]) * k, line[i - 1][1] + (line[i][1] - line[i - 1][1]) * k];
    },
  };
}

export function strokePoints(digit) {
  const path = flatten(GLYPHS[digit]);
  const closed = digit === '0';
  const steps = Math.max(2, Math.round(path.total / SPACING));
  const points = [];
  for (const side of [-1, 1]) {
    for (let i = 0; i < steps; i += 1) {
      // 两排错开半格,看起来是一条有厚度的灯带而不是两条线。
      const along = (i + (side > 0 ? 0.5 : 0) * (closed ? 1 : (steps - 1) / steps)) / (closed ? steps : steps - 1);
      const distance = Math.min(1, along) * path.total;
      const [x, y] = path.at(distance);
      const [ax, ay] = path.at(distance - 0.6);
      const [bx, by] = path.at(distance + 0.6);
      const length = Math.hypot(bx - ax, by - ay) || 1;
      points.push({ x: x - ((by - ay) / length) * ROW * side, y: y + ((bx - ax) / length) * ROW * side, z: side * 6 });
    }
  }
  return points;
}

// 贪心配对:每架飞往最近的空位,路线交叉少。
function pair(from, to) {
  const free = new Set(to.map((_, i) => i));
  const order = from.map((_, i) => i).sort((a, b) => from[a].y - from[b].y);
  const target = new Array(from.length).fill(null);
  for (const index of order) {
    let best = -1;
    let bestDistance = Infinity;
    for (const j of free) {
      const d = (from[index].x - to[j].x) ** 2 + (from[index].y - to[j].y) ** 2;
      if (d < bestDistance) { best = j; bestDistance = d; }
    }
    if (best < 0) break;
    free.delete(best);
    target[index] = to[best];
  }
  return target;
}

export function createFormation(random = Math.random) {
  const drones = [];
  ['2', '0', '2', '6'].forEach((digit, slot) => {
    const points = strokePoints(digit);
    const seven = slot === 3 ? pair(points, strokePoints('7')) : null;
    points.forEach((point, index) => {
      const offset = slot * ADVANCE;
      const next = seven ? seven[index] : point;
      drones.push({
        slot,
        from: { x: point.x + offset, y: point.y, z: point.z },
        to: next ? { x: next.x + offset, y: next.y, z: next.z } : null,
        home: random(),
        delay: random(),
        phase: random() * Math.PI * 2,
        swirl: (random() - 0.5) * 2,
      });
    });
  });
  return drones;
}

const smooth = (a, b, x) => {
  const k = Math.min(1, Math.max(0, (x - a) / (b - a)));
  return k * k * k * (k * (k * 6 - 15) + 10);
};

export const TIMELINE = Object.freeze({ gather: 3.4, turn: 5.0, turned: 6.7 });

const COOL = [0.72, 0.88, 1.0];
const WARM = [1.0, 0.78, 0.46];
const FLARE = [1.0, 0.95, 0.86];

// 把编队写进点缓冲(x, y, 半径, 亮度, r, g, b)。box 是编队在画面上的位置。
export function writeFormation(drones, time, box, output, offset, { settled = false } = {}) {
  const scale = box.height / 150;
  const width = (ADVANCE * 3 + 100) * scale;
  const yaw = Math.sin(time * 0.31) * 0.16;
  const cos = Math.cos(yaw);
  const sin = Math.sin(yaw);
  const cx = (ADVANCE * 3 + 100) / 2;
  const t = settled ? TIMELINE.turned + 10 + time : time;
  const radius = Math.max(1.05, Math.min(2.3, scale * 1.9));
  let cursor = offset;
  for (const drone of drones) {
    const turn = smooth(0, 1, (t - TIMELINE.turn - drone.delay * 0.5) / 1.15);
    const target = drone.to || drone.from;
    let x = drone.from.x + (target.x - drone.from.x) * turn;
    let y = drone.from.y + (target.y - drone.from.y) * turn;
    const z = drone.from.z + (target.z - drone.from.z) * turn;
    const arc = Math.sin(turn * Math.PI);
    if (drone.slot === 3) {
      x += arc * drone.swirl * 16;
      y += arc * (drone.swirl * 10 - 8);
    }
    let light = 1;
    if (!drone.to) {
      y += turn * turn * 90;
      light = 1 - smooth(0.2, 0.9, turn);
    }
    x += Math.sin(time * 1.1 + drone.phase) * 0.55;
    y += Math.cos(time * 0.9 + drone.phase * 1.7) * 0.55 + Math.sin(time * 0.6 + x * 0.012) * 1.4;
    const local = x - cx;
    const persp = 1 + (local * sin + z * cos) / 1500;
    let sx = box.x + width / 2 + (local * cos + z * sin) * scale * persp;
    let sy = box.y + (y - 75) * scale * persp + box.height / 2;

    // 升空:从水平线附近分批起飞,飞到自己的位置。
    const rise = smooth(0, 1, (t - 0.15 - drone.home * 0.9 - drone.slot * 0.16) / 1.75);
    if (rise < 1) {
      const startX = box.launchX + (drone.home - 0.5) * box.launchWidth;
      const startY = box.launchY;
      const bend = Math.sin(rise * Math.PI) * drone.swirl * 26;
      sx = startX + (sx - startX) * smooth(0.15, 1, rise) + bend;
      sy = startY + (sy - startY) * rise;
      light *= smooth(0, 0.12, rise) * (0.5 + 0.5 * rise);
    }

    // 换年的一瞬,暖色从最后一位向左推开。
    const wave = t - TIMELINE.turn - 0.7 - (cx * 2 - x) / 520;
    const warm = smooth(0, 0.7, wave);
    const flare = Math.exp(-((wave - 0.2) ** 2) * 14);
    // 之后每隔十来秒有一道亮光扫过。
    const sweep = t > TIMELINE.turned + 2 ? Math.exp(-((((t * 62) % 860) - x - 60) ** 2) / 700) : 0;
    const twinkle = 0.86 + 0.14 * Math.sin(time * 2.3 + drone.phase * 3);
    const gain = light * twinkle * (1.5 + warm * 0.5 + flare * 2.0 + sweep * 1.4);
    for (let channel = 0; channel < 3; channel += 1) {
      const base = COOL[channel] + (WARM[channel] - COOL[channel]) * warm;
      output[cursor + 4 + channel] = base + (FLARE[channel] - base) * Math.min(1, flare * 0.8 + sweep * 0.5);
    }
    output[cursor] = sx;
    output[cursor + 1] = sy;
    output[cursor + 2] = radius * (0.92 + persp * 0.08 + flare * 0.35);
    output[cursor + 3] = gain;
    cursor += 7;
  }
  return cursor;
}
