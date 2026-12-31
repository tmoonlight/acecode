export const COLOR_THEME_STORAGE_KEY = 'ace.colorTheme';
export const DEFAULT_COLOR_THEME = 'blue';
export const NATIONAL_DAY_THEME_ID = 'national-day-2026';
export const NEW_YEAR_THEME_ID = 'new-year-2027';
export const COLOR_THEME_VALUES = Object.freeze(['blue', 'orange', NEW_YEAR_THEME_ID, NATIONAL_DAY_THEME_ID, 'eva-01']);

const ALLOWED_COLOR_THEMES = new Set(COLOR_THEME_VALUES);

export function isAiColorTheme(value) {
  return typeof value === 'string' && value.length <= 64 && /^ai-[a-z0-9]+(?:-[a-z0-9]+)*$/.test(value);
}

// 自带完整配色和壁纸的主题:下载的、自定义的,以及随程序打包的。
export function isInstalledColorTheme(value) {
  return isDownloadableColorTheme(value) || isAiColorTheme(value) || isBundledColorTheme(value);
}

// 随程序打包(lib/bundledThemes.js):不用下载,也不能导出或删除。
export function isBundledColorTheme(value) {
  return value === NEW_YEAR_THEME_ID;
}

export function isDownloadableColorTheme(value) {
  return value === 'eva-01' || value === NATIONAL_DAY_THEME_ID;
}

export function isValidColorTheme(value) {
  return ALLOWED_COLOR_THEMES.has(value) || isAiColorTheme(value);
}

export function effectiveColorTheme(value) {
  return isValidColorTheme(value) ? value : DEFAULT_COLOR_THEME;
}
