import { useEffect, useLayoutEffect, useRef, useState } from 'react';
import { createPortal } from 'react-dom';
import { useTheme } from '../theme.jsx';
import { useLiveWeather } from '../lib/useLiveWeather.js';
import { requestHideComposerWeather } from '../lib/composerWeatherHide.js';
import { VsIcon } from './Icon.jsx';
import { toast } from './Toast.jsx';
import '../styles/composer-weather.css';

// The real outside weather around the new-task home composer. InputBar mounts
// this for the hero variant only. The drawing code and its art load on demand;
// nothing is shown, or fetched, while motion effects are off, and nothing is
// shown while the weather is unknown.
export function ComposerWeatherEffect({ textLength }) {
  const { theme, themeEffects } = useTheme();
  const scene = useLiveWeather(themeEffects);
  return themeEffects && scene ? <WeatherLayers scene={scene} dark={theme === 'dark'} textLength={textLength} /> : null;
}

function WeatherLayers({ scene, dark, textLength }) {
  const back = useRef(null);
  const sky = useRef(null);
  const glassBox = useRef(null);
  const glass = useRef(null);
  const drip = useRef(null);
  const engine = useRef(null);
  const latest = useRef(null);
  const previousLength = useRef(textLength);
  const [host, setHost] = useState(null);
  latest.current = { scene, dark, textLength };

  // The back layer goes next to the card's wrapper rather than inside it: the
  // wrapper is raised above the page (for the composer's menus), and light and
  // clouds must stay behind the home title and logo.
  useLayoutEffect(() => {
    const card = sky.current?.parentElement;
    setHost(card?.closest('.ace-home-composer') || card?.parentElement?.parentElement || null);
  }, []);

  useEffect(() => {
    if (!host) return undefined;
    let disposed = false;
    let instance = null;
    import('../lib/composerWeather/engine.js').then(async ({ loadArt, mountWeather }) => {
      await loadArt();
      if (disposed || !sky.current) return;
      const now = latest.current;
      instance = mountWeather({ card: sky.current.parentElement, back: back.current, sky: sky.current,
        glassBox: glassBox.current, glass: glass.current, drip: drip.current }, { scene: now.scene, dark: now.dark });
      instance.setText(now.textLength, false, true);
      previousLength.current = now.textLength;
      engine.current = instance;
    }).catch(() => {});
    return () => {
      disposed = true;
      engine.current = null;
      instance?.dispose();
    };
  }, [host]);
  useEffect(() => { engine.current?.setScene(scene); }, [scene]);
  useEffect(() => { engine.current?.setDark(dark); }, [dark]);
  useEffect(() => {
    if (textLength === previousLength.current) return;
    engine.current?.setText(textLength, textLength === 0 && previousLength.current >= 2);
    previousLength.current = textLength;
  }, [textLength]);

  // Turns motion effects off for good (until switched back on in Appearance).
  const hide = () => {
    requestHideComposerWeather();
    toast({ text: '已隐藏天气效果，可在 设置 > 外观 > 动态效果 中重新打开' });
  };

  return <>
    {host && createPortal(<canvas ref={back} aria-hidden="true" className="ace-weather-back" />, host)}
    <div ref={glassBox} aria-hidden="true" className="ace-weather-glass"><canvas ref={glass} /></div>
    <canvas ref={sky} aria-hidden="true" className="ace-weather-sky" />
    <canvas ref={drip} aria-hidden="true" className="ace-weather-drip" />
    <div className="ace-weather-hide">
      <button type="button" onClick={hide}
        className="inline-flex items-center gap-1.5 h-7 px-3 rounded-full border border-border bg-surface text-[12px] text-fg shadow-sm hover:bg-surface-hi transition-colors">
        <span>隐藏天气</span>
        <VsIcon name="close" size={12} />
      </button>
    </div>
  </>;
}
