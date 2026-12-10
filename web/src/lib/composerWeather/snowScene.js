import { BAND, SKY, TAU, clamp, context, seeded } from './common.js';

// Snow: falling flakes, a snow cap that grows on the top edge, and frost in
// two corners of the card (the session composer leaves out the lower one).

export function paintFrost(canvas, seed, dark, width, height) {
  const ctx = context(canvas, width, height);
  const ink = dark ? '221,239,255' : '63,120,177';
  const random = seeded(seed);
  ctx.save();
  ctx.scale(width / height, 1);
  const tint = ctx.createRadialGradient(0, 0, 0, 0, 0, height);
  tint.addColorStop(0, `rgba(${ink},.14)`);
  tint.addColorStop(.4, `rgba(${ink},.045)`);
  tint.addColorStop(1, `rgba(${ink},0)`);
  ctx.fillStyle = tint;
  ctx.fillRect(0, 0, height, height);
  ctx.restore();
  ctx.fillStyle = `rgb(${ink})`;
  for (let i = 0, count = width * height / 55; i < count; i++) {
    const angle = random() * Math.PI / 2;
    const reach = random() ** 1.3;
    ctx.globalAlpha = (.1 + .4 * random()) * (1 - reach) ** 1.3;
    const grain = .45 + random() * .5;
    ctx.fillRect(width * reach * Math.cos(angle), height * reach * Math.sin(angle), grain, grain);
  }
  ctx.strokeStyle = ctx.fillStyle;
  ctx.lineCap = 'round';
  ctx.lineWidth = .55;
  function needle(x, y, angle, length, alpha) {
    const ex = x + Math.cos(angle) * length;
    const ey = y + Math.sin(angle) * length;
    ctx.globalAlpha = alpha;
    ctx.beginPath();
    ctx.moveTo(x, y);
    ctx.lineTo(ex, ey);
    if (length > 6 && random() < .4) {
      const t = .35 + random() * .35;
      const barb = angle + (random() < .5 ? -1 : 1) * (.55 + random() * .3);
      ctx.moveTo(x + (ex - x) * t, y + (ey - y) * t);
      ctx.lineTo(x + (ex - x) * t + Math.cos(barb) * length * .35, y + (ey - y) * t + Math.sin(barb) * length * .35);
    }
    ctx.stroke();
  }
  for (const side of [false, true]) {
    const reach = side ? height : width * .7;
    for (let origin = 5 + random() * 6; origin < reach; origin += 8 + random() * 13) {
      const density = 1 - origin / reach;
      needle(side ? 0 : origin, side ? origin : 0, (side ? 0 : Math.PI / 2) + (random() - .5) * .5,
        2.5 + density * 10 * (.4 + random() * .8), .1 + .45 * density ** 1.4);
    }
  }
  const mesh = Math.min(24, height * .3);
  for (let i = 0, count = mesh * 1.8; i < count; i++) {
    const angle = random() * Math.PI / 2;
    const reach = 2 + random() ** 1.2 * mesh;
    needle(5 + reach * Math.cos(angle), 4 + reach * Math.sin(angle),
      angle + (random() - .5) * 1.4, 2.5 + random() * 4.5, .18 + .26 * (1 - reach / (mesh + 2)));
  }
}

export function snowScene(env, { lowerFrost = true } = {}) {
  const SPACING = 3;
  const MAX_DEPTH = 5.5;
  const random = Math.random;
  let width = 0, height = 0, inset = 16;
  let color, gradient, frost = null;
  let depths = [], flakes = [], puffs = [], lastPuff = -Infinity;

  function edge(index) {
    const x = index * SPACING;
    return clamp((Math.min(x, width - x) - inset) / 16, 0, 1);
  }
  function flake(initial) {
    return { x: random() * width, y: initial ? random() * SKY : -3,
      speed: 13 + random() * 16, radius: .65 + random(), phase: random() * TAU };
  }
  function dot(ctx, p, alpha) {
    ctx.globalAlpha = alpha;
    ctx.beginPath();
    ctx.arc(p.x, p.y, p.radius, 0, TAU);
    ctx.fill();
  }
  function theme() {
    color = env.dark ? '241,248,255' : '91,148,201';
    gradient = env.sky.createLinearGradient(0, SKY - MAX_DEPTH, 0, SKY + .5);
    gradient.addColorStop(0, env.dark ? '#fff' : '#ecf6ff');
    gradient.addColorStop(1, env.dark ? '#c6d9ef' : '#a1c6e5');
    const upper = document.createElement('canvas');
    const lower = document.createElement('canvas');
    paintFrost(upper, 112, env.dark, 220, 120);
    paintFrost(lower, 239, env.dark, 88, 44);
    frost = { upper, lower };
  }

  function drawFall(ctx) {
    ctx.fillStyle = `rgb(${color})`;
    for (const p of flakes) dot(ctx, p, clamp(p.y / 22, 0, .75));
  }

  return {
    theme,
    drawFall,
    resize() {
      width = env.width;
      height = env.height;
      inset = env.inset;
      theme();
      depths = Array.from({ length: Math.ceil(width / SPACING) + 1 }, (_, i) =>
        edge(i) * (2.4 + Math.sin(i * .14) + .65 * Math.cos(i * .46)));
      flakes = Array.from({ length: Math.min(34, Math.ceil(width / 15)) }, () => flake(true));
    },
    update(dt) {
      for (const p of flakes) {
        p.x += Math.sin(env.clock + p.phase) * 8 * dt;
        p.y += p.speed * dt;
        const i = Math.round(p.x / SPACING);
        if (edge(i) > 0 && p.y >= SKY - depths[i]) {
          for (let j = Math.max(0, i - 2); j <= Math.min(depths.length - 1, i + 2); j++) {
            depths[j] = Math.min(MAX_DEPTH * edge(j), depths[j] + .48 / (1 + Math.abs(i - j)));
          }
          Object.assign(p, flake(false));
        } else if (p.y > BAND) Object.assign(p, flake(false));
      }
      puffs = puffs.filter(p => p.age < p.life);
      for (const p of puffs) {
        p.age += dt;
        p.x += p.vx * dt;
        p.y += p.vy * dt;
        p.vy += 66 * dt;
      }
    },
    drawSky(ctx) {
      drawFall(ctx);
      for (const p of puffs) dot(ctx, p, Math.max(0, 1 - p.age / p.life) * .8);
      ctx.globalAlpha = 1;
      ctx.fillStyle = gradient;
      ctx.beginPath();
      ctx.moveTo(inset, SKY);
      for (let i = Math.ceil(inset / SPACING); i * SPACING < width - inset; i++) ctx.lineTo(i * SPACING, SKY - depths[i]);
      ctx.lineTo(width - inset, SKY);
      ctx.closePath();
      ctx.fill();
    },
    drawGlass(ctx) {
      const w = Math.min(220, width * .5);
      ctx.save();
      ctx.translate(width, 0);
      ctx.scale(-1, 1);
      ctx.drawImage(frost.upper, 0, 0, w, w * 120 / 220);
      ctx.restore();
      if (!lowerFrost) return;
      const lw = Math.min(88, width * .22);
      ctx.save();
      ctx.translate(0, height);
      ctx.scale(1, -1);
      ctx.drawImage(frost.lower, 0, 0, lw, lw * 44 / 88);
      ctx.restore();
    },
    disturb(cleared) {
      const now = performance.now();
      if (!cleared && now - lastPuff < 90) return;
      lastPuff = now;
      for (let i = 0; i < depths.length; i++) depths[i] *= cleared ? .05 : .74;
      for (let i = 0; i < (cleared ? 22 : 5); i++) {
        puffs.push({ x: inset + random() * (width - 2 * inset), y: SKY - 2,
          vx: (random() - .5) * 48, vy: -12 - random() * 28,
          radius: .7 + random(), age: 0, life: .7 + random() * .45 });
      }
    },
  };
}
