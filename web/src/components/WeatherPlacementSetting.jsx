import { clsx } from '../lib/format.js';
import { normalizeWeatherPlacement } from '../lib/weatherPlacement.js';

const OPTIONS = [
  { key: 'home', label: '首页' },
  { key: 'session', label: '会话页' },
  { key: 'both', label: '都显示' },
];

// 设置 > 外观 >「天气效果」下面的一行,只在开关打开时显示。
export function WeatherPlacementSetting({ placement, onPlacementChange }) {
  const selected = normalizeWeatherPlacement(placement);
  return (
    <div className="flex flex-wrap items-center justify-between gap-3 px-3.5 py-2.5 rounded-md bg-surface border border-border mb-2 max-w-md">
      <div id="settings-weather-placement-label" className="text-[13px] font-normal">显示位置</div>
      <div
        role="group"
        aria-labelledby="settings-weather-placement-label"
        className="grid grid-cols-3 gap-1 p-0.5 rounded-lg border border-border bg-surface-alt shrink-0"
      >
        {OPTIONS.map((option) => {
          const active = selected === option.key;
          return (
            <button
              key={option.key}
              type="button"
              aria-pressed={active}
              data-weather-placement={option.key}
              onClick={() => { if (!active) onPlacementChange(option.key); }}
              className={clsx(
                'h-7 min-w-14 px-3 rounded-md text-[12px] font-normal transition',
                active ? 'bg-accent text-white shadow-sm' : 'text-fg-2 hover:bg-surface-hi hover:text-fg',
              )}
            >
              {option.label}
            </button>
          );
        })}
      </div>
    </div>
  );
}
