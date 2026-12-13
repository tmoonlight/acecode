import { useLayoutEffect, useRef } from 'react';
import { isDismissShortcut } from '../lib/shortcutBindings.js';
import { useTranslation } from 'react-i18next';

function stopInteraction(event) {
  event.preventDefault();
  event.stopPropagation();
}

export function SessionNavigationMask({ open = false, onCancel }) {
  const { t } = useTranslation();
  const maskRef = useRef(null);
  // 底层编辑器挂载时可能移走焦点。全屏遮罩期间在捕获阶段收键，
  // 即使焦点落回 body，取消快捷键也要能解除遮罩。
  useLayoutEffect(() => {
    if (!open) return undefined;
    maskRef.current?.focus({ preventScroll: true });
    const onKeyDown = (event) => {
      stopInteraction(event);
      if (isDismissShortcut(event)) onCancel?.();
    };
    window.addEventListener('keydown', onKeyDown, true);
    return () => window.removeEventListener('keydown', onKeyDown, true);
  }, [open, onCancel]);
  if (!open) return null;

  const label = t('sessionNavigation.opening');

  return (
    <div
      className="fixed inset-0 z-[11000] flex cursor-wait items-center justify-center outline-none"
      style={{
        background: 'rgba(var(--ace-bg-rgb), 0.82)',
        backdropFilter: 'blur(6px)',
        WebkitBackdropFilter: 'blur(6px)',
      }}
      role="status"
      aria-live="polite"
      aria-busy="true"
      aria-label={label}
      data-ace-native-overlay="blocking"
      data-session-navigation-mask="true"
      tabIndex={0}
      ref={maskRef}
      onPointerDown={stopInteraction}
    >
      <div className="flex min-w-44 flex-col items-center gap-3 rounded-xl border border-border bg-surface px-6 py-5 ace-shadow-lg">
        <span className="ace-spinner text-[28px]" aria-hidden="true" />
        <span className="text-[13px] font-medium text-fg">{label}</span>
      </div>
    </div>
  );
}
