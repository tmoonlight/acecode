// 覆盖首页输入框的实时天气:WMO 天气代码到七种效果的映射,以及挂载方式上的几条约束
// (按需加载绘制代码、取天气失败不打扰用户、不再有 12 月固定下雪)。
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { sceneForWeatherCode, weatherScene } from './weatherScene.js';

async function run(name, fn) { await fn(); console.log(`[pass] ${name}`); }
const read = (relative) => readFileSync(new URL(relative, import.meta.url), 'utf8');

// 场景:daemon 返回 Open-Meteo 的 weather_code(WMO 代码)。
// 期望:晴 / 少云 → 晴;多云、阴、雾 → 多云;毛毛雨、小雨、小阵雨、冻毛毛雨 → 小雨;
// 中雨、中阵雨 → 中雨;大雨、强阵雨、强冻雨 → 大雨;各种雪 → 雪;雷雨(含冰雹)→ 雷雨。
await run('every WMO weather code maps to one of the seven composer scenes', () => {
  const expected = {
    sunny: [0, 1],
    cloudy: [2, 3, 45, 48],
    light: [51, 53, 55, 56, 57, 61, 66, 80],
    medium: [63, 81],
    heavy: [65, 67, 82],
    snow: [71, 73, 75, 77, 85, 86],
    storm: [95, 96, 99],
  };
  for (const [scene, codes] of Object.entries(expected)) {
    for (const code of codes) assert.equal(sceneForWeatherCode(code), scene, `code ${code}`);
  }
});

// 场景:代码不在 WMO 表里、不是整数,或者 daemon 没给 weather_code(旧版本、内网取不到)。
// 期望:没有场景,首页什么都不画,而不是退回某个默认天气。
await run('unknown or missing weather codes give no scene', () => {
  for (const code of [4, 50, 100, -1, 2.5, '61', null, undefined]) {
    assert.equal(sceneForWeatherCode(code), null, String(code));
  }
  assert.equal(weatherScene(null), null);
  assert.equal(weatherScene({}), null);
  assert.equal(weatherScene({ weather_code: 95, is_day: false }), 'storm');
});

// 场景:首页挂载天气效果。期望:绘制代码和贴图按需加载(不进首屏包);只在「天气效果」打开时
// 请求天气;请求失败被吞掉,不弹错误提示(旧 daemon 没有这个接口时会 404)。
// 回归:12 月固定下雪已取消,只看实时天气,不能再按日期挂雪。
await run('the composer weather loads on demand and fails silently', () => {
  const component = read('../components/ComposerWeatherEffect.jsx');
  assert.ok(component.includes("import('../lib/composerWeather/engine.js')"));
  assert.ok(!component.includes("from '../lib/composerWeather/engine.js'"));
  assert.ok(component.includes('useLiveWeather(themeEffects)'));
  assert.ok(!component.includes('Winter'));
  const hook = read('./useLiveWeather.js');
  assert.ok(hook.includes('api.getWeather()'));
  assert.ok(/catch \{\s*\/\/ Keep whatever was showing\./.test(hook));
  assert.ok(!hook.includes('toast'));
});

// 场景:系统或浏览器打开了「减少动态效果」(远程桌面会话也会这样报告)。
// 期望:天气照常播放,不读 prefers-reduced-motion、不退成静止画面;要关只能用 设置 > 外观 > 天气效果。
// 回归:之前雨和雪在这种环境里只画静止的一帧,远程桌面上的用户看不到天气在动。
await run('the composer weather keeps animating under reduced motion', () => {
  const engine = read('./composerWeather/engine.js');
  const css = read('../styles/composer-weather.css');
  for (const source of [engine, css]) assert.ok(!source.includes('reduced-motion'));
  for (const scene of ['rainScene', 'snowScene', 'sunScene', 'cloudScene']) {
    assert.ok(!read(`./composerWeather/${scene}.js`).includes('env.still'), scene);
  }
});

// 场景:天气已经显示在首页输入框上。
// 期望:输入框上没有「隐藏天气」按钮,也不再经事件去关外观开关。要关天气用设置 > 外观 > 天气效果。
await run('the composer weather has no hide button', () => {
  const component = read('../components/ComposerWeatherEffect.jsx');
  assert.ok(!component.includes('隐藏天气'));
  assert.ok(!component.includes('requestHideComposerWeather'));
  assert.ok(!component.includes('ace-weather-hide'));
  const app = read('../App.jsx');
  assert.ok(!app.includes('useHideComposerWeather'));
  const css = read('../styles/composer-weather.css');
  assert.ok(!css.includes('ace-weather-hide'));
  const settings = read('../components/SettingsPage.jsx');
  assert.ok(settings.includes('>天气效果</div>'));
  assert.ok(settings.includes('ariaLabel="天气效果"'));
});

// 场景:晴天时用户开始在输入框里打字。
// 期望:斜穿输入框的那串镜头光斑跟着淡出,免得压在文字上;清空输入后再淡回来。
// 太阳、泛光和光晕不受影响。
await run('the sunny lens flare fades out while there is text', () => {
  const sun = read('./composerWeather/sunScene.js');
  assert.ok(sun.includes('flareLevel += ((env.typing ? 0 : 1) - flareLevel)'));
  assert.ok(/function drawFlare\(ctx\) \{\s*if \(flareLevel < \.01\) return;/.test(sun));
  const engine = read('./composerWeather/engine.js');
  assert.ok(engine.includes('env.typing = length > 0;'));
});
