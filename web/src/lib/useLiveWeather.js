import { useEffect, useState } from 'react';
import { api } from './api.js';
import { weatherScene } from './weatherScene.js';

const REFRESH_MS = 15 * 60 * 1000;

// The last answer, shared by the home and the session composer: going from one
// to the other (or back from a question) neither asks again nor blinks.
let known = { scene: null, at: -Infinity };
const knownScene = () => (Date.now() - known.at < REFRESH_MS ? known.scene : null);

// The current weather scene for the composer, refreshed every 15 minutes
// and when the page comes back after being hidden longer than that. The daemon
// does the lookup and caches it. Failures are silent: an older daemon without
// the route, no network or an intranet just leave the last scene (or none).
export function useLiveWeather(enabled) {
  const [scene, setScene] = useState(() => (enabled ? knownScene() : null));
  useEffect(() => {
    if (!enabled) {
      setScene(null);
      return undefined;
    }
    let alive = true;
    let timer = 0;
    let fetchedAt = 0;
    const load = async () => {
      clearTimeout(timer);
      fetchedAt = Date.now();
      try {
        const payload = await api.getWeather();
        known = { scene: weatherScene(payload), at: Date.now() };
        if (alive) setScene(known.scene);
      } catch {
        // Keep whatever was showing.
      }
      if (alive) timer = setTimeout(load, REFRESH_MS);
    };
    const onVisible = () => {
      if (!document.hidden && Date.now() - fetchedAt > REFRESH_MS) load();
    };
    const age = Date.now() - known.at;
    if (age < REFRESH_MS) {
      fetchedAt = known.at;
      setScene(known.scene);
      timer = setTimeout(load, REFRESH_MS - age);
    } else {
      load();
    }
    document.addEventListener('visibilitychange', onVisible);
    return () => {
      alive = false;
      clearTimeout(timer);
      document.removeEventListener('visibilitychange', onVisible);
    };
  }, [enabled]);
  return scene;
}
