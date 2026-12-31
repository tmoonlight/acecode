import assert from 'node:assert/strict';
import { readFileSync, statSync } from 'node:fs';
import { bundledThemeDefinition, bundledThemeScene, readBundledThemeBackground } from './bundledThemes.js';
import { isAiColorTheme, isDownloadableColorTheme, isInstalledColorTheme, NEW_YEAR_THEME_ID } from './colorTheme.js';
import { backgroundUrl, HORIZON, maskUrl } from './newYearScene/art.js';
import { applyInstalledTheme, BUNDLED_THEME_CARDS, themeCssProperties, validThemeDefinition } from './themePackages.js';
import { canManageTheme } from './themeExports.js';

async function run(name, fn) { await fn(); console.log(`[pass] ${name}`); }

const definition = bundledThemeDefinition(NEW_YEAR_THEME_ID);
const luminance = (hex) => [1, 3, 5].map((start) => parseInt(hex.slice(start, start + 2), 16) / 255)
  .map((value) => (value <= 0.03928 ? value / 12.92 : ((value + 0.055) / 1.055) ** 2.4))
  .reduce((sum, value, index) => sum + value * [0.2126, 0.7152, 0.0722][index], 0);
const contrast = (a, b) => {
  const [high, low] = [luminance(a), luminance(b)].sort((x, y) => y - x);
  return (high + 0.05) / (low + 0.05);
};
function fakeRoot() {
  const attributes = new Map();
  const style = new Map();
  return {
    attributes,
    setAttribute: (key, value) => attributes.set(key, value),
    removeAttribute: (key) => attributes.delete(key),
    style: { setProperty: (key, value) => style.set(key, value), removeProperty: (key) => style.delete(key) },
  };
}
// VP8 有损与 VP8L 无损两种 webp 的宽高。
function webpSize(url) {
  const bytes = readFileSync(new URL(url));
  const kind = bytes.toString('latin1', 12, 16);
  if (kind === 'VP8 ') return [bytes.readUInt16LE(26) & 0x3fff, bytes.readUInt16LE(28) & 0x3fff];
  const bits = bytes.readUInt32LE(21);
  return [(bits & 0x3fff) + 1, ((bits >> 14) & 0x3fff) + 1];
}

// 场景:元旦主题随程序打包,配色直接写在代码里,没有经过主题包校验。
// 期望:它与下载的主题过同一套校验;它算「自带配色」的主题,但既不算可下载、也不算自定义,所以不会出现下载、导出、删除。
await run('the bundled New Year theme passes the package validation without being downloadable or custom', () => {
  assert.equal(validThemeDefinition(definition), true);
  assert.equal(isInstalledColorTheme(NEW_YEAR_THEME_ID), true);
  assert.equal(isDownloadableColorTheme(NEW_YEAR_THEME_ID), false);
  assert.equal(isAiColorTheme(NEW_YEAR_THEME_ID), false);
  assert.equal(canManageTheme({ id: NEW_YEAR_THEME_ID, source: 'local', installed: true, name: definition.name }), false);
  assert.equal(bundledThemeDefinition('blue'), null);
  assert.equal(bundledThemeScene('eva-01'), null);
  assert.deepEqual(BUNDLED_THEME_CARDS.map((card) => card.id), [NEW_YEAR_THEME_ID]);
});

// 场景:用户要求元旦主题的界面配色和蓝色主题的暗黑模式一样,只把蓝色换成暖橙。
// 期望:除了强调色、选中和发送按钮这几项,其余每一项都与样式文件里的暗黑配色相同;换掉的几项里没有蓝色。
// 回归防护:第一版自己配了一套蓝黑底色和偏蓝的文字,被用户否掉。
await run('the New Year palette is the dark blue theme with only the blue replaced', () => {
  const css = readFileSync(new URL('../styles/globals.css', import.meta.url), 'utf8');
  const start = css.search(/^\[data-theme="dark"\] \{/m);
  const dark = css.slice(start, css.indexOf('}', start));
  const replaced = new Set(['accent', 'accent-bg', 'accent-soft', 'selection', 'on-selection', 'send-bg', 'send-fg']);
  for (const [key, value] of Object.entries(definition.colors)) {
    if (!replaced.has(key)) {
      const token = dark.match(new RegExp(`--ace-${key}:\\s*(#[0-9a-f]{6});`, 'i'))?.[1];
      assert.equal(value.toLowerCase(), token?.toLowerCase(), key);
      continue;
    }
    const [red, , blue] = [1, 3, 5].map((at) => parseInt(value.slice(at, at + 2), 16));
    assert.ok(red > blue, `${key} is still blue: ${value}`);
  }
});

// 场景:换掉的几项要在灰底上当文字、当按钮底色。
// 期望:当文字用时达到 4.5:1,「强调色底 + 白字」的按钮按大字标准(3:1)。
await run('the replaced accent stays readable', () => {
  const { colors } = definition;
  for (const [text, base] of [['accent', 'surface'], ['accent', 'surface-hi'], ['on-selection', 'selection'], ['send-fg', 'send-bg'], ['fg', 'accent-bg']]) {
    assert.ok(contrast(colors[text], colors[base]) >= 4.5, `${text} on ${base}: ${contrast(colors[text], colors[base]).toFixed(2)}`);
  }
  assert.ok(contrast('#FFFFFF', colors.accent) >= 3, contrast('#FFFFFF', colors.accent).toFixed(2));
});

// 场景:底图还没读到(第一帧)、读到之后、关掉「天气效果」、换成别的主题。
// 期望:没有底图时配色照样生效;有底图才算有壁纸;首页动画是主题的一部分,开关关着也播;换主题时清干净。
await run('the palette applies before the wallpaper arrives and the scene ignores the effects switch', () => {
  const root = fakeRoot();
  let clear = applyInstalledTheme(root, definition, null);
  assert.equal(root.attributes.get('data-installed-theme'), NEW_YEAR_THEME_ID);
  assert.equal(root.attributes.has('data-theme-wallpaper'), false);
  assert.equal(root.attributes.get('data-theme-scene'), 'new-year');
  // 首页 logo 跟着主题换色,不再是原来的蓝色。
  assert.equal(root.attributes.get('data-theme-logo-color'), 'custom');
  clear();
  clear = applyInstalledTheme(root, definition, 'blob:new-year', {}, { effects: false });
  assert.equal(root.attributes.get('data-theme-wallpaper'), 'true');
  assert.equal(root.attributes.get('data-theme-titlebar-controls'), 'white');
  assert.equal(root.attributes.get('data-theme-scene'), 'new-year');
  clear();
  assert.equal(root.attributes.size, 0);
  assert.equal(themeCssProperties(definition, 'blob:new-year')['--ace-home-background-image'], 'url("blob:new-year")');
});

await run('the bundled wallpaper is read as a blob and a missing file is an error', async () => {
  const asked = [];
  const blob = await readBundledThemeBackground(NEW_YEAR_THEME_ID, async (url) => { asked.push(url); return { ok: true, blob: async () => 'image' }; });
  assert.equal(blob, 'image');
  assert.deepEqual(asked, [backgroundUrl]);
  await assert.rejects(readBundledThemeBackground(NEW_YEAR_THEME_ID, async () => ({ ok: false, status: 404 })), /404/);
});

// 场景:以后有人换底图。
// 期望:遮罩与底图同尺寸,否则烟花会从楼里穿出来;水平线落在画面下半部;素材总量有上限,主题会进每个安装包。
await run('scene artwork and its mask match and stay small', () => {
  assert.deepEqual(webpSize(maskUrl), webpSize(backgroundUrl));
  assert.ok(HORIZON > 0.6 && HORIZON < 0.95);
  const total = [backgroundUrl, maskUrl, new URL('../../public/themes/new-year-2027-thumbnail.webp', import.meta.url).href]
    .reduce((sum, url) => sum + statSync(new URL(url)).size, 0);
  assert.ok(total < 160 * 1024, `${total} bytes`);
});
