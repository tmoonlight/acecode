import { useEffect, useState } from 'react';
import { api } from './api.js';
import { weatherScene } from './weatherScene.js';

const REFRESH_MS = 15 * 60 * 1000;

// The current weather scene for the home composer, refreshed every 15 minutes
// and when the page comes back after being hidden longer than that. The daemon
// does the lookup and caches it. Failures are silent: an older daemon without
// the route, no network or an intranet just leave the last scene (or none).
export function useLiveWeather(enabled) {
  const [scene, setScene] = useState(null);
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
        if (alive) setScene(weatherScene(payload));
      } catch {
        // Keep whatever was showing.
      }
      if (alive) timer = setTimeout(load, REFRESH_MS);
    };
    const onVisible = () => {
      if (!document.hidden && Date.now() - fetchedAt > REFRESH_MS) load();
    };
    load();
    document.addEventListener('visibilitychange', onVisible);
    return () => {
      alive = false;
      clearTimeout(timer);
      document.removeEventListener('visibilitychange', onVisible);
    };
  }, [enabled]);
  return scene;
}
