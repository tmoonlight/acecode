import { useEffect, useRef } from 'react';
import { useTheme } from '../theme.jsx';
import { useWinterHoliday } from '../lib/useWinterHoliday.js';
import { mountComposerSnow, paintFrost } from '../lib/composerSnow.js';
import '../styles/composer-snow.css';

function WinterComposer({ dark, textLength }) {
  const snow = useRef(null);
  const upper = useRef(null);
  const lower = useRef(null);
  const simulation = useRef(null);
  const previousLength = useRef(textLength);
  useEffect(() => {
    paintFrost(upper.current, 112, dark, 220, 120);
    paintFrost(lower.current, 239, dark, 88, 44);
    const field = mountComposerSnow(snow.current, dark);
    simulation.current = field;
    return () => {
      simulation.current = null;
      field.dispose();
    };
  }, [dark]);
  useEffect(() => {
    if (textLength !== previousLength.current) {
      simulation.current?.disturb(textLength === 0 && previousLength.current >= 2);
      previousLength.current = textLength;
    }
  }, [textLength]);

  const strength = 1 - .94 * Math.min(1, textLength / 24);
  return <>
    <div aria-hidden="true" className="ace-composer-frost"
      style={{ opacity: strength, '--ace-frost-scale': .35 + .65 * strength }}>
      <canvas ref={upper} className="ace-frost-upper" />
      <canvas ref={lower} className="ace-frost-lower" />
    </div>
    <canvas aria-hidden="true" className="ace-composer-snow" ref={snow} />
  </>;
}

// Only the new-task home composer gets the decoration; InputBar mounts this for the hero variant.
export function SeasonalComposerEffect({ textLength }) {
  const winter = useWinterHoliday();
  const { theme, themeEffects } = useTheme();
  return winter && themeEffects ? <WinterComposer dark={theme === 'dark'} textLength={textLength} /> : null;
}
