// Dimensions are CSS pixels. All snow lives in a narrow strip above the card.
const SKY = 96;
const BAND = SKY + 8;
const SPACING = 3;
const MAX_DEPTH = 5.5;
const FRAME_MS = 1000 / 30;
const TAU = 2 * Math.PI;

function canvasContext(canvas, width, height) {
  const ratio = Math.min(window.devicePixelRatio || 1, 2);
  canvas.width = Math.max(1, Math.round(width * ratio));
  canvas.height = Math.max(1, Math.round(height * ratio));
  const ctx = canvas.getContext('2d');
  ctx?.setTransform(ratio, 0, 0, ratio, 0, 0);
  return ctx;
}

// Frost on glass, painted with (0, 0) as the card corner; CSS mirrors each canvas
// into its corner. A seeded generator keeps the pattern stable across repaints.
export function paintFrost(canvas, seed, dark, width, height) {
  const ctx = canvasContext(canvas, width, height);
  if (!ctx) return;
  const ink = dark ? '221,239,255' : '63,120,177';
  function random() {
    seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
    return seed / 4294967296;
  }
  // A faint tint, strongest in the corner and stretched along the long edge.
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
      ctx.lineTo(x + (ex - x) * t + Math.cos(barb) * length * .35,
        y + (ey - y) * t + Math.sin(barb) * length * .35);
    }
    ctx.stroke();
  }
  // Short straight needles hang from the long edge and reach in from the short one.
  for (const side of [false, true]) {
    const reach = side ? height : width * .7;
    for (let origin = 5 + random() * 6; origin < reach; origin += 8 + random() * 13) {
      const density = 1 - origin / reach;
      needle(side ? 0 : origin, side ? origin : 0,
        (side ? 0 : Math.PI / 2) + (random() - .5) * .5,
        2.5 + density * 10 * (.4 + random() * .8), .1 + .45 * density ** 1.4);
    }
  }
  // A small crisscross of crystals fills the corner itself.
  const mesh = Math.min(24, height * .3);
  for (let i = 0, count = mesh * 1.8; i < count; i++) {
    const angle = random() * Math.PI / 2;
    const reach = 2 + random() ** 1.2 * mesh;
    needle(5 + reach * Math.cos(angle), 4 + reach * Math.sin(angle),
      angle + (random() - .5) * 1.4, 2.5 + random() * 4.5, .18 + .26 * (1 - reach / (mesh + 2)));
  }
}

export function mountComposerSnow(canvas, dark) {
  const motion = window.matchMedia('(prefers-reduced-motion: reduce)');
  const color = dark ? '241,248,255' : '91,148,201';
  let width = 0;
  let inset = 0;
  let ctx;
  let gradient;
  let depths = [];
  let flakes = [];
  let puffs = [];
  let visible = false;
  let frame = 0;
  let lastFrame = null;
  let lastPuff = -Infinity;
  function flake(initial) {
    return { x: Math.random() * width, y: initial ? Math.random() * SKY : -3,
      speed: 13 + Math.random() * 16, radius: .65 + Math.random(), phase: Math.random() * TAU };
  }
  function dot(p, alpha) {
    ctx.globalAlpha = alpha;
    ctx.beginPath();
    ctx.arc(p.x, p.y, p.radius, 0, TAU);
    ctx.fill();
  }
  function edge(index) {
    const x = index * SPACING;
    return Math.max(0, Math.min(1, (Math.min(x, width - x) - inset) / 16));
  }
  function draw(dt, time) {
    if (!ctx) return;
    ctx.clearRect(0, 0, width, BAND);
    ctx.fillStyle = `rgb(${color})`;
    if (!motion.matches) {
      for (const p of flakes) {
        p.x += Math.sin(time + p.phase) * 8 * dt;
        p.y += p.speed * dt;
        const i = Math.round(p.x / SPACING);
        if (edge(i) > 0 && p.y >= SKY - depths[i]) {
          for (let j = Math.max(0, i - 2); j <= Math.min(depths.length - 1, i + 2); j++) {
            depths[j] = Math.min(MAX_DEPTH * edge(j), depths[j] + .48 / (1 + Math.abs(i - j)));
          }
          Object.assign(p, flake(false));
        } else if (p.y > BAND) Object.assign(p, flake(false));
        dot(p, Math.max(0, Math.min(.75, p.y / 22)));
      }
      puffs = puffs.filter(p => p.age < p.life);
      for (const p of puffs) {
        p.age += dt;
        p.x += p.vx * dt;
        p.y += p.vy * dt;
        p.vy += 66 * dt;
        dot(p, Math.max(0, 1 - p.age / p.life) * .8);
      }
    }
    ctx.globalAlpha = 1;
    ctx.fillStyle = gradient;
    ctx.beginPath();
    ctx.moveTo(inset, SKY);
    for (let i = Math.ceil(inset / SPACING); i * SPACING < width - inset; i++) {
      ctx.lineTo(i * SPACING, SKY - depths[i]);
    }
    ctx.lineTo(width - inset, SKY);
    ctx.closePath();
    ctx.fill();
  }
  function tick(time) {
    if (lastFrame === null || time - lastFrame >= FRAME_MS - 1) {
      draw(lastFrame === null ? 0 : Math.min((time - lastFrame) / 1000, .06), time / 1000);
      lastFrame = time;
    }
    frame = requestAnimationFrame(tick);
  }
  function sync() {
    cancelAnimationFrame(frame);
    lastFrame = null;
    if (document.hidden || !visible || !ctx) return;
    if (motion.matches) {
      puffs = [];
      draw(0, 0);
    } else frame = requestAnimationFrame(tick);
  }
  function resize() {
    width = canvas.clientWidth;
    if (!width) return;
    ctx = canvasContext(canvas, width, BAND);
    if (!ctx) return;
    inset = Math.min(width / 2, parseFloat(getComputedStyle(canvas.parentElement).borderTopRightRadius) || 12);
    gradient = ctx.createLinearGradient(0, SKY - MAX_DEPTH, 0, SKY + .5);
    gradient.addColorStop(0, dark ? '#fff' : '#ecf6ff');
    gradient.addColorStop(1, dark ? '#c6d9ef' : '#a1c6e5');
    depths = Array.from({ length: Math.ceil(width / SPACING) + 1 }, (_, i) =>
      edge(i) * (2.4 + Math.sin(i * .14) + .65 * Math.cos(i * .46)));
    flakes = Array.from({ length: Math.min(34, Math.ceil(width / 15)) }, () => flake(true));
    sync();
  }
  const resizeObserver = new ResizeObserver(resize);
  const intersection = new IntersectionObserver(([entry]) => {
    visible = entry.isIntersecting;
    sync();
  });
  resizeObserver.observe(canvas);
  intersection.observe(canvas.parentElement);
  motion.addEventListener('change', sync);
  document.addEventListener('visibilitychange', sync);
  resize();
  return {
    disturb(cleared) {
      const now = performance.now();
      if (!visible || document.hidden || motion.matches || (!cleared && now - lastPuff < 90)) return;
      lastPuff = now;
      for (let i = 0; i < depths.length; i++) depths[i] *= cleared ? .05 : .74;
      for (let i = 0; i < (cleared ? 22 : 5); i++) {
        puffs.push({ x: inset + Math.random() * (width - 2 * inset), y: SKY - 2,
          vx: (Math.random() - .5) * 48, vy: -12 - Math.random() * 28,
          radius: .7 + Math.random(), age: 0, life: .7 + Math.random() * .45 });
      }
    },
    dispose() {
      cancelAnimationFrame(frame);
      resizeObserver.disconnect();
      intersection.disconnect();
      motion.removeEventListener('change', sync);
      document.removeEventListener('visibilitychange', sync);
    },
  };
}
