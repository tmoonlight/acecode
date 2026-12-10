import { ART } from './art.js';
import { SKY, SKY_TUNE, TAU, clamp, drawSkyWash, offscreen } from './common.js';

// Sunny: the whole sun sits in a patch of blue sky above the card's right
// side: a bright core with a starburst (generated photo), a wide soft bloom,
// a faint ring halo, and lens-flare ghosts (round, six-bladed and one large
// soft disc) strung along the line from the sun toward the pointer. The light
// spreads evenly, never as a beam; sparkles float near the sun and a cool
// glint runs along the top edge.
// Positions are card coordinates: (0, 0) is the card's top-left corner.

// Position along the flare line, size, and which ghost: a bokeh from the sheet,
// or -1 for the large soft disc.
const FLARE_LINE = [
  { at: .24, size: 12, art: 0 }, { at: .36, size: 7, art: 2 }, { at: .48, size: 20, art: 5 },
  { at: .6, size: 10, art: 7 }, { at: .74, size: 44, art: -1 }, { at: .9, size: 16, art: 6 },
  { at: 1.06, size: 26, art: 10 },
];

function softDot() {
  const [canvas, ctx] = offscreen(16, 16);
  const fill = ctx.createRadialGradient(8, 8, 0, 8, 8, 8);
  fill.addColorStop(0, 'rgba(255,255,255,1)');
  fill.addColorStop(.35, 'rgba(240,246,255,.55)');
  fill.addColorStop(1, 'rgba(230,240,255,0)');
  ctx.fillStyle = fill;
  ctx.fillRect(0, 0, 16, 16);
  return canvas;
}

// A large, barely-there ghost disc with a slightly brighter rim.
function softDisc(tint) {
  const [canvas, ctx] = offscreen(64, 64);
  const fill = ctx.createRadialGradient(32, 32, 0, 32, 32, 32);
  fill.addColorStop(0, `rgba(${tint},.22)`);
  fill.addColorStop(.72, `rgba(${tint},.3)`);
  fill.addColorStop(.88, `rgba(${tint},.42)`);
  fill.addColorStop(1, `rgba(${tint},0)`);
  ctx.fillStyle = fill;
  ctx.fillRect(0, 0, 64, 64);
  return canvas;
}

// The bokeh sheet is warm; sunlight here is white, so drain most of the colour,
// lift it toward white and, on a light page, give it a pale sky-blue cast.
function neutralBokeh(image, tint) {
  const canvas = document.createElement('canvas');
  canvas.width = image.width;
  canvas.height = image.height;
  const ctx = canvas.getContext('2d');
  ctx.drawImage(image, 0, 0);
  ctx.globalCompositeOperation = 'saturation';
  ctx.fillStyle = 'rgba(128,128,128,.85)';
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  ctx.globalCompositeOperation = 'screen';
  ctx.fillStyle = 'rgba(255,255,255,.6)';
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  if (tint) {
    ctx.globalCompositeOperation = 'multiply';
    ctx.fillStyle = tint;
    ctx.fillRect(0, 0, canvas.width, canvas.height);
  }
  ctx.globalCompositeOperation = 'destination-in';
  ctx.drawImage(image, 0, 0);
  return canvas;
}

// `corner`: the session composer's small sky. Only the sun and its halo, no flare
// and no sparkles, and the blue gathers behind the sun.
export function sunScene(env, { corner = false } = {}) {
  const random = Math.random;
  let width = 0, height = 0, inset = 16, pal, dot, disc, ghosts = [];
  let sun = { x: 0, y: 0 }, motes = [], flare = [], glint = null, nextGlint = env.clock + 1.2;
  // The diagonal flare crosses the text; it fades out while there is text and back when cleared.
  let flareLevel = env.typing ? 0 : 1;
  let aim = null, target = null;

  function theme() {
    pal = env.dark ? {
      bloom: .5, ring: .085, spill: .1, ghost: .4,
      edge: '225,238,255', glint: '255,255,255', tint: 'rgb(214,232,255)', disc: '200,224,255',
    } : {
      bloom: .92, ring: .13, spill: .06, ghost: .6,
      edge: '140,182,238', glint: '180,212,250', tint: 'rgb(170,204,250)', disc: '150,192,248',
    };
    dot = softDot();
    disc = softDisc(pal.disc);
    ghosts = ART.bokeh.map(image => neutralBokeh(image, pal.tint));
    ringArt = makeRing();
  }
  function mote(initial) {
    const angle = random() * TAU;
    const reach = 40 + random() * 170;
    return { x: sun.x + Math.cos(angle) * reach, y: initial ? sun.y + Math.sin(angle) * reach * .7 : sun.y + 120,
      vx: (random() - .5) * 6, vy: -(2 + random() * 5), size: 2 + random() * 3, phase: random() * TAU };
  }
  function startGlint() {
    glint = { from: width - inset - 4, x: width - inset - 4, speed: 230 + random() * 90 };
    nextGlint = env.clock + 6 + random() * 5;
  }
  function radial(ctx, x, y, radius, stops) {
    const fill = ctx.createRadialGradient(x, y, 0, x, y, radius);
    for (const [at, colour] of stops) fill.addColorStop(at, colour);
    ctx.fillStyle = fill;
    ctx.fillRect(x - radius, y - radius, radius * 2, radius * 2);
  }
  // Blue sky: an ellipse centred on the card (symmetric left and right) at the
  // sun's height, fading out well before the layer's edges.
  function skyPatch(ctx) {
    drawSkyWash(ctx, width, SKY_TUNE.sunny[env.dark ? 'dark' : 'light'], corner ? .72 : .5);
  }
  // The halo: a wide, faint ring, warm on its inner side and diffusing outward,
  // uneven around its circumference (parts of it all but vanish). Rendered once
  // per theme and turned very slowly.
  const RING_R = 128;
  const RING_SIZE = (RING_R + 84) * 2;
  let ringArt = null;
  function makeRing() {
    const [canvas, ctx] = offscreen(RING_SIZE, RING_SIZE);
    const c = RING_SIZE / 2;
    const outer = RING_R + 84;
    const at = r => clamp(r / outer, 0, 1);
    const a = pal.ring;
    const fill = ctx.createRadialGradient(c, c, 0, c, c, outer);
    fill.addColorStop(at(RING_R - 38), 'rgba(255,255,255,0)');
    fill.addColorStop(at(RING_R - 12), `rgba(255,222,200,${a * .45})`);
    fill.addColorStop(at(RING_R), `rgba(255,255,255,${a})`);
    fill.addColorStop(at(RING_R + 20), `rgba(200,222,255,${a * .5})`);
    fill.addColorStop(at(RING_R + 52), `rgba(200,222,255,${a * .14})`);
    fill.addColorStop(1, 'rgba(200,222,255,0)');
    ctx.fillStyle = fill;
    ctx.fillRect(0, 0, RING_SIZE, RING_SIZE);
    if (ctx.createConicGradient) {
      const uneven = ctx.createConicGradient(0, c, c);
      for (const [t, v] of [[0, .3], [.14, .85], [.3, .45], [.46, 1], [.62, .2], [.78, .7], [.9, .25], [1, .3]]) {
        uneven.addColorStop(t, `rgba(0,0,0,${v})`);
      }
      ctx.globalCompositeOperation = 'destination-in';
      ctx.fillStyle = uneven;
      ctx.fillRect(0, 0, RING_SIZE, RING_SIZE);
    }
    return canvas;
  }
  function drawRing(ctx) {
    if (!ringArt) return;
    ctx.save();
    ctx.translate(sun.x, sun.y);
    ctx.rotate(env.clock * .015);
    ctx.drawImage(ringArt, -RING_SIZE / 2, -RING_SIZE / 2, RING_SIZE, RING_SIZE);
    ctx.restore();
  }
  function drawSun(ctx) {
    const pulse = 1 + .03 * Math.sin(env.clock * .8);
    radial(ctx, sun.x, sun.y, 125 * pulse, [[0, `rgba(255,255,255,${pal.bloom})`],
      [.12, `rgba(255,255,255,${pal.bloom * .75})`], [.36, `rgba(255,255,255,${pal.bloom * .26})`],
      [1, 'rgba(255,255,255,0)']]);
    if (ART.sun) {
      const size = 210;
      ctx.drawImage(ART.sun, sun.x - size / 2, sun.y - size / 2, size, size);
    }
    radial(ctx, sun.x, sun.y, 17, [[0, 'rgba(255,255,255,1)'], [.6, 'rgba(255,255,255,.95)'],
      [1, 'rgba(255,255,255,0)']]);
  }
  function placeFlare() {
    const goal = target || { x: width * .32, y: height * .75 };
    const dx = goal.x - sun.x;
    const dy = goal.y - sun.y;
    const length = Math.hypot(dx, dy) || 1;
    for (const g of flare) {
      const t = g.at + .015 * Math.sin(env.clock * .25 + g.drift);
      g.x = sun.x + dx * t - dy / length * g.side;
      g.y = sun.y + dy * t + dx / length * g.side;
    }
  }
  function drawFlare(ctx) {
    if (flareLevel < .01) return;
    for (const g of flare) {
      const art = g.art < 0 ? disc : ghosts[g.art % ghosts.length];
      if (!art) continue;
      ctx.globalAlpha = flareLevel * pal.ghost * (.65 + .35 * Math.sin(env.clock * .9 + g.phase));
      const h = g.size * art.height / art.width;
      ctx.drawImage(art, g.x - g.size / 2, g.y - h / 2, g.size, h);
    }
    ctx.globalAlpha = 1;
  }

  return {
    theme,
    resize() {
      width = env.width;
      height = env.height;
      inset = env.inset;
      sun = { x: width - 96, y: -112 };
      theme();
      motes = Array.from({ length: Math.round(width / 34) }, () => mote(true));
      if (!flare.length) {
        flare = FLARE_LINE.map(g => ({ ...g, side: (random() - .5) * 18, phase: random() * TAU, drift: random() * TAU }));
      }
      target = target || { x: width * .32, y: height * .75 };
      placeFlare();
    },
    update(dt) {
      flareLevel += ((env.typing ? 0 : 1) - flareLevel) * Math.min(1, dt * 6);
      for (const m of motes) {
        m.x += (m.vx + Math.sin(env.clock * .6 + m.phase) * 3) * dt;
        m.y += m.vy * dt;
        if (Math.hypot(m.x - sun.x, (m.y - sun.y) / .7) > 230) Object.assign(m, mote(false));
      }
      if (glint) {
        glint.x -= glint.speed * dt;
        if (glint.x < inset) glint = null;
      } else if (env.clock > nextGlint) startGlint();
      const goal = aim || { x: width * .32, y: height * .75 };
      const follow = Math.min(1, dt * 3);
      target.x += (goal.x - target.x) * follow;
      target.y += (goal.y - target.y) * follow;
      placeFlare();
    },
    // Behind the card: the card itself hides whatever falls behind it.
    drawBack(ctx) {
      skyPatch(ctx);
      drawRing(ctx);
      drawSun(ctx);
      if (corner) return;
      drawFlare(ctx);
      for (const m of motes) {
        ctx.globalAlpha = .25 + .6 * (.5 + .5 * Math.sin(env.clock * 2.2 + m.phase));
        ctx.drawImage(dot, m.x - m.size / 2, m.y - m.size / 2, m.size, m.size);
      }
      ctx.globalAlpha = 1;
    },
    drawSky(ctx) {
      const rim = ctx.createLinearGradient(width - inset, 0, width * .3, 0);
      rim.addColorStop(0, `rgba(${pal.edge},.75)`);
      rim.addColorStop(1, `rgba(${pal.edge},0)`);
      ctx.strokeStyle = rim;
      ctx.lineWidth = 1.2;
      ctx.beginPath();
      ctx.moveTo(inset, SKY - .3);
      ctx.lineTo(width - inset, SKY - .3);
      ctx.stroke();
      if (!glint) return;
      const alpha = Math.sin(Math.PI * clamp((glint.from - glint.x) / (glint.from - inset), 0, 1));
      const streak = ctx.createLinearGradient(glint.x - 70, 0, glint.x + 70, 0);
      streak.addColorStop(0, `rgba(${pal.glint},0)`);
      streak.addColorStop(.5, `rgba(${pal.glint},${.75 * alpha})`);
      streak.addColorStop(1, `rgba(${pal.glint},0)`);
      ctx.fillStyle = streak;
      ctx.fillRect(glint.x - 70, SKY - .9, 140, 1.2);
      ctx.save();
      ctx.translate(glint.x, SKY - .3);
      ctx.scale(1, .16);
      const spot = ctx.createRadialGradient(0, 0, 0, 0, 0, 20);
      spot.addColorStop(0, `rgba(${pal.glint},${.95 * alpha})`);
      spot.addColorStop(1, `rgba(${pal.glint},0)`);
      ctx.fillStyle = spot;
      ctx.fillRect(-20, -20, 40, 40);
      ctx.restore();
    },
    // On the card: an even, soft spill of light from the sun's direction, and the ghosts.
    drawGlass(ctx) {
      radial(ctx, sun.x, sun.y, 360, [[0, `rgba(255,255,255,${pal.spill * 2})`],
        [.45, `rgba(255,255,255,${pal.spill})`], [1, 'rgba(255,255,255,0)']]);
      drawFlare(ctx);
    },
    pointer(x, y, inside) {
      aim = inside ? { x, y } : null;
      return '';
    },
    disturb(cleared) {
      if (cleared) {
        startGlint();
        return;
      }
      const m = mote(false);
      m.x = width - inset - random() * 300;
      m.y = -2;
      m.vy = -(10 + random() * 12);
      motes.push(m);
      if (motes.length > width / 22) motes.shift();
    },
  };
}
