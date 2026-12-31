import { useEffect, useLayoutEffect, useRef, useState } from 'react';
import { trackHomeGlass } from '../lib/homeGlass.js';
import { elementInkShift } from '../lib/textInk.js';
import '../styles/home-theme-scene.css';

const MAX_RESTARTS = 5;

// 主题自带的首页动画,铺在壁纸之上、首页内容之下(App 外壳的第一个子节点)。
// scene 为空时什么都不挂;离开首页只停不拆,回来接着播,开场只在启用后第一次看到首页时播一遍。
export function HomeThemeScene({ scene, visible }) {
  if (scene !== 'new-year') return null;
  return <NewYearLayer visible={visible} />;
}

// 首页标题上面给编队留的位置(原来放 Logo 的地方),和标题连起来读作「2027 我们该做什么？」。
// 灯阵画在动画层里,这里只占位;动画画不出来时(没有 WebGL 2)才显示文字。
export function HomeSceneYear() {
  const slot = useRef(null);
  // 每次渲染都量:标题跟着项目名、语言和用户自己填的文字变,和这里在同一次渲染里更新。
  useLayoutEffect(() => {
    const align = () => {
      const title = slot.current?.parentElement?.querySelector('.ace-home-title');
      if (title) slot.current.style.setProperty('--ace-home-year-shift', String(elementInkShift(title)));
    };
    align();
    document.fonts?.ready.then(align);
  });
  return <div ref={slot} className="ace-home-year" role="img" aria-label="2027"><span aria-hidden="true">2027</span></div>;
}

function NewYearLayer({ visible }) {
  const layer = useRef(null);
  const canvas = useRef(null);
  const engine = useRef(null);
  const introPlayed = useRef(false);
  // 该不该画:首页看得见、标签页没藏起来、桌面版窗口没有最小化或收进托盘。
  const shown = useRef(visible);
  shown.current = visible;
  const windowShown = useRef(true);
  const sync = useRef(() => {
    if (shown.current && windowShown.current && !document.hidden) engine.current?.start();
    else engine.current?.stop();
  }).current;
  // 显卡重置、远程桌面重连会丢掉绘图上下文:换一块新画布重来,次数封顶。
  const [attempt, setAttempt] = useState(0);
  const [ready, setReady] = useState(false);
  const [failed, setFailed] = useState(false);

  // 内容挪位时顺带叫醒停住的画面(没有显卡时开场后就不再画),2027 才不会和标题错开。
  useLayoutEffect(() => (visible ? trackHomeGlass(layer.current, sync) : undefined), [visible, sync]);

  useEffect(() => {
    sync();
    if (!visible || engine.current) return undefined;
    let cancelled = false;
    void Promise.all([import('../lib/newYearScene/scene.js'), import('../lib/newYearScene/art.js')])
      .then(async ([{ createNewYearScene }, { loadSceneArt }]) => {
        const art = await loadSceneArt();
        if (cancelled || engine.current || !canvas.current) return;
        const instance = createNewYearScene({
          ...art,
          canvas: canvas.current,
          layout: () => homeLayout(layer.current, art.photo),
          skipIntro: introPlayed.current,
          onFail: () => { setReady(false); setFailed(true); },
        });
        setFailed(!instance);
        if (!instance) return;
        introPlayed.current = true;
        engine.current = instance;
        setReady(true);
        sync();
      })
      .catch(() => { if (!cancelled) setFailed(true); });
    return () => { cancelled = true; };
  }, [visible, attempt, sync]);

  useEffect(() => () => {
    engine.current?.destroy();
    engine.current = null;
  }, [attempt]);

  useEffect(() => {
    const target = canvas.current;
    const lost = () => {
      engine.current?.stop();
      engine.current = null;
      setReady(false);
      if (attempt >= MAX_RESTARTS) setFailed(true);
      setTimeout(() => setAttempt((value) => Math.min(value + 1, MAX_RESTARTS)), 1000);
    };
    target.addEventListener('webglcontextlost', lost);
    return () => target.removeEventListener('webglcontextlost', lost);
  }, [attempt]);

  useEffect(() => {
    const onWindow = (event) => { windowShown.current = event.detail !== false; sync(); };
    document.addEventListener('visibilitychange', sync);
    window.addEventListener('acecode:desktop-window-visibility', onWindow);
    return () => {
      document.removeEventListener('visibilitychange', sync);
      window.removeEventListener('acecode:desktop-window-visibility', onWindow);
    };
  }, [sync]);

  useEffect(() => {
    if (!visible) return undefined;
    // 点夜空的空白处放一朵;首页内容(标题、输入框、卡片)那一栏不算。
    const onClick = (event) => {
      if (!event.target?.matches?.('.ace-home-panel, .ace-home-drop-scope')) return;
      const box = layer.current?.getBoundingClientRect();
      if (box) engine.current?.launchAt(event.clientX - box.left, event.clientY - box.top);
    };
    document.addEventListener('click', onClick);
    return () => document.removeEventListener('click', onClick);
  }, [visible]);

  return (
    <div ref={layer} className="ace-home-theme-scene" data-visible={visible ? 'true' : undefined} data-failed={failed ? 'true' : undefined} aria-hidden="true">
      <canvas key={attempt} ref={canvas} data-ready={ready ? 'true' : undefined} />
    </div>
  );
}

// 画面与首页内容的位置,每帧现量:收侧栏、拖窗口、输入框变高都跟得上。
// 底图的摆法与壁纸一致(globals.css:background-size: cover; background-position: right top)。
function homeLayout(layer, photo) {
  const shell = layer?.parentElement;
  if (!shell) return null;
  const outer = layer.getBoundingClientRect();
  const content = shell.querySelector('.ace-home-content')?.getBoundingClientRect();
  const composer = shell.querySelector('.ace-home-composer')?.getBoundingClientRect();
  const title = shell.querySelector('.ace-home-title')?.getBoundingClientRect();
  const year = shell.querySelector('.ace-home-year')?.getBoundingClientRect();
  const topbar = shell.querySelector('.ace-topbar')?.getBoundingClientRect();
  const scale = Math.max(outer.width / photo.naturalWidth, outer.height / photo.naturalHeight);
  const w = photo.naturalWidth * scale;
  const h = photo.naturalHeight * scale;
  const middle = { left: outer.width * 0.25, right: outer.width * 0.75, top: outer.height * 0.3, bottom: outer.height * 0.8 };
  return {
    width: outer.width,
    height: outer.height,
    top: topbar ? topbar.bottom - outer.top : 0,
    photo: { x: outer.width - w, y: 0, w, h },
    content: content ? {
      left: (composer || content).left - outer.left,
      right: (composer || content).right - outer.left,
      top: (title || content).top - outer.top,
      bottom: content.bottom - outer.top,
    } : middle,
    year: year?.height ? { x: year.left - outer.left, y: year.top - outer.top, height: year.height } : null,
  };
}
