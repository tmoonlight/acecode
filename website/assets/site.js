// ACECode 首页的页面交互：顶栏、下载按钮、版本清单、能力索引联动和终端演示。
(() => {
  'use strict';

  const root = document.documentElement;
  const reducedQuery = matchMedia('(prefers-reduced-motion: reduce)');
  // ?motion=full 无视系统的「减少动态效果」,和 matrix.js 一致。
  const motionFull = new URLSearchParams(location.search).get('motion') === 'full';
  const isReduced = () => !motionFull && reducedQuery.matches;
  const DOWNLOAD_PAGE = 'https://acecode.cc/download/';
  const directWindowsUrl = (version) => `https://acecodedownload.b-cdn.net/v${version}/acecode-windows-x64.zip`;

  // ---------- 顶栏 ----------
  const header = document.querySelector('.site-header');
  const onScrollHeader = () => header?.classList.toggle('is-scrolled', scrollY > 8);
  onScrollHeader();
  addEventListener('scroll', onScrollHeader, { passive: true });

  const year = document.querySelector('[data-year]');
  if (year) year.textContent = String(new Date().getFullYear());

  // ---------- 下载按钮按系统切换 ----------
  function detectOs() {
    const ua = navigator.userAgent || '';
    const plat = (navigator.userAgentData && navigator.userAgentData.platform) || navigator.platform || '';
    if (/Android|iPhone|iPad|iPod/i.test(ua)) return 'mobile';
    if (/Win/i.test(plat) || /Windows/i.test(ua)) return 'windows';
    if (/Mac/i.test(plat) || /Mac OS X/i.test(ua)) return 'mac';
    if (/Linux|X11|CrOS/i.test(plat + ua)) return 'linux';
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

  function applyDownload(version) {
    document.querySelectorAll('[data-download-primary]').forEach((a) => {
      a.href = os === 'windows' ? directWindowsUrl(version) : DOWNLOAD_PAGE;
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
  applyDownload('1.0.42');

  // ---------- 版本清单 ----------
  async function loadManifest() {
    const url = root.dataset.manifest;
    if (!url || !window.fetch) return;
    const ctrl = new AbortController();
    const timer = setTimeout(() => ctrl.abort(), 5000);
    try {
      const res = await fetch(url, { signal: ctrl.signal, cache: 'no-cache' });
      if (!res.ok) return;
      const data = await res.json();
      const latest = data && data.latest;
      const release = (data.releases || []).find((r) => r.version === latest);
      if (!latest || !release) return;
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
      const win = (release.packages || []).find((p) => p.target === 'windows-x64');
      if (win && win.size > 0) {
        const mb = `${Math.round(win.size / 1048576)} MB`;
        document.querySelectorAll('[data-package-size], [data-package-size-text], [data-download-size]').forEach((el) => {
          el.textContent = mb;
        });
      }
      applyDownload(latest);
    } catch (_) {
      // 清单读不到时保留页面里写好的版本信息。
    } finally {
      clearTimeout(timer);
    }
  }
  // 清单约 110 KB（压缩后），比整个页面还大，所以等页面加载完、浏览器空闲时再取，不占首屏。
  const kickManifest = () => {
    if ('requestIdleCallback' in window) requestIdleCallback(loadManifest, { timeout: 4000 });
    else setTimeout(loadManifest, 1500);
  };
  if (document.readyState === 'complete') kickManifest();
  else addEventListener('load', kickManifest, { once: true });

  // ---------- 能力索引与点阵联动 ----------
  const lists = [...document.querySelectorAll('[data-focus-list]')];
  let hovering = null;

  function setRowFocus(list, row) {
    lists.forEach((l) => {
      l.querySelectorAll('.index-row').forEach((r) => r.classList.toggle('is-focus', r === row));
    });
    const matrix = window.aceMatrix;
    if (!matrix) return;
    if (list && row) matrix.setFocus(Number(list.dataset.focusList), Number(row.dataset.focusIndex));
    else matrix.clearFocus();
  }

  // 没有指针悬停时，停在视口中线附近的那一行自动高亮，滚动阅读时星图跟着亮。
  function focusFromScroll() {
    if (hovering) return;
    const mid = innerHeight * 0.5;
    const band = innerHeight * 0.14;
    let best = null;
    let bestList = null;
    let bestDist = Infinity;
    for (const list of lists) {
      for (const row of list.querySelectorAll('.index-row')) {
        const r = row.getBoundingClientRect();
        const d = Math.abs(r.top + r.height / 2 - mid);
        if (d < band && d < bestDist) {
          best = row;
          bestList = list;
          bestDist = d;
        }
      }
    }
    setRowFocus(bestList, best);
  }

  let scrollQueued = false;
  addEventListener('scroll', () => {
    if (scrollQueued) return;
    scrollQueued = true;
    requestAnimationFrame(() => {
      scrollQueued = false;
      focusFromScroll();
    });
  }, { passive: true });

  for (const list of lists) {
    list.querySelectorAll('.index-row').forEach((row) => {
      row.addEventListener('pointerenter', (e) => {
        if (e.pointerType === 'touch') return;
        hovering = row;
        setRowFocus(list, row);
      });
    });
    list.addEventListener('pointerleave', () => {
      hovering = null;
      focusFromScroll();
    });
  }

  // ---------- 终端演示 ----------
  const term = document.querySelector('[data-terminal]');
  if (term) setupTerminal(term);

  function setupTerminal(el) {
    const typeTarget = el.querySelector('[data-type-target]');
    const fullText = typeTarget ? typeTarget.textContent : '';
    const steps = [...el.querySelectorAll('.term-log .term-step')];
    const sideItems = [...el.querySelectorAll('[data-side-for]')];
    const subagent = el.querySelector('[data-subagent-state]');
    const subagentText = subagent ? subagent.textContent : '';
    const results = steps.map((s) => s.querySelector('.result'));
    const resultText = results.map((r) => (r ? r.textContent : ''));
    let token = 0;
    let visible = false;

    const wait = (ms, my) => new Promise((resolve, reject) => {
      setTimeout(() => (my === token ? resolve() : reject(new Error('cancel'))), ms);
    });

    function showAll() {
      if (typeTarget) typeTarget.textContent = fullText;
      steps.forEach((s, i) => {
        s.classList.add('is-shown');
        s.classList.remove('is-running');
        if (results[i]) results[i].textContent = resultText[i];
      });
      sideItems.forEach((s) => s.classList.add('is-shown'));
      if (subagent) {
        subagent.textContent = subagentText.replace('●', '✓');
        subagent.classList.remove('running');
      }
    }

    function reset() {
      if (typeTarget) typeTarget.textContent = '';
      steps.forEach((s) => s.classList.remove('is-shown', 'is-running'));
      sideItems.forEach((s) => s.classList.remove('is-shown'));
      if (subagent) {
        subagent.textContent = subagentText;
        subagent.classList.add('running');
      }
    }

    async function play() {
      const my = ++token;
      const slow = !isReduced();
      try {
        reset();
        await wait(400, my);
        if (typeTarget) {
          if (slow) {
            for (let i = 1; i <= fullText.length; i += 1) {
              typeTarget.textContent = fullText.slice(0, i);
              await wait(26 + Math.random() * 30, my);
            }
          } else {
            typeTarget.textContent = fullText;
          }
        }
        await wait(slow ? 500 : 200, my);
        for (let i = 0; i < steps.length; i += 1) {
          const s = steps[i];
          const r = results[i];
          s.classList.add('is-shown');
          sideItems.forEach((it) => {
            if (Number(it.dataset.sideFor) === i) it.classList.add('is-shown');
          });
          if (r && s.classList.contains('term-tool')) {
            s.classList.add('is-running');
            r.textContent = s.dataset.runningText || '…';
            await wait(slow ? Number(s.dataset.step) || 600 : 220, my);
            s.classList.remove('is-running');
            r.textContent = resultText[i];
          } else {
            await wait(slow ? 300 : 150, my);
          }
          if (i === steps.length - 1 && subagent) {
            subagent.textContent = subagentText.replace('●', '✓');
            subagent.classList.remove('running');
          }
        }
        if (!slow) return;
        await wait(7000, my);
        if (visible) play();
      } catch (_) {
        // 离开视口时中断，保留完整的最后画面。
      }
    }

    if (!('IntersectionObserver' in window)) {
      showAll();
      return;
    }
    const io = new IntersectionObserver((entries) => {
      for (const e of entries) {
        if (e.isIntersecting && !visible) {
          visible = true;
          play();
        } else if (!e.isIntersecting && visible) {
          visible = false;
          token += 1;
          showAll();
        }
      }
    }, { threshold: 0.3 });
    io.observe(el);
  }
})();
