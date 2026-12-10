// Shared geometry and helpers for the composer weather.
// All sizes are CSS pixels. The layers share one coordinate idea:
//   back  - behind the card, reaching past it on three sides; drawn in card coordinates
//   sky   - strip above the card; y = SKY is the card's outer top edge
//   glass - the card itself, clipped to its rounded corners, fades while typing
//   drip  - strip below the card for water falling off the bottom edge
export const SKY = 120;
export const BAND = SKY + 10;
export const DRIP = 40;
export const SKY_PAD = 60;       // the sky strip reaches this far past each side of the card
export const BACK_SIDE = 180;    // the back layer reaches at most this far past each side
export const BACK_TOP = 300;     // and at most this far above the card
export const TAU = Math.PI * 2;

export function context(canvas, width, height) {
  const ratio = Math.min(window.devicePixelRatio || 1, 2);
  canvas.width = Math.max(1, Math.round(width * ratio));
  canvas.height = Math.max(1, Math.round(height * ratio));
  const ctx = canvas.getContext('2d');
  ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
  return ctx;
}

export function offscreen(width, height) {
  const canvas = document.createElement('canvas');
  return [canvas, context(canvas, width, height)];
}

export function seeded(seed) {
  return () => {
    seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
    return seed / 4294967296;
  };
}

export const clamp = (value, low, high) => Math.max(low, Math.min(high, value));

// The blue sky behind sunny and cloudy, per theme. `alpha` is the strength at the
// centre, `mid` how much of it is left halfway out, `width` the horizontal radius
// as a share of the card width, `height` the vertical squash, `y` the centre's
// height in card coordinates (negative = above the card). Tuned by eye.
export const SKY_TUNE = {
  sunny: {
    light: { color: '#4a88de', alpha: .24, mid: .62, width: .78, height: .8, y: -92 },
    dark: { color: '#38609f', alpha: .32, mid: .62, width: .78, height: .42, y: -92 },
  },
  cloudy: {
    light: { color: '#789ccc', alpha: .42, mid: .5, width: .8, height: .34, y: -70 },
    dark: { color: '#56688a', alpha: .16, mid: .5, width: .8, height: .34, y: -70 },
  },
};

function hexRgb(hex) {
  const n = parseInt(hex.slice(1), 16);
  return `${n >> 16 & 255},${n >> 8 & 255},${n & 255}`;
}

// One elliptical wash of sky colour, centred on the card left-to-right unless told otherwise.
export function drawSkyWash(ctx, width, tune, centre = .5) {
  const r = width * tune.width;
  const rgb = hexRgb(tune.color);
  ctx.save();
  ctx.translate(width * centre, tune.y);
  ctx.scale(1, tune.height);
  const fill = ctx.createRadialGradient(0, 0, 0, 0, 0, r);
  fill.addColorStop(0, `rgba(${rgb},${tune.alpha})`);
  fill.addColorStop(.5, `rgba(${rgb},${tune.alpha * tune.mid})`);
  fill.addColorStop(1, `rgba(${rgb},0)`);
  ctx.fillStyle = fill;
  ctx.fillRect(-r, -r, r * 2, r * 2);
  ctx.restore();
}
