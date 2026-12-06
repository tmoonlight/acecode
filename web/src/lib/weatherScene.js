// Maps the daemon's current weather (GET /api/weather, WMO weather
// interpretation codes as used by Open-Meteo) to a home composer scene.
// Codes outside the WMO table give no scene, so nothing is drawn.
const SCENE_BY_CODE = new Map([
  [0, 'sunny'], [1, 'sunny'],
  [2, 'cloudy'], [3, 'cloudy'], [45, 'cloudy'], [48, 'cloudy'],
  [51, 'light'], [53, 'light'], [55, 'light'], [56, 'light'], [57, 'light'],
  [61, 'light'], [66, 'light'], [80, 'light'],
  [63, 'medium'], [81, 'medium'],
  [65, 'heavy'], [67, 'heavy'], [82, 'heavy'],
  [71, 'snow'], [73, 'snow'], [75, 'snow'], [77, 'snow'], [85, 'snow'], [86, 'snow'],
  [95, 'storm'], [96, 'storm'], [99, 'storm'],
]);

export function sceneForWeatherCode(code) {
  return Number.isInteger(code) ? SCENE_BY_CODE.get(code) || null : null;
}

export function weatherScene(payload) {
  return sceneForWeatherCode(payload?.weather_code);
}
