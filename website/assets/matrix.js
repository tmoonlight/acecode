/*
 * ACECode 首页点阵粒子。
 *
 * 一组粒子贯穿整页,随滚动在六个形态之间变形:
 *   0 首屏点阵标题  1 内核  2 能力星图  3 星野(产品界面背景)  4 三层边界  5 A> 标志
 * 每个粒子为六个形态各存一份位置,顶点着色器按滚动进度插值,CPU 不做逐粒子计算。
 * 形态的中心与尺寸取自页面里带 data-stage 的元素,所以点阵会跟着版面走。
 *
 * 调试参数:?t=秒 固定时间,?shape=0~5 固定形态,?intro=0 跳过开场,?quality=low 低画质,?gl=0 模拟不支持 WebGL,
 * ?motion=full 无视系统的「减少动态效果」(远程桌面里看完整效果用)。
 */
(() => {
  'use strict';

  const SHAPES = 6;
  const params = new URLSearchParams(location.search);
  const reducedQuery = matchMedia('(prefers-reduced-motion: reduce)');
  const motionFull = params.get('motion') === 'full';
  const isReduced = () => !motionFull && reducedQuery.matches;
  const root = document.documentElement;
  const canvas = document.querySelector('.matrix-canvas');
  if (!canvas) return;

  const gl = params.get('gl') === '0' ? null : canvas.getContext('webgl2', { antialias: false, alpha: false, depth: false, stencil: false, powerPreference: 'high-performance' });
  if (!gl) {
    root.classList.add('no-webgl');
    return;
  }

  const HEADLINE = ['极致轻量、', '功能全面的', '通用 Agent'];
  const LOGO_LETTER = 'M72 380L162 146C167 132 177 126 190 126H222C235 126 245 132 250 146L334 380H268L249 324H158L139 380H72ZM178 270H229L203 202L178 270Z';
  const LOGO_PROMPT = 'M350 180L460 256L350 332V286L394 256L350 226V180Z';

  const narrow = Math.min(innerWidth, innerHeight) < 700 || matchMedia('(pointer: coarse)').matches;
  const lowQuality = params.get('quality') === 'low';
  const COUNT = lowQuality ? 9000 : narrow ? 14000 : 28000;

  // 可复现的伪随机,方便截图对比。
  let seed = 1337;
  const rand = () => {
    seed = (seed * 1664525 + 1013904223) >>> 0;
    return seed / 4294967296;
  };
  const gauss = () => {
    const u = Math.max(rand(), 1e-6);
    return Math.sqrt(-2 * Math.log(u)) * Math.cos(Math.PI * 2 * rand());
  };
  const randomDir = () => {
    const z = rand() * 2 - 1;
    const a = rand() * Math.PI * 2;
    const r = Math.sqrt(1 - z * z);
    return [r * Math.cos(a), r * Math.sin(a), z];
  };

  // ---------- 形态生成 ----------

  // w 编码:0~1 普通粒子亮度;2~3 点阵灯(亮度 = w-2);4~5 点阵灯强调色(亮度 = w-4)。
  function rasterHeadline() {
    const scale = 4;
    const cols = 80;
    const rows = 56;
    const lineStep = 20; // 16 像素字高 + 4 像素行距
    const c = document.createElement('canvas');
    c.width = cols * scale;
    c.height = rows * scale;
    const ctx = c.getContext('2d', { willReadFrequently: true });
    ctx.fillStyle = '#fff';
    ctx.font = `${16 * scale}px "ACE Pixel"`;
    ctx.textBaseline = 'alphabetic';
    HEADLINE.forEach((line, i) => {
      ctx.fillText(line, 0, (i * lineStep + 14) * scale);
    });
    const data = ctx.getImageData(0, 0, c.width, c.height).data;
    const lit = [];
    const unlit = [];
    for (let r = 0; r < rows; r += 1) {
      for (let col = 0; col < cols; col += 1) {
        const px = (col * scale + scale / 2) | 0;
        const py = (r * scale + scale / 2) | 0;
        const a = data[(py * c.width + px) * 4 + 3];
        const cell = [col, r];
        // 行距那几行不画熄灭的灯,三行字之间留出呼吸。
        const inGap = r % lineStep >= 16;
        if (a > 127) lit.push(cell);
        else if (!inGap) unlit.push(cell);
      }
    }
    return { cols, rows, lit, unlit };
  }

  function rasterLogo() {
    const cols = 46;
    const x0 = 62;
    const x1 = 450;
    const pitch = (x1 - x0) / cols;
    const y0 = 129;
    const rows = Math.ceil((383 - y0) / pitch);
    const size = 512;
    const c = document.createElement('canvas');
    c.width = size;
    c.height = size;
    const ctx = c.getContext('2d', { willReadFrequently: true });
    ctx.translate(-10, 3);
    ctx.fillStyle = '#f00';
    ctx.fill(new Path2D(LOGO_LETTER), 'evenodd');
    ctx.fillStyle = '#00f';
    ctx.fill(new Path2D(LOGO_PROMPT));
    const data = ctx.getImageData(0, 0, size, size).data;
    const lit = [];
    for (let r = 0; r < rows; r += 1) {
      for (let col = 0; col < cols; col += 1) {
        const px = Math.round(x0 + (col + 0.5) * pitch);
        const py = Math.round(y0 + (r + 0.5) * pitch);
        const i = (py * size + px) * 4;
        if (data[i + 3] > 127) lit.push([col, r, data[i + 2] > data[i] ? 1 : 0]);
      }
    }
    return { cols, rows, lit };
  }

  function buildShapes() {
    const shapes = Array.from({ length: SHAPES }, () => new Float32Array(COUNT * 4));
    const meta = new Float32Array(COUNT * 4);
    const put = (k, i, x, y, z, w) => {
      const a = shapes[k];
      a[i * 4] = x;
      a[i * 4 + 1] = y;
      a[i * 4 + 2] = z;
      a[i * 4 + 3] = w;
    };

    // meta:x 随机种子(也用作错峰),y 分组(0~7 星团,8 为连接结构),z 尺寸抖动,w 颜色倾向
    for (let i = 0; i < COUNT; i += 1) {
      meta[i * 4] = rand();
      meta[i * 4 + 2] = rand();
      meta[i * 4 + 3] = rand();
    }

    const dust = (k, i, spread, depth, b) => {
      put(k, i, (rand() * 2 - 1) * spread, (rand() * 2 - 1) * spread * 0.62, -rand() * depth - 0.05, b * (0.25 + rand() * 0.75));
    };

    // 形态 0:点阵标题。先放亮灯,再放熄灭的灯,其余是背景浮尘。
    const head = rasterHeadline();
    let i = 0;
    for (const [col, r] of head.lit) {
      if (i >= COUNT) break;
      put(0, i, (col + 0.5) / head.cols - 0.5, -((r + 0.5) - head.rows / 2) / head.cols, 0, 2 + 0.82 + rand() * 0.18);
      i += 1;
    }
    for (const [col, r] of head.unlit) {
      if (i >= COUNT * 0.5) break;
      put(0, i, (col + 0.5) / head.cols - 0.5, -((r + 0.5) - head.rows / 2) / head.cols, 0, 2 + 0.075);
      i += 1;
    }
    for (; i < COUNT; i += 1) dust(0, i, 1.15, 1.6, 0.22);

    // 形态 5:A> 标志,A 用亮白,提示符用强调色。
    const logo = rasterLogo();
    i = 0;
    for (const [col, r, accent] of logo.lit) {
      if (i >= COUNT) break;
      const x = (col + 0.5) / logo.cols - 0.5;
      const y = -((r + 0.5) - logo.rows / 2) / logo.cols;
      put(5, i, x, y, 0, (accent ? 4 : 2) + 0.85 + rand() * 0.15);
      i += 1;
    }
    for (; i < COUNT; i += 1) dust(5, i, 1.5, 1.8, 0.2);

    // 形态 1、2、4 的分组:前 74% 均分到 8 个星团,其余是连接结构。
    const clusterCut = Math.floor(COUNT * 0.74);
    const order = Array.from({ length: COUNT }, (_, n) => n);
    for (let n = COUNT - 1; n > 0; n -= 1) {
      const m = Math.floor(rand() * (n + 1));
      [order[n], order[m]] = [order[m], order[n]];
    }
    order.forEach((p, n) => {
      meta[p * 4 + 1] = n < clusterCut ? n % 8 : 8;
    });

    // 形态 1:内核。致密的光核,外面一层薄壳和三条轨道。
    for (let n = 0; n < COUNT; n += 1) {
      const p = order[n];
      const f = n / COUNT;
      if (f < 0.62) {
        const d = randomDir();
        const r = 0.09 * Math.pow(rand(), 1.9);
        put(1, p, d[0] * r, d[1] * r, d[2] * r, 0.18 + rand() * 0.2);
      } else if (f < 0.84) {
        const d = randomDir();
        const r = 0.14 + gauss() * 0.004;
        put(1, p, d[0] * r, d[1] * r, d[2] * r, 0.22 + rand() * 0.2);
      } else {
        const ring = Math.floor(rand() * 3);
        const radius = [0.24, 0.33, 0.42][ring];
        const tilt = [0.35, -0.55, 1.1][ring];
        const a = rand() * Math.PI * 2;
        const x = Math.cos(a) * radius;
        const y0 = Math.sin(a) * radius * 0.28;
        put(1, p, x, y0 * Math.cos(tilt), y0 * Math.sin(tilt) + gauss() * 0.003, 0.3 + rand() * 0.35);
      }
    }

    // 形态 2:能力星图。8 个星团排在一条倾斜的轨道上,中心是内核,辐条把它们连起来。
    const R = 0.36;
    const clusterPos = Array.from({ length: 8 }, (_, c) => {
      const a = (c / 8) * Math.PI * 2 + 0.2;
      return [Math.cos(a) * R, 0, Math.sin(a) * R];
    });
    for (let n = 0; n < COUNT; n += 1) {
      const p = order[n];
      const cid = meta[p * 4 + 1];
      if (cid < 8) {
        const c = clusterPos[cid];
        const s = 0.034;
        put(2, p, c[0] + gauss() * s, c[1] + gauss() * s, c[2] + gauss() * s, 0.28 + rand() * 0.4);
      } else {
        const t = rand();
        if (t < 0.25) {
          const d = randomDir();
          const r = 0.045 * Math.pow(rand(), 1.6);
          put(2, p, d[0] * r, d[1] * r, d[2] * r, 0.3 + rand() * 0.3);
        } else if (t < 0.62) {
          const a = rand() * Math.PI * 2;
          put(2, p, Math.cos(a) * R, gauss() * 0.002, Math.sin(a) * R, 0.16 + rand() * 0.18);
        } else {
          const c = clusterPos[Math.floor(rand() * 8)];
          const u = 0.08 + rand() * 0.84;
          put(2, p, c[0] * u, gauss() * 0.0015, c[2] * u, 0.14 + rand() * 0.16);
        }
      }
    }

    // 形态 3:星野,铺满视口的稀疏远景。
    for (let n = 0; n < COUNT; n += 1) {
      put(3, n, (rand() * 2 - 1) * 0.62, (rand() * 2 - 1) * 0.42, -rand() * 0.9, 0.05 + Math.pow(rand(), 3) * 0.3);
    }

    // 形态 4:三层边界。分组按 mod 3 分到外、中、内三层壳,连接结构变成中心光核和层间浮尘。
    // 外两层是经纬线笼子,最内层是实心的球壳,一眼能分出三层。
    const shells = [0.38, 0.26, 0.14];
    const meridians = [14, 9, 0];
    const parallels = [9, 6, 0];
    for (let n = 0; n < COUNT; n += 1) {
      const p = order[n];
      const cid = meta[p * 4 + 1];
      if (cid < 8) {
        const layer = cid % 3;
        const r = shells[layer] + gauss() * 0.0018;
        let d;
        if (meridians[layer] === 0) {
          d = randomDir();
        } else if (rand() < 0.5) {
          const phi = (Math.floor(rand() * meridians[layer]) / meridians[layer]) * Math.PI * 2 + layer * 0.4;
          const theta = rand() * Math.PI;
          d = [Math.sin(theta) * Math.cos(phi), Math.cos(theta), Math.sin(theta) * Math.sin(phi)];
        } else {
          const theta = ((Math.floor(rand() * parallels[layer]) + 0.5) / parallels[layer]) * Math.PI;
          const phi = rand() * Math.PI * 2;
          d = [Math.sin(theta) * Math.cos(phi), Math.cos(theta), Math.sin(theta) * Math.sin(phi)];
        }
        put(4, p, d[0] * r, d[1] * r, d[2] * r, [0.22, 0.28, 0.3][layer] + rand() * 0.16);
      } else if (rand() < 0.45) {
        const d = randomDir();
        const r = 0.045 * Math.pow(rand(), 1.7);
        put(4, p, d[0] * r, d[1] * r, d[2] * r, 0.25 + rand() * 0.25);
      } else {
        const d = randomDir();
        const r = 0.42 + rand() * 0.5;
        put(4, p, d[0] * r, d[1] * r * 0.7, d[2] * r, 0.03 + rand() * 0.06);
      }
    }

    return { shapes, meta, headCols: head.cols, logoCols: logo.cols };
  }

  // ---------- 着色器 ----------

  const VERT = `#version 300 es
precision highp float;
layout(location=0) in vec4 a_s0;
layout(location=1) in vec4 a_s1;
layout(location=2) in vec4 a_s2;
layout(location=3) in vec4 a_s3;
layout(location=4) in vec4 a_s4;
layout(location=5) in vec4 a_s5;
layout(location=6) in vec4 a_meta;

uniform float uShape;
uniform float uTime;
uniform float uIntro;
uniform vec2 uView;
uniform float uDpr;
uniform vec2 uCenter[6];
uniform float uScale[6];
uniform float uPitch[6];
uniform float uSpin[6];
uniform float uTilt[6];
uniform float uDot[6];
uniform vec2 uParallax;
uniform vec2 uMouse;
uniform float uMouseAmt;
uniform float uFocus;
uniform float uFocusAmt;
uniform float uFocusShape;
uniform float uFocusMod;
uniform float uMotion;

out vec3 vColor;
out float vAlpha;
out float vLed;

mat3 rotY(float a) { float c = cos(a), s = sin(a); return mat3(c, 0., -s, 0., 1., 0., s, 0., c); }
mat3 rotX(float a) { float c = cos(a), s = sin(a); return mat3(1., 0., 0., 0., c, s, 0., -s, c); }

vec3 place(int k, vec3 p) {
  mat3 m = rotX(uTilt[k] + uParallax.y) * rotY(uSpin[k] * uTime + uParallax.x);
  return vec3(uCenter[k], 0.) + (m * p) * uScale[k];
}

float ledOf(float w) { return step(1.5, w); }
float accentOf(float w) { return step(3.5, w); }
float brightOf(float w) { return w - 2. * ledOf(w) - 2. * accentOf(w); }

float sizeOf(int k, float w) {
  // 点阵灯的点精灵比灯本身大一圈,外圈留给光晕。
  return ledOf(w) > .5 ? uPitch[k] * uScale[k] * 1.7 : uDot[k] * (.55 + a_meta.z * .9);
}

void main() {
  vec4 S[6] = vec4[6](a_s0, a_s1, a_s2, a_s3, a_s4, a_s5);
  float shape = clamp(uShape, 0., 5.);
  int a = int(floor(shape));
  int b = min(a + 1, 5);
  float f = shape - float(a);
  // 错峰变形,f 到 0.95 时所有粒子都已到位,不会留着零星的空位等滚动收尾。
  float t = clamp(f * 1.8 - a_meta.x * .7, 0., 1.);
  t = t * t * (3. - 2. * t);

  vec4 sa = S[a];
  vec4 sb = S[b];
  vec3 pa = place(a, sa.xyz);
  vec3 pb = place(b, sb.xyz);
  vec3 p = mix(pa, pb, t);

  float span = mix(uScale[a], uScale[b], t);
  float swirl = sin(3.14159 * t);
  float ph = a_meta.x * 40.;
  p += swirl * span * .16 * vec3(sin(ph + uTime * .7), cos(ph * 1.3 + uTime * .6), sin(ph * 1.7));

  // 开场:所有粒子从一个点出发,标题自左向右点亮。
  float order = ledOf(S[0].w) > .5 ? (S[0].x + .5) * .75 + a_meta.x * .25 : a_meta.x;
  float it = clamp(uIntro * 1.7 - order * .7, 0., 1.);
  it = 1. - pow(1. - it, 3.);
  vec3 seedPos = vec3(uCenter[a], 0.) + (a_meta.xzw - .5) * 6.;
  p = mix(seedPos, p, it);

  float led = mix(ledOf(sa.w), ledOf(sb.w), t);
  float accent = mix(accentOf(sa.w), accentOf(sb.w), t);
  float bright = mix(brightOf(sa.w), brightOf(sb.w), t);
  float size = mix(sizeOf(a, sa.w), sizeOf(b, sb.w), t);

  // 星团与边界的聚焦高亮。
  float onShape = (float(a) == uFocusShape ? 1. - t : 0.) + (float(b) == uFocusShape ? t : 0.);
  float cid = a_meta.y;
  float inFocus = (cid < 7.5 && abs(mod(cid, uFocusMod) - uFocus) < .5) ? 1. : 0.;
  float fw = uFocusAmt * onShape;
  bright *= mix(1., mix(.55, 2.1, inFocus), fw);
  size *= mix(1., mix(.9, 1.4, inFocus), fw);

  // 闪烁与扫描线。
  bright *= 1. + uMotion * .22 * sin(uTime * 1.6 + a_meta.w * 6.283) * (1. - led * .7);
  float sweep = smoothstep(.985, 1., sin(p.x * .0035 - uTime * 1.1));
  bright *= 1. + led * .55 * sweep * uMotion;

  // 指针附近像透镜一样鼓起、变亮。
  vec2 dm = p.xy - uMouse;
  float md = exp(-dot(dm, dm) / (2. * 140. * 140.)) * uMouseAmt;
  p.z += md * 200.;
  p.xy += normalize(dm + 1e-4) * md * 16.;
  bright *= 1. + md * 1.6;

  float D = uView.y * 1.5;
  float persp = D / max(D - p.z, 40.);
  vec2 ndc = p.xy * persp / (uView * .5);
  gl_Position = vec4(ndc, 0., 1.);
  float px = size * persp * uDpr;
  gl_PointSize = max(px, 1.);
  // 小于一个像素的点按面积降亮,远处不会糊成一片。
  float energy = px < 1. ? px * px : 1.;

  vec3 cobalt = vec3(.18, .38, 1.);
  vec3 cyan = vec3(.55, .91, 1.);
  vec3 col = mix(cobalt, cyan, smoothstep(.05, .55, bright) * (.45 + .55 * a_meta.w));
  col = mix(col, vec3(1.), smoothstep(.75, 1.7, bright) * .7);
  // 亮着的点阵灯统一成偏白的青色,熄灭的灯是暗钴蓝,不随粒子种子变化。
  vec3 ledCol = mix(cobalt * .9, mix(cyan, vec3(1.), .5), smoothstep(.1, .6, bright));
  col = mix(col, ledCol, led);
  col = mix(col, vec3(.3, .52, 1.), accent);
  vColor = col;
  vAlpha = clamp(bright, 0., 2.4) * energy * clamp(persp, .25, 1.4) * it;
  vLed = led;
}`;

  const FRAG = `#version 300 es
precision mediump float;
in vec3 vColor;
in float vAlpha;
in float vLed;
out vec4 o;
void main() {
  vec2 c = gl_PointCoord * 2. - 1.;
  float r = dot(c, c);
  if (r > 1.) discard;
  float halo = exp(-r * 3.2);
  // 点阵灯:实心圆点占点精灵半径的一半,外圈是很淡的光晕,相邻的灯会轻微连成一片。
  float ledCore = 1. - smoothstep(.2, .27, r);
  float ledHalo = exp(-r * 5.5) * .32;
  float a = mix(halo, ledCore + ledHalo, vLed) * vAlpha;
  o = vec4(vColor * a, a);
}`;

  function compile(type, src) {
    const sh = gl.createShader(type);
    gl.shaderSource(sh, src);
    gl.compileShader(sh);
    if (!gl.getShaderParameter(sh, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(sh) || 'shader');
    return sh;
  }

  function program() {
    const p = gl.createProgram();
    gl.attachShader(p, compile(gl.VERTEX_SHADER, VERT));
    gl.attachShader(p, compile(gl.FRAGMENT_SHADER, FRAG));
    gl.linkProgram(p);
    if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(p) || 'link');
    return p;
  }

  // ---------- 版面与状态 ----------

  const state = {
    shape: 0,
    shapeTarget: 0,
    mouse: [0, 0],
    mouseTarget: [0, 0],
    mouseAmt: 0,
    mouseSeen: 0,
    parallax: [0, 0],
    focus: -1,
    focusShape: 2,
    focusAmt: 0,
    focusShown: 0,
    intro: params.get('intro') === '0' ? 1 : 0,
    introStart: 0,
    dpr: Math.min(devicePixelRatio || 1, lowQuality ? 1 : 2),
    drawCount: COUNT,
    frames: [],
    degraded: 0,
  };

  const fixedTime = params.has('t') ? parseFloat(params.get('t')) : null;
  const fixedShape = params.has('shape') ? parseFloat(params.get('shape')) : null;

  const stageEls = [];
  const sectionEls = [];
  function collectStages() {
    for (let k = 0; k < SHAPES; k += 1) {
      stageEls[k] = document.querySelector(`[data-stage="${k}"]`);
      sectionEls[k] = document.querySelector(`[data-stage-section="${k}"]`);
    }
  }

  const center = new Float32Array(SHAPES * 2);
  const scale = new Float32Array(SHAPES);
  const pitch = new Float32Array(SHAPES);
  const spin = new Float32Array([0, 0.16, 0.07, 0.01, 0.09, 0]);
  const tilt = new Float32Array([0, 0.32, 0.38, 0, 0.3, 0]);
  const dot = new Float32Array([1.7, 1.5, 1.7, 1.6, 1.6, 1.6]);
  let headCols = 80;
  let logoCols = 46;

  function measure(vw, vh) {
    for (let k = 0; k < SHAPES; k += 1) {
      const el = stageEls[k];
      let cx = 0;
      let cy = 0;
      let s = Math.min(vw, vh);
      if (el && k !== 3) {
        const r = el.getBoundingClientRect();
        cx = r.left + r.width / 2 - vw / 2;
        cy = -(r.top + r.height / 2 - vh / 2);
        s = k === 0 || k === 5 ? r.width : Math.min(r.width, r.height);
      }
      if (k === 3) s = Math.max(vw, vh * 1.4);
      center[k * 2] = cx;
      center[k * 2 + 1] = cy;
      scale[k] = Math.max(s, 1);
    }
    pitch[0] = 1 / headCols;
    pitch[5] = 1 / logoCols;
  }

  function scrollShape(vh) {
    let value = 0;
    for (let k = 1; k < SHAPES; k += 1) {
      const el = sectionEls[k];
      if (!el) continue;
      const top = el.getBoundingClientRect().top;
      const from = vh * 0.92;
      const to = vh * 0.3;
      const x = Math.min(Math.max((from - top) / (from - to), 0), 1);
      value += x * x * (3 - 2 * x);
    }
    return Math.min(value, SHAPES - 1);
  }

  // ---------- 主循环 ----------

  let prog;
  let loc = {};
  let vao;
  let running = false;
  let raf = 0;
  let last = 0;
  let width = 0;
  let height = 0;
  const startedAt = performance.now();

  // 尺寸以画布实际占的 CSS 大小为准:手机地址栏伸缩时 innerHeight 和画布高度会不一致,混用会把点压扁、和版面错位。
  function resize() {
    width = canvas.clientWidth || innerWidth;
    height = canvas.clientHeight || innerHeight;
    const w = Math.round(width * state.dpr);
    const h = Math.round(height * state.dpr);
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
    }
    gl.viewport(0, 0, w, h);
  }

  function adapt(dt) {
    // 面板隐藏或切走时帧间隔会变得很长,那不是性能问题,不计入。
    if (dt > 450) return;
    state.frames.push(dt);
    if (state.frames.length < 90) return;
    const avg = state.frames.reduce((x, y) => x + y, 0) / state.frames.length;
    state.frames.length = 0;
    if (avg < 26) return;
    if (state.dpr > 1) {
      state.dpr = 1;
      resize();
    } else if (state.drawCount > COUNT * 0.35) {
      state.drawCount = Math.floor(state.drawCount * 0.7);
    }
    state.degraded += 1;
  }

  function frame(now) {
    raf = 0;
    if (!running) return;
    const dt = last ? now - last : 16;
    last = now;
    adapt(dt);
    const k = 1 - Math.exp(-Math.min(dt, 64) / 1000 * 5.5);
    const reduced = isReduced();
    const time = fixedTime ?? (now - startedAt) / 1000 * (reduced ? 0.45 : 1);

    if (state.intro < 1) {
      if (!state.introStart) state.introStart = now;
      const dur = reduced ? 1400 : 2600;
      state.intro = Math.min((now - state.introStart) / dur, 1);
    }

    measure(width, height);
    state.shapeTarget = fixedShape ?? scrollShape(height);
    state.shape += (state.shapeTarget - state.shape) * (reduced ? Math.min(k * 2, 1) : k);
    if (Math.abs(state.shapeTarget - state.shape) < 1e-4) state.shape = state.shapeTarget;

    const idle = now - state.mouseSeen > 2600;
    state.mouseAmt += ((idle ? 0 : 1) - state.mouseAmt) * k * 0.6;
    state.mouse[0] += (state.mouseTarget[0] - state.mouse[0]) * Math.min(k * 2.2, 1);
    state.mouse[1] += (state.mouseTarget[1] - state.mouse[1]) * Math.min(k * 2.2, 1);
    const px = reduced ? 0 : state.mouse[0] / width * 0.18;
    const py = reduced ? 0 : -state.mouse[1] / height * 0.12;
    state.parallax[0] += (px - state.parallax[0]) * k;
    state.parallax[1] += (py - state.parallax[1]) * k;
    if (state.focus >= 0) state.focusShown = state.focus;
    state.focusAmt += ((state.focus >= 0 ? 1 : 0) - state.focusAmt) * Math.min(k * 1.6, 1);

    gl.clearColor(0, 0, 0, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.useProgram(prog);
    gl.bindVertexArray(vao);
    gl.uniform1f(loc.uShape, state.shape);
    gl.uniform1f(loc.uTime, time);
    gl.uniform1f(loc.uIntro, state.intro);
    gl.uniform2f(loc.uView, width, height);
    gl.uniform1f(loc.uDpr, state.dpr);
    gl.uniform2fv(loc.uCenter, center);
    gl.uniform1fv(loc.uScale, scale);
    gl.uniform1fv(loc.uPitch, pitch);
    gl.uniform1fv(loc.uSpin, spin);
    gl.uniform1fv(loc.uTilt, tilt);
    gl.uniform1fv(loc.uDot, dot);
    gl.uniform2f(loc.uParallax, state.parallax[0], state.parallax[1]);
    gl.uniform2f(loc.uMouse, state.mouse[0], state.mouse[1]);
    gl.uniform1f(loc.uMouseAmt, reduced ? state.mouseAmt * 0.5 : state.mouseAmt);
    gl.uniform1f(loc.uFocus, state.focusShown);
    gl.uniform1f(loc.uFocusAmt, state.focusAmt);
    gl.uniform1f(loc.uFocusShape, state.focusShape);
    gl.uniform1f(loc.uFocusMod, state.focusShape === 4 ? 3 : 8);
    gl.uniform1f(loc.uMotion, reduced ? 0.35 : 1);
    gl.drawArrays(gl.POINTS, 0, state.drawCount);
    schedule();
  }

  function schedule() {
    if (running && !raf) raf = requestAnimationFrame(frame);
  }

  function start() {
    if (running) return;
    running = true;
    last = 0;
    schedule();
  }

  function stop() {
    running = false;
    if (raf) cancelAnimationFrame(raf);
    raf = 0;
  }

  async function init() {
    collectStages();
    try {
      await Promise.race([
        document.fonts.load('16px "ACE Pixel"', HEADLINE.join('')),
        new Promise((resolve) => setTimeout(resolve, 2500)),
      ]);
    } catch (_) {
      // 字体没加载成功时 canvas 会退回系统字体,标题仍然可读。
    }

    let built;
    try {
      prog = program();
      built = buildShapes();
    } catch (err) {
      console.warn('[matrix] fallback to text headline:', err);
      root.classList.add('no-webgl');
      return;
    }
    headCols = built.headCols;
    logoCols = built.logoCols;

    vao = gl.createVertexArray();
    gl.bindVertexArray(vao);
    built.shapes.forEach((data, k) => {
      const buf = gl.createBuffer();
      gl.bindBuffer(gl.ARRAY_BUFFER, buf);
      gl.bufferData(gl.ARRAY_BUFFER, data, gl.STATIC_DRAW);
      gl.enableVertexAttribArray(k);
      gl.vertexAttribPointer(k, 4, gl.FLOAT, false, 0, 0);
    });
    const metaBuf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, metaBuf);
    gl.bufferData(gl.ARRAY_BUFFER, built.meta, gl.STATIC_DRAW);
    gl.enableVertexAttribArray(6);
    gl.vertexAttribPointer(6, 4, gl.FLOAT, false, 0, 0);

    const names = ['uShape', 'uTime', 'uIntro', 'uView', 'uDpr', 'uCenter', 'uScale', 'uPitch', 'uSpin', 'uTilt', 'uDot', 'uParallax', 'uMouse', 'uMouseAmt', 'uFocus', 'uFocusAmt', 'uFocusShape', 'uFocusMod', 'uMotion'];
    for (const n of names) loc[n] = gl.getUniformLocation(prog, n);

    gl.disable(gl.DEPTH_TEST);
    gl.enable(gl.BLEND);
    gl.blendFunc(gl.ONE, gl.ONE);

    resize();
    root.classList.add('has-matrix');
    if (!document.hidden) start();
  }

  addEventListener('resize', () => {
    resize();
  });
  if ('ResizeObserver' in window) new ResizeObserver(() => resize()).observe(canvas);
  addEventListener('pointermove', (e) => {
    state.mouseTarget[0] = e.clientX - (width || innerWidth) / 2;
    state.mouseTarget[1] = -(e.clientY - (height || innerHeight) / 2);
    state.mouseSeen = performance.now();
  }, { passive: true });
  document.addEventListener('pointerleave', () => {
    state.mouseSeen = 0;
  });
  document.addEventListener('visibilitychange', () => {
    if (document.hidden) stop();
    else start();
  });
  canvas.addEventListener('webglcontextlost', (e) => {
    e.preventDefault();
    stop();
    root.classList.add('no-webgl');
  });

  window.aceMatrix = {
    setFocus(shape, index) {
      state.focusShape = shape;
      state.focus = index;
    },
    clearFocus() {
      state.focus = -1;
    },
    debug() {
      return { count: COUNT, drawCount: state.drawCount, dpr: state.dpr, degraded: state.degraded, shape: state.shape, intro: state.intro };
    },
  };

  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', init, { once: true });
  else init();
})();
