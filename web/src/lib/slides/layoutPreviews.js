// 版式示意图要的占位符位置。引擎只给版式的名字和占位符种类,位置由后台读文件给出(GET /api/slides/layouts)。
// 版式只在换主题、交给后台改的时候变,而这些都会让文件版本变,所以按版本缓存在 store 上。

const partKey = (part) => String(part || '').replace(/^\/+/, '');

export function loadLayoutBoxes(store) {
  const key = store.revision;
  if (store.layoutBoxes?.key === key) return store.layoutBoxes.promise;
  const asked = store.api?.slidesLayouts ? store.api.slidesLayouts(store.cwd, store.path) : Promise.resolve({ layouts: [] });
  const promise = Promise.resolve(asked).then(
    ({ layouts = [] } = {}) => new Map(layouts.map((layout) => [partKey(layout.part), layout.boxes || []])),
    () => new Map(),
  );
  store.layoutBoxes = { key, promise };
  return promise;
}

export const boxesOf = (map, layoutId) => map?.get(partKey(layoutId)) ?? [];

// 占位符框换成占这一页的百分比;超出页面的部分截掉。
export function boxStyle(box, width, height) {
  const clip = (value) => Math.min(100, Math.max(0, value));
  const left = clip((box.x / width) * 100);
  const top = clip((box.y / height) * 100);
  return {
    left: `${left}%`,
    top: `${top}%`,
    width: `${clip(((box.x + box.width) / width) * 100) - left}%`,
    height: `${clip(((box.y + box.height) / height) * 100) - top}%`,
  };
}
