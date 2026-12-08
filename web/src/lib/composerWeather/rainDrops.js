import { TAU } from './common.js';

// Water drops for the rain scene. A drop is painted like a clear dome lit from
// the upper left: darker towards the light, light gathered at the lower right
// inside, a sharp highlight, and a soft shadow on the glass. Each outline is
// baked at a few sizes and scaled when it is drawn.
const HALF = [8, 16, 32];
const LUMPS = [[.04, .4, .02, 1.9], [.055, 2.2, .018, .3], [.03, 3.6, .03, 4.4], [.05, 5.1, .022, 2.8]];

// `point` narrows the top (0 = oval, towards 1 = teardrop); `lump` makes the
// outline slightly uneven. Returns the path and the height of the widest part.
function dropPath(rx, ry, point, [a, p, b, q] = [0, 0, 0, 0]) {
  const points = [];
  let widest = 0, head = 0;
  for (let k = 0; k < 56; k++) {
    const t = k / 56 * TAU;
    const lump = 1 + a * Math.cos(2 * t + p) + b * Math.cos(3 * t + q);
    const x = Math.sin(t) * Math.abs(Math.sin(t / 2)) ** point * lump;
    const y = -Math.cos(t) * lump;
    if (Math.abs(x) > widest) {
      widest = Math.abs(x);
      head = y;
    }
    points.push([x, y]);
  }
  const path = new Path2D();
  points.forEach(([x, y], k) => (k ? path.lineTo(x / widest * rx, y * ry) : path.moveTo(x / widest * rx, y * ry)));
  path.closePath();
  return { path, head: head * ry };
}

function paintDrop(ctx, { path, head }, rx, ry, tone, rim, tail) {
  ctx.save();
  ctx.shadowColor = tone.shadow;
  ctx.shadowBlur = rx * .5;
  ctx.shadowOffsetX = rx * .08;
  ctx.shadowOffsetY = rx * .26;
  const body = ctx.createLinearGradient(-rx * .7, head - rx * .85, rx * .55, head + rx * .9);
  body.addColorStop(0, tone.dark);
  body.addColorStop(.5, tone.mid);
  body.addColorStop(1, tone.light);
  ctx.fillStyle = body;
  ctx.fill(path);
  ctx.restore();

  ctx.save();
  ctx.clip(path);
  const gx = rx * .22, gy = head + rx * .42;
  const glow = ctx.createRadialGradient(gx, gy, 0, gx, gy, rx * .9);
  glow.addColorStop(0, tone.glow);
  glow.addColorStop(1, tone.glow0);
  ctx.fillStyle = glow;
  ctx.fillRect(-rx * 1.3, -ry * 1.3, rx * 2.6, ry * 2.6);
  if (rim) {
    const edge = ctx.createLinearGradient(-rx * .8, head - rx * .8, rx * .8, head + rx * .8);
    edge.addColorStop(0, tone.rimDark);
    edge.addColorStop(.55, tone.rimMid);
    edge.addColorStop(1, tone.rimLight);
    ctx.strokeStyle = edge;
    ctx.lineWidth = rx * .2;
    ctx.stroke(path);
  }
  const hx = -rx * .33, hy = head - rx * .4;
  ctx.translate(hx, hy);
  ctx.rotate(-.6);
  ctx.scale(1, .62);
  const spec = ctx.createRadialGradient(0, 0, 0, 0, 0, rx * (rim ? .3 : .36));
  spec.addColorStop(0, tone.spec);
  spec.addColorStop(.5, tone.spec);
  spec.addColorStop(1, tone.spec0);
  ctx.fillStyle = spec;
  ctx.beginPath();
  ctx.arc(0, 0, rx * .4, 0, TAU);
  ctx.fill();
  ctx.restore();
  if (rim) {
    ctx.fillStyle = tone.glint;
    ctx.beginPath();
    ctx.arc(rx * .4, head + rx * .46, rx * .07, 0, TAU);
    ctx.fill();
  }
  if (tail) {
    // A running drop thins out upwards into its track.
    ctx.save();
    ctx.globalCompositeOperation = 'destination-out';
    const fade = ctx.createLinearGradient(0, -ry - rx * .6, 0, head - rx * .7);
    fade.addColorStop(0, 'rgba(0,0,0,.9)');
    fade.addColorStop(1, 'rgba(0,0,0,0)');
    ctx.fillStyle = fade;
    ctx.fillRect(-rx * 2, -ry - rx, rx * 4, ry + rx + head);
    ctx.restore();
  }
}

function bakeDrop(tone, aspect, point, lump, rim, tail = false) {
  return HALF.map((half) => {
    const ry = half * aspect;
    const pad = Math.ceil(half * .7) + 2;
    const canvas = document.createElement('canvas');
    canvas.width = (half + pad) * 2;
    canvas.height = Math.ceil(ry + pad) * 2;
    const ctx = canvas.getContext('2d');
    ctx.translate(canvas.width / 2, canvas.height / 2);
    paintDrop(ctx, dropPath(half, ry, point, lump), half, ry, tone, rim, tail);
    return { canvas, half, ry };
  });
}

// Every sprite the rain needs for one palette: a soft bead without a rim for
// the smallest drops, a few uneven resting outlines, and two running shapes.
export const DROP_SHAPES = LUMPS.length;
export function dropSprites(tone) {
  return {
    dew: bakeDrop(tone, 1, 0, undefined, false),
    beads: LUMPS.map(lump => bakeDrop(tone, 1.08, .16, lump, true)),
    slow: bakeDrop(tone, 1.25, .32, LUMPS[0], true, true),
    fast: bakeDrop(tone, 1.9, .72, LUMPS[2], true, true),
  };
}

// Draws a baked drop `rx` wide and `ry` tall (half sizes) standing on `bottom`;
// `ratio` is device pixels per CSS pixel, to pick the sharpest size.
export function stamp(ctx, set, ratio, x, bottom, rx, ry, alpha) {
  if (alpha <= .01 || rx <= 0) return;
  const sprite = set.find(s => s.half >= rx * ratio) || set[set.length - 1];
  const w = sprite.canvas.width * rx / sprite.half;
  const h = sprite.canvas.height * ry / sprite.ry;
  ctx.globalAlpha = alpha;
  ctx.drawImage(sprite.canvas, x - w / 2, bottom - ry - h / 2, w, h);
}
