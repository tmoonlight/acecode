// 覆盖输入框的实时天气:WMO 天气代码到七种效果的映射,挂载方式上的几条约束
// (按需加载绘制代码、取天气失败不打扰用户、不再有 12 月固定下雪),以及会话页右上角
// 那块安静版天气不妨碍文字的规则。
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { textReaches } from './composerWeather/textReach.js';
import { sceneForWeatherCode, weatherScene } from './weatherScene.js';
import { normalizeWeatherPlacement, weatherShownAt } from './weatherPlacement.js';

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
  assert.ok(component.includes('place) && themeEffects;'));
  assert.ok(component.includes('useLiveWeather(shown)'));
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

// 场景:设置 > 外观 > 天气效果打开后,用户选择显示位置。
// 期望:默认(以及不认识的值)只在新建任务首页;「会话页」只在会话页;「都显示」两处都有。
// 两处输入框各自按自己的位置判断,没选中的那一处不显示也不请求天气;开关关掉时设置里不出现这一行。
await run('the weather shows only at the places chosen in settings', () => {
  const shown = placement => ['home', 'session'].filter(place => weatherShownAt(placement, place)).join();
  assert.equal(shown(undefined), 'home');
  assert.equal(shown('none'), 'home');
  assert.equal(shown('home'), 'home');
  assert.equal(shown('session'), 'session');
  assert.equal(shown('both'), 'home,session');
  assert.equal(normalizeWeatherPlacement('Both'), 'home');
  const component = read('../components/ComposerWeatherEffect.jsx');
  assert.ok(component.includes("useWeatherAt('home')"));
  assert.ok(component.includes("useWeatherAt('session')"));
  const app = read('../App.jsx');
  assert.ok(app.includes('<WeatherPlacementProvider value={weatherPlacement}>'));
  // 主题自带的首页动画正在画时首页让位;用户换了自己的背景、动画不画,天气照常。
  assert.ok(app.includes('<HomeSceneProvider value={homeSceneVisible}>'));
  assert.ok(app.includes('const homeSceneVisible = homePageVisible && !homeBackgroundImage && !!themeScene;'));
  assert.ok(component.includes("useContext(HomeSceneContext) && place === 'home'"));
  assert.ok(app.includes('onWeatherPlacementChange={(next) => changeAppearance({ weatherPlacement: next })}'));
  const settings = read('../components/SettingsPage.jsx');
  assert.ok(settings.includes('{themeEffects && <WeatherPlacementSetting '));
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

// 场景:会话页输入框右上角有一小块天空,左边留给文字的宽度是 room。每个字按 10 像素算,room = 200,
// 即一行最多 20 个字。期望:空的、短的、正好放得下的文字不影响天气;任何一行写到天空那里就让开。
await run('session weather makes way only when a line of text reaches it', () => {
  const measure = line => line.length * 10;
  assert.equal(textReaches('', 200, measure), false);
  assert.equal(textReaches('短句', 200, measure), false);
  assert.equal(textReaches('字'.repeat(20), 200, measure), false);
  assert.equal(textReaches('字'.repeat(21), 200, measure), true);
  // 多行时看最长的一行,不是把各行加起来。
  assert.equal(textReaches(Array(5).fill('字'.repeat(10)).join('\n'), 200, measure), false);
  assert.equal(textReaches(`短\n${'字'.repeat(30)}`, 200, measure), true);
});

// 场景:草稿很长(粘进来几十行,或一行上千字)。期望:直接算作写到了天空那里,并且只量开头一段。
// 阈值:输入框最多显示 8 行,超过就滚动;单行超过 400 字必然写满,不用量。
await run('session weather makes way for a long draft without measuring all of it', () => {
  let measured = 0;
  const measure = (line) => { measured += line.length; return line.length; };
  assert.equal(textReaches(Array(9).fill('短').join('\n'), 200, measure), true);
  assert.equal(textReaches('a'.repeat(100000), 1e9, measure), true);
  assert.equal(measured, 0);
});

// 场景:用户在会话页读对话、选中文字、写消息。
// 期望:安静版天气按需加载、不监听鼠标、不随按键扰动、雷雨不打闪,按需要的帧率唤醒页面;
// 图层叠在文字之上(z-index: 1)。
// 回归:图层垫在文字下面时,100% 缩放的屏幕上输入框和按钮的文字会丢掉 ClearType、变虚。
await run('the session weather stays out of the way of reading and typing', () => {
  const component = read('../components/ComposerWeatherEffect.jsx');
  assert.ok(component.includes("import('../lib/composerWeather/corner.js')"));
  const corner = read('./composerWeather/corner.js');
  assert.ok(!corner.includes("addEventListener('pointer"));
  assert.ok(!corner.includes('disturb'));
  assert.ok(corner.includes('storm: true, lightning: false'));
  assert.ok(corner.includes('wake = setTimeout('));
  const css = read('../styles/composer-weather.css');
  for (const layer of ['.ace-weather-corner {', '.ace-weather-edge {']) {
    const rule = css.slice(css.indexOf(layer), css.indexOf('}', css.indexOf(layer)));
    assert.ok(rule.includes('z-index: 1;'), layer);
    assert.ok(rule.includes('pointer-events: none;'), layer);
  }
});
