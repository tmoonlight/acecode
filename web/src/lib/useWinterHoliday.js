import { useEffect, useState } from 'react';

export function isWinterHoliday(date = new Date()) {
  const month = date.getMonth();
  return month === 11 || (month === 0 && date.getDate() === 1);
}

export function useWinterHoliday() {
  const [active, setActive] = useState(isWinterHoliday);
  useEffect(() => {
    let timer;
    function sync() {
      clearTimeout(timer);
      const now = new Date();
      setActive(isWinterHoliday(now));
      const midnight = new Date(now);
      midnight.setHours(24, 0, 0, 0);
      timer = setTimeout(sync, midnight - now);
    }
    sync();
    document.addEventListener('visibilitychange', sync);
    return () => {
      clearTimeout(timer);
      document.removeEventListener('visibilitychange', sync);
    };
  }, []);
  return active;
}
