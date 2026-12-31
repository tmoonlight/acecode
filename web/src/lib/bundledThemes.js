import { NEW_YEAR_THEME_ID } from './colorTheme.js';

// 随程序打包的主题:28 色和 mode 直接放在主包里,选中后第一帧就是对的;底图和首页动画
// (lib/newYearScene/)按需加载。它们没有下载、安装、导出、删除这些步骤,也不进线上主题目录:
// 已发布的客户端遇到目录里不认识的 ID 会整份拒收(theme_validation.cpp::valid_theme_catalog)。
const NEW_YEAR_THEME = Object.freeze({
  schema_version: 1,
  id: NEW_YEAR_THEME_ID,
  name: '元旦',
  version: '1.0.0',
  mode: 'dark',
  // 首页 logo 用暖橙:介于 2027 灯光的金色和发送按钮的橙色之间。
  appearance: Object.freeze({ extend_to_titlebar: true, home_title_color: '#F6F8FC', logo_color: '#F08A4B' }),
  colors: Object.freeze({
    bg: '#0B1526',
    surface: '#0F1B2E',
    'surface-alt': '#132238',
    'surface-hi': '#1B2E49',
    'shell-hi': '#16263D',
    'shell-bg': '#08101D',
    border: '#2B4160',
    'border-soft': '#1E3049',
    fg: '#EAF0F7',
    'fg-2': '#C3CEDC',
    'fg-mute': '#95A7BE',
    // 界面里有不少「强调色底 + 白字」的按钮:再浅白字就看不清,再深又不够在深色底上当文字色。
    accent: '#EC7048',
    'accent-bg': '#3A2630',
    'accent-soft': '#261F2D',
    ok: '#5FD3A0',
    'ok-bg': '#12332E',
    'ok-border': '#2C6B58',
    warn: '#F4C469',
    'warn-bg': '#352C1C',
    danger: '#FF7A7F',
    'danger-bg': '#3B1E29',
    'code-bg': '#081120',
    'code-fg': '#DCE6F2',
    'code-line': '#4A6182',
    selection: '#24405F',
    'on-selection': '#FFFFFF',
    'send-bg': '#FF8A5C',
    'send-fg': '#1B0F0A',
  }),
});

const BUNDLED_THEMES = new Map([[NEW_YEAR_THEME_ID, {
  definition: NEW_YEAR_THEME,
  background: () => import('./newYearScene/art.js').then((art) => art.backgroundUrl),
  // 首页动画的名字,也是 <html data-theme-scene> 的值(components/HomeThemeScene.jsx)。
  scene: 'new-year',
}]]);

export function bundledThemeDefinition(id) {
  return BUNDLED_THEMES.get(id)?.definition || null;
}

export function bundledThemeScene(id) {
  return BUNDLED_THEMES.get(id)?.scene || null;
}

export async function readBundledThemeBackground(id, fetchImage = globalThis.fetch) {
  const url = await BUNDLED_THEMES.get(id).background();
  const response = await fetchImage(url);
  if (!response.ok) throw new Error(`HTTP ${response.status}`);
  return response.blob();
}
