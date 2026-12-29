import { DEFAULT_SINGLE_LAYOUT } from './singleLayout.js';
import { searchPaletteShortcutLabel } from './searchPaletteShortcut.js';
import { isMacShortcutHost, shortcutLabel } from './appShortcuts.js';

// 快捷操作里带默认快捷键的项:值是逻辑名而不是按键文案,按键文案随平台变
// (macOS 显示 ⌘K),渲染时经 topBarQuickActionShortcutLabel 解析。
export const QUICK_ACTION_SHORTCUT_SEARCH_PALETTE = 'search-palette';

export const TOPBAR_QUICK_ACTIONS = Object.freeze([
  Object.freeze({
    id: 'new-session',
    label: '新对话',
    icon: 'newSession',
    iconSize: 16,
    callback: 'onNewSession',
    group: 'navigation',
  }),
  Object.freeze({
    id: 'new-loop',
    label: '定时任务',
    icon: 'alarm',
    iconSize: 16,
    callback: 'onOpenLoop',
    group: 'navigation',
  }),
  Object.freeze({
    id: 'find-content',
    label: '查找内容',
    icon: 'search',
    iconSize: 14,
    callback: 'onOpenSearch',
    group: 'navigation',
    shortcut: QUICK_ACTION_SHORTCUT_SEARCH_PALETTE,
  }),
  Object.freeze({
    id: 'settings',
    label: '设置',
    icon: 'settings',
    iconSize: 16,
    callback: 'onSettings',
    group: 'application',
    shortcut: 'settings',
  }),
  Object.freeze({
    id: 'virtual-office',
    label: '显示桌面宠物',
    icon: 'office',
    iconSize: 16,
    callback: 'onToggleOffice',
    group: 'application',
  }),
  Object.freeze({
    id: 'appearance',
    label: '外观',
    icon: 'palette',
    iconSize: 16,
    callback: 'onAppearance',
    group: 'application',
  }),
  Object.freeze({
    id: 'about',
    label: '关于 ACECode',
    icon: 'info',
    iconSize: 16,
    callback: 'onAbout',
    group: 'application',
  }),
  Object.freeze({
    id: 'feedback',
    label: '意见反馈',
    icon: 'help',
    iconSize: 16,
    callback: 'onOpenFeedback',
    group: 'application',
  }),
  Object.freeze({
    id: 'check-updates',
    label: '检查更新',
    icon: 'refresh',
    iconSize: 16,
    callback: 'onCheckUpdates',
    group: 'application',
  }),
  Object.freeze({
    id: 'existing-links',
    label: '已存在的链接',
    icon: 'link',
    iconSize: 16,
    callback: 'onOpenSharingLinks',
    group: 'application',
  }),
  Object.freeze({
    id: 'exit',
    label: '退出 ACECode',
    icon: 'close',
    iconSize: 16,
    callback: 'onExit',
    group: 'exit',
  }),
]);

// 安卓 App 里不出现的快捷操作:没有桌面宠物窗口,随 APK 升级而不是自更新,
// 进程由 App 管(通知栏「停止」),也没有键盘快捷键可提示。
export const ANDROID_HIDDEN_QUICK_ACTIONS = Object.freeze(['virtual-office', 'check-updates', 'exit']);

export function topBarQuickActionsForShell({
  androidApp = false, desktop = false, signedIn = false, loginAvailable = false, loginPending = false,
} = {}) {
  if (desktop && !androidApp) {
    const app = TOPBAR_QUICK_ACTIONS.filter(action => action.group === 'application');
    if (!signedIn) {
      if (loginPending) return [...app, { id: 'cancel-login', label: '取消登录', icon: 'close', group: 'account' }];
      if (loginAvailable) return [...app, { id: 'login', label: '登陆ACEModel账号', icon: 'User', group: 'account' }];
      return app;
    }
    return [
      { id: 'balance', label: '账户余额', icon: 'list', group: 'account' },
      { id: 'wallet', label: '充值与用量', icon: 'windowPopOut', group: 'account' },
      { id: 'switch-account', label: '切换账号', icon: 'User', group: 'account' },
      ...app,
      { id: 'logout', label: '退出登录', icon: 'arrowRight', group: 'logout' },
    ];
  }
  if (!androidApp) return TOPBAR_QUICK_ACTIONS;
  return TOPBAR_QUICK_ACTIONS.filter((action) => !ANDROID_HIDDEN_QUICK_ACTIONS.includes(action.id));
}

export function topBarQuickActionNeedsSeparator(index, actions = TOPBAR_QUICK_ACTIONS) {
  return Number.isInteger(index)
    && index > 0
    && index < actions.length
    && actions[index - 1]?.group !== actions[index]?.group;
}

export function topBarQuickActionsMenuWidth(sidebarWidth) {
  return typeof sidebarWidth === 'number' && Number.isFinite(sidebarWidth) && sidebarWidth > 0
    ? Math.round(sidebarWidth)
    : DEFAULT_SINGLE_LAYOUT.sidebar;
}

// 菜单项右侧的按键提示;没有快捷键的项返回空串,调用方据此不渲染。
export function topBarQuickActionShortcutLabel(action, win) {
  if (action?.shortcut === QUICK_ACTION_SHORTCUT_SEARCH_PALETTE) {
    return searchPaletteShortcutLabel(win);
  }
  if (action?.shortcut === 'settings') return shortcutLabel('settings', isMacShortcutHost(win));
  return '';
}

export function invokeTopBarQuickAction(actionId, callbacks = {}) {
  const action = TOPBAR_QUICK_ACTIONS.find((candidate) => candidate.id === actionId);
  if (!action) return false;
  const handler = callbacks[action.callback];
  if (typeof handler !== 'function') return false;
  handler();
  return true;
}
