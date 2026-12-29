import { DesktopAccountContext } from '../lib/useDesktopAccount.js';
import { openExternalUrl } from '../lib/externalUrl.js';
import { Fragment, useContext, useRef, useState } from 'react';
import {
  invokeTopBarQuickAction,
  topBarQuickActionsForShell,
  topBarQuickActionNeedsSeparator,
  topBarQuickActionShortcutLabel,
  topBarQuickActionsMenuWidth,
} from '../lib/topBarQuickActions.js';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { VsIcon } from './Icon.jsx';
import { isAndroidApp } from '../lib/mobileShell.js';
import { openSessionSharing } from '../lib/sharingEvents.js';

export function SidebarQuickMenu({
  sidebarWidth,
  versionLabel = '',
  updateChecking = false,
  onBeforeOpen,
  onNewSession,
  onOpenLoop,
  onOpenSearch,
  onSettings,
  office,
  onAppearance,
  onAbout,
  onOpenFeedback,
  onCheckUpdates,
  onExit,
  ...buttonProps
}) {
  const [open, setOpen] = useState(false);
  const anchorRef = useRef(null);
  const androidApp = isAndroidApp();
  const desktop = useContext(DesktopAccountContext);
  const user = desktop?.account;
  const actions = topBarQuickActionsForShell({
    androidApp, desktop: !!desktop, signedIn: !!user,
    loginAvailable: desktop?.available, loginPending: desktop?.pending,
  });
  const selectAction = (actionId) => {
    setOpen(false);
    if (actionId === 'login') return desktop.send('login');
    if (actionId === 'cancel-login') return desktop.send('cancel');
    if (actionId === 'wallet') return openExternalUrl('https://customers.acecode.cc/customerv2/wallet');
    if (actionId === 'switch-account') return desktop.send(desktop.pending ? 'cancel' : 'login');
    if (actionId === 'logout') return desktop.send('logout');
    invokeTopBarQuickAction(actionId, {
      onNewSession, onOpenLoop, onOpenSearch, onSettings, onAppearance,
      onToggleOffice: () => office?.setEnabled(!office.enabled),
      onAbout, onOpenFeedback, onCheckUpdates, onExit,
      onOpenSharingLinks: () => openSessionSharing({}),
    });
  };

  return (
    <>
      <button
        {...buttonProps}
        ref={anchorRef}
        type="button"
        aria-label={user ? user.username + ' 快捷菜单' : 'ACECode 快捷菜单'}
        aria-haspopup="menu"
        aria-expanded={open}
        aria-controls="sidebar-quick-actions-menu"
        onClick={() => {
          if (!open) {
            onBeforeOpen?.();
            if (desktop && !desktop.pending) void desktop.send('sync');
          }
          setOpen((value) => !value);
        }}
        className={(user ? 'min-w-0 gap-1.5 h-8 px-1 flex items-center ' : 'w-6 h-8 shrink-0 flex items-center justify-center ') + 'rounded-md text-fg-mute hover:text-fg hover:bg-surface-hi transition focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-accent/20'}
      >
        {user ? <>
          <span className="w-6 h-6 shrink-0 rounded-full bg-accent-bg text-accent grid place-items-center text-[13px]">
            {Array.from(user.username)[0]?.toUpperCase()}
          </span>
          <span className="truncate text-[13px] text-fg">{user.username}</span>
          <VsIcon name={open ? 'glyphUp' : 'glyphDown'} size={11} />
        </> : <VsIcon name="settings" size={18} />}
      </button>
      {open && (
        <AnchoredMenu
          anchorRef={anchorRef}
          onClose={() => setOpen(false)}
          width={topBarQuickActionsMenuWidth(sidebarWidth) - 16}
          id="sidebar-quick-actions-menu"
          role="menu"
          aria-label="快捷操作"
          className="z-50 rounded-lg border border-border bg-surface p-1 ace-shadow-lg"
        >
          {actions.map((action, index) => {
            if (action.id === 'virtual-office' && !office?.available) return null;
            if (action.id === 'switch-account' && !desktop.available && !desktop.pending) return null;
            if (action.id === 'balance') return (
              <div key={action.id} role="presentation" className="h-8 px-2 flex items-center justify-between text-[13px]">
                <span>{action.label}</span>
                <span className="tabular-nums">{desktop.error === 'offline' || user.wallet_balance == null ? '暂不可用' :
                  '$' + (user.wallet_balance / 1e6).toFixed(2)}</span>
              </div>
            );
            const checkingUpdates = action.id === 'check-updates' && updateChecking;
            const officeAction = action.id === 'virtual-office';
            const shortcutLabel = androidApp ? '' : topBarQuickActionShortcutLabel(action);
            const aboutVersion = action.id === 'about' ? versionLabel : '';
            return (
              <Fragment key={action.id}>
                {topBarQuickActionNeedsSeparator(index, actions) && (
                  <div role="separator" className="h-px bg-border mx-1 my-1" />
                )}
                <button
                  type="button"
                  role="menuitem"
                  onClick={() => selectAction(action.id)}
                  disabled={checkingUpdates || (officeAction && office.busy)}
                  aria-busy={checkingUpdates || undefined}
                  className="w-full h-8 px-2 rounded-md flex items-center gap-2 text-[13px] text-fg-2 hover:bg-surface-hi hover:text-fg transition text-left disabled:opacity-50 disabled:cursor-wait"
                >
                  <span className="w-5 shrink-0 flex items-center justify-center">
                    <VsIcon name={action.icon} size={18} className={checkingUpdates ? 'animate-spin' : ''} />
                  </span>
                  <span className="flex-1 min-w-0 truncate">{officeAction && office.enabled ? '隐藏桌面宠物' :
                      action.id === 'switch-account' && desktop.pending ? '取消切换' : action.label}</span>
                  {shortcutLabel && (
                    <kbd
                      aria-label={shortcutLabel}
                      className="shrink-0 font-sans text-[11px] leading-none text-fg-mute"
                    >
                      {shortcutLabel}
                    </kbd>
                  )}
                  {aboutVersion && (
                    <span className="shrink-0 text-[11px] leading-none text-fg-mute tabular-nums">
                      {aboutVersion}
                    </span>
                  )}
                </button>
              </Fragment>
            );
          })}
        </AnchoredMenu>
      )}
    </>
  );
}
