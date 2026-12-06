import { ART } from './art.js';
import { SKY_TUNE, TAU, drawSkyWash, offscreen } from './common.js';

// Cloudy: photographic, see-through clouds (generated art) drift behind the
// Cloudy: photographic, see-through clouds (generated art) drift behind the
// card at a few depths in front of a faint sky tint. The nearest tuck behind
// the card's top edge and their shadows slide across it. Hovering swells a
// cloud; clicking dissolves it into wisps. There is no sunlight in this scene.
// All positions are card coordinates: (0, 0) is the card's top-left corner.
export function cloudScene(env) {
  const random = Math.random;
  let width = 0, height = 0, pal, art = [], puff;
  let clouds = [], puffs = [], gust = 0, hover = null;

  // A soft round wisp for the dissolve.
  function puffSprite(dark) {
    const [canvas, ctx] = offscreen(48, 48);
    const fill = ctx.createRadialGradient(24, 22, 0, 24, 24, 24);
    fill.addColorStop(0, dark ? 'rgba(214,220,236,.7)' : 'rgba(255,255,255,.95)');
    fill.addColorStop(.45, dark ? 'rgba(190,198,220,.4)' : 'rgba(246,248,255,.6)');
    fill.addColorStop(1, 'rgba(220,228,245,0)');
    ctx.fillStyle = fill;
    ctx.fillRect(0, 0, 48, 48);
    return canvas;
  }
  function theme() {
    pal = env.dark ? {
      // Dimmer than the light page's clouds: light title text sits in front of them.
      near: .7, far: .4, tint: 'rgba(16,20,30,.38)',
      shadow: '0,0,0', shadowAlpha: .16,
    } : {
      near: 1, far: .66, tint: null,
      shadow: '60,84,120', shadowAlpha: .03,
    };
    puff = puffSprite(env.dark);
    art = ART.clouds.map((image) => {
      if (!pal.tint) return image;
      const canvas = document.createElement('canvas');
      canvas.width = image.width;
      canvas.height = image.height;
      const ctx = canvas.getContext('2d');
      ctx.drawImage(image, 0, 0);
      ctx.globalCompositeOperation = 'source-atop';
      ctx.fillStyle = pal.tint;
      ctx.fillRect(0, 0, image.width, image.height);
      return canvas;
    });
  }
  function makeCloud(depth, initial) {
    const index = Math.floor(random() * ART.clouds.length);
    const ratio = ART.clouds[index].height / ART.clouds[index].width;
    const h = Math.min((90 + depth * 130 + random() * 40) * ratio, 34 + depth * 60);
    const w = h / ratio;
    return { index, depth, w, h, speed: 3 + depth * 8, bottom: 6 - (1 - depth) * 52 - random() * 10,
      x: initial ? random() * (width + env.pad.left + env.pad.right + w) - env.pad.left - w
        : -env.pad.left - w - random() * 120,
      phase: random() * TAU, flip: random() < .5, shown: initial ? 1 : 0, swell: 0, vanish: -1 };
  }
  function centre(c) {
    return [c.x + c.w / 2, c.bottom - c.h / 2 + Math.sin(env.clock * .5 + c.phase) * 1.2];
  }
  function cloudAt(x, y) {
    if (y > 0 && x > 0 && x < width) return null;   // the card is in front
    for (let i = clouds.length - 1; i >= 0; i--) {
      const c = clouds[i];
      if (c.vanish >= 0) continue;
      const [cx, cy] = centre(c);
      if (Math.abs(x - cx) < c.w * .42 && Math.abs(y - cy) < c.h * .4) return c;
    }
    return null;
  }
  // The cloud swells and thins out while soft wisps of it billow outward and fade.
  function poof(c) {
    c.vanish = 0;
    if (hover === c) hover = null;
    const [cx, cy] = centre(c);
    for (let k = 0; k < 12; k++) {
      const angle = random() * TAU;
      const reach = .3 + random() * .7;
      puffs.push({ x: cx + Math.cos(angle) * c.w * .3 * reach, y: cy + Math.sin(angle) * c.h * .28 * reach,
        vx: Math.cos(angle) * (30 + random() * 50), vy: Math.sin(angle) * (18 + random() * 30) - 10,
        size: (18 + random() * 18) * (.55 + c.depth * .6), age: 0, life: .75 + random() * .45,
        alpha: (pal.far + (pal.near - pal.far) * c.depth) * .8 });
    }
  }
  // A faint wash of sky colour behind the clouds, so white clouds read on a white page.
  function skyTint(ctx) {
    drawSkyWash(ctx, width, SKY_TUNE.cloudy[env.dark ? 'dark' : 'light']);
  }

  return {
    theme,
    resize() {
      width = env.width;
      height = env.height;
      theme();
      const count = 5 + Math.round(width / 200);
      if (clouds.length !== count) {
        clouds = Array.from({ length: count }, (_, i) => makeCloud(.15 + .85 * i / (count - 1), true));
      }
    },
    update(dt) {
      gust = Math.max(0, gust - dt * 1.2);
      for (const c of clouds) {
        if (c.vanish >= 0) {
          c.vanish += dt / .7;
          if (c.vanish >= 1) Object.assign(c, makeCloud(c.depth, false));
          continue;
        }
        c.shown = Math.min(1, c.shown + dt);
        c.swell += ((c === hover ? 1 : 0) - c.swell) * Math.min(1, dt * 6);
        c.x += c.speed * (1 + gust) * (1 - .6 * c.swell) * dt;
        if (c.x > width + env.pad.right) {
          if (hover === c) hover = null;
          Object.assign(c, makeCloud(c.depth, false));
        }
      }
      for (const p of puffs) {
        p.age += dt;
        const drag = Math.max(0, 1 - 2.4 * dt);
        p.vx *= drag;
        p.vy = p.vy * drag - 8 * dt;
        p.x += p.vx * dt;
        p.y += p.vy * dt;
      }
      puffs = puffs.filter(p => p.age < p.life);
    },
    drawBack(ctx) {
      skyTint(ctx);
      for (const c of clouds) {
        let scale = 1 + .05 * c.swell;
        let alpha = (pal.far + (pal.near - pal.far) * c.depth) * c.shown * (1 + .12 * c.swell);
        let lift = 0;
        if (c.vanish >= 0) {
          scale *= 1 + .3 * c.vanish;
          alpha *= (1 - c.vanish) ** 1.6;
          lift = 6 * c.vanish;
        }
        const [cx, cy] = centre(c);
        const w = c.w * scale;
        const h = c.h * scale;
        ctx.globalAlpha = Math.min(1, alpha);
        ctx.save();
        ctx.translate(cx, cy - lift);
        if (c.flip) ctx.scale(-1, 1);
        ctx.drawImage(art[c.index], -w / 2, -h / 2, w, h);
        ctx.restore();
      }
      for (const p of puffs) {
        const t = p.age / p.life;
        const size = p.size * (1 + 1.2 * t);
        ctx.globalAlpha = p.alpha * (1 - t) ** 1.5;
        ctx.drawImage(puff, p.x - size / 2, p.y - size / 2, size, size);
      }
      ctx.globalAlpha = 1;
    },
    drawGlass(ctx) {
      for (const c of clouds) {
        if (c.depth < .5) continue;
        const fade = c.vanish >= 0 ? 1 - c.vanish : c.shown;
        const rx = c.w * .7;
        ctx.save();
        ctx.translate(c.x + c.w / 2 + 24, height * .45);
        ctx.scale(1, height * .9 / rx);
        const shade = ctx.createRadialGradient(0, 0, 0, 0, 0, rx);
        shade.addColorStop(0, `rgba(${pal.shadow},${pal.shadowAlpha * c.depth * fade})`);
        shade.addColorStop(1, `rgba(${pal.shadow},0)`);
        ctx.fillStyle = shade;
        ctx.fillRect(-rx, -rx, rx * 2, rx * 2);
        ctx.restore();
      }
    },
    pointer(x, y) {
      hover = cloudAt(x, y);
      return hover ? 'pointer' : '';
    },
    press(x, y) {
      const c = cloudAt(x, y);
      if (!c) return false;
      poof(c);
      return true;
    },
    disturb(cleared) {
      gust = cleared ? 3 : Math.min(1.5, gust + .25);
    },
  };
}
