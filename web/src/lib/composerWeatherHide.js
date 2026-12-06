import { useEffect, useRef } from 'react';

// The hide button on the home composer weather asks the app to turn motion
// effects off: the switch in Settings > Appearance that also governs the
// weather, saved with the other appearance preferences in the daemon.
export const HIDE_COMPOSER_WEATHER_EVENT = 'ace:hide-composer-weather';

export function requestHideComposerWeather() {
  window.dispatchEvent(new CustomEvent(HIDE_COMPOSER_WEATHER_EVENT));
}

export function useHideComposerWeather(onHide) {
  const handler = useRef(onHide);
  handler.current = onHide;
  useEffect(() => {
    const listener = () => handler.current?.();
    window.addEventListener(HIDE_COMPOSER_WEATHER_EVENT, listener);
    return () => window.removeEventListener(HIDE_COMPOSER_WEATHER_EVENT, listener);
  }, []);
}
