import { BAND, DRIP, SKY, TAU, clamp } from './common.js';
import { DROP_SHAPES, dropSprites, stamp } from './rainDrops.js';

// Rain (light / medium / heavy) and thunderstorm. Streaks fall onto a thin
// water film on the top edge. On the glass, drops land clean and apart, a few
// keep growing, and each lets go at its own size: it runs down in fits and
// starts, swallows what is in its way, leaves a wet track that breaks into a
// few small beads, and drips off the bottom edge. Hover jiggles a drop, a
// click knocks it off. Typing sweeps the glass: every drop lets go and runs
// off, so the layer never has to fade. The storm adds wind, a dark band,
// lightning and thunder.

const REST = 0, RUN = 1, FALL = 2;
// Drop sizes follow the weight of the rain streaks above the card (about a
// pixel wide), so the glass and the sky read as the same rain. Larger drops
// were tried and looked like a different, heavier rain than the one falling.
const MIN_R = 1.15;       // nothing smaller lands: specks read as dirt, not water
const MAX_R = 3.8;
const WAKE_LIFE = 1.9;    // seconds a wet track stays visible

function rainPalette(dark, storm) {
  return dark ? {
    rain: storm ? '180,200,235' : '196,221,255',
    filmTop: 'rgba(150,195,245,.42)', filmBottom: 'rgba(110,160,220,.14)',
    filmLine: 'rgba(205,228,255,.78)', filmGloss: 'rgba(255,255,255,.3)', neck: 'rgba(190,218,250,.45)',
    band: 'rgba(0,0,0,.4)', flash: '205,220,255', flashAlpha: .2,
    bolt: 'rgba(205,218,255,.95)', boltGlow: 'rgba(150,180,255,.9)', boltCore: '#fff', spark: '225,235,255',
    wake: '176,206,240', wakeAlpha: .1,
    drop: {
      shadow: 'rgba(0,0,0,.55)',
      dark: 'rgba(6,10,18,.5)', mid: 'rgba(120,150,190,.1)', light: 'rgba(176,206,240,.2)',
      glow: 'rgba(208,230,255,.6)', glow0: 'rgba(208,230,255,0)',
      rimDark: 'rgba(214,230,250,.26)', rimMid: 'rgba(200,220,245,.08)', rimLight: 'rgba(228,240,255,.78)',
      spec: 'rgba(255,255,255,.95)', spec0: 'rgba(255,255,255,0)', glint: 'rgba(255,255,255,.5)',
    },
  } : {
    rain: storm ? '74,108,156' : '96,146,200',
    filmTop: 'rgba(120,172,225,.45)', filmBottom: 'rgba(160,200,240,.16)',
    filmLine: 'rgba(78,135,196,.72)', filmGloss: 'rgba(255,255,255,.95)', neck: 'rgba(96,146,200,.5)',
    band: 'rgba(70,85,110,.22)', flash: '150,170,255', flashAlpha: .16,
    bolt: 'rgba(112,130,235,.95)', boltGlow: 'rgba(120,150,255,.85)', boltCore: 'rgba(255,255,255,.95)', spark: '130,150,250',
    wake: '98,142,198', wakeAlpha: .17,
    drop: {
      shadow: 'rgba(44,78,124,.34)',
      dark: 'rgba(84,122,172,.5)', mid: 'rgba(150,184,222,.2)', light: 'rgba(226,238,251,.08)',
      glow: 'rgba(255,255,255,.9)', glow0: 'rgba(255,255,255,0)',
      rimDark: 'rgba(52,92,146,.6)', rimMid: 'rgba(92,132,182,.1)', rimLight: 'rgba(66,108,164,.34)',
      spec: 'rgba(255,255,255,1)', spec0: 'rgba(255,255,255,0)', glint: 'rgba(255,255,255,.85)',
    },
  };
}

export function rainScene(env, { streaks: density, glass: glassRate, wind, storm = false, lightning = storm }) {
  const STEP = 3;          // width of one water-film column
  const FILM = 2.2;        // resting thickness of the water film
  const random = Math.random;
  const pace = (glassRate / 5) ** .6;      // how fast drops grow; 1 = medium rain
  let width = 0, height = 0, inset = 16, cap = 0;
  let pal, sprites, spritesDark = null, filmFill;
  let film = new Float32Array(0), filmV = film, left = film, right = film;
  let streaks = [], splashes = [], ripples = [], sparks = [], drops = [], wakes = [], drips = [];
  let spawnDebt = 0, physicsDebt = 0, settleDebt = 0, lastKick = -Infinity, seeded = false;
  let bolt = null, nextBolt = env.clock + 2 + random() * 3, thunderAt = Infinity;

  function edge(i) {
    const x = i * STEP;
    return clamp((Math.min(x, width - x) - inset) / 14, 0, 1);
  }
  function surface(i) {
    return SKY - (FILM + film[i] + .25 * Math.sin(i * .21 + env.clock * 1.7)) * edge(i);
  }
  function columns() {
    const first = Math.ceil((inset + 14) / STEP);
    return [first, Math.max(1, Math.floor((width - 2 * inset - 28) / STEP))];
  }
  function theme() {
    pal = rainPalette(env.dark, storm);
    // Baked once per theme, not on every resize.
    if (spritesDark !== env.dark) {
      sprites = dropSprites(pal.drop);
      spritesDark = env.dark;
    }
    filmFill = env.sky.createLinearGradient(0, SKY - FILM - 2.5, 0, SKY);
    filmFill.addColorStop(0, pal.filmTop);
    filmFill.addColorStop(1, pal.filmBottom);
  }

  // ---- streaks and the water film ----
  // Near streaks are longer, faster and clearer than far ones.
  function respawn(s, initial) {
    const near = .55 + .45 * random();
    s.near = near;
    s.speed = (storm ? 680 + random() * 260 : 540 + random() * 260) * near;
    s.length = (storm ? 15 + random() * 14 : 11 + random() * 12) * near;
    s.alpha = (.2 + random() * .34) * near;
    s.y = initial ? random() * SKY : -s.length - random() * 60;
    const drift = (SKY - s.y) * wind;
    s.x = random() * (width + 20) - drift - 10;
    return s;
  }
  function splash(x, i, power) {
    if (i < 0 || i >= film.length) return;
    filmV[i] -= .6 * power;
    ripples.push({ x, i, age: 0 });
    const count = random() < .6 ? 1 : 2;
    for (let k = 0; k < count; k++) {
      splashes.push({ x, y: surface(i) - .5, vx: (random() - .5) * 60 + wind * 110,
        vy: -(28 + random() * 62) * Math.min(1.5, power), r: .35 + random() * .4, age: 0 });
    }
  }
  // Columns pull back to rest and pass motion to their neighbours, so every
  // drop that lands sends a small wave along the edge.
  function stepFilm() {
    const n = film.length;
    for (let i = 0; i < n; i++) {
      filmV[i] += -film[i] * .03 - filmV[i] * .035;
      film[i] += filmV[i];
    }
    for (let pass = 0; pass < 4; pass++) {
      for (let i = 0; i < n; i++) {
        left[i] = i > 0 ? .2 * (film[i] - film[i - 1]) : 0;
        right[i] = i < n - 1 ? .2 * (film[i] - film[i + 1]) : 0;
      }
      for (let i = 0; i < n; i++) {
        if (i > 0) { filmV[i - 1] += left[i]; film[i - 1] += left[i]; }
        if (i < n - 1) { filmV[i + 1] += right[i]; film[i + 1] += right[i]; }
      }
    }
    for (let i = 0; i < n; i++) film[i] = clamp(film[i], .3 - FILM, 3);
  }
  function updateSky(dt) {
    for (const s of streaks) {
      s.x += s.speed * wind * dt;
      s.y += s.speed * dt;
      const i = Math.round(s.x / STEP);
      if (i >= 0 && i < film.length && edge(i) > 0 && s.y >= surface(i)) {
        splash(s.x, i, s.speed / 650);
        respawn(s);
      } else if (s.y > BAND) respawn(s);
    }
    for (const p of splashes) {
      p.age += dt;
      p.vy += 620 * dt;
      p.x += p.vx * dt;
      p.y += p.vy * dt;
    }
    splashes = splashes.filter(p => p.age < .45 && p.y < SKY + 2);
    for (const r of ripples) r.age += dt;
    ripples = ripples.filter(r => r.age < .45);
    for (const p of sparks) {
      p.age += dt;
      p.vy += 500 * dt;
      p.x += p.vx * dt;
      p.y += p.vy * dt;
    }
    sparks = sparks.filter(p => p.age < .35);
  }
  function filmPath(ctx, offset) {
    const first = Math.ceil(inset / STEP);
    const last = Math.floor((width - inset) / STEP);
    ctx.beginPath();
    for (let i = first; i <= last; i++) {
      const y = surface(i) + offset;
      if (i === first) ctx.moveTo(i * STEP, y); else ctx.lineTo(i * STEP, y);
    }
  }

  // ---- lightning ----
  function jag(from, to, roughness) {
    let points = [from, to];
    for (let level = 0; level < 5; level++) {
      const next = [points[0]];
      for (let i = 1; i < points.length; i++) {
        const [x0, y0] = points[i - 1];
        const [x1, y1] = points[i];
        next.push([(x0 + x1) / 2 + (random() - .5) * roughness, (y0 + y1) / 2 + (random() - .5) * roughness * .3], points[i]);
      }
      points = next;
      roughness *= .55;
    }
    return points;
  }
  function strike() {
    const x0 = width * (.12 + random() * .8);
    const hits = random() < .6;
    const x1 = clamp(x0 + (random() - .5) * 120, inset + 8, width - inset - 8);
    const end = hits ? [x1, SKY - FILM] : [x0 + (random() - .5) * 160, SKY * (.45 + random() * .25)];
    const main = jag([x0, 0], end, 34);
    const branches = [];
    for (let k = 0, n = 1 + Math.floor(random() * 3); k < n; k++) {
      const p = main[Math.floor(main.length * (.2 + random() * .5))];
      const angle = Math.PI / 2 + (random() < .5 ? -1 : 1) * (.4 + random() * .5);
      const length = 20 + random() * 40;
      branches.push(jag(p, [p[0] + Math.cos(angle) * length, p[1] + Math.sin(angle) * length], 10));
    }
    bolt = { main, branches, age: 0 };
    nextBolt = env.clock + 5 + random() * 8;
    thunderAt = env.clock + .5 + random() * .7;
    if (hits) {
      splash(x1, Math.round(x1 / STEP), 2.6);
      for (let k = 0; k < 12; k++) {
        sparks.push({ x: x1, y: SKY - FILM, vx: (random() - .5) * 240, vy: -40 - random() * 150, age: 0 });
      }
    }
  }
  // Thunder arrives a moment later: the film shakes, drops tremble, some let go.
  function rumble() {
    const [first, span] = columns();
    for (let k = 0; k < 6; k++) {
      const i = first + Math.floor(random() * span);
      splash(i * STEP, i, 1.2);
    }
    for (const d of drops) {
      if (!settled(d)) continue;
      d.wobble = Math.max(d.wobble, .7 + random() * .3);
      if (d.r > 1.5 && random() < .3) release(d, 1 + random());
    }
  }
  function boltLevel() {
    if (!bolt) return 0;
    const t = bolt.age;
    return t < .05 ? 1 : t < .09 ? .2 : t < .15 ? .9 : Math.max(0, 1 - (t - .15) / .25);
  }
  function strokePoints(ctx, points) {
    ctx.beginPath();
    points.forEach(([x, y], i) => (i ? ctx.lineTo(x, y) : ctx.moveTo(x, y)));
    ctx.stroke();
  }
  function drawBolt(ctx, level) {
    ctx.save();
    ctx.globalAlpha = level;
    ctx.lineJoin = ctx.lineCap = 'round';
    ctx.shadowColor = pal.boltGlow;
    ctx.shadowBlur = 10;
    ctx.strokeStyle = pal.bolt;
    ctx.lineWidth = 1.8;
    strokePoints(ctx, bolt.main);
    ctx.lineWidth = .8;
    for (const branch of bolt.branches) strokePoints(ctx, branch);
    ctx.shadowBlur = 0;
    ctx.strokeStyle = pal.boltCore;
    ctx.lineWidth = .6;
    strokePoints(ctx, bolt.main);
    ctx.restore();
  }

  // ---- drops on the glass ----
  // Mostly the right side (top biased) and the bottom left corner, a few along
  // the top edge; the text area on the left stays nearly clear.
  function glassPoint() {
    const pick = random();
    if (pick < .74) return [width - 6 - 230 * random() ** 1.5, 4 + (height - 8) * random() ** 1.25];
    if (pick < .92) return [6 + 95 * random() ** 1.5, height - 5 - 52 * random() ** 1.5];
    return [inset + random() * (width - 2 * inset), 3 + 8 * random()];
  }
  // About one drop in three catches enough fine rain to keep growing; the
  // others sit for a while and dry up. Over the writing area none grows, so a
  // run never starts there.
  function bead(x, y, r) {
    const grows = (x > width - 250 || y > height - 60) && random() < .3;
    return { x, y, r, mode: REST, shape: Math.floor(random() * DROP_SHAPES), age: 0, life: 8 + random() * 9,
      gain: grows ? (.05 + random() * .1) * pace : 0, limit: 2.1 + random() * .9,
      vy: 0, forced: 0, due: 0, stall: 0, nextStall: 0, gap: 0, wake: null, left: false,
      wobble: 0, phase: random() * TAU, fade: 1, dry: 0, dead: false };
  }
  // At rest, fully there, not on its way out.
  function settled(d) {
    return !d.dead && !d.dry && d.mode === REST && d.age > 0;
  }
  function absorb(big, small) {
    const total = big.r * big.r + small.r * small.r;
    if (big.mode === REST) {
      big.x = (big.x * big.r * big.r + small.x * small.r * small.r) / total;
      big.y = (big.y * big.r * big.r + small.y * small.r * small.r) / total;
    }
    big.r = Math.min(MAX_R, Math.sqrt(total));
    big.gain = Math.max(big.gain, small.gain);
    big.wobble = Math.max(big.wobble, .4);
    small.dead = true;
    if (small.wake) small.wake.open = false;
  }
  function addDrop(x, y, r) {
    const d = bead(x, y, r);
    for (const o of drops) {
      if (settled(o) && Math.hypot(o.x - x, o.y - y) < (o.r + r) * .85) {
        absorb(o, d);
        return o;
      }
    }
    drops.push(d);
    return d;
  }
  // The first drops arrive over the first second, well apart; a few of them are
  // nearly ripe, so the glass starts to run within the first seconds.
  function seedGlass() {
    drops = [];
    wakes = [];
    const count = Math.round(cap * .32);
    for (let i = 0; i < count; i++) {
      let best = null, room = -1;
      for (let k = 0; k < 5; k++) {
        const p = glassPoint();
        const gap = drops.reduce((near, d) => Math.min(near, Math.hypot(d.x - p[0], d.y - p[1])), 60);
        if (gap > room) [best, room] = [p, gap];
      }
      if (room < 9) continue;
      const d = bead(best[0], best[1], MIN_R + random() ** 1.5);
      d.age = -(.1 + random() * 1.1);
      drops.push(d);
    }
    const ripe = drops.filter(d => d.x > width * .5 && d.y < height * .45).slice(0, 3);
    ripe.forEach((d, k) => {
      d.r = 1.8 + random() * .3;
      d.limit = d.r + .3 + random() * .3;
      d.gain = (d.limit - d.r) / (1.4 + k * 2.4 + random());
    });
  }
  function release(d, forced = 0) {
    d.mode = RUN;
    d.forced = forced;
    d.due = 0;
    d.vy = Math.max(d.vy, 3);
    d.stall = 0;
    d.nextStall = env.clock + .5 + random() * 1.4;
    d.gap = 14 + random() * 24;
    d.wake = { points: [{ x: d.x, y: d.y, t: env.clock }], width: Math.max(1.1, d.r * .8), open: true };
    wakes.push(d.wake);
  }
  function track(d) {
    const points = d.wake.points;
    const last = points[points.length - 1];
    if (!last || d.y - last.y >= 2.5) points.push({ x: d.x, y: d.y, t: env.clock });
  }
  // Crossing the bottom edge starts a drip under the card; the drop itself is
  // gone once its tail is past the edge too.
  function leave(d, top) {
    if (!d.left && d.y >= height - d.r * .3) {
      d.left = true;
      if (d.x > inset && d.x < width - inset) {
        if (d.mode === FALL) drips.push({ x: d.x, size: Math.min(2.6, d.r * .9), t: 1, hang: 0, y: 0, vy: d.vy });
        else drips.push({ x: d.x, size: Math.min(2.6, .5 + d.r * .45), t: 0, hang: .3 + random() * .5, y: 0, vy: 0 });
      }
    }
    if (top > height + 2) {
      d.dead = true;
      d.wake.open = false;
    }
  }
  function rest(d, dt) {
    if (d.gain) d.r = Math.min(MAX_R, d.r + d.gain * dt);
    if (d.due && env.clock >= d.due) release(d, 2.5 + random());
    else if (d.r >= d.limit) release(d);
    else if (!d.gain && d.age > d.life) d.dry = 1.4;
  }
  // Running: stop-and-go, a slight wander, a wet track and now and then a bead
  // left behind. A swept drop (`forced`) goes straight down and leaves nothing.
  function run(d, dt, fresh) {
    d.forced -= dt;
    if (d.stall > 0) d.stall -= dt;
    else if (d.forced <= 0 && env.clock >= d.nextStall) {
      d.stall = (.12 + random() * .5) * clamp(1.6 - d.r / 2.6, .3, 1);
      d.nextStall = env.clock + d.stall + .5 + random() * 1.6;
    }
    let cruise = 30 + (d.r - 1.2) * 38;
    if (d.forced > 0) cruise = Math.max(cruise, 90);
    const target = d.stall > 0 ? cruise * .06 : cruise * (.82 + .24 * Math.sin(env.clock * 2.3 + d.phase));
    d.vy += (target - d.vy) * Math.min(1, dt * (d.stall > 0 ? 9 : 3.2));
    const dy = d.vy * dt;
    const sway = Math.sin(env.clock * 1.7 + d.phase) * 5 + Math.sin(env.clock * 4.1 + d.phase * 2.3) * 2.5;
    d.y += dy;
    d.x = clamp(d.x + (sway * d.vy / cruise + wind * 12) * dt, 3, width - 3);
    d.r = Math.max(.5, d.r - dy * .002);
    track(d);
    d.gap -= dy;
    if (d.gap <= 0 && d.forced <= 0 && d.y < height - 8) {
      d.gap = 22 + random() * 34;
      const b = bead(d.x + (random() - .5) * d.r * .5, d.y - d.r * 1.6, .75 + random() * .35);
      b.gain = 0;
      b.life = 1.2 + random() * 1.8;
      fresh.push(b);
      d.r = Math.sqrt(Math.max(.25, d.r * d.r - b.r * b.r * .5));
    }
    for (const o of drops) {
      if (o === d || o.dead || o.mode === FALL || o.age <= 0 || (o.mode === RUN && o.r > d.r)) continue;
      if (Math.hypot(o.x - d.x, o.y - d.y) < d.r + o.r * .6) {
        absorb(d, o);
        d.vy += 8 + o.r * 8;
        d.stall = 0;
      }
    }
    if (d.r < 1.15 && d.forced <= 0) {
      Object.assign(d, { mode: REST, vy: 0, gain: 0, age: .2, life: 2.5 + random() * 4, limit: MAX_R + 1 });
      d.wake.open = false;
      return;
    }
    leave(d, d.y + d.r - d.r * 2 * clamp(1.1 + d.vy / 110, 1.1, 2.2));
  }
  // Knocked loose: free fall, then out past the bottom edge.
  function fall(d, dt) {
    d.vy += 1100 * dt;
    d.y += d.vy * dt;
    track(d);
    leave(d, d.y - d.r * 3.4);
  }
  // Drops that have grown into each other join; when the glass is full the
  // oldest small ones dry up.
  function settle() {
    const still = drops.filter(settled);
    for (let i = 0; i < still.length; i++) {
      const a = still[i];
      for (let j = i + 1; j < still.length && !a.dead; j++) {
        const b = still[j];
        if (!b.dead && Math.hypot(a.x - b.x, a.y - b.y) < (a.r + b.r) * .8) {
          if (a.r >= b.r) absorb(a, b); else absorb(b, a);
        }
      }
    }
    let extra = still.reduce((n, d) => n + !d.dead, 0) - cap;
    for (const d of still) {
      if (extra <= 0) break;
      if (!d.dead && !d.gain && d.r < 1.7) {
        d.dry = .9;
        extra--;
      }
    }
  }
  function updateGlass(dt) {
    spawnDebt += glassRate * .3 * dt * width * height / 89600;
    while (spawnDebt >= 1) {
      spawnDebt -= 1;
      const [x, y] = glassPoint();
      addDrop(x, y, MIN_R + random() ** 1.6 * 1.05);
    }
    const fresh = [];
    for (const d of drops) {
      if (d.dead) continue;
      d.age += dt;
      if (d.age <= 0) continue;
      d.wobble = Math.max(0, d.wobble - dt * 1.6);
      if (d.dry) {
        d.fade -= dt / d.dry;
        if (d.fade <= 0) d.dead = true;
      } else if (d.mode === REST) rest(d, dt);
      else if (d.mode === RUN) run(d, dt, fresh);
      else fall(d, dt);
    }
    settleDebt += dt;
    if (settleDebt >= .2) {
      settleDebt = 0;
      settle();
    }
    drops = drops.filter(d => !d.dead).concat(fresh);
    for (const w of wakes) {
      while (w.points.length && env.clock - w.points[0].t > WAKE_LIFE) w.points.shift();
    }
    wakes = wakes.filter(w => w.open || w.points.length > 1);
  }
  function updateDrips(dt) {
    for (const p of drips) {
      p.t += dt;
      if (p.t > p.hang) {
        p.vy += 900 * dt;
        p.y += p.vy * dt;
      }
    }
    drips = drips.filter(p => p.y < DRIP);
  }
  function hitDrop(x, y) {
    let hit = null;
    let nearest = 4;
    for (const d of drops) {
      if (!settled(d) && d.mode !== RUN) continue;
      if (d.dead || d.dry || d.age <= 0 || d.r < .9) continue;
      const gap = Math.hypot(d.x - x, d.y - y) - d.r;
      if (gap < nearest) {
        hit = d;
        nearest = gap;
      }
    }
    return hit;
  }
  // A wet track is one soft stroke that fades from the drop back to where it started.
  function drawWakes(ctx) {
    ctx.lineCap = ctx.lineJoin = 'round';
    for (const w of wakes) {
      const points = w.points;
      if (points.length < 2) continue;
      const first = points[0], last = points[points.length - 1];
      const span = last.y - first.y;
      if (span < 1) continue;
      const fill = ctx.createLinearGradient(0, first.y, 0, last.y);
      for (const p of points) {
        const left = clamp(1 - (env.clock - p.t) / WAKE_LIFE, 0, 1);
        fill.addColorStop(clamp((p.y - first.y) / span, 0, 1), `rgba(${pal.wake},${(pal.wakeAlpha * left ** 1.5).toFixed(3)})`);
      }
      ctx.strokeStyle = fill;
      ctx.lineWidth = w.width;
      ctx.beginPath();
      points.forEach((p, i) => (i ? ctx.lineTo(p.x, p.y) : ctx.moveTo(p.x, p.y)));
      ctx.stroke();
    }
  }
  function drawDrop(ctx, d, ratio) {
    if (d.age <= 0) return;
    const pop = 1 - (1 - Math.min(1, d.age / .18)) ** 3;
    const alpha = pop * d.fade;
    const r = d.r * (.6 + .4 * pop) * (.65 + .35 * d.fade);
    // A touched drop jiggles: it squashes and stretches and shivers sideways.
    const squash = Math.sin(env.clock * 38 + d.phase) * .2 * d.wobble;
    const x = d.x + Math.sin(env.clock * 23 + d.phase) * .35 * r * d.wobble;
    const rx = r * (1 + squash);
    if (d.mode === REST) {
      const rim = clamp((r * ratio - 2.6) / 1.2 + .5, 0, 1);
      stamp(ctx, sprites.dew, ratio, x, d.y + r, rx, r * (1 - squash), alpha * (1 - rim));
      stamp(ctx, sprites.beads[d.shape], ratio, x, d.y + r * 1.08, rx, r * 1.08 * (1 - squash), alpha * rim);
      return;
    }
    const aspect = clamp(1.1 + (d.mode === FALL ? d.vy / 3 : d.vy) / 110, 1.1, 2.2);
    const quick = clamp((aspect - 1.25) / .65, 0, 1);
    stamp(ctx, sprites.slow, ratio, x, d.y + r, rx, r * aspect * (1 - squash), alpha * (1 - quick));
    stamp(ctx, sprites.fast, ratio, x, d.y + r, rx, r * aspect * (1 - squash), alpha * quick);
  }

  // Each streak is drawn twice, the lower half again on top, so it reads as
  // a drop with a fading tail rather than a ruled line.
  function drawFall(ctx) {
    ctx.lineCap = 'round';
    ctx.strokeStyle = `rgb(${pal.rain})`;
    for (const s of streaks) {
      const alpha = s.alpha * clamp(s.y / 34, 0, 1);
      ctx.lineWidth = (storm ? 1.15 : 1.05) * s.near;
      ctx.globalAlpha = alpha * .45;
      ctx.beginPath();
      ctx.moveTo(s.x - s.length * wind, s.y - s.length);
      ctx.lineTo(s.x, s.y);
      ctx.stroke();
      ctx.globalAlpha = alpha * .7;
      ctx.beginPath();
      ctx.moveTo(s.x - s.length * wind * .45, s.y - s.length * .45);
      ctx.lineTo(s.x, s.y);
      ctx.stroke();
    }
  }

  return {
    theme,
    drawFall,
    resize() {
      width = env.width;
      height = env.height;
      inset = env.inset;
      cap = Math.round((10 + 4.5 * glassRate) * height / 128);
      const n = Math.ceil(width / STEP) + 1;
      if (film.length !== n) {
        film = new Float32Array(n);
        filmV = new Float32Array(n);
        left = new Float32Array(n);
        right = new Float32Array(n);
      }
      theme();
      // Only the first time: a glass swept empty by typing must not refill
      // just because the card grew a line.
      if (!seeded) seedGlass();
      seeded = true;
      const count = Math.round(density * width / 700);
      streaks = Array.from({ length: count }, () => respawn({}, true));
    },
    update(dt) {
      physicsDebt += dt;
      while (physicsDebt >= 1 / 60) {
        stepFilm();
        physicsDebt -= 1 / 60;
      }
      updateSky(dt);
      if (lightning) {
        if (bolt && (bolt.age += dt) > .4) bolt = null;
        if (env.clock >= nextBolt) strike();
        if (env.clock >= thunderAt) {
          thunderAt = Infinity;
          rumble();
        }
      }
      updateGlass(dt);
      updateDrips(dt);
    },
    drawSky(ctx) {
      drawFall(ctx);
      if (bolt) drawBolt(ctx, boltLevel());
      ctx.fillStyle = `rgb(${pal.rain})`;
      for (const p of splashes) {
        ctx.globalAlpha = .6 * (1 - p.age / .45);
        ctx.beginPath();
        ctx.arc(p.x, p.y, p.r, 0, TAU);
        ctx.fill();
      }
      ctx.fillStyle = `rgb(${pal.spark})`;
      for (const p of sparks) {
        ctx.globalAlpha = 1 - p.age / .35;
        ctx.beginPath();
        ctx.arc(p.x, p.y, .8, 0, TAU);
        ctx.fill();
      }
      ctx.globalAlpha = 1;
      filmPath(ctx, 0);
      ctx.lineTo(width - inset, SKY);
      ctx.lineTo(inset, SKY);
      ctx.closePath();
      ctx.fillStyle = filmFill;
      ctx.fill();
      filmPath(ctx, 0);
      ctx.strokeStyle = pal.filmLine;
      ctx.lineWidth = .8;
      ctx.stroke();
      filmPath(ctx, .9);
      ctx.strokeStyle = pal.filmGloss;
      ctx.lineWidth = .5;
      ctx.stroke();
      ctx.strokeStyle = pal.filmLine;
      ctx.lineWidth = .6;
      for (const r of ripples) {
        const t = r.age / .45;
        const rx = 1.5 + 7 * t;
        ctx.globalAlpha = .45 * (1 - t);
        ctx.beginPath();
        ctx.ellipse(r.x, surface(r.i), rx, rx * .22, 0, 0, TAU);
        ctx.stroke();
      }
      ctx.globalAlpha = 1;
    },
    // Storm only: a heavy band of cloud above the card and the lightning's glow.
    drawBack(ctx) {
      if (!storm) return;
      const { left, right, top, bottom } = env.pad;
      const band = ctx.createLinearGradient(0, -top, 0, -10);
      band.addColorStop(0, pal.band);
      band.addColorStop(1, 'rgba(0,0,0,0)');
      ctx.fillStyle = band;
      ctx.fillRect(-left, -top, width + left + right, top);
      const flash = boltLevel();
      if (!flash) return;
      const light = ctx.createLinearGradient(0, -top, 0, height);
      light.addColorStop(0, `rgba(${pal.flash},${pal.flashAlpha * 1.4 * flash})`);
      light.addColorStop(1, `rgba(${pal.flash},0)`);
      ctx.fillStyle = light;
      ctx.fillRect(-left, -top, width + left + right, top + height + bottom);
    },
    drawGlass(ctx) {
      const ratio = ctx.getTransform().a;
      drawWakes(ctx);
      for (const d of drops) if (d.mode === REST) drawDrop(ctx, d, ratio);
      for (const d of drops) if (d.mode !== REST) drawDrop(ctx, d, ratio);
      const flash = boltLevel();
      if (flash) {
        ctx.globalAlpha = 1;
        ctx.fillStyle = `rgba(${pal.flash},${pal.flashAlpha * .6 * flash})`;
        ctx.fillRect(0, 0, width, height);
      }
    },
    drawDrip(ctx) {
      const ratio = ctx.getTransform().a;
      for (const p of drips) {
        const r = p.size * (.4 + .6 * Math.min(1, p.t / p.hang));
        if (p.t <= p.hang) {
          ctx.globalAlpha = 1;
          ctx.fillStyle = pal.neck;
          ctx.beginPath();
          ctx.moveTo(p.x - r * .6, 0);
          ctx.lineTo(p.x + r * .6, 0);
          ctx.lineTo(p.x + r * .3, r * .8);
          ctx.lineTo(p.x - r * .3, r * .8);
          ctx.closePath();
          ctx.fill();
          stamp(ctx, sprites.beads[0], ratio, p.x, r * 2.5, r, r * 1.08, 1);
        } else {
          const aspect = 1.2 + Math.min(1, p.vy / 300);
          stamp(ctx, sprites.fast, ratio, p.x, r * .5 + p.y + r * 2 * aspect, r * .85, r * aspect, Math.max(0, 1 - p.y / DRIP));
        }
      }
    },
    // While there is text the pointer is for the text: drops under it neither
    // jiggle nor take the click that places the caret.
    pointer(x, y, inside) {
      if (!inside || env.typing) return '';
      let over = false;
      for (const d of drops) {
        if (d.dead || d.dry || d.age <= 0 || d.mode === FALL) continue;
        const distance = Math.hypot(d.x - x, d.y - y);
        if (distance < d.r + 6) d.wobble = 1;
        if (d.r >= .9 && distance < d.r + 4) over = true;
      }
      return over ? 'pointer' : '';
    },
    press(x, y, inside) {
      if (!inside || env.typing) return false;
      const hit = hitDrop(x, y);
      if (!hit) return false;
      if (hit.mode === REST) release(hit);
      Object.assign(hit, { mode: FALL, wobble: 0, vy: 60 });
      return true;
    },
    // Every keystroke sends a ripple along the edge and sweeps the glass: all
    // drops let go within a moment of each other and run off, so nothing sits
    // on the text while it is being written. Clearing the text sends a wave.
    disturb(cleared) {
      for (const d of drops) {
        if (settled(d) && !d.due) d.due = env.clock + random() * .3;
      }
      const now = performance.now();
      if (!cleared && now - lastKick < 90) return;
      lastKick = now;
      const [first, span] = columns();
      for (let k = 0; k < (cleared ? 7 : 1); k++) {
        const i = first + Math.floor(random() * span);
        splash(i * STEP, i, cleared ? 1.8 : .8);
      }
    },
  };
}
