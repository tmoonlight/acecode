// 放映:动画在某一刻的样子、页面切换、进度控制。时钟由用例拨,不等真实时间。
// 动画数据按 PowerPoint 实际写进文件的内容摘录(tests/fixtures/slides/playback.pptx)。
import assert from 'node:assert/strict';
import { MASKS, pointOnPath, slideStates, stepLength, transitionLayers } from './playback.js';
import { paragraphLines, splitLayers } from './showPainter.js';
import { SlideShowPlayer } from './showPlayer.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const near = (actual, expected, message) => assert.ok(Math.abs(actual - expected) < 1e-6, `${message ?? ''} ${actual} is not ${expected}`);
const show = { type: 'set', attribute: 'style.visibility', to: 'visible', start: 0, duration: 1, hold: true };
const hide = (start) => ({ type: 'set', attribute: 'style.visibility', to: 'hidden', start, duration: 1, hold: true });
const entrance = (shape, start, behaviors, extra) => ({ shape, start, kind: 'entr', hold: true, behaviors: [show, ...behaviors], ...extra });
const filter = (name, duration = 1000, out = false) => ({ type: 'filter', filter: name, out, start: 0, duration });
const line = (attribute, from, to, duration, start = 0) => ({
  type: 'value', attribute, start, duration, hold: true, points: [{ at: 0, value: from }, { at: 1, value: to }],
});
const BOX = { x: 0.5, y: 0.25, w: 0.2, h: 0.1 };
const at = (steps, started, elapsed, key = '2') => slideStates(steps, started, elapsed, new Map([[key, BOX]])).get(key);

// 场景:从底部飞入,500 毫秒。期望:开始前看不见;一开始整个在页面下面;一半时在半路;播完回到原位,不留痕迹。
run('flying in follows the formulas in the file', () => {
  const steps = [{ auto: false, effects: [entrance(2, 0, [line('ppt_x', '#ppt_x', '#ppt_x', 500), line('ppt_y', '1+#ppt_h/2', '#ppt_y', 500)])] }];
  assert.equal(at(steps, 0, 0).visible, false);
  near(at(steps, 1, 0).y, 1.05);
  near(at(steps, 1, 250).y, (1.05 + 0.25) / 2);
  assert.equal(at(steps, 1, 250).visible, true);
  near(at(steps, 1, 500).y, 0.25);
  near(at(steps, 1, Infinity).y, 0.25);
});

// 场景:弹跳进入,里面有算式、折线节奏和接连几段。期望:算得出来,每一段只在自己的时间里起作用,最后归位。
run('a bounce evaluates sines, paces and consecutive parts', () => {
  const part = (formula, start, duration, from = '0.5') => ({
    type: 'value', attribute: 'ppt_y', start, duration, pace: '0.0,0.0; 0.25,0.07; 0.50,0.2; 0.75,0.467; 1.0,1.0',
    points: [{ at: 0, value: from, formula }, { at: 1, value: '1' }],
  });
  const steps = [{ auto: false, effects: [entrance(2, 0, [part('#ppt_y-sin(pi*$)/3', 0, 332), part('#ppt_y-sin(pi*$)/9', 332, 332, '0')])] }];
  near(at(steps, 1, 0).y, 0.25 - 1 / 3);
  near(at(steps, 1, 166).y, 0.25 - Math.sin(Math.PI * 0.6) / 3);
  near(at(steps, 1, 332).y, 0.25);
  assert.ok(at(steps, 1, 450).y < 0.25);
  near(at(steps, 1, 700).y, 0.25);
});

// 场景:擦除进入、淡出退出、不认识的遮罩。期望:擦除给出遮罩;淡出逐渐透明,播完消失;不认识的按淡入处理,最后一定看得见。
run('filters reveal, fade and never leave an object hidden by mistake', () => {
  const steps = [
    { auto: false, effects: [entrance(2, 0, [filter('wipe(left)')])] },
    { auto: false, effects: [{ shape: 2, start: 0, kind: 'exit', behaviors: [filter('fade', 500, true), hide(499)] }] }];
  assert.deepEqual(at(steps, 1, 250).masks, [{ name: 'wipe', argument: 'left', shown: 0.25 }]);
  assert.deepEqual(at(steps, 1, 1000).masks, []);
  near(at(steps, 2, 100).opacity, 0.8);
  assert.equal(at(steps, 2, 500).visible, false);
  const strange = [{ auto: false, effects: [entrance(2, 0, [filter('sparkle(9)')])] }];
  near(at(strange, 1, 300).opacity, 0.3);
  near(at(strange, 1, 2000).opacity, 1);
  assert.equal(at(strange, 1, 2000).visible, true);
});

// 场景:陀螺旋、放大、动作路径、自动翻转。期望:过程按时间走,播完停在最后的样子;自动翻转的播完回到原样。
run('emphasis and motion stay where they end', () => {
  const effect = (kind, behavior, extra) => ({ shape: 2, start: 0, kind, hold: true, behaviors: [{ start: 0, duration: 1000, hold: true, ...behavior }], ...extra });
  const spin = [{ auto: false, effects: [effect('emph', { type: 'rotate', by: 360 })] }];
  near(at(spin, 1, 250).rotation, 90);
  near(at(spin, 1, 5000).rotation, 360);
  const grow = [{ auto: false, effects: [effect('emph', { type: 'scale', by: [1.5, 1.5] })] }];
  assert.deepEqual(at(grow, 1, Infinity).scale, [1.5, 1.5]);
  assert.equal(at(grow, 0, 0).visible, true);
  const back = [{ auto: false, effects: [effect('emph', { type: 'scale', by: [1.5, 1.5] }, { reverse: true })] }];
  near(at(back, 1, 1500).scale[0], 1.25);
  near(stepLength(back[0]), 2000);
  const path = [{ auto: false, effects: [effect('path', { type: 'motion', path: 'M 0 0 L 0.25 0 E' })] }];
  near(at(path, 1, 500).dx, 0.125);
  near(at(path, 1, Infinity).dx, 0.25);
});

run('paths keep an even speed through lines, curves and closed shapes', () => {
  assert.deepEqual(pointOnPath('M 0 0 L 0.3 0 L 0.3 0.1 E', 0.75).map((value) => Math.round(value * 1e6) / 1e6), [0.3, 0]);
  const [x, y] = pointOnPath('M 0 0 C 0 0.1 0.2 0.1 0.2 0 E', 0.5);
  near(x, 0.1);
  near(y, 0.075);
  pointOnPath('M 0 0 L 0.1 0 L 0.1 0.1 Z', 1).forEach((value) => near(value, 0));
  assert.deepEqual(pointOnPath('nonsense', 0.5), [0, 0]);
});

// 场景:正文逐段出现;图表一个系列一个系列出现。期望:每段各管各的;图表第一次就整张出来,后面不重播。
run('paragraphs appear one by one and chart parts only once', () => {
  const steps = [0, 1].map((n) => ({ auto: false, effects: [entrance(3, 0, [filter('fade', 500)], { paragraphs: [n, n] })] }));
  const boxes = new Map([['3:0', BOX], ['3:1', BOX]]);
  const visible = (started) => [...slideStates(steps, started, Infinity, boxes).values()].map((state) => state.visible);
  assert.deepEqual([visible(0), visible(1), visible(2)], [[false, false], [true, false], [true, true]]);
  const chart = [0, 1].map(() => ({ auto: false, effects: [entrance(2, 0, [filter('wipe(left)', 500)], { part: true })] }));
  assert.equal(at(chart, 1, 250).masks.length, 1);
  assert.equal(at(chart, 2, 250).masks.length, 0);
  assert.equal(at(chart, 2, 250).visible, true);
});

// 场景:所有遮罩在各个进度。期望:0 时什么都不露,1 时全露,中间露出的面积随进度增加。
run('every mask goes from nothing to everything', () => {
  const kinds = {
    wipe: ['up', 'down', 'left', 'right'], barn: ['inVertical', 'outVertical', 'inHorizontal', 'outHorizontal'], box: ['in', 'out'], circle: ['in', 'out'],
    diamond: ['in', 'out'], plus: ['in', 'out'], wheel: ['1', '4', '8'], wedge: [''], blinds: ['horizontal', 'vertical'], checkerboard: ['across', 'down'],
    randombar: ['horizontal', 'vertical'], strips: ['downLeft', 'downRight', 'upLeft', 'upRight'], dissolve: [''],
  };
  assert.deepEqual(Object.keys(kinds).sort(), Object.keys(MASKS).sort());
  const covered = ({ shapes, hole }) => {
    let count = 0;
    for (let i = 0; i < 1600; i += 1) {
      const [x, y] = [((i % 40) + 0.5) / 40, (Math.floor(i / 40) + 0.5) / 40];
      const hits = shapes.filter(({ rect, polygon, ellipse }) => {
        if (rect) return x >= rect[0] && x <= rect[0] + rect[2] && y >= rect[1] && y <= rect[1] + rect[3];
        if (ellipse !== undefined) return ellipse > 0 && Math.hypot(x - 0.5, y - 0.5) <= ellipse;
        let inside = false;
        polygon.forEach(([x1, y1], k) => {
          const [x2, y2] = polygon[(k + 1) % polygon.length];
          if ((y1 > y) !== (y2 > y) && x < (x2 - x1) * (y - y1) / (y2 - y1) + x1) inside = !inside;
        });
        return inside;
      }).length;
      count += (hole ? hits % 2 : hits) ? 1 : 0;
    }
    return count / 1600;
  };
  for (const [name, list] of Object.entries(kinds)) {
    for (const argument of list) {
      const areas = [0, 0.25, 0.5, 0.75, 1].map((p) => covered(MASKS[name](argument, p)));
      assert.ok(areas[0] < 0.01, `${name}(${argument}) starts at ${areas[0]}`);
      assert.ok(areas[4] > 0.99, `${name}(${argument}) ends at ${areas[4]}`);
      for (let i = 1; i < areas.length; i += 1) assert.ok(areas[i] >= areas[i - 1], `${name}(${argument}) ${areas}`);
    }
  }
});

run('transitions move the way the file says and end on the new slide', () => {
  const kinds = ['none', 'cut', 'fade', 'push', 'cover', 'pull', 'wipe', 'split', 'zoom', 'circle', 'diamond', 'plus', 'wedge', 'dissolve', 'wheel',
    'blinds', 'checker', 'randomBar', 'strips', 'comb', 'vortex'];
  for (const kind of kinds) {
    const top = transitionLayers({ kind, attributes: {} }, 1).filter((layer) => layer.page === 'new').at(-1);
    assert.ok(top && !(top.dx || top.dy) && (top.opacity ?? 1) === 1 && (top.mask?.shown ?? 1) === 1, kind);
  }
  const [old, fresh] = transitionLayers({ kind: 'push', attributes: { dir: 'u' } }, 0.25);
  near(old.dy, -0.0625); // 先慢后快
  near(fresh.dy, 0.9375);
  assert.deepEqual(transitionLayers({ kind: 'wipe', attributes: {} }, 0.5)[1].mask, { name: 'wipe', argument: 'right', shown: 0.5 });
  assert.deepEqual(transitionLayers({ kind: 'fade', attributes: { thruBlk: '1' } }, 0.25), [{ page: 'old', opacity: 0.5 }]);
});

// ---- 进度 ----

const still = (extra = {}) => ({ hidden: false, transition: null, steps: [], ...extra });
const fade = { kind: 'fade', attributes: {}, duration: 1000, click: true, after: null };
const click = (length = 500) => ({ auto: false, effects: [entrance(2, 0, [filter('fade', length)])] });
const open = (slides, start = 0) => {
  const clock = { time: 1000 };
  const player = new SlideShowPlayer(slides, { start, now: () => clock.time });
  return { player, wait: (ms) => { clock.time += ms; player.tick(); } };
};

// 场景:第一页两步动画,第二页隐藏,第三页带切换。一路按下去,再一路按回来。
// 期望:先播动画再换页,跳过隐藏页;放完是结束画面,再按才退出;往回时动画一步步退,退到上一页是它播完的样子。
run('clicking walks through steps, slides and back', () => {
  const { player, wait } = open([still({ steps: [click(), click()] }), still({ hidden: true }), still({ transition: fade })]);
  assert.deepEqual([player.slide, player.started], [0, 0]);
  player.next();
  assert.equal(player.started, 1);
  assert.equal(player.stepRunning, true);
  player.next(); // 没播完就按:直接开始下一步
  assert.equal(player.started, 2);
  wait(600);
  assert.equal(player.delay, Infinity);
  player.next();
  assert.equal(player.slide, 2);
  near(player.view().transition.progress, 0);
  wait(250);
  near(player.view().transition.progress, 0.25);
  player.next(); // 切换没播完:先把它播完
  assert.deepEqual([player.slide, player.view().transition], [2, null]);
  assert.equal(player.upcoming(), null);
  player.next();
  assert.equal(player.view().ended, true);
  assert.equal(player.next(), false);
  player.previous();
  assert.deepEqual([player.slide, player.ended], [2, false]);
  player.previous();
  assert.deepEqual([player.slide, player.started, player.stepRunning], [0, 2, false]);
  player.previous();
  assert.deepEqual([player.slide, player.started], [0, 1]);
});

// 场景:进来就播的动画,三秒后自动换页;换到最后一页后手动黑屏。
// 期望:切换播完才开始动画;到点自己换页;黑屏时不走,按一下先回到画面。
run('slides can run by themselves', () => {
  const automatic = still({ transition: { ...fade, after: 3000 }, steps: [{ auto: true, effects: [entrance(2, 200, [filter('fade', 500)])] }] });
  const { player, wait } = open([automatic, still()]);
  wait(999);
  assert.equal(player.started, 0);
  wait(1);
  assert.equal(player.started, 1);
  assert.equal(player.delay, 0);
  wait(800);
  assert.equal(player.delay, 2200);
  wait(2199);
  assert.equal(player.slide, 0);
  wait(1);
  assert.equal(player.slide, 1);
  player.setScreen('black');
  assert.equal(player.view().screen, 'black');
  player.next();
  assert.deepEqual([player.view().screen, player.slide, player.ended], ['', 1, false]);
});

// 场景:下一页的画面还没画好;观众窗口跟着演讲者窗口走,两边的钟不同。
// 期望:等待的时间不算进切换;跟过去之后页、步和走了多久都一致。
run('waiting does not eat the transition and another window can follow', () => {
  const slides = [still(), still({ transition: fade, steps: [click(1000)] })];
  const { player, wait } = open(slides);
  player.next();
  player.wait();
  wait(5000);
  near(player.view().transition.progress, 0);
  player.resume();
  wait(500);
  near(player.view().transition.progress, 0.5);
  const other = open(slides);
  other.wait(123456);
  other.player.follow(JSON.parse(JSON.stringify(player.share())));
  near(other.player.view().transition.progress, 0.5);
  wait(500);
  player.next();
  wait(300);
  other.player.follow(JSON.parse(JSON.stringify(player.share())));
  near(other.player.view().elapsed, 300);
  player.previous();
  other.player.follow(JSON.parse(JSON.stringify(player.share())));
  assert.deepEqual([other.player.slide, other.player.started], [1, 0]);
});

// 场景:一页里有静止的、整体会动的、逐段出现的文字,还有组合。
// 期望:按层叠顺序拆成几层,相邻的静止内容合在一起;段落各占一层,剩下的文字留在原处;组合的成员、
// SmartArt 画出来的各部分跟着它自己。
run('a slide is split into layers in stacking order', () => {
  const text = (value) => ({ runs: [{ text: value }] });
  const body = {
    kind: 'textBox', shapeId: 's:1', paragraphs: [text('ab'), text(''), text('cde')],
    lines: [{ start: 0, end: 2 }, { start: 3, end: 3 }, { start: 4, end: 6 }, { start: 6, end: 7 }],
  };
  assert.deepEqual(paragraphLines(body, 0), [body.lines[0]]);
  assert.deepEqual(paragraphLines(body, 2), [body.lines[2], body.lines[3]]);
  const frame = { primitives: [{ kind: 'shape', shapeId: 'layout:0' }, { kind: 'shape', shapeId: 's:0' }, { kind: 'shape', shapeId: 's:1' }, body,
    { kind: 'shape', shapeId: 's:2.0' }, { kind: 'textBox', shapeId: 's:2.1', paragraphs: [], lines: [] }, { kind: 'shape', shapeId: 's:2:0' },
    { kind: 'shape', shapeId: 's:20' }] };
  const layers = splitLayers(frame, ['7', '5:0', '5:2'], new Map([[4, 's:0'], [5, 's:1'], [7, 's:2']]));
  assert.deepEqual(layers.map((layer) => [layer.key, layer.primitives.length]), [['', 4], ['5:0', 1], ['5:2', 1], ['7', 3], ['', 1]]);
  assert.deepEqual(layers[0].primitives[3].lines, [body.lines[1]]);
});
