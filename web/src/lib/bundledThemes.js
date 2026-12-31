import { NEW_YEAR_THEME_ID } from './colorTheme.js';

// 随程序打包的主题:28 色和 mode 直接放在主包里,选中后第一帧就是对的;底图和首页动画
// (lib/newYearScene/)按需加载。它们没有下载、安装、导出、删除这些步骤,也不进线上主题目录:
// 已发布的客户端遇到目录里不认识的 ID 会整份拒收(theme_validation.cpp::valid_theme_catalog)。
// 界面配色照搬蓝色主题的暗黑模式(globals.css 的 [data-theme="dark"]),只把蓝色那一组换成暖橙
// (用户 2026-12-31 要求),单测按样式文件逐项核对。
const NEW_YEAR_THEME = Object.freeze({
  schema_version: 1,
  id: NEW_YEAR_THEME_ID,
  name: '元旦',
  version: '1.0.0',
  mode: 'dark',
  // 首页 logo 的暖橙介于 2027 灯光的金色和发送按钮的橙色之间。
  appearance: Object.freeze({ extend_to_titlebar: true, logo_color: '#F08A4B' }),
  colors: Object.freeze({
    bg: '#0f0f0f',
    surface: '#1a1a1a',
    'surface-alt': '#222222',
    'surface-hi': '#2a2a2a',
    'shell-hi': '#232323',
    'shell-bg': '#0f0f0f',
    border: '#333333',
    'border-soft': '#2a2a2a',
    fg: '#bfbfbf',
    'fg-2': '#999999',
    'fg-mute': '#8c8c8c',
    ok: '#22c55e',
    'ok-bg': '#052e16',
    'ok-border': '#14532d',
    warn: '#f97316',
    'warn-bg': '#431407',
    danger: '#ef4444',
    'danger-bg': '#450a0a',
    'code-bg': '#111111',
    'code-fg': '#cdd6f4',
    'code-line': '#555555',
    // 以下是换掉的蓝色。界面里有不少「强调色底 + 白字」的按钮:再浅白字就看不清。
    accent: '#EC7048',
    'accent-bg': '#3D2117',
    'accent-soft': '#5A2F20',
    selection: '#3D2117',
    'on-selection': '#EC7048',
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
