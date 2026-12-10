// 设置 > 外观 > 天气效果的「显示位置」:home 只在新建任务首页(默认),session 只在会话页底部的输入框,
// both 两处都显示。存在 daemon 的 web_ui.weather_placement 里,「天气效果」关掉时不起作用。
export const DEFAULT_WEATHER_PLACEMENT = 'home';
export const WEATHER_PLACEMENT_VALUES = Object.freeze(['home', 'session', 'both']);

// 不认识的值、旧 daemon 不返回这个键时都按默认(只在首页)。
export function normalizeWeatherPlacement(value) {
  return WEATHER_PLACEMENT_VALUES.includes(value) ? value : DEFAULT_WEATHER_PLACEMENT;
}

// place 是 'home' 或 'session'。
export function weatherShownAt(placement, place) {
  const value = normalizeWeatherPlacement(placement);
  return value === 'both' || value === place;
}
