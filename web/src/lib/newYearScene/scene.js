import { FORMATION_ASPECT, TIMELINE, createFormation, writeFormation } from './formation.js';
import {
  COMPOSITE_FRAGMENT, DOWN_FRAGMENT, POINT_FRAGMENT, POINT_VERTEX, SCREEN_VERTEX,
  STAR_FRAGMENT, STAR_VERTEX, UP_FRAGMENT,
} from './shaders.js';

const STARS = 260;
const TAIL_VERTICES = 20;
const MAX_BURSTS = 14;
const POINT_CAPACITY = 1400;
const GLOW_LEVELS = 5;
const STILL_AFTER = TIMELINE.turned + 5;

// 烟花按真实焰色配:锶红、钡绿、铜蓝、钠金、镁白。
const SALT = {
  red: [1.0, 0.16, 0.14], coral: [1.0, 0.42, 0.26], gold: [1.0, 0.58, 0.20], amber: [1.0, 0.46, 0.13],
  white: [1.0, 0.95, 0.88], green: [0.36, 1.0, 0.46], teal: [0.28, 0.92, 0.86], blue: [0.30, 0.50, 1.0], violet: [0.72, 0.38, 1.0], rose: [1.0, 0.34, 0.56],
};

// speed 以“绽放半径”为单位换算;其余是秒。
const SHELLS = {
  peony: { count: 210, drag: 1.75, gravity: 26, life: 2.3, tail: 0.17, width: 1.15, jitter: 0.10, change: 0.42, glitter: 0.0, power: 1.25 },
  chrysanthemum: { count: 250, drag: 1.5, gravity: 30, life: 2.9, tail: 0.5, width: 0.7, jitter: 0.16, change: 0.62, glitter: 0.35, power: 1.3 },
  willow: { count: 190, drag: 1.15, gravity: 46, life: 4.6, tail: 1.1, width: 0.72, jitter: 0.24, change: 1.4, glitter: 0.85, power: 1.2 },
  palm: { count: 16, drag: 1.05, gravity: 52, life: 3.1, tail: 0.75, width: 2.3, jitter: 0.24, change: 1.4, glitter: 0.4, power: 1.5 },
  ring: { count: 64, drag: 1.7, gravity: 24, life: 2.2, tail: 0.14, width: 1.45, jitter: 0.02, change: 0.55, glitter: 0.0, power: 1.4, shape: 1 },
  core: { count: 70, drag: 1.8, gravity: 24, life: 1.7, tail: 0.10, width: 1.2, jitter: 0.2, change: 1.4, glitter: 0.6, power: 1.3 },
};

const PROGRAMMES = [
  { shell: 'willow', a: SALT.gold, b: SALT.gold },
  { shell: 'peony', a: SALT.red, b: SALT.gold, core: SALT.white },
  { shell: 'chrysanthemum', a: SALT.gold, b: SALT.white },
  { shell: 'peony', a: SALT.blue, b: SALT.rose, core: SALT.gold },
  { shell: 'chrysanthemum', a: SALT.coral, b: SALT.teal },
  { shell: 'peony', a: SALT.teal, b: SALT.white, ring: SALT.coral },
  { shell: 'palm', a: SALT.amber, b: SALT.gold },
  { shell: 'peony', a: SALT.violet, b: SALT.gold },
  { shell: 'chrysanthemum', a: SALT.white, b: SALT.rose },
];

function compile(gl, type, source) {
  const shader = gl.createShader(type);
  gl.shaderSource(shader, source);
  gl.compileShader(shader);
  if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(shader));
  return shader;
}

function link(gl, vertex, fragment) {
  const program = gl.createProgram();
  const parts = [compile(gl, gl.VERTEX_SHADER, vertex), compile(gl, gl.FRAGMENT_SHADER, fragment)];
  parts.forEach((part) => gl.attachShader(program, part));
  gl.linkProgram(program);
  parts.forEach((part) => gl.deleteShader(part));
  if (!gl.getProgramParameter(program, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(program));
  const uniforms = new Map();
  return {
    program,
    at(name) {
      if (!uniforms.has(name)) uniforms.set(name, gl.getUniformLocation(program, name));
      return uniforms.get(name);
    },
  };
}

function rotation(random) {
  const [a, b, c] = [random() * 6.283, random() * 6.283, random() * 6.283];
  const [sa, ca, sb, cb, sc, cc] = [Math.sin(a), Math.cos(a), Math.sin(b), Math.cos(b), Math.sin(c), Math.cos(c)];
  return new Float32Array([
    ca * cb, sa * cb, -sb,
    ca * sb * sc - sa * cc, sa * sb * sc + ca * cc, cb * sc,
    ca * sb * cc + sa * sc, sa * sb * cc - ca * sc, cb * cc,
  ]);
}

/**
 * photo / mask 是已经加载好的图片;layout() 返回当前画面:
 * { width, height, photo:{x,y,w,h}, content:{left,top,right,bottom}, top }(CSS 像素)。
 */
export function createNewYearScene({ canvas, photo, mask, horizon, dawnX, layout, random = Math.random, now = () => performance.now(), skipIntro = false, onFail }) {
  const gl = canvas.getContext('webgl2', { alpha: true, premultipliedAlpha: true, antialias: false, depth: false, powerPreference: 'low-power' });
  if (!gl) return null;
  const hdr = gl.getExtension('EXT_color_buffer_float') || gl.getExtension('EXT_color_buffer_half_float');
  if (hdr) gl.getExtension('OES_texture_float_linear');
  const info = gl.getExtension('WEBGL_debug_renderer_info');
  const software = /swiftshader|basic render|llvmpipe|softpipe/i.test(info ? gl.getParameter(info.UNMASKED_RENDERER_WEBGL) : '');

  const star = link(gl, STAR_VERTEX, STAR_FRAGMENT);
  const point = link(gl, POINT_VERTEX, POINT_FRAGMENT);
  const down = link(gl, SCREEN_VERTEX, DOWN_FRAGMENT);
  const up = link(gl, SCREEN_VERTEX, UP_FRAGMENT);
  const composite = link(gl, SCREEN_VERTEX, COMPOSITE_FRAGMENT);

  // 均匀分布在球面上的火星,所有烟花共用一份。
  const starData = new Float32Array(STARS * 8);
  for (let i = 0; i < STARS; i += 1) {
    const z = random() * 2 - 1;
    const angle = random() * Math.PI * 2;
    const r = Math.sqrt(1 - z * z);
    starData.set([Math.cos(angle) * r, Math.sin(angle) * r, z, random(), random(), random(), random(), random()], i * 8);
  }
  const starArray = gl.createVertexArray();
  const starBuffer = gl.createBuffer();
  gl.bindVertexArray(starArray);
  gl.bindBuffer(gl.ARRAY_BUFFER, starBuffer);
  gl.bufferData(gl.ARRAY_BUFFER, starData, gl.STATIC_DRAW);
  [0, 1].forEach((slot) => {
    gl.enableVertexAttribArray(slot);
    gl.vertexAttribPointer(slot, 4, gl.FLOAT, false, 32, slot * 16);
    gl.vertexAttribDivisor(slot, 1);
  });

  const points = new Float32Array(POINT_CAPACITY * 7);
  const pointArray = gl.createVertexArray();
  const pointBuffer = gl.createBuffer();
  gl.bindVertexArray(pointArray);
  gl.bindBuffer(gl.ARRAY_BUFFER, pointBuffer);
  gl.bufferData(gl.ARRAY_BUFFER, points.byteLength, gl.DYNAMIC_DRAW);
  gl.enableVertexAttribArray(0);
  gl.vertexAttribPointer(0, 4, gl.FLOAT, false, 28, 0);
  gl.vertexAttribDivisor(0, 1);
  gl.enableVertexAttribArray(1);
  gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 28, 16);
  gl.vertexAttribDivisor(1, 1);
  const emptyArray = gl.createVertexArray();

  const image = (source) => {
    const texture = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, texture);
    gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, false);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, source);
    for (const [key, value] of [[gl.TEXTURE_MIN_FILTER, gl.LINEAR], [gl.TEXTURE_MAG_FILTER, gl.LINEAR], [gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE], [gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE]]) gl.texParameteri(gl.TEXTURE_2D, key, value);
    return texture;
  };
  const photoTexture = image(photo);
  const maskTexture = image(mask);

  let targets = [];
  let size = { w: 0, h: 0 };
  let wanted = '';
  let wantedAt = 0;
  let quality = software ? 0.5 : 1;
  const makeTarget = (w, h) => {
    const texture = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, texture);
    // 部分 WebView 只能渲染到普通颜色贴图，高光会饱和，但编队和烟花仍然可见。
    gl.texImage2D(gl.TEXTURE_2D, 0, hdr ? gl.RGBA16F : gl.RGBA8, w, h, 0,
      gl.RGBA, hdr ? gl.HALF_FLOAT : gl.UNSIGNED_BYTE, null);
    for (const [key, value] of [[gl.TEXTURE_MIN_FILTER, gl.LINEAR], [gl.TEXTURE_MAG_FILTER, gl.LINEAR], [gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE], [gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE]]) gl.texParameteri(gl.TEXTURE_2D, key, value);
    const frame = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, frame);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, texture, 0);
    return { texture, frame, w, h };
  };
  const dropTargets = () => {
    targets.forEach((target) => { gl.deleteTexture(target.texture); gl.deleteFramebuffer(target.frame); });
    targets = [];
  };
  const resize = (view) => {
    const dpr = Math.min(globalThis.devicePixelRatio || 1, 1.5) * quality;
    const w = Math.max(1, Math.round(view.width * dpr));
    const h = Math.max(1, Math.round(view.height * dpr));
    if (w === size.w && h === size.h) { wanted = ''; return; }
    // 收侧栏、拖窗口时尺寸每帧都在变:先沿用旧缓冲,停稳了再换。画面坐标按尺寸归一,旧缓冲只影响清晰度。
    const key = `${w}x${h}`;
    if (key !== wanted) { wanted = key; wantedAt = now(); }
    if (targets.length && now() - wantedAt < 120) return;
    wanted = '';
    size = { w, h };
    canvas.width = w;
    canvas.height = h;
    dropTargets();
    targets.push(makeTarget(w, h));
    for (let level = 1; level <= GLOW_LEVELS; level += 1) targets.push(makeTarget(Math.max(2, w >> level), Math.max(2, h >> level)));
  };

  const drones = createFormation(random);
  let bursts = [];
  let rockets = [];
  let clock = 0;
  let last = 0;
  let frame = 0;
  let running = false;
  let nextLaunch = Infinity;
  let programme = Math.floor(random() * PROGRAMMES.length);
  let settled = skipIntro;
  let salvo = [];
  let slow = 0;
  let measured = 0;
  let moving = -Infinity;
  let lastWidth = 0;
  let releaseTimer = 0;
  let side = 1;

  const pick = (min, max) => min + random() * (max - min);

  // 数字放在内容上方的空档;空档不够高就放到右侧楼群上空。
  const formationBox = (view) => {
    const band = view.content.top - view.top;
    const right = view.width - view.content.right;
    const overHeight = Math.min(168, (band - 40) * 0.8, (view.width * 0.62) / FORMATION_ASPECT);
    const sideHeight = Math.min(176, ((right - 64) * 0.94) / FORMATION_ASPECT);
    const water = view.photo.y + horizon * view.photo.h;
    const launch = { launchX: view.width * 0.62, launchY: water, launchWidth: view.width * 0.5, width: view.width };
    if (overHeight >= 58 || overHeight >= sideHeight) {
      const height = Math.max(46, overHeight);
      return { height, x: (view.content.left + view.content.right) / 2 - (height * FORMATION_ASPECT) / 2, y: view.top + (band - height) / 2 + 4, ...launch };
    }
    return { height: sideHeight, x: view.content.right + (right - sideHeight * FORMATION_ASPECT) / 2, y: view.top + 46, ...launch };
  };

  // 输入框变高、建议卡片出现时内容会上下移动,编队跟过去但不跳。
  let shown = null;
  const settleBox = (target, elapsed) => {
    if (!shown || Math.abs(shown.width - target.width) > 1) shown = { ...target };
    const k = 1 - Math.exp(-elapsed * 7);
    for (const key of ['x', 'y', 'height']) shown[key] += (target[key] - shown[key]) * k;
    return { ...target, x: shown.x, y: shown.y, height: shown.height };
  };

  const chooseSpot = (view, box) => {
    const left = view.content.left;
    const right = view.width - view.content.right;
    side = -side;
    const wide = Math.max(left, right) > 150;
    const useRight = wide ? right > 150 && (side > 0 || left < 150) : side > 0;
    const room = useRight ? right : left;
    if (room > 150) {
      const radius = Math.min(pick(0.46, 0.66) * room, view.height * 0.27, 250);
      const x = useRight ? view.content.right + pick(0.36, 0.68) * room : pick(0.32, 0.64) * room;
      return { x, y: pick(view.top + radius * 0.75, view.height * 0.43), radius };
    }
    // 窄窗口:两侧没有空地,就开在数字左右,不压住数字。
    const gap = useRight ? view.width - (box.x + box.height * FORMATION_ASPECT) : box.x;
    const radius = Math.max(46, Math.min(gap * 0.46, 120));
    const middle = Math.max(view.top + radius * 0.7, box.y + box.height / 2);
    return { x: useRight ? view.width - gap * 0.46 : gap * 0.46, y: middle + pick(-8, 14), radius };
  };

  const burst = (spot, plan) => {
    const add = (shellName, a, b, scale, delay = 0) => {
      const shell = SHELLS[shellName];
      bursts.push({
        shell, a, b, x: spot.x, y: spot.y, born: clock + delay, radius: spot.radius * scale,
        speed: spot.radius * scale * shell.drag / (1 - Math.exp(-shell.drag * shell.life * 0.72)),
        gravity: shell.gravity * Math.min(1.4, spot.radius / 150),
        rot: rotation(random), color: a,
      });
    };
    add(plan.shell, plan.a, plan.b, 1);
    if (plan.core) add('core', plan.core, plan.core, 0.46);
    if (plan.ring) add('ring', plan.ring, plan.ring, 1.25);
    if (bursts.length > MAX_BURSTS) bursts = bursts.slice(-MAX_BURSTS);
  };

  const launch = (spot, plan) => {
    const view = layout();
    const water = view.photo.y + horizon * view.photo.h;
    rockets.push({
      x0: spot.x + pick(-0.16, 0.16) * spot.radius, y0: water, spot, plan: plan || PROGRAMMES[programme++ % PROGRAMMES.length],
      born: clock, duration: pick(1.05, 1.35), seed: random() * 100,
    });
  };

  const tick = (view, box) => {
    const phase = settled ? Infinity : clock;
    if (!settled && clock > TIMELINE.turn + 0.55 && !salvo.length && nextLaunch === Infinity) {
      // 2027 亮起的同时,两侧齐放一轮。
      const names = [1, 0, 3, 2, 5, 0];
      salvo = names.map((plan, i) => ({ at: clock + i * 0.62 + (i > 3 ? 0.7 : 0), plan: PROGRAMMES[plan] }));
      nextLaunch = clock + 9.5;
    }
    while (salvo.length && clock >= salvo[0].at) launch(chooseSpot(view, box), salvo.shift().plan);
    if (settled && nextLaunch === Infinity) nextLaunch = clock + 0.7;
    if (phase > TIMELINE.turned && clock >= nextLaunch && !(software && clock > STILL_AFTER)) {
      launch(chooseSpot(view, box));
      if (random() < 0.28) salvo.push({ at: clock + pick(0.4, 0.9), plan: PROGRAMMES[programme++ % PROGRAMMES.length] });
      nextLaunch = clock + pick(4.2, 8.0);
    }
    rockets = rockets.filter((rocket) => {
      if (clock - rocket.born < rocket.duration) return true;
      if (!rocket.done) { rocket.done = true; burst(rocket.spot, rocket.plan); }
      return clock - rocket.born < rocket.duration + 0.7;
    });
    bursts = bursts.filter((item) => clock - item.born < item.shell.life * 1.14);
  };

  const rocketAt = (rocket, k) => {
    const ease = 1 - (1 - k) ** 2.1;
    return [
      rocket.x0 + (rocket.spot.x - rocket.x0) * ease + Math.sin(k * 9 + rocket.seed) * 1.6 * k,
      rocket.y0 + (rocket.spot.y - rocket.y0) * ease,
    ];
  };

  const writeRockets = (cursor) => {
    const put = (x, y, r, light, cr, cg, cb) => {
      if (cursor + 7 > points.length) return;
      points[cursor] = x; points[cursor + 1] = y; points[cursor + 2] = r; points[cursor + 3] = light;
      points[cursor + 4] = cr; points[cursor + 5] = cg; points[cursor + 6] = cb;
      cursor += 7;
    };
    for (const rocket of rockets) {
      const age = clock - rocket.born;
      const k = age / rocket.duration;
      if (k < 1) {
        const [x, y] = rocketAt(rocket, k);
        put(x, y, 1.7, 2.6 * (1 - k * 0.55), 1, 0.86, 0.62);
      }
      for (let i = 0; i < 46; i += 1) {
        const birth = (i / 46) * rocket.duration;
        const life = age - birth;
        const span = 0.34 + ((i * 37) % 11) * 0.028;
        if (life < 0 || life > span) continue;
        const [x, y] = rocketAt(rocket, birth / rocket.duration);
        const spin = Math.sin(i * 91.7 + rocket.seed);
        const fade = 1 - life / span;
        put(x + spin * life * 13, y + life * life * 62 + life * 9, 0.95 * (0.5 + fade * 0.5), fade * fade * 1.05, 1, 0.58, 0.24);
      }
    }
    return cursor;
  };

  const draw = (elapsed = 0) => {
    const view = layout();
    if (!(view?.width > 40) || !(view.height > 40)) return;
    moving = Math.abs(view.width - lastWidth) > 0.5 ? now() : moving;
    lastWidth = view.width;
    resize(view);
    const box = settleBox(formationBox(view), elapsed);
    tick(view, box);

    let used = writeFormation(drones, clock, box, points, 0, { settled });
    used = writeRockets(used);

    gl.bindFramebuffer(gl.FRAMEBUFFER, targets[0].frame);
    gl.viewport(0, 0, size.w, size.h);
    gl.clearColor(0, 0, 0, 0);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.enable(gl.BLEND);
    gl.blendFunc(gl.ONE, gl.ONE);

    gl.useProgram(star.program);
    gl.bindVertexArray(starArray);
    gl.uniform2f(star.at('u_view'), view.width, view.height);
    for (const item of bursts) {
      const age = clock - item.born;
      if (age <= 0) continue;
      const { shell } = item;
      gl.uniform2f(star.at('u_origin'), item.x, item.y);
      gl.uniform1f(star.at('u_time'), age);
      gl.uniform1f(star.at('u_speed'), item.speed);
      gl.uniform1f(star.at('u_drag'), shell.drag);
      gl.uniform1f(star.at('u_gravity'), item.gravity);
      gl.uniform1f(star.at('u_life'), shell.life);
      gl.uniform1f(star.at('u_tail'), shell.tail);
      gl.uniform1f(star.at('u_width'), shell.width * Math.max(0.8, Math.min(1.35, item.radius / 150)));
      gl.uniform1f(star.at('u_jitter'), shell.jitter);
      gl.uniform1f(star.at('u_shape'), shell.shape || 0);
      gl.uniformMatrix3fv(star.at('u_rot'), false, item.rot);
      gl.uniform3fv(star.at('u_colorA'), item.a);
      gl.uniform3fv(star.at('u_colorB'), item.b);
      gl.uniform1f(star.at('u_change'), shell.change);
      gl.uniform1f(star.at('u_glitter'), shell.glitter);
      gl.uniform1f(star.at('u_power'), shell.power);
      gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, TAIL_VERTICES, Math.min(shell.count, STARS));
    }

    gl.useProgram(point.program);
    gl.bindVertexArray(pointArray);
    gl.bindBuffer(gl.ARRAY_BUFFER, pointBuffer);
    gl.bufferSubData(gl.ARRAY_BUFFER, 0, points, 0, used);
    gl.uniform2f(point.at('u_view'), view.width, view.height);
    gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 4, used / 7);

    // 光晕
    gl.disable(gl.BLEND);
    gl.bindVertexArray(emptyArray);
    gl.activeTexture(gl.TEXTURE0);
    gl.useProgram(down.program);
    gl.uniform1i(down.at('u_source'), 0);
    for (let level = 1; level <= GLOW_LEVELS; level += 1) {
      const from = targets[level - 1];
      gl.bindFramebuffer(gl.FRAMEBUFFER, targets[level].frame);
      gl.viewport(0, 0, targets[level].w, targets[level].h);
      gl.bindTexture(gl.TEXTURE_2D, from.texture);
      gl.uniform2f(down.at('u_texel'), 1 / from.w, 1 / from.h);
      gl.drawArrays(gl.TRIANGLES, 0, 3);
    }
    gl.enable(gl.BLEND);
    gl.useProgram(up.program);
    gl.uniform1i(up.at('u_source'), 0);
    for (let level = GLOW_LEVELS - 1; level >= 1; level -= 1) {
      const from = targets[level + 1];
      gl.bindFramebuffer(gl.FRAMEBUFFER, targets[level].frame);
      gl.viewport(0, 0, targets[level].w, targets[level].h);
      gl.bindTexture(gl.TEXTURE_2D, from.texture);
      gl.uniform2f(up.at('u_texel'), 0.5 / from.w, 0.5 / from.h);
      gl.uniform1f(up.at('u_gain'), 0.85);
      gl.drawArrays(gl.TRIANGLES, 0, 3);
    }
    gl.disable(gl.BLEND);

    // 合成
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.viewport(0, 0, size.w, size.h);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.useProgram(composite.program);
    [targets[0].texture, targets[1].texture, targets[3].texture, photoTexture, maskTexture].forEach((texture, i) => {
      gl.activeTexture(gl.TEXTURE0 + i);
      gl.bindTexture(gl.TEXTURE_2D, texture);
    });
    ['u_lights', 'u_glow', 'u_wide', 'u_photo', 'u_mask'].forEach((name, i) => gl.uniform1i(composite.at(name), i));
    gl.uniform2f(composite.at('u_view'), view.width, view.height);
    gl.uniform4f(composite.at('u_photoRect'), view.photo.x, view.photo.y, view.photo.w, view.photo.h);
    gl.uniform1f(composite.at('u_horizon'), horizon);
    gl.uniform1f(composite.at('u_time'), clock);
    const dawn = settled ? 1 : Math.min(1, Math.max(0, (clock - TIMELINE.turn - 0.4) / 5));
    gl.uniform1f(composite.at('u_dawn'), dawn * dawn * (3 - 2 * dawn) * (0.94 + 0.06 * Math.sin(clock * 0.4)));
    gl.uniform1f(composite.at('u_dawnX'), dawnX);
    const { content } = view;
    gl.uniform4f(composite.at('u_quiet'), (content.left + content.right) / 2, (content.top + content.bottom) / 2, (content.right - content.left) / 2 - 60, (content.bottom - content.top) / 2 - 40);
    const flash = new Float32Array(16);
    const flashColor = new Float32Array(12);
    bursts.map((item) => ({ item, light: Math.exp(-(clock - item.born) * 1.9) * (clock > item.born ? 1 : 0) }))
      .sort((a, b) => b.light - a.light).slice(0, 4)
      .forEach(({ item, light }, i) => {
        flash.set([item.x, item.y, item.radius * 2.4, light * 1.5], i * 4);
        flashColor.set(item.color, i * 3);
      });
    for (let i = 0; i < 4; i += 1) if (!flash[i * 4 + 2]) flash[i * 4 + 2] = 1;
    gl.uniform4fv(composite.at('u_flash'), flash);
    gl.uniform3fv(composite.at('u_flashColor'), flashColor);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
  };

  // 画不动时(远程桌面、软件渲染)先降分辨率,不丢动画。
  const watchSpeed = (elapsed) => {
    measured += 1;
    if (measured < 30) return;
    slow = slow * 0.95 + (elapsed > 40 ? 1 : 0) * 0.05;
    if (slow > 0.6 && quality > 0.5) { quality -= 0.25; slow = 0; measured = 0; }
  };

  const loop = () => {
    if (!running) return;
    frame = requestAnimationFrame(loop);
    const time = now();
    const elapsed = time - last;
    // 没有烟花时画面只有水波和灯点,30 帧足够。
    const calm = !bursts.length && !rockets.length && clock > TIMELINE.turned + 1 && time - moving > 400;
    if (elapsed < (calm ? 30 : 14)) return;
    last = time;
    watchSpeed(elapsed);
    clock += Math.min(elapsed, 100) / 1000;
    // 没有显卡时全靠处理器画:开场照常播,之后停在一张静止的 2027 上。
    if (software && clock > STILL_AFTER && !bursts.length && !rockets.length) { running = false; cancelAnimationFrame(frame); }
    try { draw(Math.min(elapsed, 100) / 1000); } catch (error) { running = false; cancelAnimationFrame(frame); onFail?.(error); }
  };

  return {
    start() {
      clearTimeout(releaseTimer);
      if (running) return;
      running = true;
      last = now();
      frame = requestAnimationFrame(loop);
    },
    stop() {
      running = false;
      cancelAnimationFrame(frame);
      // 离开首页一阵子就把显存里的缓冲还回去,回来时按需重建。
      clearTimeout(releaseTimer);
      releaseTimer = setTimeout(() => { dropTargets(); size = { w: 0, h: 0 }; }, 30000);
    },
    // 点夜空放一朵。
    launchAt(x, y) {
      const view = layout();
      if (!view) return;
      const radius = Math.max(80, Math.min(view.width * 0.13, 190));
      if (rockets.filter((rocket) => !rocket.done).length < 5) launch({ x, y, radius: radius * pick(0.8, 1.1) });
      this.start();
    },
    get clock() { return clock; },
    destroy() {
      this.stop();
      clearTimeout(releaseTimer);
      dropTargets();
      gl.getExtension('WEBGL_lose_context')?.loseContext();
    },
  };
}
