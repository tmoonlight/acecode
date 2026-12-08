// Drives the weather around the home composer: owns the four canvases, the
// clock, pointer routing and scene switching. Loaded on demand by
// ComposerWeatherEffect; everything it starts is undone by dispose().
// It always animates, also when the system asks for reduced motion (remote
// desktop sessions report that too); the motion-effects switch is the off button.
import { BACK_SIDE, BACK_TOP, BAND, DRIP, SKY_PAD, clamp, context } from './common.js';
import { cloudScene } from './cloudScene.js';
import { rainScene } from './rainScene.js';
import { snowScene } from './snowScene.js';
import { sunScene } from './sunScene.js';

export { loadArt } from './art.js';

// Slow scenes are drawn at 30 frames a second; rain needs 60 to stay smooth.
// A `steady` scene keeps its glass layer while there is text: the rain sweeps
// its drops off the glass at every keystroke instead of fading them.
const SCENES = {
  sunny: { fps: 30, make: env => sunScene(env) },
  cloudy: { fps: 30, make: env => cloudScene(env) },
  light: { fps: 60, steady: true, make: env => rainScene(env, { streaks: 14, glass: 2.5, wind: .16 }) },
  medium: { fps: 60, steady: true, make: env => rainScene(env, { streaks: 30, glass: 5, wind: .16 }) },
  heavy: { fps: 60, steady: true, make: env => rainScene(env, { streaks: 64, glass: 10, wind: .2 }) },
  storm: { fps: 60, steady: true, make: env => rainScene(env, { streaks: 80, glass: 11, wind: .3, storm: true }) },
  snow: { fps: 30, make: env => snowScene(env) },
};

// The pointer never plays with the weather while it is over a control.
const CONTROLS = 'button, a, input, select, textarea, label, [role="button"], [role="menu"], '
  + '[role="menuitem"], [role="dialog"], [role="listbox"], [role="option"]';
const FADE_SIDE = 150;
const FADE_TOP = 110;
const FADE_BOTTOM = 130;

// The nearest ancestor that clips its content: the back layer must stay inside
// it, or its soft edges would be cut off in a straight line.
function clipArea(card) {
  for (let node = card.parentElement; node && node !== document.body; node = node.parentElement) {
    const style = getComputedStyle(node);
    if (style.overflowX !== 'visible' || style.overflowY !== 'visible') return node;
  }
  return null;
}

function reset(ctx) {
  ctx.globalAlpha = 1;
  ctx.globalCompositeOperation = 'source-over';
  ctx.shadowBlur = 0;
}

export function mountWeather({ card, back, sky, glassBox, glass, drip }, { scene: initial, dark = false }) {
  const area = clipArea(card);
  const pointerArea = area || document.documentElement;
  const layers = [back, sky, glass, drip];
  const env = { width: 0, height: 0, inset: 16, dark, clock: 0, strength: 1, typing: false,
    pad: { left: 0, right: 0, top: 0, bottom: 0 }, back: null, sky: null, glass: null, drip: null };
  let name = SCENES[initial] ? initial : 'sunny';
  let scene = null;
  let last = null, frame = 0, swap = 0, skyRatio = 1, backRatio = 1;
  let visible = true, disposed = false, hint = '';

  function draw() {
    // The back layer is drawn in card coordinates: (0, 0) is the card's top-left corner.
    env.back.setTransform(1, 0, 0, 1, 0, 0);
    env.back.clearRect(0, 0, back.width, back.height);
    env.back.setTransform(backRatio, 0, 0, backRatio, env.pad.left * backRatio, env.pad.top * backRatio);
    scene.drawBack?.(env.back);
    reset(env.back);
    env.sky.setTransform(1, 0, 0, 1, 0, 0);
    env.sky.clearRect(0, 0, sky.width, sky.height);
    env.sky.setTransform(skyRatio, 0, 0, skyRatio, SKY_PAD * skyRatio, 0);
    scene.drawSky?.(env.sky);
    reset(env.sky);
    env.glass.clearRect(0, 0, env.width, env.height);
    scene.drawGlass(env.glass);
    reset(env.glass);
    env.drip.clearRect(0, 0, env.width, DRIP);
    scene.drawDrip?.(env.drip);
    reset(env.drip);
  }
  function tick(now) {
    frame = requestAnimationFrame(tick);
    if (last !== null && now - last < 1000 / SCENES[name].fps - 2) return;
    const dt = last === null ? 0 : Math.min((now - last) / 1000, .05);
    last = now;
    env.clock += dt;
    scene.update(dt);
    draw();
  }
  function showGlass() {
    glassBox.style.opacity = String(SCENES[name].steady ? 1 : env.strength);
  }
  function sync() {
    cancelAnimationFrame(frame);
    last = null;
    if (disposed || !scene || !env.width || document.hidden || !visible) return;
    frame = requestAnimationFrame(tick);
  }
  // How far the back layer may reach past the card on each side without
  // leaving the clipping area. It never reaches below the card, where the
  // project row and the suggestion cards sit.
  function placeBack() {
    const rect = card.getBoundingClientRect();
    const left = rect.left + card.clientLeft;
    const top = rect.top + card.clientTop;
    const box = area ? area.getBoundingClientRect() : { left: 0, top: 0, right: window.innerWidth };
    // The back canvas is positioned in its own container, not in the card.
    const host = back.offsetParent || back.parentElement;
    const hostRect = host.getBoundingClientRect();
    const originX = Math.round(left - hostRect.left - host.clientLeft);
    const originY = Math.round(top - hostRect.top - host.clientTop);
    const pad = {
      left: clamp(Math.floor(left - box.left), 0, BACK_SIDE),
      right: clamp(Math.floor(box.right - left - env.width), 0, BACK_SIDE),
      top: clamp(Math.floor(top - box.top), 0, BACK_TOP),
      bottom: 0,
    };
    const width = env.width + pad.left + pad.right;
    const height = env.height + pad.top;
    const place = { left: `${originX - pad.left}px`, top: `${originY - pad.top}px`, width: `${width}px`, height: `${height}px` };
    const same = env.back && pad.left === env.pad.left && pad.right === env.pad.right && pad.top === env.pad.top
      && Object.keys(place).every(key => back.style[key] === place[key]);
    env.pad = pad;
    if (same) return false;
    Object.assign(back.style, place);
    back.style.setProperty('--weather-fade-left', `${Math.min(FADE_SIDE, pad.left)}px`);
    back.style.setProperty('--weather-fade-right', `${Math.min(FADE_SIDE, pad.right)}px`);
    back.style.setProperty('--weather-fade-top', `${Math.min(FADE_TOP, pad.top)}px`);
    back.style.setProperty('--weather-fade-bottom', `${Math.min(FADE_BOTTOM, env.height)}px`);
    env.back = context(back, width, height);
    backRatio = back.width / width;
    return true;
  }
  function resize() {
    if (disposed) return;
    env.width = card.clientWidth;
    env.height = card.clientHeight;
    if (!env.width || !env.height) return;
    env.inset = Math.min(env.width / 2, parseFloat(getComputedStyle(card).borderTopRightRadius) || 16);
    env.back = null;
    placeBack();
    env.sky = context(sky, env.width + SKY_PAD * 2, BAND);
    skyRatio = sky.width / (env.width + SKY_PAD * 2);
    env.glass = context(glass, env.width, env.height);
    env.drip = context(drip, env.width, DRIP);
    if (!scene) scene = SCENES[name].make(env);
    scene.resize();
    sync();
  }
  function onScroll() {
    if (env.width) placeBack();
  }
  function local(event) {
    const rect = card.getBoundingClientRect();
    const x = event.clientX - rect.left - card.clientLeft;
    const y = event.clientY - rect.top - card.clientTop;
    return [x, y, x >= 0 && y >= 0 && x <= env.width && y <= env.height];
  }
  function showHint(next) {
    if (next === hint) return;
    hint = next;
    if (hint) pointerArea.dataset.weatherPointer = 'true';
    else delete pointerArea.dataset.weatherPointer;
  }
  function onMove(event) {
    if (!scene) return;
    showHint(event.target.closest?.(CONTROLS) ? '' : scene.pointer?.(...local(event)) || '');
  }
  function onDown(event) {
    if (!scene || event.button !== 0 || event.target.closest?.(CONTROLS)) return;
    scene.press?.(...local(event));
  }
  function onLeave() {
    scene?.pointer?.(NaN, NaN, false);
    showHint('');
  }

  const resizeObserver = new ResizeObserver(resize);
  resizeObserver.observe(card);
  if (area) resizeObserver.observe(area);
  const intersection = new IntersectionObserver(([entry]) => {
    visible = entry.isIntersecting;
    sync();
  });
  intersection.observe(card);
  document.addEventListener('visibilitychange', sync);
  area?.addEventListener('scroll', onScroll, { passive: true });
  pointerArea.addEventListener('pointermove', onMove);
  pointerArea.addEventListener('pointerdown', onDown);
  pointerArea.addEventListener('pointerleave', onLeave);
  resize();

  return {
    setScene(next) {
      if (disposed || next === name || !SCENES[next]) return;
      name = next;
      clearTimeout(swap);
      for (const layer of layers) layer.classList.add('is-fading');
      swap = setTimeout(() => {
        if (disposed) return;
        scene = SCENES[name].make(env);
        if (env.width) scene.resize();
        showGlass();
        sync();
        if (env.width) draw();
        for (const layer of layers) layer.classList.remove('is-fading');
      }, 260);
    },
    setDark(next) {
      if (disposed || next === env.dark) return;
      env.dark = next;
      scene?.theme();
    },
    // Typing fades the glass layer (and the sunny flare, see sunScene), except
    // in the rain; each keystroke and clearing the text also nudge the scene
    // (ripples, the drops swept off the glass, a glint, a gust).
    setText(length, cleared, quiet = false) {
      env.strength = 1 - .94 * Math.min(1, length / 24);
      env.typing = length > 0;
      showGlass();
      if (!quiet && !disposed) scene?.disturb?.(cleared);
    },
    dispose() {
      disposed = true;
      cancelAnimationFrame(frame);
      clearTimeout(swap);
      resizeObserver.disconnect();
      intersection.disconnect();
      document.removeEventListener('visibilitychange', sync);
      area?.removeEventListener('scroll', onScroll);
      pointerArea.removeEventListener('pointermove', onMove);
      pointerArea.removeEventListener('pointerdown', onDown);
      pointerArea.removeEventListener('pointerleave', onLeave);
      showHint('');
    },
  };
}
