import { useEffect, useSyncExternalStore } from 'react';
import { inviteClipboardStore } from '../lib/inviteClipboardStore.js';
import { Toggle } from './Modal.jsx';

export function InviteClipboardSetting() {
  const available = typeof window.aceDesktop_getInviteClipboardPreference === 'function';
  const state = useSyncExternalStore(inviteClipboardStore.subscribe, inviteClipboardStore.getSnapshot);
  useEffect(() => { if (available) void inviteClipboardStore.load(); }, [available]);
  if (!available) return null;
  return <>
    <div className="flex items-center justify-between gap-4 px-3.5 py-2.5 rounded-md bg-surface border border-border mb-2">
      <div className="text-[13px] font-normal">识别剪贴板中的会话邀请</div>
      <Toggle on={state.enabled} disabled={!state.loaded} onChange={(next) => void inviteClipboardStore.set(next)} ariaLabel="识别剪贴板中的会话邀请" />
    </div>
    {state.error && <div role="alert" className="text-[12px] text-danger mt-2">{state.error}<button type="button" className="ml-2 underline" disabled={state.saving} onClick={() => void (state.loaded ? inviteClipboardStore.retry() : inviteClipboardStore.load())}>重试</button></div>}
  </>;
}
