// The quiet weather of the session composer: a small patch of sky in the empty
// top-right corner of the card, plus a little water or snow on the edge above
// it. It reuses the home scenes at a smaller size. Nothing is ever drawn on the
// conversation, the composer's controls or the branch row, it takes no pointer
// input, keystrokes do not stir it, and it steps aside when text gets near.
import { SKY, clamp, context } from './common.js';
import { cloudScene } from './cloudScene.js';
import { rainScene } from './rainScene.js';
import { snowScene } from './snowScene.js';
import { sunScene } from './sunScene.js';
import { textReaches } from './textReach.js';

export { loadArt } from './art.js';

export const CORNER_HEAD = 8;    // the dock leaves this much room above the card
const EDGE = CORNER_HEAD + 2;    // edge strip: that room plus the card's top border
const WIDTH = 340;               // the patch is this wide, or a share of a narrow card
const SHARE = .4;
const HEIGHT = 52;               // two lines of text: the empty editor
const TEXT_GAP = 56;             // text this close already hides it; a suggestion ends in a Tab hint
const FADE_MS = 520;             // a little longer than the CSS fade

// Every knob of the quiet look. `pace` slows the scene down, `level` is the
// layer's opacity on a light / dark page. `scale` shrinks a whole home sky;
// `top` is where the home card's top edge would then be, in patch pixels.
const SCENES = {
  sunny: { fps: 15, pace: 1, level: [1, .95], scale: .42, top: 68, make: env => sunScene(env, { corner: true }) },
  cloudy: { fps: 20, pace: .8, level: [.9, .75], scale: .5, top: 46, make: env => cloudScene(env) },
  light: { fps: 30, pace: .6, level: [.8, .7], make: env => rainScene(env, { streaks: 20, glass: 3, wind: .16 }) },
  medium: { fps: 30, pace: .6, level: [.8, .7], make: env => rainScene(env, { streaks: 36, glass: 5, wind: .16 }) },
  heavy: { fps: 30, pace: .65, level: [.8, .7], make: env => rainScene(env, { streaks: 64, glass: 8, wind: .2 }) },
  // No lightning here: a flash next to the text being read is the opposite of quiet.
  storm: { fps: 30, pace: .7, level: [.8, .75],
    make: env => rainScene(env, { streaks: 76, glass: 8, wind: .3, storm: true, lightning: false }) },
  snow: { fps: 20, pace: .7, level: [.85, .75], make: env => snowScene(env, { lowerFrost: false }) },
};

export function mountCornerWeather({ card, box, sky, edge }, { scene: initial, dark = false }) {
  const env = { width: 0, height: 0, inset: 12, dark, clock: 0, typing: false,
    pad: { left: 0, right: 0, top: 0, bottom: 0 }, sky: null };
  const measure = document.createElement('canvas').getContext('2d');
  let name = SCENES[initial] ? initial : 'sunny';
  let wanted = name;
  let scene = null, skyCtx = null, edgeCtx = null;
  let width = 0, height = 0, skyRatio = 1, edgeRatio = 1;
  let last = null, frame = 0, wake = 0, swap = 0, rest = 0;
  let text = '', visible = true, covered = false, resting = false, disposed = false;

  function draw() {
    const { scale, top } = SCENES[name];
    skyCtx.setTransform(skyRatio, 0, 0, skyRatio, 0, 0);
    skyCtx.clearRect(0, 0, width, height);
    edgeCtx.setTransform(1, 0, 0, 1, 0, 0);
    edgeCtx.clearRect(0, 0, edge.width, edge.height);
    if (scale) {
      skyCtx.setTransform(skyRatio * scale, 0, 0, skyRatio * scale, 0, top * skyRatio);
      scene.drawBack(skyCtx);
      return;
    }
    // Rain and snow fall behind the glass, the bottom of their strip resting on
    // the bottom of the patch; their edge (water film, snow cap) is the card's own.
    skyCtx.setTransform(skyRatio, 0, 0, skyRatio, 0, height * skyRatio);
    scene.drawBack?.(skyCtx);
    skyCtx.setTransform(skyRatio, 0, 0, skyRatio, 0, (height - SKY) * skyRatio);
    scene.drawFall(skyCtx);
    skyCtx.globalAlpha = 1;
    skyCtx.setTransform(skyRatio, 0, 0, skyRatio, 0, 0);
    scene.drawGlass(skyCtx);
    skyCtx.globalAlpha = 1;
    edgeCtx.setTransform(edgeRatio, 0, 0, edgeRatio, 0, (CORNER_HEAD - SKY) * edgeRatio);
    scene.drawSky(edgeCtx);
    edgeCtx.globalAlpha = 1;
  }
  // A session stays open for hours, so the page is woken only for the frames a
  // scene needs instead of 60 times a second.
  function tick(now) {
    const { fps, pace } = SCENES[name];
    wake = setTimeout(() => { frame = requestAnimationFrame(tick); }, 1000 / fps - 10);
    const dt = last === null ? 0 : Math.min((now - last) / 1000, .1) * pace;
    last = now;
    env.clock += dt;
    scene.update(dt);
    draw();
  }
  function stop() {
    cancelAnimationFrame(frame);
    clearTimeout(wake);
  }
  function sync() {
    stop();
    last = null;
    if (disposed || !scene || !width || resting || document.hidden || !visible) return;
    frame = requestAnimationFrame(tick);
  }
  function show() {
    const level = covered || name !== wanted ? 0 : SCENES[name].level[env.dark ? 1 : 0];
    // Out of the text's way quickly, back in slowly.
    box.style.transitionDuration = edge.style.transitionDuration = covered ? '180ms' : '';
    box.style.opacity = edge.style.opacity = String(level);
  }
  // Fades out before text gets there, or when attachments take the top of the
  // card, and stops drawing once it is gone.
  function makeRoom() {
    if (disposed || !width) return;
    const editor = card.querySelector('[contenteditable]');
    const style = editor ? getComputedStyle(editor) : null;
    const room = card.clientWidth - width - TEXT_GAP - (parseFloat(style?.paddingLeft) || 0);
    if (style) measure.font = `${style.fontWeight} ${style.fontSize} ${style.fontFamily}`;
    const pushedDown = !!editor && editor.getBoundingClientRect().top - card.getBoundingClientRect().top > 8;
    const next = pushedDown || textReaches(text, room, line => measure.measureText(line).width);
    if (next === covered) return;
    covered = next;
    clearTimeout(rest);
    if (covered) {
      rest = setTimeout(() => {
        resting = true;
        sync();
      }, FADE_MS);
    } else {
      resting = false;
      sync();
    }
    show();
  }
  function build() {
    const { scale } = SCENES[name];
    env.width = scale ? width / scale : width;
    env.height = scale ? height / scale : height;
    env.pad = { left: 0, right: 0, top: height, bottom: 0 };
    if (!scene) scene = SCENES[name].make(env);
    scene.resize();
  }
  function resize() {
    if (disposed) return;
    const footer = card.querySelector('[data-speech-footer]');
    const nextWidth = Math.round(Math.min(WIDTH, card.clientWidth * SHARE));
    const nextHeight = Math.round(clamp(footer ? footer.offsetTop : HEIGHT, 0, HEIGHT));
    if (!nextWidth || !nextHeight) return;
    if (nextWidth !== width || nextHeight !== height) {
      width = nextWidth;
      height = nextHeight;
      env.inset = parseFloat(getComputedStyle(card).borderTopRightRadius) || 0;
      for (const [canvas, h] of [[sky, height], [edge, EDGE]]) {
        canvas.style.width = `${width}px`;
        canvas.style.height = `${h}px`;
      }
      skyCtx = context(sky, width, height);
      skyRatio = sky.width / width;
      edgeCtx = env.sky = context(edge, width, EDGE);
      edgeRatio = edge.width / width;
      build();
      draw();
      sync();
    }
    makeRoom();
  }

  const resizeObserver = new ResizeObserver(resize);
  resizeObserver.observe(card);
  const intersection = new IntersectionObserver(([entry]) => {
    visible = entry.isIntersecting;
    sync();
  });
  intersection.observe(card);
  document.addEventListener('visibilitychange', sync);

  return {
    start() {
      resize();
      show();
    },
    setScene(next) {
      if (disposed || next === wanted || !SCENES[next]) return;
      wanted = next;
      show();
      clearTimeout(swap);
      swap = setTimeout(() => {
        if (disposed) return;
        name = wanted;
        scene = null;
        if (width) build();
        show();
        sync();
      }, FADE_MS);
    },
    setDark(next) {
      if (disposed || next === env.dark) return;
      env.dark = next;
      scene?.theme();
      show();
    },
    setText(next) {
      text = next;
      makeRoom();
    },
    dispose() {
      disposed = true;
      stop();
      clearTimeout(swap);
      clearTimeout(rest);
      resizeObserver.disconnect();
      intersection.disconnect();
      document.removeEventListener('visibilitychange', sync);
    },
  };
}
