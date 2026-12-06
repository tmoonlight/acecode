import { BAND, DRIP, SKY, TAU, clamp } from './common.js';

// Rain (light / medium / heavy) and thunderstorm. Streaks fall onto a thin
// water film on the top edge, beads gather on the glass and run down when
// they grow, and drops fall off the bottom edge. Hover jiggles beads, a click
// knocks one off. The storm adds wind, a dark band, lightning and thunder.

function rainPalette(dark, storm) {
  return dark ? {
    rain: storm ? '180,200,235' : '196,221,255',
    filmTop: 'rgba(150,195,245,.42)', filmBottom: 'rgba(110,160,220,.14)',
    filmLine: 'rgba(205,228,255,.78)', filmGloss: 'rgba(255,255,255,.3)', neck: 'rgba(190,218,250,.45)',
    band: 'rgba(0,0,0,.4)', flash: '205,220,255', flashAlpha: .2,
    bolt: 'rgba(205,218,255,.95)', boltGlow: 'rgba(150,180,255,.9)', boltCore: '#fff', spark: '225,235,255',
  } : {
    rain: storm ? '74,108,156' : '96,146,200',
    filmTop: 'rgba(120,172,225,.45)', filmBottom: 'rgba(160,200,240,.16)',
    filmLine: 'rgba(78,135,196,.72)', filmGloss: 'rgba(255,255,255,.95)', neck: 'rgba(96,146,200,.5)',
    band: 'rgba(70,85,110,.22)', flash: '150,170,255', flashAlpha: .16,
    bolt: 'rgba(112,130,235,.95)', boltGlow: 'rgba(120,150,255,.85)', boltCore: 'rgba(255,255,255,.95)', spark: '130,150,250',
  };
}

// One pre-rendered bead, scaled for every drop: darker rim, light gathered at the
// bottom inside edge and a highlight at the top left, like water on glass.
function dropSprite(dark) {
  const size = 64, c = 32, r = 30;
  const canvas = document.createElement('canvas');
  canvas.width = canvas.height = size;
  const ctx = canvas.getContext('2d');
  const body = ctx.createRadialGradient(c - r * .3, c - r * .35, r * .05, c, c, r);
  if (dark) {
    body.addColorStop(0, 'rgba(255,255,255,.5)');
    body.addColorStop(.5, 'rgba(170,200,235,.1)');
    body.addColorStop(.86, 'rgba(170,205,245,.28)');
    body.addColorStop(1, 'rgba(210,230,255,.62)');
  } else {
    body.addColorStop(0, 'rgba(255,255,255,.95)');
    body.addColorStop(.5, 'rgba(205,224,244,.35)');
    body.addColorStop(.86, 'rgba(112,160,210,.42)');
    body.addColorStop(1, 'rgba(70,122,182,.72)');
  }
  ctx.fillStyle = body;
  ctx.beginPath();
  ctx.arc(c, c, r, 0, TAU);
  ctx.fill();
  ctx.strokeStyle = dark ? 'rgba(255,255,255,.4)' : 'rgba(255,255,255,.95)';
  ctx.lineWidth = r * .14;
  ctx.lineCap = 'round';
  ctx.beginPath();
  ctx.arc(c, c + r * .06, r * .7, Math.PI * .22, Math.PI * .78);
  ctx.stroke();
  ctx.fillStyle = dark ? 'rgba(255,255,255,.75)' : '#fff';
  ctx.beginPath();
  ctx.arc(c - r * .36, c - r * .38, r * .17, 0, TAU);
  ctx.fill();
  return canvas;
}

export function rainScene(env, { streaks: density, glass: glassRate, wind, storm = false }) {
  const STEP = 3;          // width of one water-film column
  const FILM = 2.2;        // resting thickness of the water film
  const SLIDE_R = 3;       // a bead this large starts running down the glass
  const random = Math.random;
  let width = 0, height = 0, inset = 16;
  let pal, sprite, filmFill;
  let film = new Float32Array(0), filmV = film, left = film, right = film;
  let streaks = [], splashes = [], ripples = [], sparks = [], drops = [], drips = [];
  let spawnDebt = 0, physicsDebt = 0, lastKick = -Infinity;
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
    sprite = dropSprite(env.dark);
    filmFill = env.sky.createLinearGradient(0, SKY - FILM - 2.5, 0, SKY);
    filmFill.addColorStop(0, pal.filmTop);
    filmFill.addColorStop(1, pal.filmBottom);
  }

  // ---- streaks and the water film ----
  function respawn(s, initial) {
    s.speed = storm ? 650 + random() * 260 : 520 + random() * 260;
    s.length = storm ? 13 + random() * 12 : 9 + random() * 10;
    s.alpha = .22 + random() * .38;
    s.y = initial ? random() * SKY : -s.length - random() * 60;
    const drift = (SKY - s.y) * wind;
    s.x = random() * (width + 20) - drift - 10;
    return s;
  }
  function splash(x, i, power) {
    if (i < 0 || i >= film.length) return;
    filmV[i] -= .6 * power;
    ripples.push({ x, i, age: 0 });
    const count = random() < .5 ? 1 : 2 + (random() < .35 ? 1 : 0);
    for (let k = 0; k < count; k++) {
      splashes.push({ x, y: surface(i) - .5, vx: (random() - .5) * 70 + wind * 110,
        vy: -(30 + random() * 70) * Math.min(1.5, power), r: .45 + random() * .55, age: 0 });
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
    splashes = splashes.filter(p => p.age < .6 && p.y < SKY + 2);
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
  // Thunder arrives a moment later: the film shakes, beads tremble, some let go.
  function rumble() {
    const [first, span] = columns();
    for (let k = 0; k < 6; k++) {
      const i = first + Math.floor(random() * span);
      splash(i * STEP, i, 1.2);
    }
    for (const d of drops) {
      if (d.falling) continue;
      d.wobble = Math.max(d.wobble, .7 + random() * .3);
      if (!d.slide && d.r > 2 && random() < .3) {
        d.slide = true;
        d.forced = 1 + random();
      }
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

  // ---- beads on the glass ----
  // Mostly the right side (top biased) and the bottom left corner, a few along
  // the top edge; the text area on the left stays nearly clear.
  function glassPoint() {
    const pick = random();
    if (pick < .72) return [width - 5 - 230 * random() ** 1.5, height * random() ** 1.25];
    if (pick < .9) return [5 + 95 * random() ** 1.5, height - 4 - 52 * random() ** 1.5];
    return [inset + random() * (width - 2 * inset), 2 + 8 * random()];
  }
  function bead(x, y, r) {
    return { x, y, r, age: 0, life: 7 + random() * 10, vy: 0, slide: false, forced: 0, travel: 0,
      wobble: 0, phase: random() * TAU, falling: false, dead: false };
  }
  function addDrop(x, y, r) {
    for (const d of drops) {
      if (!d.dead && !d.falling && Math.hypot(d.x - x, d.y - y) < (d.r + r) * .85) {
        const total = d.r * d.r + r * r;
        d.x = (d.x * d.r * d.r + x * r * r) / total;
        d.y = (d.y * d.r * d.r + y * r * r) / total;
        d.r = Math.min(5, Math.sqrt(total));
        return d;
      }
    }
    if (drops.length >= Math.round(width * height / 550)) {
      const oldest = drops.findIndex(d => !d.slide && !d.falling);
      if (oldest >= 0) drops.splice(oldest, 1);
    }
    const d = bead(x, y, r);
    drops.push(d);
    return d;
  }
  function seedGlass() {
    drops = [];
    const count = Math.round(width * height / 550 * .45);
    for (let i = 0; i < count; i++) {
      const [x, y] = glassPoint();
      const d = addDrop(x, y, .5 + random() ** 2.2 * 2.4);
      d.age = Math.max(d.age, .3 + random() * d.life * .8);
    }
  }
  function updateGlass(dt) {
    spawnDebt += glassRate * dt * width * height / 84000;
    while (spawnDebt >= 1) {
      spawnDebt -= 1;
      const [x, y] = glassPoint();
      addDrop(x, y, .45 + random() ** 2.2 * 2.7);
    }
    const trails = [];
    for (const d of drops) {
      if (d.dead) continue;
      d.age += dt;
      d.wobble = Math.max(0, d.wobble - dt * 1.6);
      if (d.falling) {
        // Knocked loose: free fall with a faint wet line, then out past the bottom edge.
        d.vy += 1100 * dt;
        const dy = d.vy * dt;
        d.y += dy;
        d.travel += dy;
        if (d.travel > 6 + random() * 6) {
          d.travel = 0;
          const wet = bead(d.x + (random() - .5) * .6, d.y - d.r * 1.6, .3 + random() * .25);
          wet.life = 1 + random() * 2;
          trails.push(wet);
        }
        if (d.y - d.r > height - 1) {
          d.dead = true;
          if (d.x > inset && d.x < width - inset) {
            drips.push({ x: d.x, size: Math.min(2.8, d.r * .85), t: 1, hang: 0, y: 0, vy: d.vy });
          }
        }
        continue;
      }
      if (!d.slide && d.r >= SLIDE_R) d.slide = true;
      if (!d.slide) {
        if (d.r < 1.4 && d.age > d.life + 1.5) d.dead = true;
        continue;
      }
      // Running: stop-and-go speed, a slight wander, and a trail of tiny beads.
      d.forced -= dt;
      const target = Math.max(14, 20 + (d.r - SLIDE_R) * 34);
      d.vy += (target * (.35 + random() * 1.3) - d.vy) * Math.min(1, dt * 5);
      const dy = d.vy * dt;
      d.y += dy;
      d.x += (random() - .5) * dy * .35;
      d.travel += dy;
      if (d.travel > 3.5 + random() * 5) {
        d.travel = 0;
        const trail = bead(d.x + (random() - .5) * d.r * .5, d.y - d.r * 1.3, .35 + random() * .55);
        trail.life = 2 + random() * 5;
        trails.push(trail);
        d.r = Math.sqrt(Math.max(.5, d.r * d.r - .22));
      }
      for (const o of drops) {
        if (o !== d && !o.dead && !o.falling && Math.hypot(o.x - d.x, o.y - d.y) < d.r + o.r * .7) {
          o.dead = true;
          d.r = Math.min(5.5, Math.hypot(d.r, o.r));
        }
      }
      if (d.r < 2.1 && d.forced <= 0) {
        d.slide = false;
        d.vy = 0;
      }
      if (d.y > height - d.r * .4) {
        d.dead = true;
        if (d.x > inset && d.x < width - inset) addDrip(d.x, d.r);
      }
    }
    drops = drops.filter(d => !d.dead).concat(trails);
  }
  function addDrip(x, r) {
    drips.push({ x, size: Math.min(2.6, .9 + r * .4), t: 0, hang: .3 + random() * .5, y: 0, vy: 0 });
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
      if (d.dead || d.falling || d.r < 1) continue;
      const gap = Math.hypot(d.x - x, d.y - y) - d.r;
      if (gap < nearest) {
        hit = d;
        nearest = gap;
      }
    }
    return hit;
  }

  return {
    theme,
    resize() {
      width = env.width;
      height = env.height;
      inset = env.inset;
      const n = Math.ceil(width / STEP) + 1;
      if (film.length !== n) {
        film = new Float32Array(n);
        filmV = new Float32Array(n);
        left = new Float32Array(n);
        right = new Float32Array(n);
      }
      theme();
      if (!drops.length) seedGlass();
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
      if (storm) {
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
      const flash = boltLevel();
      if (!env.still) {
        ctx.lineCap = 'round';
        ctx.lineWidth = storm ? 1 : .9;
        ctx.strokeStyle = `rgb(${pal.rain})`;
        for (const s of streaks) {
          ctx.globalAlpha = s.alpha * clamp(s.y / 34, 0, 1);
          ctx.beginPath();
          ctx.moveTo(s.x - s.length * wind, s.y - s.length);
          ctx.lineTo(s.x, s.y);
          ctx.stroke();
        }
      }
      if (bolt) drawBolt(ctx, flash);
      ctx.fillStyle = `rgb(${pal.rain})`;
      for (const p of splashes) {
        ctx.globalAlpha = .75 * (1 - p.age / .6);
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
      for (const d of drops) {
        const fadeIn = Math.min(1, d.age / .25);
        const fadeOut = d.r < 1.4 ? clamp(1 - (d.age - d.life) / 1.5, 0, 1) : 1;
        ctx.globalAlpha = fadeIn * fadeOut;
        const stretch = d.falling ? 1 + Math.min(1.1, d.vy / 380) : d.slide ? 1.2 : 1;
        // A touched bead jiggles: it squashes and stretches and shivers sideways.
        const squash = Math.sin(env.clock * 38 + d.phase) * .2 * d.wobble;
        const w = d.r * 2 * (1 + squash);
        const h = d.r * 2 * stretch * (1 - squash);
        const x = d.x + Math.sin(env.clock * 23 + d.phase) * .35 * d.r * d.wobble;
        ctx.drawImage(sprite, x - w / 2, d.y + d.r - h, w, h);
      }
      const flash = boltLevel();
      if (flash) {
        ctx.globalAlpha = 1;
        ctx.fillStyle = `rgba(${pal.flash},${pal.flashAlpha * .6 * flash})`;
        ctx.fillRect(0, 0, width, height);
      }
    },
    drawDrip(ctx) {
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
          ctx.drawImage(sprite, p.x - r, r * .5, r * 2, r * 2);
        } else {
          ctx.globalAlpha = Math.max(0, 1 - p.y / DRIP);
          const stretch = 1 + Math.min(1.2, p.vy / 300);
          ctx.drawImage(sprite, p.x - r * .85, r * .5 + p.y, r * 1.7, r * 1.7 * stretch);
        }
      }
    },
    pointer(x, y, inside) {
      if (!inside || env.strength <= .3) return '';
      let over = false;
      for (const d of drops) {
        if (d.dead || d.falling) continue;
        const distance = Math.hypot(d.x - x, d.y - y);
        if (distance < d.r + 6) d.wobble = 1;
        if (d.r >= 1 && distance < d.r + 4) over = true;
      }
      return over ? 'pointer' : '';
    },
    press(x, y, inside) {
      if (!inside || env.strength <= .3) return false;
      const hit = hitDrop(x, y);
      if (!hit) return false;
      if (env.still) {
        drops = drops.filter(d => d !== hit);
        return true;
      }
      Object.assign(hit, { falling: true, slide: false, wobble: 0, vy: 60, travel: 0 });
      return true;
    },
    // A keystroke sends a ripple along the edge and knocks one bead loose;
    // clearing the text sends a wave and runs the glass dry.
    disturb(cleared) {
      const now = performance.now();
      if (!cleared && now - lastKick < 90) return;
      lastKick = now;
      const [first, span] = columns();
      for (let k = 0; k < (cleared ? 7 : 1); k++) {
        const i = first + Math.floor(random() * span);
        splash(i * STEP, i, cleared ? 1.8 : .8);
      }
      if (cleared) {
        for (const d of drops) {
          if (d.r > 1 && !d.falling) {
            d.slide = true;
            d.forced = 1.4 + random();
          }
        }
        return;
      }
      const loose = drops.filter(d => !d.slide && !d.falling && d.r > 1.5);
      const d = loose[Math.floor(random() * loose.length)];
      if (d) {
        d.slide = true;
        d.forced = 1 + random();
      }
    },
  };
}
