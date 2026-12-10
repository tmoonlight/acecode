// 放映:盖住整个窗口并要求全屏。可以换成演讲者视图(当前页、下一步、备注、计时),再开一个给观众看的窗口。
import { useEffect, useReducer, useRef, useState } from 'react';
import { createPortal } from 'react-dom';
import { notifyNativeSurfaceOverlayChange } from '../../lib/agentBrowserSurfaceCoordinator.js';
import { AudienceWindow, canOpenAudienceWindow } from '../../lib/slides/showChannel.js';
import { SlideShowPlayer } from '../../lib/slides/showPlayer.js';
import { applyShowAction, showKey } from '../../lib/slides/showSource.js';
import { VsIcon } from '../Icon.jsx';
import { ShowCanvas } from './ShowCanvas.jsx';
import '../../styles/slide-show.css';

const IDLE_MS = 2000;
const WHEEL_PAUSE_MS = 250;

function ShowButton({ icon, label, children, ...props }) {
  return (
    <button type="button" aria-label={label} title={label} onMouseDown={(event) => event.preventDefault()} {...props}>
      {icon && <VsIcon name={icon} size={18} />}{children}
    </button>
  );
}

const clock = (ms) => {
  const seconds = Math.floor(ms / 1000);
  const pad = (value) => String(value).padStart(2, '0');
  return `${seconds >= 3600 ? `${Math.floor(seconds / 3600)}:` : ''}${pad(Math.floor(seconds / 60) % 60)}:${pad(seconds % 60)}`;
};

function Timer() {
  const [from, setFrom] = useState(() => Date.now());
  const [now, setNow] = useState(from);
  useEffect(() => {
    const timer = setInterval(() => setNow(Date.now()), 500);
    return () => clearInterval(timer);
  }, []);
  return (
    <button type="button" className="ace-show-timer" title="重新计时" aria-label="重新计时" onMouseDown={(event) => event.preventDefault()}
      onClick={() => { setFrom(Date.now()); setNow(Date.now()); }}>
      {clock(Math.max(0, now - from))}
    </button>
  );
}

// 鼠标、键盘、滚轮都变成同一种动作。鼠标停下一会儿就藏起来。
export function useShowInput(rootRef, act) {
  const actRef = useRef(act);
  actRef.current = act;
  const [idle, setIdle] = useState(false);
  useEffect(() => {
    let digits = '';
    // 放映期间按键一律不往外传:底下的输入框和全局快捷键都不该有反应。
    const onKey = (event) => {
      event.stopImmediatePropagation();
      const result = showKey(event, digits);
      digits = result.digits;
      if (!result.action) return;
      event.preventDefault();
      if (!event.repeat || /Arrow|Page/.test(event.key)) actRef.current(result);
    };
    const swallow = (event) => event.stopImmediatePropagation();
    window.addEventListener('keydown', onKey, true);
    window.addEventListener('keypress', swallow, true);
    window.addEventListener('keyup', swallow, true);
    return () => {
      window.removeEventListener('keydown', onKey, true);
      window.removeEventListener('keypress', swallow, true);
      window.removeEventListener('keyup', swallow, true);
    };
  }, []);
  useEffect(() => {
    const root = rootRef.current;
    let timer = setTimeout(() => setIdle(true), IDLE_MS);
    let wheeled = 0;
    const wake = () => {
      setIdle(false);
      clearTimeout(timer);
      timer = setTimeout(() => setIdle(true), IDLE_MS);
    };
    const onWheel = (event) => {
      if (event.target.closest('[data-show-scroll]')) return;
      event.preventDefault();
      if (event.ctrlKey || !event.deltaY || event.timeStamp - wheeled < WHEEL_PAUSE_MS) return;
      wheeled = event.timeStamp;
      actRef.current({ action: event.deltaY > 0 ? 'next' : 'previous' });
    };
    root.addEventListener('pointermove', wake);
    root.addEventListener('wheel', onWheel, { passive: false });
    return () => {
      clearTimeout(timer);
      root.removeEventListener('pointermove', wake);
      root.removeEventListener('wheel', onWheel);
    };
  }, [rootRef]);
  return idle;
}

// welcome:{ token, cwd, path },给观众窗口打开同一份文件。source 可以晚到:先盖住屏幕并要求全屏(浏览器只在
// 单击之后的一小会儿里答应),存盘、读动画的时候是黑屏。根元素从头到尾是同一个,换掉它全屏就没了。
export function SlideShow({ source, start, welcome, onExit }) {
  const rootRef = useRef(null);
  const [player, setPlayer] = useState(null);
  useEffect(() => { if (source) setPlayer(new SlideShowPlayer(source.playback, { start })); }, [source]); // start 只在开始时用
  const [presenting, setPresenting] = useState(false); // 演讲者视图
  const presentingRef = useRef(false);
  presentingRef.current = presenting;
  const [noteSize, setNoteSize] = useState(18);
  const [, refresh] = useReducer((count) => count + 1, 0);
  const exitRef = useRef(null);
  exitRef.current = () => onExit(player?.slide ?? start);
  const act = (message) => {
    if (message.action === 'exit' || (player && !applyShowAction(player, message))) exitRef.current();
  };
  const actRef = useRef(act);
  actRef.current = act;
  const idle = useShowInput(rootRef, act);

  useEffect(() => {
    const root = rootRef.current;
    const before = document.activeElement;
    root.focus({ preventScroll: true });
    notifyNativeSurfaceOverlayChange();
    // 全屏按 Esc 时浏览器自己退出全屏,页面收不到按键。演讲者视图里打开观众窗口也会退出全屏,那时接着放。
    const onChange = () => { if (!document.fullscreenElement && !presentingRef.current) exitRef.current(); };
    root.addEventListener('fullscreenchange', onChange);
    root.requestFullscreen?.({ navigationUI: 'hide' }).catch(() => {}); // 不让全屏时就盖满窗口
    return () => {
      root.removeEventListener('fullscreenchange', onChange);
      if (document.fullscreenElement === root) void document.exitFullscreen().catch(() => {});
      before?.focus?.({ preventScroll: true });
      notifyNativeSurfaceOverlayChange();
    };
  }, []);

  const [audience, setAudience] = useState(null);
  useEffect(() => {
    if (!player) return undefined;
    const link = new AudienceWindow({ welcome, share: () => player.share(), onInput: (message) => actRef.current(message), onChange: refresh });
    setAudience(link);
    const stop = player.subscribe(() => { link.update(); refresh(); });
    return () => { stop(); link.close(); };
  }, [player, welcome]);

  const slide = player?.slide ?? start;
  const controls = player && (
    <div className="ace-show-controls" role="toolbar" aria-label="放映" onClick={(event) => event.stopPropagation()}>
      <ShowButton icon="arrowLeft" label="上一步" onClick={() => act({ action: 'previous' })} />
      <ShowButton icon="arrowRight" label="下一步" onClick={() => act({ action: 'next' })} />
      <span>{slide + 1} / {source.slides.length}</span>
      <ShowButton icon="User" label="演讲者视图" aria-pressed={presenting} onClick={() => setPresenting((value) => !value)} />
      {presenting && audience && canOpenAudienceWindow() && (
        <ShowButton icon="WindowPopOut" label="打开观众窗口" disabled={audience.connected} onClick={() => { void audience.open(); }}>
          <span>{audience.connected ? '观众窗口已打开' : '观众窗口'}</span>
        </ShowButton>
      )}
      <ShowButton icon="Close" label="结束放映" onClick={() => exitRef.current()} />
    </div>
  );
  const stage = player && <ShowCanvas live source={source} player={player} read={(item) => item.view()} label={`第 ${slide + 1} 页`} />;
  return createPortal(
    <div ref={rootRef} className={`ace-show${presenting ? ' is-presenter' : ''}`} role="dialog" aria-modal="true" aria-label="放映" tabIndex={-1}
      data-ace-native-overlay="blocking" data-idle={idle && !presenting ? 'true' : undefined} onContextMenu={(event) => event.preventDefault()}
      onMouseDown={(event) => event.preventDefault()} onClick={presenting ? undefined : () => act({ action: 'next' })}>
      {player && presenting && (
        <>
          <section className="ace-show-current" onClick={() => act({ action: 'next' })}>{stage}</section>
          <aside className="ace-show-side">
            <Timer />
            <div className="ace-show-next">
              <h2>下一步</h2>
              <ShowCanvas source={source} player={player} read={(item) => item.upcoming()} label="下一步" />
            </div>
            <div className="ace-show-notes">
              <h2>
                备注
                <ShowButton label="缩小备注" onClick={() => setNoteSize((size) => Math.max(12, size - 2))}>A−</ShowButton>
                <ShowButton label="放大备注" onClick={() => setNoteSize((size) => Math.min(48, size + 2))}>A+</ShowButton>
              </h2>
              <p data-show-scroll="true" style={{ fontSize: noteSize }}>{source.slides[slide].notes}</p>
            </div>
          </aside>
        </>
      )}
      {player && !presenting && stage}
      {player?.ended && !presenting && <p className="ace-show-end">放映结束，单击退出</p>}
      {controls}
    </div>,
    document.body,
  );
}
