import { useId } from 'react';
import { clsx } from '../lib/format.js';
import { normalizeSideChatRetention, SIDE_CHAT_RETENTION_OPTIONS } from '../lib/sideChatRetention.js';

// 设置 > 常规 > 侧边聊天保留时间。值存在 daemon 的 web_ui 里,由 App 经外观偏好控制器保存。
export function SideChatRetentionSettings({ value = '30m', onChange = () => {} }) {
  const labelId = useId();
  const current = normalizeSideChatRetention(value);
  return (
    <div className="flex flex-wrap items-center justify-between gap-3 px-3.5 py-2.5 rounded-md bg-surface border border-border mb-2">
      <div className="min-w-0">
        <div id={labelId} className="text-[13px] font-normal text-fg">侧边聊天保留时间</div>
      </div>
      <div
        role="group"
        aria-labelledby={labelId}
        className="grid grid-cols-3 gap-1 p-0.5 rounded-lg border border-border bg-surface-alt shrink-0"
      >
        {SIDE_CHAT_RETENTION_OPTIONS.map((option) => {
          const active = current === option.key;
          return (
            <button
              key={option.key}
              type="button"
              aria-pressed={active}
              onClick={() => { if (!active) onChange(option.key); }}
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
