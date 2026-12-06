// Generated art (Codex), keyed to transparent WebP: the sun, lens bokeh from a
// photographed sheet, and see-through cumulus clouds. Loaded once, on demand.
const files = import.meta.glob('../../assets/weather/*.webp', { eager: true, import: 'default' });

function urls(prefix) {
  return Object.keys(files)
    .filter(path => path.includes(`/${prefix}-`))
    .sort((a, b) => Number(a.match(/-(\d+)\.webp$/)[1]) - Number(b.match(/-(\d+)\.webp$/)[1]))
    .map(path => files[path]);
}

export const ART = { sun: null, bokeh: [], clouds: [] };
let loading = null;

function load(src) {
  return new Promise((resolve) => {
    const image = new Image();
    image.onload = () => resolve(image);
    image.onerror = () => resolve(null);
    image.src = src;
  });
}

export function loadArt() {
  if (!loading) {
    const sun = Object.keys(files).find(path => path.endsWith('/sun.webp'));
    loading = Promise.all([
      load(files[sun]).then((image) => { ART.sun = image; }),
      Promise.all(urls('bokeh').map(load)).then((list) => { ART.bokeh = list.filter(Boolean); }),
      Promise.all(urls('cloud').map(load)).then((list) => { ART.clouds = list.filter(Boolean); }),
    ]);
  }
  return loading;
}
