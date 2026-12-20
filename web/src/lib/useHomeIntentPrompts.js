import { useEffect, useState } from 'react';
import { apiConnectionScope } from './api.js';
import { createHomeIntentController, homeIntentErrorMessage, isHomeIntentRefreshShortcut } from './homeIntentPrompts.js';
import { USER_ACTIVITY_EVENT } from './userActivity.js';
import { toast } from '../components/Toast.jsx';

const DISABLED_STATE = Object.freeze({ suggestions: [] });

// `enabled` false (signed out, the account state is not known yet, or Settings
// turned the generated cards off) stops
// every request; the home page then falls back to the fixed cards.
export function useHomeIntentPrompts(api, enabled) {
  const [state, setState] = useState({ suggestions: [] });
  const scope = apiConnectionScope(api);
  useEffect(() => {
    if (!enabled) return undefined;
    setState({ suggestions: [] });
    const controller = createHomeIntentController({ api, onChange: setState,
      onError: (error) => toast({ kind: 'err', text: homeIntentErrorMessage(error) }) });
    const wake = () => { if (!document.hidden) void controller.wake(); };
    // TODO(home-intent-prompts): Remove Ctrl+Y after validating intent generation.
    // Capture before Slate/browser redo; one key press must not edit the draft.
    const onKey = (event) => {
      if (!isHomeIntentRefreshShortcut(event)) return;
      event.preventDefault();
      event.stopImmediatePropagation();
      if (!event.repeat) void controller.refresh();
    };
    window.addEventListener('keydown', onKey, true);
    window.addEventListener('focus', wake);
    window.addEventListener(USER_ACTIVITY_EVENT, controller.activate);
    document.addEventListener('visibilitychange', wake);
    void controller.start();
    return () => {
      window.removeEventListener('keydown', onKey, true);
      window.removeEventListener('focus', wake);
      window.removeEventListener(USER_ACTIVITY_EVENT, controller.activate);
      document.removeEventListener('visibilitychange', wake);
      controller.dispose();
    };
  }, [enabled, scope]);
  return enabled ? state : DISABLED_STATE;
}
