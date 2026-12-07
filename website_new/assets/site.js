// ACECode 首页的页面交互：顶栏、下载按钮、版本清单、页内导航、首屏点火和火焰。
(() => {
  'use strict';

  const root = document.documentElement;
  const params = new URLSearchParams(location.search);
  const calm = root.classList.contains('calm');
  const DOWNLOAD_PAGE = 'https://acecode.cc/download/';
  const DOWNLOAD_HOST = 'https://acecodedownload.b-cdn.net/';
  const windowsZip = (version) => `${DOWNLOAD_HOST}v${version}/acecode-windows-x64.zip`;

  // ---------- 顶栏 ----------
  const topbar = document.querySelector('.topbar');
  const onScroll = () => topbar.classList.toggle('is-scrolled', scrollY > 8);
  onScroll();
  addEventListener('scroll', onScroll, { passive: true });

  const year = document.querySelector('[data-year]');
  if (year) year.textContent = String(new Date().getFullYear());

  // ---------- 下载按钮按系统切换 ----------
  function detectOs() {
    const ua = navigator.userAgent || '';
    const platform = (navigator.userAgentData && navigator.userAgentData.platform) || navigator.platform || '';
    if (/Android|iPhone|iPad|iPod/i.test(ua)) return 'mobile';
    if (/Win/i.test(platform) || /Windows/i.test(ua)) return 'windows';
    if (/Mac/i.test(platform) || /Mac OS X/i.test(ua)) return 'mac';
    if (/Linux|X11|CrOS/i.test(platform + ua)) return 'linux';
    return 'other';
  }

  const os = detectOs();
  const labels = {
    windows: '下载 Windows 版',
    mac: '下载 macOS 版',
    linux: '下载 Linux 版',
    mobile: '前往下载页',
    other: '前往下载页',
  };

  function applyDownload(version, url) {
    document.querySelectorAll('[data-download-primary]').forEach((a) => {
      a.href = os === 'windows' ? url || windowsZip(version) : DOWNLOAD_PAGE;
      const label = a.querySelector('[data-download-label]');
      if (label) label.textContent = labels[os];
      const size = a.querySelector('[data-download-size]');
      if (size) size.hidden = os !== 'windows';
    });
    // 主按钮已经指向下载页时，旁边那个同去处的按钮就不再重复显示。
    document.querySelectorAll('[data-download-secondary]').forEach((a) => {
      a.hidden = os !== 'windows';
    });
  }
  applyDownload(root.dataset.defaultVersion);

  // ---------- 版本清单 ----------
  async function loadManifest() {
    const url = root.dataset.manifest;
    if (!url || !window.fetch) return;
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), 5000);
    try {
      const response = await fetch(url, { signal: controller.signal, cache: 'no-cache' });
      if (!response.ok) return;
      const data = await response.json();
      const latest = data && data.latest;
      const release = ((data && data.releases) || []).find((r) => r.version === latest);
      if (!release || !/^\d+\.\d+\.\d+$/.test(latest)) return;
      document.querySelectorAll('[data-version]').forEach((el) => {
        el.textContent = latest;
      });
      const date = new Date(release.published_at);
      if (!Number.isNaN(date.getTime())) {
        const text = `${date.getFullYear()} 年 ${date.getMonth() + 1} 月 ${date.getDate()} 日`;
        document.querySelectorAll('[data-release-date]').forEach((el) => {
          el.textContent = text;
        });
      }
      const zip = (release.packages || []).find(
        (p) => p.platform === 'windows' && p.arch === 'x64' && p.kind === 'zip',
      );
      if (zip && zip.size > 0) {
        const text = `${Math.round(zip.size / 1048576)} MB`;
        document.querySelectorAll('[data-package-size], [data-download-size]').forEach((el) => {
          el.textContent = text;
        });
      }
      const direct = zip && typeof zip.url === 'string' && zip.url.startsWith(DOWNLOAD_HOST) ? zip.url : '';
      applyDownload(latest, direct);
    } catch (_) {
      // 清单读不到时保留页面里写好的版本信息。
    } finally {
      clearTimeout(timer);
    }
  }
  // 清单压缩后也有一百多 KB，等页面加载完、浏览器空闲时再取，不占首屏。
  const kickManifest = () => {
    if ('requestIdleCallback' in window) requestIdleCallback(loadManifest, { timeout: 4000 });
    else setTimeout(loadManifest, 1500);
  };
  if (document.readyState === 'complete') kickManifest();
  else addEventListener('load', kickManifest, { once: true });

  // ---------- 页内导航：滚到哪一段，俯视机身上对应的点就亮起来 ----------
  const stops = new Map();
  document.querySelectorAll('[data-walk]').forEach((a) => stops.set(a.dataset.walk, a));
  if (stops.size && 'IntersectionObserver' in window) {
    const setHere = (name) => {
      stops.forEach((a, key) => {
        const here = key === name;
        a.classList.toggle('is-here', here);
        if (here) a.setAttribute('aria-current', 'true');
        else a.removeAttribute('aria-current');
      });
    };
    // 只看视口中线压在哪一段上
    const spy = new IntersectionObserver(
      (entries) => {
        entries.forEach((entry) => {
          if (entry.isIntersecting) setHere(entry.target.dataset.station);
        });
      },
      { rootMargin: '-50% 0px -50% 0px', threshold: 0 },
    );
    document.querySelectorAll('[data-station]').forEach((section) => spy.observe(section));
  }

  // ---------- 首屏：点火 ----------
  const hero = document.querySelector('.hero');
  const still = hero && hero.querySelector('.hero-still');
  if (!hero || !still) return;

  const stillReady = new Promise((resolve) => {
    if (still.complete && still.naturalWidth) resolve();
    else {
      still.addEventListener('load', resolve, { once: true });
      still.addEventListener('error', resolve, { once: true });
    }
  });

  if (params.get('intro') === '0') {
    hero.classList.add('no-intro', 'is-lit');
  } else {
    let lit = false;
    const light = () => {
      if (lit) return;
      lit = true;
      hero.classList.add('is-lit');
    };
    stillReady.then(() => setTimeout(light, 260));
    setTimeout(light, 2600); // 图片迟迟不来也别让标题一直藏着
  }

  // ---------- 首屏：火焰 ----------
  // 用一张静帧做出流动的尾焰：按遮罩只在火焰和尾流里扰动取样位置，再叠一层顺气流移动的明暗。
  const FLAME_RECT = [0.26, 0.25, 0.54, 0.47]; // 画布占舞台的范围，和 site.css 的 .hero-flame 一致
  const canvas = hero.querySelector('.hero-flame');

  const VERTEX = `
    attribute vec2 aPos;
    varying vec2 vUv;
    void main() {
      vUv = vec2(aPos.x * 0.5 + 0.5, 0.5 - aPos.y * 0.5);
      gl_Position = vec4(aPos, 0.0, 1.0);
    }`;

  const FRAGMENT = `
    #ifdef GL_FRAGMENT_PRECISION_HIGH
    precision highp float;
    #else
    precision mediump float;
    #endif
    varying vec2 vUv;
    uniform sampler2D uImage;
    uniform sampler2D uMask;
    uniform vec4 uRect;
    uniform float uTime;
    uniform float uAmp;

    float hash(vec2 p) {
      p = fract(p * vec2(123.34, 456.21));
      p += dot(p, p + 45.32);
      return fract(p.x * p.y);
    }
    float noise(vec2 p) {
      vec2 i = floor(p);
      vec2 f = fract(p);
      f = f * f * (3.0 - 2.0 * f);
      return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), f.x),
                 mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), f.x), f.y);
    }
    float fbm(vec2 p) {
      float sum = 0.0;
      float amp = 0.5;
      for (int i = 0; i < 4; i++) {
        sum += amp * noise(p);
        p = p * 2.03 + 17.1;
        amp *= 0.5;
      }
      return sum;
    }

    void main() {
      vec2 uv = uRect.xy + vUv * uRect.zw;
      float mask = texture2D(uMask, uv).r;
      if (mask < 0.004) {
        gl_FragColor = vec4(0.0);
        return;
      }
      vec2 q = vec2(uv.x * 1.777, uv.y);
      float run = uTime * 0.55;
      // 气流朝画面左边走，越往下游越乱
      float downstream = smoothstep(0.72, 0.42, uv.x);
      float n1 = fbm(vec2(q.x * 7.0 + run * 4.0, q.y * 20.0));
      float n2 = fbm(vec2(q.x * 6.0 + run * 3.2 + 40.0, q.y * 16.0 + 9.0));
      vec2 shift = (vec2(n1, n2) - 0.47) * vec2(0.011, 0.007) * (0.3 + 0.95 * downstream) * mask * uAmp;
      vec3 color = texture2D(uImage, uv + shift).rgb;
      float roll = fbm(vec2(q.x * 11.0 + run * 9.0, q.y * 26.0 + run * 0.6));
      float flicker = 0.6 * noise(vec2(uTime * 2.9, 1.7)) + 0.4 * noise(vec2(uTime * 7.1, 8.3));
      float gain = 1.0 + ((roll - 0.5) * 0.6 + (flicker - 0.5) * 0.16) * uAmp;
      color *= mix(1.0, gain, mask);
      float alpha = smoothstep(0.0, 0.22, mask);
      gl_FragColor = vec4(color * alpha, alpha);
    }`;

  function startFlame(maskImage) {
    const gl = canvas.getContext('webgl', { alpha: true, premultipliedAlpha: true, antialias: false });
    if (!gl) return;

    const compile = (type, source) => {
      const shader = gl.createShader(type);
      gl.shaderSource(shader, source);
      gl.compileShader(shader);
      return gl.getShaderParameter(shader, gl.COMPILE_STATUS) ? shader : null;
    };
    const vertex = compile(gl.VERTEX_SHADER, VERTEX);
    const fragment = compile(gl.FRAGMENT_SHADER, FRAGMENT);
    if (!vertex || !fragment) return;
    const program = gl.createProgram();
    gl.attachShader(program, vertex);
    gl.attachShader(program, fragment);
    gl.linkProgram(program);
    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) return;
    gl.useProgram(program);

    gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 1, -1, -1, 1, 1, 1]), gl.STATIC_DRAW);
    const position = gl.getAttribLocation(program, 'aPos');
    gl.enableVertexAttribArray(position);
    gl.vertexAttribPointer(position, 2, gl.FLOAT, false, 0, 0);

    const texture = (unit, image) => {
      gl.activeTexture(gl.TEXTURE0 + unit);
      gl.bindTexture(gl.TEXTURE_2D, gl.createTexture());
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, image);
    };
    try {
      texture(0, still);
      texture(1, maskImage);
    } catch (_) {
      return; // 图片读不进显卡时保留静帧
    }
    gl.uniform1i(gl.getUniformLocation(program, 'uImage'), 0);
    gl.uniform1i(gl.getUniformLocation(program, 'uMask'), 1);
    gl.uniform4fv(gl.getUniformLocation(program, 'uRect'), FLAME_RECT);
    gl.uniform1f(gl.getUniformLocation(program, 'uAmp'), calm ? 0.6 : 1);
    const timeAt = gl.getUniformLocation(program, 'uTime');
    gl.clearColor(0, 0, 0, 0);

    const resize = () => {
      const box = canvas.getBoundingClientRect();
      const ratio = Math.min(window.devicePixelRatio || 1, 1.5);
      const scale = Math.min(1, 1500 / Math.max(1, box.width * ratio));
      const width = Math.max(2, Math.round(box.width * ratio * scale));
      const height = Math.max(2, Math.round(box.height * ratio * scale));
      if (canvas.width !== width || canvas.height !== height) {
        canvas.width = width;
        canvas.height = height;
        gl.viewport(0, 0, width, height);
      }
    };

    const fixedTime = params.get('t'); // ?t=3 固定时间，截图对比用
    const speed = calm ? 0.55 : 1;
    let visible = true;
    let frame = 0;
    let started = false;
    const draw = (now) => {
      frame = 0;
      resize();
      gl.uniform1f(timeAt, fixedTime !== null ? Number(fixedTime) || 0 : (now / 1000) * speed);
      gl.clear(gl.COLOR_BUFFER_BIT);
      gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
      if (!started) {
        started = true;
        canvas.classList.add('is-on');
      }
      schedule();
    };
    const schedule = () => {
      if (!frame && visible && !document.hidden && !gl.isContextLost()) frame = requestAnimationFrame(draw);
    };
    if ('IntersectionObserver' in window) {
      new IntersectionObserver((entries) => {
        visible = entries[entries.length - 1].isIntersecting;
        schedule();
      }).observe(hero);
    }
    document.addEventListener('visibilitychange', schedule);
    canvas.addEventListener('webglcontextlost', (event) => {
      event.preventDefault();
      canvas.classList.remove('is-on');
    });
    schedule();
  }

  if (canvas && params.get('gl') !== '0') {
    const maskImage = new Image();
    maskImage.onload = () => stillReady.then(() => {
      if (still.naturalWidth) startFlame(maskImage);
    });
    maskImage.src = 'assets/media/hero-flame-mask.png';
  }
})();
