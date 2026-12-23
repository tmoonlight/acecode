// Browser authorization and the composer's model read are separate requests.
// A normal balance refresh must not reopen the login dialog.
export function desktopLoginPhase(previous, action, next) {
  if (next.pending) return 'pending';
  if (next.error === 'offline') {
    if (action === 'retry') return 'failed';
    if (previous.pending) return 'retry';
  }
  if (next.error || !next.account) return '';
  if (action === 'retry') return 'reloading';
  if (action === 'restore' || previous.account?.id !== next.account.id ||
      (previous.pending && previous.revision !== next.revision)) return 'loading';
  return '';
}

export function desktopPickerPhase(state, options) {
  if (state.phase !== 'loading' && state.phase !== 'reloading') return state.phase;
  const managed = options?.filter(option => option.managed);
  const prefix = `(acecode:${state.account.id}) `;
  if (managed?.length && managed.every(option => option.name.startsWith(prefix))) return '';
  // Resync the profile once, even if custom models were already present.
  if (state.phase === 'loading') return 'retry';
  return managed?.length === 0 ? 'empty' : 'failed';
}
