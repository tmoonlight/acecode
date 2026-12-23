import { useLayoutEffect, useRef } from 'react';
import { useTranslation } from 'react-i18next';

const labels = {
  restore: 'desktopLogin.restore',
  login: 'desktopLogin.opening',
  pending: 'desktopLogin.pending',
  logout: 'desktopLogin.signingOut',
  cancel: 'common.loading',
  empty: 'desktopLogin.empty',
  failed: 'desktopLogin.failed',
};

export function DesktopLoginDialog({ account, onConfigureModels }) {
  const { t } = useTranslation();
  const ref = useRef(null);
  const { phase, pending, send, continueWithCustomModels } = account;
  const recovery = phase === 'failed' || phase === 'empty';
  const cancel = phase === 'pending' || (recovery && pending);
  const label = t(labels[phase] || 'desktopLogin.loading');
  const secondary = cancel ? t('desktopLogin.cancel') : phase === 'empty'
    ? t(account.hasCustomModels ? 'desktopLogin.custom' : 'desktopLogin.configure')
    : t('desktopLogin.logout');
  const leave = () => {
    if (phase === 'empty') {
      continueWithCustomModels();
      if (!account.hasCustomModels) onConfigureModels();
    } else {
      void send(cancel ? 'cancel' : 'logout');
    }
  };

  // The native modal keeps the composer and any existing portals inert
  // without unmounting a draft, settings page or active conversation.
  useLayoutEffect(() => {
    const dialog = ref.current;
    dialog.showModal();
    return () => dialog.close();
  }, []);

  return (
    <dialog
      ref={ref}
      role="dialog"
      aria-modal="true"
      aria-labelledby="desktop-login-label"
      data-ace-native-overlay="blocking"
      data-ace-modal-dialog="true"
      onCancel={event => event.preventDefault()}
      onKeyDown={event => event.stopPropagation()}
      className="ace-modal-dialog ace-shadow-lg m-auto min-w-48 rounded-xl border border-border bg-surface px-6 py-5 text-[13px] text-fg outline-none backdrop:bg-bg/80 backdrop:backdrop-blur-sm"
    >
      <div className="flex flex-col items-center gap-3">
        {!recovery && <span className="ace-spinner text-[26px]" aria-hidden="true" />}
        <span id="desktop-login-label" role="status">{label}</span>
        {(cancel || recovery) && (
          <div className="flex items-center gap-2">
            <button
              type="button"
              className="rounded-md px-3 py-1.5 text-fg-2 hover:bg-surface-hi"
              onClick={leave}
            >
              {secondary}
            </button>
            {recovery && (
              <button type="button" onClick={() => void send('retry')}
                className="rounded-md bg-accent px-3 py-1.5 text-white hover:opacity-90">
                {t('common.retry')}
              </button>
            )}
          </div>
        )}
      </div>
    </dialog>
  );
}
