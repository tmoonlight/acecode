import { createDesktopPreferenceStore } from './desktopPreferenceStore.js';
import {
  normalizeSidebarExtensionPrefs,
  validateSidebarExtensionPrefs,
} from './sidebarNavigation.js';

export const SIDEBAR_EXTENSION_PREFS_STORAGE_KEY = 'acecode.sidebarExtensions.v1';

export function createSidebarExtensionPreferences({ storage, desktopApi }) {
  return createDesktopPreferenceStore({
    key: SIDEBAR_EXTENSION_PREFS_STORAGE_KEY,
    storage,
    validate: validateSidebarExtensionPrefs,
    normalize: normalizeSidebarExtensionPrefs,
    read: desktopApi && (() => desktopApi.getSidebarExtensions()),
    write: desktopApi && ((prefs, options) => desktopApi.setSidebarExtensions(prefs, options)),
  });
}
