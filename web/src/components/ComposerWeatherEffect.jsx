import { createContext, useContext, useEffect, useLayoutEffect, useRef, useState } from 'react';
import { createPortal } from 'react-dom';
import { useTheme } from '../theme.jsx';
import { useLiveWeather } from '../lib/useLiveWeather.js';
import { DEFAULT_WEATHER_PLACEMENT, weatherShownAt } from '../lib/weatherPlacement.js';
import '../styles/composer-weather.css';

// Where Settings > Appearance puts the weather: the home composer (the default),
// the session composer, or both. App provides it.
const WeatherPlacementContext = createContext(DEFAULT_WEATHER_PLACEMENT);
export const WeatherPlacementProvider = WeatherPlacementContext.Provider;

// 首页由主题自带的动画接管时为 true:首页不再画天气(晴天的蓝天和太阳会盖在主题的画面上)、图标让位给
// 动画里的 2027(HomeThemeScene.jsx::HomeSceneYear),会话页不受影响。
const HomeSceneContext = createContext(false);
export const HomeSceneProvider = HomeSceneContext.Provider;
export const useHomeScene = () => useContext(HomeSceneContext);

function useWeatherAt(place) {
  const { theme, themeEffects } = useTheme();
  const covered = useHomeScene() && place === 'home';
  const shown = !covered && weatherShownAt(useContext(WeatherPlacementContext), place) && themeEffects;
  const scene = useLiveWeather(shown);
  return { scene: shown ? scene : null, dark: theme === 'dark' };
}

// The real outside weather around the new-task home composer. InputBar mounts
// this for the hero variant; the composer of an open session gets the quiet
// ComposerCornerWeather below. The drawing code and its art load on demand;
// nothing is shown, or fetched, while the Appearance weather switch is off or set
// to the other place, and nothing is shown while the weather is unknown.
export function ComposerWeatherEffect({ textLength }) {
  const { scene, dark } = useWeatherAt('home');
  return scene ? <WeatherLayers scene={scene} dark={dark} textLength={textLength} /> : null;
}

// The quiet version for the composer under a conversation: a small patch of sky
// in the card's empty top-right corner (see composerWeather/corner.js). `text` is
// whatever the editor shows, so the weather can step aside before text reaches
// it; `edge` is false while something else sits right on the card's top edge.
export function ComposerCornerWeather({ text, edge }) {
  const { scene, dark } = useWeatherAt('session');
  return scene ? <CornerLayers scene={scene} dark={dark} text={text} edge={edge} /> : null;
}

function CornerLayers({ scene, dark, text, edge }) {
  const box = useRef(null);
  const sky = useRef(null);
  const top = useRef(null);
  const engine = useRef(null);
  const latest = useRef(null);
  latest.current = { scene, dark, text };

  useEffect(() => {
    let disposed = false;
    let instance = null;
    import('../lib/composerWeather/corner.js').then(async ({ loadArt, mountCornerWeather }) => {
      await loadArt();
      if (disposed || !box.current) return;
      const now = latest.current;
      instance = mountCornerWeather({ card: box.current.parentElement, box: box.current, sky: sky.current,
        edge: top.current }, { scene: now.scene, dark: now.dark });
      instance.setText(now.text);
      instance.start();
      engine.current = instance;
    }).catch(() => {});
    return () => {
      disposed = true;
      engine.current = null;
      instance?.dispose();
    };
  }, []);
  useEffect(() => { engine.current?.setScene(scene); }, [scene]);
  useEffect(() => { engine.current?.setDark(dark); }, [dark]);
  useEffect(() => { engine.current?.setText(text); }, [text]);

  return <>
    <div ref={box} aria-hidden="true" className="ace-weather-corner"><canvas ref={sky} /></div>
    <canvas ref={top} aria-hidden="true" className="ace-weather-edge" hidden={!edge} />
  </>;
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

  return <>
    {host && createPortal(<canvas ref={back} aria-hidden="true" className="ace-weather-back" />, host)}
    <div ref={glassBox} aria-hidden="true" className="ace-weather-glass"><canvas ref={glass} /></div>
    <canvas ref={sky} aria-hidden="true" className="ace-weather-sky" />
    <canvas ref={drip} aria-hidden="true" className="ace-weather-drip" />
  </>;
}
